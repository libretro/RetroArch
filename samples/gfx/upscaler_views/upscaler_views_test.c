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

/* Regression test for temporal upscaler (env 103) + video views (env 95)
 * scaling in gfx/drivers/vulkan.c and gfx/drivers/d3d12.c.
 *
 * Drives the shipping upscaler and view-drawing functions extracted from
 * both drivers against the real gfx/video_views.c. */

#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>

#include "gfx/video_defines.h"
#include "gfx/video_views.h"

#define HAVE_TEMPORAL_UPSCALER 1

#define CHECK(cond)                                                          \
   do                                                                        \
   {                                                                         \
      if (!(cond))                                                           \
      {                                                                      \
         fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
         failures++;                                                         \
      }                                                                      \
   } while (0)

#define CHECK_NEAR(a, b)                                                     \
   do                                                                        \
   {                                                                         \
      double _da = (double)(a);                                              \
      double _db = (double)(b);                                              \
      if (fabs(_da - _db) > 1e-4)                                            \
      {                                                                      \
         fprintf(stderr, "FAIL %s:%d: %s (%.6f != %.6f)\n",                  \
               __FILE__, __LINE__, #a " == " #b, _da, _db);                  \
         failures++;                                                         \
      }                                                                      \
   } while (0)

static unsigned failures;

static void RARCH_LOG(const char *fmt, ...)
{
   (void)fmt;
}

/* ---- Minimal Vulkan types and stubs ---- */

typedef uintptr_t VkImage;
typedef uintptr_t VkImageView;
typedef uintptr_t VkDeviceMemory;
typedef uintptr_t VkPipeline;
typedef uintptr_t VkSampler;
typedef uintptr_t VkCommandBuffer;
typedef uintptr_t VkBuffer;
typedef uint64_t  VkDeviceSize;
typedef uint32_t  VkFlags;
typedef unsigned  VkFormat;
typedef unsigned  VkImageLayout;

#define VK_NULL_HANDLE 0
#define VK_FORMAT_UNDEFINED      0
#define VK_FORMAT_R8_UNORM       9
#define VK_FORMAT_R8_SRGB        15
#define VK_FORMAT_R8G8_UNORM     16
#define VK_FORMAT_R8G8_SRGB      22
#define VK_FORMAT_R8G8B8_UNORM   23
#define VK_FORMAT_R8G8B8_SRGB    29
#define VK_FORMAT_B8G8R8_UNORM   30
#define VK_FORMAT_B8G8R8_SRGB    36
#define VK_FORMAT_R8G8B8A8_UNORM 37
#define VK_FORMAT_R8G8B8A8_SRGB  43
#define VK_FORMAT_B8G8R8A8_UNORM 44
#define VK_FORMAT_B8G8R8A8_SRGB  50
#define VK_FORMAT_A8B8G8R8_UNORM_PACK32 51
#define VK_FORMAT_A8B8G8R8_SRGB_PACK32  57
#define VK_IMAGE_LAYOUT_UNDEFINED                0
#define VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL     6
#define VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL     7
#define VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL 5
#define VK_IMAGE_ASPECT_COLOR_BIT                1
#define VK_ACCESS_MEMORY_WRITE_BIT               1
#define VK_ACCESS_TRANSFER_READ_BIT              2
#define VK_ACCESS_TRANSFER_WRITE_BIT             4
#define VK_ACCESS_SHADER_READ_BIT                8
#define VK_PIPELINE_STAGE_ALL_COMMANDS_BIT       1
#define VK_PIPELINE_STAGE_TRANSFER_BIT           2
#define VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT    4
#define VK_INDEX_TYPE_UINT16                     0
#define VK_FLAG_HW_ENABLE                        (1u << 0)
#define VK_FLAG_TRACKER_USE_SCISSOR              (1u << 1)
#define VULKAN_DIRTY_DYNAMIC_BIT                 (1u << 0)
#define VULKAN_TEXTURE_DYNAMIC                   1
#define RGBA16_WHITE                             0xffff
#define VK_REMAP_TO_TEXFMT(fmt)                  (fmt)

typedef struct { float data[16]; } math_matrix_4x4;

typedef struct
{
   float x, y, width, height, minDepth, maxDepth;
} VkViewport;

typedef struct { int32_t x, y; } VkOffset2D;
typedef struct { int32_t x, y, z; } VkOffset3D;
typedef struct { uint32_t width, height; } VkExtent2D;
typedef struct { uint32_t width, height, depth; } VkExtent3D;

typedef struct
{
   VkOffset2D offset;
   VkExtent2D extent;
} VkRect2D;

typedef struct
{
   VkFlags  aspectMask;
   uint32_t mipLevel;
   uint32_t baseArrayLayer;
   uint32_t layerCount;
} VkImageSubresourceLayers;

typedef struct
{
   VkImageSubresourceLayers srcSubresource;
   VkOffset3D               srcOffset;
   VkImageSubresourceLayers dstSubresource;
   VkOffset3D               dstOffset;
   VkExtent3D               extent;
} VkImageCopy;

typedef struct
{
   VkFlags  aspectMask;
   uint32_t baseMipLevel;
   uint32_t levelCount;
   uint32_t baseArrayLayer;
   uint32_t layerCount;
} VkImageSubresourceRange;

typedef struct
{
   VkImage                 image;
   VkFormat                format;
   VkImageSubresourceRange subresourceRange;
} test_vk_image_view_ci_t;

struct retro_vulkan_image
{
   VkImageView             image_view;
   VkImageLayout           image_layout;
   test_vk_image_view_ci_t create_info;
};

struct vulkan_filter_chain_texture
{
   VkImage       image;
   VkImageView   view;
   VkImageLayout layout;
   unsigned      dims;
   unsigned      padded_dims;
   unsigned      origin;
   VkFormat      format;
};

typedef struct
{
   VkImage       image;
   VkImageView   view;
   VkImageLayout layout;
   VkFormat      format;
   unsigned      dims;
} vulkan_upscaler_image_t;

typedef struct vulkan_upscaler vulkan_upscaler_t;

struct vk_texture
{
   VkImage        image;
   VkImageView    view;
   VkDeviceMemory memory;
   VkImageLayout  layout;
   VkFormat       format;
   unsigned       dims;
};

struct vk_vertex
{
   float x, y, u, v;
   uint16_t color;
};

struct vk_buffer_range
{
   void        *data;
   VkBuffer     buffer;
   VkDeviceSize offset;
};

struct vk_draw_triangles
{
   VkPipeline              pipeline;
   const void             *uniform;
   size_t                  uniform_size;
   struct vk_texture      *texture;
   VkSampler               sampler;
   struct vk_buffer_range *vbo;
   unsigned                vertices;
};

struct vk_per_frame
{
   struct vk_texture texture;
   struct vk_texture texture_optimal;
   struct vk_texture view_images[RETRO_VIDEO_VIEWS_MAX];
   int               vbo, ubo;
};

typedef struct
{
   video_views_map_t    views;
   video_views_layout_t views_layout;
   unsigned             dims;
   unsigned             shader_subframes;
   bool                 shader_active;
   bool                 scan_subframes;
} video_frame_info_t;

struct vulkan_views_draw_ctx
{
   const video_frame_info_t   *video_info;
   const video_views_layout_t *layout;
   struct vk_texture          *direct;
};

typedef struct
{
   void                *context;
   VkCommandBuffer      cmd;
   struct vk_per_frame *chain;
   struct vk_per_frame  swapchain[2];
   unsigned             last_valid_index;
   void                *movie_texture;
   unsigned             tex_swizzle; /* only its address is looked at */
   uint32_t             flags;
   unsigned             rotation_raw;
   math_matrix_4x4      mvp;
   math_matrix_4x4      mvp_no_rot;
   struct { unsigned dims; } vp;
   VkViewport           vk_vp;
   struct
   {
      VkPipeline pipeline;
      VkRect2D scissor;
      unsigned dirty;
   } tracker;
   struct
   {
      VkPipeline stock_rect, stock_rect_blend;
   } pipelines;
   struct
   {
      VkSampler linear;
      VkSampler nearest;
   } samplers;
   struct
   {
      bool smooth;
   } video;
   struct
   {
      VkBuffer buffer;
      unsigned num_quads;
   } quad_ibo;
   struct
   {
      const struct retro_vulkan_image *image;
      unsigned last_dims;
   } hw;
   struct
   {
      VkPipeline               stock_pipeline, blend_pipeline;
      VkPipeline               compose[4], compose_unorm[4];
      VkPipeline               compose_stock, compose_inset;
      unsigned                 target, alpha;
      bool                     on_unorm;
      video_views_map_t        scaled;
      const video_views_map_t *map;
      bool                     upscaled;
   } views;
   vulkan_upscaler_t       *ngx;
   vulkan_upscaler_image_t  ngx_out;
   unsigned                 ngx_in_dims;
} vk_t;

/* Recorded Vulkan calls */
static struct
{
   unsigned      upscale_calls;
   bool          upscale_succeed;
   unsigned      upscale_out_dims;
   VkFormat      upscale_out_format;
   VkImage       upscale_out_image;
   VkImageView   upscale_out_view;

   unsigned      tex_creates;
   unsigned      tex_w[RETRO_VIDEO_VIEWS_MAX];
   unsigned      tex_h[RETRO_VIDEO_VIEWS_MAX];
   VkFormat      tex_fmt[RETRO_VIDEO_VIEWS_MAX];
   const void   *tex_swizzle[RETRO_VIDEO_VIEWS_MAX];

   unsigned      copy_calls;
   VkImage       copy_src[RETRO_VIDEO_VIEWS_MAX];
   VkImageCopy   copy_regions[RETRO_VIDEO_VIEWS_MAX];

   unsigned      draw_calls;
   float         draw_u0[RETRO_VIDEO_VIEWS_MAX];
   float         draw_v0[RETRO_VIDEO_VIEWS_MAX];
   float         draw_uw[RETRO_VIDEO_VIEWS_MAX];
   float         draw_vh[RETRO_VIDEO_VIEWS_MAX];
   float         draw_clamp[RETRO_VIDEO_VIEWS_MAX][4];
} vk_rec;

static struct vk_vertex vk_vbo_scratch[4];
static float vk_ubo_scratch[24];
static struct retro_hw_upscaler_inputs fake_inputs;
static bool fake_have_inputs;

static const struct retro_hw_upscaler_inputs *video_upscaler_take_inputs(void)
{
   return fake_have_inputs ? &fake_inputs : NULL;
}

static void video_upscaler_set_output(unsigned out_dims)
{
   (void)out_dims;
}

static void video_upscaler_note_output(bool used)
{
   (void)used;
}

static bool video_upscaler_show_original(void)
{
   return false;
}

static unsigned video_upscaler_mode(unsigned out_dims)
{
   (void)out_dims;
   return 1;
}

static bool vulkan_upscaler_upscale(vulkan_upscaler_t *u, VkCommandBuffer cmd,
      const vulkan_upscaler_image_t *color,
      const struct retro_hw_upscaler_inputs *inputs,
      unsigned mode, unsigned out_dims, vulkan_upscaler_image_t *out)
{
   (void)u; (void)cmd; (void)color; (void)inputs; (void)mode; (void)out_dims;
   vk_rec.upscale_calls++;
   if (!vk_rec.upscale_succeed)
      return false;
   out->image  = vk_rec.upscale_out_image;
   out->view   = vk_rec.upscale_out_view;
   out->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   out->format = vk_rec.upscale_out_format;
   out->dims   = vk_rec.upscale_out_dims;
   return true;
}

static struct vk_texture vulkan_create_texture(vk_t *vk,
      struct vk_texture *old, unsigned width, unsigned height,
      VkFormat format, const void *initial, const void *swizzle, unsigned type)
{
   struct vk_texture t;
   (void)vk; (void)old; (void)initial; (void)type;
   memset(&t, 0, sizeof(t));
   if (vk_rec.tex_creates < RETRO_VIDEO_VIEWS_MAX)
   {
      vk_rec.tex_w[vk_rec.tex_creates]   = width;
      vk_rec.tex_h[vk_rec.tex_creates]   = height;
      vk_rec.tex_fmt[vk_rec.tex_creates] = format;
      vk_rec.tex_swizzle[vk_rec.tex_creates] = swizzle;
   }
   vk_rec.tex_creates++;
   t.image  = (VkImage)(0x2000 + vk_rec.tex_creates);
   t.view   = (VkImageView)(0x3000 + vk_rec.tex_creates);
   t.dims   = VIDEO_SCALE_PACK(width, height);
   t.format = format;
   t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   return t;
}

#define VULKAN_IMAGE_LAYOUT_TRANSITION(cmd, img, old_l, new_l, sa, da, ss, ds) \
   do { (void)(cmd); (void)(img); (void)(old_l); (void)(new_l); \
        (void)(sa); (void)(da); (void)(ss); (void)(ds); } while (0)

static void vkCmdCopyImage(VkCommandBuffer cmd, VkImage src,
      VkImageLayout src_l, VkImage dst, VkImageLayout dst_l,
      uint32_t count, const VkImageCopy *regions)
{
   (void)cmd; (void)src_l; (void)dst; (void)dst_l; (void)count;
   if (vk_rec.copy_calls < RETRO_VIDEO_VIEWS_MAX)
   {
      vk_rec.copy_src[vk_rec.copy_calls]     = src;
      vk_rec.copy_regions[vk_rec.copy_calls] = regions[0];
   }
   vk_rec.copy_calls++;
}

static bool vulkan_draw_bind_lent(vk_t *vk, const struct vk_draw_triangles *call,
      const struct vk_buffer_range *lent)
{
   (void)vk; (void)call;
   if (vk_rec.draw_calls < RETRO_VIDEO_VIEWS_MAX && lent)
   {
      const float *f = (const float*)((const uint8_t*)lent->data
            + sizeof(math_matrix_4x4));
      memcpy(vk_rec.draw_clamp[vk_rec.draw_calls], f, 4 * sizeof(float));
   }
   return true;
}

static bool vulkan_buffer_chain_alloc(void *ctx, int *chain, size_t size,
      struct vk_buffer_range *range)
{
   (void)ctx;
   if (size > (*chain ? sizeof(vk_ubo_scratch) : sizeof(vk_vbo_scratch)))
      return false;
   range->data   = *chain ? (void*)vk_ubo_scratch : (void*)vk_vbo_scratch;
   range->buffer = 1;
   range->offset = 0;
   return true;
}

#define VULKAN_WRITE_QUAD_VBO(pv, x, y, w, h, u0, v0, uw, vh, col)           \
   do                                                                        \
   {                                                                         \
      (void)(pv); (void)(x); (void)(y); (void)(w); (void)(h); (void)(col);   \
      if (vk_rec.draw_calls < RETRO_VIDEO_VIEWS_MAX)                         \
      {                                                                      \
         vk_rec.draw_u0[vk_rec.draw_calls] = (u0);                           \
         vk_rec.draw_v0[vk_rec.draw_calls] = (v0);                           \
         vk_rec.draw_uw[vk_rec.draw_calls] = (uw);                           \
         vk_rec.draw_vh[vk_rec.draw_calls] = (vh);                           \
      }                                                                      \
      vk_rec.draw_calls++;                                                   \
   } while (0)

static void vkCmdBindVertexBuffers(VkCommandBuffer cmd, uint32_t first,
      uint32_t count, const VkBuffer *bufs, const VkDeviceSize *offs)
{
   (void)cmd; (void)first; (void)count; (void)bufs; (void)offs;
}

static void vkCmdBindIndexBuffer(VkCommandBuffer cmd, VkBuffer buf,
      VkDeviceSize off, unsigned type)
{
   (void)cmd; (void)buf; (void)off; (void)type;
}

static void vkCmdDrawIndexed(VkCommandBuffer cmd, uint32_t idx, uint32_t inst,
      uint32_t fi, int32_t vo, uint32_t fst)
{
   (void)cmd; (void)idx; (void)inst; (void)fi; (void)vo; (void)fst;
}

static void vkCmdDraw(VkCommandBuffer cmd, uint32_t vc, uint32_t ic,
      uint32_t fv, uint32_t fi)
{
   (void)cmd; (void)vc; (void)ic; (void)fv; (void)fi;
}

/* ---- Minimal D3D12 types and stubs ---- */

typedef void     *D3D12Resource;
typedef uintptr_t D3D12PipelineState;
typedef uint64_t  D3D12_GPU_VIRTUAL_ADDRESS;
typedef unsigned  DXGI_FORMAT;

typedef struct { uint64_t ptr; } D3D12_GPU_DESCRIPTOR_HANDLE;
typedef struct { size_t   ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;

typedef struct
{
   float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth;
} D3D12_VIEWPORT;

typedef struct
{
   long left, top, right, bottom;
} D3D12_RECT;

typedef struct
{
   unsigned left, top, front, right, bottom, back;
} D3D12_BOX;

#define D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX 0
typedef struct
{
   D3D12Resource pResource;
   unsigned      Type;
   unsigned      SubresourceIndex;
} D3D12_TEXTURE_COPY_LOCATION;

#define D3D12_RESOURCE_STATE_COPY_SOURCE           0x400
#define D3D12_RESOURCE_STATE_COPY_DEST             0x800
#define D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE 0x80
#define D3D12_RESOURCE_STATE_RENDER_TARGET         0x4
#define ROOT_ID_UBO       0
#define ROOT_ID_TEXTURE_T 1
#define ROOT_ID_SAMPLER_T 2
#define RARCH_FILTER_LINEAR 2
#define RARCH_FILTER_UNSPEC  0
#define RARCH_FILTER_NEAREST 1
#define RARCH_WRAP_EDGE      0
#define D3D12_VIEWS_CB_SLOTS 16
#define D3D12_BLOOM_CB_SLOTS 4
#define DXGI_FORMAT_R8G8B8A8_UNORM 28
#define DXGI_FORMAT_B8G8R8A8_UNORM 87
#ifndef FALSE
#define FALSE 0
#endif

typedef struct d3d12_cmd_vtbl d3d12_cmd_vtbl_t;
typedef struct d3d12_cmd
{
   const d3d12_cmd_vtbl_t *lpVtbl;
} *D3D12GraphicsCommandList;

struct d3d12_cmd_vtbl
{
   void (*SetGraphicsRootConstantBufferView)(D3D12GraphicsCommandList, unsigned, D3D12_GPU_VIRTUAL_ADDRESS);
   void (*RSSetViewports)(D3D12GraphicsCommandList, unsigned, const D3D12_VIEWPORT*);
   void (*RSSetScissorRects)(D3D12GraphicsCommandList, unsigned, const D3D12_RECT*);
   void (*DrawInstanced)(D3D12GraphicsCommandList, unsigned, unsigned, unsigned, unsigned);
   void (*CopyTextureRegion)(D3D12GraphicsCommandList, const D3D12_TEXTURE_COPY_LOCATION*,
         unsigned, unsigned, unsigned, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*);
   void (*SetGraphicsRootSignature)(D3D12GraphicsCommandList, uintptr_t);
   void (*OMSetRenderTargets)(D3D12GraphicsCommandList, unsigned,
         const D3D12_CPU_DESCRIPTOR_HANDLE*, int, const void*);
   void (*ClearRenderTargetView)(D3D12GraphicsCommandList, D3D12_CPU_DESCRIPTOR_HANDLE,
         const float*, unsigned, const void*);
   void (*SetPipelineState)(D3D12GraphicsCommandList, D3D12PipelineState);
   void (*SetGraphicsRootDescriptorTable)(D3D12GraphicsCommandList, unsigned,
         D3D12_GPU_DESCRIPTOR_HANDLE);
};

typedef struct
{
   D3D12Resource texture;
   DXGI_FORMAT   format;
   unsigned      state;
   unsigned      dims;
} d3d12_upscaler_image_t;

typedef struct d3d12_upscaler d3d12_upscaler_t;

typedef struct
{
   D3D12Resource               handle;
   struct { unsigned Width, Height, MipLevels; DXGI_FORMAT Format; } desc;
   struct { float x, y, z, w; } size_data;
   void *srv_heap;
   bool media_storage_only;
   D3D12_CPU_DESCRIPTOR_HANDLE rt_view;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_descriptor[1];
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_descriptor[1];
} d3d12_texture_t;

typedef struct
{
   unsigned passes;
   unsigned history_size;
} d3d12_shader_preset_t;

typedef struct
{
   struct { bool frame_in_place; } semantics;
} d3d12_pass_t;

typedef struct
{
   bool lent;
   d3d12_shader_preset_t *shader_preset;
   d3d12_pass_t           pass[4];
   d3d12_texture_t        history[4];
   D3D12Resource          frame_res;
   d3d12_texture_t       *final;
   uint8_t                rot;
} d3d12_filter_chain_t;

struct d3d12_sw_src { int dummy; };

struct d3d12_views_draw
{
   const video_frame_info_t   *video_info;
   const video_views_layout_t *layout;
   D3D12_GPU_DESCRIPTOR_HANDLE src;
   D3D12_CPU_DESCRIPTOR_HANDLE target;
   unsigned                    src_dims;
   unsigned                    base_rot;
};

struct d3d12_views_src
{
   uint64_t                    frame_count;
   D3D12Resource               res;
   D3D12_GPU_DESCRIPTOR_HANDLE view;
   const struct d3d12_sw_src  *sw;
   unsigned                    direct;
   bool                        in_place;
   bool                        fresh;
   bool                        one_subframe;
};

#define D3D12_FRAMES 2
typedef uint64_t UINT64;
typedef void *HANDLE;
#define D3D12_ST_FLAG_WAITABLE_SWAPCHAINS 1
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 258
#define WAIT_IO_COMPLETION 0xC0
#define DXGI_LATENCY_OWED_MAX 16
typedef unsigned DWORD;
#ifndef countof
#define countof(a) (sizeof(a) / sizeof(*(a)))
#endif
typedef struct
{
   D3D12Resource resource;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
} d3d12_frame_srv_t;

struct test_fence;
struct test_fence_ops { uint64_t (*GetCompletedValue)(struct test_fence*); };
struct test_fence { struct test_fence_ops *lpVtbl; uint64_t done; };

typedef struct
{
   void *device;
   struct { struct { const void *held_src; } held; } upload;
   D3D12Resource          hw_render_texture;
   DXGI_FORMAT            hw_render_texture_format;
   d3d12_upscaler_t      *ngx;
   d3d12_upscaler_image_t ngx_out;
   unsigned               ngx_in_dims;
   struct
   {
      bool eligible;
      D3D12Resource current;
      d3d12_frame_srv_t output[D3D12_FRAMES];
      uint64_t last_read[D3D12_FRAMES];
      d3d12_frame_srv_t cache[8];
      UINT64 cache_read[8];
   } hw_direct;
   uint32_t               flags;
   struct
   {
      HANDLE   frameLatencyWaitableObject;
      int latency_owed;
   } chain;
   struct { unsigned dims; } vp;
   math_matrix_4x4        mvp;
   math_matrix_4x4        mvp_no_rot;
   math_matrix_4x4        unit_mvp;
   d3d12_filter_chain_t   filter;
   struct
   {
      D3D12GraphicsCommandList cmd;
      unsigned                 slot;
      struct test_fence *fence;
      uint64_t frameSignal;
      uint64_t fenceValue;
   } queue;
   struct
   {
      int srv_heap;
      uintptr_t sl_rootSignature;
   } desc;
   struct { unsigned next; } bloom;
   D3D12_GPU_DESCRIPTOR_HANDLE samplers[3][1];
   struct
   {
      video_views_chains_t     chains;
      d3d12_texture_t          canvas;
      d3d12_texture_t          ui;
      video_views_target_t     canvas_target;
      video_views_target_t     ui_target;
      D3D12PipelineState       rect;
      bool                     blended;
      D3D12PipelineState       rect_alpha;
      D3D12PipelineState       anaglyph;
      D3D12PipelineState       interlaced;
      DXGI_FORMAT              format;
      unsigned                 cb_next;
      unsigned                 src_dims;
      unsigned                 frame_dims;
      video_views_map_t        scaled;
      const video_views_map_t *map;
      bool                     direct_seen;
      bool                     in_place_seen;
   } views;
} d3d12_video_t;

/* Recorded D3D12 calls */
static struct
{
   unsigned      upscale_calls;
   bool          upscale_succeed;
   unsigned      upscale_out_dims;
   DXGI_FORMAT   upscale_out_format;
   D3D12Resource upscale_out_tex;

   unsigned      cb_calls;
   float         cb_rect[RETRO_VIDEO_VIEWS_MAX][4];
   float         cb_clamp[RETRO_VIDEO_VIEWS_MAX][4];

   unsigned      chain_frame_calls;
   struct retro_video_view chain_views[RETRO_VIDEO_VIEWS_MAX];
   bool          chain_wants_copy;

   unsigned      copy_calls;
   D3D12_BOX     copy_boxes[RETRO_VIDEO_VIEWS_MAX];
} d3d_rec;

static bool d3d12_upscaler_upscale(d3d12_upscaler_t *u,
      D3D12GraphicsCommandList cmd, const d3d12_upscaler_image_t *color,
      const struct retro_hw_upscaler_inputs *inputs,
      unsigned mode, unsigned out_dims, d3d12_upscaler_image_t *out)
{
   (void)u; (void)cmd; (void)color; (void)inputs; (void)mode; (void)out_dims;
   d3d_rec.upscale_calls++;
   if (!d3d_rec.upscale_succeed)
      return false;
   out->texture = d3d_rec.upscale_out_tex;
   out->format  = d3d_rec.upscale_out_format;
   out->state   = D3D12_RESOURCE_STATE_COPY_SOURCE;
   out->dims    = d3d_rec.upscale_out_dims;
   return true;
}

static D3D12_GPU_VIRTUAL_ADDRESS d3d12_views_cb(d3d12_video_t *d3d12,
      const math_matrix_4x4 *mvp, const float rect[4], const float clamp[4])
{
   (void)d3d12; (void)mvp;
   if (d3d_rec.cb_calls < RETRO_VIDEO_VIEWS_MAX)
   {
      memcpy(d3d_rec.cb_rect[d3d_rec.cb_calls],  rect,  4 * sizeof(float));
      memcpy(d3d_rec.cb_clamp[d3d_rec.cb_calls], clamp, 4 * sizeof(float));
   }
   d3d_rec.cb_calls++;
   return (D3D12_GPU_VIRTUAL_ADDRESS)(0x100 + d3d_rec.cb_calls);
}

static void d3d12_views_vp(const video_views_rect_t *r, D3D12_VIEWPORT *vp,
      D3D12_RECT *sc)
{
   vp->TopLeftX = (float)VIDEO_POS_X(r->pos);
   vp->TopLeftY = (float)VIDEO_POS_Y(r->pos);
   vp->Width    = (float)VIDEO_SCALE_W(r->dims);
   vp->Height   = (float)VIDEO_SCALE_H(r->dims);
   vp->MinDepth = 0.0f;
   vp->MaxDepth = 1.0f;
   sc->left     = (long)VIDEO_POS_X(r->pos);
   sc->top      = (long)VIDEO_POS_Y(r->pos);
   sc->right    = sc->left + (long)VIDEO_SCALE_W(r->dims);
   sc->bottom   = sc->top  + (long)VIDEO_SCALE_H(r->dims);
}

static DXGI_FORMAT d3d12_views_format(const d3d12_video_t *d3d12)
{
   (void)d3d12;
   return DXGI_FORMAT_B8G8R8A8_UNORM;
}

static bool d3d12_views_allowed(const d3d12_video_t *d3d12)
{
   (void)d3d12;
   return true;
}

static bool d3d12_views_init(d3d12_video_t *d3d12)
{
   d3d12->views.format = DXGI_FORMAT_B8G8R8A8_UNORM;
   return true;
}

static bool d3d12_vv_target_ensure(d3d12_video_t *d3d12,
      video_views_target_t *t, d3d12_texture_t *tex, unsigned dims)
{
   (void)d3d12; (void)tex;
   t->dims = dims;
   t->made = true;
   return true;
}

static void d3d12_vv_target_drop(d3d12_video_t *d3d12,
      video_views_target_t *t, d3d12_texture_t *tex)
{
   (void)d3d12; (void)tex;
   t->dims = 0;
   t->made = false;
}

static void d3d12_views_build_chains(d3d12_video_t *d3d12)
{
   (void)d3d12;
}

static bool d3d12_vv_pick_chains(d3d12_video_t *d3d12,
      video_views_chains_t *vc, const video_views_map_t *map,
      const video_views_layout_t *layout, bool stock, bool all_areas,
      unsigned dims, d3d12_filter_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks)
{
   unsigned i;
   memset(picks, 0, sizeof(*picks));
   picks->stocked = stock ? 3u : 0;
   (void)d3d12; (void)layout; (void)all_areas; (void)dims;
   if (!map || !map->num_views)
      return false;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      chains[i] = NULL;
      rects[i].pos  = 0;
      rects[i].dims = VIDEO_SCALE_PACK(640, 480);
   }
   for (i = 0; i < map->num_views; i++)
      chains[i] = stock ? NULL : (d3d12_filter_chain_t*)vc->preset[i];
   return true;
}

static bool d3d12_views_chain_frame(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c, const struct retro_video_view *v,
      unsigned vp_dims, D3D12Resource src, unsigned src_dims,
      bool in_place, bool fresh)
{
   (void)d3d12; (void)c; (void)vp_dims; (void)src; (void)src_dims;
   (void)in_place; (void)fresh;
   if (d3d_rec.chain_frame_calls < RETRO_VIDEO_VIEWS_MAX)
      d3d_rec.chain_views[d3d_rec.chain_frame_calls] = *v;
   d3d_rec.chain_frame_calls++;
   return !in_place && d3d_rec.chain_wants_copy;
}

static void d3d12_sw_upload(d3d12_video_t *d3d12, d3d12_texture_t *tex,
      const struct d3d12_sw_src *sw, unsigned x, unsigned y,
      unsigned w, unsigned h)
{
   (void)d3d12; (void)tex; (void)sw; (void)x; (void)y; (void)w; (void)h;
}

#define D3D12_RESOURCE_TRANSITION(cmd, res, before, after) \
   do { (void)(cmd); (void)(res); (void)(before); (void)(after); } while (0)

static void d3d12_views_bind(d3d12_video_t *d3d12) { (void)d3d12; }

static void d3d12_chain_frame(d3d12_video_t *d3d12, d3d12_filter_chain_t *c,
      const video_frame_info_t *info, uint64_t fc, bool one_sub)
{
   (void)d3d12; (void)c; (void)info; (void)fc; (void)one_sub;
}

static d3d12_texture_t *d3d12_chain_render(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c, D3D12Resource src, const void *rolling)
{
   (void)d3d12; (void)c; (void)src; (void)rolling;
   return NULL;
}

static void d3d12_views_quad(d3d12_video_t *d3d12, D3D12PipelineState pipe,
      D3D12_GPU_DESCRIPTOR_HANDLE view, D3D12_GPU_DESCRIPTOR_HANDLE sampler,
      const video_views_rect_t *r)
{
   (void)d3d12; (void)pipe; (void)view; (void)sampler; (void)r;
}

static void d3d12_views_draw_direct(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut, bool nearest);

static void d3d12_vv_draw_placements(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, const video_views_layout_t *layout,
      d3d12_filter_chain_t **chains, bool all_areas, unsigned dims,
      const video_views_picks_t *picks, unsigned direct)
{
   unsigned i;
   (void)picks; (void)chains; (void)all_areas; (void)dims;
   if (!direct)
      return;
   for (i = 0; i < layout->num_placements; i++)
      d3d12_views_draw_direct(d3d12, d, layout->placements[i].view,
            &layout->placements[i].dst, &layout->placements[i].dst, false);
}

static void stub_set_cbv(D3D12GraphicsCommandList c, unsigned s,
      D3D12_GPU_VIRTUAL_ADDRESS a) { (void)c; (void)s; (void)a; }
static void stub_set_vp(D3D12GraphicsCommandList c, unsigned n,
      const D3D12_VIEWPORT *v) { (void)c; (void)n; (void)v; }
static void stub_set_sc(D3D12GraphicsCommandList c, unsigned n,
      const D3D12_RECT *r) { (void)c; (void)n; (void)r; }
static void stub_draw(D3D12GraphicsCommandList c, unsigned a, unsigned b,
      unsigned d, unsigned e) { (void)c; (void)a; (void)b; (void)d; (void)e; }
static void stub_copy_region(D3D12GraphicsCommandList c,
      const D3D12_TEXTURE_COPY_LOCATION *dst, unsigned x, unsigned y,
      unsigned z, const D3D12_TEXTURE_COPY_LOCATION *src, const D3D12_BOX *box)
{
   (void)c; (void)dst; (void)x; (void)y; (void)z; (void)src;
   if (d3d_rec.copy_calls < RETRO_VIDEO_VIEWS_MAX && box)
      d3d_rec.copy_boxes[d3d_rec.copy_calls] = *box;
   d3d_rec.copy_calls++;
}
static void stub_set_rs(D3D12GraphicsCommandList c, uintptr_t r)
{ (void)c; (void)r; }
static void stub_om_rt(D3D12GraphicsCommandList c, unsigned n,
      const D3D12_CPU_DESCRIPTOR_HANDLE *h, int single, const void *d)
{ (void)c; (void)n; (void)h; (void)single; (void)d; }
static void stub_clear_rt(D3D12GraphicsCommandList c,
      D3D12_CPU_DESCRIPTOR_HANDLE h, const float *col, unsigned n,
      const void *r) { (void)c; (void)h; (void)col; (void)n; (void)r; }
static void stub_set_pso(D3D12GraphicsCommandList c, D3D12PipelineState p)
{ (void)c; (void)p; }
static void stub_set_dt(D3D12GraphicsCommandList c, unsigned s,
      D3D12_GPU_DESCRIPTOR_HANDLE h) { (void)c; (void)s; (void)h; }

static const d3d12_cmd_vtbl_t fake_cmd_vtbl = {
   stub_set_cbv, stub_set_vp, stub_set_sc, stub_draw, stub_copy_region,
   stub_set_rs, stub_om_rt, stub_clear_rt, stub_set_pso, stub_set_dt
};

/* Extracted shipping functions from gfx/drivers/vulkan.c and gfx/drivers/d3d12.c */
#define vkCmdSetBlendConstants(cmd, values) ((void)(values))
#define d3d12_chain_history(c) ((c)->shader_preset->history_size)
#define d3d12_own_filter(driver, chain, nearest) ((void)0)
static unsigned srv_made, srv_freed, srv_retired, retired_holds, fence_waits;
static UINT64 retired_fence;
#define AddRef(resource) ((void)(resource), retired_holds++)
typedef void IUnknown;

static uint64_t test_completed(struct test_fence *f) { return f->done; }

static bool d3d12_frame_srv_make(d3d12_video_t *d, D3D12Resource res,
      DXGI_FORMAT fmt, d3d12_frame_srv_t *entry)
{
   (void)d;
   (void)fmt;
   entry->resource = res;
   entry->gpu.ptr  = ++srv_made;
   entry->cpu.ptr  = srv_made;
   return true;
}

static void d3d12_hw_direct_slot_free(d3d12_video_t *d, d3d12_frame_srv_t *entry)
{
   (void)d;
   srv_freed++;
   entry->resource = NULL;
}

typedef struct { bool reads; } vulkan_filter_chain_t;
static bool vulkan_filter_chain_reads_in_place(vulkan_filter_chain_t *c)
{
   return c->reads;
}

static void d3d12_fence_wait(d3d12_video_t *d, UINT64 value)
{
   if (d->queue.fence->done < value)
      fence_waits++;
}

static void d3d12_retire(d3d12_video_t *d, d3d12_texture_t *texture,
      IUnknown *object, UINT64 fence)
{
   (void)d;
   (void)object;
   CHECK(texture->handle && texture->cpu_descriptor[0].ptr
         && texture->srv_heap && texture->desc.MipLevels == 1);
   srv_retired++;
   retired_fence = fence;
   free(texture);
}

/* The swap chain's latency object: a turn for each present that has left
 * the queue. Waiting for one lets the presents on their way leave it. */
static unsigned turns_ready, turns_coming, turn_timeouts;
static unsigned WaitForSingleObjectEx(HANDLE h, unsigned ms, int alertable)
{
   (void)h; (void)alertable;
   if (!turns_ready && ms && turns_coming)
   {
      turns_coming--;
      turns_ready++;
   }
   if (!turns_ready)
   {
      turn_timeouts++;
      return WAIT_TIMEOUT;
   }
   turns_ready--;
   return WAIT_OBJECT_0;
}

static unsigned storage_allocs, storage_drops;
#define GFX_INSTR_INC(x) ((void)0)

static void d3d12_release_texture(d3d12_video_t *d, d3d12_texture_t *t)
{
   (void)d;
   CHECK(t->handle != NULL);
   storage_drops++;
}

static void d3d12_init_texture(void *device, d3d12_texture_t *t)
{
   (void)device;
   storage_allocs++;
   t->handle = t;
}

static const math_matrix_4x4 *video_views_turn_mvp(
      const math_matrix_4x4 *base, unsigned turn)
{
   (void)turn;
   return base;
}

static const math_matrix_4x4 *vulkan_views_turn_mvp(const vk_t *vk,
      unsigned turn)
{
   return video_views_turn_mvp(&vk->mvp_no_rot, turn);
}

static unsigned d3d12_base_rot(const d3d12_video_t *d3d12)
{
   (void)d3d12;
   return 0;
}

#include "driver_code.inc"

static void test_frame_storage(void)
{
   d3d12_video_t d;
   d3d12_texture_t *t = &d.filter.history[0];
   memset(&d, 0, sizeof(d));
   t->desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
   t->handle = t;
   d.upload.held.held_src = t;
   d3d12_frame_storage(&d, 1280, 960, true);
   CHECK(!t->handle && !d.upload.held.held_src && storage_drops == 1);
   CHECK(t->desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
   CHECK(t->size_data.x == 1280 && t->size_data.y == 960);
   CHECK_NEAR(t->size_data.z, 1.0 / 1280);
   CHECK_NEAR(t->size_data.w, 1.0 / 960);
   d3d12_frame_storage(&d, 1920, 1080, true);
   CHECK(!storage_allocs && storage_drops == 1);
   CHECK(t->desc.Width == 1920 && t->desc.Height == 1080);
   d3d12_frame_storage(&d, 1920, 1080, false);
   CHECK(t->handle && t->media_storage_only && storage_allocs == 1);
   d3d12_frame_storage(&d, 1920, 1080, false);
   CHECK(storage_allocs == 1 && storage_drops == 1);
   d3d12_frame_storage(&d, 640, 480, false);
   CHECK(storage_allocs == 2 && storage_drops == 2);
}

static void test_output_retirement(void)
{
   d3d12_video_t d;
   struct test_fence_ops ops = { test_completed };
   struct test_fence fence;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
   int a, b, c;
   memset(&d, 0, sizeof(d));
   fence.lpVtbl = &ops;
   fence.done = 0;
   d.queue.fence = &fence;
   CHECK(d3d12_output_lookup(&d, &a, 1, &gpu));
   d.hw_direct.current = &a;
   d.queue.frameSignal = 1;
   d3d12_hw_direct_submitted(&d);
   /* A NULL repeat submits another read without another lookup. */
   d.queue.frameSignal = 2;
   d3d12_hw_direct_submitted(&d);
   CHECK(d3d12_output_lookup(&d, &b, 1, &gpu));
   d.hw_direct.current = &b;
   d.queue.frameSignal = 3;
   d3d12_hw_direct_submitted(&d);
   fence.done = 1;
   CHECK(!d3d12_output_lookup(&d, &c, 1, &gpu));
   CHECK(!srv_freed && srv_made == 2);
   CHECK(d3d12_output_lookup(&d, &a, 1, &gpu) && gpu.ptr == 1);
   fence.done = 2;
   CHECK(d3d12_output_lookup(&d, &c, 1, &gpu));
   CHECK(srv_freed == 1 && srv_made == 3);
   CHECK(d3d12_output_lookup(&d, &b, 1, &gpu) && gpu.ptr == 2);
}

/* A core's textures: found again without a new descriptor, and when all
 * the places are taken the one unread longest goes, behind the frame that
 * read it while that is still the GPU's: nothing is waited for. */
static void test_core_textures(void)
{
   d3d12_video_t d;
   struct test_fence_ops ops = { test_completed };
   struct test_fence fence;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
   int tex[10], other;
   unsigned i;
   unsigned made = srv_made, freed = srv_freed;
   memset(&d, 0, sizeof(d));
   fence.lpVtbl = &ops;
   fence.done = 0;
   d.queue.fence = &fence;
   d.ngx_out.texture = &other;
   for (i = 0; i < 40; i++)
   {
      CHECK(d3d12_hw_direct_lookup(&d, &tex[i % 8], 1, &gpu));
      d.hw_direct.current = &tex[i % 8];
      d.queue.frameSignal = ++d.queue.fenceValue;
      d3d12_hw_direct_submitted(&d);
   }
   CHECK(srv_made == made + 8 && srv_freed == freed && !srv_retired);
   /* tex[0] was read last by frame 33: done, so it goes at once */
   fence.done = 33;
   CHECK(d3d12_hw_direct_lookup(&d, &tex[8], 1, &gpu));
   CHECK(srv_freed == freed + 1 && !srv_retired);
   for (i = 0; i < 8; i++)
      CHECK(d.hw_direct.cache[i].resource != &tex[0]);
   /* tex[1]'s frame is not */
   CHECK(d3d12_hw_direct_lookup(&d, &tex[9], 1, &gpu));
   CHECK(srv_freed == freed + 2 && srv_retired == 1 && retired_holds == 1);
   CHECK(retired_fence == 34 && !fence_waits);
   /* the new one waits its turn like the rest */
   for (i = 0; i < 8; i++)
      CHECK(d.hw_direct.cache[i].resource != &tex[1]);
   CHECK(d3d12_hw_direct_lookup(&d, &tex[8], 1, &gpu)
         && srv_freed == freed + 2);
}

static void latency_present(void) { turns_coming++; }

/* A turn a present, whatever fast-forwards come between: no turn is left
 * over for the frames after, which would queue that much deeper. */
static void test_latency_turns(void)
{
   d3d12_video_t d;
   int object;
   unsigned i, round;
   memset(&d, 0, sizeof(d));
   d.flags = D3D12_ST_FLAG_WAITABLE_SWAPCHAINS;
   d.chain.frameLatencyWaitableObject = &object;
   turns_ready  = 1; /* a latency of one: the first frame's */
   turns_coming = turn_timeouts = 0;
   for (round = 0; round < 6; round++)
   {
      for (i = 0; i < 5; i++)
      {
         d3d12_latency_wait(&d, true);
         CHECK(!turns_ready && !turns_coming && !d.chain.latency_owed);
         latency_present();
      }
      for (i = 0; i < 7; i++)
      {
         /* the GPU a frame or two behind, and at times caught up */
         while (turns_coming > (i + round) % 3)
         {
            turns_coming--;
            turns_ready++;
         }
         d3d12_latency_wait(&d, false);
         latency_present();
      }
   }
   d3d12_latency_wait(&d, true);
   CHECK(!turns_ready && !turns_coming && !d.chain.latency_owed);
   /* Presents that give none back are not waited for one by one */
   for (i = 0; i < 100; i++)
      d3d12_latency_wait(&d, false);
   turn_timeouts = 0;
   d3d12_latency_wait(&d, true);
   CHECK(turn_timeouts == 1 && !d.chain.latency_owed);
}

/* ---- Helpers to build a 2-screen 640x480 test map ---- */

static void make_two_screen_info(video_frame_info_t *info, unsigned win_dims)
{
   struct retro_video_view raw[2];
   video_views_layout_params_t lp;

   memset(info, 0, sizeof(*info));
   memset(raw, 0, sizeof(raw));

   /* Screen 0: top-left quarter (0, 0, 320, 240), aspect 4:3 */
   raw[0].x            = 0;
   raw[0].y            = 0;
   raw[0].width        = 320;
   raw[0].height       = 240;
   raw[0].screen       = 0;
   raw[0].eye          = RETRO_VIDEO_VIEW_EYE_NONE;
   raw[0].aspect_ratio = 0.0f;

   /* Screen 1: bottom-right quarter (320, 240, 320, 240), aspect 4:3 */
   raw[1].x            = 320;
   raw[1].y            = 240;
   raw[1].width        = 320;
   raw[1].height       = 240;
   raw[1].screen       = 1;
   raw[1].eye          = RETRO_VIDEO_VIEW_EYE_NONE;
   raw[1].aspect_ratio = 0.0f;

   CHECK(video_views_validate(raw, 2, &info->views));
   info->dims = win_dims;

   memset(&lp, 0, sizeof(lp));
   lp.map           = &info->views;
   lp.dims          = win_dims;
   lp.stereo_mode   = VIDEO_STEREO_MODE_2D;
   lp.screen_layout = VIDEO_SCREEN_LAYOUT_VERTICAL;
   video_views_layout(&lp, &info->views_layout);
}

/* ---- Vulkan tests ---- */

static void test_vulkan_upscaled_views(void)
{
   vk_t vk;
   struct retro_vulkan_image hw_img;
   struct vulkan_filter_chain_texture input;
   struct vk_texture direct_tex;
   struct vulkan_views_draw_ctx dctx;
   video_frame_info_t info;
   video_views_rect_t dst;
   unsigned render_dims = VIDEO_SCALE_PACK(640, 480);
   unsigned out_dims    = VIDEO_SCALE_PACK(1280, 960);

   CHECK(VULKAN_UPSCALES_BEFORE_VIEWS == 1);
   CHECK(VULKAN_INPLACE_SCALED == 1);

   memset(&vk, 0, sizeof(vk));
   vk.pipelines.stock_rect = (VkPipeline)1;
   memset(&hw_img, 0, sizeof(hw_img));
   memset(&vk_rec, 0, sizeof(vk_rec));
   make_two_screen_info(&info, out_dims);

   /* Core hands over a 640x480 SRGB image at mip 2, layer 1 */
   hw_img.create_info.image                           = (VkImage)0x1001;
   hw_img.create_info.format                          = VK_FORMAT_B8G8R8A8_SRGB;
   hw_img.create_info.subresourceRange.baseMipLevel   = 2;
   hw_img.create_info.subresourceRange.levelCount     = 3;
   hw_img.create_info.subresourceRange.baseArrayLayer = 1;
   hw_img.create_info.subresourceRange.layerCount     = 2;
   hw_img.image_view                                  = (VkImageView)0x1002;
   hw_img.image_layout                                = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;

   vk.flags   = VK_FLAG_HW_ENABLE;
   vk.hw.image = &hw_img;
   vk.chain   = &vk.swapchain[0];
   vk.chain->ubo = 1;
   vk.vp.dims = out_dims;
   vk.ngx     = (vulkan_upscaler_t*)(uintptr_t)0xdead;

   /* Upscaler outputs 1280x960 UNORM (different format & size than core) */
   vk_rec.upscale_succeed    = true;
   vk_rec.upscale_out_dims   = out_dims;
   vk_rec.upscale_out_format = VK_FORMAT_B8G8R8A8_UNORM;
   vk_rec.upscale_out_image  = (VkImage)0x5001;
   vk_rec.upscale_out_view   = (VkImageView)0x5002;
   fake_have_inputs          = true;

   /* 1. Fresh upscaled frame */
   memset(&input, 0, sizeof(input));
   input.dims   = render_dims;
   input.image  = hw_img.create_info.image;
   input.view   = hw_img.image_view;
   input.layout = hw_img.image_layout;
   input.format = hw_img.create_info.format;

   vulkan_upscale_input(&vk, RETRO_HW_FRAME_BUFFER_VALID, &input);
   vulkan_frame_scale_views(&vk, &info);
   vk.hw.last_dims = input.dims;

   CHECK(input.dims == out_dims);
   CHECK(vulkan_views_src_dims(&vk, RETRO_HW_FRAME_BUFFER_VALID, render_dims)
         == out_dims);
   CHECK(vulkan_views_src_format(&vk) == VK_FORMAT_B8G8R8A8_UNORM);
   CHECK(vk.views.map != NULL && vk.views.map->num_views == 2);
   CHECK(video_views_fit_frame(vk.views.map, out_dims));

   /* Caller's video_info->views must remain untouched at render dims */
   CHECK(info.views.views[0].width == 320 && info.views.views[0].height == 240);
   CHECK(info.views.views[1].x == 320 && info.views.views[1].y == 240);

   /* View copy image sizing & format */
   CHECK(vulkan_views_images(&vk, &vk.swapchain[0], &info, 0x3u,
         vulkan_views_src_format(&vk)));
   CHECK(vk_rec.tex_creates == 2);
   CHECK(vk_rec.tex_w[0] == 640 && vk_rec.tex_h[0] == 480);
   CHECK(vk_rec.tex_w[1] == 640 && vk_rec.tex_h[1] == 480);
   CHECK(vk_rec.tex_fmt[0] == VK_FORMAT_B8G8R8A8_UNORM);

   /* View copy regions & mip/layer 0 on upscaler output */
   CHECK(vulkan_views_copy(&vk, &vk.swapchain[0], &info, 0x3u,
         input.image, input.layout) == 0x3u);
   CHECK(vk_rec.copy_calls == 2);
   CHECK(vk_rec.copy_src[0] == vk_rec.upscale_out_image);
   CHECK(vk_rec.copy_regions[0].srcOffset.x == 0
         && vk_rec.copy_regions[0].srcOffset.y == 0
         && vk_rec.copy_regions[0].extent.width == 640
         && vk_rec.copy_regions[0].extent.height == 480
         && vk_rec.copy_regions[0].srcSubresource.mipLevel == 0
         && vk_rec.copy_regions[0].srcSubresource.baseArrayLayer == 0);
   CHECK(vk_rec.copy_regions[1].srcOffset.x == 640
         && vk_rec.copy_regions[1].srcOffset.y == 480
         && vk_rec.copy_regions[1].extent.width == 640
         && vk_rec.copy_regions[1].extent.height == 480
         && vk_rec.copy_regions[1].srcSubresource.mipLevel == 0
         && vk_rec.copy_regions[1].srcSubresource.baseArrayLayer == 0);

   /* Direct draw UVs against 1280x960 */
   memset(&direct_tex, 0, sizeof(direct_tex));
   direct_tex.dims   = input.dims;
   direct_tex.view   = input.view;
   direct_tex.layout = input.layout;
   memset(&dctx, 0, sizeof(dctx));
   dctx.video_info   = &info;
   dctx.direct       = &direct_tex;
   dst.pos           = 0;
   dst.dims          = VIDEO_SCALE_PACK(640, 480);

   vulkan_views_draw_direct(&vk, &dctx, 0, &dst, &dst, false);
   vulkan_views_draw_direct(&vk, &dctx, 1, &dst, &dst, false);
   CHECK(vk_rec.draw_calls == 2);
   CHECK_NEAR(vk_rec.draw_u0[0], 0.0);
   CHECK_NEAR(vk_rec.draw_v0[0], 0.0);
   CHECK_NEAR(vk_rec.draw_uw[0], 0.5);
   CHECK_NEAR(vk_rec.draw_vh[0], 0.5);
   CHECK_NEAR(vk_rec.draw_u0[1], 0.5);
   CHECK_NEAR(vk_rec.draw_v0[1], 0.5);
   CHECK_NEAR(vk_rec.draw_uw[1], 0.5);
   CHECK_NEAR(vk_rec.draw_vh[1], 0.5);

   /* 2. Repeat / duped frame (frame == NULL, same video_info as BFI/subframe) */
   vk_rec.draw_calls = 0;
   fake_have_inputs  = false;
   input.dims        = vk.hw.last_dims;
   input.image       = hw_img.create_info.image;
   input.view        = hw_img.image_view;
   input.layout      = hw_img.image_layout;
   input.format      = hw_img.create_info.format;

   vulkan_upscale_input(&vk, NULL, &input);
   vulkan_frame_scale_views(&vk, &info);
   CHECK(input.dims == out_dims);
   CHECK(vulkan_views_src_dims(&vk, NULL, 0) == out_dims);
   direct_tex.dims = input.dims;
   vulkan_views_draw_direct(&vk, &dctx, 0, &dst, &dst, false);
   vulkan_views_draw_direct(&vk, &dctx, 1, &dst, &dst, false);
   CHECK(vk_rec.draw_calls == 2);
   CHECK_NEAR(vk_rec.draw_u0[0], 0.0);
   CHECK_NEAR(vk_rec.draw_uw[0], 0.5);
   CHECK_NEAR(vk_rec.draw_u0[1], 0.5);
   CHECK_NEAR(vk_rec.draw_uw[1], 0.5);

   /* 3. Fresh frame where upscaler declines (no inputs) -> must NOT scale */
   vk_rec.tex_creates = 0;
   vk_rec.copy_calls  = 0;
   vk_rec.draw_calls  = 0;
   fake_have_inputs   = false;
   input.dims         = render_dims;
   input.image        = hw_img.create_info.image;
   input.view         = hw_img.image_view;
   input.layout       = hw_img.image_layout;
   input.format       = hw_img.create_info.format;

   vulkan_upscale_input(&vk, RETRO_HW_FRAME_BUFFER_VALID, &input);
   vulkan_frame_scale_views(&vk, &info);
   vk.hw.last_dims = input.dims;

   CHECK(input.dims == render_dims);
   CHECK(vulkan_views_src_dims(&vk, RETRO_HW_FRAME_BUFFER_VALID, render_dims)
         == render_dims);
   CHECK(vulkan_views_src_format(&vk) == VK_FORMAT_B8G8R8A8_SRGB);
   CHECK(vulkan_views_images(&vk, &vk.swapchain[0], &info, 0x3u,
         vulkan_views_src_format(&vk)));
   CHECK(vk_rec.tex_w[0] == 320 && vk_rec.tex_h[0] == 240);
   CHECK(vk_rec.tex_fmt[0] == VK_FORMAT_B8G8R8A8_SRGB);
   CHECK(vk_rec.tex_swizzle[0] == NULL);
   CHECK(vulkan_views_copy(&vk, &vk.swapchain[0], &info, 0x3u,
         input.image, input.layout) == 0x3u);
   CHECK(vk_rec.copy_regions[0].extent.width == 320
         && vk_rec.copy_regions[0].srcSubresource.mipLevel == 2
         && vk_rec.copy_regions[0].srcSubresource.baseArrayLayer == 1);
   CHECK(vk_rec.copy_regions[1].srcOffset.x == 320
         && vk_rec.copy_regions[1].srcOffset.y == 240);
   direct_tex.dims = input.dims;
   vulkan_views_draw_direct(&vk, &dctx, 0, &dst, &dst, false);
   vulkan_views_draw_direct(&vk, &dctx, 1, &dst, &dst, false);
   CHECK_NEAR(vk_rec.draw_uw[0], 0.5);
   CHECK_NEAR(vk_rec.draw_u0[1], 0.5);

   /* The copy of a frame the driver uploaded is read as that is */
   vk.flags          &= ~VK_FLAG_HW_ENABLE;
   vk_rec.tex_creates = 0;
   CHECK(vulkan_views_images(&vk, &vk.swapchain[0], &info, 0x1u,
         VK_FORMAT_B8G8R8A8_UNORM));
   CHECK(vk_rec.tex_creates == 1);
   CHECK(vk_rec.tex_swizzle[0] == &vk.tex_swizzle);
   vk.flags          |=  VK_FLAG_HW_ENABLE;

   /* 4. Repeat after declined frame -> still unscaled */
   vk_rec.draw_calls = 0;
   vulkan_upscale_input(&vk, NULL, &input);
   vulkan_frame_scale_views(&vk, &info);
   CHECK(vulkan_views_src_dims(&vk, NULL, 0) == render_dims);
   CHECK(vk.views.map == NULL);

   /* 5. Non-uniform scale preserves aspect_ratio; out-of-bounds map rejected */
   fake_have_inputs        = true;
   vk_rec.upscale_succeed  = true;
   vk_rec.upscale_out_dims = VIDEO_SCALE_PACK(1920, 960);
   input.dims              = render_dims;
   input.image             = hw_img.create_info.image;
   vulkan_upscale_input(&vk, RETRO_HW_FRAME_BUFFER_VALID, &input);
   vulkan_frame_scale_views(&vk, &info);
   CHECK(vk.views.map->num_views == 2);
   CHECK(vk.views.map->views[0].width == 960
         && vk.views.map->views[0].height == 480);
   CHECK_NEAR(video_views_aspect(&vk.views.map->views[0]), 4.0 / 3.0);

   /* Equal-size output borrows the caller's map but still rejects a
    * stale rectangle before the headset and repeat paths see it. */
   vk.ngx_out.dims = render_dims;
   vulkan_frame_scale_views(&vk, &info);
   CHECK(vk.views.map == NULL);
   info.views.views[0].width = 700;
   vulkan_frame_scale_views(&vk, &info);
   CHECK(vk.views.map && !vk.views.map->num_views);
   vk.ngx_out.dims = vk_rec.upscale_out_dims;

   /* Stale map wider than render width (700 > 640) must fail snapshot */
   info.views.views[0].width = 700;
   vulkan_frame_scale_views(&vk, &info);
   CHECK(vk.views.map->num_views == 0);
}

/* ---- D3D12 tests ---- */

static void test_d3d12_upscaled_views(void)
{
   d3d12_video_t d3d12;
   struct d3d12_cmd cmd_obj;
   video_frame_info_t info;
   d3d12_filter_chain_t view_chain_objs[2];
   d3d12_shader_preset_t preset;
   d3d12_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   struct d3d12_views_src vsrc;
   D3D12_CPU_DESCRIPTOR_HANDLE rtv;
   bool blend, copies, in_place, ok;
   unsigned direct;
   video_views_picks_t picks;
   unsigned render_dims = VIDEO_SCALE_PACK(640, 480);
   unsigned out_dims    = VIDEO_SCALE_PACK(1280, 960);
   unsigned up_dims;

   CHECK(D3D12_UPSCALES_BEFORE_VIEWS == 1);

   memset(&d3d12, 0, sizeof(d3d12));
   memset(&d3d_rec, 0, sizeof(d3d_rec));
   memset(view_chain_objs, 0, sizeof(view_chain_objs));
   memset(&preset, 0, sizeof(preset));
   memset(&vsrc, 0, sizeof(vsrc));
   rtv.ptr = 1;

   cmd_obj.lpVtbl    = &fake_cmd_vtbl;
   d3d12.queue.cmd   = &cmd_obj;
   d3d12.vp.dims     = out_dims;
   d3d12.ngx         = (d3d12_upscaler_t*)(uintptr_t)0xbeef;
   d3d12.views.chains.preset[0] = &view_chain_objs[0];
   d3d12.views.chains.preset[1] = &view_chain_objs[1];
   view_chain_objs[0].history[0].handle = (D3D12Resource)0x8001;
   view_chain_objs[1].history[0].handle = (D3D12Resource)0x8002;
   make_two_screen_info(&info, out_dims);

   d3d_rec.upscale_succeed    = true;
   d3d_rec.upscale_out_dims   = out_dims;
   d3d_rec.upscale_out_format = DXGI_FORMAT_B8G8R8A8_UNORM;
   d3d_rec.upscale_out_tex    = (D3D12Resource)0x7001;
   fake_have_inputs           = true;

   /* 1. Fresh upscaled HW frame: direct draw */
   d3d12.hw_render_texture        = (D3D12Resource)0x6001;
   d3d12.hw_render_texture_format = DXGI_FORMAT_R8G8B8A8_UNORM;
   d3d12.hw_direct.eligible       = false;
   up_dims                        = render_dims;
   d3d12_upscale_input(&d3d12, &cmd_obj, RETRO_HW_FRAME_BUFFER_VALID, &up_dims);
   CHECK(up_dims == out_dims);
   d3d12.views.src_dims   = up_dims;
   d3d12.views.frame_dims = up_dims;

   ok = d3d12_views_setup(&d3d12, &info, RETRO_HW_FRAME_BUFFER_VALID,
         false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && direct && !blend);
   /* Caller's video_info->views stays untouched at render dims */
   CHECK(info.views.views[0].width == 320 && info.views.views[1].x == 320);

   CHECK(d3d12.hw_direct.eligible);
   vsrc.res    = d3d12.hw_render_texture;
   vsrc.direct = direct;
   vsrc.fresh  = true;
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.cb_calls == 2);
   CHECK_NEAR(d3d_rec.cb_rect[0][0], 0.0);
   CHECK_NEAR(d3d_rec.cb_rect[0][1], 0.0);
   CHECK_NEAR(d3d_rec.cb_rect[0][2], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[0][3], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][0], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][1], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][2], 1.0);
   CHECK_NEAR(d3d_rec.cb_rect[1][3], 1.0);

   /* 2. Fresh upscaled HW frame: preset copy path */
   preset.passes             = 1;
   preset.history_size       = 1;
   view_chain_objs[0].shader_preset = &preset;
   view_chain_objs[1].shader_preset = &preset;
   d3d12.filter.shader_preset = &preset;
   info.shader_active        = true;
   d3d_rec.chain_frame_calls = 0;
   d3d_rec.copy_calls        = 0;
   d3d_rec.chain_wants_copy  = true;

   ok = d3d12_views_setup(&d3d12, &info, RETRO_HW_FRAME_BUFFER_VALID,
         false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && !direct && !in_place);
   vsrc.direct   = false;
   vsrc.in_place = false;
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.chain_frame_calls == 2);
   CHECK(d3d_rec.chain_views[0].x == 0 && d3d_rec.chain_views[0].y == 0
         && d3d_rec.chain_views[0].width == 640
         && d3d_rec.chain_views[0].height == 480);
   CHECK(d3d_rec.chain_views[1].x == 640 && d3d_rec.chain_views[1].y == 480
         && d3d_rec.chain_views[1].width == 640
         && d3d_rec.chain_views[1].height == 480);
   CHECK(d3d_rec.copy_calls == 2);
   CHECK(d3d_rec.copy_boxes[0].left == 0 && d3d_rec.copy_boxes[0].top == 0
         && d3d_rec.copy_boxes[0].right == 640
         && d3d_rec.copy_boxes[0].bottom == 480);
   CHECK(d3d_rec.copy_boxes[1].left == 640 && d3d_rec.copy_boxes[1].top == 480
         && d3d_rec.copy_boxes[1].right == 1280
         && d3d_rec.copy_boxes[1].bottom == 960);

   /* Only the second view can borrow. Its neighbour keeps history. */
   {
      d3d12_shader_preset_t other = preset;
      other.history_size = 0;
      view_chain_objs[1].shader_preset = &other;
      view_chain_objs[1].pass[0].semantics.frame_in_place = true;
      d3d12.hw_direct.current = vsrc.res;
      d3d_rec.copy_calls = 0;
      ok = d3d12_views_setup(&d3d12, &info, RETRO_HW_FRAME_BUFFER_VALID,
            false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
      CHECK(ok && copies && !in_place);
      vsrc.in_place = in_place;
      d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
            &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
      CHECK(d3d_rec.copy_calls == 1 && d3d_rec.copy_boxes[0].left == 0);
      d3d12.hw_direct.current = NULL;
      view_chain_objs[1].shader_preset = &preset;
   }

   /* 3. Repeat frame (frame == NULL, same video_info) -> still scaled, no double scale */
   info.shader_active = false;
   d3d_rec.cb_calls   = 0;
   ok = d3d12_views_setup(&d3d12, &info, NULL, false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && direct);
   vsrc.direct = direct;
   vsrc.fresh  = false;
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.cb_calls == 2);
   CHECK_NEAR(d3d_rec.cb_rect[0][2], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][0], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][2], 1.0);

   /* 4. HW-level repeat (RETRO_HW_FRAME_BUFFER_VALID with hw_render_texture == NULL) */
   d3d12.hw_render_texture = NULL;
   fake_have_inputs        = false;
   up_dims                 = render_dims;
   d3d12_upscale_input(&d3d12, &cmd_obj, RETRO_HW_FRAME_BUFFER_VALID, &up_dims);
   CHECK(up_dims == out_dims);
   d3d12.views.src_dims   = up_dims;
   d3d12.views.frame_dims = up_dims;
   d3d_rec.cb_calls       = 0;
   ok = d3d12_views_setup(&d3d12, &info, RETRO_HW_FRAME_BUFFER_VALID,
         false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && direct);
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.cb_calls == 2);
   CHECK_NEAR(d3d_rec.cb_rect[0][2], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][0], 0.5);

   /* 5. Declined frame (no inputs) -> unscaled; subsequent repeat -> unscaled */
   d3d12.hw_render_texture = (D3D12Resource)0x6002;
   fake_have_inputs        = false;
   up_dims                 = render_dims;
   d3d12_upscale_input(&d3d12, &cmd_obj, RETRO_HW_FRAME_BUFFER_VALID, &up_dims);
   CHECK(up_dims == render_dims);
   d3d12.views.src_dims   = up_dims;
   d3d12.views.frame_dims = up_dims;
   d3d_rec.cb_calls       = 0;
   ok = d3d12_views_setup(&d3d12, &info, RETRO_HW_FRAME_BUFFER_VALID,
         false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && direct);
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.cb_calls == 2);
   CHECK_NEAR(d3d_rec.cb_rect[0][2], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][0], 0.5);

   /* Repeat after declined frame */
   d3d_rec.cb_calls = 0;
   ok = d3d12_views_setup(&d3d12, &info, NULL, false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && direct);
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.cb_calls == 2);
   CHECK_NEAR(d3d_rec.cb_rect[0][2], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][0], 0.5);

   /* 6. Stale map exceeding render width (700 > 640) rejected even when
    *    upscaled output is 1280x960 */
   d3d12.hw_render_texture = (D3D12Resource)0x6003;
   fake_have_inputs        = true;
   up_dims                 = render_dims;
   d3d12_upscale_input(&d3d12, &cmd_obj, RETRO_HW_FRAME_BUFFER_VALID, &up_dims);
   CHECK(up_dims == out_dims);
   d3d12.views.src_dims      = up_dims;
   d3d12.views.frame_dims    = up_dims;
   info.views.views[0].width = 700;
   ok = d3d12_views_setup(&d3d12, &info, RETRO_HW_FRAME_BUFFER_VALID,
         false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(!ok);

   /* 7. Zero-extent non-NULL frame after upscaled frame keeps upscaler state
    *    because d3d12_gfx_frame_body() skips the upload and retains history[0] */
   info.views.views[0].width = 320;
   up_dims                   = 0;
   d3d12_upscale_input(&d3d12, &cmd_obj, (const void*)0x1234, &up_dims);
   CHECK(d3d12.ngx_in_dims == render_dims && d3d12.ngx_out.texture != NULL);
   d3d12.hw_render_texture   = (D3D12Resource)0x6004;
   up_dims                   = 0;
   d3d12_upscale_input(&d3d12, &cmd_obj, RETRO_HW_FRAME_BUFFER_VALID, &up_dims);
   CHECK(d3d12.ngx_in_dims == render_dims && d3d12.ngx_out.texture != NULL);
   d3d_rec.cb_calls = 0;
   ok = d3d12_views_setup(&d3d12, &info, NULL, false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && direct);
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.cb_calls == 2);
   CHECK_NEAR(d3d_rec.cb_rect[0][2], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][0], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][2], 1.0);

   d3d12.ngx_out.dims = render_dims;
   d3d12.views.frame_dims = render_dims;
   ok = d3d12_views_setup(&d3d12, &info, NULL, false,
         &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && !d3d12.views.map);
   info.views.views[0].width = 700;
   CHECK(!d3d12_views_setup(&d3d12, &info, NULL, false,
         &blend, &direct, &in_place, &copies, chains, rects, &picks));
   info.views.views[0].width = 320;
   d3d12.ngx_out.dims = out_dims;

   /* 8. Non-HW frame after upscaled frame clears upscaler state */
   up_dims                   = render_dims;
   d3d12_upscale_input(&d3d12, &cmd_obj, (const void*)0x1234, &up_dims);
   CHECK(up_dims == render_dims);
   CHECK(d3d12.ngx_in_dims == 0 && d3d12.ngx_out.texture == NULL);
   d3d12.views.src_dims   = render_dims;
   d3d12.views.frame_dims = render_dims;
   d3d_rec.cb_calls       = 0;
   ok = d3d12_views_setup(&d3d12, &info, NULL, false, &blend, &direct, &in_place, &copies, chains, rects, &picks);
   CHECK(ok && direct);
   CHECK(d3d12.views.map == NULL);
   d3d12_views_render(&d3d12, &info, &info.views_layout, out_dims,
         &d3d12.views.canvas, chains, &picks, rects, rtv, false, &vsrc);
   CHECK(d3d_rec.cb_calls == 2);
   CHECK_NEAR(d3d_rec.cb_rect[0][2], 0.5);
   CHECK_NEAR(d3d_rec.cb_rect[1][0], 0.5);
}

int main(void)
{
   vulkan_filter_chain_t left = { false };
   vulkan_filter_chain_t right = { true };
   vulkan_filter_chain_t *chains[2];
   chains[0] = &left;
   chains[1] = &right;
   CHECK(vulkan_views_borrow_mask(chains, 3, 2, true) == 2);
   CHECK(vulkan_views_borrow_mask(chains, 3, 2, false) == 0);
   CHECK(vulkan_views_borrow_mask(chains, 2, 2, false) == 2);
   {
      unsigned copies = 0;
      /* Mixed headset chains, then an existing window or eye copy. */
      CHECK(vulkan_xr_view_inputs(chains, 2, true, 0, &copies) == 2);
      CHECK(copies == 1);
      copies = 2;
      CHECK(!vulkan_xr_view_inputs(chains, 2, true, 0, &copies));
      CHECK(copies == 3);
      copies = 0;
      CHECK(!vulkan_xr_view_inputs(chains, 2, true, 2, &copies));
      CHECK(copies == 3);
      left.reads = true;
      copies = 0;
      CHECK(vulkan_xr_view_inputs(chains, 2, true, 0, &copies) == 3);
      CHECK(!copies);
      CHECK(!vulkan_xr_view_inputs(chains, 2, false, 0, &copies));
      CHECK(copies == 3);
      chains[0] = NULL;
      copies = 1;
      CHECK(vulkan_xr_view_inputs(chains, 2, true, 0, &copies) == 2);
      CHECK(copies == 1);
   }
   test_frame_storage();
   test_output_retirement();
   test_core_textures();
   test_latency_turns();
   test_vulkan_upscaled_views();
   test_d3d12_upscaled_views();
   if (failures)
   {
      fprintf(stderr, "upscaler_views_test: %u failure(s)\n", failures);
      return 1;
   }
   printf("upscaler_views_test: PASS\n");
   return 0;
}
