/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2018 - Ali Bouhlel
 *  Copyright (C) 2016-2019 - Brad Parker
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

/* Direct3D 10 driver.
 *
 * Minimum version : Direct3D 10.0 (2006)
 * Minimum OS      : Windows Vista
 * Recommended OS  : Windows Vista and/or later
 */

#define CINTERFACE
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS

#include <string.h>
#include <malloc.h>
#include <math.h>

#include <retro_inline.h>
#include "../common/video_mvp.h"
#include "../common/video_views_mvp.h"
#include <boolean.h>
#include <retro_math.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <encodings/utf.h>
#include "../gpu_names.h"
#include <formats/image.h>
#include <streams/image_texture_file.h>

#include <dxgi.h>

#include "../../verbosity.h"
#include "../../configuration.h"
#include "../../retroarch.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif
#include "../../input/input_driver.h"

#include "../common/menu_bloom.h"
#include "../font_driver.h"
#include "../video_frame_held.h"
#include "../common/record_ring.h"
#include "../common/d3d_common.h"
#include "../common/win32_common.h"
#include "../video_shader_parse.h"
#include "../common/dxgi_common.h"
#include <gfx/scaler/pixconv.h>
#include <d3d10.h>
#include "../common/d3dcompiler_common.h"
#include "../common/d3d_pass_code.h"
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include "../common/d3d_builtin.h"
/* slang_process.h is self-contained - it only defines types and
 * constants used by pass state.  The actual slang_process() call
 * sites remain guarded with HAVE_SLANG and a compiler that prints
 * text: SPIRV-Cross or rslc. */
#include "../drivers_shader/slang_process.h"
#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif
#include "../gfx_menu_mask.h"
#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#include <compat/strl.h>
#endif

#ifdef __WINRT__
#error "UWP does not support D3D10"
#endif

#define D3D10_ROLLING_SCANLINE_SIMULATION

#define D3D10_MAX_GPU_COUNT 16

#define D3D10_SW_LEND_SLOTS 3
#define D3D10_FRAME_MEM_MAX 5

enum d3d10_video_flags
{
   D3D10_ST_FLAG_VSYNC               = (1 << 0),
   D3D10_ST_FLAG_RESIZE_CHAIN        = (1 << 1),
   D3D10_ST_FLAG_KEEP_ASPECT         = (1 << 2),
   D3D10_ST_FLAG_RESIZE_VIEWPORT     = (1 << 3),
   D3D10_ST_FLAG_RESIZE_RTS          = (1 << 4), /* RT = Render Target */
   D3D10_ST_FLAG_INIT_HISTORY        = (1 << 5),
   D3D10_ST_FLAG_SPRITES_ENABLE      = (1 << 6),
   D3D10_ST_FLAG_OVERLAYS_ENABLE     = (1 << 7),
   D3D10_ST_FLAG_OVERLAYS_FULLSCREEN = (1 << 8),
   D3D10_ST_FLAG_MENU_ENABLE         = (1 << 9),
   D3D10_ST_FLAG_MENU_FULLSCREEN     = (1 << 10),
   D3D10_ST_FLAG_FRAME_DUPE_LOCK     = (1 << 11),
   /* read_viewport wants the frame drawn again copied */
   D3D10_ST_FLAG_READBACK_PENDING    = (1 << 12)
};

typedef const ID3D10SamplerState*       D3D10SamplerStateRef;

typedef ID3D10InputLayout*       D3D10InputLayout;
typedef ID3D10RasterizerState*   D3D10RasterizerState;
typedef ID3D10DepthStencilState* D3D10DepthStencilState;
typedef ID3D10BlendState*        D3D10BlendState;
typedef ID3D10PixelShader*       D3D10PixelShader;
typedef ID3D10SamplerState*      D3D10SamplerState;
typedef ID3D10VertexShader*      D3D10VertexShader;
typedef ID3D10GeometryShader*    D3D10GeometryShader;

/* auto-generated */
typedef ID3DDestructionNotifier*  D3DDestructionNotifier;
typedef ID3D10Resource*           D3D10Resource;
typedef ID3D10Buffer*             D3D10Buffer;
typedef ID3D10Texture1D*          D3D10Texture1D;
typedef ID3D10Texture2D*          D3D10Texture2D;
typedef ID3D10Texture3D*          D3D10Texture3D;
typedef ID3D10View*               D3D10View;
typedef ID3D10ShaderResourceView* D3D10ShaderResourceView;
typedef ID3D10RenderTargetView*   D3D10RenderTargetView;
typedef ID3D10DepthStencilView*   D3D10DepthStencilView;
typedef ID3D10Asynchronous*       D3D10Asynchronous;
typedef ID3D10Query*              D3D10Query;
typedef ID3D10Predicate*          D3D10Predicate;
typedef ID3D10Counter*            D3D10Counter;
typedef ID3D10Device*             D3D10Device;
typedef ID3D10Multithread*        D3D10Multithread;
#ifdef DEBUG
typedef ID3D10Debug*              D3D10Debug;
#endif
typedef ID3D10SwitchToRef*        D3D10SwitchToRef;
typedef ID3D10InfoQueue*          D3D10InfoQueue;

#ifndef ALIGN
#ifdef _MSC_VER
#define ALIGN(x) __declspec(align(x))
#else
#define ALIGN(x) __attribute__((aligned(x)))
#endif
#endif

typedef struct
{
   D3D10Texture2D staging[2];
   D3D10_MAPPED_TEXTURE2D mapped[2];
   unsigned valid, failed;
} d3d10_texture_lend_t;

typedef struct
{
   D3D10Texture2D          handle;
   D3D10Texture2D          staging;
   d3d10_texture_lend_t   *lend;
   D3D10_TEXTURE2D_DESC    desc;
   bool                   menu_mask;
   D3D10RenderTargetView   rt_view;
   D3D10ShaderResourceView view;
   D3D10SamplerStateRef    sampler;
   float4_t                size_data;
   /* An update converted while the GPU still reads staging */
   void                   *upload_data;
   size_t                  upload_size;
} d3d10_texture_t;

typedef struct
{
   d3d10_texture_t               texture;
   const font_renderer_driver_t* font_driver;
   void*                         font_data;
   struct font_atlas*            atlas;
   bool xmb_plastic;
} d3d10_font_t;

typedef struct d3d10_vertex_t
{
   float position[2];
   float texcoord[2];
   float color[4];
} d3d10_vertex_t;

typedef struct
{
   struct
   {
      float x, y, w, h;
   } pos;
   struct
   {
      float u, v, w, h;
   } coords;
   UINT32 colors[4];
   struct
   {
      float scaling;
      float rotation;
   } params;
} d3d10_sprite_t;

typedef struct ALIGN(16)
{
   math_matrix_4x4 mvp;
   struct
   {
      float width;
      float height;
   } OutputSize;
   float time;
   float alpha;
   float ribbon[50][4];
} d3d10_uniform_t;

typedef struct d3d10_shader_t
{
   D3D10VertexShader   vs;
   D3D10PixelShader    ps;
   D3D10GeometryShader gs;
   D3D10InputLayout    layout;
} d3d10_shader_t;

typedef struct d3d10_pass
{
   d3d10_shader_t             shader;
   D3D10Buffer                buffers[SLANG_CBUFFER_MAX];
   d3d10_texture_t            rt;
   d3d10_texture_t            feedback;
   D3D10_VIEWPORT             viewport;
   pass_semantics_t           semantics;
   uint32_t                   frame_count;
   int32_t                    frame_direction;
   uint32_t                   frame_time_delta;
   float                      original_fps;
   uint32_t                   rotation;
   uint32_t                   total_subframes;
   uint32_t                   current_subframe;
   uint32_t                   swap_count;
   float                      core_aspect;
   float                      core_aspect_rot;
} d3d10_pass_t;

/* A preset's passes and what they read: the driver's own, or a view's
 * (d3d10_chain_clone), whose semantics point into it. history[0] is the
 * frame the first pass reads. */
typedef struct d3d10_chain
{
   d3d10_pass_t         pass[GFX_MAX_SHADERS];
   struct video_shader *shader_preset;
   /* A screen's own chain: what processing its lent preset made, which
    * the preset does not hold; a clone's template; a template's
    * holders: its slot or load, and its clones */
   slang_lent_t        *lent;
   struct d3d10_chain  *tpl;
   unsigned             refs;
   /* The sampler row of passes that set no filter: on an own chain,
    * its view's Filter */
   unsigned             unspec;
   d3d10_texture_t      history[GFX_MAX_FRAME_HISTORY + 1];
   d3d10_texture_t      luts[GFX_MAX_TEXTURES];
   /* FinalViewportSize */
   float4_t             output_size;
   /* The last pass's MVP: the frame's for a pass drawing into the
    * target, else the identity a render target's pass takes */
   math_matrix_4x4      mvp_last_pass;
   /* Rotation applied to this chain's views, 0..3 CCW */
   uint8_t              rot;
   uint8_t              rt_rot;
   /* A view's chain: the view and viewport its render targets are sized
    * for, whether its history is made, and its last pass's render target
    * this frame, NULL when the last pass draws into each placement. */
   unsigned             rt_frame_dims;
   unsigned             rt_vp_dims;
   bool                 history_made;
   d3d10_texture_t     *final;
   /* The format a view's history was made for, which the textures may
    * hold as another */
   DXGI_FORMAT          frame_format;
   /* The frame its passes read sensors for */
   uint64_t             sensor_frame;
   /* An own chain's clone's passes reading sensors, counted as readers */
   unsigned             sensor_readers;
} d3d10_chain_t;

struct d3d10_effect
{
   d3d10_shader_t shader;
   unsigned flags;
};

typedef struct
{
   unsigned              cur_mon_id;
   DXGISwapChain         swapChain;
   D3D10Device           device;
   D3D10RasterizerState  state;
   D3D10RenderTargetView renderTargetView;
   D3D10Buffer           ubo;
   d3d10_uniform_t       ubo_values;
   D3D10SamplerState     samplers[RARCH_FILTER_MAX][RARCH_WRAP_MAX];
   D3D10BlendState       blend_enable;
   D3D10BlendState       blend_disable;
   D3D10BlendState       blend_pipeline;
   D3D10BlendState       blend_ribbon;
   struct
   {
      d3d10_texture_t tex[2];
      d3d10_shader_t shader;
      /* One constant buffer a pass, made with the targets */
      D3D10Buffer params[MENU_BLOOM_PASSES];
      menu_bloom_pass_t plan[MENU_BLOOM_PASSES];
      unsigned passes;
      D3D10BlendState blend;
      D3D10RenderTargetView target;
      D3D10DepthStencilView depth;
      D3D10RasterizerState raster;
      D3D10_VIEWPORT viewport;
      D3D10_RECT scissor;
      unsigned dims;
      bool failed;
   } bloom;
   /* The menu's backdrop blur: the rect halved into tex[MENU_BLUR_COPY]
    * from the target itself where it can be sampled whole, else from
    * a copy of the rect; blurred between tex[0] and tex[1]. */
   struct
   {
      d3d10_texture_t tex[3];
      D3D10Texture2D copy;
      D3D10ShaderResourceView copy_view;
      /* The view the target was last read through, and what of it,
       * kept from frame to frame; dropped before the swap chain's
       * buffers are resized */
      D3D10ShaderResourceView target_view;
      D3D10Resource target_res;
      /* One constant buffer a pass, made with the images; the halving
       * pass's, and the composite's, written each time */
      D3D10Buffer params[MENU_BLUR_PASSES];
      D3D10Buffer still;
      D3D10Buffer composite;
      D3D10BlendState blend;
      DXGI_FORMAT copy_format;
      unsigned copy_dims;
      unsigned dims;
      bool failed;
   } blur;
   /* gfx_display meshes: the shader and constant buffer they draw with,
    * and each mesh's own buffers by mesh id. The one drawn longest ago
    * gives way when all are taken; the runtime keeps a released buffer
    * alive for as long as queued work uses it. */
   /* The menu effects tried so far, one bit each */
   /* The menu effects, made when installed */
   struct d3d10_effect effects[16];
   unsigned              effect_count;
   d3d10_shader_t        mesh_shader;
   d3d10_shader_t        music_shader;
   D3D10Buffer           mesh_ubo;
   struct
   {
      D3D10Buffer vbo;
      D3D10Buffer ibo;
      uint64_t    last_draw;
      uint32_t    id;
   } meshes[8];
   uint64_t              mesh_draws;
   D3D10Buffer           mesh_stream;
   unsigned              mesh_stream_capacity;
   math_matrix_4x4       mvp;
   struct video_viewport vp;
   D3D10_VIEWPORT        viewport;
   DXGI_FORMAT           format;
   float                 clearcolor[4];
   unsigned              swap_interval;
   d3d10_shader_t        shaders[GFX_MAX_SHADERS];
#ifdef __WINRT__
   DXGIFactory2 factory;
#else
   DXGIFactory1 factory;
#endif
   DXGIAdapter adapter;

	struct
   {
      d3d10_shader_t shader;
      d3d10_shader_t shader_font;
      D3D10PixelShader mask_ps;
      d3d10_shader_t shader_plastic;
      d3d10_shader_t shader_font_plastic;
      D3D10Buffer    vbo;
      /* Sampled by a quad drawn with no texture: solid colour */
      d3d10_texture_t white;
      int            offset;
      int            capacity;
   } sprites;

#ifdef HAVE_OVERLAY
   struct
   {
      D3D10Buffer      vbo;
      d3d10_texture_t* textures;
      /* The page's sprites as the setters leave them; uploaded whole
       * by the draw when dirty, so a setter is a store and a frame is
       * at most one map. */
      d3d10_sprite_t*  shadow;
      int              count;
      /* textures are copies of the overlay pack's (load_textures):
       * drawn from, never released here. */
      bool             borrowed;
      bool             dirty;
   } overlays;
#endif

   struct
   {
      d3d10_texture_t   texture;
      D3D10Buffer       vbo;
      DXGI_FORMAT      source_format;
   } menu;
   struct
   {
      D3D10Buffer       vbo;
      D3D10Buffer       ubo;
      D3D10_VIEWPORT    viewport;
      int               rotation;
   } frame;

   /* The preset's passes; without one history[0] is the frame */
   d3d10_chain_t        chain;
   /* A software frame is written straight into this dynamic texture,
    * mapped WRITE_DISCARD so a frame the GPU still reads is renamed
    * rather than waited for, and drawn from it, or read there by a preset
    * that keeps no history: no staging copy, no copy on the GPU. `format` is the format it was
    * made for, which the texture may hold as another; `active` while
    * the frame on screen, repeats of it included, is in it. */
   struct
   {
      d3d10_texture_t texture;
      DXGI_FORMAT     format;
      bool            active;
   } sw_direct;
   /* The software frame chain.history[0] - or sw_direct's texture, with
    * direct set - holds: a redraw of it is drawn from there, not
    * uploaded again. */
   struct
   {
      video_frame_held_t held;
      const void   *preset;
      DXGI_FORMAT   format;
      bool          direct;
   } upload;
   /* Software frames the core renders straight into, without a copy on
    * the CPU: staging textures lent through
    * get_current_software_framebuffer, mapped READ_WRITE (host cached)
    * without waiting, and copied on the GPU into chain.history[0] when
    * the frame is pushed from one. A slot stays mapped until then, and
    * only that copy unmaps it, retiring the cached frame that points
    * into it. `last` is the slot the last pushed frame came from, not
    * lent again while it may be the cached frame. */
   struct
   {
      D3D10Texture2D         staging[D3D10_SW_LEND_SLOTS];
      D3D10_MAPPED_TEXTURE2D mapped[D3D10_SW_LEND_SLOTS];
      unsigned               mapped_bits;
      unsigned               last;
      unsigned               dims;
      DXGI_FORMAT            format;
   } sw_lend;
   struct
   {
      D3D10Texture2D texture;
      D3D10_MAPPED_TEXTURE2D mapped;
      unsigned width;
      unsigned height;
      DXGI_FORMAT format;
      bool valid;
      retro_atomic_int_t cache_exposed;
   } frame_mem[D3D10_FRAME_MEM_MAX];

   /* Views: the stock chain draws each straight from the frame; a
    * preset each through a chain of its own, whose history a software
    * frame's view is written straight into. The canvas holds both eyes
    * for anaglyph and interlaced, the UI layer the UI drawn once for
    * both eyes. frame_dims is the frame. */
   struct
   {
      video_views_chains_t  chains;
      /* Screens' own chains, and each slot's template, which its load
       * built and the views drawn through its file are cloned from */
      video_views_own_t     own;
      d3d10_texture_t       canvas;
      d3d10_texture_t       ui;
      video_views_target_t  canvas_target;
      video_views_target_t  ui_target;
      video_views_ui_dims_t saved;
      D3D10_VIEWPORT        saved_viewport;
      D3D10BlendState       saved_blend;
      d3d10_shader_t        rect;
      d3d10_shader_t        layer;
      d3d10_shader_t        anaglyph;
      d3d10_shader_t        interlaced;
      D3D10Buffer           ubo;
      /* Into the UI layer alpha accumulates as coverage; the layer goes
       * over the frame premultiplied. */
      D3D10BlendState       blend_ui;
      D3D10BlendState       blend_layer;
      /* By the blend factor: an inset at its opacity, a blank one black */
      D3D10BlendState       blend_alpha;
      D3D10BlendState       blend_fill;
      unsigned              frame_dims;
      /* For get_flags on the main thread: whether views may be drawn,
       * and whether a map is drawn whole: the last frame's, or with
       * none whether one would be. */
      retro_atomic_int_t    allowed;
      retro_atomic_int_t    fallback;
      bool                  tried;
      bool                  failed;
      bool                  active;
      bool                  direct_seen;
      bool                  preset_seen;
   } views;
   /* GPU recording and screenshots. While recording, each presented
    * frame is copied from the back buffer into a staging texture before
    * Present, and read_viewport maps them in turn once the GPU is
    * through. A GPU screenshot has one frame copied into it and waits
    * for that copy; the next frame not recorded frees them all. */
   struct
   {
      record_ring_t   ring;
      D3D10Texture2D  staging[RECORD_RING_SLOTS];
      unsigned        dims;
      DXGI_FORMAT     format;
      bool            enable;
      bool            streaming;
   } record;
   /* The next frame is this screenshot's (read_viewport_begin) */
   struct d3d10_screenshot *shot;
   struct gfx_gpu_names *gpu_list;
   IDXGIAdapter1 *adapters[D3D10_MAX_GPU_COUNT];
   IDXGIAdapter1 *current_adapter;
   /* The chain's passes reading sensors, counted */
   unsigned sensor_readers;
   uint16_t flags;
} d3d10_video_t;


static uint32_t d3d10_get_flags(void *data);

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
#include <dynamic/dylib.h>

typedef HRESULT(WINAPI* PFN_D3D10_CREATE_DEVICE_AND_SWAP_CHAIN)(
      IDXGIAdapter*         pAdapter,
      D3D10_DRIVER_TYPE     DriverType,
      HMODULE               Software,
      UINT                  Flags,
      UINT                  SDKVersion,
      DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
      IDXGISwapChain**      ppSwapChain,
      ID3D10Device**        ppDevice);

HRESULT WINAPI D3D10CreateDeviceAndSwapChain(
      IDXGIAdapter*         pAdapter,
      D3D10_DRIVER_TYPE     DriverType,
      HMODULE               Software,
      UINT                  Flags,
      UINT                  SDKVersion,
      DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
      IDXGISwapChain**      ppSwapChain,
      ID3D10Device**        ppDevice)

{
   static dylib_t d3d10_dll;
   static PFN_D3D10_CREATE_DEVICE_AND_SWAP_CHAIN fp;

   if (!d3d10_dll)
      if (!(d3d10_dll = dylib_load("d3d10.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!fp)
      if (!(fp = (PFN_D3D10_CREATE_DEVICE_AND_SWAP_CHAIN)dylib_proc(
            d3d10_dll, "D3D10CreateDeviceAndSwapChain")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(
         pAdapter, DriverType, Software, Flags, SDKVersion,
         pSwapChainDesc, ppSwapChain, ppDevice);
}
#endif

/*
 * D3D10 COMMON
 */
static INLINE void d3d10_set_shader(D3D10Device ctx, d3d10_shader_t* shader)
{
   ctx->lpVtbl->IASetInputLayout(ctx, shader->layout);
   ctx->lpVtbl->VSSetShader(ctx, shader->vs);
   ctx->lpVtbl->PSSetShader(ctx, shader->ps);
   ctx->lpVtbl->GSSetShader(ctx, shader->gs);
}

static INLINE void
d3d10_set_texture_and_sampler(D3D10Device ctx, UINT slot,
      d3d10_texture_t* texture)
{
   ctx->lpVtbl->PSSetShaderResources(ctx, slot, 1, &texture->view);
   ctx->lpVtbl->PSSetSamplers(ctx, slot, 1,
         (D3D10SamplerState*)&texture->sampler);
}

static INLINE void d3d10_release_texture(d3d10_texture_t* texture)
{
   if (texture->lend)
   {
      unsigned slot;
      for (slot = 0; slot < 2; slot++)
      {
         if (texture->lend->valid & (1u << slot))
            texture->lend->staging[slot]->lpVtbl->Unmap(
                  texture->lend->staging[slot], 0);
         Release(texture->lend->staging[slot]);
      }
      free(texture->lend);
      texture->lend = NULL;
   }
   Release(texture->handle);
   Release(texture->staging);
   Release(texture->view);
   Release(texture->rt_view);
   free(texture->upload_data);
   texture->upload_data = NULL;
   texture->upload_size = 0;
}

static INLINE void d3d10_release_shader(d3d10_shader_t* shader)
{
   Release(shader->layout);
   Release(shader->vs);
   Release(shader->ps);
   Release(shader->gs);
}

static DXGI_FORMAT
d3d10_get_closest_match(D3D10Device device,
      DXGI_FORMAT desired_format, UINT desired_format_support)
{
   DXGI_FORMAT default_list[] = {desired_format, DXGI_FORMAT_UNKNOWN};
   DXGI_FORMAT* format = dxgi_get_format_fallback_list(desired_format);

   if (!format)
      format = default_list;

   while (*format != DXGI_FORMAT_UNKNOWN)
   {
      UINT format_support;
      if (SUCCEEDED(device->lpVtbl->CheckFormatSupport(device, *format,
                  &format_support))
            && ((format_support & desired_format_support) ==
               desired_format_support))
         break;
      format++;
   }
   return *format;
}

static void d3d10_init_texture(D3D10Device device, d3d10_texture_t* texture)
{
   bool is_render_target   = texture->desc.BindFlags
                           & D3D10_BIND_RENDER_TARGET;
   UINT format_support     = D3D10_FORMAT_SUPPORT_TEXTURE2D
                           | (dxgi_format_is_integer(texture->desc.Format)
                                 ? D3D10_FORMAT_SUPPORT_SHADER_LOAD
                                 : D3D10_FORMAT_SUPPORT_SHADER_SAMPLE);

   texture->desc.MipLevels          = 1;
   texture->desc.ArraySize          = 1;
   texture->desc.SampleDesc.Count   = 1;
   texture->desc.SampleDesc.Quality = 0;
   texture->desc.BindFlags         |= D3D10_BIND_SHADER_RESOURCE;
   texture->desc.CPUAccessFlags     =
      texture->desc.Usage == D3D10_USAGE_DYNAMIC
      ? D3D10_CPU_ACCESS_WRITE
      : 0;

   if (texture->desc.MiscFlags & D3D10_RESOURCE_MISC_GENERATE_MIPS)
   {
      /* Either axis above 1 is a bit above bit 0 in their OR, so
       * the two halve together as one word. */
      unsigned span;

      texture->desc.BindFlags |= D3D10_BIND_RENDER_TARGET;
      span = texture->desc.Width | texture->desc.Height;

      while (span > 1)
      {
         span >>= 1;
         texture->desc.MipLevels++;
      }
   }

   if (texture->desc.BindFlags & D3D10_BIND_RENDER_TARGET)
      format_support   |= D3D10_FORMAT_SUPPORT_RENDER_TARGET;

   texture->desc.Format = d3d10_get_closest_match(
         device, texture->desc.Format, format_support);

   if (FAILED(device->lpVtbl->CreateTexture2D(device, &texture->desc, NULL,
         &texture->handle)))
   {
      texture->handle  = NULL;
      texture->view    = NULL;
      texture->staging = NULL;
      return;
   }

   {
      D3D10_SHADER_RESOURCE_VIEW_DESC view_desc;
      view_desc.Format                          = texture->desc.Format;
      view_desc.ViewDimension                   = D3D_SRV_DIMENSION_TEXTURE2D;
      view_desc.Texture2D.MostDetailedMip       = 0;
      view_desc.Texture2D.MipLevels             = -1;
      device->lpVtbl->CreateShaderResourceView(device,
            (D3D10Resource)texture->handle, &view_desc, &texture->view);
   }

   if (is_render_target)
      device->lpVtbl->CreateRenderTargetView(device,
            (D3D10Resource)texture->handle, NULL, &texture->rt_view);
   else
   {
      D3D10_TEXTURE2D_DESC desc = texture->desc;
      desc.MipLevels            = 1;
      desc.BindFlags            = 0;
      desc.MiscFlags            = 0;
      desc.Usage                = D3D10_USAGE_STAGING;
      desc.CPUAccessFlags       = D3D10_CPU_ACCESS_WRITE;
      device->lpVtbl->CreateTexture2D(device, &desc, NULL,
            &texture->staging);
   }

   texture->size_data.x = texture->desc.Width;
   texture->size_data.y = texture->desc.Height;
   texture->size_data.z = 1.0f / texture->desc.Width;
   texture->size_data.w = 1.0f / texture->desc.Height;
}

static void d3d10_update_texture(
      D3D10Device      ctx,
      unsigned         width,
      unsigned         height,
      unsigned         pitch,
      DXGI_FORMAT      format,
      const void*      data,
      d3d10_texture_t* texture)
{
   D3D10_MAPPED_TEXTURE2D mapped_texture;
   D3D10_BOX              frame_box;
   HRESULT                hr;

   if (!texture->staging)
      return;

   frame_box.left   = 0;
   frame_box.top    = 0;
   frame_box.front  = 0;
   frame_box.right  = width;
   frame_box.bottom = height;
   frame_box.back   = 1;

   /* The GPU may still read what the last update left in staging: then
    * this one goes in through the driver, which never waits */
   hr = texture->staging->lpVtbl->Map(texture->staging, 0,
         D3D10_MAP_WRITE, D3D10_MAP_FLAG_DO_NOT_WAIT, &mapped_texture);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
   {
      if (!(data = dxgi_upload_rows(width, height, &pitch, format, data,
                  texture->desc.Format, &texture->upload_data,
                  &texture->upload_size)))
         return;
      ctx->lpVtbl->UpdateSubresource(ctx, (D3D10Resource)texture->handle,
            0, &frame_box, data, pitch, 0);
   }
   else if (FAILED(hr))
      return;
   else
   {
      dxgi_copy(width, height, format, pitch, data, texture->desc.Format,
            mapped_texture.RowPitch, mapped_texture.pData);
      texture->staging->lpVtbl->Unmap(texture->staging, 0);
      ctx->lpVtbl->CopySubresourceRegion(
            ctx, (D3D10Resource)texture->handle, 0, 0, 0, 0,
            (D3D10Resource)texture->staging, 0, &frame_box);
   }

   if (texture->desc.MiscFlags & D3D10_RESOURCE_MISC_GENERATE_MIPS)
      ctx->lpVtbl->GenerateMips(ctx, texture->view);
}

/* Writes a software frame into sw_direct's texture, made or remade at
 * its size first. False when it can't be: the frame takes the staging
 * path instead. */
static bool d3d10_sw_direct_upload(d3d10_video_t *d3d10,
      unsigned width, unsigned height, unsigned pitch, const void *frame)
{
   D3D10_MAPPED_TEXTURE2D mapped;
   d3d10_texture_t *tex = &d3d10->sw_direct.texture;

   if (     !tex->handle
         || tex->desc.Width         != width
         || tex->desc.Height        != height
         || d3d10->sw_direct.format != d3d10->format)
   {
      d3d10_release_texture(tex);
      memset(tex, 0, sizeof(*tex));
      tex->desc.Width          = width;
      tex->desc.Height         = height;
      tex->desc.Format         = d3d10->format;
      tex->desc.Usage          = D3D10_USAGE_DYNAMIC;
      d3d10->sw_direct.format  = d3d10->format;
      d3d10_init_texture(d3d10->device, tex);
      /* Written in place: the staging twin is never used. */
      Release(tex->staging);
      tex->staging = NULL;
      if (!tex->handle || !tex->view)
      {
         d3d10_release_texture(tex);
         memset(tex, 0, sizeof(*tex));
         return false;
      }
   }

   if (FAILED(tex->handle->lpVtbl->Map(tex->handle, 0,
               D3D10_MAP_WRITE_DISCARD, 0, &mapped)))
      return false;
   dxgi_copy(width, height, d3d10->format, pitch, frame,
         tex->desc.Format, mapped.RowPitch, mapped.pData);
   tex->handle->lpVtbl->Unmap(tex->handle, 0);
   return true;
}

static void d3d10_frame_mem_free(void *data, uintptr_t id)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   unsigned i = (unsigned)(id - 1);
   if (!d3d10 || !id || id > D3D10_FRAME_MEM_MAX || !d3d10->frame_mem[i].texture)
      return;
   if (d3d10->frame_mem[i].valid)
   {
      if (retro_atomic_load_acquire_int(&d3d10->frame_mem[i].cache_exposed))
         video_driver_cached_frame_retire();
      d3d10->frame_mem[i].texture->lpVtbl->Unmap(
            d3d10->frame_mem[i].texture, 0);
   }
   Release(d3d10->frame_mem[i].texture);
   d3d10->frame_mem[i].texture = NULL;
   d3d10->frame_mem[i].valid = false;
}

static void *d3d10_frame_mem_alloc(void *data, size_t size, uintptr_t *id,
      bool *cached, unsigned *pitch_align)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   D3D10_TEXTURE2D_DESC desc;
   unsigned i, edge = 1, width, height;
   DXGI_FORMAT format;
   /* For a preset only: lent, a frame costs a copy on the GPU in place of
    * the CPU's. */
   if (!d3d10 || !d3d10->device || !size
         || !d3d10->chain.shader_preset
         || d3d10->format != DXGI_FORMAT_B8G8R8X8_UNORM)
      return NULL;
   format = d3d10_get_closest_match(d3d10->device, d3d10->format,
         D3D10_FORMAT_SUPPORT_TEXTURE2D | D3D10_FORMAT_SUPPORT_SHADER_SAMPLE);
   if (format != DXGI_FORMAT_R8G8B8A8_UNORM
         && format != DXGI_FORMAT_B8G8R8A8_UNORM
         && format != DXGI_FORMAT_B8G8R8X8_UNORM)
      return NULL;
   while ((uint64_t)edge * edge * 4 < size && edge < 16384)
      edge <<= 1;
   if ((uint64_t)edge * edge * 4 < size)
      return NULL;
   width = d3d10->chain.history[0].desc.Format == format
      ? d3d10->chain.history[0].desc.Width : 0;
   if (!width || width > 16384
         || size / ((size_t)width * 4)
            + (size % ((size_t)width * 4) != 0) > 16384)
      width = edge;
   height = (unsigned)(size / ((size_t)width * 4)
         + (size % ((size_t)width * 4) != 0));
   for (i = 0; i < D3D10_FRAME_MEM_MAX; i++)
      if (!d3d10->frame_mem[i].texture)
         break;
   if (i == D3D10_FRAME_MEM_MAX)
      return NULL;
   retro_atomic_int_init(&d3d10->frame_mem[i].cache_exposed, 0);
   memset(&desc, 0, sizeof(desc));
   desc.Width = width;
   desc.Height = height;
   desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
   desc.Format = format;
   desc.Usage = D3D10_USAGE_STAGING;
   desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ | D3D10_CPU_ACCESS_WRITE;
   if (FAILED(d3d10->device->lpVtbl->CreateTexture2D(d3d10->device,
               &desc, NULL, &d3d10->frame_mem[i].texture)))
      return NULL;
   if (FAILED(d3d10->frame_mem[i].texture->lpVtbl->Map(
               d3d10->frame_mem[i].texture, 0,
               D3D10_MAP_READ_WRITE, D3D10_MAP_FLAG_DO_NOT_WAIT,
               &d3d10->frame_mem[i].mapped)))
   {
      d3d10_frame_mem_free(d3d10, (uintptr_t)i + 1);
      return NULL;
   }
   d3d10->frame_mem[i].valid = true;
   if (     !d3d10->frame_mem[i].mapped.pData
         || ((uintptr_t)d3d10->frame_mem[i].mapped.pData & 15)
         || d3d10->frame_mem[i].mapped.RowPitch < width * 4
         || d3d10->frame_mem[i].mapped.RowPitch > (size_t)-1 / height)
   {
      d3d10_frame_mem_free(d3d10, (uintptr_t)i + 1);
      return NULL;
   }
   d3d10->frame_mem[i].width = width;
   d3d10->frame_mem[i].height = height;
   d3d10->frame_mem[i].format = format;
   *pitch_align = d3d10->frame_mem[i].mapped.RowPitch;
   *cached = true;
   *id = (uintptr_t)i + 1;
   return d3d10->frame_mem[i].mapped.pData;
}

static bool d3d10_frame_mem_ready(void *data, uintptr_t id)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   unsigned i = (unsigned)(id - 1);
   if (!d3d10 || !id || id > D3D10_FRAME_MEM_MAX || !d3d10->frame_mem[i].texture)
      return false;
   if (!d3d10->frame_mem[i].valid)
   {
      if (FAILED(d3d10->frame_mem[i].texture->lpVtbl->Map(
                  d3d10->frame_mem[i].texture, 0,
                  D3D10_MAP_READ_WRITE, D3D10_MAP_FLAG_DO_NOT_WAIT,
                  &d3d10->frame_mem[i].mapped)))
         return false;
      d3d10->frame_mem[i].valid = true;
   }
   return true;
}

static bool d3d10_frame_mem_map(void *data, uintptr_t id,
      video_frame_memory_t *mapping)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   unsigned i = (unsigned)(id - 1);
   if (!d3d10 || !id || id > D3D10_FRAME_MEM_MAX || !d3d10->frame_mem[i].valid)
      return false;
   mapping->cache_exposed = &d3d10->frame_mem[i].cache_exposed;
   mapping->data = d3d10->frame_mem[i].mapped.pData;
   mapping->pitch = d3d10->frame_mem[i].mapped.RowPitch;
   mapping->width = d3d10->frame_mem[i].width;
   mapping->height = d3d10->frame_mem[i].height;
   if (mapping->pitch > (size_t)-1 / mapping->height)
      return false;
   mapping->size = mapping->pitch * (mapping->height - 1)
      + (size_t)mapping->width * 4;
   mapping->format = RETRO_PIXEL_FORMAT_XRGB8888;
   return mapping->data && !((uintptr_t)mapping->data & 15);
}

static bool d3d10_frame_mem_push(d3d10_video_t *d3d10,
      const void *frame, unsigned width,
      unsigned height, unsigned pitch)
{
   unsigned i;
   d3d10_texture_t *hist = &d3d10->chain.history[0];
   if (!frame || !width || !height || !pitch || !hist->handle
         || !d3d10->chain.shader_preset
         || d3d10->format != DXGI_FORMAT_B8G8R8X8_UNORM
         || hist->desc.Width != width || hist->desc.Height != height)
      return false;
   for (i = 0; i < D3D10_FRAME_MEM_MAX; i++)
   {
      uintptr_t base, src = (uintptr_t)frame;
      size_t off, size;
      unsigned x, y;
      D3D10_BOX box;
      bool exposed;
      if (!d3d10->frame_mem[i].valid
            || d3d10->frame_mem[i].format != hist->desc.Format
            || d3d10->frame_mem[i].mapped.RowPitch != pitch)
         continue;
      base = (uintptr_t)d3d10->frame_mem[i].mapped.pData;
      size = (size_t)pitch * (d3d10->frame_mem[i].height - 1)
         + (size_t)d3d10->frame_mem[i].width * 4;
      if (src < base || src - base >= size)
         continue;
      off = (size_t)(src - base);
      if (off % pitch % 4)
         return false;
      x = (unsigned)(off % pitch / 4);
      y = (unsigned)(off / pitch);
      if (x >= d3d10->frame_mem[i].width || width > d3d10->frame_mem[i].width - x
            || height > d3d10->frame_mem[i].height - y)
         return false;
      exposed = retro_atomic_load_acquire_int(&d3d10->frame_mem[i].cache_exposed) != 0;
      if (exposed && !video_driver_cached_frame_try_retire((const void*)base, size))
         return false;
      /* Convert in cached mapped memory after its last CPU reader retires. */
      if (d3d10->frame_mem[i].format != d3d10->format)
         dxgi_copy(width, height, d3d10->format, pitch, frame,
               d3d10->frame_mem[i].format, pitch, (void*)frame);
      box.left = x; box.top = y; box.front = 0;
      box.right = x + width; box.bottom = y + height; box.back = 1;
      d3d10->frame_mem[i].texture->lpVtbl->Unmap(
            d3d10->frame_mem[i].texture, 0);
      d3d10->frame_mem[i].valid = false;
      if (exposed)
         retro_atomic_store_release_int(&d3d10->frame_mem[i].cache_exposed, 0);
      d3d10->device->lpVtbl->CopySubresourceRegion(d3d10->device,
            (D3D10Resource)hist->handle, 0, 0, 0, 0,
            (D3D10Resource)d3d10->frame_mem[i].texture, 0, &box);
      if (hist->desc.MiscFlags & D3D10_RESOURCE_MISC_GENERATE_MIPS)
         d3d10->device->lpVtbl->GenerateMips(d3d10->device, hist->view);
      return true;
   }
   return false;
}

/* The lent slots go, unmapped first. A cached frame may point into a
 * mapped one, so it is retired before the memory goes. */
static void d3d10_sw_lend_release(d3d10_video_t *d3d10)
{
   unsigned i;
   if (d3d10->sw_lend.mapped_bits)
      video_driver_cached_frame_retire();
   for (i = 0; i < D3D10_SW_LEND_SLOTS; i++)
   {
      if (d3d10->sw_lend.mapped_bits & (1u << i))
         d3d10->sw_lend.staging[i]->lpVtbl->Unmap(
               d3d10->sw_lend.staging[i], 0);
      Release(d3d10->sw_lend.staging[i]);
      d3d10->sw_lend.staging[i] = NULL;
   }
   d3d10->sw_lend.mapped_bits = 0;
   d3d10->sw_lend.dims        = 0;
   d3d10->sw_lend.last        = 0;
}

/* Lends the core a staging slot to render its frame into, where the
 * frame can go into chain.history[0] by a copy on the GPU, and only a
 * slot the GPU is done copying from: one still busy is passed over and
 * none is waited for. Declined when the row pitch is not the frame's
 * tight pitch, as cores tend to ignore fb->pitch. */
static bool d3d10_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   d3d10_video_t   *d3d10 = (d3d10_video_t*)data;
   d3d10_texture_t *hist;
   unsigned bpp, dims, k;

   if (     !d3d10 || !fb || !d3d10->device
         || (     d3d10->format != DXGI_FORMAT_B8G8R8X8_UNORM
               && d3d10->format != DXGI_FORMAT_B5G6R5_UNORM))
      return false;
   hist = &d3d10->chain.history[0];
   bpp  = (d3d10->format == DXGI_FORMAT_B5G6R5_UNORM) ? 2 : 4;
   dims = VIDEO_SCALE_PACK(fb->width, fb->height);
   /* The loan is the size asked for, which history[0] need not be: a
    * core may push a window inside it, history[0] at the window's size */
   if (     !hist->handle
         || hist->desc.Format != d3d10->format)
      return false;

   if (     d3d10->sw_lend.dims   != dims
         || d3d10->sw_lend.format != d3d10->format)
   {
      D3D10_TEXTURE2D_DESC desc = hist->desc;
      d3d10_sw_lend_release(d3d10);
      desc.Width              = fb->width;
      desc.Height             = fb->height;
      desc.MipLevels          = 1;
      desc.ArraySize          = 1;
      desc.SampleDesc.Count   = 1;
      desc.SampleDesc.Quality = 0;
      desc.BindFlags          = 0;
      desc.MiscFlags          = 0;
      desc.Usage              = D3D10_USAGE_STAGING;
      /* Read as well: a core may read back what it rendered */
      desc.CPUAccessFlags     = D3D10_CPU_ACCESS_READ | D3D10_CPU_ACCESS_WRITE;
      for (k = 0; k < D3D10_SW_LEND_SLOTS; k++)
      {
         d3d10->device->lpVtbl->CreateTexture2D(d3d10->device, &desc,
               NULL, &d3d10->sw_lend.staging[k]);
         if (!d3d10->sw_lend.staging[k])
         {
            d3d10_sw_lend_release(d3d10);
            return false;
         }
      }
      d3d10->sw_lend.dims   = dims;
      d3d10->sw_lend.format = d3d10->format;
   }

   for (k = 1; k < D3D10_SW_LEND_SLOTS; k++)
   {
      unsigned slot = (d3d10->sw_lend.last + k) % D3D10_SW_LEND_SLOTS;
      unsigned bit  = 1u << slot;
      if (!(d3d10->sw_lend.mapped_bits & bit))
      {
         if (FAILED(d3d10->sw_lend.staging[slot]->lpVtbl->Map(
                     d3d10->sw_lend.staging[slot], 0,
                     D3D10_MAP_READ_WRITE, D3D10_MAP_FLAG_DO_NOT_WAIT,
                     &d3d10->sw_lend.mapped[slot])))
            continue;
         d3d10->sw_lend.mapped_bits |= bit;
      }
      if (d3d10->sw_lend.mapped[slot].RowPitch != fb->width * bpp)
         return false;
      fb->data         = d3d10->sw_lend.mapped[slot].pData;
      fb->pitch        = d3d10->sw_lend.mapped[slot].RowPitch;
      fb->format       = (bpp == 4)
         ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
      fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
      return true;
   }
   return false;
}

/* The slot @frame was rendered into, or -1 for a frame from anywhere
 * else; remembered as the one the cached frame may now point into.
 * The frame may be a window inside the slot, as a core cropping its
 * overscan pushes one: *x and *y say where it starts. */
static int d3d10_sw_lend_find(d3d10_video_t *d3d10, const void *frame,
      unsigned width, unsigned height, unsigned pitch,
      unsigned *x, unsigned *y)
{
   unsigned k;
   unsigned lend_w = VIDEO_SCALE_W(d3d10->sw_lend.dims);
   unsigned lend_h = VIDEO_SCALE_H(d3d10->sw_lend.dims);
   unsigned bpp    = (d3d10->sw_lend.format == DXGI_FORMAT_B5G6R5_UNORM)
      ? 2 : 4;
   if (!d3d10->sw_lend.mapped_bits || !width || !height)
      return -1;
   for (k = 0; k < D3D10_SW_LEND_SLOTS; k++)
   {
      const uint8_t *base;
      size_t off;
      if (     !(d3d10->sw_lend.mapped_bits & (1u << k))
            || d3d10->sw_lend.mapped[k].RowPitch != pitch)
         continue;
      base = (const uint8_t*)d3d10->sw_lend.mapped[k].pData;
      if ((const uint8_t*)frame < base)
         continue;
      off = (size_t)((const uint8_t*)frame - base);
      if (     off >= (size_t)pitch * lend_h
            || (off % pitch) % bpp
            || (off % pitch) / bpp + width  > lend_w
            || off / pitch         + height > lend_h)
         continue;
      *x = (unsigned)((off % pitch) / bpp);
      *y = (unsigned)(off / pitch);
      d3d10->sw_lend.last = k;
      return (int)k;
   }
   return -1;
}

/* A frame pushed from lent slot @slot into chain.history[0], copied
 * there on the GPU. Unmapped for the copy, so the cached frame, which
 * points into the slot, is retired: a redraw draws history[0] as it
 * stands. False when history[0] no longer takes it. */
static bool d3d10_sw_lend_push(d3d10_video_t *d3d10, int slot,
      unsigned x, unsigned y, unsigned width, unsigned height)
{
   D3D10_BOX box;
   d3d10_texture_t *hist = &d3d10->chain.history[0];
   if (     slot < 0
         || !hist->handle
         || hist->desc.Format != d3d10->sw_lend.format
         || hist->desc.Width  != width
         || hist->desc.Height != height)
      return false;
   box.left   = x;
   box.top    = y;
   box.front  = 0;
   box.right  = x + width;
   box.bottom = y + height;
   box.back   = 1;
   if (!video_driver_cached_frame_try_retire(d3d10->sw_lend.mapped[slot].pData,
            (size_t)d3d10->sw_lend.mapped[slot].RowPitch
               * VIDEO_SCALE_H(d3d10->sw_lend.dims)))
      return false;
   d3d10->sw_lend.staging[slot]->lpVtbl->Unmap(
         d3d10->sw_lend.staging[slot], 0);
   d3d10->sw_lend.mapped_bits &= ~(1u << slot);
   d3d10->device->lpVtbl->CopySubresourceRegion(d3d10->device,
         (D3D10Resource)hist->handle, 0, 0, 0, 0,
         (D3D10Resource)d3d10->sw_lend.staging[slot], 0, &box);
   return true;
}

static bool d3d10_init_shader(
      D3D10Device                     device,
      const char*                     src,
      size_t                          size,
      const void*                     src_name,
      LPCSTR                          vs_entry,
      LPCSTR                          ps_entry,
      LPCSTR                          gs_entry,
      const D3D10_INPUT_ELEMENT_DESC* input_element_descs,
      UINT                            num_elements,
      d3d10_shader_t*                 out)
{
   D3DBlob vs_code = NULL;
   D3DBlob ps_code = NULL;
   D3DBlob gs_code = NULL;

   bool success    = true;

   if (!src) /* LPCWSTR filename */
   {
      if (vs_entry && !d3d_compile_from_file((LPCWSTR)src_name, vs_entry, "vs_4_0", &vs_code))
         success = false;
      if (ps_entry && !d3d_compile_from_file((LPCWSTR)src_name, ps_entry, "ps_4_0", &ps_code))
         success = false;
      if (gs_entry && !d3d_compile_from_file((LPCWSTR)src_name, gs_entry, "gs_4_0", &gs_code))
         success = false;
   }
   else if (!src_name) /* immutable built-in program */
   {
      if (vs_entry && !d3d_builtin_shader_named(src, vs_entry, "vs_4_0", &vs_code))
         success = false;
      if (ps_entry && !d3d_builtin_shader_named(src, ps_entry, "ps_4_0", &ps_code))
         success = false;
      if (gs_entry && !d3d_builtin_shader_named(src, gs_entry, "gs_4_0", &gs_code))
         success = false;
   }
   else /* char array */
   {
      if (vs_entry && !d3d_compile(src, size, (LPCSTR)src_name, vs_entry, "vs_4_0", &vs_code))
         success = false;
      if (ps_entry && !d3d_compile(src, size, (LPCSTR)src_name, ps_entry, "ps_4_0", &ps_code))
         success = false;
      if (gs_entry && !d3d_compile(src, size, (LPCSTR)src_name, gs_entry, "gs_4_0", &gs_code))
         success = false;
   }


   if (ps_code)
      device->lpVtbl->CreatePixelShader(device,
            ps_code->lpVtbl->GetBufferPointer(ps_code),
            ps_code->lpVtbl->GetBufferSize(ps_code),
            &out->ps);

   if (gs_code)
      device->lpVtbl->CreateGeometryShader(
            device,
            gs_code->lpVtbl->GetBufferPointer(gs_code),
            gs_code->lpVtbl->GetBufferSize(gs_code),
            &out->gs);

   if (vs_code)
   {
      LPVOID buf_ptr  = vs_code->lpVtbl->GetBufferPointer(vs_code);
      SIZE_T buf_size = vs_code->lpVtbl->GetBufferSize(vs_code);
      device->lpVtbl->CreateVertexShader(device, buf_ptr, buf_size, &out->vs);
      if (input_element_descs)
         device->lpVtbl->CreateInputLayout(
               device, (D3D10_INPUT_ELEMENT_DESC*)input_element_descs,
               num_elements, buf_ptr, buf_size, &out->layout);
   }

   Release(vs_code);
   Release(ps_code);
   Release(gs_code);

   return success;
}

static const char d3d10_bloom_vs_program[] = "bloom_vs";
static const char d3d10_bloom_ps_program[] = "bloom_ps";
#include "../common/menu_ribbon_shader.h"

static void d3d10_bloom_free(d3d10_video_t *d3d10)
{
   unsigned i;
   for (i = 0; i < 2; i++)
      d3d10_release_texture(&d3d10->bloom.tex[i]);
   for (i = 0; i < MENU_BLOOM_PASSES; i++)
      Release(d3d10->bloom.params[i]);
   d3d10_release_shader(&d3d10->bloom.shader);
   Release(d3d10->bloom.blend);
   for (i = 0; i < 3; i++)
      d3d10_release_texture(&d3d10->blur.tex[i]);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      Release(d3d10->blur.params[i]);
   Release(d3d10->blur.still);
   Release(d3d10->blur.composite);
   Release(d3d10->blur.blend);
   Release(d3d10->blur.copy_view);
   Release(d3d10->blur.copy);
   Release(d3d10->blur.target_view);
   d3d10->blur.target_view = NULL;
   d3d10->blur.target_res  = NULL;
}

/* The glow's shader, which the blur draws with too */
static bool d3d10_bloom_shader(d3d10_video_t *d3d10)
{
   if (d3d10->bloom.shader.vs)
      return true;
   return d3d10_init_shader(d3d10->device, d3d10_bloom_vs_program,
            sizeof(d3d10_bloom_vs_program), NULL, "VSMain", NULL, NULL,
            NULL, 0, &d3d10->bloom.shader)
      && d3d10_init_shader(d3d10->device, d3d10_bloom_ps_program,
            sizeof(d3d10_bloom_ps_program), NULL, NULL, "PSMain", NULL,
            NULL, 0, &d3d10->bloom.shader)
      && d3d10->bloom.shader.vs && d3d10->bloom.shader.ps;
}

/* A constant buffer of four floats: immutable with @init, else for
 * UpdateSubresource */
static D3D10Buffer d3d10_blur_params(d3d10_video_t *d3d10,
      const float *init)
{
   D3D10_BUFFER_DESC desc;
   D3D10_SUBRESOURCE_DATA data;
   D3D10Buffer buf = NULL;
   desc.ByteWidth           = 4 * sizeof(float);
   desc.Usage               = init ? D3D10_USAGE_IMMUTABLE
                                   : D3D10_USAGE_DEFAULT;
   desc.BindFlags           = D3D10_BIND_CONSTANT_BUFFER;
   desc.CPUAccessFlags      = 0;
   desc.MiscFlags           = 0;
   data.pSysMem             = init;
   data.SysMemPitch         = 0;
   data.SysMemSlicePitch    = 0;
   if (FAILED(d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
               init ? &data : NULL, &buf)))
      return NULL;
   return buf;
}

/* One pass of the glow's shader into @rt over @dims */
static void d3d10_blur_draw(D3D10Device ctx,
      D3D10RenderTargetView rt, D3D10ShaderResourceView src,
      D3D10Buffer params, int x, int y, unsigned dims)
{
   D3D10ShaderResourceView empty = NULL;
   D3D10_VIEWPORT vp;
   vp.TopLeftX = (float)x;
   vp.TopLeftY = (float)y;
   vp.Width    = (float)VIDEO_SCALE_W(dims);
   vp.Height   = (float)VIDEO_SCALE_H(dims);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &empty);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rt, NULL);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &src);
   ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &params);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
   ctx->lpVtbl->Draw(ctx, 4, 0);
}

/* The images, the pass constants and the composite's blend: the blend
 * factor's colour darkens what is drawn, the composite's gain the
 * blurred image, which carries its alpha */
static bool d3d10_blur_images(d3d10_video_t *d3d10, unsigned blur_size)
{
   static const float still[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];
   UINT support = 0;
   DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
   UINT required = D3D10_FORMAT_SUPPORT_RENDER_TARGET
      | D3D10_FORMAT_SUPPORT_SHADER_SAMPLE;
   unsigned i;
   if (!d3d10->blur.blend)
   {
      D3D10_BLEND_DESC blend;
      d3d10->blend_disable->lpVtbl->GetDesc(d3d10->blend_disable, &blend);
      blend.BlendEnable[0] = TRUE;
      blend.SrcBlend       = D3D10_BLEND_ONE;
      blend.DestBlend      = D3D10_BLEND_INV_BLEND_FACTOR;
      blend.BlendOp        = D3D10_BLEND_OP_ADD;
      blend.SrcBlendAlpha  = D3D10_BLEND_ZERO;
      blend.DestBlendAlpha = D3D10_BLEND_ONE;
      blend.BlendOpAlpha   = D3D10_BLEND_OP_ADD;
      if (     FAILED(d3d10->device->lpVtbl->CreateBlendState(d3d10->device,
                  &blend, &d3d10->blur.blend))
            || !(d3d10->blur.still     = d3d10_blur_params(d3d10, still))
            || !(d3d10->blur.composite = d3d10_blur_params(d3d10, NULL)))
         return false;
   }
   if (SUCCEEDED(d3d10->device->lpVtbl->CheckFormatSupport(d3d10->device,
               DXGI_FORMAT_R16G16B16A16_FLOAT, &support))
         && (support & required) == required)
      format = DXGI_FORMAT_R16G16B16A16_FLOAT;
   for (i = 0; i < 3; i++)
   {
      d3d10_texture_t *t = &d3d10->blur.tex[i];
      unsigned d         = i == MENU_BLUR_COPY
         ? MENU_BLUR_COPY_DIMS(blur_size) : blur_size;
      d3d10_release_texture(t);
      memset(t, 0, sizeof(*t));
      t->desc.Width     = VIDEO_SCALE_W(d);
      t->desc.Height    = VIDEO_SCALE_H(d);
      t->desc.Format    = format;
      t->desc.Usage     = D3D10_USAGE_DEFAULT;
      t->desc.BindFlags = D3D10_BIND_RENDER_TARGET;
      d3d10_init_texture(d3d10->device, t);
      if (!t->view || !t->rt_view)
         return false;
   }
   menu_blur_plan(plan, blur_size);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
   {
      Release(d3d10->blur.params[i]);
      if (!(d3d10->blur.params[i] = d3d10_blur_params(d3d10,
                  plan[i].params)))
         return false;
   }
   d3d10->blur.dims = blur_size;
   return true;
}

/* A copy of the rect, for a target that cannot be sampled or is not
 * covered whole: its format, as a view of it reads it */
static D3D10ShaderResourceView d3d10_blur_copy(d3d10_video_t *d3d10,
      D3D10Texture2D src, const D3D10_TEXTURE2D_DESC *src_desc,
      DXGI_FORMAT view_format, int x0, int y0, unsigned dims)
{
   D3D10Device ctx = d3d10->device;
   D3D10_BOX box;
   if (     dims != d3d10->blur.copy_dims
         || src_desc->Format != d3d10->blur.copy_format)
   {
      D3D10_TEXTURE2D_DESC desc;
      D3D10_SHADER_RESOURCE_VIEW_DESC view;
      Release(d3d10->blur.copy_view);
      Release(d3d10->blur.copy);
      d3d10->blur.copy_dims = 0;
      desc.Width              = VIDEO_SCALE_W(dims);
      desc.Height             = VIDEO_SCALE_H(dims);
      desc.MipLevels          = 1;
      desc.ArraySize          = 1;
      desc.Format             = src_desc->Format;
      desc.SampleDesc.Count   = 1;
      desc.SampleDesc.Quality = 0;
      desc.Usage              = D3D10_USAGE_DEFAULT;
      desc.BindFlags          = D3D10_BIND_SHADER_RESOURCE;
      desc.CPUAccessFlags     = 0;
      desc.MiscFlags          = 0;
      view.Format                    = view_format;
      view.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
      view.Texture2D.MostDetailedMip = 0;
      view.Texture2D.MipLevels       = 1;
      if (     FAILED(d3d10->device->lpVtbl->CreateTexture2D(d3d10->device,
                  &desc, NULL, &d3d10->blur.copy))
            || FAILED(d3d10->device->lpVtbl->CreateShaderResourceView(
                  d3d10->device, (D3D10Resource)d3d10->blur.copy, &view,
                  &d3d10->blur.copy_view)))
         return NULL;
      d3d10->blur.copy_dims   = dims;
      d3d10->blur.copy_format = src_desc->Format;
   }
   box.left   = (UINT)x0;
   box.top    = (UINT)y0;
   box.front  = 0;
   box.right  = (UINT)x0 + VIDEO_SCALE_W(dims);
   box.bottom = (UINT)y0 + VIDEO_SCALE_H(dims);
   box.back   = 1;
   ctx->lpVtbl->CopySubresourceRegion(ctx,
         (D3D10Resource)d3d10->blur.copy, 0, 0, 0, 0,
         (D3D10Resource)src, 0, &box);
   d3d10->blur.copy_view->lpVtbl->AddRef(d3d10->blur.copy_view);
   return d3d10->blur.copy_view;
}

static bool gfx_display_d3d10_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   D3D10Device ctx;
   D3D10RenderTargetView target = NULL;
   D3D10DepthStencilView depth  = NULL;
   D3D10ShaderResourceView src  = NULL;
   D3D10ShaderResourceView empty = NULL;
   D3D10Resource res            = NULL;
   D3D10Texture2D tex           = NULL;
   D3D10RasterizerState raster  = NULL;
   D3D10_RECT scissor;
   D3D10BlendState blend_state  = NULL;
   D3D10_TEXTURE2D_DESC desc;
   D3D10_RENDER_TARGET_VIEW_DESC rt_desc;
   D3D10_VIEWPORT viewport;
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];
   FLOAT blend_factor[4];
   UINT sample_mask, count = 1;
   float params[4], c;
   unsigned i, blur_size, rect;
   int x0, y0, x1, y1;
   bool ok = false;
   if (!d3d10 || d3d10->blur.failed)
      return false;
   ctx = d3d10->device;
   ctx->lpVtbl->OMGetRenderTargets(ctx, 1, &target, &depth);
   if (!target)
      goto end;
   target->lpVtbl->GetResource(target, &res);
   target->lpVtbl->GetDesc(target, &rt_desc);
   if (     !res || rt_desc.ViewDimension != D3D10_RTV_DIMENSION_TEXTURE2D
         || FAILED(res->lpVtbl->QueryInterface(res,
               uuidof(ID3D10Texture2D), (void**)&tex)))
      goto end;
   tex->lpVtbl->GetDesc(tex, &desc);
   if (desc.SampleDesc.Count > 1)
      goto end;
   /* Clipped to the output and the target; nothing left, nothing to
    * blur */
   x0 = x < 0 ? 0 : x;
   y0 = y < 0 ? 0 : y;
   x1 = x + (int)VIDEO_SCALE_W(dims);
   y1 = y + (int)VIDEO_SCALE_H(dims);
   if (x1 > (int)VIDEO_SCALE_W(video_dims)) x1 = (int)VIDEO_SCALE_W(video_dims);
   if (y1 > (int)VIDEO_SCALE_H(video_dims)) y1 = (int)VIDEO_SCALE_H(video_dims);
   if (x1 > (int)desc.Width)                x1 = (int)desc.Width;
   if (y1 > (int)desc.Height)               y1 = (int)desc.Height;
   if (x1 - x0 < 8 || y1 - y0 < 8)
      goto end;
   rect  = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
   blur_size = menu_blur_dims(rect);
   if (     !d3d10_bloom_shader(d3d10)
         || (blur_size != d3d10->blur.dims && !d3d10_blur_images(d3d10, blur_size)))
   {
      d3d10->blur.failed = true;
      goto end;
   }
   /* The target read in place where it can be, the whole of it */
   if (     (desc.BindFlags & D3D10_BIND_SHADER_RESOURCE)
         && !x0 && !y0
         && (UINT)x1 == desc.Width && (UINT)y1 == desc.Height)
   {
      if (res != d3d10->blur.target_res || !d3d10->blur.target_view)
      {
         D3D10_SHADER_RESOURCE_VIEW_DESC view;
         view.Format                    = rt_desc.Format;
         view.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
         view.Texture2D.MostDetailedMip = rt_desc.Texture2D.MipSlice;
         view.Texture2D.MipLevels       = 1;
         Release(d3d10->blur.target_view);
         d3d10->blur.target_view = NULL;
         d3d10->blur.target_res  = NULL;
         if (SUCCEEDED(d3d10->device->lpVtbl->CreateShaderResourceView(
                     d3d10->device, res, &view, &d3d10->blur.target_view)))
            d3d10->blur.target_res = res;
      }
      if ((src = d3d10->blur.target_view))
         src->lpVtbl->AddRef(src);
   }
   if (!src && !(src = d3d10_blur_copy(d3d10, tex, &desc, rt_desc.Format,
               x0, y0, rect)))
      goto end;

   ctx->lpVtbl->RSGetViewports(ctx, &count, &viewport);
   ctx->lpVtbl->RSGetState(ctx, &raster);
   ctx->lpVtbl->RSGetScissorRects(ctx, &count, &scissor);
   ctx->lpVtbl->OMGetBlendState(ctx, &blend_state, blend_factor,
         &sample_mask);
   {
      D3D10_RECT wide = {0, 0, 0x7fff, 0x7fff};
      ctx->lpVtbl->RSSetScissorRects(ctx, 1, &wide);
   }
   ctx->lpVtbl->IASetInputLayout(ctx, NULL);
   ctx->lpVtbl->IASetPrimitiveTopology(ctx,
         D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   ctx->lpVtbl->VSSetShader(ctx, d3d10->bloom.shader.vs);
   ctx->lpVtbl->PSSetShader(ctx, d3d10->bloom.shader.ps);
   ctx->lpVtbl->GSSetShader(ctx, NULL);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
         &d3d10->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d10->blend_disable, NULL,
         D3D10_DEFAULT_SAMPLE_MASK);

   /* Halved at the copy's texel centres, a 2x2 average; then the
    * blur's passes */
   d3d10_blur_draw(ctx, d3d10->blur.tex[MENU_BLUR_COPY].rt_view, src,
         d3d10->blur.still, 0, 0, MENU_BLUR_COPY_DIMS(blur_size));
   menu_blur_plan(plan, blur_size);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      d3d10_blur_draw(ctx, d3d10->blur.tex[plan[i].dst].rt_view,
            d3d10->blur.tex[plan[i].src].view, d3d10->blur.params[i],
            0, 0, blur_size);

   /* Back over the rect: the gain darkens the blurred image and fades
    * it in, the blend factor darkens what it is faded over -
    * blurred * (1 - dim) * alpha + drawn * (1 - alpha) * (1 - dim) */
   params[0] = params[1] = params[2] = 0.0f;
   params[3] = (1.0f - dim) * alpha;
   ctx->lpVtbl->UpdateSubresource(ctx, (D3D10Resource)d3d10->blur.composite,
         0, NULL, params, 0, 0);
   c = 1.0f - (1.0f - alpha) * (1.0f - dim);
   {
      FLOAT factor[4];
      factor[0] = factor[1] = factor[2] = factor[3] = c;
      ctx->lpVtbl->OMSetBlendState(ctx, d3d10->blur.blend, factor,
            D3D10_DEFAULT_SAMPLE_MASK);
   }
   d3d10_blur_draw(ctx, target, d3d10->blur.tex[0].view,
         d3d10->blur.composite, x0, y0, rect);

   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &empty);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &target, depth);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &viewport);
   ctx->lpVtbl->RSSetState(ctx, raster);
   ctx->lpVtbl->RSSetScissorRects(ctx, 1, &scissor);
   ctx->lpVtbl->OMSetBlendState(ctx, blend_state, blend_factor, sample_mask);
   ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d10->ubo);
   /* Back to what the quads after it draw with: they bind none of it
    * themselves, and the message box over the blur is drawn next */
   ctx->lpVtbl->VSSetConstantBuffers(ctx, 0, 1, &d3d10->ubo);
   d3d10_set_shader(ctx, &d3d10->sprites.shader);
   {
      UINT stride = sizeof(d3d10_sprite_t);
      UINT offset = 0;
      ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1,
            (D3D10Buffer* const)&d3d10->sprites.vbo, &stride, &offset);
   }
   ctx->lpVtbl->IASetPrimitiveTopology(ctx,
         D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
   ok = true;
end:
   Release(src);
   Release(raster);
   Release(blend_state);
   Release(tex);
   Release(res);
   Release(target);
   Release(depth);
   return ok;
}


static unsigned gfx_display_d3d10_bloom_begin(void *data, unsigned dims,
      bool defer)
{
   static const float clear[4] = {0, 0, 0, 0};
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   D3D10Device ctx;
   D3D10_VIEWPORT vp;
   unsigned i, bloom_dims = menu_bloom_dims(dims);
   UINT count = 1;
   (void)defer;
   if (!d3d10 || !bloom_dims || d3d10->bloom.failed)
      return 0;
   ctx = d3d10->device;
   if (!d3d10->bloom.blend)
   {
      D3D10_BLEND_DESC blend;
      if (!d3d10_bloom_shader(d3d10))
         goto error;
      d3d10->blend_ribbon->lpVtbl->GetDesc(d3d10->blend_ribbon, &blend);
      blend.SrcBlend      = D3D10_BLEND_ONE;
      blend.SrcBlendAlpha = D3D10_BLEND_ZERO;
      blend.DestBlendAlpha = D3D10_BLEND_ONE;
      if (FAILED(d3d10->device->lpVtbl->CreateBlendState(d3d10->device,
                  &blend, &d3d10->bloom.blend)))
         goto error;
   }
   if (bloom_dims != d3d10->bloom.dims)
   {
      UINT support = 0;
      DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
      UINT required = D3D10_FORMAT_SUPPORT_RENDER_TARGET
         | D3D10_FORMAT_SUPPORT_SHADER_SAMPLE | D3D10_FORMAT_SUPPORT_BLENDABLE;
      if (SUCCEEDED(d3d10->device->lpVtbl->CheckFormatSupport(d3d10->device,
                  DXGI_FORMAT_R16G16B16A16_FLOAT, &support))
            && (support & required) == required)
         format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      for (i = 0; i < 2; i++)
      {
         d3d10_texture_t *t = &d3d10->bloom.tex[i];
         d3d10_release_texture(t);
         memset(t, 0, sizeof(*t));
         t->desc.Width     = VIDEO_SCALE_W(bloom_dims);
         t->desc.Height    = VIDEO_SCALE_H(bloom_dims);
         t->desc.Format    = format;
         t->desc.Usage     = D3D10_USAGE_DEFAULT;
         t->desc.BindFlags = D3D10_BIND_RENDER_TARGET;
         d3d10_init_texture(d3d10->device, t);
         if (!t->view || !t->rt_view)
            goto error;
      }
      d3d10->bloom.passes = menu_bloom_plan(d3d10->bloom.plan, bloom_dims,
            format == DXGI_FORMAT_R16G16B16A16_FLOAT);
      for (i = 0; i < MENU_BLOOM_PASSES; i++)
      {
         D3D10_BUFFER_DESC desc;
         D3D10_SUBRESOURCE_DATA init;
         Release(d3d10->bloom.params[i]);
         d3d10->bloom.params[i] = NULL;
         if (i >= d3d10->bloom.passes)
            continue;
         desc.ByteWidth           = sizeof(d3d10->bloom.plan[i].params);
         desc.Usage               = D3D10_USAGE_IMMUTABLE;
         desc.BindFlags           = D3D10_BIND_CONSTANT_BUFFER;
         desc.CPUAccessFlags      = 0;
         desc.MiscFlags           = 0;
         init.pSysMem             = d3d10->bloom.plan[i].params;
         init.SysMemPitch         = 0;
         init.SysMemSlicePitch    = 0;
         if (FAILED(d3d10->device->lpVtbl->CreateBuffer(d3d10->device,
                     &desc, &init, &d3d10->bloom.params[i])))
            goto error;
      }
      d3d10->bloom.dims = bloom_dims;
   }
   ctx->lpVtbl->OMGetRenderTargets(ctx, 1, &d3d10->bloom.target,
         &d3d10->bloom.depth);
   ctx->lpVtbl->RSGetViewports(ctx, &count, &d3d10->bloom.viewport);
   ctx->lpVtbl->RSGetState(ctx, &d3d10->bloom.raster);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &d3d10->bloom.tex[0].rt_view, NULL);
   {
      D3D10_RECT sc = {0, 0, 0x7fff, 0x7fff};
      ctx->lpVtbl->RSGetScissorRects(ctx, &count, &d3d10->bloom.scissor);
      ctx->lpVtbl->RSSetScissorRects(ctx, 1, &sc);
   }
   vp.TopLeftX = vp.TopLeftY = 0;
   vp.Width    = VIDEO_SCALE_W(bloom_dims);
   vp.Height   = VIDEO_SCALE_H(bloom_dims);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
   ctx->lpVtbl->ClearRenderTargetView(ctx, d3d10->bloom.tex[0].rt_view, clear);
   return bloom_dims;
error:
   d3d10->bloom.failed = true;
   return 0;
}

static void gfx_display_d3d10_bloom_end(void *data, unsigned dims,
      bool defer)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   D3D10Device ctx = d3d10->device;
   D3D10ShaderResourceView empty = NULL;
   unsigned i;
   (void)dims;
   (void)defer;
   ctx->lpVtbl->IASetInputLayout(ctx, NULL);
   ctx->lpVtbl->VSSetShader(ctx, d3d10->bloom.shader.vs);
   ctx->lpVtbl->PSSetShader(ctx, d3d10->bloom.shader.ps);
   ctx->lpVtbl->GSSetShader(ctx, NULL);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
         &d3d10->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   ctx->lpVtbl->IASetPrimitiveTopology(ctx, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   for (i = 0; i < d3d10->bloom.passes; i++)
   {
      const menu_bloom_pass_t *pass = &d3d10->bloom.plan[i];
      D3D10RenderTargetView target  = pass->dst == MENU_BLOOM_OUTPUT
         ? d3d10->bloom.target : d3d10->bloom.tex[pass->dst].rt_view;
      ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d10->bloom.params[i]);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &empty);
      ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &target, NULL);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1,
            &d3d10->bloom.tex[pass->src].view);
      ctx->lpVtbl->OMSetBlendState(ctx,
            pass->add ? d3d10->bloom.blend : d3d10->blend_disable,
            NULL, D3D10_DEFAULT_SAMPLE_MASK);
      if (pass->dst == MENU_BLOOM_OUTPUT)
         ctx->lpVtbl->RSSetViewports(ctx, 1, &d3d10->bloom.viewport);
      else
      {
         D3D10_VIEWPORT vp = d3d10->bloom.viewport;
         vp.TopLeftX = vp.TopLeftY = 0;
         vp.Width = VIDEO_SCALE_W(d3d10->bloom.dims);
         vp.Height = VIDEO_SCALE_H(d3d10->bloom.dims);
         ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
      }
      ctx->lpVtbl->Draw(ctx, 4, 0);
   }
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &empty);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &d3d10->bloom.target, d3d10->bloom.depth);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &d3d10->bloom.viewport);
   ctx->lpVtbl->RSSetState(ctx, d3d10->bloom.raster);
   ctx->lpVtbl->RSSetScissorRects(ctx, 1, &d3d10->bloom.scissor);
   ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d10->ubo);
   Release(d3d10->bloom.target);
   Release(d3d10->bloom.depth);
   Release(d3d10->bloom.raster);
}

/*
 * DISPLAY DRIVER
 */

static void gfx_display_d3d10_blend_begin(void *data)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;
   d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
         d3d10->blend_enable,
         NULL, D3D10_DEFAULT_SAMPLE_MASK);
}

static void gfx_display_d3d10_blend_end(void *data)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;
   d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
         d3d10->blend_disable,
         NULL, D3D10_DEFAULT_SAMPLE_MASK);
}

/* Compiles a menu effect the menu driver installed, from its SM4 HLSL.
 * Runs on the drawing thread, when the first effect is drawn, for every
 * effect installed so far. NULL when it will not compile; the effect is
 * then not drawn, and not tried again until the driver is remade. */
static void *gfx_display_d3d10_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   static const D3D10_INPUT_ELEMENT_DESC mesh_desc[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
   };
   static const D3D10_INPUT_ELEMENT_DESC quad_desc[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,
         0, offsetof(d3d10_vertex_t, position), D3D10_INPUT_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,
         0, offsetof(d3d10_vertex_t, texcoord), D3D10_INPUT_PER_VERTEX_DATA, 0 },
   };
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   struct d3d10_effect *fx;
   bool mesh;
   if (     !d3d10 || !desc || !desc->d3d_program
         || d3d10->effect_count >= countof(d3d10->effects))
      return NULL;
   fx   = &d3d10->effects[d3d10->effect_count];
   mesh = (desc->flags & GFX_EFFECT_MESH) != 0;
   memset(&fx->shader, 0, sizeof(fx->shader));
   if (!d3d10_init_shader(d3d10->device, desc->d3d_program,
            strlen(desc->d3d_program), NULL, "VSMain", "PSMain", NULL,
            mesh ? mesh_desc : quad_desc,
            mesh ? countof(mesh_desc) : countof(quad_desc),
            &fx->shader))
   {
      d3d10_release_shader(&fx->shader);
      return NULL;
   }
   fx->flags = desc->flags;
   d3d10->effect_count++;
   return fx;
}

static void gfx_display_d3d10_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   UINT offset = 0, stride = 0;
   d3d10_texture_t *texture;
   bool mask;
   int vertex_count        = 1;
   d3d10_video_t* d3d10    = (d3d10_video_t*)data;

   if (!d3d10 || !draw)
      return;

   switch (draw->effect ? 1 : 0)
   {
      case 1:
         d3d10_set_shader(d3d10->device,
               &((struct d3d10_effect*)draw->effect)->shader);
         d3d10->device->lpVtbl->Draw(d3d10->device,
               draw->coords->vertices, 0);
         d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
               d3d10->blend_enable,
               NULL, D3D10_DEFAULT_SAMPLE_MASK);
         d3d10_set_shader(d3d10->device, &d3d10->sprites.shader);
         stride = sizeof(d3d10_sprite_t);
         d3d10->device->lpVtbl->IASetVertexBuffers(
               d3d10->device, 0, 1, (D3D10Buffer* const)&d3d10->sprites.vbo,
               &stride, &offset);
         d3d10->device->lpVtbl->IASetPrimitiveTopology(d3d10->device,
               D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
         return;
      default:
         break;
   }

   if (draw->coords->vertex && draw->coords->tex_coord && draw->coords->color)
      vertex_count = draw->coords->vertices;

   if (     (!(d3d10->flags & D3D10_ST_FLAG_SPRITES_ENABLE))
         || (vertex_count > d3d10->sprites.capacity))
      return;

   if (d3d10->sprites.offset + vertex_count > d3d10->sprites.capacity)
      d3d10->sprites.offset = 0;

   {
      void*           mapped_vbo = NULL;
      d3d10_sprite_t* sprite     = NULL;
      D3D10_MAP       map_type   = (d3d10->sprites.offset == 0)
         ? D3D10_MAP_WRITE_DISCARD
         : D3D10_MAP_WRITE_NO_OVERWRITE;

      d3d10->sprites.vbo->lpVtbl->Map(d3d10->sprites.vbo,
            map_type, 0,
            (void**)&mapped_vbo);

      if (!mapped_vbo)
      {
         d3d10->sprites.vbo->lpVtbl->Unmap(d3d10->sprites.vbo);
         return;
      }

      sprite = (d3d10_sprite_t*)mapped_vbo + d3d10->sprites.offset;

      if (vertex_count == 1)
      {
         sprite->pos.x       = VIDEO_POS_X(draw->pos) / (float)d3d10->viewport.Width;
         sprite->pos.y       =
               (float)VIDEO_POS_FLIP_Y(d3d10->viewport.Height, draw->pos, draw->dims)
               / (float)d3d10->viewport.Height;
         sprite->pos.w       = VIDEO_SCALE_W(draw->dims)  / (float)d3d10->viewport.Width;
         sprite->pos.h       = VIDEO_SCALE_H(draw->dims) / (float)d3d10->viewport.Height;

         sprite->coords.u    = 0.0f;
         sprite->coords.v    = 0.0f;
         sprite->coords.w    = 1.0f;
         sprite->coords.h    = 1.0f;

         if (draw->scale_factor)
            sprite->params.scaling = draw->scale_factor;
         else
            sprite->params.scaling = 1.0f;

         sprite->params.rotation   = draw->rotation;

         sprite->colors[3]         = DXGI_COLOR_RGBA(
               0xFF * draw->coords->color[0], 0xFF * draw->coords->color[1],
               0xFF * draw->coords->color[2], 0xFF * draw->coords->color[3]);
         sprite->colors[2]         = DXGI_COLOR_RGBA(
               0xFF * draw->coords->color[4], 0xFF * draw->coords->color[5],
               0xFF * draw->coords->color[6], 0xFF * draw->coords->color[7]);
         sprite->colors[1]         = DXGI_COLOR_RGBA(
               0xFF * draw->coords->color[8], 0xFF * draw->coords->color[9],
               0xFF * draw->coords->color[10], 0xFF * draw->coords->color[11]);
         sprite->colors[0]         = DXGI_COLOR_RGBA(
               0xFF * draw->coords->color[12], 0xFF * draw->coords->color[13],
               0xFF * draw->coords->color[14], 0xFF * draw->coords->color[15]);
      }
      else
      {
         int i;
         const float* vertex    = draw->coords->vertex;
         const float* tex_coord = draw->coords->tex_coord;
         const float* color     = draw->coords->color;

         for (i = 0; i < vertex_count; i++)
         {
            d3d10_vertex_t* v = (d3d10_vertex_t*)sprite;
            v->position[0]    = *vertex++;
            v->position[1]    = *vertex++;
            v->texcoord[0]    = *tex_coord++;
            v->texcoord[1]    = *tex_coord++;
            v->color[0]       = *color++;
            v->color[1]       = *color++;
            v->color[2]       = *color++;
            v->color[3]       = *color++;

            sprite++;
         }

         d3d10_set_shader(d3d10->device,
               &d3d10->shaders[VIDEO_SHADER_STOCK_BLEND]);
         d3d10->device->lpVtbl->IASetPrimitiveTopology(d3d10->device,
               D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      }

      d3d10->sprites.vbo->lpVtbl->Unmap(d3d10->sprites.vbo);
   }

   texture = draw->texture ? (d3d10_texture_t*)draw->texture : &d3d10->sprites.white;
   d3d10_set_texture_and_sampler(d3d10->device, 0, texture);
   mask = texture->menu_mask;
   if (mask)
      d3d10->device->lpVtbl->PSSetShader(d3d10->device, d3d10->sprites.mask_ps);
   else if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC
         && vertex_count == 1 && d3d10->sprites.shader_plastic.ps)
      d3d10->device->lpVtbl->PSSetShader(d3d10->device,
            d3d10->sprites.shader_plastic.ps);

   d3d10->device->lpVtbl->Draw(d3d10->device, vertex_count,
         d3d10->sprites.offset);
   d3d10->sprites.offset += vertex_count;
   if (mask || (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC && vertex_count == 1))
      d3d10->device->lpVtbl->PSSetShader(d3d10->device, d3d10->sprites.shader.ps);

   if (vertex_count > 1)
   {
      d3d10_set_shader(d3d10->device, &d3d10->sprites.shader);
      d3d10->device->lpVtbl->IASetPrimitiveTopology(d3d10->device,
            D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
   }
}

/* The slot whose buffers hold @mesh, made the first time it is drawn;
 * -1 when they cannot be had, and the mesh is streamed */
static int d3d10_mesh_slot(d3d10_video_t *d3d10,
      const gfx_display_mesh_t *mesh)
{
   D3D10_BUFFER_DESC desc;
   D3D10_SUBRESOURCE_DATA data;
   uint64_t oldest = (uint64_t)-1;
   int slot        = -1;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(d3d10->meshes); i++)
   {
      if (d3d10->meshes[i].vbo && d3d10->meshes[i].id == mesh->id)
         return (int)i;
      if (!d3d10->meshes[i].vbo)
      {
         if (slot < 0 || d3d10->meshes[slot].vbo)
            slot = (int)i;
      }
      else if ((slot < 0 || d3d10->meshes[slot].vbo)
            && d3d10->meshes[i].last_draw < oldest)
      {
         oldest = d3d10->meshes[i].last_draw;
         slot   = (int)i;
      }
   }
   if (slot < 0)
      return -1;
   Release(d3d10->meshes[slot].vbo);
   Release(d3d10->meshes[slot].ibo);
   d3d10->meshes[slot].id = 0;

   desc.Usage            = D3D10_USAGE_IMMUTABLE;
   desc.ByteWidth        = mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t);
   desc.BindFlags        = D3D10_BIND_VERTEX_BUFFER;
   desc.CPUAccessFlags   = 0;
   desc.MiscFlags        = 0;
   data.pSysMem          = mesh->vertices;
   data.SysMemPitch      = 0;
   data.SysMemSlicePitch = 0;
   if (FAILED(d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc, &data,
               &d3d10->meshes[slot].vbo)))
   {
      d3d10->meshes[slot].vbo = NULL;
      return -1;
   }
   if (mesh->indices)
   {
      desc.ByteWidth = mesh->index_count * sizeof(uint16_t);
      desc.BindFlags = D3D10_BIND_INDEX_BUFFER;
      data.pSysMem   = mesh->indices;
      if (FAILED(d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc, &data,
                  &d3d10->meshes[slot].ibo)))
      {
         d3d10->meshes[slot].ibo = NULL;
         Release(d3d10->meshes[slot].vbo);
         return -1;
      }
   }
   d3d10->meshes[slot].id = mesh->id;
   return slot;
}

/* Discard renames the upload store; no vertex expansion or staging copy. */
static bool d3d10_mesh_stream_fill(d3d10_video_t *d3d10,
      const gfx_display_mesh_t *mesh)
{
   const gfx_display_mesh_stream_t *stream = (const gfx_display_mesh_stream_t*)mesh->vertices;
   D3D10_BUFFER_DESC desc;
   unsigned capacity = gfx_display_mesh_stream_capacity_for(mesh->vertex_count);
   bool written;
   void *mapped = NULL;
   if (!capacity) return false;
   if (d3d10->mesh_stream_capacity < mesh->vertex_count)
   {
      D3D10Buffer buffer = NULL;
      memset(&desc, 0, sizeof(desc));
      desc.Usage = D3D10_USAGE_DYNAMIC;
      desc.ByteWidth = capacity * sizeof(gfx_display_mesh_vertex_t);
      desc.BindFlags = D3D10_BIND_VERTEX_BUFFER;
      desc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
      if (FAILED(d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc, NULL, &buffer))) return false;
      Release(d3d10->mesh_stream);
      d3d10->mesh_stream = buffer;
      d3d10->mesh_stream_capacity = capacity;
   }
   if (FAILED(d3d10->mesh_stream->lpVtbl->Map(d3d10->mesh_stream,
               D3D10_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped) return false;
   written = gfx_display_mesh_stream_fill(stream, mesh->vertex_count,
         (gfx_display_mesh_vertex_t*)mapped);
   d3d10->mesh_stream->lpVtbl->Unmap(d3d10->mesh_stream);
   return written;
}

static bool gfx_display_d3d10_mesh_draw_static(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   /* The vertex stage's constant buffer, written where it is mapped */
   struct mesh_ubo
   {
      math_matrix_4x4 mvp;
      float tint[4];
      float music[8];
   } *ubo;
   void *mapped             = NULL;
   D3D10BlendState blend    = NULL;
   FLOAT blend_factor[4];
   UINT sample_mask         = 0;
   UINT stride              = sizeof(gfx_display_mesh_vertex_t);
   UINT offset              = 0;
   d3d10_video_t *d3d10     = (d3d10_video_t*)data;
   d3d10_texture_t *tex;
   D3D10Device dev;
   int slot = -1;
   D3D10Buffer vbo;
   d3d10_shader_t *shader;

   (void)video_dims;
   if (!d3d10 || !mesh || !d3d10->mesh_ubo) return false;
   shader = mesh->music ? &d3d10->music_shader : &d3d10->mesh_shader;
   if (!shader->vs || !shader->ps) return false;
   tex = texture ? (d3d10_texture_t*)texture : &d3d10->sprites.white;
   if (!mesh->id)
   {
      if (!d3d10_mesh_stream_fill(d3d10, mesh)) return false;
      vbo = d3d10->mesh_stream;
   }
   else
   {
      if ((slot = d3d10_mesh_slot(d3d10, mesh)) < 0) return false;
      d3d10->meshes[slot].last_draw = ++d3d10->mesh_draws;
      vbo = d3d10->meshes[slot].vbo;
   }
   dev = d3d10->device;

   /* Through the same MVP the quads go through, so the display's 0..1
    * space lands where theirs does */
   if (FAILED(d3d10->mesh_ubo->lpVtbl->Map(d3d10->mesh_ubo,
               D3D10_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped)
      return false;
   ubo = (struct mesh_ubo*)mapped;
   video_mvp_unit_mesh(ubo->mvp.data, mvp, 0);
   memcpy(ubo->tint, tint, sizeof(ubo->tint));
   memset(ubo->music, 0, sizeof(ubo->music));
   if (mesh->music)
   {
      memcpy(ubo->music, mesh->music, sizeof(ubo->music));
      ubo->music[7] = tex->desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? 1.0f : 0.0f;
   }
   d3d10->mesh_ubo->lpVtbl->Unmap(d3d10->mesh_ubo);

   /* Meshes are drawn blended, as every driver draws them */
   dev->lpVtbl->OMGetBlendState(dev, &blend, blend_factor, &sample_mask);
   dev->lpVtbl->OMSetBlendState(dev, d3d10->blend_enable, NULL,
         D3D10_DEFAULT_SAMPLE_MASK);

   d3d10_set_shader(dev, shader);
   dev->lpVtbl->VSSetConstantBuffers(dev, 0, 1, &d3d10->mesh_ubo);
   d3d10_set_texture_and_sampler(dev, 0, tex);
   if (mesh->music)
   {
      dev->lpVtbl->VSSetShaderResources(dev, 0, 1, &tex->view);
      dev->lpVtbl->VSSetSamplers(dev, 0, 1, (D3D10SamplerState*)&tex->sampler);
   }
   dev->lpVtbl->IASetVertexBuffers(dev, 0, 1,
         (D3D10Buffer* const)&vbo, &stride, &offset);
   dev->lpVtbl->IASetPrimitiveTopology(dev,
         mesh->topology == GFX_MESH_TRIANGLE_STRIP
         ? D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
         : D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   if (mesh->id && mesh->indices)
   {
      dev->lpVtbl->IASetIndexBuffer(dev, d3d10->meshes[slot].ibo,
            DXGI_FORMAT_R16_UINT, 0);
      dev->lpVtbl->DrawIndexed(dev, mesh->index_count, 0, 0);
   }
   else
      dev->lpVtbl->Draw(dev, mesh->vertex_count, 0);

   if (mesh->music)
   {
      D3D10ShaderResourceView empty = NULL;
      dev->lpVtbl->VSSetShaderResources(dev, 0, 1, &empty);
   }
   /* Back to what the quads after this one draw with */
   dev->lpVtbl->OMSetBlendState(dev, blend, blend_factor, sample_mask);
   Release(blend);
   dev->lpVtbl->VSSetConstantBuffers(dev, 0, 1, &d3d10->ubo);
   d3d10_set_shader(dev, &d3d10->sprites.shader);
   stride = sizeof(d3d10_sprite_t);
   dev->lpVtbl->IASetVertexBuffers(dev, 0, 1,
         (D3D10Buffer* const)&d3d10->sprites.vbo, &stride, &offset);
   dev->lpVtbl->IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
   return true;
}
static bool gfx_display_d3d10_mesh_draw(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   if (!mesh) return false;
   return gfx_display_d3d10_mesh_draw_static(data, video_dims, mesh, mvp, texture, tint);
}


static void gfx_display_d3d10_draw_pipeline(gfx_display_ctx_draw_t* draw,
      gfx_display_t *p_disp,
      void *data, unsigned video_dims)
{
   UINT stride = 0, offset   = 0;
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;
   const struct d3d10_effect *fx;

   if (!d3d10 || !draw || !(fx = (const struct d3d10_effect*)draw->effect))
      return;

   if (fx->flags & GFX_EFFECT_MESH)
   {
      /* From the mesh's own buffer, its position only */
      unsigned first;
      const gfx_display_mesh_t *mesh = gfx_display_effect_mesh_range(p_disp, &first);
      int slot;
      /* Nothing to draw it from */
      if (!mesh || (slot = d3d10_mesh_slot(d3d10, mesh)) < 0)
      {
         draw->coords->vertices = 0;
         return;
      }
      d3d10->meshes[slot].last_draw = ++d3d10->mesh_draws;
      stride = sizeof(gfx_display_mesh_vertex_t);
      offset = first * stride;
      d3d10->device->lpVtbl->IASetVertexBuffers(
            d3d10->device, 0, 1,
            (D3D10Buffer* const)&d3d10->meshes[slot].vbo,
            &stride, &offset);
      draw->coords->vertices = p_disp->effect_vertices;
      if (fx->flags & (GFX_EFFECT_BLEND_ADD | GFX_EFFECT_BLEND_SCREEN))
         d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
               (fx->flags & GFX_EFFECT_BLEND_ADD)
                  ? d3d10->blend_ribbon : d3d10->blend_pipeline,
               NULL, D3D10_DEFAULT_SAMPLE_MASK);
   }
   else
   {
      stride = sizeof(d3d10_vertex_t);
      d3d10->device->lpVtbl->IASetVertexBuffers(
            d3d10->device, 0, 1,
            (D3D10Buffer* const)&d3d10->frame.vbo, &stride, &offset);
      draw->coords->vertices = 4;
   }

   d3d10->device->lpVtbl->IASetPrimitiveTopology(d3d10->device,
         D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

   d3d10->ubo_values.time = p_disp->effect_time;
   d3d10->ubo_values.alpha = draw->color ? draw->color[3] : 1.0f;

   {
      /* Only the ribbon reads its data: written straight from
       * gfx_display */
      const float *ribbon = (fx->flags & GFX_EFFECT_RIBBON)
         ? gfx_display_ribbon_data(p_disp) : NULL;
      d3d10_uniform_t *mapped_ubo = NULL;
      if (     SUCCEEDED(d3d10->ubo->lpVtbl->Map(d3d10->ubo,
                  D3D10_MAP_WRITE_DISCARD, 0, (void**)&mapped_ubo))
            && mapped_ubo)
      {
         memcpy(mapped_ubo, &d3d10->ubo_values,
               offsetof(d3d10_uniform_t, ribbon));
         if (ribbon)
            memcpy(mapped_ubo->ribbon, ribbon, sizeof(mapped_ubo->ribbon));
         d3d10->ubo->lpVtbl->Unmap(d3d10->ubo);
      }
   }
}

void gfx_display_d3d10_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   D3D10_RECT rect;
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return;

   rect.left            = x;
   rect.top             = y;
   rect.right           = width + x;
   rect.bottom          = height + y;

   d3d10->device->lpVtbl->RSSetScissorRects(d3d10->device, 1, &rect);
}

void gfx_display_d3d10_scissor_end(void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   D3D10_RECT rect;
   d3d10_video_t *d3d10  = (d3d10_video_t*)data;

   if (!d3d10)
      return;

   rect.left            = 0;
   rect.top             = 0;
   rect.right           = video_width;
   rect.bottom          = video_height;

   d3d10->device->lpVtbl->RSSetScissorRects(d3d10->device, 1, &rect);
}

/*
 * FONT DRIVER
 */

/* (Re)makes the font texture at the atlas's size and uploads all of
 * it on first draw and when the atlas has grown. The device keeps a
 * released texture alive for draws already issued against it. */
static void d3d10_font_make_texture(d3d10_video_t *d3d10,
      d3d10_font_t *font)
{
   d3d10_release_texture(&font->texture);
   memset(&font->texture, 0, sizeof(font->texture));
   font->texture.sampler     = d3d10->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_BORDER];
   font->texture.desc.Width  = font->atlas->width;
   font->texture.desc.Height = font->atlas->height;
   font->texture.desc.Format = DXGI_FORMAT_A8_UNORM;
   d3d10_init_texture(d3d10->device, &font->texture);
   if (font->texture.staging)
      d3d10_update_texture(
            d3d10->device,
            font->atlas->width, font->atlas->height, font->atlas->width,
            DXGI_FORMAT_A8_UNORM, font->atlas->buffer, &font->texture);
   font->atlas->dirty        = false;
}

static void *d3d10_font_init(void* data, const char* font_path,
      float font_size, bool is_threaded)
{
   d3d10_font_t* font = (d3d10_font_t*)calloc(1, sizeof(*font));

   (void)data;
   if (!font)
      return NULL;

   if (!font_renderer_create_with_preload(
            &font->font_driver, &font->font_data, font_path, font_size,
            FONT_ATLAS_FORMAT_A8, false))
   {
      free(font);
      return NULL;
   }

   font->atlas               = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, up to the largest 2D texture D3D10 has */
   font->atlas->max_dims = VIDEO_SCALE_PACK(
         D3D10_REQ_TEXTURE2D_U_OR_V_DIMENSION,
         D3D10_REQ_TEXTURE2D_U_OR_V_DIMENSION);
   /* Measuring text needs only the CPU atlas. */
   return font;
}

static void d3d10_font_free(void* data, bool is_threaded)
{
   d3d10_font_t* font = (d3d10_font_t*)data;

   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   d3d10_release_texture(&font->texture);
   free(font);
}

static int d3d10_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   d3d10_font_t *font = (d3d10_font_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* Update only the atlas dirty rectangles @r[0..@n) of the A8 font
 * texture: map the staging texture once preserving its contents, copy
 * each one's rows, and issue a boxed CopySubresourceRegion for each.
 * The generic d3d10_update_texture() re-uploads the whole surface. */
static void d3d10_font_update_atlas_rects(D3D10Device ctx,
      d3d10_font_t *font, const unsigned (*r)[2], unsigned n)
{
   unsigned i, y, kept = 0;
   D3D10_BOX box[FONT_ATLAS_DIRTY_MAX];
   D3D10_MAPPED_TEXTURE2D mapped;
   HRESULT hr;

   if (n > FONT_ATLAS_DIRTY_MAX)
      n = FONT_ATLAS_DIRTY_MAX;
   for (i = 0; i < n; i++)
   {
      unsigned x0 = VIDEO_SCALE_W(r[i][0]);
      unsigned y0 = VIDEO_SCALE_H(r[i][0]);
      unsigned x1 = VIDEO_SCALE_W(r[i][1]);
      unsigned y1 = VIDEO_SCALE_H(r[i][1]);
      if (     x1 <= x0 || y1 <= y0
            || x1 > (unsigned)font->atlas->width
            || y1 > (unsigned)font->atlas->height)
         continue;
      box[kept].left   = x0;
      box[kept].top    = y0;
      box[kept].front  = 0;
      box[kept].right  = x1;
      box[kept].bottom = y1;
      box[kept].back   = 1;
      kept++;
   }
   if (!kept)
      return;

   /* As d3d10_update_texture(): never waited for */
   hr = font->texture.staging->lpVtbl->Map(font->texture.staging, 0,
         D3D10_MAP_WRITE, D3D10_MAP_FLAG_DO_NOT_WAIT, &mapped);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
   {
      for (i = 0; i < kept; i++)
         ctx->lpVtbl->UpdateSubresource(ctx,
               (D3D10Resource)font->texture.handle, 0, &box[i],
               font->atlas->buffer
                  + (size_t)box[i].top * font->atlas->width + box[i].left,
               font->atlas->width, 0);
      return;
   }
   if (FAILED(hr))
      return;

   for (i = 0; i < kept; i++)
      for (y = box[i].top; y < box[i].bottom; y++)
         memcpy((uint8_t*)mapped.pData + y * mapped.RowPitch + box[i].left,
                font->atlas->buffer + (size_t)y * font->atlas->width
                   + box[i].left,
                box[i].right - box[i].left);

   font->texture.staging->lpVtbl->Unmap(font->texture.staging, 0);

   for (i = 0; i < kept; i++)
      ctx->lpVtbl->CopySubresourceRegion(
            ctx, (D3D10Resource)font->texture.handle, 0,
            box[i].left, box[i].top, 0,
            (D3D10Resource)font->texture.staging, 0, &box[i]);
}

static void d3d10_font_bind_block(void *data, void *userdata)
{
   d3d10_font_t *font = (d3d10_font_t*)data;
   video_font_raster_block_t *block = (video_font_raster_block_t*)userdata;
   if (font)
      font->xmb_plastic = block && block->xmb_plastic;
}

static void d3d10_font_render_msg(
      void *userdata,
      void* data,
      const char* msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   float line_height;
   struct font_line_metrics *line_metrics = NULL;
   int drop_x, drop_y;
   enum text_alignment text_align;
   const struct font_glyph* glyph_q;
   unsigned color, r, g, b, alpha;
   unsigned color_dark;
   float x, y, scale, drop_mod, drop_alpha;
   bool has_drop;
   float drop_pos_x, drop_pos_y;
   int pre_x;
   int drop_pre_x;
   void *mapped_vbo;
   d3d10_sprite_t *v;
   d3d10_sprite_t *v_begin;
   unsigned count;
   const struct font_glyph* (*get_glyph)(void*, uint32_t);
   void *font_data;
   float inv_viewport_w, inv_viewport_h;
   float inv_tex_w, inv_tex_h;
   d3d10_font_t *font          = (d3d10_font_t*)data;
   d3d10_video_t *d3d10        = (d3d10_video_t*)userdata;
   unsigned width              = VIDEO_SCALE_W(d3d10->vp.full_dims);
   unsigned height             = VIDEO_SCALE_H(d3d10->vp.full_dims);

   if (!font || !msg || !*msg)
      return;
   if (!d3d10 || (!(d3d10->flags & D3D10_ST_FLAG_SPRITES_ENABLE)))
      return;

   /* Asked for before anything is laid out: it may have grown, and the
    * texture coordinates are taken from the texture's size */
   if (font->font_driver && font->font_data)
   {
      font->atlas = font->font_driver->get_atlas(font->font_data);
      if (     !font->texture.view || !font->texture.staging
            || font->texture.desc.Width  != font->atlas->width
            || font->texture.desc.Height != font->atlas->height)
         d3d10_font_make_texture(d3d10, font);
   }
   if (!font->texture.view || !font->texture.staging)
      return;

   font_driver_resolve_params(params, &rp);
   x          = rp.x;
   y          = rp.y;
   scale      = rp.scale;
   text_align = rp.text_align;
   drop_x     = rp.drop_x;
   drop_y     = rp.drop_y;
   drop_mod   = rp.drop_mod;
   drop_alpha = rp.drop_alpha;
   r          = rp.rgba[0];
   g          = rp.rgba[1];
   b          = rp.rgba[2];
   alpha           = rp.rgba[3];
   color      = DXGI_COLOR_RGBA(r, g, b, alpha);


   glyph_q          = (font->font_driver)
      ? font->font_driver->get_glyph(font->font_data, '?') : NULL;
   font->font_driver->get_line_metrics(font->font_data, &line_metrics);
   line_height       = line_metrics->height * scale / height;

   get_glyph         = font->font_driver->get_glyph;
   font_data         = font->font_data;
   inv_viewport_w    = rp.x_scale / (float)d3d10->viewport.Width;
   inv_viewport_h    = 1.0f / (float)d3d10->viewport.Height;
   inv_tex_w         = 1.0f / (float)font->texture.desc.Width;
   inv_tex_h         = 1.0f / (float)font->texture.desc.Height;

   has_drop          = drop_x || drop_y;
   color_dark        = 0;
   drop_pos_x        = 0.0f;
   drop_pos_y        = 0.0f;
   drop_pre_x        = 0;
   pre_x             = roundf(x * width / rp.x_scale);

   if (has_drop)
   {
      unsigned r_dark     = r * drop_mod;
      unsigned g_dark     = g * drop_mod;
      unsigned b_dark     = b * drop_mod;
      unsigned alpha_dark = alpha * drop_alpha;
      color_dark          = DXGI_COLOR_RGBA(r_dark, g_dark, b_dark, alpha_dark);
      drop_pos_x          = x + scale * drop_x * rp.x_scale / width;
      drop_pos_y          = y + scale * drop_y / height;
      drop_pre_x          = roundf(drop_pos_x * width / rp.x_scale);
   }

   /* Single VBO map for all geometry (drop shadow + main text) */
   if (d3d10->sprites.offset + msg_len * (has_drop ? 2 : 1)
         > (unsigned)d3d10->sprites.capacity)
      d3d10->sprites.offset = 0;

   d3d10->sprites.vbo->lpVtbl->Map(d3d10->sprites.vbo,
         D3D10_MAP_WRITE_NO_OVERWRITE, 0, (void**)&mapped_vbo);

   if (!mapped_vbo)
   {
      d3d10->sprites.vbo->lpVtbl->Unmap(d3d10->sprites.vbo);
      return;
   }

   v_begin  = (d3d10_sprite_t*)mapped_vbo + d3d10->sprites.offset;
   v        = v_begin;

   /* One pass per line: each glyph is looked up once and written as
    * its shadow and its foreground sprite. A line with a shadow is
    * measured first so its shadows can go ahead of its glyphs - shadow
    * k at v_line + k, glyph k at v_line + n + k - and draw behind them. */
   {
      d3d10_sprite_t *v_line = v;
      unsigned n             = 0;
      unsigned k             = 0;
      bool line_ok           = false;
      int fx                 = 0;
      int fy                 = 0;
      int sx                 = 0;
      int sy                 = 0;
      bool need_align        = (text_align == TEXT_ALIGN_RIGHT
                                 || text_align == TEXT_ALIGN_CENTER);

#define D3D10_FONT_SPRITE(dst, px, py, glyph, col) \
      do \
      { \
         (dst)->pos.x           = ((px) + ((glyph)->draw_offset_x * scale)) * inv_viewport_w; \
         (dst)->pos.y           = ((py) + ((glyph)->draw_offset_y * scale)) * inv_viewport_h; \
         (dst)->pos.w           = VIDEO_SCALE_W((glyph)->dims) \
            * scale * inv_viewport_w; \
         (dst)->pos.h           = VIDEO_SCALE_H((glyph)->dims) \
            * scale * inv_viewport_h; \
         (dst)->coords.u        = VIDEO_SCALE_W((glyph)->atlas_pos) * inv_tex_w; \
         (dst)->coords.v        = VIDEO_SCALE_H((glyph)->atlas_pos) * inv_tex_h; \
         (dst)->coords.w        = VIDEO_SCALE_W((glyph)->dims) * inv_tex_w; \
         (dst)->coords.h        = VIDEO_SCALE_H((glyph)->dims) * inv_tex_h; \
         (dst)->params.scaling  = 1; \
         (dst)->params.rotation = 0; \
         (dst)->colors[0]       = (col); \
         (dst)->colors[1]       = (col); \
         (dst)->colors[2]       = (col); \
         (dst)->colors[3]       = (col); \
      } while (0)

#define FONT_LAYOUT_ALIGNED (need_align || has_drop)
      /* A line too long for the sprite buffer is not looked up either */
#define FONT_LAYOUT_SKIP(line, bytes) \
      ((bytes) > (unsigned)d3d10->sprites.capacity)
#define FONT_LAYOUT_LINE(line, width, count, bytes) \
      do \
      { \
         int align_px = 0; \
         if (text_align == TEXT_ALIGN_RIGHT) \
            align_px = (int)((width) * scale); \
         else if (text_align == TEXT_ALIGN_CENTER) \
            align_px = (int)((width) * scale) / 2; \
         line_ok = ((bytes) <= (unsigned)d3d10->sprites.capacity); \
         fx      = pre_x - align_px; \
         fy      = roundf((1.0 - (y - (float)(line) * line_height)) * height); \
         if (has_drop) \
         { \
            sx   = drop_pre_x - align_px; \
            sy   = roundf((1.0 - (drop_pos_y \
                        - (float)(line) * line_height)) * height); \
         } \
         v_line  = v; \
         n       = (count); \
         k       = 0; \
      } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         /* This driver keeps its own truncating pens */ \
         (void)(pen_x); \
         (void)(pen_y); \
         if (!line_ok) \
            break; \
         if (has_drop) \
         { \
            D3D10_FONT_SPRITE(v_line + k, sx, sy, glyph, color_dark); \
            D3D10_FONT_SPRITE(v_line + n + k, fx, fy, glyph, color); \
            sx += (glyph)->advance_x * scale; \
            sy += (glyph)->advance_y * scale; \
         } \
         else \
            D3D10_FONT_SPRITE(v_line + k, fx, fy, glyph, color); \
         k++; \
         fx += (glyph)->advance_x * scale; \
         fy += (glyph)->advance_y * scale; \
      } while (0)
#define FONT_LAYOUT_LINE_END() \
      do \
      { \
         if (line_ok) \
            v = v_line + (has_drop ? n + k : k); \
      } while (0)
#include "../font_layout.h"
#undef D3D10_FONT_SPRITE
   }

   count = (unsigned)(v - v_begin);
   d3d10->sprites.vbo->lpVtbl->Unmap(d3d10->sprites.vbo);

   if (!count)
      return;

   if (font->atlas->dirty)
   {
      /* The rectangle uploader copies A8 bytes verbatim. Keep the
       * initial upload's conversion for a fallback texture format. */
      if (font->texture.desc.Format != DXGI_FORMAT_A8_UNORM)
         d3d10_update_texture(d3d10->device, font->atlas->width,
               font->atlas->height, font->atlas->width, DXGI_FORMAT_A8_UNORM,
               font->atlas->buffer, &font->texture);
      else
      {
         unsigned i, n = font_atlas_dirty_rects(font->atlas);
         unsigned r[FONT_ATLAS_DIRTY_MAX][2];
         for (i = 0; i < n; i++)
            font_atlas_dirty_rect(font->atlas, i, &r[i][0], &r[i][1]);
         d3d10_font_update_atlas_rects(d3d10->device, font,
               (const unsigned (*)[2])r, n);
      }
      font->atlas->dirty = false;
   }

   d3d10_set_texture_and_sampler(d3d10->device, 0, &font->texture);
   d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
         d3d10->blend_enable,
         NULL, D3D10_DEFAULT_SAMPLE_MASK);

   d3d10->device->lpVtbl->PSSetShader(d3d10->device,
         font->xmb_plastic && d3d10->sprites.shader_font_plastic.ps
         ? d3d10->sprites.shader_font_plastic.ps
         : d3d10->sprites.shader_font.ps);
   d3d10->device->lpVtbl->Draw(d3d10->device, count, d3d10->sprites.offset);
   d3d10->device->lpVtbl->PSSetShader(d3d10->device, d3d10->sprites.shader.ps);

   d3d10->sprites.offset += count;
}

static const struct font_glyph* d3d10_font_get_glyph(void *data,
      uint32_t code)
{
   d3d10_font_t* font = (d3d10_font_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph((void*)font->font_data, code);
   return NULL;
}

static bool d3d10_font_get_line_metrics(void* data,
      struct font_line_metrics **metrics)
{
   d3d10_font_t* font = (d3d10_font_t*)data;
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

#ifdef HAVE_OVERLAY
static void d3d10_free_overlays(d3d10_video_t* d3d10)
{
   size_t i;
   if (!d3d10->overlays.borrowed)
      for (i = 0; i < (unsigned)d3d10->overlays.count; i++)
         d3d10_release_texture(&d3d10->overlays.textures[i]);
   d3d10->overlays.borrowed = false;
   /* The array as well as what it holds: every page load made a new
    * one over this one. */
   free(d3d10->overlays.textures);
   free(d3d10->overlays.shadow);
   d3d10->overlays.textures = NULL;
   d3d10->overlays.shadow   = NULL;
   d3d10->overlays.count    = 0;
   d3d10->overlays.dirty    = false;

   Release(d3d10->overlays.vbo);
   d3d10->overlays.vbo      = NULL;
}

/* Sprite @index of the page, to be written - or NULL when there is no
 * such sprite: no page loaded, a page whose load failed, an index off
 * the end of it. The setters are called whenever the frontend likes,
 * not only after a load that worked. */
static d3d10_sprite_t *d3d10_overlay_sprite(d3d10_video_t *d3d10,
      unsigned index)
{
   if (     !d3d10
         || !d3d10->overlays.shadow
         || (int)index >= d3d10->overlays.count)
      return NULL;
   d3d10->overlays.dirty = true;
   return &d3d10->overlays.shadow[index];
}

static void
d3d10_overlay_vertex_geom(void* data,
      unsigned index, float x, float y, float w, float h)
{
   d3d10_sprite_t* sprite = d3d10_overlay_sprite((d3d10_video_t*)data, index);

   if (!sprite)
      return;

   sprite->pos.x = x;
   sprite->pos.y = y;
   sprite->pos.w = w;
   sprite->pos.h = h;
}

static void d3d10_overlay_tex_geom(void* data,
      unsigned index, float u, float v, float w, float h)
{
   d3d10_sprite_t* sprite = d3d10_overlay_sprite((d3d10_video_t*)data, index);

   if (!sprite)
      return;

   sprite->coords.u = u;
   sprite->coords.v = v;
   sprite->coords.w = w;
   sprite->coords.h = h;
}

static void d3d10_overlay_set_tint(void* data, unsigned index, uint32_t rgb)
{
   d3d10_sprite_t* sprite = d3d10_overlay_sprite((d3d10_video_t*)data, index);
   if (!sprite)
      return;
   sprite->colors[0] = DXGI_COLOR_RGBA(rgb >> 16, (rgb >> 8) & 255, rgb & 255,
         sprite->colors[0] >> 24);
   sprite->colors[1] = sprite->colors[2] = sprite->colors[3] = sprite->colors[0];
}

static void d3d10_overlay_set_alpha(void* data, unsigned index, float mod)
{
   d3d10_sprite_t* sprite = d3d10_overlay_sprite((d3d10_video_t*)data, index);

   if (!sprite)
      return;

   sprite->colors[0] = (sprite->colors[0] & 0xffffffu) | ((uint32_t)VIDEO_ALPHA_BYTE(mod) << 24);
   sprite->colors[1] = sprite->colors[0];
   sprite->colors[2] = sprite->colors[0];
   sprite->colors[3] = sprite->colors[0];
}

/* A page of @num_images: the texture array, the sprites at their
 * defaults and the buffer they are drawn from */
static bool d3d10_overlay_alloc(d3d10_video_t* d3d10, unsigned num_images)
{
   size_t i;
   D3D10_BUFFER_DESC desc;
   d3d10_sprite_t* sprites = NULL;

   d3d10_free_overlays(d3d10);
   d3d10->overlays.textures = (d3d10_texture_t*)calloc(
         num_images, sizeof(d3d10_texture_t));
   d3d10->overlays.shadow   = (d3d10_sprite_t*)malloc(
         num_images * sizeof(d3d10_sprite_t));
   if (!d3d10->overlays.textures || !d3d10->overlays.shadow)
   {
      d3d10_free_overlays(d3d10);
      return false;
   }

   desc.ByteWidth           = sizeof(d3d10_sprite_t) * num_images;
   desc.Usage               = D3D10_USAGE_DYNAMIC;
   desc.BindFlags           = D3D10_BIND_VERTEX_BUFFER;
   desc.CPUAccessFlags      = D3D10_CPU_ACCESS_WRITE;
   desc.MiscFlags           = 0;
   /* A page with no buffer is no page: count stays 0, so nothing
    * draws it and the setters refuse it. */
   if (     FAILED(d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
               NULL, &d3d10->overlays.vbo))
         || !d3d10->overlays.vbo)
   {
      d3d10_free_overlays(d3d10);
      return false;
   }
   d3d10->overlays.count    = num_images;
   d3d10->overlays.dirty    = true;
   sprites                  = d3d10->overlays.shadow;

   for (i = 0; i < (unsigned)num_images; i++)
   {
      sprites[i].pos.x           = 0.0f;
      sprites[i].pos.y           = 0.0f;
      sprites[i].pos.w           = 1.0f;
      sprites[i].pos.h           = 1.0f;

      sprites[i].coords.u        = 0.0f;
      sprites[i].coords.v        = 0.0f;
      sprites[i].coords.w        = 1.0f;
      sprites[i].coords.h        = 1.0f;

      sprites[i].params.scaling  = 1;
      sprites[i].params.rotation = 0;

      sprites[i].colors[0]       = 0xFFFFFFFF;
      sprites[i].colors[1]       = sprites[i].colors[0];
      sprites[i].colors[2]       = sprites[i].colors[0];
      sprites[i].colors[3]       = sprites[i].colors[0];
   }

   return true;
}

static bool d3d10_overlay_load(void* data,
      const void* image_data, unsigned num_images)
{
   size_t i;
   d3d10_video_t*              d3d10   = (d3d10_video_t*)data;
   const struct texture_image* images  = (const struct texture_image*)
      image_data;

   if (!d3d10)
      return false;

   if (!num_images)
   {
      d3d10_free_overlays(d3d10);
      return true;
   }
   if (!d3d10_overlay_alloc(d3d10, num_images))
      return false;

   for (i = 0; i < (unsigned)num_images; i++)
   {
      d3d10->overlays.textures[i].desc.Width  = images[i].width;
      d3d10->overlays.textures[i].desc.Height = images[i].height;
      d3d10->overlays.textures[i].desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;

      d3d10_release_texture(&d3d10->overlays.textures[i]);
      d3d10_init_texture(d3d10->device, &d3d10->overlays.textures[i]);

      if (d3d10->overlays.textures[i].staging)
         d3d10_update_texture(
               d3d10->device,
               images[i].width,
               images[i].height, 0, DXGI_FORMAT_B8G8R8A8_UNORM,
               images[i].pixels, &d3d10->overlays.textures[i]);
   }

   return true;
}

/* A page of the pack's textures: copies of d3d10_gfx_load_texture's
 * d3d10_texture_t per image to draw from, nothing uploaded, created
 * or released but the page's sprite buffer. */
static bool d3d10_overlay_load_textures(void* data,
      const uintptr_t* textures, unsigned num_textures)
{
   unsigned       i;
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return false;

   if (!num_textures)
   {
      d3d10_free_overlays(d3d10);
      return true;
   }
   if (!d3d10_overlay_alloc(d3d10, num_textures))
      return false;
   d3d10->overlays.borrowed = true;

   for (i = 0; i < num_textures; i++)
      d3d10->overlays.textures[i] = *(const d3d10_texture_t*)textures[i];

   return true;
}

static void d3d10_overlay_enable(void* data, bool state)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return;

   if (state)
      d3d10->flags |=  D3D10_ST_FLAG_OVERLAYS_ENABLE;
   else
      d3d10->flags &= ~D3D10_ST_FLAG_OVERLAYS_ENABLE;
   win32_show_cursor(d3d10, state);
}

static void d3d10_overlay_full_screen(void* data, bool enable)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return;

   if (enable)
      d3d10->flags |=  D3D10_ST_FLAG_OVERLAYS_FULLSCREEN;
   else
      d3d10->flags &= ~D3D10_ST_FLAG_OVERLAYS_FULLSCREEN;
}

static void d3d10_get_overlay_interface(void* data, const video_overlay_interface_t** iface)
{
   static const video_overlay_interface_t overlay_interface = {
      d3d10_overlay_enable,      d3d10_overlay_load,        d3d10_overlay_load_textures,
      d3d10_overlay_tex_geom,
      d3d10_overlay_vertex_geom, d3d10_overlay_full_screen, d3d10_overlay_set_alpha,
      NULL, NULL, d3d10_overlay_set_tint,
   };

   *iface = &overlay_interface;
}

static void d3d10_render_overlay(d3d10_video_t *d3d10)
{
   int i;
   UINT offset = 0, stride = 0;

   /* What the setters changed since the last frame, in one map. A
    * discard hands this frame a buffer of its own, so the last frame's
    * draw keeps what it read. */
   if (d3d10->overlays.dirty && d3d10->overlays.count > 0)
   {
      void *sprites = NULL;
      if (SUCCEEDED(d3d10->overlays.vbo->lpVtbl->Map(
                  d3d10->overlays.vbo, D3D10_MAP_WRITE_DISCARD, 0, &sprites)))
      {
         if (sprites)
         {
            memcpy(sprites, d3d10->overlays.shadow,
                  d3d10->overlays.count * sizeof(d3d10_sprite_t));
            d3d10->overlays.dirty = false;
         }
         d3d10->overlays.vbo->lpVtbl->Unmap(d3d10->overlays.vbo);
      }
   }

   if (d3d10->flags & D3D10_ST_FLAG_OVERLAYS_FULLSCREEN)
      d3d10->device->lpVtbl->RSSetViewports(d3d10->device, 1, &d3d10->viewport);
   else
      d3d10->device->lpVtbl->RSSetViewports(d3d10->device, 1, &d3d10->frame.viewport);

   d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
         d3d10->blend_enable, NULL,
         D3D10_DEFAULT_SAMPLE_MASK);
   stride = sizeof(d3d10_sprite_t);
   d3d10->device->lpVtbl->IASetVertexBuffers(
         d3d10->device, 0, 1, (D3D10Buffer* const)&d3d10->overlays.vbo, &stride, &offset);
   d3d10->device->lpVtbl->PSSetSamplers(d3d10->device, 0, 1,
         &d3d10->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);

   for (i = 0; i < d3d10->overlays.count; i++)
   {
      d3d10->device->lpVtbl->PSSetShaderResources(d3d10->device, 0, 1, &d3d10->overlays.textures[i].view);
      d3d10->device->lpVtbl->Draw(d3d10->device, 1, i);
   }
}
#endif

static void d3d10_set_filtering(void* data, unsigned index, bool smooth, bool ctx_scaling)
{
   int i;
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (smooth)
   {
      for (i = 0; i < RARCH_WRAP_MAX; i++)
         d3d10->samplers[RARCH_FILTER_UNSPEC][i] = d3d10->samplers[RARCH_FILTER_LINEAR][i];
   }
   else
   {
      for (i = 0; i < RARCH_WRAP_MAX; i++)
         d3d10->samplers[RARCH_FILTER_UNSPEC][i] = d3d10->samplers[RARCH_FILTER_NEAREST][i];
   }
}

static void d3d10_gfx_set_rotation(void* data, unsigned rotation)
{
   float radians, cosine, sine;
   void* mapped_ubo      = NULL;
   d3d10_video_t*  d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return;

   radians                 = rotation * (M_PI / 2.0f);
   cosine                  = cosf(radians);
   sine                    = sinf(radians);
   video_mvp_affine(d3d10->mvp.data, d3d10->ubo_values.mvp.data,
         cosine, -sine, sine, cosine, 0, 0, 0);

   d3d10->frame.rotation = (int)(rotation & 3u);
   if (     d3d10->chain.shader_preset
         && d3d10->chain.shader_preset->passes
         && !d3d10->chain.pass[d3d10->chain.shader_preset->passes - 1].rt.handle)
      d3d10->chain.mvp_last_pass = d3d10->mvp;
   if (FAILED(d3d10->frame.ubo->lpVtbl->Map(d3d10->frame.ubo,
               D3D10_MAP_WRITE_DISCARD, 0, (void**)&mapped_ubo)))
      return;
   *(math_matrix_4x4*)mapped_ubo = d3d10->mvp;
   d3d10->frame.ubo->lpVtbl->Unmap(d3d10->frame.ubo);
}

static void d3d10_update_viewport(d3d10_video_t *d3d10, bool force_full)
{
   video_driver_update_viewport(&d3d10->vp, force_full,
         (d3d10->flags & D3D10_ST_FLAG_KEEP_ASPECT) ? true : false, true);

   d3d10->frame.viewport.TopLeftX  = VIDEO_POS_X(d3d10->vp.pos);
   d3d10->frame.viewport.TopLeftY  = VIDEO_POS_Y(d3d10->vp.pos);
   d3d10->frame.viewport.Width     = VIDEO_SCALE_W(d3d10->vp.dims);
   d3d10->frame.viewport.Height    = VIDEO_SCALE_H(d3d10->vp.dims);
   d3d10->frame.viewport.MinDepth  = 0.0f;
   d3d10->frame.viewport.MaxDepth  = 1.0f;

   if (d3d10->chain.shader_preset && (d3d10->chain.output_size.x != VIDEO_SCALE_W(d3d10->vp.dims)
            || d3d10->chain.output_size.y != VIDEO_SCALE_H(d3d10->vp.dims)))
      d3d10->flags                |= D3D10_ST_FLAG_RESIZE_RTS;

   d3d10->chain.output_size.x      = VIDEO_SCALE_W(d3d10->vp.dims);
   d3d10->chain.output_size.y      = VIDEO_SCALE_H(d3d10->vp.dims);
   d3d10->chain.output_size.z      = 1.0f / VIDEO_SCALE_W(d3d10->vp.dims);
   d3d10->chain.output_size.w      = 1.0f / VIDEO_SCALE_H(d3d10->vp.dims);
   d3d10->flags                   &= ~D3D10_ST_FLAG_RESIZE_VIEWPORT;
}

/* @c's history frames, and whether pass @i reads its feedback: a lent
 * preset's are in @c's lent state */
static int d3d10_chain_history(const d3d10_chain_t *c)
{
   return c->lent ? c->lent->history_size : c->shader_preset->history_size;
}

static bool d3d10_chain_feedback(const d3d10_chain_t *c, unsigned i)
{
   return c->lent ? c->lent->feedback[i]
      : c->shader_preset->pass[i].feedback;
}

/* What @c holds let go, but for history[0], which the frame is
 * uploaded into without a chain; @c's preset too unless it is @shared
 * (another chain's, which a view's chain reads). */
static void d3d10_chain_free(d3d10_chain_t *c, bool shared)
{
   unsigned i;

   input_driver_shader_sensors_sync(&c->sensor_readers, 0);
   if (!c->shader_preset)
      return;

   for (i = 0; i < c->shader_preset->passes; i++)
   {
      unsigned j;
      if (!shared)
      {
         free(c->shader_preset->pass[i].source.string.vertex);
         free(c->shader_preset->pass[i].source.string.fragment);
         c->shader_preset->pass[i].source.string.vertex   = NULL;
         c->shader_preset->pass[i].source.string.fragment = NULL;
      }
      free(c->pass[i].semantics.textures);
      d3d10_release_shader(&c->pass[i].shader);
      d3d10_release_texture(&c->pass[i].rt);
      d3d10_release_texture(&c->pass[i].feedback);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         free(c->pass[i].semantics.cbuffers[j].uniforms);
         Release(c->pass[i].buffers[j]);
      }
   }
   memset(c->pass, 0, sizeof(c->pass));

   for (i = 1; (int)i <= d3d10_chain_history(c); i++)
      d3d10_release_texture(&c->history[i]);
   memset(&c->history[1], 0,
         sizeof(c->history[1]) * d3d10_chain_history(c));

   for (i = 0; i < c->shader_preset->luts; i++)
      d3d10_release_texture(&c->luts[i]);
   memset(c->luts, 0, sizeof(c->luts));

   if (!shared)
      free(c->shader_preset);
   c->shader_preset = NULL;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Own chain @c let go by a holder: freed with the last, then a clone's
 * template let go too */
static void d3d10_own_unref(d3d10_chain_t *c)
{
   d3d10_chain_t *tpl;
   if (!c || --c->refs)
      return;
   tpl = c->tpl;
   d3d10_chain_free(c, true);
   d3d10_release_texture(&c->history[0]);
   if (!tpl)
      slang_lent_free(c->lent);
   free(c);
   d3d10_own_unref(tpl);
}

/* A template for lent preset @preset's passes, which only reads it,
 * held once */
static d3d10_chain_t *d3d10_own_template(const struct video_shader *preset)
{
   d3d10_chain_t *c = (d3d10_chain_t*)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   if (!(c->lent = (slang_lent_t*)calloc(1, sizeof(*c->lent))))
   {
      free(c);
      return NULL;
   }
   /* lent: never written */
   c->shader_preset = (struct video_shader*)preset;
   c->refs          = 1;
   return c;
}
#endif

static void d3d10_views_free_chains(d3d10_video_t *d3d10, unsigned first);
static void d3d10_views_own_free(d3d10_video_t *d3d10);
static void d3d10_views_release(d3d10_video_t *d3d10);
static void d3d10_views_publish(d3d10_video_t *d3d10);
static bool d3d10_views_whole(const d3d10_video_t *d3d10, bool rolling);
static void d3d10_record_free(d3d10_video_t *d3d10);
static bool d3d10_record_capture(d3d10_video_t *d3d10);
struct d3d10_screenshot;
static void d3d10_screenshot_capture(d3d10_video_t *d3d10,
      struct d3d10_screenshot *shot);

/* @c's passes reading sensors, counted as readers in *@counted */
static void d3d10_sensor_readers_sync(const d3d10_chain_t *c,
      unsigned *counted)
{
   unsigned i, n = 0;
   if (c->shader_preset)
      for (i = 0; i < c->shader_preset->passes; i++)
         if (c->pass[i].semantics.reads_sensors)
            n++;
   input_driver_shader_sensors_sync(counted, n);
}

static void d3d10_free_shader_preset(d3d10_video_t* d3d10)
{
   /* The views' chains read its preset */
   d3d10_views_free_chains(d3d10, 0);
   d3d10->views.chains.preset_failed = false;
   d3d10_chain_free(&d3d10->chain, false);
   d3d10->upload.held.held_src = NULL;
   d3d10->flags &= ~(D3D10_ST_FLAG_INIT_HISTORY | D3D10_ST_FLAG_RESIZE_RTS);
   d3d10_sensor_readers_sync(&d3d10->chain, &d3d10->sensor_readers);
}

/* ---- Deferred (per-frame) shader loading for D3D10 ---- */

typedef struct d3d10_deferred_pass
{
   d3d10_shader_t    shader;
   pass_semantics_t  semantics;
   D3D10Buffer       buffers[SLANG_CBUFFER_MAX];
   /* handed to the build, which frees them */
   char             *vs_src;
   char             *ps_src;
   char             *path;
} d3d10_deferred_pass_t;

/* A pass is processed by the step, and its HLSL compiled and its objects
 * made by a task of its own, several at once. The load and each build
 * hold a reference. */
typedef struct d3d10_deferred_state
{
   retro_atomic_int_t        refs;
   retro_atomic_int_t        building;
   retro_atomic_int_t        failed;   /* a build failed: the load ends */
   struct video_shader      *shader_preset;
   d3d10_deferred_pass_t     passes[GFX_MAX_SHADERS];
   struct slang_text_target  text;     /* what the steps want of a pass */
   /* A screen's load: the template its passes go into, its lent preset
    * read through shader_preset, and the LUTs they read, made on
    * the task thread for the finalize to install */
   d3d10_chain_t            *tpl;
   d3d10_texture_t           luts[GFX_MAX_TEXTURES];
   d3d_pass_codes_t          codes;    /* what the builds compiled */
} d3d10_deferred_state_t;

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* @lut's file made into the texture @t, all but its smaller levels: on
 * any thread. False when the file can't be read; a texture the device
 * won't make is left without a view. */
static bool d3d10_lut_read(D3D10Device device, d3d10_texture_t *t,
      const struct video_shader_lut *lut)
{
   struct texture_image image;
   D3D10_SUBRESOURCE_DATA data[16];
   unsigned i;

   memset(&image, 0, sizeof(image));
   image.supports_rgba = true;
   if (!image_texture_load(&image, lut->path))
   {
      RARCH_ERR("[D3D10] Failed to load LUT: \"%s\".\n", lut->path);
      return false;
   }

   memset(t, 0, sizeof(*t));
   t->desc.Width            = image.width;
   t->desc.Height           = image.height;
   t->desc.MipLevels        = 1;
   t->desc.ArraySize        = 1;
   /* sampled, drawn to and mipmapped at every feature level */
   t->desc.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
   t->desc.SampleDesc.Count = 1;
   t->desc.Usage            = D3D10_USAGE_IMMUTABLE;
   t->desc.BindFlags        = D3D10_BIND_SHADER_RESOURCE;
   if (lut->mipmap)
   {
      unsigned span       = image.width | image.height;
      t->desc.Usage       = D3D10_USAGE_DEFAULT;
      t->desc.BindFlags  |= D3D10_BIND_RENDER_TARGET;
      t->desc.MiscFlags   = D3D10_RESOURCE_MISC_GENERATE_MIPS;
      while (span > 1)
      {
         span >>= 1;
         t->desc.MipLevels++;
      }
   }

   /* Each level is given something to read: the ones below the first are
    * generated over it. */
   for (i = 0; i < countof(data); i++)
   {
      data[i].pSysMem          = image.pixels;
      data[i].SysMemPitch      = image.width * sizeof(uint32_t);
      data[i].SysMemSlicePitch = 0;
   }

   if (     t->desc.MipLevels > countof(data)
         || FAILED(device->lpVtbl->CreateTexture2D(device, &t->desc, data,
               &t->handle)))
   {
      RARCH_ERR("[D3D10] Failed to create LUT texture (%ux%u).\n",
            image.width, image.height);
      t->handle = NULL;
   }
   else
   {
      D3D10_SHADER_RESOURCE_VIEW_DESC view_desc;
      view_desc.Format                    = t->desc.Format;
      view_desc.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
      view_desc.Texture2D.MostDetailedMip = 0;
      view_desc.Texture2D.MipLevels       = -1;
      device->lpVtbl->CreateShaderResourceView(device,
            (D3D10Resource)t->handle, &view_desc, &t->view);
      t->size_data.x = image.width;
      t->size_data.y = image.height;
      t->size_data.z = 1.0f / image.width;
      t->size_data.w = 1.0f / image.height;
   }
   image_texture_free(&image);
   return true;
}

/* @c's new LUTs' smaller levels */
static void d3d10_luts_mipmap(d3d10_video_t *d3d10, d3d10_chain_t *c)
{
   unsigned i;
   for (i = 0; i < c->shader_preset->luts; i++)
      if (c->luts[i].view && c->luts[i].desc.MipLevels > 1)
         d3d10->device->lpVtbl->GenerateMips(d3d10->device, c->luts[i].view);
}

/* The preset's LUTs some pass samples or takes the size of, loaded
 * once every pass is processed; one no pass reads is never decoded. */
static bool d3d10_load_luts(d3d10_video_t *d3d10)
{
   unsigned i;
   uint8_t read[GFX_MAX_TEXTURES];
   d3d10_chain_t *c                  = &d3d10->chain;
   const struct video_shader *preset = c->shader_preset;
   memset(read, 0, sizeof(read));
   for (i = 0; i < preset->passes; i++)
      slang_semantics_luts_read(&c->pass[i].semantics,
            &c->luts[0].view, &c->luts[0].size_data,
            sizeof(*c->luts), preset->luts, read);
   for (i = 0; i < preset->luts; i++)
      if (     read[i]
            && !d3d10_lut_read(d3d10->device, &c->luts[i], &preset->lut[i]))
         return false;
   d3d10_luts_mipmap(d3d10, c);
   return true;
}

#endif

static bool d3d10_shader_load_begin(void *data,
      shader_load_deferred_t *deferred)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   d3d10_deferred_state_t *ds;

   if (!d3d10)
      return false;

   if (deferred->type != RARCH_SHADER_SLANG)
      return false;

   ds = (d3d10_deferred_state_t*)calloc(1, sizeof(*ds));
   if (!ds)
      return false;
   retro_atomic_int_init(&ds->refs, 1);
   retro_atomic_int_init(&ds->building, 0);
   retro_atomic_int_init(&ds->failed, 0);

   /* A screen's preset was parsed by the frontend */
   if (deferred->lent)
   {
      if (     !(ds->tpl = d3d10_own_template(deferred->lent))
            || !video_shader_check_hdr_output(deferred->lent, 0))
      {
         d3d10_own_unref(ds->tpl);
         free(ds);
         return false;
      }
      ds->shader_preset = ds->tpl->shader_preset;
   }
   else
   {
      ds->shader_preset = video_shader_deferred_preset(deferred);
      if (     !ds->shader_preset
            || !video_shader_check_hdr_output(ds->shader_preset, 0))
      {
         free(ds->shader_preset);
         free(ds);
         return false;
      }
   }

   deferred->total_passes = ds->shader_preset->passes;

   RARCH_LOG("[D3D10] Deferred: prepared %u passes for \"%s\".\n",
         deferred->total_passes, deferred->preset_path);

   /* A pass is D3DCompile and the device's object creation, both
    * thread-safe - the device is not made single-threaded; the drawing
    * is left to the finalizing step. */
   deferred->step_any_thread = d3d_compiler_load();
   ds->text.hlsl             = true;
   ds->text.version          = 40;
   deferred->text            = &ds->text;
   deferred->preset          = ds->shader_preset;
   d3d_pass_codes_init(&ds->codes);
   deferred->driver_data     = ds;
   return true;
#else
   return false;
#endif
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* A pass's two stages in @out, compiled or taken from @codes, and the
 * layout of what it draws. On any thread. */
static bool d3d10_pass_stages(D3D10Device device, d3d_pass_codes_t *codes,
      const char *vs, const char *ps, const char *path,
      d3d10_shader_t *out)
{
   static const D3D10_INPUT_ELEMENT_DESC desc[] = {
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d10_vertex_t, position),
         D3D10_INPUT_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d10_vertex_t, texcoord),
         D3D10_INPUT_PER_VERTEX_DATA, 0 },
   };
   d3d_pass_code_t code;

   if (d3d_pass_code_get(codes, vs, path, "vs_4_0", &code))
   {
      device->lpVtbl->CreateVertexShader(device, code.data, code.len,
            &out->vs);
      device->lpVtbl->CreateInputLayout(device, desc, countof(desc),
            code.data, code.len, &out->layout);
   }
   if (d3d_pass_code_get(codes, ps, path, "ps_4_0", &code))
      device->lpVtbl->CreatePixelShader(device, code.data, code.len,
            &out->ps);
   return out->vs && out->ps && out->layout;
}

static void d3d10_deferred_state_unref(d3d10_deferred_state_t *ds)
{
   unsigned i;

   if (retro_atomic_fetch_add_int(&ds->refs, -1) != 1)
      return;

   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      unsigned j;
      d3d10_release_shader(&ds->passes[i].shader);
      free(ds->passes[i].semantics.textures);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         free(ds->passes[i].semantics.cbuffers[j].uniforms);
         Release(ds->passes[i].buffers[j]);
      }
      free(ds->passes[i].vs_src);
      free(ds->passes[i].ps_src);
      free(ds->passes[i].path);
   }
   d3d_pass_codes_free(&ds->codes);
   free(ds);
}

/* The load lets go: the LUTs and the preset now, the passes with the
 * last build. */
static void d3d10_deferred_state_free(d3d10_deferred_state_t *ds)
{
   unsigned i;

   if (!ds)
      return;

   /* to the builds not begun: there is no load to build for */
   retro_atomic_store_release_int(&ds->failed, 1);
   d3d_pass_codes_drop(&ds->codes);

   if (ds->tpl)
   {
      d3d10_own_unref(ds->tpl);
      ds->tpl           = NULL;
      ds->shader_preset = NULL;
   }
   for (i = 0; i < GFX_MAX_TEXTURES; i++)
      d3d10_release_texture(&ds->luts[i]);

   if (ds->shader_preset)
   {
      for (i = 0; i < ds->shader_preset->passes; i++)
      {
         free(ds->shader_preset->pass[i].source.string.vertex);
         free(ds->shader_preset->pass[i].source.string.fragment);
      }
      free(ds->shader_preset);
      ds->shader_preset = NULL;
   }

   d3d10_deferred_state_unref(ds);
}

/* Pass @i's stages compiled and its objects made, on whichever thread:
 * everything it reads was written before the handoff and nothing else
 * writes it until building drops. */
static void d3d10_deferred_build_pass(D3D10Device device,
      d3d10_deferred_state_t *ds, unsigned i)
{
   d3d10_deferred_pass_t *p = &ds->passes[i];
   unsigned j;

   d3d10_pass_stages(device, &ds->codes, p->vs_src, p->ps_src, p->path,
         &p->shader);

   free(p->vs_src);
   free(p->ps_src);
   free(p->path);
   p->vs_src = NULL;
   p->ps_src = NULL;
   p->path   = NULL;

   if (!p->shader.vs || !p->shader.ps)
   {
      if (!retro_atomic_load_acquire_int(&ds->codes.dropped))
         RARCH_ERR("[D3D10] Deferred: failed to compile shader for pass %u.\n", i);
      retro_atomic_store_release_int(&ds->failed, 1);
      return;
   }

   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      D3D10_BUFFER_DESC buf_desc;
      buf_desc.ByteWidth      = p->semantics.cbuffers[j].size;
      buf_desc.Usage          = D3D10_USAGE_DYNAMIC;
      buf_desc.BindFlags      = D3D10_BIND_CONSTANT_BUFFER;
      buf_desc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
      buf_desc.MiscFlags      = 0;

      if (!buf_desc.ByteWidth)
         continue;

      if (FAILED(device->lpVtbl->CreateBuffer(device, &buf_desc, NULL, &p->buffers[j])))
      {
         retro_atomic_store_release_int(&ds->failed, 1);
         return;
      }
   }
}

struct d3d10_build_task
{
   D3D10Device             device;  /* one reference */
   d3d10_deferred_state_t *ds;      /* one reference */
   unsigned                pass;
};

static void d3d10_build_task_handler(retro_task_t *task)
{
   struct d3d10_build_task *b = (struct d3d10_build_task*)task->state;
   /* nor is one still queued as the program ends begun */
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      retro_atomic_store_release_int(&b->ds->failed, 1);
   /* a load that ended needs none of what is still queued */
   if (!retro_atomic_load_acquire_int(&b->ds->failed))
      d3d10_deferred_build_pass(b->device, b->ds, b->pass);
   /* publishes the pass to the step that waits on building */
   retro_atomic_fetch_add_int(&b->ds->building, -1);
   d3d10_deferred_state_unref(b->ds);
   Release(b->device);
   free(b);
   task->state = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Pass @i built beside the frame and the other passes when the task
 * queue runs on threads; here and now otherwise. */
static void d3d10_deferred_build(d3d10_video_t *d3d10,
      d3d10_deferred_state_t *ds, unsigned i)
{
   struct d3d10_build_task *b;
   retro_task_t *task;

   if (     task_queue_is_threaded()
         && (b = (struct d3d10_build_task*)malloc(sizeof(*b))))
   {
      if ((task = task_init()))
      {
         b->device = d3d10->device;
         b->ds     = ds;
         b->pass   = i;
         d3d10->device->lpVtbl->AddRef(d3d10->device);
         retro_atomic_fetch_add_int(&ds->refs, 1);
         retro_atomic_fetch_add_int(&ds->building, 1);
         task->handler = d3d10_build_task_handler;
         task->state   = b;
         /* a compile may take many seconds and holds all that it uses:
          * the end of the program does not wait for it */
         task->flags  |= RETRO_TASK_FLG_MUTE | RETRO_TASK_FLG_PARALLEL
            | RETRO_TASK_FLG_DETACHABLE;
         if (task_queue_push(task))
            return;
         /* refused: the task is still ours, and the build is too */
         retro_atomic_fetch_add_int(&ds->building, -1);
         retro_atomic_fetch_add_int(&ds->refs, -1);
         b->device->lpVtbl->Release(b->device);
         free(task);
      }
      free(b);
   }
   d3d10_deferred_build_pass(d3d10->device, ds, i);
}

/* The built passes of @ds into @c */
static void d3d10_deferred_install(d3d10_deferred_state_t *ds,
      d3d10_chain_t *c, unsigned passes)
{
   unsigned i;
   for (i = 0; i < passes; i++)
   {
      c->pass[i].shader = ds->passes[i].shader;
      memset(&ds->passes[i].shader, 0,
            sizeof(ds->passes[i].shader));

      c->pass[i].semantics = ds->passes[i].semantics;
      memset(&ds->passes[i].semantics, 0,
            sizeof(ds->passes[i].semantics));

      memcpy(c->pass[i].buffers,
            ds->passes[i].buffers,
            sizeof(ds->passes[i].buffers));
      memset(ds->passes[i].buffers, 0,
            sizeof(ds->passes[i].buffers));
   }
}

/* The LUTs the passes made for @c read, made into @ds for its finalize to
 * install; false if one can't be read */
static bool d3d10_deferred_luts_read(D3D10Device device,
      d3d10_deferred_state_t *ds,
      const d3d10_chain_t *c)
{
   unsigned i;
   uint8_t read[GFX_MAX_TEXTURES];
   const struct video_shader *preset = ds->shader_preset;
   memset(read, 0, sizeof(read));
   for (i = 0; i < preset->passes; i++)
      slang_semantics_luts_read(&ds->passes[i].semantics,
            &c->luts[0].view, &c->luts[0].size_data,
            sizeof(*c->luts), preset->luts, read);
   for (i = 0; i < preset->luts; i++)
      if (read[i] && !d3d10_lut_read(device, &ds->luts[i], &preset->lut[i]))
         return false;
   return true;
}

/* The LUTs @ds made, moved into @c's, on the video thread */
static void d3d10_deferred_luts_install(d3d10_video_t *d3d10,
      d3d10_deferred_state_t *ds, d3d10_chain_t *c)
{
   unsigned i;
   for (i = 0; i < c->shader_preset->luts; i++)
   {
      if (!ds->luts[i].handle)
         continue;
      c->luts[i] = ds->luts[i];
      memset(&ds->luts[i], 0, sizeof(ds->luts[i]));
   }
   d3d10_luts_mipmap(d3d10, c);
}

static void d3d10_own_finalize(d3d10_video_t *d3d10,
      shader_load_deferred_t *deferred, d3d10_deferred_state_t *ds);
#endif

static bool d3d10_shader_load_step(void *data,
      shader_load_deferred_t *deferred)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d10_video_t *d3d10          = (d3d10_video_t*)data;
   d3d10_deferred_state_t *ds    =
      (d3d10_deferred_state_t*)deferred->driver_data;
   unsigned pass                 = deferred->current_pass;
   d3d10_chain_t *c;

   if (!d3d10 || !ds)
   {
      deferred->state = SHADER_LOAD_FAILED;
      return false;
   }
   /* a screen's load builds into its template */
   c = ds->tpl ? ds->tpl : &d3d10->chain;

   /* A build that failed ends the load at the next step, as one that
    * failed in the step itself does; builds still running let go of the
    * state when they return. */
   if (     retro_atomic_load_acquire_int(&ds->failed)
         && deferred->state == SHADER_LOAD_COMPILING)
   {
      d3d10_deferred_state_free(ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   if (pass < deferred->total_passes)
   {
      d3d10_texture_t *source;
      unsigned i = pass;

      RARCH_LOG("[D3D10] Deferred: compiling pass %u/%u...\n",
            pass + 1, deferred->total_passes);

      source = (i == 0)
         ? &c->history[0]
         : &c->pass[i - 1].rt;

      {
         semantics_map_t semantics_map = {
            {
               { &c->history[0].view, 0,
                  &c->history[0].size_data, 0 },
               { &source->view, 0,
                  &source->size_data, 0 },
               { &c->history[0].view,
                  sizeof(*c->history),
                  &c->history[0].size_data,
                  sizeof(*c->history) },
               { &c->pass[0].rt.view, sizeof(*c->pass),
                  &c->pass[0].rt.size_data,
                  sizeof(*c->pass) },
               { &c->pass[0].feedback.view, sizeof(*c->pass),
                  &c->pass[0].feedback.size_data,
                  sizeof(*c->pass) },
               /* the LUTs are the chain's, loaded at the install */
               { &c->luts[0].view, sizeof(*c->luts),
                  &c->luts[0].size_data, sizeof(*c->luts) },
            },
            {
               i == ds->shader_preset->passes - 1
                  ? &c->mvp_last_pass : &d3d10->ubo_values.mvp,
               &c->pass[i].rt.size_data,
               &c->output_size,
               &c->pass[i].frame_count,
               &c->pass[i].frame_direction,
               &c->pass[i].frame_time_delta,
               &c->pass[i].original_fps,
               &c->pass[i].rotation,
               &c->pass[i].core_aspect,
               &c->pass[i].core_aspect_rot,
               &c->pass[i].total_subframes,
               &c->pass[i].current_subframe,
            }
         };

         semantics_map.uniforms[SLANG_SEMANTIC_SWAP_COUNT] =
               &c->pass[i].swap_count;
         semantics_map.include_cache = deferred->include_cache;
         if (!(ds->tpl
                  ? slang_process_lent(ds->shader_preset, c->lent, i,
                     RARCH_SHADER_HLSL, 40, &semantics_map,
                     &ds->passes[i].semantics)
                  : slang_process(
                  ds->shader_preset, i, RARCH_SHADER_HLSL,
                  40, &semantics_map,
                  &ds->passes[i].semantics)))
         {
            RARCH_ERR("[D3D10] Deferred: failed to process pass %u.\n", i);
            d3d10_deferred_state_free(ds);
            deferred->state       = SHADER_LOAD_FAILED;
            deferred->driver_data = NULL;
            return false;
         }

         /* The HLSL to the build, which compiles it and makes the
          * pass's objects; a screen's is in its template's lent state */
         {
            char **vs_src = ds->tpl ? &c->lent->vertex[i]
               : &ds->shader_preset->pass[i].source.string.vertex;
            char **ps_src = ds->tpl ? &c->lent->fragment[i]
               : &ds->shader_preset->pass[i].source.string.fragment;
            ds->passes[i].vs_src = *vs_src;
            ds->passes[i].ps_src = *ps_src;
            ds->passes[i].path   =
               strdup(ds->shader_preset->pass[i].source.path);
            *vs_src = NULL;
            *ps_src = NULL;
         }
         d3d10_deferred_build(d3d10, ds, i);

         /* the LUTs read here, off the video thread, once every pass has
          * said which it reads */
         if (     i == ds->shader_preset->passes - 1
               && !d3d10_deferred_luts_read(d3d10->device, ds, c))
         {
            d3d10_deferred_state_free(ds);
            deferred->state       = SHADER_LOAD_FAILED;
            deferred->driver_data = NULL;
            return false;
         }
      }

      deferred->current_pass++;
      return true;
   }

   /* Cancellation check */
   if (deferred->state != SHADER_LOAD_COMPILING)
   {
      RARCH_LOG("[D3D10] Deferred: cancelled, cleaning up.\n");
      d3d10_deferred_state_free(ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   /* Passes still compiling: the chain goes live once they are in */
   if (retro_atomic_load_acquire_int(&ds->building))
      return true;
   /* the last of them may have failed since the check above */
   if (retro_atomic_load_acquire_int(&ds->failed))
   {
      d3d10_deferred_state_free(ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   /* All passes compiled — install */
   RARCH_LOG("[D3D10] Deferred: finalizing...\n");

   if (ds->tpl)
   {
      d3d10_own_finalize(d3d10, deferred, ds);
      d3d10_deferred_state_free(ds);
      deferred->driver_data = NULL;
      return false;
   }

   d3d10->device->lpVtbl->Flush(d3d10->device);
   d3d10_free_shader_preset(d3d10);

   /* Install preset */
   d3d10->chain.shader_preset = ds->shader_preset;
   ds->shader_preset    = NULL;

   d3d10_deferred_install(ds, &d3d10->chain, deferred->total_passes);
   d3d10_sensor_readers_sync(&d3d10->chain, &d3d10->sensor_readers);

   d3d10_deferred_luts_install(d3d10, ds, &d3d10->chain);

   d3d10->flags |= D3D10_ST_FLAG_INIT_HISTORY | D3D10_ST_FLAG_RESIZE_RTS;

   deferred->state = SHADER_LOAD_DONE;
   RARCH_LOG("[D3D10] Deferred: shader loaded successfully.\n");

   d3d10_deferred_state_free(ds);
   deferred->driver_data = NULL;
   return false;
#else
   deferred->state = SHADER_LOAD_FAILED;
   return false;
#endif
}

static bool d3d10_gfx_set_shader(void* data,
      enum rarch_shader_type type, const char* path)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   unsigned         i;
   void*            include_cache = NULL;
   d3d_pass_codes_t codes;
   d3d10_texture_t* source = NULL;
   d3d10_video_t*   d3d10  = (d3d10_video_t*)data;

   if (!d3d10)
      return false;

   d3d10->device->lpVtbl->Flush(d3d10->device);
   d3d10_free_shader_preset(d3d10);

   if (!path || !*path)
      return true;

   if (type != RARCH_SHADER_SLANG)
   {
      RARCH_WARN("[D3D10] Only Slang shaders are supported. Falling back to stock.\n");
      return false;
   }

   d3d_pass_codes_init(&codes);
   d3d10->chain.shader_preset = (struct video_shader*)calloc(1, sizeof(*d3d10->chain.shader_preset));

   if (!video_shader_load_preset_beside(path, d3d10->chain.shader_preset, NULL,
            &include_cache)
         || !video_shader_check_hdr_output(d3d10->chain.shader_preset, 0))
      goto error;

   source = &d3d10->chain.history[0];
   for (i = 0; i < d3d10->chain.shader_preset->passes; source = &d3d10->chain.pass[i++].rt)
   {
      unsigned j;
      /* clang-format off */
      semantics_map_t semantics_map = {
         {
            /* Original */
            { &d3d10->chain.history[0].view, 0,
               &d3d10->chain.history[0].size_data, 0},

            /* Source */
            { &source->view, 0,
               &source->size_data, 0},

            /* OriginalHistory */
            { &d3d10->chain.history[0].view, sizeof(*d3d10->chain.history),
               &d3d10->chain.history[0].size_data, sizeof(*d3d10->chain.history)},

            /* PassOutput */
            { &d3d10->chain.pass[0].rt.view, sizeof(*d3d10->chain.pass),
               &d3d10->chain.pass[0].rt.size_data, sizeof(*d3d10->chain.pass)},

            /* PassFeedback */
            { &d3d10->chain.pass[0].feedback.view, sizeof(*d3d10->chain.pass),
               &d3d10->chain.pass[0].feedback.size_data, sizeof(*d3d10->chain.pass)},

            /* User */
            { &d3d10->chain.luts[0].view, sizeof(*d3d10->chain.luts),
               &d3d10->chain.luts[0].size_data, sizeof(*d3d10->chain.luts)},
         },
         {
            i == d3d10->chain.shader_preset->passes - 1
               ? &d3d10->chain.mvp_last_pass : &d3d10->ubo_values.mvp, /* MVP */
            &d3d10->chain.pass[i].rt.size_data,    /* OutputSize */
            &d3d10->chain.output_size,       /* FinalViewportSize */
            &d3d10->chain.pass[i].frame_count,     /* FrameCount */
            &d3d10->chain.pass[i].frame_direction, /* FrameDirection */
            &d3d10->chain.pass[i].frame_time_delta,/* FrameTimeDelta */
            &d3d10->chain.pass[i].original_fps,    /* OriginalFPS */
            &d3d10->chain.pass[i].rotation,        /* Rotation */
            &d3d10->chain.pass[i].core_aspect,     /* OriginalAspect */
            &d3d10->chain.pass[i].core_aspect_rot, /* OriginalAspectRotated */
            &d3d10->chain.pass[i].total_subframes, /* TotalSubFrames */
            &d3d10->chain.pass[i].current_subframe,/* CurrentSubFrame */
         }
      };
      /* clang-format on */

      semantics_map.uniforms[SLANG_SEMANTIC_SWAP_COUNT] =
            &d3d10->chain.pass[i].swap_count;
      semantics_map.include_cache = include_cache;
      if (!slang_process(
               d3d10->chain.shader_preset, i, RARCH_SHADER_HLSL,
               40, &semantics_map,
               &d3d10->chain.pass[i].semantics))
         goto error;

      {
         d3d10_pass_stages(d3d10->device, &codes,
               d3d10->chain.shader_preset->pass[i].source.string.vertex,
               d3d10->chain.shader_preset->pass[i].source.string.fragment,
               d3d10->chain.shader_preset->pass[i].source.path,
               &d3d10->chain.pass[i].shader);

         free(d3d10->chain.shader_preset->pass[i].source.string.vertex);
         free(d3d10->chain.shader_preset->pass[i].source.string.fragment);

         d3d10->chain.shader_preset->pass[i].source.string.vertex   = NULL;
         d3d10->chain.shader_preset->pass[i].source.string.fragment = NULL;

         if (!d3d10->chain.pass[i].shader.vs || !d3d10->chain.pass[i].shader.ps)
            goto error;
      }

      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         D3D10_BUFFER_DESC desc;
         desc.ByteWidth           = d3d10->chain.pass[i].semantics.cbuffers[j].size;
         desc.Usage               = D3D10_USAGE_DYNAMIC;
         desc.BindFlags           = D3D10_BIND_CONSTANT_BUFFER;
         desc.CPUAccessFlags      = D3D10_CPU_ACCESS_WRITE;
         desc.MiscFlags           = 0;

         if (!desc.ByteWidth)
            continue;

         d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
               NULL, &d3d10->chain.pass[i].buffers[j]);
      }
   }
   glslang_include_cache_free(include_cache);
   d3d_pass_codes_free(&codes);
   include_cache = NULL;

   if (!d3d10_load_luts(d3d10))
      goto error;

   d3d10->flags                |=  (D3D10_ST_FLAG_INIT_HISTORY
                                |   D3D10_ST_FLAG_RESIZE_RTS);
   d3d10_sensor_readers_sync(&d3d10->chain, &d3d10->sensor_readers);

   return true;

error:
   glslang_include_cache_free(include_cache);
   d3d_pass_codes_free(&codes);
   d3d10_free_shader_preset(d3d10);
#endif

   return false;
}

static void d3d10_gfx_free(void* data)
{
   int i;
#if 0
   video_driver_state_t *video_st = video_state_get_ptr();
   uint32_t video_st_flags;
#endif
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return;

#ifdef HAVE_OVERLAY
   d3d10_free_overlays(d3d10);
#endif

   d3d10_free_shader_preset(d3d10);
   d3d10_views_own_free(d3d10);

   d3d10_release_texture(&d3d10->chain.history[0]);
   d3d10_release_texture(&d3d10->sw_direct.texture);
   d3d10_sw_lend_release(d3d10);
   for (i = 0; i < D3D10_FRAME_MEM_MAX; i++)
      d3d10_frame_mem_free(d3d10, (uintptr_t)i + 1);
   d3d10_views_release(d3d10);
   d3d10_record_free(d3d10);
   Release(d3d10->frame.ubo);
   Release(d3d10->frame.vbo);

   d3d10_release_texture(&d3d10->menu.texture);
   Release(d3d10->menu.vbo);
   d3d10_release_texture(&d3d10->sprites.white);

   Release(d3d10->sprites.mask_ps);
   d3d10_release_shader(&d3d10->sprites.shader);
   d3d10_release_shader(&d3d10->sprites.shader_font);
   d3d10_release_shader(&d3d10->sprites.shader_plastic);
   d3d10_release_shader(&d3d10->sprites.shader_font_plastic);
   Release(d3d10->sprites.vbo);

   for (i = 0; i < GFX_MAX_SHADERS; i++)
      d3d10_release_shader(&d3d10->shaders[i]);
   for (i = 0; i < (int)d3d10->effect_count; i++)
      d3d10_release_shader(&d3d10->effects[i].shader);
   d3d10->effect_count = 0;

   d3d10_release_shader(&d3d10->music_shader);
   d3d10_release_shader(&d3d10->mesh_shader);
   Release(d3d10->mesh_stream);
   Release(d3d10->mesh_ubo);
   {
      unsigned m;
      for (m = 0; m < ARRAY_SIZE(d3d10->meshes); m++)
      {
         Release(d3d10->meshes[m].vbo);
         Release(d3d10->meshes[m].ibo);
         d3d10->meshes[m].id = 0;
      }
   }
   Release(d3d10->blend_pipeline);
   Release(d3d10->blend_ribbon);
   d3d10_bloom_free(d3d10);

   Release(d3d10->ubo);

   Release(d3d10->blend_enable);
   Release(d3d10->blend_disable);

   for (i = 0; i < RARCH_WRAP_MAX; i++)
   {
      Release(d3d10->samplers[RARCH_FILTER_LINEAR][i]);
      Release(d3d10->samplers[RARCH_FILTER_NEAREST][i]);
   }

   Release(d3d10->state);
   Release(d3d10->renderTargetView);
   Release(d3d10->swapChain);
#if 0
   /* TODO/FIXME - cannot free this otherwise we lock
    * up when loading content */
   Release(d3d10->factory);
   Release(d3d10->adapter); 
#endif


#if 0
   video_st_flags = (uint32_t)retro_atomic_load_relaxed_int(&video_st->flags);
   if (video_st_flags & VIDEO_FLAG_CACHE_CONTEXT)
   {
      cached_device_d3d10 = d3d10->device;
      cached_context      = d3d10->context;
   }
   else
#endif
   {
      Release(d3d10->device);
   }

   for (i = 0; i < D3D10_MAX_GPU_COUNT; i++)
   {
      if (d3d10->adapters[i])
      {
         Release(d3d10->adapters[i]);
         d3d10->adapters[i] = NULL;
      }
   }

   /* Left up for the next D3D10 driver, where it can be. The swap
    * chain went with the device above, and it is of the kind (not the
    * flip model) that a window can have another of in any case. */
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   if (!win32_window_keep())
#endif
   {
#ifdef HAVE_MONITOR
      win32_monitor_from_window();
#endif
#ifdef HAVE_WINDOW
      win32_destroy_window();
#endif
   }
   if (video_driver_get_gpu_api_devices(GFX_CTX_DIRECT3D10_API) == d3d10->gpu_list)
      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D10_API, NULL);
   free(d3d10->gpu_list);
   free(d3d10);
}

static bool d3d10_init_swapchain(d3d10_video_t *d3d10,
      int width, int height, void *corewindow)
{
   UINT                 flags              = 0;
   DXGI_SWAP_CHAIN_DESC desc               = {{0}};

   desc.BufferCount                        = 1;
   desc.BufferDesc.Width                   = width;
   desc.BufferDesc.Height                  = height;
   desc.BufferDesc.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.BufferDesc.RefreshRate.Numerator   = 60;
   desc.BufferDesc.RefreshRate.Denominator = 1;
   /* Shader input too: the backdrop blur reads the buffer in place */
   desc.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT
                                           | DXGI_USAGE_SHADER_INPUT;
#ifdef HAVE_WINDOW
   desc.OutputWindow                       = (HWND)corewindow;
#endif
   desc.SampleDesc.Count                   = 1;
   desc.SampleDesc.Quality                 = 0;
   desc.Windowed                           = TRUE;
   desc.SwapEffect                         = DXGI_SWAP_EFFECT_SEQUENTIAL;

#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
   flags                                  |= D3D10_CREATE_DEVICE_DEBUG;
#endif

   if (SUCCEEDED(D3D10CreateDeviceAndSwapChain(
               (IDXGIAdapter*)d3d10->adapter, D3D10_DRIVER_TYPE_HARDWARE,
               NULL, flags, D3D10_SDK_VERSION, &desc,
               (IDXGISwapChain**)&d3d10->swapChain, &d3d10->device)))
      return true;
   /* Buffers only drawn into: the blur then copies */
   desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
   return SUCCEEDED(D3D10CreateDeviceAndSwapChain(
               (IDXGIAdapter*)d3d10->adapter, D3D10_DRIVER_TYPE_HARDWARE,
               NULL, flags, D3D10_SDK_VERSION, &desc,
               (IDXGISwapChain**)&d3d10->swapChain, &d3d10->device));
}

static void *d3d10_gfx_init(const video_info_t* video)
{
   unsigned i;
#ifdef HAVE_MONITOR
   MONITORINFOEX   current_mon;
   HMONITOR        hm_to_use;
   WNDCLASSEX      wndclass = { 0 };
#endif
   settings_t*     settings = config_get_ptr();
   d3d10_video_t*  d3d10    = (d3d10_video_t*)calloc(1, sizeof(*d3d10));

   if (!d3d10)
      return NULL;

#ifdef HAVE_WINDOW
   win32_window_reset();
#endif
#ifdef HAVE_MONITOR
   win32_monitor_init();
   /* one window procedure for every video and input driver; the
    * family says what creating the window sets up */
   wndclass.lpfnWndProc = win32_window_proc;
   win32_window_proc_setup(WIN32_WINDOW_D3D);
#ifdef HAVE_WINDOW
   /* the window may be left up for the next D3D10 driver, and taken
    * from the last (win32_window_keep()) */
   win32_window_tag("d3d10");
   win32_window_init(&wndclass, true, NULL);
#endif

   win32_monitor_info(&current_mon, &hm_to_use, &d3d10->cur_mon_id);
#endif

   d3d10->vp.full_dims   = video->dims;

#ifdef HAVE_MONITOR
   if (!VIDEO_SCALE_W(d3d10->vp.full_dims))
      VIDEO_SCALE_PUT_W(d3d10->vp.full_dims,
            current_mon.rcMonitor.right - current_mon.rcMonitor.left);
   if (!VIDEO_SCALE_H(d3d10->vp.full_dims))
      VIDEO_SCALE_PUT_H(d3d10->vp.full_dims,
            current_mon.rcMonitor.bottom - current_mon.rcMonitor.top);
#endif

   if (!win32_set_video_mode(d3d10,
            d3d10->vp.full_dims, video->fullscreen))
   {
      RARCH_ERR("[D3D10] win32_set_video_mode failed.\n");
      goto error;
   }

   /* the swap chain is made the size the window really is */
   d3d10->vp.full_dims = win32_window_client_dims(d3d10->vp.full_dims);

   /* no input driver of this driver's own: the frontend starts the
    * one that goes with a Windows window */
   input_driver_video_window(INPUT_WINDOW_WINDOWS, NULL);

   if (!d3d10_init_swapchain(d3d10,
            VIDEO_SCALE_W(d3d10->vp.full_dims),
            VIDEO_SCALE_H(d3d10->vp.full_dims),
#ifdef HAVE_WINDOW
            main_window.hwnd
#else
            NULL
#endif
            ))
   {
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
      /* On a window the last driver left up: if a device and swap
       * chain cannot be made on it, a new window, and once more. */
      if (     !win32_window_was_taken()
            || !win32_window_remake(d3d10, d3d10->vp.full_dims,
                  video->fullscreen)
            || !d3d10_init_swapchain(d3d10,
                  VIDEO_SCALE_W(d3d10->vp.full_dims),
                  VIDEO_SCALE_H(d3d10->vp.full_dims),
                  main_window.hwnd))
#endif
         goto error;
   }

   {
      D3D10Texture2D backBuffer;
      d3d10->swapChain->lpVtbl->GetBuffer(d3d10->swapChain, 0,
            uuidof(ID3D10Texture2D), (void**)&backBuffer);
      d3d10->device->lpVtbl->CreateRenderTargetView(d3d10->device,
            (D3D10Resource)backBuffer, NULL, &d3d10->renderTargetView);
      Release(backBuffer);
   }

   d3d10->device->lpVtbl->OMSetRenderTargets(d3d10->device, 1,
         &d3d10->renderTargetView, NULL);

   video_driver_set_output_dims(d3d10->vp.full_dims);
   d3d10->viewport.Width  = VIDEO_SCALE_W(d3d10->vp.full_dims);
   d3d10->viewport.Height = VIDEO_SCALE_H(d3d10->vp.full_dims);
   d3d10->flags          |= D3D10_ST_FLAG_RESIZE_VIEWPORT;
   if (video->force_aspect)
      d3d10->flags       |=  D3D10_ST_FLAG_KEEP_ASPECT;
   else
      d3d10->flags       &= ~D3D10_ST_FLAG_KEEP_ASPECT;
   if (video->vsync)
      d3d10->flags       |=  D3D10_ST_FLAG_VSYNC;
   else
      d3d10->flags       &= ~D3D10_ST_FLAG_VSYNC;
   d3d10->format          = video->rgb32 ?
      DXGI_FORMAT_B8G8R8X8_UNORM : DXGI_FORMAT_B5G6R5_UNORM;

   d3d10->chain.history[0].desc.Format = d3d10->format;
   d3d10->chain.history[0].desc.Usage  = D3D10_USAGE_DEFAULT;
   d3d10->chain.history[0].desc.Width  = 4;
   d3d10->chain.history[0].desc.Height = 4;

   d3d10_release_texture(&d3d10->chain.history[0]);
   d3d10_init_texture(d3d10->device, &d3d10->chain.history[0]);

   d3d10->menu.texture.desc.Usage  = D3D10_USAGE_DEFAULT;

   video_mvp_unit(d3d10->ubo_values.mvp.data, 0);

   d3d10->ubo_values.OutputSize.width  = d3d10->viewport.Width;
   d3d10->ubo_values.OutputSize.height = d3d10->viewport.Height;

   {
      D3D10_SUBRESOURCE_DATA ubo_data;
      D3D10_BUFFER_DESC desc;

      desc.ByteWidth            = sizeof(d3d10->ubo_values);
      desc.Usage                = D3D10_USAGE_DYNAMIC;
      desc.BindFlags            = D3D10_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags       = D3D10_CPU_ACCESS_WRITE;
      desc.MiscFlags            = 0;

      ubo_data.pSysMem          = &d3d10->ubo_values.mvp;
      ubo_data.SysMemPitch      = 0;
      ubo_data.SysMemSlicePitch = 0;

      d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
            &ubo_data, &d3d10->ubo);
      d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
            NULL, &d3d10->frame.ubo);
   }

   d3d10_gfx_set_rotation(d3d10, 0);

   {
      D3D10_SAMPLER_DESC desc = { D3D10_FILTER_MIN_MAG_MIP_POINT };
      desc.MaxAnisotropy      = 1;
      desc.ComparisonFunc     = D3D10_COMPARISON_NEVER;
      desc.MinLOD             = -D3D10_FLOAT32_MAX;
      desc.MaxLOD             = D3D10_FLOAT32_MAX;

      /* Initialize samplers */
      for (i = 0; i < RARCH_WRAP_MAX; i++)
      {
         switch (i)
         {
            case RARCH_WRAP_BORDER:
               desc.AddressU = D3D10_TEXTURE_ADDRESS_BORDER;
               break;

            case RARCH_WRAP_EDGE:
               desc.AddressU = D3D10_TEXTURE_ADDRESS_CLAMP;
               break;

            case RARCH_WRAP_REPEAT:
               desc.AddressU = D3D10_TEXTURE_ADDRESS_WRAP;
               break;

            case RARCH_WRAP_MIRRORED_REPEAT:
               desc.AddressU = D3D10_TEXTURE_ADDRESS_MIRROR;
               break;
         }
         desc.AddressV = desc.AddressU;
         desc.AddressW = desc.AddressU;

         desc.Filter = D3D10_FILTER_MIN_MAG_MIP_LINEAR;
         d3d10->device->lpVtbl->CreateSamplerState(d3d10->device, &desc,
               &d3d10->samplers[RARCH_FILTER_LINEAR][i]);

         desc.Filter = D3D10_FILTER_MIN_MAG_MIP_POINT;
         d3d10->device->lpVtbl->CreateSamplerState(d3d10->device, &desc,
               &d3d10->samplers[RARCH_FILTER_NEAREST][i]);
      }
   }

   d3d10_set_filtering(d3d10, 0, video->smooth, video->ctx_scaling);

   {
      static const uint32_t white = 0xffffffff;
      d3d10->sprites.white.desc.Width  = 1;
      d3d10->sprites.white.desc.Height = 1;
      d3d10->sprites.white.desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d3d10->sprites.white.sampler     =
         d3d10->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
      d3d10_init_texture(d3d10->device, &d3d10->sprites.white);
      if (d3d10->sprites.white.staging)
         d3d10_update_texture(d3d10->device, 1, 1, 0,
               DXGI_FORMAT_B8G8R8A8_UNORM, &white, &d3d10->sprites.white);
   }

   {
      D3D10_BUFFER_DESC desc;
      D3D10_SUBRESOURCE_DATA vertex_data;
      d3d10_vertex_t vertices[]    = {
         { { 0.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 0.0f, 1.0f }, { 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      };
      vertex_data.pSysMem          = vertices;
      vertex_data.SysMemPitch      = 0;
      vertex_data.SysMemSlicePitch = 0;

      desc.ByteWidth               = sizeof(vertices);
      desc.Usage                   = D3D10_USAGE_IMMUTABLE;
      desc.BindFlags               = D3D10_BIND_VERTEX_BUFFER;
      desc.CPUAccessFlags          = 0;
      desc.MiscFlags               = 0;

      d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
            &vertex_data, &d3d10->frame.vbo);
      desc.Usage                   = D3D10_USAGE_DYNAMIC;
      desc.CPUAccessFlags          = D3D10_CPU_ACCESS_WRITE;
      d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
            &vertex_data, &d3d10->menu.vbo);

      d3d10->sprites.capacity  = 16 * 1024;
      desc.ByteWidth           = sizeof(d3d10_sprite_t) * d3d10->sprites.capacity;
      d3d10->device->lpVtbl->CreateBuffer(d3d10->device, &desc,
            NULL, &d3d10->sprites.vbo);
   }

   {
      D3D10_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d10_vertex_t, position),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d10_vertex_t, texcoord),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d10_vertex_t, color),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
      };

      static const char shader[] =
"opaque"
         ;

      if (!d3d10_init_shader(
               d3d10->device, shader, sizeof(shader), NULL, "VSMain", "PSMain", NULL, desc,
               countof(desc), &d3d10->shaders[VIDEO_SHADER_STOCK_BLEND]))
         goto error;
   }

   /* gfx_display meshes, read as stored: three floats, then two 16-bit
    * and four 8-bit normalised integers. Without them meshes are
    * streamed through draw() instead. */
   {
      D3D10_BUFFER_DESC buf_desc;
      D3D10_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, 12,
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16,
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
      };
      static const char shader[] =
"mesh"
         ;
      if (!d3d10_init_shader(
               d3d10->device, shader, sizeof(shader), NULL, "VSMain", "PSMain", NULL, desc,
               countof(desc), &d3d10->mesh_shader))
         d3d10_release_shader(&d3d10->mesh_shader);
      if (!d3d10_init_shader(
               d3d10->device, "music_mesh", sizeof("music_mesh"), NULL, "VSMain", "PSMain", NULL, desc,
               countof(desc), &d3d10->music_shader))
         d3d10_release_shader(&d3d10->music_shader);


      buf_desc.ByteWidth      = sizeof(math_matrix_4x4) + 12 * sizeof(float);
      buf_desc.Usage          = D3D10_USAGE_DYNAMIC;
      buf_desc.BindFlags      = D3D10_BIND_CONSTANT_BUFFER;
      buf_desc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
      buf_desc.MiscFlags      = 0;
      if (FAILED(d3d10->device->lpVtbl->CreateBuffer(
               d3d10->device, &buf_desc, NULL, &d3d10->mesh_ubo)))
         d3d10->mesh_ubo = NULL;
   }

   {
      D3D10_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d10_sprite_t, pos),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d10_sprite_t, coords),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d10_sprite_t, colors[0]),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d10_sprite_t, colors[1]),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d10_sprite_t, colors[2]),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 3, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d10_sprite_t, colors[3]),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
         { "PARAMS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d10_sprite_t, params),
            D3D10_INPUT_PER_VERTEX_DATA, 0 },
      };

      static const char shader[] =
"sprite"
         ;

      d3d10_init_shader(d3d10->device, shader, sizeof(shader), NULL,
            NULL, "PSMainXMB", NULL, NULL, 0,
            &d3d10->sprites.shader_plastic);
      d3d10_init_shader(d3d10->device, shader, sizeof(shader), NULL,
            NULL, "PSMainXMBFont", NULL, NULL, 0,
            &d3d10->sprites.shader_font_plastic);
      if (!d3d10_init_shader(
               d3d10->device, shader, sizeof(shader), NULL, "VSMain", "PSMain", "GSMain", desc,
               countof(desc), &d3d10->sprites.shader))
         goto error;
      if (!d3d10_init_shader(
               d3d10->device, shader, sizeof(shader), NULL, "VSMain", "PSMainA8", "GSMain", desc,
               countof(desc), &d3d10->sprites.shader_font))
         goto error;
   }

#ifdef HAVE_XMB
#endif

   {
      D3D10_BLEND_DESC blend_desc = { 0 };

      blend_desc.AlphaToCoverageEnable    = FALSE;
      blend_desc.BlendEnable[0]           = TRUE;
      blend_desc.SrcBlend                 = D3D10_BLEND_SRC_ALPHA;
      blend_desc.DestBlend                = D3D10_BLEND_INV_SRC_ALPHA;
      blend_desc.BlendOp                  = D3D10_BLEND_OP_ADD;
      blend_desc.SrcBlendAlpha            = D3D10_BLEND_SRC_ALPHA;
      blend_desc.DestBlendAlpha           = D3D10_BLEND_INV_SRC_ALPHA;
      blend_desc.BlendOpAlpha             = D3D10_BLEND_OP_ADD;
      blend_desc.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
      d3d10->device->lpVtbl->CreateBlendState(d3d10->device, &blend_desc,
            &d3d10->blend_enable);

      blend_desc.SrcBlend = D3D10_BLEND_ONE;
      blend_desc.DestBlend = D3D10_BLEND_ONE;
      d3d10->device->lpVtbl->CreateBlendState(d3d10->device, &blend_desc,
            &d3d10->blend_ribbon);

      blend_desc.SrcBlend  = D3D10_BLEND_DEST_COLOR;
      d3d10->device->lpVtbl->CreateBlendState(d3d10->device, &blend_desc,
            &d3d10->blend_pipeline);

      blend_desc.BlendEnable[0] = FALSE;
      d3d10->device->lpVtbl->CreateBlendState(d3d10->device, &blend_desc,
            &d3d10->blend_disable);
   }

   {
      D3D10_RASTERIZER_DESC desc;

      desc.FillMode              = D3D10_FILL_SOLID;
      desc.CullMode              = D3D10_CULL_NONE;
      desc.FrontCounterClockwise = FALSE;
      desc.DepthBias             = 0;
      desc.DepthBiasClamp        = 0.0f;
      desc.SlopeScaledDepthBias  = 0.0f;
      desc.DepthClipEnable       = FALSE;
      desc.ScissorEnable         = TRUE;
      desc.MultisampleEnable     = FALSE;
      desc.AntialiasedLineEnable = FALSE;

      d3d10->device->lpVtbl->CreateRasterizerState(d3d10->device, &desc,
            &d3d10->state);
   }

   d3d10->device->lpVtbl->RSSetState(d3d10->device, d3d10->state);



#if 0
   if (video_driver_get_hw_context()->context_type == RETRO_HW_CONTEXT_D3D10)
   {
      d3d10->hw.enable                  = true;
      d3d10->hw.iface.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D10;
      d3d10->hw.iface.interface_version = RETRO_HW_RENDER_INTERFACE_D3D10_VERSION;
      d3d10->hw.iface.handle            = d3d10;
      d3d10->hw.iface.device            = d3d10->device;
      d3d10->hw.iface.context           = d3d10->context;
      d3d10->hw.iface.featureLevel      = d3d10->supportedFeatureLevel;
      d3d10->hw.iface.D3DCompile        = D3DCompile;
   }
#endif

#ifdef __WINRT__
   DXGICreateFactory2(&d3d10->factory);
#else
   DXGICreateFactory1(&d3d10->factory);
#endif

   {
      int         i = 0;
      int gpu_index = settings->ints.d3d10_gpu_index;

      if (d3d10->gpu_list)
         free(d3d10->gpu_list);

      d3d10->gpu_list = gfx_gpu_names_new();

      for (;;)
      {
         DXGI_ADAPTER_DESC desc = {0};

         char str[128];

         str[0] = '\0';

#ifdef __WINRT__
         if (FAILED(DXGIEnumAdapters2(d3d10->factory, i, &d3d10->adapter)))
            break;
#else
         if (FAILED(DXGIEnumAdapters1(d3d10->factory, i, &d3d10->adapter)))
            break;
#endif

         IDXGIAdapter_GetDesc(d3d10->adapter, &desc);

         utf16_to_char_string((const uint16_t*)
               desc.Description, str, sizeof(str));

         RARCH_LOG("[D3D10] Found GPU #%d: \"%s\".\n", i, str);

         gfx_gpu_names_append(&d3d10->gpu_list, str);

         if (i < D3D10_MAX_GPU_COUNT)
            d3d10->adapters[i] = d3d10->adapter;

         i++;
      }

      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D10_API, d3d10->gpu_list);

      /* The device the index was chosen as, wherever the list now
       * puts it */
      gpu_index = video_driver_gpu_index_resolve(GFX_CTX_DIRECT3D10_API,
            gpu_index, d3d10->gpu_list);

      if (0 <= gpu_index && gpu_index < i && (gpu_index < D3D10_MAX_GPU_COUNT))
      {
         RARCH_LOG("[D3D10] Using GPU #%d: \"%s\".\n", gpu_index, gfx_gpu_name_at(d3d10->gpu_list, gpu_index));
         d3d10->current_adapter = d3d10->adapters[gpu_index];
         d3d10->adapter         = d3d10->current_adapter;
      }
      else
      {
         RARCH_WARN("[D3D10] Invalid GPU index %d, using first device found.\n", gpu_index);
         d3d10->current_adapter = d3d10->adapters[0];
         d3d10->adapter         = d3d10->current_adapter;
      }
   }

   /* RGBA8 is native even when this D3D10 device cannot sample BGRA8.
    * Image producers can write that order straight into upload loans. */
   video_driver_modify_disp_flags(VIDEO_FLAG_USE_RGBA, 0);
   /* Read before the first frame */
   retro_atomic_store_release_int(&d3d10->views.fallback,
         d3d10_views_whole(d3d10, settings->uints.video_shader_subframes > 1
            && settings->bools.video_scan_subframes) ? 1 : 0);
   d3d10_views_publish(d3d10);
   return d3d10;

error:
   d3d10_gfx_free(d3d10);
   return NULL;
}

static void d3d10_init_history(d3d10_video_t* d3d10,
      unsigned width, unsigned height)
{
   int i;

   /* TODO/FIXME: should we init history to max_width/max_height instead ?
    * to prevent out of memory errors happening several frames later
    * and to reduce memory fragmentation */
   for (i = 0; i < (int)d3d10->chain.shader_preset->history_size + 1; i++)
   {
      d3d10->chain.history[i].desc.Width  = width;
      d3d10->chain.history[i].desc.Height = height;
      d3d10->chain.history[i].desc.Format = d3d10->chain.history[0].desc.Format;
      d3d10->chain.history[i].desc.Usage  = d3d10->chain.history[0].desc.Usage;
      d3d10_release_texture(&d3d10->chain.history[i]);
      d3d10_init_texture(d3d10->device, &d3d10->chain.history[i]);
      /* TODO/FIXME: clear texture ?  */
   }
   d3d10->flags &= ~D3D10_ST_FLAG_INIT_HISTORY;
}

/* @c's render targets for a frame of width x height drawn over vp_dims */
static void d3d10_chain_init_render_targets(d3d10_video_t* d3d10,
      d3d10_chain_t *c, unsigned width, unsigned height, unsigned vp_dims)
{
   size_t i;
   unsigned orig_width  = width;  /* frame size before any pass rescales it */
   unsigned orig_height = height;
   /* The viewport as the last pass sees it, before its MVP turns it */
   unsigned turned_w    = (c->rot & 1u) ? VIDEO_SCALE_H(vp_dims) : VIDEO_SCALE_W(vp_dims);
   unsigned turned_h    = (c->rot & 1u) ? VIDEO_SCALE_W(vp_dims) : VIDEO_SCALE_H(vp_dims);
   c->mvp_last_pass     = d3d10->ubo_values.mvp;
   c->rt_rot            = c->rot;
   for (i = 0; i < c->shader_preset->passes; i++)
   {
      struct video_shader_pass* pass = &c->shader_preset->pass[i];

      if (pass->fbo.flags & FBO_SCALE_FLAG_VALID)
      {
         switch (pass->fbo.type_x)
         {
            case RARCH_SCALE_INPUT:
               width *= pass->fbo.scale_x;
               break;

            case RARCH_SCALE_VIEWPORT:
               width = turned_w * pass->fbo.scale_x;
               break;

            case RARCH_SCALE_ABSOLUTE:
               width = pass->fbo.abs_x;
               break;

            case RARCH_SCALE_ORIGINAL:
               width = orig_width * pass->fbo.scale_x;
               break;

            default:
               break;
         }

         if (!width)
            width = VIDEO_SCALE_W(vp_dims);

         switch (pass->fbo.type_y)
         {
            case RARCH_SCALE_INPUT:
               height *= pass->fbo.scale_y;
               break;

            case RARCH_SCALE_VIEWPORT:
               height = turned_h * pass->fbo.scale_y;
               break;

            case RARCH_SCALE_ABSOLUTE:
               height = pass->fbo.abs_y;
               break;

            case RARCH_SCALE_ORIGINAL:
               height = orig_height * pass->fbo.scale_y;
               break;

            default:
               break;
         }

         if (!height)
            height = VIDEO_SCALE_H(vp_dims);
      }
      else if (i == (c->shader_preset->passes - 1))
      {
         width  = turned_w;
         height = turned_h;
      }

      RARCH_LOG("[D3D10] Updating framebuffer size %ux%u.\n", width, height);

      /* A last pass reading its own feedback needs a target to keep */
      if (     (i != (c->shader_preset->passes - 1))
            || d3d10_chain_feedback(c, i)
            || width  != turned_w
            || height != turned_h)
      {
         c->pass[i].viewport.Width    = width;
         c->pass[i].viewport.Height   = height;
         c->pass[i].viewport.MinDepth = 0.0;
         c->pass[i].viewport.MaxDepth = 1.0;
         c->pass[i].rt.desc.Width     = width;
         c->pass[i].rt.desc.Height    = height;
         c->pass[i].rt.desc.BindFlags = D3D10_BIND_RENDER_TARGET;
         c->pass[i].rt.desc.Format    = glslang_format_to_dxgi(
               c->pass[i].semantics.format);
         /* mipmap_input is about the pass that reads this one */
         c->pass[i].rt.desc.MiscFlags =
                  i + 1 < c->shader_preset->passes
               && c->shader_preset->pass[i + 1].mipmap
               && !dxgi_format_is_integer(c->pass[i].rt.desc.Format)
            ? D3D10_RESOURCE_MISC_GENERATE_MIPS : 0;
         d3d10_release_texture(&c->pass[i].rt);
         d3d10_init_texture(d3d10->device, &c->pass[i].rt);

         if (d3d10_chain_feedback(c, i))
         {
            static const float clear_color[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            c->pass[i].feedback.desc = c->pass[i].rt.desc;
            d3d10_release_texture(&c->pass[i].feedback);
            d3d10_init_texture(d3d10->device, &c->pass[i].feedback);
            /* Fed back from the first frame: black, not what the
             * memory held */
            if (c->pass[i].rt.rt_view)
               d3d10->device->lpVtbl->ClearRenderTargetView(d3d10->device,
                     c->pass[i].rt.rt_view, clear_color);
            if (c->pass[i].feedback.rt_view)
               d3d10->device->lpVtbl->ClearRenderTargetView(d3d10->device,
                     c->pass[i].feedback.rt_view, clear_color);
         }
      }
      else
      {
         d3d10_release_texture(&c->pass[i].rt);
         memset(&c->pass[i].rt, 0, sizeof(c->pass[i].rt));
         c->mvp_last_pass = (c == &d3d10->chain)
            ? d3d10->mvp : *video_views_turn_mvp(&d3d10->ubo_values.mvp, c->rot);
         c->pass[i].rt.size_data.x = width;
         c->pass[i].rt.size_data.y = height;
         c->pass[i].rt.size_data.z = 1.0f / width;
         c->pass[i].rt.size_data.w = 1.0f / height;
      }
   }
}

/* Each pass's values for this frame: every pass of one frame sees the
 * same frame. @one_subframe: shader sub-frames are not drawn. */
static void d3d10_chain_frame(d3d10_video_t *d3d10, d3d10_chain_t *c,
      const video_frame_info_t *video_info, uint64_t frame_count,
      bool one_subframe)
{
   unsigned i;
   uint32_t frame_time_delta = (uint32_t)video_driver_get_frame_time_delta_usec();
   float    original_fps     = video_driver_get_original_fps();
   uint32_t rotation         = c->rot;
   float    core_aspect      = video_driver_get_core_aspect();
   float    core_aspect_rot  = core_aspect;
#ifdef HAVE_REWIND
   int32_t  frame_direction  = state_manager_frame_is_reversed() ? -1 : 1;
#else
   int32_t  frame_direction  = 1;
#endif
   /* OriginalAspectRotated: 1 / aspect for 90 and 270 rotated content */
   if (rotation == 1 || rotation == 3)
      core_aspect_rot = 1 / core_aspect_rot;
   c->sensor_frame = frame_count;

   for (i = 0; i < c->shader_preset->passes; i++)
   {
      d3d10_pass_t *pass = &c->pass[i];
      if (d3d10_chain_feedback(c, i))
      {
         d3d10_texture_t tmp = pass->feedback;
         pass->feedback      = pass->rt;
         pass->rt            = tmp;
      }
      if (c->shader_preset->pass[i].frame_count_mod)
         pass->frame_count = frame_count
            % c->shader_preset->pass[i].frame_count_mod;
      else
         pass->frame_count = (uint32_t)frame_count;
      pass->frame_direction  = frame_direction;
      pass->frame_time_delta = frame_time_delta;
      pass->original_fps     = original_fps;
      pass->rotation         = rotation;
      pass->core_aspect      = core_aspect;
      pass->core_aspect_rot  = core_aspect_rot;
      /* Sub-frame info for multiframe shaders (per real content
       * frame); 1 when sub-frames are not used */
      if (!(d3d10->flags & D3D10_ST_FLAG_FRAME_DUPE_LOCK))
      {
         pass->total_subframes  = one_subframe
            ? 1 : video_info->shader_subframes;
         pass->current_subframe = 1;
         pass->swap_count       = (uint32_t)video_info->swap_count;
      }
   }
}

/* Pass @i's shaders, constants, textures and samplers, bound; with
 * @frame_view, the frame read there in place of history[0]. */
static void d3d10_chain_bind_pass(d3d10_video_t *d3d10, d3d10_chain_t *c,
      unsigned i, D3D10ShaderResourceView frame_view)
{
   unsigned j;
   D3D10RenderTargetView null_rt                        = NULL;
   D3D10ShaderResourceView textures[SLANG_NUM_BINDINGS] = { NULL };
   D3D10SamplerState       samplers[SLANG_NUM_BINDINGS] = { NULL };
   D3D10Device context                                  = d3d10->device;
   d3d10_pass_t *pass                                   = &c->pass[i];
   const float *sensors                                 =
      pass->semantics.reads_sensors
      ? input_driver_sensor_snapshot_borrow(c->sensor_frame) : NULL;
   texture_sem_t *texture_sem;

   d3d10_set_shader(context, &pass->shader);

   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      D3D10Buffer    buffer     = pass->buffers[j];
      cbuffer_sem_t* buffer_sem = &pass->semantics.cbuffers[j];

      if (buffer_sem->stage_mask && buffer_sem->uniforms)
      {
         void*          uniform_data = NULL;
         uniform_sem_t* uniform      = buffer_sem->uniforms;

         if (SUCCEEDED(buffer->lpVtbl->Map(buffer,
                     D3D10_MAP_WRITE_DISCARD, 0, (void**)&uniform_data)))
         {
            while (uniform->size)
            {
               if (uniform->param)
               {
                  float v = video_shader_param_get(uniform->param);
                  memcpy((uint8_t*)uniform_data + uniform->offset,
                        &v, sizeof(v));
               }
               else if (uniform->sensor)
                  memcpy((uint8_t*)uniform_data + uniform->offset,
                        sensors + uniform->sensor - 1, uniform->size);
               else if (uniform->data)
                  memcpy((uint8_t*)uniform_data + uniform->offset,
                        uniform->data, uniform->size);
               uniform++;
            }
            buffer->lpVtbl->Unmap(buffer);
         }

         if (buffer_sem->stage_mask & SLANG_STAGE_VERTEX_MASK)
            context->lpVtbl->VSSetConstantBuffers(context,
                  buffer_sem->binding, 1, &buffer);
         if (buffer_sem->stage_mask & SLANG_STAGE_FRAGMENT_MASK)
            context->lpVtbl->PSSetConstantBuffers(context,
                  buffer_sem->binding, 1, &buffer);
      }
   }

   context->lpVtbl->OMSetRenderTargets(context, 1, &null_rt, NULL);

   for (texture_sem = pass->semantics.textures; texture_sem->stage_mask;
         texture_sem++)
   {
      int binding       = texture_sem->binding;
      textures[binding] = *(D3D10ShaderResourceView*)
         texture_sem->texture_data;
      if (     frame_view
            && texture_sem->texture_data == (void*)&c->history[0].view)
         textures[binding] = frame_view;
      samplers[binding] = d3d10->samplers[
         texture_sem->filter == RARCH_FILTER_UNSPEC
         ? c->unspec : texture_sem->filter][texture_sem->wrap];
   }
   context->lpVtbl->PSSetShaderResources(context, 0, SLANG_NUM_BINDINGS,
         textures);
   context->lpVtbl->PSSetSamplers(context, 0, SLANG_NUM_BINDINGS, samplers);
}

/* Draws @c's passes, each into its render target, and returns the last
 * one's; NULL when the last pass draws into the target bound after, the
 * main chain's left bound for that draw. @rolling: the frame's info, when a
 * rolling scanline cuts each pass to this sub-frame's rows. */
static d3d10_texture_t *d3d10_chain_render(d3d10_video_t *d3d10,
      d3d10_chain_t *c, D3D10ShaderResourceView frame_view,
      const video_frame_info_t *rolling)
{
   unsigned i;
   d3d10_texture_t *texture = c->history;
   D3D10Device context      = d3d10->device;

   for (i = 0; i < c->shader_preset->passes; i++)
   {
      d3d10_pass_t *pass = &c->pass[i];

      /* Each draw of a view's last pass binds it, at that draw's size */
      if (!pass->rt.handle && c != &d3d10->chain)
         return NULL;
      d3d10_chain_bind_pass(d3d10, c, i, frame_view);
      if (!pass->rt.handle)
         return NULL;

      context->lpVtbl->OMSetRenderTargets(context, 1, &pass->rt.rt_view,
            NULL);
      context->lpVtbl->RSSetViewports(context, 1, &pass->viewport);
#ifdef D3D10_ROLLING_SCANLINE_SIMULATION
      {
         D3D10_RECT scissor_rect;
         scissor_rect.left  = 0;
         scissor_rect.right = pass->viewport.Width;
         if (rolling)
         {
            scissor_rect.top    = (unsigned int)(((float)pass->viewport.Height
                     / (float)rolling->shader_subframes)
                  * (float)rolling->current_subframe);
            scissor_rect.bottom = (unsigned int)(((float)pass->viewport.Height
                     / (float)rolling->shader_subframes)
                  * (float)(rolling->current_subframe + 1));
         }
         else
         {
            scissor_rect.top    = 0;
            scissor_rect.bottom = pass->viewport.Height;
         }
         context->lpVtbl->RSSetScissorRects(context, 1, &scissor_rect);
      }
#else
      (void)rolling;
#endif
      context->lpVtbl->Draw(context, 4, 0);
      if (pass->rt.desc.MiscFlags & D3D10_RESOURCE_MISC_GENERATE_MIPS)
         context->lpVtbl->GenerateMips(context, pass->rt.view);
      texture = &pass->rt;
   }
   return texture;
}

/* The views shaders' constants */
typedef struct
{
   math_matrix_4x4 mvp;
   float rect[4];
   float clamp[4];
} d3d10_views_ubo_t;

/* What a frame's placement draws read: the frame and the target the
 * placements go into */
struct d3d10_views_draw
{
   const video_frame_info_t *video_info;
   const video_views_layout_t *layout;
   D3D10RenderTargetView target;
   D3D10ShaderResourceView src;
   unsigned src_dims;
   unsigned base_rot;
};

static void d3d10_views_draw_direct(d3d10_video_t *d3d10,
      const struct d3d10_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest);
static void d3d10_views_draw_pass(d3d10_video_t *d3d10,
      const struct d3d10_views_draw *d, d3d10_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      unsigned turn);
static void d3d10_views_alpha(d3d10_video_t *d3d10, unsigned alpha);
static void d3d10_views_fill(d3d10_video_t *d3d10,
      const struct d3d10_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha);
static bool d3d10_views_make(d3d10_video_t *d3d10, d3d10_texture_t *t,
      unsigned dims);
static bool d3d10_views_retire(d3d10_video_t *d3d10, d3d10_texture_t *t);
static void d3d10_views_bind(d3d10_video_t *d3d10);
static d3d10_chain_t *d3d10_chain_clone(d3d10_video_t *d3d10,
      d3d10_chain_t *src);

/* The views compositor, with these calls bound in. The stock chain's
 * views are drawn straight from the frame in their screen's filter, so
 * their chain is the main one, never drawn; a preset's are copies of the
 * main chain's, which read its parameters. */
#define VV_FN(name)                     d3d10_vv_##name
#define VV_DRV                          d3d10_video_t
#define VV_CHAIN                        d3d10_chain_t
#define VV_PER_SCREEN
#define VV_STOCK_FILTER_AT_DRAW
#define VV_CREATE_STOCK(drv, n)         ((void*)&(drv)->chain)
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct d3d10_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     d3d10_views_draw_direct(p, d, v, r, c, n)
#define VV_PASS(p, d, f, r, c, a)       d3d10_views_draw_pass(p, d, f, r, c, \
      (d)->layout ? (((d)->base_rot + (d)->layout->turn) & 3u) : (d)->base_rot)
#define VV_ALPHA(p, d, a)               d3d10_views_alpha(p, a)
#define VV_FILL(p, d, c, a)             d3d10_views_fill(p, d, c, a)
#define VV_TARGET                       d3d10_texture_t
#define VV_TARGET_MAKE(drv, t, dims)    d3d10_views_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        d3d10_views_retire(drv, t)
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
#define VV_OWN_RETIRE(p, c, s, g)       (d3d10_own_unref(c), true)
#define VV_OWN_FREE(p, c)               d3d10_own_unref(c)
#define VV_OWN_CLONE(p, t)              d3d10_chain_clone(p, t)
#endif
#include "../video_views_draw.h"

static bool d3d10_views_allowed(const d3d10_video_t *d3d10)
{
   return !d3d10->views.failed;
}

static void d3d10_views_publish(d3d10_video_t *d3d10)
{
   bool allowed = d3d10_views_allowed(d3d10);
   retro_atomic_store_release_int(&d3d10->views.allowed,
         allowed ? 1 : 0);
   video_driver_views_publish_caps(allowed ? VIDEO_VIEWS_CAP_ROTATION : 0);
}

/* Without a map, whether one would be drawn whole: views not allowed,
 * a @rolling scanline, or the chains its views would take could not be
 * made */
static bool d3d10_views_whole(const d3d10_video_t *d3d10, bool rolling)
{
   bool stock = !d3d10->chain.shader_preset
      || !d3d10->chain.shader_preset->passes;
   return !d3d10_views_allowed(d3d10) || rolling
      || d3d10->views.chains.stock_failed
      || (   !stock && d3d10->views.chains.preset_failed
          && d3d10->views.chains.drew_preset);
}

static void d3d10_views_release(d3d10_video_t *d3d10)
{
   d3d10_release_shader(&d3d10->views.rect);
   d3d10_release_shader(&d3d10->views.layer);
   d3d10_release_shader(&d3d10->views.anaglyph);
   d3d10_release_shader(&d3d10->views.interlaced);
   Release(d3d10->views.ubo);
   Release(d3d10->views.blend_ui);
   Release(d3d10->views.blend_layer);
   Release(d3d10->views.blend_alpha);
   Release(d3d10->views.blend_fill);
   d3d10_release_texture(&d3d10->views.canvas);
   d3d10_release_texture(&d3d10->views.ui);
}

/* The shaders, constants and blend states views draw with, made on
 * first use: most sessions never draw views. */
static void d3d10_views_init(d3d10_video_t *d3d10)
{
   static const char shader[] =
"views"
      ;
   D3D10_INPUT_ELEMENT_DESC desc[3];
   D3D10_BUFFER_DESC buf_desc;
   D3D10_BLEND_DESC blend_desc;
   D3D10Device dev = d3d10->device;
   bool ok;

   desc[0].SemanticName         = "POSITION";
   desc[0].SemanticIndex        = 0;
   desc[0].Format               = DXGI_FORMAT_R32G32_FLOAT;
   desc[0].InputSlot            = 0;
   desc[0].AlignedByteOffset    = offsetof(d3d10_vertex_t, position);
   desc[0].InputSlotClass       = D3D10_INPUT_PER_VERTEX_DATA;
   desc[0].InstanceDataStepRate = 0;
   desc[1]                      = desc[0];
   desc[1].SemanticName         = "TEXCOORD";
   desc[1].AlignedByteOffset    = offsetof(d3d10_vertex_t, texcoord);
   desc[2]                      = desc[0];
   desc[2].SemanticName         = "COLOR";
   desc[2].Format               = DXGI_FORMAT_R32G32B32A32_FLOAT;
   desc[2].AlignedByteOffset    = offsetof(d3d10_vertex_t, color);

   d3d10->views.tried = true;
   ok = d3d10_init_shader(dev, shader, sizeof(shader), NULL,
            "VSMain", "PSRect", NULL, desc, 3, &d3d10->views.rect)
      && d3d10_init_shader(dev, shader, sizeof(shader), NULL,
            NULL, "PSLayer", NULL, NULL, 0, &d3d10->views.layer)
      && d3d10_init_shader(dev, shader, sizeof(shader), NULL,
            NULL, "PSAnaglyph", NULL, NULL, 0, &d3d10->views.anaglyph)
      && d3d10_init_shader(dev, shader, sizeof(shader), NULL,
            NULL, "PSInterlaced", NULL, NULL, 0, &d3d10->views.interlaced);

   buf_desc.ByteWidth      = sizeof(d3d10_views_ubo_t);
   buf_desc.Usage          = D3D10_USAGE_DYNAMIC;
   buf_desc.BindFlags      = D3D10_BIND_CONSTANT_BUFFER;
   buf_desc.CPUAccessFlags = D3D10_CPU_ACCESS_WRITE;
   buf_desc.MiscFlags      = 0;
   dev->lpVtbl->CreateBuffer(dev, &buf_desc, NULL, &d3d10->views.ubo);

   memset(&blend_desc, 0, sizeof(blend_desc));
   blend_desc.BlendEnable[0]           = TRUE;
   blend_desc.SrcBlend                 = D3D10_BLEND_SRC_ALPHA;
   blend_desc.DestBlend                = D3D10_BLEND_INV_SRC_ALPHA;
   blend_desc.BlendOp                  = D3D10_BLEND_OP_ADD;
   blend_desc.SrcBlendAlpha            = D3D10_BLEND_ONE;
   blend_desc.DestBlendAlpha           = D3D10_BLEND_INV_SRC_ALPHA;
   blend_desc.BlendOpAlpha             = D3D10_BLEND_OP_ADD;
   blend_desc.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d10->views.blend_ui);
   blend_desc.SrcBlend                 = D3D10_BLEND_ONE;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d10->views.blend_layer);
   blend_desc.SrcBlend                 = D3D10_BLEND_BLEND_FACTOR;
   blend_desc.DestBlend                = D3D10_BLEND_INV_BLEND_FACTOR;
   blend_desc.SrcBlendAlpha            = D3D10_BLEND_BLEND_FACTOR;
   blend_desc.DestBlendAlpha           = D3D10_BLEND_INV_BLEND_FACTOR;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d10->views.blend_alpha);
   blend_desc.SrcBlend                 = D3D10_BLEND_ZERO;
   blend_desc.SrcBlendAlpha            = D3D10_BLEND_ZERO;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d10->views.blend_fill);

   if (     ok
         && d3d10->views.rect.vs && d3d10->views.rect.ps
         && d3d10->views.rect.layout
         && d3d10->views.layer.ps && d3d10->views.anaglyph.ps
         && d3d10->views.interlaced.ps && d3d10->views.ubo
         && d3d10->views.blend_ui && d3d10->views.blend_layer
         && d3d10->views.blend_alpha && d3d10->views.blend_fill)
      return;
   RARCH_WARN("[D3D10] Views can't be drawn: their shaders failed.\n");
   d3d10_views_release(d3d10);
   memset(&d3d10->views.rect,       0, sizeof(d3d10->views.rect));
   memset(&d3d10->views.layer,      0, sizeof(d3d10->views.layer));
   memset(&d3d10->views.anaglyph,   0, sizeof(d3d10->views.anaglyph));
   memset(&d3d10->views.interlaced, 0, sizeof(d3d10->views.interlaced));
   d3d10->views.ubo         = NULL;
   d3d10->views.blend_ui    = NULL;
   d3d10->views.blend_layer = NULL;
   d3d10->views.blend_alpha = NULL;
   d3d10->views.blend_fill  = NULL;
   d3d10->views.failed      = true;
}

static bool d3d10_views_retire(d3d10_video_t *d3d10, d3d10_texture_t *t)
{
   (void)d3d10;
   d3d10_release_texture(t);
   memset(t, 0, sizeof(*t));
   return true;
}

/* A render target of RGBA8 sized dims */
static bool d3d10_views_make(d3d10_video_t *d3d10, d3d10_texture_t *t,
      unsigned dims)
{
   memset(t, 0, sizeof(*t));
   t->desc.Width     = VIDEO_SCALE_W(dims);
   t->desc.Height    = VIDEO_SCALE_H(dims);
   t->desc.Format    = DXGI_FORMAT_R8G8B8A8_UNORM;
   t->desc.Usage     = D3D10_USAGE_DEFAULT;
   t->desc.BindFlags = D3D10_BIND_RENDER_TARGET;
   d3d10_init_texture(d3d10->device, t);
   if (t->handle && t->view && t->rt_view)
      return true;
   RARCH_WARN("[D3D10] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   d3d10_views_retire(d3d10, t);
   return false;
}

/* Writes the views constants: @mvp, the part of the texture drawn and
 * where its filtering stops. */
static void d3d10_views_ubo(d3d10_video_t *d3d10, const math_matrix_4x4 *mvp,
      const float *rect, const float *clamp)
{
   d3d10_views_ubo_t *ubo = NULL;
   if (FAILED(d3d10->views.ubo->lpVtbl->Map(d3d10->views.ubo,
               D3D10_MAP_WRITE_DISCARD, 0, (void**)&ubo)))
      return;
   ubo->mvp = *mvp;
   memcpy(ubo->rect,  rect,  sizeof(ubo->rect));
   memcpy(ubo->clamp, clamp, sizeof(ubo->clamp));
   d3d10->views.ubo->lpVtbl->Unmap(d3d10->views.ubo);
}

/* A top-left rectangle as a viewport */
static void d3d10_views_vp(const video_views_rect_t *r, D3D10_VIEWPORT *vp)
{
   vp->TopLeftX = VIDEO_POS_X(r->pos);
   vp->TopLeftY = VIDEO_POS_Y(r->pos);
   vp->Width    = VIDEO_SCALE_W(r->dims);
   vp->Height   = VIDEO_SCALE_H(r->dims);
   vp->MinDepth = 0.0f;
   vp->MaxDepth = 1.0f;
}

/* A top-left rectangle as a scissor rectangle */
static void d3d10_views_cut(D3D10Device dev, const video_views_rect_t *r)
{
   D3D10_RECT sc;
   sc.left   = VIDEO_POS_X(r->pos);
   sc.top    = VIDEO_POS_Y(r->pos);
   sc.right  = sc.left + (LONG)VIDEO_SCALE_W(r->dims);
   sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(r->dims);
   dev->lpVtbl->RSSetScissorRects(dev, 1, &sc);
}

/* View @view of the frame over @dst, cut to @cut, as the stock chain
 * draws a copy of it: the same texels, sampled nearest when @nearest,
 * stopping at the view's edge as at a texture's. A preset view's last
 * pass may have bound its own stages before. */
static void d3d10_views_draw_direct(d3d10_video_t *d3d10,
      const struct d3d10_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest)
{
   D3D10_VIEWPORT vp;
   float rect[4], clamp[4];
   D3D10Device dev                  = d3d10->device;
   const struct retro_video_view *v = &d->video_info->views.views[view];
   float tw = (float)VIDEO_SCALE_W(d->src_dims);
   float th = (float)VIDEO_SCALE_H(d->src_dims);

   rect[0]  = (float)v->x / tw;
   rect[1]  = (float)v->y / th;
   rect[2]  = (float)(v->x + v->width)  / tw;
   rect[3]  = (float)(v->y + v->height) / th;
   clamp[0] = rect[0] + 0.5f / tw;
   clamp[1] = rect[1] + 0.5f / th;
   clamp[2] = rect[2] - 0.5f / tw;
   clamp[3] = rect[3] - 0.5f / th;
   d3d10_views_bind(d3d10);
   d3d10_views_ubo(d3d10,
         video_views_turn_mvp(&d3d10->ubo_values.mvp,
            d->layout ? ((d->base_rot + d->layout->turn) & 3u) : d->base_rot),
         rect, clamp);
   dev->lpVtbl->PSSetShader(dev, d3d10->views.rect.ps);
   dev->lpVtbl->PSSetShaderResources(dev, 0, 1, &d->src);
   dev->lpVtbl->PSSetSamplers(dev, 0, 1,
         &d3d10->samplers[nearest ? RARCH_FILTER_NEAREST
         : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);

   d3d10_views_vp(dst, &vp);
   dev->lpVtbl->RSSetViewports(dev, 1, &vp);
   d3d10_views_cut(dev, cut);
   dev->lpVtbl->Draw(dev, 4, 0);
}

/* Draws @view over the whole of @vp through @shader's pixel shader,
 * unrotated. */
static void d3d10_views_quad(d3d10_video_t *d3d10, d3d10_shader_t *shader,
      D3D10ShaderResourceView view, D3D10SamplerState sampler,
      const D3D10_VIEWPORT *vp)
{
   static const float whole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
   D3D10Device dev             = d3d10->device;
   d3d10_views_ubo(d3d10, &d3d10->ubo_values.mvp, whole, whole);
   dev->lpVtbl->PSSetShader(dev, shader->ps);
   dev->lpVtbl->PSSetShaderResources(dev, 0, 1, &view);
   dev->lpVtbl->PSSetSamplers(dev, 0, 1, &sampler);
   dev->lpVtbl->RSSetViewports(dev, 1, vp);
   dev->lpVtbl->Draw(dev, 4, 0);
}

/* The vertex stage, constants and quad every views draw uses */
static void d3d10_views_bind(d3d10_video_t *d3d10)
{
   UINT stride     = sizeof(d3d10_vertex_t);
   UINT offset     = 0;
   D3D10Device dev = d3d10->device;
   dev->lpVtbl->IASetPrimitiveTopology(dev,
         D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   dev->lpVtbl->IASetVertexBuffers(dev, 0, 1, &d3d10->frame.vbo,
         &stride, &offset);
   dev->lpVtbl->IASetInputLayout(dev, d3d10->views.rect.layout);
   dev->lpVtbl->VSSetShader(dev, d3d10->views.rect.vs);
   dev->lpVtbl->GSSetShader(dev, NULL);
   dev->lpVtbl->VSSetConstantBuffers(dev, 0, 1, &d3d10->views.ubo);
   dev->lpVtbl->PSSetConstantBuffers(dev, 0, 1, &d3d10->views.ubo);
}

/* The draws that follow at @alpha, by a constant blend the shaders' own
 * alpha takes no part in; at 255 not blended */
static void d3d10_views_alpha(d3d10_video_t *d3d10, unsigned alpha)
{
   float factor[4];
   D3D10Device dev = d3d10->device;
   if (alpha >= 255)
   {
      dev->lpVtbl->OMSetBlendState(dev, d3d10->blend_disable, NULL,
            D3D10_DEFAULT_SAMPLE_MASK);
      return;
   }
   factor[0] = factor[1] = factor[2] = factor[3] = (float)alpha / 255.0f;
   dev->lpVtbl->OMSetBlendState(dev, d3d10->views.blend_alpha, factor,
         D3D10_DEFAULT_SAMPLE_MASK);
}

/* @cut black at @alpha, for a blank inset: darkened under a quad whose
 * colour the blend takes none of, then d3d10_views_alpha's blend again.
 * The quad samples the frame, not a pass's float target, whose NaN a
 * zero factor would not hide. */
static void d3d10_views_fill(d3d10_video_t *d3d10,
      const struct d3d10_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha)
{
   D3D10_VIEWPORT vp;
   float factor[4];
   D3D10Device dev = d3d10->device;
   factor[0] = factor[1] = factor[2] = factor[3] = (float)alpha / 255.0f;
   d3d10_views_bind(d3d10);
   dev->lpVtbl->OMSetBlendState(dev, d3d10->views.blend_fill, factor,
         D3D10_DEFAULT_SAMPLE_MASK);
   d3d10_views_vp(cut, &vp);
   d3d10_views_cut(dev, cut);
   d3d10_views_quad(d3d10, &d3d10->views.rect, d->src,
         d3d10->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_EDGE], &vp);
   d3d10_views_alpha(d3d10, alpha);
}

/* A COM reference more, where there is the object */
static void d3d10_add_ref(void *object)
{
   if (object)
      ((IUnknown*)object)->lpVtbl->AddRef((IUnknown*)object);
}

/* A view's chain: @src's passes and lookup textures, referenced, with
 * semantics that read this chain's own values and textures - where
 * @src's point into @src, these point at the same place in the copy -
 * and constant buffers, render targets and history of its own. The
 * preset is @src's: its parameters are the ones edited. NULL when it
 * can't be made. */
static d3d10_chain_t *d3d10_chain_clone(d3d10_video_t *d3d10,
      d3d10_chain_t *src)
{
   unsigned i, j;
   const char *lo   = (const char*)src;
   const char *hi   = lo + sizeof(*src);
   d3d10_chain_t *c = (d3d10_chain_t*)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
#define D3D10_REBASE(ptr) (((const char*)(ptr) >= lo && (const char*)(ptr) < hi) \
      ? (void*)((char*)c + ((const char*)(ptr) - lo)) : (void*)(ptr))

   c->shader_preset = src->shader_preset;
   c->lent          = src->lent;
   c->mvp_last_pass = src->mvp_last_pass;
   for (i = 0; i < src->shader_preset->luts; i++)
   {
      c->luts[i] = src->luts[i];
      d3d10_add_ref(c->luts[i].handle);
      d3d10_add_ref(c->luts[i].view);
      d3d10_add_ref(c->luts[i].rt_view);
   }
   for (i = 0; i < src->shader_preset->passes; i++)
   {
      const d3d10_pass_t *sp = &src->pass[i];
      d3d10_pass_t *pass     = &c->pass[i];
      pass->shader           = sp->shader;
      d3d10_add_ref(pass->shader.vs);
      d3d10_add_ref(pass->shader.ps);
      d3d10_add_ref(pass->shader.gs);
      d3d10_add_ref(pass->shader.layout);
      pass->semantics          = sp->semantics;
      pass->semantics.textures = NULL;
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
         pass->semantics.cbuffers[j].uniforms = NULL;
      if (sp->semantics.textures)
      {
         int k;
         int n = sp->semantics.texture_count + 1;
         if (!(pass->semantics.textures = (texture_sem_t*)malloc(
                     n * sizeof(*pass->semantics.textures))))
            goto error;
         memcpy(pass->semantics.textures, sp->semantics.textures,
               n * sizeof(*pass->semantics.textures));
         for (k = 0; k < n; k++)
            pass->semantics.textures[k].texture_data =
               D3D10_REBASE(pass->semantics.textures[k].texture_data);
      }
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         const cbuffer_sem_t *sb = &sp->semantics.cbuffers[j];
         if (sb->uniforms)
         {
            int k;
            int n = sb->uniform_count + 1;
            uniform_sem_t *u = (uniform_sem_t*)malloc(n * sizeof(*u));
            if (!u)
               goto error;
            memcpy(u, sb->uniforms, n * sizeof(*u));
            for (k = 0; k < n; k++)
               u[k].data = D3D10_REBASE(u[k].data);
            pass->semantics.cbuffers[j].uniforms = u;
         }
         if (sp->buffers[j])
         {
            D3D10_BUFFER_DESC desc;
            sp->buffers[j]->lpVtbl->GetDesc(sp->buffers[j], &desc);
            if (FAILED(d3d10->device->lpVtbl->CreateBuffer(d3d10->device,
                        &desc, NULL, &pass->buffers[j])))
               goto error;
         }
      }
   }
#undef D3D10_REBASE
   c->refs = 1;
   /* An own chain's clone holds its template, whose lent state its
    * passes read, and counts its passes reading sensors */
   if (src->lent)
   {
      c->tpl = src;
      src->refs++;
      d3d10_sensor_readers_sync(c, &c->sensor_readers);
   }
   return c;

error:
   d3d10_chain_free(c, true);
   free(c);
   return NULL;
}

/* Frees the views' chains from index @first on */
static void d3d10_views_free_chains(d3d10_video_t *d3d10, unsigned first)
{
   unsigned i;
   for (i = first; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      d3d10_chain_t *c = (d3d10_chain_t*)d3d10->views.chains.preset[i];
      if (c)
      {
         d3d10_chain_free(c, true);
         d3d10_release_texture(&c->history[0]);
         free(c);
      }
      d3d10->views.chains.preset[i] = NULL;
   }
}

/* A preset chain for each of views [0, count) that has none, copied
 * from the main chain: nothing is compiled or read again. */
static void d3d10_views_build_chains(d3d10_video_t *d3d10)
{
   unsigned i;
   for (i = 0; i < d3d10->views.chains.count; i++)
      if (     !d3d10->views.chains.preset[i]
            && !(d3d10->views.chains.preset[i] =
               d3d10_chain_clone(d3d10, &d3d10->chain)))
         break;
   d3d10->views.chains.preset_failed = i < d3d10->views.chains.count;
}

/* Own and pending chains, and the templates they come from */
static void d3d10_views_own_free(d3d10_video_t *d3d10)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d10_vv_own_clear(d3d10, &d3d10->views.own, &d3d10->views.chains);
#endif
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Whether @c's last pass writes HDR, which views, drawn SDR, can't show */
static bool d3d10_own_writes_hdr(const d3d10_chain_t *c)
{
   const pass_semantics_t *sem =
      &c->pass[c->shader_preset->passes - 1].semantics;
   enum glslang_format format  = glslang_hdr_output_encoding(
         c->shader_preset,
         sem->explicit_format ? sem->format : SLANG_FORMAT_UNKNOWN);
   return format == SLANG_FORMAT_R16G16B16A16_SFLOAT
      || format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
}

/* Screen load @deferred's last step, on the video thread: its passes
 * into the template its slot's views are cloned from, the first clone
 * waiting for the view that wants it; or the generation failed */
static void d3d10_own_finalize(d3d10_video_t *d3d10,
      shader_load_deferred_t *deferred, d3d10_deferred_state_t *ds)
{
   d3d10_chain_t *tpl = ds->tpl;
   ds->tpl            = NULL;
   ds->shader_preset  = NULL;
   d3d10_deferred_install(ds, tpl, deferred->total_passes);
   d3d10_deferred_luts_install(d3d10, ds, tpl);
   deferred->state    = d3d10_vv_own_finalize(d3d10, &d3d10->views.own, tpl,
         deferred->screen_slot, deferred->screen_gen,
         !d3d10_own_writes_hdr(tpl)) ? SHADER_LOAD_DONE : SHADER_LOAD_FAILED;
}
#endif

/* View @v of @frame written into @t, which is its size */
static void d3d10_views_upload(d3d10_video_t *d3d10, d3d10_texture_t *t,
      const struct retro_video_view *v, const void *frame, unsigned pitch)
{
   D3D10_MAPPED_TEXTURE2D mapped;
   unsigned bpp = (d3d10->format == DXGI_FORMAT_B5G6R5_UNORM) ? 2 : 4;
   if (     !t->handle
         || FAILED(t->handle->lpVtbl->Map(t->handle, 0,
               D3D10_MAP_WRITE_DISCARD, 0, &mapped)))
      return;
   dxgi_copy(v->width, v->height, d3d10->format, pitch,
         (const uint8_t*)frame + (size_t)v->y * pitch + (size_t)v->x * bpp,
         t->desc.Format, mapped.RowPitch, mapped.pData);
   t->handle->lpVtbl->Unmap(t->handle, 0);
}

/* View @v's chain made ready and its passes drawn into their render
 * targets, but for a last pass that draws into each placement: for a
 * real @frame its view put into history[0], behind the history the
 * preset keeps - copied out of @src on the GPU where the frame was
 * uploaded there, else written straight in. @vp_dims is the size its
 * first placement is drawn at. */
static void d3d10_views_chain_frame(d3d10_video_t *d3d10, d3d10_chain_t *c,
      const struct retro_video_view *v, unsigned vp_dims,
      const void *frame, unsigned pitch, const d3d10_texture_t *src)
{
   unsigned dims = VIDEO_SCALE_PACK(v->width, v->height);

   if (frame)
   {
      unsigned k;
      unsigned n        = d3d10_chain_history(c) + 1;
      /* Written by the CPU, or copied into by the GPU */
      D3D10_USAGE usage = src ? D3D10_USAGE_DEFAULT : D3D10_USAGE_DYNAMIC;
      if (     !c->history_made
            || c->history[0].desc.Width  != v->width
            || c->history[0].desc.Height != v->height
            || c->history[0].desc.Usage  != usage
            || c->frame_format           != d3d10->format)
      {
         for (k = 0; k < n; k++)
         {
            d3d10_release_texture(&c->history[k]);
            memset(&c->history[k], 0, sizeof(c->history[k]));
            c->history[k].desc.Width  = v->width;
            c->history[k].desc.Height = v->height;
            c->history[k].desc.Format = d3d10->format;
            c->history[k].desc.Usage  = usage;
            d3d10_init_texture(d3d10->device, &c->history[k]);
            /* The staging twin is never used. */
            Release(c->history[k].staging);
            c->history[k].staging = NULL;
         }
         c->frame_format = d3d10->format;
         c->history_made = true;
      }
      else if (n > 1)
      {
         d3d10_texture_t tmp = c->history[n - 1];
         for (k = n - 1; k > 0; k--)
            c->history[k] = c->history[k - 1];
         c->history[0] = tmp;
      }
      if (src)
      {
         D3D10_BOX box;
         box.left   = v->x;
         box.top    = v->y;
         box.front  = 0;
         box.right  = v->x + v->width;
         box.bottom = v->y + v->height;
         box.back   = 1;
         if (c->history[0].handle && src->handle)
            d3d10->device->lpVtbl->CopySubresourceRegion(d3d10->device,
                  (D3D10Resource)c->history[0].handle, 0, 0, 0, 0,
                  (D3D10Resource)src->handle, 0, &box);
      }
      else
         d3d10_views_upload(d3d10, &c->history[0], v, frame, pitch);
   }

   if (     c->rt_frame_dims != dims || c->rt_vp_dims != vp_dims
         || (c->rt_rot & 1u) != (c->rot & 1u))
   {
      d3d10_chain_init_render_targets(d3d10, c, v->width, v->height,
            vp_dims);
      c->rt_frame_dims = dims;
      c->rt_vp_dims    = vp_dims;
      c->rt_rot        = c->rot;
   }
   c->output_size.x = VIDEO_SCALE_W(vp_dims);
   c->output_size.y = VIDEO_SCALE_H(vp_dims);
   c->output_size.z = 1.0f / VIDEO_SCALE_W(vp_dims);
   c->output_size.w = 1.0f / VIDEO_SCALE_H(vp_dims);
}

/* A placement through its view's chain: its last pass drawn into the
 * placement, or the render target it drew into placed there */
static void d3d10_views_draw_pass(d3d10_video_t *d3d10,
      const struct d3d10_views_draw *d, d3d10_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      unsigned turn)
{
   D3D10_VIEWPORT vp;
   UINT stride                = sizeof(d3d10_vertex_t);
   UINT offset                = 0;
   const math_matrix_4x4 *mvp = video_views_turn_mvp(&d3d10->ubo_values.mvp,
         turn);
   D3D10Device dev            = d3d10->device;

   if (c->final)
   {
      static const float whole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
      float clamp[4];
      float tw = (float)c->final->desc.Width;
      float th = (float)c->final->desc.Height;
      clamp[0] = 0.5f / tw;
      clamp[1] = 0.5f / th;
      clamp[2] = 1.0f - 0.5f / tw;
      clamp[3] = 1.0f - 0.5f / th;
      d3d10_views_bind(d3d10);
      d3d10_views_ubo(d3d10, mvp, whole, clamp);
      dev->lpVtbl->PSSetShader(dev, d3d10->views.rect.ps);
      dev->lpVtbl->PSSetShaderResources(dev, 0, 1, &c->final->view);
      dev->lpVtbl->PSSetSamplers(dev, 0, 1,
            &d3d10->samplers[c->unspec][RARCH_WRAP_EDGE]);
   }
   else
   {
      /* This placement's OutputSize and FinalViewportSize, for this
       * draw only: the passes ran sized for the first placement */
      d3d10_pass_t *last      = &c->pass[c->shader_preset->passes - 1];
      float4_t out_size       = last->rt.size_data;
      float4_t vp_size        = c->output_size;
      math_matrix_4x4 old_mvp = c->mvp_last_pass;
      bool turned             = (turn & 1u) != 0;
      c->output_size.x        = (float)VIDEO_SCALE_W(dst->dims);
      c->output_size.y        = (float)VIDEO_SCALE_H(dst->dims);
      c->output_size.z        = 1.0f / c->output_size.x;
      c->output_size.w        = 1.0f / c->output_size.y;
      last->rt.size_data.x    = turned ? c->output_size.y : c->output_size.x;
      last->rt.size_data.y    = turned ? c->output_size.x : c->output_size.y;
      last->rt.size_data.z    = turned ? c->output_size.w : c->output_size.z;
      last->rt.size_data.w    = turned ? c->output_size.z : c->output_size.w;
      c->mvp_last_pass        = *mvp;
      d3d10_chain_bind_pass(d3d10, c, c->shader_preset->passes - 1, NULL);
      c->mvp_last_pass        = old_mvp;
      last->rt.size_data      = out_size;
      c->output_size          = vp_size;
      dev->lpVtbl->IASetPrimitiveTopology(dev,
            D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      dev->lpVtbl->IASetVertexBuffers(dev, 0, 1, &d3d10->frame.vbo,
            &stride, &offset);
   }
   dev->lpVtbl->OMSetRenderTargets(dev, 1, &d->target, NULL);
   d3d10_views_vp(dst, &vp);
   dev->lpVtbl->RSSetViewports(dev, 1, &vp);
   d3d10_views_cut(dev, cut);
   dev->lpVtbl->Draw(dev, 4, 0);
}

/* Whether this frame draws its views, with each drawn view's chain
 * picked and the rectangle its first placement takes; in *blend whether
 * they draw into the canvas, in *direct the views, a bit a view, drawn
 * straight from the frame (the stock chain's). */
static bool d3d10_views_setup(d3d10_video_t *d3d10,
      const video_frame_info_t *video_info, const void *frame,
      bool *blend, unsigned *direct, d3d10_chain_t **chains,
      video_views_rect_t *rects, video_views_picks_t *picks)
{
   bool views;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen = video_info->views.num_views && layout->offscreen;
   bool stock     = !d3d10->chain.shader_preset
      || !d3d10->chain.shader_preset->passes;

   if (video_info->views.num_views && !d3d10->views.tried)
      d3d10_views_init(d3d10);
   /* Anaglyph and interlaced draw both eyes into the canvas, or without
    * one only the left eye's area into the window. */
   *blend = offscreen && !d3d10->views.failed
      && d3d10_vv_target_ensure(d3d10, &d3d10->views.canvas_target,
            &d3d10->views.canvas, layout->canvas_dims);
   /* A real frame without the blend modes frees the canvas. */
   if (frame && !offscreen)
      d3d10_vv_target_drop(d3d10, &d3d10->views.canvas_target,
            &d3d10->views.canvas);
   /* A rolling scanline is drawn by the frame's own draw. */
   views = video_info->views.num_views
      && d3d10_views_allowed(d3d10)
      && !(video_info->shader_subframes > 1 && video_info->scan_subframes)
      && video_views_fit_frame(&video_info->views,
            d3d10->views.frame_dims);
   if (views && !stock)
      d3d10_views_build_chains(d3d10);
   views = views
      && d3d10_vv_pick_chains(d3d10, &d3d10->views.chains,
            &video_info->views, layout, stock, *blend || !layout->offscreen,
            *blend ? layout->canvas_dims : video_info->dims, chains, rects,
            picks);
   *blend  = views && *blend;
   *direct = views ? picks->stocked : 0;
   if (*direct && !d3d10->views.direct_seen)
   {
      d3d10->views.direct_seen = true;
      RARCH_LOG("[D3D10] Views drawn straight from the frame.\n");
   }
   if (views && !stock && !*direct && !d3d10->views.preset_seen)
   {
      d3d10->views.preset_seen = true;
      RARCH_LOG("[D3D10] Views' presets have each view of a software "
            "frame written straight in.\n");
   }
   return views;
}

/* Draws the frame's views into the back buffer, sized as the window, or
 * with @blend into the canvas, whose halves one pass then blends into
 * the back buffer: those in @direct, a bit a view, straight from @src,
 * the others each through its chain, whose passes are drawn first, for
 * a real @frame from its view copied out of @src beside direct views,
 * else written straight out of @frame. */
static void d3d10_views_render(d3d10_video_t *d3d10,
      const video_frame_info_t *video_info, d3d10_chain_t **chains,
      const video_views_picks_t *picks,
      const video_views_rect_t *rects, const d3d10_texture_t *src,
      bool blend, unsigned direct, const void *frame, unsigned pitch,
      uint64_t frame_count, bool one_subframe)
{
   static const float clear[4]        = { 0.0f, 0.0f, 0.0f, 0.0f };
   unsigned i;
   unsigned base_rot                  = (unsigned)(d3d10->frame.rotation & 3);
   struct d3d10_views_draw d;
   bool chained                       = false;
   D3D10Device dev                    = d3d10->device;
   const video_views_layout_t *layout = &video_info->views_layout;
   D3D10RenderTargetView rtv          = d3d10->renderTargetView;
   D3D10RenderTargetView target       = blend
      ? d3d10->views.canvas.rt_view : rtv;

   for (i = 0; i < video_info->views.num_views; i++)
      chained = chained || (chains[i] && !(direct & (1u << i)));
   if (chained)
   {
      UINT stride = sizeof(d3d10_vertex_t);
      UINT offset = 0;
      dev->lpVtbl->IASetPrimitiveTopology(dev,
            D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      dev->lpVtbl->IASetVertexBuffers(dev, 0, 1, &d3d10->frame.vbo,
            &stride, &offset);
   }
   for (i = 0; i < video_info->views.num_views; i++)
   {
      d3d10_chain_t *c = chains[i];
      if (!c || (direct & (1u << i)))
         continue;
      /* an own chain's passes that set no filter take its view's */
      if (c->lent)
         c->unspec = (picks->nearest & (1u << i))
            ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR;
      c->rot = (uint8_t)((base_rot + layout->turn) & 3u);
      d3d10_views_chain_frame(d3d10, c, &video_info->views.views[i],
            rects[i].dims, frame, pitch, direct ? src : NULL);
      d3d10_chain_frame(d3d10, c, video_info, frame_count, one_subframe);
      c->final = d3d10_chain_render(d3d10, c, NULL, NULL);
   }

   d3d10_views_bind(d3d10);
   dev->lpVtbl->OMSetRenderTargets(dev, 1, &target, NULL);
   if (blend)
      dev->lpVtbl->ClearRenderTargetView(dev, target, clear);
   dev->lpVtbl->OMSetBlendState(dev, d3d10->blend_disable, NULL,
         D3D10_DEFAULT_SAMPLE_MASK);

   d.video_info = video_info;
   d.layout     = layout;
   d.target     = target;
   d.src        = src->view;
   d.src_dims   = d3d10->views.frame_dims;
   d.base_rot   = base_rot;
   d3d10_vv_draw_placements(d3d10, &d, layout, chains,
         blend || !layout->offscreen,
         blend ? layout->canvas_dims : video_info->dims, picks, direct);

   if (blend)
   {
      D3D10_VIEWPORT vp;
      D3D10ShaderResourceView none = NULL;
      vp.TopLeftX = 0;
      vp.TopLeftY = 0;
      vp.Width    = VIDEO_SCALE_W(video_info->dims);
      vp.Height   = VIDEO_SCALE_H(video_info->dims);
      vp.MinDepth = 0.0f;
      vp.MaxDepth = 1.0f;
      dev->lpVtbl->PSSetShaderResources(dev, 0, 1, &none);
      dev->lpVtbl->OMSetRenderTargets(dev, 1, &rtv, NULL);
      d3d10_views_bind(d3d10);
      {
         video_views_rect_t whole;
         whole.pos  = 0;
         whole.dims = video_info->dims;
         d3d10_views_cut(dev, &whole);
      }
      d3d10_views_quad(d3d10,
            (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
            ? &d3d10->views.interlaced : &d3d10->views.anaglyph,
            d3d10->views.canvas.view,
            d3d10->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE], &vp);
      dev->lpVtbl->PSSetShaderResources(dev, 0, 1, &none);
   }
}

/* Moves UI drawing into the UI layer, laid out at one eye's size */
static void d3d10_views_ui_begin(d3d10_video_t *d3d10,
      video_frame_info_t *video_info)
{
   static const float clear[4]        = { 0.0f, 0.0f, 0.0f, 0.0f };
   D3D10Device dev                    = d3d10->device;
   const video_views_layout_t *layout = &video_info->views_layout;
   unsigned w                         = VIDEO_SCALE_W(layout->ui_dims);
   unsigned h                         = VIDEO_SCALE_H(layout->ui_dims);

   dev->lpVtbl->OMSetRenderTargets(dev, 1, &d3d10->views.ui.rt_view, NULL);
   dev->lpVtbl->ClearRenderTargetView(dev, d3d10->views.ui.rt_view, clear);

   /* Menus and widgets size from video_info->dims, fonts from the
    * viewport and vp.full_dims. */
   video_views_ui_enter(&d3d10->views.saved, &video_info->dims,
         &d3d10->vp.full_dims, layout->ui_dims);
   d3d10->views.saved_viewport = d3d10->viewport;
   d3d10->views.saved_blend    = d3d10->blend_enable;
   d3d10->viewport.TopLeftX    = 0;
   d3d10->viewport.TopLeftY    = 0;
   d3d10->viewport.Width       = w;
   d3d10->viewport.Height      = h;
   d3d10->blend_enable         = d3d10->views.blend_ui;
   dev->lpVtbl->RSSetViewports(dev, 1, &d3d10->viewport);
}

/* Back onto the back buffer, and the UI layer into each eye's area. It
 * was drawn over transparent black, so its colour is premultiplied. */
static void d3d10_views_ui_end(d3d10_video_t *d3d10,
      video_frame_info_t *video_info)
{
   unsigned a;
   video_views_rect_t whole;
   D3D10ShaderResourceView none       = NULL;
   D3D10Device dev                    = d3d10->device;
   const video_views_layout_t *layout = &video_info->views_layout;
   /* Only full side by side places it unscaled. */
   D3D10SamplerState sampler          = d3d10->samplers[
      (layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
      ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];

   d3d10->blend_enable = d3d10->views.saved_blend;
   d3d10->viewport     = d3d10->views.saved_viewport;
   video_views_ui_leave(&d3d10->views.saved, &video_info->dims,
         &d3d10->vp.full_dims);

   dev->lpVtbl->OMSetRenderTargets(dev, 1, &d3d10->renderTargetView, NULL);
   d3d10_views_bind(d3d10);
   whole.pos  = 0;
   whole.dims = video_info->dims;
   d3d10_views_cut(dev, &whole);
   dev->lpVtbl->OMSetBlendState(dev, d3d10->views.blend_layer, NULL,
         D3D10_DEFAULT_SAMPLE_MASK);
   for (a = 0; a < layout->num_areas; a++)
   {
      D3D10_VIEWPORT vp;
      d3d10_views_vp(&layout->areas[a], &vp);
      d3d10_views_quad(d3d10, &d3d10->views.layer, d3d10->views.ui.view,
            sampler, &vp);
   }
   dev->lpVtbl->PSSetShaderResources(dev, 0, 1, &none);
   dev->lpVtbl->RSSetViewports(dev, 1, &d3d10->viewport);
}

static void d3d10_set_view_count(void *data, unsigned count)
{
   unsigned i;
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   if (!d3d10)
      return;
   d3d10->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   for (i = d3d10->views.chains.count; i < RETRO_VIDEO_VIEWS_MAX; i++)
      d3d10->views.chains.stock[i] = NULL;
   d3d10_views_free_chains(d3d10, d3d10->views.chains.count);
}

/* The frame that first draws a view copies its chain: nothing to load */
static bool d3d10_grow_view_count(void *data, unsigned count)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   if (!d3d10)
      return false;
   d3d10->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   return true;
}

/* Software frame @frame, for history[0]'s readers: copied there from
 * the lent memory it was rendered into, or written into sw_direct's
 * texture, or into history[0] through its staging twin where a preset
 * keeps it as history. */
static void d3d10_frame_upload(d3d10_video_t *d3d10, const void *frame,
      unsigned width, unsigned height, unsigned pitch, bool views,
      const video_frame_info_t *info)
{
   const struct video_shader *preset = d3d10->chain.shader_preset;
   bool history                      = preset && preset->history_size;
   bool lent                         = false;

   /* The cached frame redrawn: already where the last upload put it */
   if (     d3d10->format      == d3d10->upload.format
         && (const void*)preset == d3d10->upload.preset
         && video_frame_held_is(&d3d10->upload.held, frame,
            VIDEO_SCALE_PACK(width, height), pitch, info))
   {
      d3d10->sw_direct.active = d3d10->upload.direct;
      return;
   }
   d3d10->upload.held.held_src = NULL;
   /* Views may read the frame, so it stays mapped */
   if (!views)
   {
      unsigned lx = 0, ly = 0;
      int slot = d3d10_sw_lend_find(d3d10, frame, width, height,
            pitch, &lx, &ly);
      if ((lent = d3d10_frame_mem_push(d3d10, frame, width, height, pitch)))
         GFX_INSTR_INC(GFX_INSTR_FRAME_MEM);
      else if ((lent = d3d10_sw_lend_push(d3d10, slot, lx, ly,
                  width, height)))
         GFX_INSTR_INC(GFX_INSTR_FRAME_LENT_WINDOW);
   }
   if (!lent)
      GFX_INSTR_INC(GFX_INSTR_FRAME_COPY_HOST);
   /* For views the main chain, and its history, is not drawn */
   d3d10->sw_direct.active = !lent && (views || !history)
      && d3d10_sw_direct_upload(d3d10, width, height, pitch, frame);
   if (     !lent && !d3d10->sw_direct.active
         && d3d10->chain.history[0].staging)
      d3d10_update_texture(d3d10->device, width, height, pitch,
            d3d10->format, frame, &d3d10->chain.history[0]);
   if (!history)
   {
      video_frame_held_set(&d3d10->upload.held, frame,
            VIDEO_SCALE_PACK(width, height), pitch, info);
      d3d10->upload.preset = preset;
      d3d10->upload.format = d3d10->format;
      d3d10->upload.direct = d3d10->sw_direct.active;
   }
}

static bool d3d10_gfx_frame(
      void*               data,
      const void*         frame,
      unsigned dims,
      uint64_t            frame_count,
      unsigned            pitch,
      const char*         msg,
      video_frame_info_t* video_info)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   unsigned           k, m;
   UINT offset = 0, stride    = 0;
   d3d10_texture_t*   texture = NULL;
   d3d10_video_t      * d3d10 = (d3d10_video_t*)data;
   D3D10Device       context  = d3d10->device;
   unsigned video_width       = VIDEO_SCALE_W(video_info->dims);
   unsigned video_height      = VIDEO_SCALE_H(video_info->dims);
   bool statistics_show       = video_info->statistics_show;
   struct font_params
      *osd_params             = (struct font_params*)
      &video_info->osd_stat_params;
   const char *stat_text      = video_info->stat_text;
#ifdef HAVE_MENU
   bool menu_is_alive         = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#else
   bool menu_is_alive         = false;
#endif
   bool overlay_behind_menu   = video_info->overlay_behind_menu;
   unsigned black_frame_insertion = video_info->black_frame_insertion;
   int bfi_light_frames;
   unsigned n;
   bool nonblock_state            = video_info->input_driver_nonblock_state;
   bool runloop_is_slowmotion     = video_info->runloop_is_slowmotion;
   bool runloop_is_paused         = video_info->runloop_is_paused;
   d3d10_chain_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   video_views_picks_t view_picks;
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   unsigned views_placed;
#endif
   bool views                     = false;
   bool views_blend               = false;
   unsigned views_direct          = 0;
   bool views_per_eye             = false;
   bool views_ui                  = false;
   bool one_subframe              = black_frame_insertion || nonblock_state
      || runloop_is_slowmotion || runloop_is_paused
      || (d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE);

#ifdef HAVE_GFX_WIDGETS
   bool widgets_active        = video_info->widgets_active;
#endif

   if (d3d10->flags & D3D10_ST_FLAG_RESIZE_CHAIN)
   {
      D3D10Texture2D backBuffer = NULL;

      Release(d3d10->renderTargetView);
      /* The blur's view of the buffer is a reference to it */
      Release(d3d10->blur.target_view);
      d3d10->blur.target_view = NULL;
      d3d10->blur.target_res  = NULL;
      if (     FAILED(DXGIResizeBuffers(d3d10->swapChain,
                     0, 0, 0, (DXGI_FORMAT)0, 0))
            || FAILED(d3d10->swapChain->lpVtbl->GetBuffer(d3d10->swapChain,
                     0, uuidof(ID3D10Texture2D), (void**)&backBuffer))
            || FAILED(d3d10->device->lpVtbl->CreateRenderTargetView(
                     d3d10->device, (D3D10Resource)backBuffer,
                     NULL, &d3d10->renderTargetView)))
      {
         Release(backBuffer);
         video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
         return false;
      }
      Release(backBuffer);

      d3d10->device->lpVtbl->OMSetRenderTargets(d3d10->device, 1,
            &d3d10->renderTargetView, NULL);
      d3d10->viewport.Width               = video_width;
      d3d10->viewport.Height              = video_height;

      d3d10->ubo_values.OutputSize.width  = d3d10->viewport.Width;
      d3d10->ubo_values.OutputSize.height = d3d10->viewport.Height;

      d3d10->flags                       &= ~D3D10_ST_FLAG_RESIZE_CHAIN;
      d3d10->flags                       |=  D3D10_ST_FLAG_RESIZE_VIEWPORT;

      video_driver_set_output_dims(VIDEO_SCALE_PACK(video_width, video_height));
   }

#if 0
   /* custom viewport doesn't call apply_state_changes,
      so we can't rely on this for now */
   if (d3d10->resize_viewport)
#endif
      d3d10_update_viewport(d3d10, d3d10->views.active);

   context->lpVtbl->IASetPrimitiveTopology(context,
         D3D10_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

   if (frame && width && height)
      d3d10->views.frame_dims = VIDEO_SCALE_PACK(width, height);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   views_placed = d3d10_vv_own_placed(&video_info->views_layout, false);
   d3d10_vv_own_take(d3d10, &d3d10->views.own, &d3d10->views.chains,
         &video_info->views, views_placed, 0);
#endif
   views = d3d10_views_setup(d3d10, video_info, frame, &views_blend,
         &views_direct, view_chains, view_rects, &view_picks);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d10_vv_own_settle_templates(d3d10, &d3d10->views.own,
         &d3d10->views.chains, &video_info->views,
         views ? view_picks.wanted : 0, views_placed, 0, 0);
#endif
   /* d3d10->vp is the whole window while views draw. */
   if (views != d3d10->views.active)
   {
      d3d10->views.active = views;
      d3d10_update_viewport(d3d10, views);
   }
   /* With no map: whether one would be drawn whole */
   if (!video_views_chains_behind(&d3d10->views.chains, &video_info->views))
      retro_atomic_store_release_int(&d3d10->views.fallback,
            (video_info->views.num_views ? !views
             : d3d10_views_whole(d3d10, video_info->shader_subframes > 1
                && video_info->scan_subframes)) ? 1 : 0);
   d3d10_views_publish(d3d10);

#if 0
   if (d3d10->hw.enable)
   {
      context->lpVtbl->OMSetRenderTargets(context, 1,
            &d3d10->renderTargetView, NULL);
      context->lpVtbl->RSSetState(context, d3d10->state);
   }
#endif

   /* Views all through the preset have each view written straight into
    * a texture of its own instead (d3d10_views_chain_frame); beside
    * views drawn straight from the frame they copy theirs out of its
    * upload. */
   if (frame && width && height && (!views || views_direct))
   {
      if (d3d10->chain.shader_preset)
      {
         d3d10->chain.rot = (uint8_t)(d3d10->frame.rotation & 3);
         if (     (d3d10->chain.history[0].desc.Width  != width)
               || (d3d10->chain.history[0].desc.Height != height)
               || (d3d10->chain.rt_rot & 1u) != (d3d10->chain.rot & 1u))
            d3d10->flags |= D3D10_ST_FLAG_RESIZE_RTS;

         if (d3d10->flags & D3D10_ST_FLAG_RESIZE_RTS)
         {
            int i;
            /* Release all render targets first to avoid
             * memory fragmentation */
            for (i = 0; i < (int) d3d10->chain.shader_preset->passes; i++)
            {
               d3d10_release_texture(&d3d10->chain.pass[i].rt);
               d3d10_release_texture(&d3d10->chain.pass[i].feedback);
               memset(&d3d10->chain.pass[i].rt, 0, sizeof(d3d10->chain.pass[i].rt));
               memset(&d3d10->chain.pass[i].feedback, 0, sizeof(d3d10->chain.pass[i].feedback));
            }
         }

         if (d3d10->chain.shader_preset->history_size)
         {
            if (d3d10->flags & D3D10_ST_FLAG_INIT_HISTORY)
               d3d10_init_history(d3d10, width, height);
            else
            {
               int k;
               /* TODO/FIXME: what about frame-duping ?
                * maybe clone d3d10_texture_t with AddRef */
               d3d10_texture_t tmp = d3d10->chain.history[d3d10->chain.shader_preset->history_size];
               for (k = d3d10->chain.shader_preset->history_size; k > 0; k--)
                  d3d10->chain.history[k] = d3d10->chain.history[k - 1];
               d3d10->chain.history[0] = tmp;
            }
         }
      }

      /* either no history, or we moved a texture of
       * a different size in the front slot */
      if (     (d3d10->chain.history[0].desc.Width  != width)
            || (d3d10->chain.history[0].desc.Height != height))
      {
         d3d10->chain.history[0].desc.Width  = width;
         d3d10->chain.history[0].desc.Height = height;
         d3d10_release_texture(&d3d10->chain.history[0]);
         d3d10_init_texture(d3d10->device, &d3d10->chain.history[0]);
      }

      if (d3d10->flags & D3D10_ST_FLAG_RESIZE_RTS)
      {
         d3d10->chain.rot = (uint8_t)(d3d10->frame.rotation & 3);
         d3d10_chain_init_render_targets(d3d10, &d3d10->chain, width, height,
               d3d10->vp.dims);
         d3d10->flags &= ~D3D10_ST_FLAG_RESIZE_RTS;
      }

      if (frame != RETRO_HW_FRAME_BUFFER_VALID)
         d3d10_frame_upload(d3d10, frame, width, height, pitch, views,
               video_info);
      else
         d3d10->sw_direct.active = false;
   }
   else if (frame)
      d3d10->upload.held.held_src = NULL;   /* not uploaded: no repeat of it is kept */

   stride = sizeof(d3d10_vertex_t);
   context->lpVtbl->IASetVertexBuffers(
         context, 0, 1, (D3D10Buffer* const)&d3d10->frame.vbo,
         &stride, &offset);
   context->lpVtbl->OMSetBlendState(context, d3d10->blend_disable, NULL,
         D3D10_DEFAULT_SAMPLE_MASK);

   texture = d3d10->chain.history;

   if (d3d10->chain.shader_preset && !views)
   {
      const video_frame_info_t *rolling = NULL;
#ifdef D3D10_ROLLING_SCANLINE_SIMULATION
      if (     !one_subframe && video_info->shader_subframes > 1
            && video_info->scan_subframes)
         rolling = video_info;
#endif
      d3d10->chain.rot = (uint8_t)(d3d10->frame.rotation & 3);
      if (     (d3d10->chain.rt_rot & 1u) != (d3d10->chain.rot & 1u)
            && d3d10->chain.history[0].desc.Width
            && d3d10->chain.history[0].desc.Height)
         d3d10_chain_init_render_targets(d3d10, &d3d10->chain,
               d3d10->chain.history[0].desc.Width,
               d3d10->chain.history[0].desc.Height,
               d3d10->vp.dims);
      d3d10_chain_frame(d3d10, &d3d10->chain, video_info, frame_count,
            one_subframe);
      texture = d3d10_chain_render(d3d10, &d3d10->chain,
            d3d10->sw_direct.active ? d3d10->sw_direct.texture.view : NULL,
            rolling);
      context->lpVtbl->OMSetRenderTargets(context, 1,
            &d3d10->renderTargetView, NULL);
   }

   if (texture && !views)
   {
      d3d10_set_shader(context, &d3d10->shaders[VIDEO_SHADER_STOCK_BLEND]);
      if (d3d10->sw_direct.active && texture == d3d10->chain.history)
         context->lpVtbl->PSSetShaderResources(context, 0, 1,
               &d3d10->sw_direct.texture.view);
      else
         context->lpVtbl->PSSetShaderResources(context, 0, 1,
               &texture->view);
      context->lpVtbl->PSSetSamplers(context, 0, 1,
            &d3d10->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);
      context->lpVtbl->VSSetConstantBuffers(context, 0, 1,
            &d3d10->frame.ubo);
   }

   context->lpVtbl->ClearRenderTargetView(context, d3d10->renderTargetView,
         d3d10->clearcolor);
   context->lpVtbl->RSSetViewports(context, 1, &d3d10->frame.viewport);

#ifdef D3D10_ROLLING_SCANLINE_SIMULATION
   if (      (video_info->shader_subframes > 1)
         &&  (video_info->scan_subframes)
         &&  !black_frame_insertion
         &&  !nonblock_state
         &&  !runloop_is_slowmotion
         &&  !runloop_is_paused
         &&  (!(d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE)))
   {
      D3D10_RECT scissor_rect;

      scissor_rect.left   = 0;
      scissor_rect.top    = (unsigned int)(((float)video_height / (float)video_info->shader_subframes)
                              * (float)video_info->current_subframe);
      scissor_rect.right  = video_width ;
      scissor_rect.bottom = (unsigned int)(((float)video_height / (float)video_info->shader_subframes)
                              * (float)(video_info->current_subframe + 1));

      d3d10->device->lpVtbl->RSSetScissorRects(d3d10->device, 1,
            &scissor_rect);
   }
   else
#endif /* D3D10_ROLLING_SCANLINE_SIMULATION */
   {
      D3D10_RECT scissor_rect;

      scissor_rect.left   = 0;
      scissor_rect.top    = 0;
      scissor_rect.right  = video_width;
      scissor_rect.bottom = video_height;

      d3d10->device->lpVtbl->RSSetScissorRects(d3d10->device, 1,
            &scissor_rect);
   }

   if (views)
      d3d10_views_render(d3d10, video_info, view_chains, &view_picks,
            view_rects, d3d10->sw_direct.active ? &d3d10->sw_direct.texture
            : &d3d10->chain.history[0], views_blend, views_direct,
            frame, pitch, frame_count, one_subframe);
   else
      context->lpVtbl->Draw(context, 4, 0);
   context->lpVtbl->OMSetBlendState(context, d3d10->blend_enable, NULL,
         D3D10_DEFAULT_SAMPLE_MASK);

#ifdef D3D10_ROLLING_SCANLINE_SIMULATION
   {
      D3D10_RECT scissor_rect;

      scissor_rect.left   = 0;
      scissor_rect.top    = 0;
      scissor_rect.right  = video_width;
      scissor_rect.bottom = video_height;

      d3d10->device->lpVtbl->RSSetScissorRects(d3d10->device, 1,
            &scissor_rect);
   }
#endif /* D3D10_ROLLING_SCANLINE_SIMULATION */

   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout, d3d10_views_allowed(d3d10));
   /* A real frame without it frees the UI layer. */
   if (frame && !views_per_eye)
      d3d10_vv_target_drop(d3d10, &d3d10->views.ui_target,
            &d3d10->views.ui);
   /* Drawn and composited only when there is UI; overlays are hidden. */
   views_ui = VIDEO_VIEWS_UI_WANTED(views_per_eye,
         (d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE), msg, statistics_show,
         video_info->widgets_visible)
      && d3d10_vv_target_ensure(d3d10, &d3d10->views.ui_target,
            &d3d10->views.ui, video_info->views_layout.ui_dims);
   if (views_ui)
      d3d10_views_ui_begin(d3d10, video_info);

   if (    (d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE)
         && d3d10->menu.texture.handle)
   {
      UINT offset = 0, stride = sizeof(d3d10_vertex_t);
      if (d3d10->flags & D3D10_ST_FLAG_MENU_FULLSCREEN)
         context->lpVtbl->RSSetViewports(context, 1, &d3d10->viewport);
      else if (d3d10->views.active)
      {
         /* d3d10->vp is the whole window while views draw, so fit the
          * menu to this pass's target here. */
         struct video_viewport vp;
         D3D10_VIEWPORT menu_vp;
         vp.full_dims     = VIDEO_SCALE_PACK(
               (unsigned)d3d10->viewport.Width,
               (unsigned)d3d10->viewport.Height);
         video_driver_update_viewport(&vp, false,
               (d3d10->flags & D3D10_ST_FLAG_KEEP_ASPECT) ? true : false,
               false);
         menu_vp.TopLeftX = VIDEO_POS_X(vp.pos);
         menu_vp.TopLeftY = VIDEO_POS_Y(vp.pos);
         menu_vp.Width    = VIDEO_SCALE_W(vp.dims);
         menu_vp.Height   = VIDEO_SCALE_H(vp.dims);
         menu_vp.MinDepth = 0.0f;
         menu_vp.MaxDepth = 1.0f;
         context->lpVtbl->RSSetViewports(context, 1, &menu_vp);
      }

      d3d10_set_shader(context, &d3d10->shaders[VIDEO_SHADER_STOCK_BLEND]);
      context->lpVtbl->IASetVertexBuffers(
            context, 0, 1, (D3D10Buffer* const)&d3d10->menu.vbo,
            &stride, &offset);
      context->lpVtbl->VSSetConstantBuffers(context, 0, 1, &d3d10->ubo);
      d3d10_set_texture_and_sampler(context, 0, &d3d10->menu.texture);
      context->lpVtbl->Draw(context, 4, 0);
   }

   d3d10_set_shader(context, &d3d10->sprites.shader);
   context->lpVtbl->IASetPrimitiveTopology(context,
         D3D10_PRIMITIVE_TOPOLOGY_POINTLIST);
   context->lpVtbl->VSSetConstantBuffers(context, 0, 1, (ID3D10Buffer **
            const)&d3d10->ubo);
   context->lpVtbl->PSSetConstantBuffers(context, 0, 1, (ID3D10Buffer **
            const)&d3d10->ubo);

   d3d10->flags |= D3D10_ST_FLAG_SPRITES_ENABLE;

#ifdef HAVE_OVERLAY
   /* Touch overlays would straddle both eyes. */
   if (    (d3d10->flags & D3D10_ST_FLAG_OVERLAYS_ENABLE)
         && overlay_behind_menu && !views_per_eye)
      d3d10_render_overlay(d3d10);
#endif

#ifdef HAVE_MENU
#ifndef HAVE_GFX_WIDGETS
   if (d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE)
#endif
   {
      UINT offset = 0;
      UINT stride = sizeof(d3d10_sprite_t);
      context->lpVtbl->RSSetViewports(context, 1, &d3d10->viewport);
      context->lpVtbl->IASetVertexBuffers(
            context, 0, 1, (D3D10Buffer* const)&d3d10->sprites.vbo,
            &stride, &offset);
   }
#endif

#ifdef HAVE_MENU
   if (d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE)
      menu_driver_frame(menu_is_alive, video_info);
   else
#endif
      if (statistics_show)
      {
         if (osd_params)
         {
            UINT stride = 0, offset = 0;
            context->lpVtbl->RSSetViewports(context, 1, &d3d10->viewport);
            d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
                  d3d10->blend_enable, NULL,
                  D3D10_DEFAULT_SAMPLE_MASK);
            stride = sizeof(d3d10_sprite_t);
            context->lpVtbl->IASetVertexBuffers(
                  context, 0, 1, (D3D10Buffer* const)&d3d10->sprites.vbo,
                  &stride, &offset);
            font_driver_render_msg(d3d10,
                  stat_text, video_info->stat_text_len,
                  (const struct font_params*)osd_params, NULL);
         }
      }

#ifdef HAVE_OVERLAY
   if (     (d3d10->flags & D3D10_ST_FLAG_OVERLAYS_ENABLE)
         && !overlay_behind_menu && !views_per_eye)
      d3d10_render_overlay(d3d10);
#endif

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
   {
      /* d3d10_render_overlay binds d3d10->overlays.vbo as the
       * input vertex buffer and may set a non-screen viewport
       * (d3d10->frame.viewport when the overlay isn't
       * fullscreen).  gfx_display_d3d10_draw writes its sprite
       * vertices into d3d10->sprites.vbo via Map() but reads
       * back from whatever buffer is currently bound, so without
       * restoring the binding here the widget draws fetch the
       * wrong vertex stream and silently produce nothing on
       * screen — the widget state machine still runs, the
       * sprites still get written, but the Draw() reads from
       * overlays.vbo instead.  Mirror the OSD-msg block below:
       * screen viewport, sprite vbo, sprite blend state. */
      UINT offset = 0;
      UINT stride = sizeof(d3d10_sprite_t);
      d3d10->device->lpVtbl->RSSetViewports(d3d10->device,
            1, &d3d10->viewport);
      d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
            d3d10->blend_enable, NULL,
            D3D10_DEFAULT_SAMPLE_MASK);
      d3d10->device->lpVtbl->IASetVertexBuffers(
            d3d10->device, 0, 1,
            (D3D10Buffer* const)&d3d10->sprites.vbo,
            &stride, &offset);
      gfx_widgets_frame(video_info);
   }
#endif

   if (msg && *msg)
   {
      UINT offset = 0, stride = 0;
      d3d10->device->lpVtbl->RSSetViewports(d3d10->device,
            1, &d3d10->viewport);
      d3d10->device->lpVtbl->OMSetBlendState(d3d10->device,
            d3d10->blend_enable, NULL,
            D3D10_DEFAULT_SAMPLE_MASK);
      stride = sizeof(d3d10_sprite_t);
      d3d10->device->lpVtbl->IASetVertexBuffers(
            d3d10->device, 0, 1,
            (D3D10Buffer* const)&d3d10->sprites.vbo,
            &stride, &offset);
      font_driver_render_msg(d3d10, msg, strlen(msg), NULL, NULL);
   }
   d3d10->flags &= ~D3D10_ST_FLAG_SPRITES_ENABLE;

   if (views_ui)
      d3d10_views_ui_end(d3d10, video_info);

#ifndef __WINRT__
   video_driver_update_title(NULL);
#endif
   if (d3d10->shot && !(d3d10->flags & D3D10_ST_FLAG_FRAME_DUPE_LOCK))
   {
      d3d10_screenshot_capture(d3d10, d3d10->shot);
      d3d10->shot = NULL;
   }

   /* The recorder's copy of this frame, queued behind the render so
    * the GPU does it in its own time; read_viewport picks it up frames
    * later. Torn down when recording stops. */
   d3d10->record.streaming = video_info->gpu_recording;
   if (     video_info->gpu_recording
         || (d3d10->flags & D3D10_ST_FLAG_READBACK_PENDING))
   {
      d3d10->flags &= ~D3D10_ST_FLAG_READBACK_PENDING;
      d3d10_record_capture(d3d10);
   }
   else if (d3d10->record.enable)
      d3d10_record_free(d3d10);

   DXGIPresent(d3d10->swapChain, d3d10->swap_interval, 0);

   if (
           black_frame_insertion
        && !(d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE)
        && !nonblock_state
        && !runloop_is_slowmotion
        && !runloop_is_paused
        && (!(video_info->shader_subframes > 1)))
   {
      if (video_info->bfi_dark_frames > video_info->black_frame_insertion)
         video_info->bfi_dark_frames = video_info->black_frame_insertion;

      /* BFI now handles variable strobe strength, like on-off-off, vs on-on-off for 180hz.
         This needs to be done with duping frames instead of increased swap intervals for
         a couple reasons. Swap interval caps out at 4 in most all apis as of coding,
         and seems to be flat ignored >1 at least in modern Windows for some older APIs. */
      bfi_light_frames = video_info->black_frame_insertion - video_info->bfi_dark_frames;
      if (bfi_light_frames > 0 && !(d3d10->flags & D3D10_ST_FLAG_FRAME_DUPE_LOCK))
      {
         d3d10->flags |= D3D10_ST_FLAG_FRAME_DUPE_LOCK;
         while (bfi_light_frames > 0)
         {
            if (!(d3d10_gfx_frame(d3d10, NULL, 0, frame_count, 0, msg, video_info)))
            {
               d3d10->flags &= ~D3D10_ST_FLAG_FRAME_DUPE_LOCK;
               return false;
            }
            --bfi_light_frames;
         }
         d3d10->flags &= ~D3D10_ST_FLAG_FRAME_DUPE_LOCK;
      }

      for (n = 0; n < video_info->bfi_dark_frames; ++n)
      {
         if (!(d3d10->flags & D3D10_ST_FLAG_FRAME_DUPE_LOCK))
         {
            context->lpVtbl->OMSetRenderTargets(context, 1, &d3d10->renderTargetView, NULL);
            context->lpVtbl->ClearRenderTargetView(context, d3d10->renderTargetView, d3d10->clearcolor);
            DXGIPresent(d3d10->swapChain, d3d10->swap_interval, 0);
         }
      }
   }

   /* Frame duping for Shader Subframes, don't combine with swap_interval > 1, BFI.
      Also, a major logical use of shader sub-frames will still be shader implemented BFI
      or even rolling scan bfi, so we need to protect the menu/ff/etc from bad flickering
      from improper settings, and unnecessary performance overhead for ff, screenshots etc. */
   if (      (video_info->shader_subframes > 1)
         &&  !black_frame_insertion
         &&  !nonblock_state
         &&  !runloop_is_slowmotion
         &&  !runloop_is_paused
         &&  (!(d3d10->flags & D3D10_ST_FLAG_MENU_ENABLE))
         &&  (!(d3d10->flags & D3D10_ST_FLAG_FRAME_DUPE_LOCK)))
   {
      d3d10->flags |= D3D10_ST_FLAG_FRAME_DUPE_LOCK;

      for (k = 1; k < video_info->shader_subframes; k++)
      {
#ifdef D3D10_ROLLING_SCANLINE_SIMULATION
         video_info->current_subframe = k;
#endif /* D3D10_ROLLING_SCANLINE_SIMULATION */

         if (d3d10->chain.shader_preset)
            for (m = 0; m < d3d10->chain.shader_preset->passes; m++)
            {
               d3d10->chain.pass[m].total_subframes = video_info->shader_subframes;
               d3d10->chain.pass[m].current_subframe = k+1;
               d3d10->chain.pass[m].swap_count       = (uint32_t)(video_info->swap_count + k);
            }
         if (!d3d10_gfx_frame(d3d10, NULL, 0, frame_count, 0, msg,
                  video_info))
         {
            d3d10->flags &= ~D3D10_ST_FLAG_FRAME_DUPE_LOCK;
            return false;
         }
      }
      d3d10->flags &= ~D3D10_ST_FLAG_FRAME_DUPE_LOCK;
   }

   return true;
}

static void d3d10_gfx_set_nonblock_state(void* data, bool toggle,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return;

   if (toggle)
   {
      d3d10->flags         &= ~D3D10_ST_FLAG_VSYNC;
      d3d10->swap_interval  =  0;
   }
   else
   {
      d3d10->flags         |=  D3D10_ST_FLAG_VSYNC;
      d3d10->swap_interval  =  swap_interval;
   }
}

static bool d3d10_gfx_alive(void* data)
{
   bool quit;
   bool resize_chain    = false;
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   win32_check_window(NULL, &quit, &resize_chain, &d3d10->vp.full_dims);

   /* Set until the frame that resizes the chain clears it: this may be
    * asked again before that frame, and no resize then is not news. */
   if (resize_chain)
      d3d10->flags |=  D3D10_ST_FLAG_RESIZE_CHAIN;

   if (     (d3d10->flags & D3D10_ST_FLAG_RESIZE_CHAIN)
         && (VIDEO_SCALE_W(d3d10->vp.full_dims)  != 0)
         && (VIDEO_SCALE_H(d3d10->vp.full_dims) != 0))
      video_driver_set_output_dims(d3d10->vp.full_dims);

   return !quit;
}

static bool d3d10_gfx_suppress_screensaver(void* data, bool enable) { return false; }
static bool d3d10_gfx_has_windowed(void* data) { return true; }

static struct video_shader* d3d10_gfx_get_current_shader(void* data)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return NULL;

   return d3d10->chain.shader_preset;
}

static void d3d10_gfx_viewport_info(void* data, struct video_viewport* vp)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   *vp = d3d10->vp;
}

static void d3d10_record_free(d3d10_video_t *d3d10)
{
   unsigned i;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      Release(d3d10->record.staging[i]);
      d3d10->record.staging[i] = NULL;
   }
   record_ring_reset(&d3d10->record.ring);
   d3d10->record.dims   = 0;
   d3d10->record.enable = false;
}

/* Queues a copy of this frame's back buffer, before it is presented.
 * Starts over when the back buffer changes size or format. */
static bool d3d10_record_capture(d3d10_video_t *d3d10)
{
   D3D10Texture2D back_buffer = NULL;
   D3D10_TEXTURE2D_DESC desc;
   unsigned i, dims;
   int slot;
   unsigned made              = 0;

   d3d10->swapChain->lpVtbl->GetBuffer(d3d10->swapChain, 0,
         uuidof(ID3D10Texture2D), (void**)&back_buffer);
   if (!back_buffer)
      return false;
   back_buffer->lpVtbl->GetDesc(back_buffer, &desc);
   dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);

   if (     !d3d10->record.enable
         || d3d10->record.dims   != dims
         || d3d10->record.format != desc.Format)
      d3d10_record_free(d3d10);

   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (d3d10->record.staging[i])
         made |= 1u << i;
   /* A screenshot needs just one staging texture: they are made as a
    * recording comes to need them. */
   if (     (slot = record_ring_slot(&d3d10->record.ring, 0, made)) >= 0
         && !d3d10->record.staging[slot])
   {
      desc.Usage          = D3D10_USAGE_STAGING;
      desc.BindFlags      = 0;
      desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
      desc.MiscFlags      = 0;
      if (FAILED(d3d10->device->lpVtbl->CreateTexture2D(d3d10->device,
                  &desc, NULL, &d3d10->record.staging[slot])))
      {
         RARCH_ERR("[D3D10] Recording staging texture failed.\n");
         d3d10->record.staging[slot] = NULL;
         slot                       = -1;
      }
      else
      {
         d3d10->record.dims   = dims;
         d3d10->record.format = desc.Format;
         d3d10->record.enable = true;
      }
   }
   if (slot >= 0)
   {
      d3d10->device->lpVtbl->CopyResource(d3d10->device,
            (D3D10Resource)d3d10->record.staging[slot],
            (D3D10Resource)back_buffer);
      record_ring_shown(&d3d10->record.ring, slot);
   }
   Release(back_buffer);
   return slot >= 0;
}

/* The copy in @slot. False without @block while the GPU is at it yet. */
static bool d3d10_record_fetch(d3d10_video_t *d3d10, int slot,
      uint8_t *buffer, bool bgrx, bool block, bool *ret)
{
   D3D10_TEXTURE2D_DESC desc;
   D3D10_MAPPED_TEXTURE2D mapped;
   D3D10Texture2D staging = d3d10->record.staging[slot];
   HRESULT hr = staging->lpVtbl->Map(staging, 0, D3D10_MAP_READ,
         block ? 0 : D3D10_MAP_FLAG_DO_NOT_WAIT, &mapped);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      return false;
   if (FAILED(hr))
   {
      RARCH_ERR("[D3D10] Recording staging map failed: 0x%08lx.\n",
            (unsigned long)hr);
      *ret = false;
      return true;
   }
   staging->lpVtbl->GetDesc(staging, &desc);
   *ret = dxgi_readback_pixels(buffer, mapped.pData, mapped.RowPitch,
         desc.Format, desc.Width, desc.Height, &d3d10->vp, bgrx, 0.0f);
   staging->lpVtbl->Unmap(staging, 0);
   return true;
}

static bool d3d10_read_viewport(void* data, uint8_t* buffer, bool is_idle,
      bool bgrx)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;
   unsigned read_dims;
   int slot;
   bool ret = false;

   if (!d3d10)
      return false;

   if (d3d10->record.enable && d3d10->record.streaming)
   {
      /* The next frame in turn. The recorder treats false as "not this
       * frame" and tries again; the GPU is waited for only where the
       * recording would get too far behind. */
      record_ring_t *ring = &d3d10->record.ring;
      if (     (slot = record_ring_next(ring)) < 0
            || !d3d10_record_fetch(d3d10, slot, buffer, bgrx,
                  ring->behind >= RECORD_RING_FULL, &ret))
         return false;
      record_ring_read(ring, slot);
      return ret;
   }

   /* A screenshot: the frame drawn again, its back buffer copied before
    * Present; idle, the back buffer as it stands. That copy is waited
    * for. */
   read_dims     = d3d10->vp.dims;
   d3d10->flags |= D3D10_ST_FLAG_READBACK_PENDING;
   if (!is_idle)
      video_driver_cached_frame();
   /* A redraw can apply a pending resize, and the caller sized its
    * buffer before it. */
   if (d3d10->vp.dims != read_dims)
   {
      d3d10->flags &= ~D3D10_ST_FLAG_READBACK_PENDING;
      return false;
   }
   if (d3d10->flags & D3D10_ST_FLAG_READBACK_PENDING)
   {
      d3d10->flags &= ~D3D10_ST_FLAG_READBACK_PENDING;
      if (!d3d10_record_capture(d3d10))
         return false;
   }
   if (!d3d10->record.enable)
      return false;
   d3d10_record_fetch(d3d10, d3d10->record.ring.newest, buffer, bgrx, true,
         &ret);
   return ret;
}

static bool d3d10_gfx_read_viewport(void* data, uint8_t* buffer, bool is_idle)
{
   return d3d10_read_viewport(data, buffer, is_idle, false);
}

static bool d3d10_gfx_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   *bottom_up = false;
   return d3d10_read_viewport(data, buffer, is_idle, true);
}

/* A screenshot under way (read_viewport_begin): the visible part of its
 * frame, on its way into a texture of its own. The thread of the driver
 * asks for the rows and gives them back; who encodes them reads them. */
typedef struct d3d10_screenshot
{
   D3D10Texture2D staging;
   D3D10_MAPPED_TEXTURE2D map;
   uint8_t *converted;           /* of a format no PNG is made from */
   DXGI_FORMAT format;
   unsigned dims;
   bool failed;
} d3d10_screenshot_t;

/* The part of the back buffer that the viewport shows, before Present */
static void d3d10_screenshot_capture(d3d10_video_t *d3d10,
      d3d10_screenshot_t *shot)
{
   D3D10Texture2D back_buffer = NULL;
   D3D10_TEXTURE2D_DESC desc;
   D3D10_BOX box;
   int left, top, right, bottom;

   d3d10->swapChain->lpVtbl->GetBuffer(d3d10->swapChain, 0,
         uuidof(ID3D10Texture2D), (void**)&back_buffer);
   if (!back_buffer)
      return;
   back_buffer->lpVtbl->GetDesc(back_buffer, &desc);
   left   = MAX(VIDEO_POS_X(d3d10->vp.pos), 0);
   top    = MAX(VIDEO_POS_Y(d3d10->vp.pos), 0);
   right  = MIN(VIDEO_POS_X(d3d10->vp.pos)
         + (int)VIDEO_SCALE_W(d3d10->vp.dims), (int)desc.Width);
   bottom = MIN(VIDEO_POS_Y(d3d10->vp.pos)
         + (int)VIDEO_SCALE_H(d3d10->vp.dims), (int)desc.Height);
   if (right > left && bottom > top)
   {
      desc.Width          = (UINT)(right - left);
      desc.Height         = (UINT)(bottom - top);
      desc.MipLevels      = 1;
      desc.ArraySize      = 1;
      desc.Usage          = D3D10_USAGE_STAGING;
      desc.BindFlags      = 0;
      /* R,G,B,A is swapped in it */
      desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ | D3D10_CPU_ACCESS_WRITE;
      desc.MiscFlags      = 0;
      box.left            = (UINT)left;
      box.top             = (UINT)top;
      box.front           = 0;
      box.right           = (UINT)right;
      box.bottom          = (UINT)bottom;
      box.back            = 1;
      if (SUCCEEDED(d3d10->device->lpVtbl->CreateTexture2D(d3d10->device,
                  &desc, NULL, &shot->staging)))
      {
         d3d10->device->lpVtbl->CopySubresourceRegion(d3d10->device,
               (D3D10Resource)shot->staging, 0, 0, 0, 0,
               (D3D10Resource)back_buffer, 0, &box);
         shot->format = desc.Format;
         shot->dims   = VIDEO_SCALE_PACK(desc.Width, desc.Height);
      }
   }
   Release(back_buffer);
}

static bool d3d10_screenshot_poll(void *handle, bool block)
{
   d3d10_screenshot_t *shot = (d3d10_screenshot_t*)handle;
   HRESULT hr;
   if (shot->map.pData || shot->failed)
      return true;
   hr = shot->staging->lpVtbl->Map(shot->staging, 0, D3D10_MAP_READ_WRITE,
         block ? 0 : D3D10_MAP_FLAG_DO_NOT_WAIT, &shot->map);
   if (SUCCEEDED(hr))
      return true;
   shot->map.pData = NULL;
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      return false;
   RARCH_ERR("[D3D10] Screenshot staging map failed: 0x%08lx.\n",
         (unsigned long)hr);
   shot->failed = true;
   return true;
}

static const void *d3d10_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   d3d10_screenshot_t *shot = (d3d10_screenshot_t*)handle;
   uint8_t *rows            = (uint8_t*)shot->map.pData;
   *pitch                   = (ptrdiff_t)shot->map.RowPitch;
   return rows ? dxgi_screenshot_rows(rows, pitch, &shot->format, shot->dims,
         0.0f, &shot->converted) : NULL;
}

static void d3d10_screenshot_release(void *handle)
{
   d3d10_screenshot_t *shot = (d3d10_screenshot_t*)handle;
   if (shot->map.pData)
      shot->staging->lpVtbl->Unmap(shot->staging, 0);
   Release(shot->staging);
   free(shot->converted);
   free(shot);
}

static bool d3d10_gfx_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   d3d10_screenshot_t *shot;

   (void)hdr;
   if (     !d3d10
         || !(shot = (d3d10_screenshot_t*)calloc(1, sizeof(*shot))))
      return false;

   d3d10->shot = shot;
   video_driver_cached_frame();
   d3d10->shot = NULL;
   if (!shot->staging)
   {
      d3d10_screenshot_release(shot);
      return false;
   }

   rb->handle       = shot;
   rb->poll         = d3d10_screenshot_poll;
   rb->wait         = d3d10_screenshot_wait;
   rb->wait_hdr     = NULL;
   rb->release      = d3d10_screenshot_release;
   rb->dims         = shot->dims;
   rb->holds_driver = true;
   return true;
}

static void d3d10_set_menu_texture_frame(
      void* data, const void* frame, bool rgb32,
      unsigned dims, float alpha)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   d3d10_video_t* d3d10    = (d3d10_video_t*)data;
   settings_t*    settings = config_get_ptr();
   DXGI_FORMAT    format   = rgb32 ? DXGI_FORMAT_B8G8R8A8_UNORM :
      (DXGI_FORMAT)DXGI_FORMAT_EX_A4R4G4B4_UNORM;

   if (
            (d3d10->menu.texture.desc.Width  != width)
         || (d3d10->menu.texture.desc.Height != height)
         || (d3d10->menu.source_format != format))
   {
      d3d10->menu.texture.desc.Format = format;
      d3d10->menu.texture.desc.Width  = width;
      d3d10->menu.texture.desc.Height = height;
      d3d10_release_texture(&d3d10->menu.texture);
      d3d10_init_texture(d3d10->device, &d3d10->menu.texture);
      d3d10->menu.source_format = format;
   }

   if (d3d10->menu.texture.staging)
      d3d10_update_texture(d3d10->device, width, height, 0,
            format, frame, &d3d10->menu.texture);
   d3d10->menu.texture.sampler = d3d10->samplers
      [settings->bools.menu_linear_filter
      ? RARCH_FILTER_LINEAR
         : RARCH_FILTER_NEAREST][RARCH_WRAP_DEFAULT];
}
static void d3d10_set_menu_texture_enable(
      void* data, bool state, bool fullscreen)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (!d3d10)
      return;

   if (state)
      d3d10->flags |=  D3D10_ST_FLAG_MENU_ENABLE;
   else
      d3d10->flags &= ~D3D10_ST_FLAG_MENU_ENABLE;
   if (fullscreen)
      d3d10->flags |=  D3D10_ST_FLAG_MENU_FULLSCREEN;
   else
      d3d10->flags &= ~D3D10_ST_FLAG_MENU_FULLSCREEN;
}

static void d3d10_gfx_set_aspect_ratio(void* data,
      unsigned aspect_ratio_idx)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;
   if (d3d10)
      d3d10->flags |= D3D10_ST_FLAG_RESIZE_VIEWPORT
                    | D3D10_ST_FLAG_KEEP_ASPECT;
}

static void d3d10_gfx_apply_state_changes(void* data)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;
   if (d3d10)
	   d3d10->flags |= D3D10_ST_FLAG_RESIZE_VIEWPORT;
}

static void d3d10_gfx_set_osd_msg(
      void* data, const char *msg, size_t msg_len,
      const struct font_params *params, void* font)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;

   if (d3d10)
   {
      if (d3d10->flags & D3D10_ST_FLAG_SPRITES_ENABLE)
         font_driver_render_msg(d3d10, msg, msg_len, params, font);
   }
}

#ifdef HAVE_THREADS
typedef struct
{
   d3d10_video_t               *d3d10;
   struct texture_image        *image;
   enum texture_filter_type     filter_type;
   uintptr_t                    handle;
} d3d10_texture_cmd_t;
#endif

/* Inner load -- performs all Device-context-touching work.
 * D3D10 serialises Device calls via an internal mutex (we do
 * not set D3D10_CREATE_DEVICE_SINGLETHREADED), but the texture
 * upload path calls CopySubresourceRegion which queues
 * asynchronous GPU work.  Serialising on the video thread
 * prevents resource-lifetime races with concurrent draws. */
static uintptr_t d3d10_gfx_load_texture_internal(
      d3d10_video_t* d3d10, struct texture_image* image,
      enum texture_filter_type filter_type)
{
   d3d10_texture_t* texture = NULL;

   if (!d3d10)
      return 0;

   texture = (d3d10_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return 0;

   switch (filter_type)
   {
      case TEXTURE_FILTER_MIPMAP_LINEAR:
         texture->desc.MiscFlags = D3D10_RESOURCE_MISC_GENERATE_MIPS;
         /* fallthrough */
      case TEXTURE_FILTER_LINEAR:
         texture->sampler = d3d10->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
         break;
      case TEXTURE_FILTER_MIPMAP_NEAREST:
         texture->desc.MiscFlags = D3D10_RESOURCE_MISC_GENERATE_MIPS;
         /* fallthrough */
      case TEXTURE_FILTER_NEAREST:
         texture->sampler = d3d10->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
         break;
   }

   texture->desc.Width  = image->width;
   texture->desc.Height = image->height;
   texture->desc.Format = image->supports_rgba
      ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;

   d3d10_release_texture(texture);
   d3d10_init_texture(d3d10->device, texture);

   if (texture->staging)
      d3d10_update_texture(
            d3d10->device,
            image->width, image->height, 0,
            image->supports_rgba ? DXGI_FORMAT_R8G8B8A8_UNORM
               : DXGI_FORMAT_B8G8R8A8_UNORM, image->pixels,
            texture);

   return (uintptr_t)texture;
}

/* Inner unload -- COM Release only.  Refcounting is
 * thread-safe but does not block on GPU completion.  Running
 * on the video thread serialises with pending draws. */
static void d3d10_gfx_unload_texture_internal(uintptr_t handle)
{
   d3d10_texture_t* texture = (d3d10_texture_t*)handle;

   if (!texture)
      return;

   d3d10_release_texture(texture);
   free(texture);
}

#ifdef HAVE_THREADS
static uintptr_t d3d10_texture_load_wrap(void *data)
{
   d3d10_texture_cmd_t *cmd = (d3d10_texture_cmd_t*)data;
   cmd->handle = d3d10_gfx_load_texture_internal(
         cmd->d3d10, cmd->image, cmd->filter_type);
   return 0;
}

static uintptr_t d3d10_texture_unload_wrap(void *data)
{
   d3d10_texture_cmd_t *cmd = (d3d10_texture_cmd_t*)data;
   d3d10_gfx_unload_texture_internal(cmd->handle);
   return 0;
}
#endif

/* Map only after the previous GPU copy has finished. Addresses and pitches
 * are offered anew for each write; busy slots are never waited on. */
static bool d3d10_texture_lend_map(d3d10_texture_lend_t *lend, unsigned slot)
{
   D3D10_MAPPED_TEXTURE2D mapped;
   unsigned bit = 1u << slot;
   HRESULT hr;
   if (lend->valid & bit || lend->failed & bit)
      return true;
   hr = lend->staging[slot]->lpVtbl->Map(lend->staging[slot], 0,
         D3D10_MAP_READ_WRITE, D3D10_MAP_FLAG_DO_NOT_WAIT, &mapped);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      return false;
   if (FAILED(hr))
      lend->failed |= bit;
   else
   {
      lend->mapped[slot] = mapped;
      lend->valid |= bit;
   }
   return true;
}

static void *d3d10_gfx_texture_lend(void *data, uintptr_t id, unsigned slot,
      size_t pitch, size_t *out_pitch)
{
   d3d10_video_t *video = (d3d10_video_t*)data;
   d3d10_texture_t *texture = (d3d10_texture_t*)id;
   d3d10_texture_lend_t *lend;
   if (     !video || !video->device || !texture || !texture->handle
         || slot >= 2 || texture->desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM
         || texture->desc.MipLevels != 1
         || texture->desc.MiscFlags & D3D10_RESOURCE_MISC_GENERATE_MIPS
         || pitch != (size_t)texture->desc.Width * 4)
      return NULL;
   if (!texture->lend && !(texture->lend = (d3d10_texture_lend_t*)calloc(1,
               sizeof(*texture->lend))))
      return NULL;
   lend = texture->lend;
   if (!lend->staging[slot])
   {
      D3D10_TEXTURE2D_DESC desc = texture->desc;
      desc.BindFlags = desc.MiscFlags = 0;
      desc.Usage = D3D10_USAGE_STAGING;
      /* Surface replacement may read a loan before retiring it. */
      desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ | D3D10_CPU_ACCESS_WRITE;
      video->device->lpVtbl->CreateTexture2D(video->device, &desc, NULL,
            &lend->staging[slot]);
      if (!lend->staging[slot])
         return NULL;
   }
   if (     !d3d10_texture_lend_map(lend, slot) || lend->failed & (1u << slot)
         || lend->mapped[slot].RowPitch < pitch
         || (!out_pitch && lend->mapped[slot].RowPitch != pitch))
      return NULL;
   if (out_pitch)
      *out_pitch = lend->mapped[slot].RowPitch;
   return lend->mapped[slot].pData;
}

static bool d3d10_gfx_texture_lend_ready(void *data, uintptr_t id, unsigned slot)
{
   d3d10_texture_t *texture = (d3d10_texture_t*)id;
   (void)data;
   if (!texture || !texture->lend || slot >= 2
         || !texture->lend->staging[slot])
      return true;
   return d3d10_texture_lend_map(texture->lend, slot);
}

/* Same-size contents reuse the producer's loan when available. Other
 * frames copy through the original staging texture, without waiting if
 * its previous GPU copy is still pending. */
static enum video_texture_update d3d10_gfx_update_texture_internal(
      d3d10_video_t *d3d10, uintptr_t handle,
      const struct texture_image *image)
{
   D3D10_MAPPED_TEXTURE2D mapped;
   D3D10_BOX box;
   d3d10_texture_t *texture = (d3d10_texture_t*)handle;
   D3D10Resource upload;
   HRESULT hr;

   if (     !d3d10 || !texture || image->pix10
         || texture->desc.Width  != image->width
         || texture->desc.Height != image->height)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   if (texture->lend)
   {
      unsigned slot;
      for (slot = 0; slot < 2; slot++)
         if (image->pixels && image->pixels == texture->lend->mapped[slot].pData)
         {
            if (!image->supports_rgba)
               return VIDEO_TEXTURE_UPDATE_REFUSED;
            if (!(texture->lend->valid & (1u << slot)))
               return VIDEO_TEXTURE_UPDATE_DROPPED;
            upload = (D3D10Resource)texture->lend->staging[slot];
            texture->lend->staging[slot]->lpVtbl->Unmap(
                  texture->lend->staging[slot], 0);
            texture->lend->valid &= ~(1u << slot);
            texture->lend->mapped[slot].pData = NULL;
            goto upload;
         }
   }

   if (!texture->staging)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   hr = texture->staging->lpVtbl->Map(texture->staging, 0,
         D3D10_MAP_WRITE, D3D10_MAP_FLAG_DO_NOT_WAIT, &mapped);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   if (FAILED(hr))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   dxgi_copy(image->width, image->height,
         image->supports_rgba ? DXGI_FORMAT_R8G8B8A8_UNORM
            : DXGI_FORMAT_B8G8R8A8_UNORM, 0,
         image->pixels, texture->desc.Format, mapped.RowPitch,
         mapped.pData);
   texture->staging->lpVtbl->Unmap(texture->staging, 0);
   upload = (D3D10Resource)texture->staging;

upload:
   box.left   = 0;
   box.top    = 0;
   box.front  = 0;
   box.right  = image->width;
   box.bottom = image->height;
   box.back   = 1;
   d3d10->device->lpVtbl->CopySubresourceRegion(d3d10->device,
         (D3D10Resource)texture->handle, 0, 0, 0, 0,
         upload, 0, &box);
   if (texture->desc.MiscFlags & D3D10_RESOURCE_MISC_GENERATE_MIPS)
      d3d10->device->lpVtbl->GenerateMips(d3d10->device, texture->view);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

#ifdef HAVE_THREADS
static uintptr_t d3d10_texture_update_wrap(void *data)
{
   d3d10_texture_cmd_t *cmd = (d3d10_texture_cmd_t*)data;
   return (uintptr_t)d3d10_gfx_update_texture_internal(cmd->d3d10,
         cmd->handle, cmd->image);
}
#endif

static enum video_texture_update d3d10_gfx_update_texture(
      void *video_data, uintptr_t id, const struct texture_image *ti,
      bool threaded)
{
   d3d10_video_t *d3d10 = (d3d10_video_t*)video_data;
   if (!id || !ti || !ti->pixels)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

#ifdef HAVE_THREADS
   if (threaded)
   {
      d3d10_texture_cmd_t cmd;
      cmd.d3d10       = d3d10;
      cmd.image       = (struct texture_image*)ti;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      cmd.handle      = id;
      return (enum video_texture_update)video_thread_texture_handle(
            &cmd, d3d10_texture_update_wrap);
   }
#endif

   return d3d10_gfx_update_texture_internal(d3d10, id, ti);
}

static uintptr_t d3d10_gfx_load_texture(
      void* video_data, void* data, bool threaded,
      enum texture_filter_type filter_type)
{
   d3d10_video_t*        d3d10 = (d3d10_video_t*)video_data;
   struct texture_image* image = (struct texture_image*)data;

#ifdef HAVE_THREADS
   /* When threaded video is active, dispatch to the video
    * thread to serialise Device context access and GPU
    * resource lifetime with the video thread's draws. */
   if (threaded)
   {
      d3d10_texture_cmd_t cmd;
      cmd.d3d10       = d3d10;
      cmd.image       = image;
      cmd.filter_type = filter_type;
      cmd.handle      = 0;
      video_thread_texture_handle(&cmd, d3d10_texture_load_wrap);
      return cmd.handle;
   }
#endif

   return d3d10_gfx_load_texture_internal(d3d10, image, filter_type);
}

static void d3d10_gfx_unload_texture(void* data,
      bool threaded, uintptr_t handle)
{
   if (!handle)
      return;

#ifdef HAVE_THREADS
   if (threaded)
   {
      d3d10_texture_cmd_t cmd;
      cmd.d3d10       = (d3d10_video_t*)data;
      cmd.image       = NULL;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      cmd.handle      = handle;
      video_thread_texture_handle(&cmd, d3d10_texture_unload_wrap);
      return;
   }
#endif

   d3d10_gfx_unload_texture_internal(handle);
}

#if 0
   static bool
d3d10_get_hw_render_interface(void* data,
      const struct retro_hw_render_interface** iface)
{
   d3d10_video_t* d3d10 = (d3d10_video_t*)data;
   *iface               = (const struct retro_hw_render_interface*)
      &d3d10->hw.iface;
   return d3d10->hw.enable;
}
#endif

static uint32_t d3d10_get_flags(void *data)
{
   uint32_t flags       = 0;
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;

#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   /* a borderless fullscreen toggle restyles the window; see
    * d3d10_set_video_mode() */
   if (win32_fullscreen_in_place())
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
      BIT32_SET(flags, GFX_CTX_FLAGS_WINDOW_RESIZE_IN_PLACE);
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_EXCLUSIVE_IN_PLACE);
   }
#endif
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   BIT32_SET(flags, GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED);
   BIT32_SET(flags, GFX_CTX_FLAGS_BLACK_FRAME_INSERTION);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
   BIT32_SET(flags, GFX_CTX_FLAGS_SUBFRAME_SHADERS);
#endif
   if (d3d10 && retro_atomic_load_acquire_int(&d3d10->views.allowed))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
   if (d3d10 && retro_atomic_load_acquire_int(&d3d10->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);

   return flags;
}

/* --- GPU-native BCn compressed-texture upload (PoC) --- */
static DXGI_FORMAT d3d10_dxgi_from_gpu_format(enum texture_gpu_format fmt)
{
   switch (fmt)
   {
      case TEXTURE_GPU_FORMAT_BC1: return DXGI_FORMAT_BC1_UNORM;
      case TEXTURE_GPU_FORMAT_BC2: return DXGI_FORMAT_BC2_UNORM;
      case TEXTURE_GPU_FORMAT_BC3: return DXGI_FORMAT_BC3_UNORM;
      case TEXTURE_GPU_FORMAT_BC4: return DXGI_FORMAT_BC4_UNORM;
      case TEXTURE_GPU_FORMAT_BC5: return DXGI_FORMAT_BC5_UNORM;
      /* BC7/BPTC is a Direct3D 11 format; 10.1 has no BC7, so it is not
       * advertised here and BC7 assets take the CPU-decode fallback. */
      default:                     break;
   }
   return DXGI_FORMAT_UNKNOWN;
}

static bool d3d10_gfx_supports_texture_format(void* data,
      enum texture_gpu_format fmt)
{
   UINT        support = 0;
   d3d10_video_t* v = (d3d10_video_t*)data;
   DXGI_FORMAT dxgi    = d3d10_dxgi_from_gpu_format(fmt);
   if (!v || !v->device || dxgi == DXGI_FORMAT_UNKNOWN)
      return false;
   if (FAILED(v->device->lpVtbl->CheckFormatSupport(
         v->device, dxgi, &support)))
      return false;
   return (support & D3D10_FORMAT_SUPPORT_TEXTURE2D) != 0;
}

static uintptr_t d3d10_gfx_load_texture_compressed(void* video_data,
      const struct texture_compressed* tc, bool threaded,
      enum texture_filter_type filter_type)
{
   D3D10_SUBRESOURCE_DATA subres[IMAGE_MAX_MIPS];
   d3d10_video_t* v = (d3d10_video_t*)video_data;
   d3d10_texture_t* texture = NULL;
   DXGI_FORMAT dxgi        = DXGI_FORMAT_UNKNOWN;
   unsigned    block_bytes = 16;
   unsigned    i;

   (void)threaded;
   if (!v || !v->device || !tc || tc->num_mips == 0)
      return 0;
   dxgi = d3d10_dxgi_from_gpu_format(tc->format);
   if (dxgi == DXGI_FORMAT_UNKNOWN)
      return 0;
   if (     tc->format == TEXTURE_GPU_FORMAT_BC1
         || tc->format == TEXTURE_GPU_FORMAT_BC4)
      block_bytes = 8;

   if (!(texture = (d3d10_texture_t*)calloc(1, sizeof(*texture))))
      return 0;

   if (     filter_type == TEXTURE_FILTER_NEAREST
         || filter_type == TEXTURE_FILTER_MIPMAP_NEAREST)
      texture->sampler = v->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
   else
      texture->sampler = v->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];

   for (i = 0; i < tc->num_mips; i++)
   {
      unsigned blocks_w          = (tc->mips[i].width + 3u) >> 2;
      subres[i].pSysMem          = tc->mips[i].data;
      subres[i].SysMemPitch      = blocks_w * block_bytes;
      subres[i].SysMemSlicePitch = (UINT)tc->mips[i].size;
   }

   texture->desc.Width            = tc->mips[0].width;
   texture->desc.Height           = tc->mips[0].height;
   texture->desc.MipLevels        = tc->num_mips;
   texture->desc.ArraySize        = 1;
   texture->desc.Format           = dxgi;
   texture->desc.SampleDesc.Count = 1;
   texture->desc.Usage            = D3D10_USAGE_IMMUTABLE;
   texture->desc.BindFlags        = D3D10_BIND_SHADER_RESOURCE;

   if (FAILED(v->device->lpVtbl->CreateTexture2D(
         v->device, &texture->desc, subres, &texture->handle)))
   {
      free(texture);
      return 0;
   }

   {
      D3D10_SHADER_RESOURCE_VIEW_DESC view_desc;
      view_desc.Format                    = dxgi;
      view_desc.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
      view_desc.Texture2D.MostDetailedMip = 0;
      view_desc.Texture2D.MipLevels       = tc->num_mips;
      v->device->lpVtbl->CreateShaderResourceView(v->device,
            (D3D10Resource)texture->handle, &view_desc, &texture->view);
   }

   texture->size_data.x = (float)tc->mips[0].width;
   texture->size_data.y = (float)tc->mips[0].height;
   texture->size_data.z = 1.0f / (float)tc->mips[0].width;
   texture->size_data.w = 1.0f / (float)tc->mips[0].height;
   return (uintptr_t)texture;
}

/* DXGI carries the present interval as the SyncInterval argument of
 * Present, whose largest value is four, so this driver holds a frame
 * for at most four display intervals. */
static unsigned d3d10_get_swap_interval_cap(void *data)
{
   (void)data;
   return 4;
}

/* Restyle the existing window and let check_window report its size.
 * A failed display-mode change falls back to driver reinitialization. */
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
static void d3d10_set_video_mode(void *data, unsigned dims, bool fullscreen)
{
   (void)data;
   if (!win32_window_set_fullscreen_exclusive(dims, fullscreen))
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
}
#endif

/* The vblank the most recent present went out on, for display pacing.
 * The swapchain's statistics say so only while they describe that
 * present: a present made with sync interval 0 is on no vblank, and
 * leaves them at the last one that was. Then, and whenever the
 * statistics cannot be had, the compositor's own last vblank, as the
 * D3D11, D3D12 and Vulkan drivers read it. */
static retro_time_t d3d10_get_last_present_time(void *data)
{
   DXGI_FRAME_STATISTICS stats;
   UINT last_present    = 0;
   static LARGE_INTEGER freq;
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;

   if (!d3d10 || !d3d10->swapChain)
      return 0;
   if (     SUCCEEDED(d3d10->swapChain->lpVtbl->GetFrameStatistics(
               d3d10->swapChain, &stats))
         && SUCCEEDED(d3d10->swapChain->lpVtbl->GetLastPresentCount(
               d3d10->swapChain, &last_present))
         && stats.PresentCount == last_present
         && stats.SyncQPCTime.QuadPart
         && (freq.QuadPart || QueryPerformanceFrequency(&freq)))
      return (stats.SyncQPCTime.QuadPart / freq.QuadPart * 1000000)
           + (stats.SyncQPCTime.QuadPart % freq.QuadPart * 1000000 / freq.QuadPart);
#if !defined(__WINRT__) && !defined(_XBOX)
   return win32_dwm_last_vblank_time();
#else
   return 0;
#endif
}

/* On the wrapper's thread: the newest of the frames it has drawn that is
 * there. What it does not take in time is as good as never shown. */
static bool d3d10_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   int slot;
   record_ring_t *ring;
   unsigned not_there   = 0;
   bool ret             = false;
   d3d10_video_t *d3d10 = (d3d10_video_t*)data;
   if (!d3d10 || !d3d10->record.enable || !d3d10->record.streaming)
      return false;
   *bottom_up           = !bgrx;
   ring                 = &d3d10->record.ring;
   ring->shown          = false;
   while ((slot = record_ring_newest(ring, not_there)) >= 0)
   {
      if (d3d10_record_fetch(d3d10, slot, buffer, bgrx, false, &ret))
      {
         record_ring_skip(ring, slot);
         break;
      }
      not_there        |= 1u << slot;
   }
   return ret;
}

static bool d3d10_load_menu_masks(void *data, const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8)
{
   d3d10_video_t *video = (d3d10_video_t*)data;
   D3D10_TEXTURE2D_DESC desc = {0};
   D3D10_SHADER_RESOURCE_VIEW_DESC view = { DXGI_FORMAT_UNKNOWN };
   D3D10Texture2D array = NULL;
   D3D10ShaderResourceView all = NULL;
   UINT support = 0;
   UINT required = D3D10_FORMAT_SUPPORT_TEXTURE2D | D3D10_FORMAT_SUPPORT_SHADER_SAMPLE;
   unsigned i, j, size, pixels;
   uint8_t *coverage;
   bool linear = filter == TEXTURE_FILTER_LINEAR || filter == TEXTURE_FILTER_MIPMAP_LINEAR;
   bool mip = filter == TEXTURE_FILTER_MIPMAP_LINEAR || filter == TEXTURE_FILTER_MIPMAP_NEAREST;
   bool ok = false;

   if (!video || !video->device || !count || count > 8
         || (!linear && !mip && filter != TEXTURE_FILTER_NEAREST))
      return false;
   if (mip)
      required |= D3D10_FORMAT_SUPPORT_MIP_AUTOGEN | D3D10_FORMAT_SUPPORT_RENDER_TARGET;
   if (FAILED(video->device->lpVtbl->CheckFormatSupport(video->device,
               DXGI_FORMAT_R8_UNORM, &support)) || (support & required) != required)
      return false;
   if (!video->sprites.mask_ps)
   {
      D3DBlob blob = NULL;
      if (!d3d_builtin_shader_named("mask_array", "PSMain", "ps_4_0", &blob))
         return false;
      video->device->lpVtbl->CreatePixelShader(video->device,
            blob->lpVtbl->GetBufferPointer(blob),
            blob->lpVtbl->GetBufferSize(blob), &video->sprites.mask_ps);
      Release(blob);
      if (!video->sprites.mask_ps)
         return false;
   }

   coverage = NULL;
   if (r8 ? !gfx_menu_mask_size(images, count)
          : !(coverage = gfx_menu_mask_pack(images, count)))
      return false;
   size = images[0].width;
   pixels = size * size;
   memset(ids, 0, count * sizeof(*ids));
   desc.Width = desc.Height = size;
   desc.MipLevels        = 1;
   desc.ArraySize        = count;
   desc.Format           = DXGI_FORMAT_R8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.BindFlags        = D3D10_BIND_SHADER_RESOURCE;
   if (mip)
   {
      for (j = size; j > 1; j >>= 1)
         desc.MipLevels++;
      desc.BindFlags |= D3D10_BIND_RENDER_TARGET;
      desc.MiscFlags  = D3D10_RESOURCE_MISC_GENERATE_MIPS;
   }
   if (FAILED(video->device->lpVtbl->CreateTexture2D(video->device,
               &desc, NULL, &array)))
      goto end;
   if (mip && FAILED(video->device->lpVtbl->CreateShaderResourceView(
               video->device, (D3D10Resource)array, NULL, &all)))
      goto end;
   view.Format                    = desc.Format;
   view.ViewDimension             = D3D10_SRV_DIMENSION_TEXTURE2DARRAY;
   view.Texture2DArray.MipLevels  = desc.MipLevels;
   view.Texture2DArray.ArraySize  = 1;
   for (i = 0; i < count; i++)
   {
      d3d10_texture_t *texture = (d3d10_texture_t*)calloc(1, sizeof(*texture));
      if (!texture)
         goto end;
      ids[i] = (uintptr_t)texture;
      /* Even a single still binds a Texture2DArray view. */
      texture->menu_mask = true;
      texture->desc    = desc;
      texture->handle  = array;
      array->lpVtbl->AddRef(array);
      texture->sampler = video->samplers[linear ? RARCH_FILTER_LINEAR
            : RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
      view.Texture2DArray.FirstArraySlice = i;
      if (FAILED(video->device->lpVtbl->CreateShaderResourceView(video->device,
                  (D3D10Resource)array, &view, &texture->view)))
         goto end;
   }
   for (i = 0; i < count; i++)
      video->device->lpVtbl->UpdateSubresource(video->device,
            (D3D10Resource)array, i * desc.MipLevels, NULL,
            r8 ? (const uint8_t*)images[i].pixels : coverage + i * pixels, size, 0);
   if (all)
      video->device->lpVtbl->GenerateMips(video->device, all);
   ok = true;

end:
   if (!ok)
      for (i = 0; i < count; i++)
         d3d10_gfx_unload_texture_internal(ids[i]);
   Release(all);
   Release(array);
   free(coverage);
   return ok;
}

static const video_poke_interface_t d3d10_poke_interface = {
   d3d10_get_flags,
   d3d10_gfx_load_texture,
   d3d10_gfx_unload_texture,
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   d3d10_set_video_mode,
#else
   NULL, /* set_video_mode */
#endif
#ifdef __WINRT__
   /* UWP does not expose this information easily */
   NULL, /* get_refresh_rate */
#else
   NULL, /* refresh_rate - handled by display server */
#endif
   d3d10_set_filtering,
#ifdef __WINRT__
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
#else
   NULL, /* video_output_size - handled by display server */
   NULL, /* get_video_output_prev - handled by display server */
   NULL, /* get_video_output_next - handled by display server */
#endif
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   d3d10_gfx_set_aspect_ratio,
   d3d10_gfx_apply_state_changes,
   d3d10_set_menu_texture_frame,
   d3d10_set_menu_texture_enable,
   d3d10_gfx_set_osd_msg,
   win32_show_cursor,
   NULL, /* grab_mouse_toggle */
   d3d10_gfx_get_current_shader,
   d3d10_get_current_software_framebuffer,
#if 0
   d3d10_get_hw_render_interface,
#else
   NULL, /* get_hw_render_interface */
#endif
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
   d3d10_gfx_supports_texture_format,
   d3d10_gfx_load_texture_compressed,
   NULL, /* present_last */
   d3d10_get_last_present_time,
   NULL, /* hw_ring_install */
   NULL, /* hw_ring_fence_new */
   NULL, /* hw_ring_fence_free */
   NULL, /* hw_ring_fence_signal */
   NULL, /* hw_ring_fence_wait */
   NULL, /* hw_ring_capture */
   NULL, /* hw_ring_present_slot */
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   d3d10_gfx_update_texture,
   d3d10_get_swap_interval_cap,
   d3d10_gfx_texture_lend,
   d3d10_gfx_texture_lend_ready,
   NULL, /* get_last_present_wait */
   d3d10_set_view_count,
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   NULL, /* set_frame_format */
   d3d10_frame_mem_alloc,
   d3d10_frame_mem_ready,
   d3d10_frame_mem_free,
   NULL, /* get_device */
   NULL, /* import_texture */
   NULL, /* get_last_present_sync */
   d3d10_record_read,
   NULL, /* import_movie_frame */
   NULL, /* get_menu_framebuffer */
   NULL, /* menu_mem_alloc */
   0,    /* menu_mem_pitch_align */
   true, /* texture_lend_per_write */
   NULL, /* driver_pacing_set */
   NULL, /* driver_pacing_wait */
   NULL, /* driver_pacing_mark */
   NULL, /* prepare_import_texture */
   d3d10_frame_mem_map,
   NULL, /* present_immediate */
   NULL, /* hw_context_destroyed */
   NULL, /* get_last_present_frame */
   d3d10_gfx_read_viewport_begin,
   d3d10_load_menu_masks,
   NULL, /* record_acquire */
   d3d10_grow_view_count,
   true  /* shader_off_posts */
};

static void d3d10_gfx_get_poke_interface(void* data, const video_poke_interface_t** iface)
{
   *iface = &d3d10_poke_interface;
}

#if defined(HAVE_GFX_WIDGETS)
static bool d3d10_gfx_widgets_enabled(void *data)
{
   (void)data;
   return true;
}
#endif

static font_renderer_t d3d10_font = {
   d3d10_font_init,
   d3d10_font_free,
   d3d10_font_render_msg,
   "d3d10",
   d3d10_font_get_glyph,
   d3d10_font_bind_block,
   NULL, /* flush */
   d3d10_font_get_message_width,
   d3d10_font_get_line_metrics
};

video_driver_t video_d3d10 = {
   d3d10_gfx_init,
   d3d10_gfx_frame,
   d3d10_gfx_set_nonblock_state,
   d3d10_gfx_alive,
   win32_has_focus,
   d3d10_gfx_suppress_screensaver,
   d3d10_gfx_has_windowed,
   d3d10_gfx_set_shader,
   d3d10_gfx_free,
   "d3d10",
   NULL, /* set_viewport */
   d3d10_gfx_set_rotation,
   d3d10_gfx_viewport_info,
   d3d10_gfx_read_viewport,
#ifdef HAVE_OVERLAY
   d3d10_get_overlay_interface,
#endif
   d3d10_gfx_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   d3d10_shader_load_begin,
   d3d10_shader_load_step,
#if defined(HAVE_GFX_WIDGETS)
   d3d10_gfx_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
   NULL, /* read_viewport_hdr */
   &d3d10_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   d3d10_gfx_read_viewport_bgrx,
   false, /* max_geometry_in_place */
   false, /* views_images */
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   1u << RARCH_SHADER_SLANG, /* screen_presets */
   0,    /* unpadded_tail_alignment */
   true  /* shader_loads_away */
#else
   0,    /* screen_presets */
   0,    /* unpadded_tail_alignment */
   false /* shader_loads_away */
#endif
};

static enum video_texture_update gfx_display_d3d10_music_upload(void *data,
      uintptr_t handle, unsigned row, const void *pixels)
{
   d3d10_video_t *video = (d3d10_video_t*)data;
   d3d10_texture_t *texture = (d3d10_texture_t*)handle;
   D3D10_BOX box;
   if (!video || !texture || !pixels || !video->music_shader.vs
         || texture->desc.Width != 484 || texture->desc.Height != 256 || row >= 256
         || (texture->desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM
            && texture->desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) return VIDEO_TEXTURE_UPDATE_REFUSED;
   memset(&box, 0, sizeof(box));
   box.top = row; box.right = 484; box.bottom = row + 1; box.back = 1;
   video->device->lpVtbl->UpdateSubresource(video->device,
         (D3D10Resource)texture->handle, 0, &box, pixels, 484 * 4, 0);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

gfx_display_ctx_driver_t gfx_display_ctx_d3d10 = {
   gfx_display_d3d10_draw,
   gfx_display_d3d10_draw_pipeline,
   gfx_display_d3d10_blend_begin,
   gfx_display_d3d10_blend_end,
   NULL,                                     /* get_default_mvp        */
   NULL,                                     /* get_default_vertices   */
   NULL,                                     /* get_default_tex_coords */
   &d3d10_font,
   GFX_VIDEO_DRIVER_DIRECT3D10,
   "d3d10",
   true,
   true,
   gfx_display_d3d10_scissor_begin,
   gfx_display_d3d10_scissor_end,
   gfx_display_d3d10_mesh_draw,
   gfx_display_d3d10_bloom_begin,
   gfx_display_d3d10_bloom_end,
   NULL,                                     /* bloom_composite */
   gfx_display_d3d10_effect_install,
   NULL,                                     /* media_shader_draw */
   gfx_display_d3d10_blur_rect,
   gfx_display_d3d10_music_upload,
};
