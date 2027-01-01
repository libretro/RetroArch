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

/* Direct3D 11 driver.
 *
 * Minimum version : Direct3D 11.0 (Feature Level 11.0) (2009)
 * Minimum OS      : Windows Vista, Windows 7
 * Recommended OS  : Windows 7 and/or later
 */

#define CINTERFACE
#define COBJMACROS
#ifdef CINTERFACE
#define D3D11_NO_HELPERS
#endif

#include <compat/win32_guid.h>
#include <string.h>
#include <malloc.h>
#include <limits.h>

#include <retro_inline.h>
#include "../common/video_views_mvp.h"
#include <boolean.h>
#include <retro_math.h>

#include <string/stdstring.h>
#include <gfx/scaler/pixconv.h>
#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <encodings/utf.h>
#include "../gpu_names.h"
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <formats/image_yuv_blit.h>
#include "../common/video_import_color.h"
#include "../common/media_history.h"

#include <dxgi.h>

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include "../common/menu_bloom.h"
#include "../font_driver.h"
#include "../../record/drivers/record_pyrowave.h"
#include "../../record/record_pyrowave_receiver.h"
#include "../common/win32_common.h"
#include "../video_shader_parse.h"
#include "../gfx_instrument.h"
#include "../gfx_menu_mask.h"
#include "../video_frame_held.h"
#include "../common/record_ring.h"
#include "../../verbosity.h"
#include "../video_backdrop.h"
#include "../../configuration.h"
#include "../../retroarch.h"
#include "../../performance_counters.h"
#include "../../menu/menu_driver.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif
#include "../../input/input_driver.h"

#include "../common/d3d_common.h"
#include "../common/dxgi_common.h"
#include <libretro.h>
#include <libretro_d3d11.h>
#include "../common/d3dcompiler_common.h"
#include "../common/d3d_pass_code.h"
#include "../common/d3d_builtin.h"
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include "../common/d3d11_deferred_proxy.h"
#include "../common/d3d11_hw_interface.h"
#include "../common/d3d11_turns.h"
#include "../video_thread_hw_fence.h"
/* slang_process.h is self-contained - it only defines types and
 * constants used by pass state.  The actual slang_process() call
 * sites remain guarded with HAVE_SLANG and a compiler that prints
 * text: SPIRV-Cross or rslc. */
#include "../drivers_shader/slang_process.h"
#include "../drivers_shader/slang_rect.h"
#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif

/* Frames a hardware decoder made on a device of its own, through
 * shared NT handles and fences (import_texture) */
#if (defined(HAVE_RMP4) || defined(HAVE_RWEBM)) && !defined(__WINRT__)
#define D3D11_FRAME_IMPORT
#include <d3d11_4.h>
#include "../common/d3d11_video_decode.h"
#endif

#ifdef __WINRT__
#include "../../os/uwp/uwp_func.h"
#else
#ifdef __cplusplus
extern const GUID DECLSPEC_SELECTANY libretro_IID_IDXGIFactory5 = { 0x7632e1f5,0xee65,0x4dca, { 0x87,0xfd,0x84,0xcd,0x75,0xf8,0x83,0x8d } };
#else
const GUID DECLSPEC_SELECTANY libretro_IID_IDXGIFactory5 = { 0x7632e1f5,0xee65,0x4dca, { 0x87,0xfd,0x84,0xcd,0x75,0xf8,0x83,0x8d } };
#endif
#endif

#define D3D11_MAX_GPU_COUNT 16

enum d3d11_state_flags
{
   D3D11_ST_FLAG_VSYNC               = (1 << 0),
   D3D11_ST_FLAG_WAITABLE_SWAPCHAINS = (1 << 1),
   D3D11_ST_FLAG_RESIZE_CHAIN        = (1 << 2),
   D3D11_ST_FLAG_KEEP_ASPECT         = (1 << 3),
   D3D11_ST_FLAG_RESIZE_VIEWPORT     = (1 << 4),
   D3D11_ST_FLAG_RESIZE_RTS          = (1 << 5), /* RT = Render Target */
   D3D11_ST_FLAG_INIT_HISTORY        = (1 << 6),
   D3D11_ST_FLAG_HAS_FLIP_MODEL      = (1 << 7),
   D3D11_ST_FLAG_HAS_ALLOW_TEARING   = (1 << 8),
   D3D11_ST_FLAG_HW_IFACE_ENABLE     = (1 << 9),
   D3D11_ST_FLAG_HDR_SUPPORT         = (1 << 10),
   D3D11_ST_FLAG_HDR_ENABLE          = (1 << 11),
   D3D11_ST_FLAG_SPRITES_ENABLE      = (1 << 12),
   D3D11_ST_FLAG_OVERLAYS_ENABLE     = (1 << 13),
   D3D11_ST_FLAG_OVERLAYS_FULLSCREEN = (1 << 14),
   D3D11_ST_FLAG_MENU_ENABLE         = (1 << 15),
   D3D11_ST_FLAG_MENU_FULLSCREEN     = (1 << 16),
   D3D11_ST_FLAG_FRAME_DUPE_LOCK     = (1 << 17),
   /* The core's frames are already PQ-encoded Rec.2020 at absolute
    * luminance (RETRO_PIXEL_FORMAT_HDR10_2101010), so the HDR composition
    * must pass them through rather than encode them a second time. */
   D3D11_ST_FLAG_SOURCE_HDR10        = (1 << 18),
   /* The menu has drawn a texture wider than eight bits under HDR: the
    * back buffer the UI is drawn into is R16G16B16A16_FLOAT from then
    * on (d3d11_back_buffer_format), so the composite gets it as drawn. */
   D3D11_ST_FLAG_UI_WIDE             = (1 << 19),
   /* A GPU screenshot waits for this frame's back buffer: the frame
    * copies it into the recording ring before Present. */
   D3D11_ST_FLAG_READBACK_PENDING    = (1 << 20),
   D3D11_ST_FLAG_SOURCE_FP16           = (1 << 21),
   /* The swap chain's output flips a fullscreen window straight to
    * the scanout (dxgi_chain_flips_fullscreen), once asked: again
    * after each resize of the chain. */
   D3D11_ST_FLAG_FLIPS_FULLSCREEN    = (1 << 22),
   D3D11_ST_FLAG_FLIPS_ASKED         = (1 << 23)
};

enum d3d11_feature_level_hint
{
   D3D11_FEATURE_LEVEL_HINT_DONTCARE,
   D3D11_FEATURE_LEVEL_HINT_1_0_CORE,
   D3D11_FEATURE_LEVEL_HINT_9_1,
   D3D11_FEATURE_LEVEL_HINT_9_2,
   D3D11_FEATURE_LEVEL_HINT_9_3,
   D3D11_FEATURE_LEVEL_HINT_10_0,
   D3D11_FEATURE_LEVEL_HINT_10_1,
   D3D11_FEATURE_LEVEL_HINT_11_0,
   D3D11_FEATURE_LEVEL_HINT_11_1,
   D3D11_FEATURE_LEVEL_HINT_12_0,
   D3D11_FEATURE_LEVEL_HINT_12_1,
   D3D11_FEATURE_LEVEL_HINT_12_2
};

#ifdef HAVE_DXGI_HDR
/* d3d11_views_content(): what the views draw under HDR output */
enum d3d11_views_content
{
   D3D11_VIEWS_CONTENT_SDR = 0,
   D3D11_VIEWS_CONTENT_PQ,
   D3D11_VIEWS_CONTENT_LINEAR
};
#endif

#define D3D11_VIEWS_FINAL_UNORM_SLOTS 3

enum d3d11_views_compose_used
{
   D3D11_VIEWS_USED_STACK_CANVAS = (1 << 0),
   D3D11_VIEWS_USED_MEMBER       = (1 << 1),
   D3D11_VIEWS_USED_SRC_UNORM    = (1 << 2),
   D3D11_VIEWS_USED_FINAL_UNORM  = (1 << 3)
};

typedef const ID3D11ShaderResourceView* D3D11ShaderResourceViewRef;
typedef const ID3D11SamplerState*       D3D11SamplerStateRef;
typedef const ID3D11BlendState*         D3D11BlendStateRef;

typedef ID3D11InputLayout*              D3D11InputLayout;
typedef ID3D11RasterizerState*          D3D11RasterizerState;
typedef ID3D11DepthStencilState*        D3D11DepthStencilState;
typedef ID3D11BlendState*               D3D11BlendState;
typedef ID3D11PixelShader*              D3D11PixelShader;
typedef ID3D11SamplerState*             D3D11SamplerState;
typedef ID3D11VertexShader*             D3D11VertexShader;
typedef ID3D11DomainShader*             D3D11DomainShader;
typedef ID3D11HullShader*               D3D11HullShader;
typedef ID3D11ComputeShader*            D3D11ComputeShader;
typedef ID3D11GeometryShader*           D3D11GeometryShader;

/* auto-generated */

typedef ID3D11Resource*                 D3D11Resource;
typedef ID3D11Buffer*                   D3D11Buffer;
typedef ID3D11Texture1D*                D3D11Texture1D;
typedef ID3D11Texture2D*                D3D11Texture2D;
typedef ID3D11Texture3D*                D3D11Texture3D;
typedef ID3D11View*                     D3D11View;
typedef ID3D11ShaderResourceView*       D3D11ShaderResourceView;
typedef ID3D11RenderTargetView*         D3D11RenderTargetView;
typedef ID3D11DepthStencilView*         D3D11DepthStencilView;
typedef ID3D11UnorderedAccessView*      D3D11UnorderedAccessView;
typedef ID3D11Asynchronous*             D3D11Asynchronous;
typedef ID3D11Query*                    D3D11Query;
typedef ID3D11Predicate*                D3D11Predicate;
typedef ID3D11Counter*                  D3D11Counter;
typedef ID3D11ClassInstance*            D3D11ClassInstance;
typedef ID3D11ClassLinkage*             D3D11ClassLinkage;
typedef ID3D11CommandList*              D3D11CommandList;
typedef ID3D11DeviceContext*            D3D11DeviceContext;
typedef ID3D11VideoDecoder*             D3D11VideoDecoder;
typedef ID3D11VideoProcessorEnumerator* D3D11VideoProcessorEnumerator;
typedef ID3D11VideoProcessor*           D3D11VideoProcessor;
typedef ID3D11AuthenticatedChannel*     D3D11AuthenticatedChannel;
typedef ID3D11CryptoSession*            D3D11CryptoSession;
typedef ID3D11VideoDecoderOutputView*   D3D11VideoDecoderOutputView;
typedef ID3D11VideoProcessorInputView*  D3D11VideoProcessorInputView;
typedef ID3D11VideoProcessorOutputView* D3D11VideoProcessorOutputView;
typedef ID3D11VideoContext*             D3D11VideoContext;
typedef ID3D11VideoDevice*              D3D11VideoDevice;
typedef ID3D11Device*                   D3D11Device;
#ifdef DEBUG
typedef ID3D11Debug*                    D3D11Debug;
#endif
typedef ID3D11SwitchToRef*              D3D11SwitchToRef;
typedef ID3D11TracingDevice*            D3D11TracingDevice;
typedef ID3D11InfoQueue*                D3D11InfoQueue;

#ifndef ALIGN
#ifdef _MSC_VER
#define ALIGN(x) __declspec(align(x))
#else
#define ALIGN(x) __attribute__((aligned(x)))
#endif
#endif

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
#include <dynamic/dylib.h>
#include <compat/strl.h>

HRESULT WINAPI D3D11CreateDevice(
      IDXGIAdapter*   pAdapter,
      D3D_DRIVER_TYPE DriverType,
      HMODULE         Software,
      UINT            Flags,
      CONST D3D_FEATURE_LEVEL* pFeatureLevels,
      UINT                     FeatureLevels,
      UINT                     SDKVersion,
      ID3D11Device**              ppDevice,
      D3D_FEATURE_LEVEL*          pFeatureLevel,
      ID3D11DeviceContext**       ppImmediateContext)
{
   static dylib_t                                d3d11_dll;
   static PFN_D3D11_CREATE_DEVICE                fp;

   if (!d3d11_dll)
      if (!(d3d11_dll = dylib_load("d3d11.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!fp)
      if (!(fp = (PFN_D3D11_CREATE_DEVICE)dylib_proc(
            d3d11_dll, "D3D11CreateDevice")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(
         pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion,
         ppDevice, pFeatureLevel, ppImmediateContext);
}

HRESULT WINAPI D3D11CreateDeviceAndSwapChain(
      IDXGIAdapter*   pAdapter,
      D3D_DRIVER_TYPE DriverType,
      HMODULE         Software,
      UINT            Flags,
      CONST D3D_FEATURE_LEVEL* pFeatureLevels,
      UINT                     FeatureLevels,
      UINT                     SDKVersion,
      CONST DXGI_SWAP_CHAIN_DESC* pSwapChainDesc,
      IDXGISwapChain**            ppSwapChain,
      ID3D11Device**              ppDevice,
      D3D_FEATURE_LEVEL*          pFeatureLevel,
      ID3D11DeviceContext**       ppImmediateContext)
{
   static dylib_t                                d3d11_dll;
   static PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN fp;

   if (!d3d11_dll)
      if (!(d3d11_dll = dylib_load("d3d11.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!fp)
      if (!(fp = (PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN)dylib_proc(
            d3d11_dll, "D3D11CreateDeviceAndSwapChain")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(
         pAdapter, DriverType, Software, Flags, pFeatureLevels, FeatureLevels, SDKVersion,
         pSwapChainDesc, ppSwapChain, ppDevice, pFeatureLevel, ppImmediateContext);
}
#endif

typedef struct d3d11_vertex_t
{
   float position[2];
   float texcoord[2];
   float color[4];
} d3d11_vertex_t;

/* Staging textures lent to a software core for its frames: one the GPU
 * may still be copying from, one the cached frame may point into, and
 * one to lend. */
#define D3D11_SW_LEND_SLOTS 3
#define D3D11_FRAME_MEM_MAX 5

typedef struct
{
   D3D11DeviceContext context;
   D3D11Texture2D staging[2];
   D3D11_MAPPED_SUBRESOURCE mapped[2];
   unsigned valid;
   unsigned failed;
} d3d11_texture_lend_t;

typedef struct
{
   D3D11Texture2D          handle;
   D3D11Texture2D          staging;
   void                  *upload_data;
   size_t                 upload_size;
   d3d11_texture_lend_t   *lend;
   unsigned               lend_bpp;
   gfx_media_history_t    media_history;
   D3D11ShaderResourceView *media_versions;
   unsigned               media_version_count;
   bool                   media_borrowable;
   D3D11_TEXTURE2D_DESC    desc;
   D3D11RenderTargetView   rt_view;
   D3D11ShaderResourceView view;
   D3D11SamplerStateRef    sampler;
   float4_t                size_data;
} d3d11_texture_t;

/* A planar texture's planes, and the view the conversion writes the
 * texture through */
typedef struct d3d11_planar
{
   struct d3d11_planar     *next;
   d3d11_texture_t         *texture;
   D3D11Texture2D           plane[3];
   D3D11ShaderResourceView  plane_view[3];
   D3D11UnorderedAccessView uav;
   D3D11UnorderedAccessView media_uavs[GFX_MAX_FRAME_HISTORY + 2];
#ifdef D3D11_FRAME_IMPORT
   /* An imported texture's: what it opened of its producer's */
   struct d3d11_import     *import;
#endif
   bool                     interleaved;
} d3d11_planar_t;

static void d3d11_planar_destroy(d3d11_planar_t *p);

typedef struct
{
   UINT32 colors[4];
   struct
   {
      float x, y, w, h;
   } pos;
   struct
   {
      float u, v, w, h;
   } coords;
   struct
   {
      float scaling;
      float rotation;
   } params;
} d3d11_sprite_t;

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
} d3d11_uniform_t;

typedef struct d3d11_shader_t
{
   D3D11VertexShader   vs;
   D3D11PixelShader    ps;
   D3D11GeometryShader gs;
   D3D11InputLayout    layout;
} d3d11_shader_t;

typedef struct d3d11_pass
{
   d3d11_shader_t             shader;
   d3d11_shader_t             viewer_shader;
   pass_semantics_t           viewer_semantics;
   float                      viewer_colour_rows[12];
   D3D11Buffer                buffers[SLANG_CBUFFER_MAX];
   d3d11_texture_t            rt;
   d3d11_texture_t            feedback;
   /* rt is another pass's (d3d11_chain_borrow_target()): 1 + that
    * pass, 0 when rt is the pass's own */
   unsigned                   rt_owner;
   D3D11_VIEWPORT             viewport;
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
   uint32_t                   source_hdr;
   uint32_t                   passthrough;
#ifdef HAVE_DXGI_HDR
   unsigned                   hdr_mode;
   float                      paper_white_nits;
   float                      peak_nits;
   float                      enable_hdr;
   unsigned                   expand_gamut;
   float                      scanlines;
   unsigned                   subpixel_layout;
   float                      inverse_tonemap;
   float                      hdr10;
#endif /* HAVE_DXGI_HDR */

} d3d11_pass_t;

/* A preset's chain: its passes, the frames and lookup textures they
 * read, and where in its texture they find the frame. history[0] is the
 * frame the first pass reads. */
typedef struct d3d11_chain
{
   d3d11_pass_t         pass[GFX_MAX_SHADERS];
   struct video_shader *shader_preset;
   /* A screen's own chain: what processing its lent preset made, which
    * the preset does not hold; a clone's template; a template's
    * holders: its slot or load, and its clones */
   slang_lent_t        *lent;
   struct d3d11_chain  *tpl;
   unsigned             refs;
   /* The sampler row of passes that set no filter: on an own chain,
    * its view's Filter */
   unsigned             unspec;
   d3d11_texture_t      history[GFX_MAX_FRAME_HISTORY + 1];
   d3d11_texture_t      luts[GFX_MAX_TEXTURES];
   /* FinalViewportSize */
   float4_t             output_size;
   /* The last pass's MVP: the frame's for a pass drawing into the
    * target, else the identity a render target's pass takes */
   math_matrix_4x4      mvp_last_pass;
   /* An image screen's: sized and drawn for its picture, never turned */
   bool                 upright;
   /* A view's chain (d3d11_chain_clone): the frame and viewport its
    * render targets are sized for, whether its history is, the view
    * of the frame its first pass reads in place of history[0] or NULL,
    * and its last pass's render target this frame, NULL when the last
    * pass draws into each placement. */
   unsigned             rt_frame_dims;
   unsigned             rt_vp_dims;
   bool                 history_made;
   gfx_media_history_t *media_history;
   d3d11_texture_t      *media_owner;
   bool                 history_borrowed;
   uintptr_t            media_source;
   D3D11ShaderResourceView frame_view;
   d3d11_texture_t     *final;
   /* The format a view's history was made for, which the textures may
    * hold as another */
   DXGI_FORMAT          frame_format;
   /* Where the frame lies in the texture a preset's passes read it
    * from: slang_rect.h's three vec4s, for the passes slang_process()
    * rewrote to read it there. A hardware frame in the corner of a
    * larger texture is read there by a preset whose passes all can. */
   struct
   {
      float values[12];
      bool  seen;
      /* The smooth setting, which a preset leaving the first pass's
       * filter unspecified is built for; rebuild: it changed. */
      bool  smooth;
      bool  rebuild;
   } frame_rect;
   /* The frame its passes read sensors for */
   uint64_t             sensor_frame;
   /* An own chain's clone's passes reading sensors, counted as readers */
   unsigned             sensor_readers;
   /* A pass draws into another's render target; rt_banded: rolling
    * scanline subframes are on, which keep every target to itself */
   bool                 rt_shared;
   bool                 rt_banded;
} d3d11_chain_t;


#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__) && !defined(_XBOX)
#define D3D11_WINDOWS

/* A screen's own window: its swapchain, made at @dims, and the
 * render target on its buffer; the canvas, as the main window's, for
 * the views anaglyph and interlaced blend; its last picks, whose chains
 * the frame's settle wants, and @picked, the screens they were for */
struct d3d11_window
{
   video_window_native_t native;
   video_views_picks_t   picks;
   unsigned              picked;
   d3d11_texture_t       canvas;
   video_views_target_t  canvas_target;
   DXGISwapChain         swap_chain;
   D3D11RenderTargetView rtv;
   /* The size its buffers were made at, and the flags they were made
    * and are presented with */
   unsigned              dims;
   UINT                  chain_flags;
   UINT                  present_flags;
   /* Its buffers' format */
   DXGI_FORMAT           format;
   /* D3D11_VIEWS_USED_* bits this window needed on its last drawn frame */
   uint8_t               compose_used;
#ifdef HAVE_DXGI_HDR
   /* An encoded window's views are drawn into hdr_source, in the
    * smallest format that holds what they draw, and reach its buffers
    * through the HDR pass at its display's brightness */
   d3d11_texture_t       hdr_source;
   DXGI_COLOR_SPACE_TYPE color_space;
   /* Its display's peak as Windows reports it, 0 for none */
   float                 hdr_peak_nits;
   /* The video_hdr_outcome_table() word published for it */
   unsigned              hdr_outcome;
   /* Its swapchain's mode: 0 SDR, 1 HDR10, 2 scRGB */
   uint8_t               hdr_made;
   uint8_t               hdr_flags;    /* D3D11_WINDOW_HDR_* */
#endif
};

#ifdef HAVE_DXGI_HDR
enum d3d11_window_hdr_flags
{
   /* Its display is in HDR */
   D3D11_WINDOW_HDR_OUTPUT  = (1 << 0),
   /* Ask its output again: made, moved, or its settings changed */
   D3D11_WINDOW_HDR_CHECK   = (1 << 1),
   /* Drawn through the HDR pass: an HDR swapchain, or an SDR one under
    * the main window's HDR output */
   D3D11_WINDOW_HDR_ENCODED = (1 << 2),
   /* Its colour space and metadata are sent once its buffers are */
   D3D11_WINDOW_HDR_SEND    = (1 << 3),
   /* Its swapchain takes a colour space (IDXGISwapChain3), as asked
    * with its output */
   D3D11_WINDOW_HDR_COLOUR  = (1 << 4)
};
#endif
#endif

struct d3d11_effect
{
   d3d11_shader_t shader;
   unsigned flags;
};

typedef struct
{
   unsigned              cur_mon_id;
   HANDLE                frameLatencyWaitableObject;
   /* Turns on it frames took ahead of it (dxgi_latency_wait) */
   int                   latency_owed;
   /* Copy of the last presented backbuffer, taken before the present of
    * a frame() that asked for it (retain_output), and the group that
    * frame put on screen for present_last() to replay. */
   D3D11Texture2D        retained;
   /* The threaded wrapper's hardware ring. The core records on a
    * deferred context of its own; at each push its command list and the
    * texture it left bound at PS slot 0 go into a slot, and the video
    * thread replays the list on the immediate context and reads that
    * texture, in the order the immediate context executes. */
   struct
   {
      struct
      {
         ID3D11CommandList *list;
         D3D11Texture2D     texture;
         DXGI_FORMAT        format;
      } slot[3];
      /* Set by present_slot for the frame that follows: the texture
       * to read instead of whatever PS slot 0 holds. */
      D3D11Texture2D present;
      DXGI_FORMAT    present_format;
   } hw_ring;
   /* libretro_d3d11.h version 2: the core and this driver take turns on
    * the immediate context. `lock` is what they take; `frontend_used` is
    * set whenever the driver has had the context and is what
    * lock_context reports to the core; `texture` is the frame the core
    * named with set_texture when the driver runs on the core's thread. */
   struct
   {
      d3d11_turns_t    lock;
      bool             lock_ready;
      bool             active;
      bool             frontend_used;
      /* The runtime's own multithread protection is on for the
       * context, so Present may run while the core has the lock. */
      bool             present_unlocked;
      D3D11Texture2D   texture;
   } hw_v2;
   /* Interface version 3, no shader preset: the frame is drawn straight
    * from the core's texture, where the driver used to copy it into
    * chain.history[0] first and draw from that. A version 3 core keeps a
    * texture per sync index and leaves one alone until the frontend is
    * done with it, which is what makes this safe; the handful of views
    * that takes are kept, with the textures they are of, until another
    * texture wants the place. `eligible` is set by whoever handed the
    * frame's texture over; `view` is what the frame on screen is drawn
    * from, repeats of it included, until a frame arrives another way. */
   struct
   {
      struct
      {
         D3D11Texture2D          texture;
         D3D11ShaderResourceView view;
      } cache[4];
      unsigned                next;
      D3D11ShaderResourceView view;
      bool                    eligible;
   } hw_direct;
   /* Views, drawn straight from the frame as the stock chain draws it;
    * with a preset the frame is drawn whole. A view's stock chain is
    * the driver itself. The canvas holds both eyes for anaglyph and
    * interlaced, the UI layer the UI drawn once for both eyes. src_dims
    * is the texture the frame is in, frame_dims the frame. */
   struct
   {
      video_views_chains_t  chains;
      /* Screens' own chains, and each slot's template, which its load
       * built and the views drawn through its file are cloned from */
      video_views_own_t     own;
      d3d11_texture_t       canvas;
      d3d11_texture_t       stack_canvas;
      d3d11_texture_t       member;
      d3d11_texture_t       src_unorm;
      d3d11_texture_t       final_unorm[D3D11_VIEWS_FINAL_UNORM_SLOTS];
      d3d11_texture_t       ui;
      video_views_target_t  canvas_target;
      video_views_target_t  stack_target;
      video_views_target_t  member_target;
      video_views_target_t  ui_target;
      video_views_ui_dims_t saved;
      D3D11_VIEWPORT        saved_viewport;
      D3D11_RECT            saved_scissor;
      D3D11BlendState       saved_blend;
      d3d11_shader_t        rect;
      d3d11_shader_t        layer;
      d3d11_shader_t        anaglyph;
      d3d11_shader_t        interlaced;
      d3d11_shader_t        compose;
      D3D11Buffer           ubo;
      /* Into the UI layer alpha accumulates as coverage; the layer goes
       * over the frame premultiplied. */
      D3D11BlendState       blend_ui;
      D3D11BlendState       blend_layer;
      /* By the blend factor: an inset at its opacity, a blank one black */
      D3D11BlendState       blend_alpha;
      D3D11BlendState       blend_fill;
      /* Immutable stack blend states (ALPHA, ADD, MULTIPLY, NONE);
       * RGB-only write mask keeps target alpha opaque. */
      D3D11BlendState       blend_stack[4];
      unsigned              src_dims;
      unsigned              frame_dims;
      unsigned              alpha_value;
      unsigned              compose_output_dims;
      unsigned              compose_used;
      unsigned              compose_used_cur;
      /* For get_flags on the main thread: whether views may be drawn,
       * and whether a map is drawn whole: the last frame's, or with
       * none whether one would be. */
      retro_atomic_int_t    allowed;
      retro_atomic_int_t    fallback;
      bool                  tried;
      bool                  failed;
      bool                  compose_ready;
      bool                  compose_failed;
      bool                  src_unorm_copied;
      bool                  shader_active;
      bool                  active;
      bool                  direct_seen;
      bool                  in_place_seen;
      bool                  written_seen;
   } views;
#ifdef D3D11_WINDOWS
   /* The screens' own windows (video_windows.h), by window id; [0], the
    * main window, stays unused. Each has a swapchain of its own on the
    * device, presented at interval 0 and never waited for. */
   struct
   {
      struct d3d11_window   win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t  held;
#ifdef HAVE_DXGI_HDR
      /* The windows' HDR pass: its values, written before each draw,
       * and the tonemap to SDR, made the first time one is needed */
      D3D11Buffer           hdr_ubo;
      d3d11_shader_t        hdr_to_sdr;
      /* The HDR sprite values for the overlay on an encoded window */
      D3D11Buffer           hdr_sprite_cb;
#endif
   } windows;
#endif
   /* A software frame for the stock chain is written straight into
    * this dynamic texture, mapped WRITE_DISCARD so a frame the GPU still
    * reads is renamed rather than waited for, and drawn from it through
    * hw_direct.view: no staging copy, no copy on the GPU. `format` is the
    * format it was made for, which the texture may hold as another. */
   struct
   {
      d3d11_texture_t texture;
      DXGI_FORMAT     format;
   } sw_direct;
   /* Software frames the core renders straight into, without a copy on
    * the CPU: staging textures lent through
    * get_current_software_framebuffer, mapped READ_WRITE (host cached)
    * without waiting, and copied on the GPU into chain.history[0] when
    * the frame is pushed from one. A slot stays mapped until then - its
    * memory is the core's - and only that copy unmaps it, retiring the
    * cached frame that points into it. `last` is the slot the last
    * pushed frame came from, which is not lent again while it may be
    * the cached frame; `dims` and `format` are what the slots were made
    * at. */
   struct
   {
      D3D11Texture2D           staging[D3D11_SW_LEND_SLOTS];
      D3D11_MAPPED_SUBRESOURCE mapped[D3D11_SW_LEND_SLOTS];
      unsigned                 mapped_bits;
      unsigned                 last;
      unsigned                 dims;
      DXGI_FORMAT              format;
   } sw_lend;
   struct
   {
      D3D11Texture2D texture;
      D3D11_MAPPED_SUBRESOURCE mapped;
      unsigned width;
      unsigned height;
      DXGI_FORMAT format;
      bool valid;
      retro_atomic_int_t cache_exposed;
   } frame_mem[D3D11_FRAME_MEM_MAX];

   /* The back buffer size the copy was made at, packed. */
   unsigned              retained_dims;
   unsigned              retained_light;
   unsigned              retained_dark;
   DXGISwapChain         swapChain;
#ifdef HAVE_RECORD_PYROWAVE_D3D11
   D3D11ShaderResourceView pyrowave_capture;
   retro_atomic_int_t pyrowave_format;
#endif
   D3D11Device           device;
   D3D_FEATURE_LEVEL     supportedFeatureLevel;
   /* Planar textures and what converts them (d3d11_planar_load): the
    * compute shader and its constants, made on the first one. */
   struct d3d11_planar  *planar;
   D3D11ComputeShader    planar_cs;
   D3D11Buffer           planar_cb;
   D3D11ComputeShader    planar_array_cs;
   retro_atomic_int_t    planar_failed;
#ifdef D3D11_FRAME_IMPORT
   /* Set when frames on another device can be imported */
   ID3D11Device5        *device5;
   ID3D11DeviceContext4 *context4;
   uintptr_t movie_texture;
   bool movie_pending;
   bool movie_cpu;      /* movie_texture holds frames from memory */
   unsigned              import_formats;
   bool                  video_decode;
   bool                  nvdec_decode;
#endif
   D3D11DeviceContext    context;
   D3D11RasterizerState  scissor_enabled;
   D3D11RasterizerState  scissor_disabled;
   D3D11Buffer           ubo;
   d3d11_uniform_t       ubo_values;
#ifdef HAVE_DXGI_HDR
   d3d11_texture_t       back_buffer;
   /* The format back_buffer was asked for; desc.Format is what the
    * device gave, the closest it samples and renders. */
   DXGI_FORMAT           back_buffer_req;
#endif
   D3D11SamplerState     samplers[RARCH_FILTER_MAX][RARCH_WRAP_MAX];
   D3D11BlendState       blend_enable;
   D3D11BlendState       blend_disable;
   D3D11BlendState       blend_pipeline;
   D3D11BlendState       blend_ribbon;
   struct
   {
      d3d11_texture_t tex[2];
      d3d11_shader_t shader;
      /* One constant buffer a pass, made with the targets */
      D3D11Buffer params[MENU_BLOOM_PASSES];
      menu_bloom_pass_t plan[MENU_BLOOM_PASSES];
      unsigned passes;
      D3D11BlendState blend;
      D3D11RenderTargetView target;
      D3D11DepthStencilView depth;
      D3D11RasterizerState raster;
      D3D11_VIEWPORT viewport;
      unsigned dims;
      bool failed;
   } bloom;
   /* The menu's backdrop blur: the rect halved into tex[MENU_BLUR_COPY]
    * from the target itself where it can be sampled whole, else from
    * a copy of the rect; blurred between tex[0] and tex[1]. */
   struct
   {
      d3d11_texture_t tex[3];
      D3D11Texture2D copy;
      D3D11ShaderResourceView copy_view;
      /* The view the target was last read through, and what of it,
       * kept from frame to frame; dropped before the swap chain's
       * buffers are resized */
      D3D11ShaderResourceView target_view;
      D3D11Resource target_res;
      /* One constant buffer a pass, made with the images; the halving
       * pass's, and the composite's, written each time */
      D3D11Buffer params[MENU_BLUR_PASSES];
      D3D11Buffer still;
      D3D11Buffer composite;
      D3D11BlendState blend;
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
   struct d3d11_effect effects[16];
   unsigned              effect_count;
   d3d11_shader_t        mesh_shader;
   d3d11_shader_t        music_shader;
   D3D11Buffer           mesh_ubo;
   struct
   {
      D3D11Buffer vbo;
      D3D11Buffer ibo;
      uint64_t    last_draw;
      uint32_t    id;
   } meshes[8];
   uint64_t              mesh_draws;
   D3D11Buffer           mesh_stream;
   unsigned              mesh_stream_capacity;
   math_matrix_4x4       mvp, identity;
   struct video_viewport vp;
   D3D11_VIEWPORT        viewport;
   D3D11_RECT            scissor;
   DXGI_FORMAT           format;
   float                 clearcolor[4];
   unsigned              swap_interval;
   int8_t                wait_for_vblank;
   uint32_t              flags;
   retro_atomic_int_t     texture_hdr_enabled;
   /* settings->uints.video_swapchain_bit_depth, seeded at init and
    * refreshed in apply_state_changes (a blocking command, so the
    * settings read inside it cannot race main): the frame's resize
    * handling consumes this instead of live settings on the video
    * thread. */
   unsigned swapchain_bit_depth_latched;
   d3d11_shader_t        shaders[GFX_MAX_SHADERS];
#ifdef HAVE_DXGI_HDR
   enum dxgi_swapchain_bit_depth
                         chain_bit_depth;
   DXGI_COLOR_SPACE_TYPE chain_color_space;
   DXGI_FORMAT           chain_formats[DXGI_SWAPCHAIN_BIT_DEPTH_COUNT];
#endif
#ifdef __WINRT__
   DXGIFactory2 factory;
#else
   DXGIFactory1 factory;
#endif
   DXGIAdapter adapter;

   struct retro_hw_render_interface_d3d11 hw_iface;

#ifdef HAVE_DXGI_HDR
   struct
   {
      dxgi_hdr_uniform_t               ubo_values;
      D3D11Buffer                      ubo;
      uint8_t                          uploaded[sizeof(dxgi_hdr_uniform_t)
                                          - offsetof(dxgi_hdr_uniform_t, source_size)];
      bool                             uploaded_valid;
      D3D11PixelShader                 ps_readback;  /* lazy: HDR -> SDR tonemap PS used by read_viewport */
      float                            menu_nits;
      float                            max_output_nits;
      float                            min_output_nits;
      float                            max_cll;
      float                            max_fall;
      /* The display's peak for the metadata, 0 for the values above:
       * taken from each frame, so a swapchain the frame rebuilds reads
       * no settings */
      float                            display_peak;
   } hdr;
#endif

	struct
   {
      d3d11_shader_t shader;
      d3d11_shader_t shader_font;
      D3D11PixelShader mask_ps;
      d3d11_shader_t shader_plastic;
      d3d11_shader_t shader_font_plastic;
      d3d11_shader_t shader_font_plastic_a16;
#ifdef HAVE_DXGI_HDR
      /* HDR-aware sprite/font shaders (PSMainHDR / PSMainA8HDR):
       * used whenever HDR output is enabled; sprite_hdr_mode 0 in
       * hdr_cb makes them behave exactly like the plain entries
       * while the back-buffer composite will encode later. */
      d3d11_shader_t shader_hdr;
      d3d11_shader_t shader_font_hdr;
      /* 16-bit (R16_UNORM) coverage atlas variant: no SRV component
       * swizzle exists on d3d11, so a .r-sampling entry is needed */
      d3d11_shader_t shader_font_a16_hdr;
      /* RGBA16F textures: linear scRGB, see PSMainLinearHDR */
      d3d11_shader_t shader_linear_hdr;
      D3D11Buffer    hdr_cb;
#endif
      D3D11Buffer    vbo;
      /* Sampled by a quad drawn with no texture: solid colour */
      d3d11_texture_t white;
      int            offset;
      int            capacity;
   } sprites;

#ifdef HAVE_OVERLAY
   struct
   {
      D3D11Buffer      vbo;
      d3d11_texture_t* textures;
      /* The page's sprites as the setters leave them, vbo_capacity
       * of them; uploaded whole by the draw when dirty, so a setter
       * is a store and a frame is at most one map. */
      d3d11_sprite_t*  shadow;
      int              count;
      int              vbo_capacity; /* sprites the vbo holds */
      /* textures are copies of the overlay pack's (load_textures):
       * drawn from, never released here. */
      bool             borrowed;
      bool             dirty;
   } overlays;
#endif

   struct
   {
      d3d11_texture_t texture;
      D3D11Buffer     vbo;
      DXGI_FORMAT   source_format;
   } menu;

   struct
   {
      D3D11Buffer     vbo;
      D3D11Buffer     ubo;
      D3D11_VIEWPORT  viewport;
      unsigned        rotation;
      bool            rotation_valid;
   } frame;


   /* The preset's chain, which the frame is drawn through */
   d3d11_chain_t chain;
   d3d11_chain_t *media_shader_chain;
   bool media_shader_attempted;
   /* The HDR pictures' variants of the preset's passes: a load brings them
    * if the last preset drew one, else the first drawn asks for them */
   slang_lent_t *viewer_lent;    /* what the uniforms of some read */
   bool viewer_used;             /* drawn since the preset is on */
   bool viewer_wanted;           /* a load is to build them */
   bool viewer_tried;            /* those that can be had are there */
   const video_frame_info_t *media_shader_info;
   uint64_t media_shader_frame;
   struct gfx_gpu_names *gpu_list;
   IDXGIAdapter1 *current_adapter;
   IDXGIAdapter1 *adapters[D3D11_MAX_GPU_COUNT];

   /* GPU recording and screenshots. While recording, each presented
    * frame is copied from the back buffer into a staging texture before
    * Present, and read_viewport maps them in turn once the GPU is
    * through. A GPU screenshot has one frame copied into it and waits
    * for that copy; the next frame not recorded frees them all. */
   struct
   {
      record_ring_t   ring;
      D3D11Texture2D  staging[RECORD_RING_SLOTS];
      unsigned        dims;
      DXGI_FORMAT     format;
      bool            enable;
      bool            streaming;
   } record;
   /* The next frame is this screenshot's (read_viewport_begin) */
   struct d3d11_screenshot *shot;
   d3d_driver_pacing_t   driver_pacing;
   /* win32_d3dkmt_generation() as the output was asked
    * (D3D11_ST_FLAG_FLIPS_ASKED) */
   unsigned              flips_generation;
#ifdef HAVE_DXGI_HDR
   /* The main window's HDR mode the chain was last made for, latched
    * again at each of its rebuilds; the shader-load steps on the video
    * thread read this. */
   unsigned              hdr_mode_latched;
#endif
   /* The software frame chain.history[0] - or sw_direct's texture, with
    * direct set - holds: a redraw of it is drawn from there, not
    * uploaded again. */
   struct
   {
      video_frame_held_t held;
      const void   *preset;
      DXGI_FORMAT   format;
      bool          direct;
      bool          shader_active;
   } upload;
   /* The chain's passes reading sensors, counted */
   unsigned              sensor_readers;
} d3d11_video_t;

#ifdef D3D11_FRAME_IMPORT
static void d3d11_frame_import_init(d3d11_video_t *d3d11);
static void d3d11_frame_import_deinit(d3d11_video_t *d3d11);
static const void *d3d11_movie_prepare(d3d11_video_t *d3d11, const void *frame);
static enum video_texture_update d3d11_import_movie_frame(void *data,
      const video_frame_import_t *f);
static void d3d11_gfx_unload_texture_internal(d3d11_video_t *d3d11, uintptr_t handle);
#endif

static void d3d11_record_free(d3d11_video_t *d3d11);
static void d3d11_views_init(d3d11_video_t *d3d11);
static void d3d11_views_release(d3d11_video_t *d3d11);
#ifdef D3D11_WINDOWS
static void d3d11_windows_free(d3d11_video_t *d3d11);
static void d3d11_windows_take(d3d11_video_t *d3d11);
#endif
static void d3d11_views_own_free(d3d11_video_t *d3d11);
static void d3d11_sw_lend_release(d3d11_video_t *d3d11);
static void d3d11_frame_mem_free(void *data, uintptr_t id);
static void d3d11_views_publish(d3d11_video_t *d3d11);
static void d3d11_views_compose_reset(d3d11_video_t *d3d11);
static bool d3d11_views_whole(const d3d11_video_t *d3d11,
      bool shader_active, bool rolling);

/* Sprite/font shader selection: HDR output uses the encoding
 * entries (driven by sprites.hdr_cb at PS slot b1); SDR uses the
 * plain ones. */
static INLINE d3d11_shader_t *d3d11_sprite_shader(d3d11_video_t *d3d11)
{
#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      return &d3d11->sprites.shader_hdr;
#endif
   return &d3d11->sprites.shader;
}

static INLINE d3d11_shader_t *d3d11_sprite_font_shader(d3d11_video_t *d3d11)
{
#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      return &d3d11->sprites.shader_font_hdr;
#endif
   return &d3d11->sprites.shader_font;
}



#ifdef HAVE_DXGI_HDR
/* The back buffer: the active preset's last-pass format, which the
 * content composite reads it as; with no active preset, 8 bits for SDR
 * or R16G16B16A16_FLOAT for HDR10/FP16 sources (keeping 10-bit PQ and
 * linear values lossless as well as full UI alpha precision). Either
 * way R16G16B16A16_FLOAT once the menu has drawn a texture wider than
 * eight bits (D3D11_ST_FLAG_UI_WIDE). */
static DXGI_FORMAT d3d11_back_buffer_format(d3d11_video_t *d3d11,
      bool shader_active)
{
   if (d3d11->flags & D3D11_ST_FLAG_UI_WIDE)
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
   if (     shader_active
         && d3d11->chain.shader_preset
         && d3d11->chain.shader_preset->passes)
      return glslang_format_to_dxgi(
            d3d11->chain.pass[d3d11->chain.shader_preset->passes - 1].semantics.format);
   if (d3d11->flags & (D3D11_ST_FLAG_SOURCE_FP16 | D3D11_ST_FLAG_SOURCE_HDR10))
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
   return DXGI_FORMAT_R8G8B8A8_UNORM;
}

/* The chain owns this texture through the frame's final HDR draw. */
static bool d3d11_hdr_borrow_final(const d3d11_video_t *d3d11,
      const d3d11_texture_t *texture, const video_frame_info_t *info)
{
   const struct video_shader *preset = d3d11->chain.shader_preset;
   unsigned width = VIDEO_SCALE_W(info->dims);
   unsigned height = VIDEO_SCALE_H(info->dims);
   if (!(d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         || !info->shader_active || !preset || !preset->passes
         || info->backdrop_texture || info->views.num_views
         || info->shader_subframes > 1
         || d3d11->hdr.ubo_values.scanlines != 0.0f)
      return false;
   return texture == &d3d11->chain.pass[preset->passes - 1].rt
      && texture->handle && texture->view
      && texture->desc.Width == d3d11->frame.viewport.Width
      && texture->desc.Height == d3d11->frame.viewport.Height
      && d3d11->chain.pass[preset->passes - 1].rotation == 0
      && d3d11->frame.viewport.TopLeftX >= 0.0f
      && d3d11->frame.viewport.TopLeftY >= 0.0f
      && d3d11->frame.viewport.TopLeftX + d3d11->frame.viewport.Width <= width
      && d3d11->frame.viewport.TopLeftY + d3d11->frame.viewport.Height <= height
      && d3d11->frame.viewport.TopLeftX == (unsigned)d3d11->frame.viewport.TopLeftX
      && d3d11->frame.viewport.TopLeftY == (unsigned)d3d11->frame.viewport.TopLeftY;
}

static enum glslang_format d3d11_hdr_content_format(
      const d3d11_video_t *d3d11, bool shader_active, bool *linear_scrgb)
{
   const struct video_shader *preset = shader_active
      ? d3d11->chain.shader_preset : NULL;
   int shader_hdr_mode               = video_shader_get_hdr_mode(preset);
   enum glslang_format fmt           = SLANG_FORMAT_UNKNOWN;
   bool linear                       = false;

   /* Only a format declared by the shader (#pragma format) denotes
    * shader-owned HDR encoding; preset FBO flags do not. */
   if (     preset && preset->passes
         && d3d11->chain.pass[preset->passes - 1].semantics.explicit_format)
      fmt = d3d11->chain.pass[preset->passes - 1].semantics.format;

   if (fmt == SLANG_FORMAT_UNKNOWN
#ifdef D3D11_FRAME_IMPORT
         && !d3d11->movie_texture
#endif
      )
   {
      if (d3d11->flags & D3D11_ST_FLAG_SOURCE_FP16)
      {
         fmt    = SLANG_FORMAT_R16G16B16A16_SFLOAT;
         linear = true;
      }
      else if (d3d11->flags & D3D11_ST_FLAG_SOURCE_HDR10)
         fmt = SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
   }

   fmt = glslang_hdr_output_encoding(preset, fmt);
   if (shader_hdr_mode == 2)
      linear = true;
   else if (shader_hdr_mode >= 0)
      linear = false;

   if (linear_scrgb)
      *linear_scrgb = linear;
   return fmt;
}

static void d3d11_hdr_content_ubo(const d3d11_video_t *d3d11,
      bool shader_active, unsigned out_mode,
      float *inverse_tonemap, float *hdr10, unsigned *hdr_mode)
{
   bool linear_scrgb = false;
   enum glslang_format fmt = d3d11_hdr_content_format(
         d3d11, shader_active, &linear_scrgb);

   if (out_mode == 2) /* scRGB */
   {
      *inverse_tonemap = 0.0f;
      *hdr10           = 0.0f;
      if (fmt == SLANG_FORMAT_R16G16B16A16_SFLOAT)
         *hdr_mode     = 0;
      else if (fmt == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32)
         *hdr_mode     = 3;
      else
         *hdr_mode     = 2;
   }
   else /* HDR10 */
   {
      if (fmt == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32)
      {
         *inverse_tonemap = 0.0f;
         *hdr10           = 0.0f;
         *hdr_mode        = 0;
      }
      else if (fmt == SLANG_FORMAT_R16G16B16A16_SFLOAT)
      {
         *inverse_tonemap = 0.0f;
         *hdr10           = 0.0f;
         *hdr_mode        = linear_scrgb ? 4 : 0;
      }
      else
      {
         *inverse_tonemap = 1.0f;
         *hdr10           = 1.0f;
         *hdr_mode        = 0;
      }
   }
}
#endif

#define D3D11_ROLLING_SCANLINE_SIMULATION


static D3D11Device           cached_device_d3d11;
static D3D_FEATURE_LEVEL     cached_supportedFeatureLevel;
static D3D11DeviceContext    cached_context_d3d11;

/*
 * D3D11 COMMON
 */

static INLINE void d3d11_release_texture(d3d11_texture_t* texture)
{
   unsigned version;
   for (version = 0; version < texture->media_version_count; version++)
      Release(texture->media_versions[version]);
   free(texture->media_versions);
   texture->media_versions = NULL;
   texture->media_version_count = 0;
   if (texture->lend)
   {
      unsigned i;
      for (i = 0; i < 2; i++)
      {
         if (texture->lend->valid & (1u << i))
            texture->lend->context->lpVtbl->Unmap(texture->lend->context,
                  (D3D11Resource)texture->lend->staging[i], 0);
         Release(texture->lend->staging[i]);
      }
      Release(texture->lend->context);
      free(texture->lend);
      texture->lend = NULL;
   }
   texture->lend_bpp = 0;
   Release(texture->handle);
   Release(texture->staging);
   Release(texture->view);
   Release(texture->rt_view);
   free(texture->upload_data);
   texture->upload_data = NULL;
   texture->upload_size = 0;
}

/* Pass @pass's render target let go: its own released, one it borrows
 * from an earlier pass (d3d11_chain_borrow_target()) only forgotten. */
static void d3d11_pass_release_rt(d3d11_pass_t *pass)
{
   if (pass->rt_owner)
   {
      memset(&pass->rt, 0, sizeof(pass->rt));
      pass->rt_owner = 0;
      return;
   }
   d3d11_release_texture(&pass->rt);
}

static bool d3d11_init_shader(
      D3D11Device                     device,
      const char*                     src,
      size_t                          size,
      const void*                     src_name,
      LPCSTR                          vs_entry,
      LPCSTR                          ps_entry,
      LPCSTR                          gs_entry,
      const D3D11_INPUT_ELEMENT_DESC* input_element_descs,
      UINT                            num_elements,
      d3d11_shader_t*                 out,
      enum d3d11_feature_level_hint   hint)
{
   D3DBlob vs_code    = NULL;
   D3DBlob ps_code    = NULL;
   D3DBlob gs_code    = NULL;
   bool success       = true;
   const char *vs_str = NULL;
   const char *ps_str = NULL;
   const char *gs_str = NULL;

   switch (hint)
   {
      case D3D11_FEATURE_LEVEL_HINT_11_0:
      case D3D11_FEATURE_LEVEL_HINT_11_1:
      case D3D11_FEATURE_LEVEL_HINT_12_0:
      case D3D11_FEATURE_LEVEL_HINT_12_1:
      case D3D11_FEATURE_LEVEL_HINT_12_2:
         vs_str       = "vs_5_0";
         ps_str       = "ps_5_0";
         gs_str       = "gs_5_0";
         break;
      case D3D11_FEATURE_LEVEL_HINT_DONTCARE:
      default:
         vs_str       = "vs_4_0";
         ps_str       = "ps_4_0";
         gs_str       = "gs_4_0";
         break;
   }

   if (!src) /* LPCWSTR filename */
   {
      if (vs_entry && !d3d_compile_from_file((LPCWSTR)src_name, vs_entry, vs_str, &vs_code))
         success = false;
      if (ps_entry && !d3d_compile_from_file((LPCWSTR)src_name, ps_entry, ps_str, &ps_code))
         success = false;
      if (gs_entry && !d3d_compile_from_file((LPCWSTR)src_name, gs_entry, gs_str, &gs_code))
         success = false;
   }
   else if (!src_name) /* immutable built-in program */
   {
      if (vs_entry && !d3d_builtin_shader_named(src, vs_entry, vs_str, &vs_code))
         success = false;
      if (ps_entry && !d3d_builtin_shader_named(src, ps_entry, ps_str, &ps_code))
         success = false;
      if (gs_entry && !d3d_builtin_shader_named(src, gs_entry, gs_str, &gs_code))
         success = false;
   }
   else /* char array */
   {
      if (vs_entry && !d3d_compile(src, size, (LPCSTR)src_name, vs_entry, vs_str, &vs_code))
         success = false;
      if (ps_entry && !d3d_compile(src, size, (LPCSTR)src_name, ps_entry, ps_str, &ps_code))
         success = false;
      if (gs_entry && !d3d_compile(src, size, (LPCSTR)src_name, gs_entry, gs_str, &gs_code))
         success = false;
   }

   if (ps_code)
      device->lpVtbl->CreatePixelShader(
            device,
            ps_code->lpVtbl->GetBufferPointer(ps_code),
            ps_code->lpVtbl->GetBufferSize(ps_code),
            NULL, &out->ps);

   if (gs_code)
      device->lpVtbl->CreateGeometryShader(
            device,
            gs_code->lpVtbl->GetBufferPointer(gs_code),
            gs_code->lpVtbl->GetBufferSize(gs_code),
            NULL, &out->gs);

   if (vs_code)
   {
      LPVOID buf_ptr  = vs_code->lpVtbl->GetBufferPointer(vs_code);
      SIZE_T buf_size = vs_code->lpVtbl->GetBufferSize(vs_code);
      device->lpVtbl->CreateVertexShader(device, buf_ptr, buf_size, NULL, &out->vs);
      if (input_element_descs)
         device->lpVtbl->CreateInputLayout(device, input_element_descs, num_elements,
               buf_ptr, buf_size, &out->layout);
   }

   Release(vs_code);
   Release(ps_code);
   Release(gs_code);

   return success;
}

static DXGI_FORMAT
d3d11_get_closest_match(D3D11Device device, DXGI_FORMAT desired_format, UINT desired_format_support)
{
   DXGI_FORMAT default_list[] = {desired_format, DXGI_FORMAT_UNKNOWN};
   DXGI_FORMAT* format        = dxgi_get_format_fallback_list(desired_format);

   if (!format)
      format = default_list;

   while (*format != DXGI_FORMAT_UNKNOWN)
   {
      UINT         format_support;
      if (SUCCEEDED(device->lpVtbl->CheckFormatSupport(device, *format,
                  &format_support))
            && ((format_support & desired_format_support) == desired_format_support))
         break;
      format++;
   }
   return *format;
}

/* The CPU-written twin the texture's updates copy from */
static void d3d11_init_staging(D3D11Device device, d3d11_texture_t* texture)
{
   D3D11_TEXTURE2D_DESC desc = texture->desc;
   desc.MipLevels            = 1;
   desc.BindFlags            = 0;
   desc.MiscFlags            = 0;
   desc.Usage                = D3D11_USAGE_STAGING;
   desc.CPUAccessFlags       = D3D11_CPU_ACCESS_WRITE;
   device->lpVtbl->CreateTexture2D(device, &desc, NULL, &texture->staging);
}

/* @staging: whether a sampled texture gets its CPU-written twin now;
 * one that may never be updated in place takes it on first use */
static bool d3d11_init_texture_ex(D3D11Device device,
      d3d11_texture_t* texture, bool staging)
{
   bool is_render_target            = texture->desc.BindFlags & D3D11_BIND_RENDER_TARGET;
   UINT format_support              = D3D11_FORMAT_SUPPORT_TEXTURE2D
      | (dxgi_format_is_integer(texture->desc.Format)
            ? D3D11_FORMAT_SUPPORT_SHADER_LOAD
            : D3D11_FORMAT_SUPPORT_SHADER_SAMPLE);

   texture->desc.MipLevels          = 1;
   texture->desc.ArraySize          = 1;
   texture->desc.SampleDesc.Count   = 1;
   texture->desc.SampleDesc.Quality = 0;
   texture->desc.BindFlags         |= D3D11_BIND_SHADER_RESOURCE;
   texture->desc.CPUAccessFlags     =
      texture->desc.Usage == D3D11_USAGE_DYNAMIC ? D3D11_CPU_ACCESS_WRITE : 0;

   if (texture->desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS)
   {
      /* Either axis above 1 is a bit above bit 0 in their OR, so
       * the two halve together as one word. */
      unsigned span;

      texture->desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
      span = texture->desc.Width | texture->desc.Height;

      while (span > 1)
      {
         span >>= 1;
         texture->desc.MipLevels++;
      }
   }

   if (texture->desc.BindFlags & D3D11_BIND_RENDER_TARGET)
      format_support |= D3D11_FORMAT_SUPPORT_RENDER_TARGET;

   texture->desc.Format = d3d11_get_closest_match(device, texture->desc.Format, format_support);

   if (FAILED(device->lpVtbl->CreateTexture2D(device, &texture->desc, NULL,
         &texture->handle)))
   {
      RARCH_ERR("[D3D11] Failed to create texture (%ux%u, fmt %u).\n",
            texture->desc.Width, texture->desc.Height,
            (unsigned)texture->desc.Format);
      return false;
   }

   {
      D3D11_SHADER_RESOURCE_VIEW_DESC view_desc;
      view_desc.Format                          = texture->desc.Format;
      view_desc.ViewDimension                   = D3D_SRV_DIMENSION_TEXTURE2D;
      view_desc.Texture2D.MostDetailedMip       = 0;
      view_desc.Texture2D.MipLevels             = texture->desc.MipLevels;
      device->lpVtbl->CreateShaderResourceView(device,
            (D3D11Resource)texture->handle, &view_desc, &texture->view);
   }

   if (is_render_target)
      device->lpVtbl->CreateRenderTargetView(device,
            (D3D11Resource)texture->handle, NULL, &texture->rt_view);
   else if (staging)
      d3d11_init_staging(device, texture);

   texture->size_data.x = texture->desc.Width;
   texture->size_data.y = texture->desc.Height;
   texture->size_data.z = 1.0f / texture->desc.Width;
   texture->size_data.w = 1.0f / texture->desc.Height;
   return true;
}

static bool d3d11_init_texture(D3D11Device device, d3d11_texture_t* texture)
{
   return d3d11_init_texture_ex(device, texture, true);
}

/* SRVs retain their resources independently of the producer's handle.
 * History owns its SRV references; the producer reuses only versions the
 * active viewer chain no longer names. Staging textures never rotate. */
static bool d3d11_media_pool_begin(d3d11_texture_t *t)
{
   if (!t->media_borrowable || !t->view || t->desc.MipLevels != 1)
      return false;
   if (t->media_versions) return true;
   t->media_versions = (D3D11ShaderResourceView*)calloc(
         GFX_MAX_FRAME_HISTORY + 2, sizeof(*t->media_versions));
   if (!t->media_versions) return false;
   t->media_versions[0] = t->view;
   t->view->lpVtbl->AddRef(t->view);
   t->media_version_count = 1;
   return true;
}

static D3D11ShaderResourceView d3d11_media_writable(d3d11_video_t *video,
      d3d11_texture_t *t)
{
   d3d11_chain_t *c = video->media_shader_chain;
   unsigned i, j, n;
   d3d11_texture_t made;
   if (!t->media_versions || !c || !c->history_borrowed) return t->view;
   n = c->shader_preset->history_size + 1;
   for (i = 0; i < t->media_version_count; i++)
   {
      for (j = 0; j < n; j++)
         if (c->history[j].view == t->media_versions[i]) break;
      if (j == n) return t->media_versions[i];
   }
   if (t->media_version_count == GFX_MAX_FRAME_HISTORY + 2) return NULL;
   memset(&made, 0, sizeof(made));
   made.desc = t->desc;
   if (!d3d11_init_texture_ex(video->device, &made, false)
         || !made.view || made.desc.Format != t->desc.Format)
   {
      d3d11_release_texture(&made);
      return NULL;
   }
   /* Transfer the SRV to the pool; it keeps the resource alive. */
   t->media_versions[t->media_version_count++] = made.view;
   Release(made.handle);
   Release(made.rt_view);
   return made.view;
}

static void d3d11_media_publish(d3d11_texture_t *t,
      D3D11ShaderResourceView view)
{
   D3D11Resource resource;
   if (view == t->view) return;
   view->lpVtbl->GetResource(view, &resource);
   view->lpVtbl->AddRef(view);
   Release(t->handle);
   Release(t->view);
   t->handle = (D3D11Texture2D)resource;
   t->view = view;
}

static void d3d11_update_texture(
      D3D11DeviceContext ctx,
      unsigned           width,
      unsigned           height,
      unsigned           pitch,
      DXGI_FORMAT        format,
      const void*        data,
      d3d11_texture_t*   texture)
{
   D3D11_MAPPED_SUBRESOURCE mapped_texture;
   D3D11_BOX frame_box;
   HRESULT hr;

   if (!texture->staging)
      return;

   frame_box.left   = 0;
   frame_box.top    = 0;
   frame_box.front  = 0;
   frame_box.right  = width;
   frame_box.bottom = height;
   frame_box.back   = 1;

   /* Busy staging must not bypass ABI channel conversion. */
   hr = ctx->lpVtbl->Map(ctx, (D3D11Resource)texture->staging, 0,
         D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped_texture);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
   {
      if (!(data = dxgi_upload_rows(width, height, &pitch, format, data,
                  texture->desc.Format, &texture->upload_data,
                  &texture->upload_size)))
         return;
      texture->media_history.copies = 0;
      ctx->lpVtbl->UpdateSubresource(ctx,
            (D3D11Resource)texture->handle, 0, &frame_box, data,
            pitch, 0);
      if (texture->desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS)
         ctx->lpVtbl->GenerateMips(ctx, texture->view);
      return;
   }
   if (FAILED(hr))
      return;

   dxgi_copy(
         width, height, format, pitch, data,
         texture->desc.Format, mapped_texture.RowPitch,
         mapped_texture.pData);

   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)texture->staging, 0);
   texture->media_history.copies = 0;
   ctx->lpVtbl->CopySubresourceRegion(
         ctx, (D3D11Resource)texture->handle, 0, 0, 0, 0,
         (D3D11Resource)texture->staging, 0, &frame_box);

   if (texture->desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS)
      ctx->lpVtbl->GenerateMips(ctx, texture->view);
}

/*
 * DISPLAY DRIVER
 */

static const char d3d11_bloom_vs_program[] = "bloom_vs";
static const char d3d11_bloom_ps_program[] = "bloom_ps";
#include "../common/menu_ribbon_shader.h"

static INLINE void d3d11_release_shader(d3d11_shader_t* shader);

static void d3d11_bloom_free(d3d11_video_t *d3d11)
{
   unsigned i;
   for (i = 0; i < 2; i++)
      d3d11_release_texture(&d3d11->bloom.tex[i]);
   for (i = 0; i < MENU_BLOOM_PASSES; i++)
      Release(d3d11->bloom.params[i]);
   d3d11_release_shader(&d3d11->bloom.shader);
   Release(d3d11->bloom.blend);
   for (i = 0; i < 3; i++)
      d3d11_release_texture(&d3d11->blur.tex[i]);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      Release(d3d11->blur.params[i]);
   Release(d3d11->blur.still);
   Release(d3d11->blur.composite);
   Release(d3d11->blur.blend);
   Release(d3d11->blur.copy_view);
   Release(d3d11->blur.copy);
   Release(d3d11->blur.target_view);
   d3d11->blur.target_view = NULL;
   d3d11->blur.target_res  = NULL;
}

/* The glow's shader, which the blur draws with too */
static bool d3d11_bloom_shader(d3d11_video_t *d3d11)
{
   if (d3d11->bloom.shader.vs)
      return true;
   return d3d11_init_shader(d3d11->device, d3d11_bloom_vs_program,
            sizeof(d3d11_bloom_vs_program), NULL, "VSMain", NULL, NULL,
            NULL, 0, &d3d11->bloom.shader, D3D11_FEATURE_LEVEL_HINT_DONTCARE)
      && d3d11_init_shader(d3d11->device, d3d11_bloom_ps_program,
            sizeof(d3d11_bloom_ps_program), NULL, NULL, "PSMain", NULL,
            NULL, 0, &d3d11->bloom.shader, D3D11_FEATURE_LEVEL_HINT_DONTCARE)
      && d3d11->bloom.shader.vs && d3d11->bloom.shader.ps;
}

/* A constant buffer of four floats: immutable with @init, else for
 * UpdateSubresource */
static D3D11Buffer d3d11_blur_params(d3d11_video_t *d3d11,
      const float *init)
{
   D3D11_BUFFER_DESC desc;
   D3D11_SUBRESOURCE_DATA data;
   D3D11Buffer buf = NULL;
   desc.ByteWidth           = 4 * sizeof(float);
   desc.Usage               = init ? D3D11_USAGE_IMMUTABLE
                                   : D3D11_USAGE_DEFAULT;
   desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
   desc.CPUAccessFlags      = 0;
   desc.MiscFlags           = 0;
   desc.StructureByteStride = 0;
   data.pSysMem             = init;
   data.SysMemPitch         = 0;
   data.SysMemSlicePitch    = 0;
   if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc,
               init ? &data : NULL, &buf)))
      return NULL;
   return buf;
}

/* One pass of the glow's shader into @rt over @dims */
static void d3d11_blur_draw(D3D11DeviceContext ctx,
      D3D11RenderTargetView rt, D3D11ShaderResourceView src,
      D3D11Buffer params, int x, int y, unsigned dims)
{
   D3D11ShaderResourceView empty = NULL;
   D3D11_VIEWPORT vp;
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
static bool d3d11_blur_images(d3d11_video_t *d3d11, unsigned blur_size)
{
   static const float still[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];
   UINT support = 0;
   DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
   UINT required = D3D11_FORMAT_SUPPORT_RENDER_TARGET
      | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
   unsigned i;
   if (!d3d11->blur.blend)
   {
      D3D11_BLEND_DESC blend;
      d3d11->blend_disable->lpVtbl->GetDesc(d3d11->blend_disable, &blend);
      blend.RenderTarget[0].BlendEnable    = TRUE;
      blend.RenderTarget[0].SrcBlend       = D3D11_BLEND_ONE;
      blend.RenderTarget[0].DestBlend      = D3D11_BLEND_INV_BLEND_FACTOR;
      blend.RenderTarget[0].BlendOp        = D3D11_BLEND_OP_ADD;
      blend.RenderTarget[0].SrcBlendAlpha  = D3D11_BLEND_ZERO;
      blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
      blend.RenderTarget[0].BlendOpAlpha   = D3D11_BLEND_OP_ADD;
      if (     FAILED(d3d11->device->lpVtbl->CreateBlendState(d3d11->device,
                  &blend, &d3d11->blur.blend))
            || !(d3d11->blur.still     = d3d11_blur_params(d3d11, still))
            || !(d3d11->blur.composite = d3d11_blur_params(d3d11, NULL)))
         return false;
   }
   if (SUCCEEDED(d3d11->device->lpVtbl->CheckFormatSupport(d3d11->device,
               DXGI_FORMAT_R16G16B16A16_FLOAT, &support))
         && (support & required) == required)
      format = DXGI_FORMAT_R16G16B16A16_FLOAT;
   for (i = 0; i < 3; i++)
   {
      d3d11_texture_t *t = &d3d11->blur.tex[i];
      unsigned d         = i == MENU_BLUR_COPY
         ? MENU_BLUR_COPY_DIMS(blur_size) : blur_size;
      d3d11_release_texture(t);
      memset(t, 0, sizeof(*t));
      t->desc.Width     = VIDEO_SCALE_W(d);
      t->desc.Height    = VIDEO_SCALE_H(d);
      t->desc.Format    = format;
      t->desc.Usage     = D3D11_USAGE_DEFAULT;
      t->desc.BindFlags = D3D11_BIND_RENDER_TARGET;
      if (!d3d11_init_texture_ex(d3d11->device, t, false)
            || !t->view || !t->rt_view)
         return false;
   }
   menu_blur_plan(plan, blur_size);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
   {
      Release(d3d11->blur.params[i]);
      if (!(d3d11->blur.params[i] = d3d11_blur_params(d3d11,
                  plan[i].params)))
         return false;
   }
   d3d11->blur.dims = blur_size;
   return true;
}

/* A copy of the rect, for a target that cannot be sampled or is not
 * covered whole: its format, as a view of it reads it */
static D3D11ShaderResourceView d3d11_blur_copy(d3d11_video_t *d3d11,
      D3D11Texture2D src, const D3D11_TEXTURE2D_DESC *src_desc,
      DXGI_FORMAT view_format, int x0, int y0, unsigned dims)
{
   D3D11DeviceContext ctx = d3d11->context;
   D3D11_BOX box;
   if (     dims != d3d11->blur.copy_dims
         || src_desc->Format != d3d11->blur.copy_format)
   {
      D3D11_TEXTURE2D_DESC desc;
      D3D11_SHADER_RESOURCE_VIEW_DESC view;
      Release(d3d11->blur.copy_view);
      Release(d3d11->blur.copy);
      d3d11->blur.copy_dims = 0;
      desc.Width              = VIDEO_SCALE_W(dims);
      desc.Height             = VIDEO_SCALE_H(dims);
      desc.MipLevels          = 1;
      desc.ArraySize          = 1;
      desc.Format             = src_desc->Format;
      desc.SampleDesc.Count   = 1;
      desc.SampleDesc.Quality = 0;
      desc.Usage              = D3D11_USAGE_DEFAULT;
      desc.BindFlags          = D3D11_BIND_SHADER_RESOURCE;
      desc.CPUAccessFlags     = 0;
      desc.MiscFlags          = 0;
      view.Format                    = view_format;
      view.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
      view.Texture2D.MostDetailedMip = 0;
      view.Texture2D.MipLevels       = 1;
      if (     FAILED(d3d11->device->lpVtbl->CreateTexture2D(d3d11->device,
                  &desc, NULL, &d3d11->blur.copy))
            || FAILED(d3d11->device->lpVtbl->CreateShaderResourceView(
                  d3d11->device, (D3D11Resource)d3d11->blur.copy, &view,
                  &d3d11->blur.copy_view)))
         return NULL;
      d3d11->blur.copy_dims   = dims;
      d3d11->blur.copy_format = src_desc->Format;
   }
   box.left   = (UINT)x0;
   box.top    = (UINT)y0;
   box.front  = 0;
   box.right  = (UINT)x0 + VIDEO_SCALE_W(dims);
   box.bottom = (UINT)y0 + VIDEO_SCALE_H(dims);
   box.back   = 1;
   ctx->lpVtbl->CopySubresourceRegion(ctx,
         (D3D11Resource)d3d11->blur.copy, 0, 0, 0, 0,
         (D3D11Resource)src, 0, &box);
   d3d11->blur.copy_view->lpVtbl->AddRef(d3d11->blur.copy_view);
   return d3d11->blur.copy_view;
}

static bool gfx_display_d3d11_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   D3D11DeviceContext ctx;
   D3D11RenderTargetView target = NULL;
   D3D11DepthStencilView depth  = NULL;
   D3D11ShaderResourceView src  = NULL;
   D3D11ShaderResourceView empty = NULL;
   D3D11Resource res            = NULL;
   D3D11Texture2D tex           = NULL;
   D3D11RasterizerState raster  = NULL;
   D3D11BlendState blend_state  = NULL;
   D3D11_TEXTURE2D_DESC desc;
   D3D11_RENDER_TARGET_VIEW_DESC rt_desc;
   D3D11_VIEWPORT viewport;
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];
   FLOAT blend_factor[4];
   UINT sample_mask, count = 1;
   float params[4], c;
   unsigned i, blur_size, rect;
   int x0, y0, x1, y1;
   bool ok = false;
   if (!d3d11 || d3d11->blur.failed)
      return false;
   ctx = d3d11->context;
   ctx->lpVtbl->OMGetRenderTargets(ctx, 1, &target, &depth);
   if (!target)
      goto end;
   target->lpVtbl->GetResource(target, &res);
   target->lpVtbl->GetDesc(target, &rt_desc);
   if (     !res || rt_desc.ViewDimension != D3D11_RTV_DIMENSION_TEXTURE2D
         || FAILED(res->lpVtbl->QueryInterface(res,
               uuidof(ID3D11Texture2D), (void**)&tex)))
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
   if (     !d3d11_bloom_shader(d3d11)
         || (blur_size != d3d11->blur.dims && !d3d11_blur_images(d3d11, blur_size)))
   {
      d3d11->blur.failed = true;
      goto end;
   }
   /* The target read in place where it can be, the whole of it */
   if (     (desc.BindFlags & D3D11_BIND_SHADER_RESOURCE)
         && !x0 && !y0
         && (UINT)x1 == desc.Width && (UINT)y1 == desc.Height)
   {
      if (res != d3d11->blur.target_res || !d3d11->blur.target_view)
      {
         D3D11_SHADER_RESOURCE_VIEW_DESC view;
         view.Format                    = rt_desc.Format;
         view.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
         view.Texture2D.MostDetailedMip = rt_desc.Texture2D.MipSlice;
         view.Texture2D.MipLevels       = 1;
         Release(d3d11->blur.target_view);
         d3d11->blur.target_view = NULL;
         d3d11->blur.target_res  = NULL;
         if (SUCCEEDED(d3d11->device->lpVtbl->CreateShaderResourceView(
                     d3d11->device, res, &view, &d3d11->blur.target_view)))
            d3d11->blur.target_res = res;
      }
      if ((src = d3d11->blur.target_view))
         src->lpVtbl->AddRef(src);
   }
   if (!src && !(src = d3d11_blur_copy(d3d11, tex, &desc, rt_desc.Format,
               x0, y0, rect)))
      goto end;

   ctx->lpVtbl->RSGetViewports(ctx, &count, &viewport);
   ctx->lpVtbl->RSGetState(ctx, &raster);
   ctx->lpVtbl->OMGetBlendState(ctx, &blend_state, blend_factor,
         &sample_mask);
   ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_disabled);
   ctx->lpVtbl->IASetInputLayout(ctx, NULL);
   ctx->lpVtbl->IASetPrimitiveTopology(ctx,
         D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   ctx->lpVtbl->VSSetShader(ctx, d3d11->bloom.shader.vs, NULL, 0);
   ctx->lpVtbl->PSSetShader(ctx, d3d11->bloom.shader.ps, NULL, 0);
   ctx->lpVtbl->GSSetShader(ctx, NULL, NULL, 0);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
         &d3d11->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blend_disable, NULL,
         D3D11_DEFAULT_SAMPLE_MASK);

   /* Halved at the copy's texel centres, a 2x2 average; then the
    * blur's passes */
   d3d11_blur_draw(ctx, d3d11->blur.tex[MENU_BLUR_COPY].rt_view, src,
         d3d11->blur.still, 0, 0, MENU_BLUR_COPY_DIMS(blur_size));
   menu_blur_plan(plan, blur_size);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      d3d11_blur_draw(ctx, d3d11->blur.tex[plan[i].dst].rt_view,
            d3d11->blur.tex[plan[i].src].view, d3d11->blur.params[i],
            0, 0, blur_size);

   /* Back over the rect: the gain darkens the blurred image and fades
    * it in, the blend factor darkens what it is faded over -
    * blurred * (1 - dim) * alpha + drawn * (1 - alpha) * (1 - dim) */
   params[0] = params[1] = params[2] = 0.0f;
   params[3] = (1.0f - dim) * alpha;
   ctx->lpVtbl->UpdateSubresource(ctx, (D3D11Resource)d3d11->blur.composite,
         0, NULL, params, 0, 0);
   c = 1.0f - (1.0f - alpha) * (1.0f - dim);
   {
      FLOAT factor[4];
      factor[0] = factor[1] = factor[2] = factor[3] = c;
      ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blur.blend, factor,
            D3D11_DEFAULT_SAMPLE_MASK);
   }
   d3d11_blur_draw(ctx, target, d3d11->blur.tex[0].view,
         d3d11->blur.composite, x0, y0, rect);

   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &empty);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &target, depth);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &viewport);
   ctx->lpVtbl->RSSetState(ctx, raster);
   ctx->lpVtbl->OMSetBlendState(ctx, blend_state, blend_factor, sample_mask);
   ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d11->ubo);
   /* Back to what the quads after it draw with: they bind none of it
    * themselves, and the message box over the blur is drawn next */
   ctx->lpVtbl->VSSetConstantBuffers(ctx, 0, 1, &d3d11->ubo);
   {
      d3d11_shader_t *shader = d3d11_sprite_shader(d3d11);
      UINT stride            = sizeof(d3d11_sprite_t);
      UINT offset            = 0;
      ctx->lpVtbl->IASetInputLayout(ctx, shader->layout);
      ctx->lpVtbl->VSSetShader(ctx, shader->vs, NULL, 0);
      ctx->lpVtbl->PSSetShader(ctx, shader->ps, NULL, 0);
      ctx->lpVtbl->GSSetShader(ctx, shader->gs, NULL, 0);
      ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &d3d11->sprites.vbo,
            &stride, &offset);
   }
   ctx->lpVtbl->IASetPrimitiveTopology(ctx,
         D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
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

static unsigned gfx_display_d3d11_bloom_begin(void *data, unsigned dims,
      bool defer)
{
   static const float clear[4] = {0, 0, 0, 0};
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   D3D11DeviceContext ctx;
   D3D11_VIEWPORT vp;
   unsigned i, bloom_dims = menu_bloom_dims(dims);
   UINT count = 1;
   (void)defer;
   if (!d3d11 || !bloom_dims || d3d11->bloom.failed)
      return 0;
   ctx = d3d11->context;
   if (!d3d11->bloom.blend)
   {
      D3D11_BLEND_DESC blend;
      if (!d3d11_bloom_shader(d3d11))
         goto error;
      d3d11->blend_ribbon->lpVtbl->GetDesc(d3d11->blend_ribbon, &blend);
      blend.RenderTarget[0].SrcBlend      = D3D11_BLEND_ONE;
      blend.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ZERO;
      blend.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
      if (FAILED(d3d11->device->lpVtbl->CreateBlendState(d3d11->device,
                  &blend, &d3d11->bloom.blend)))
         goto error;
   }
   if (bloom_dims != d3d11->bloom.dims)
   {
      UINT support = 0;
      DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
      UINT required = D3D11_FORMAT_SUPPORT_RENDER_TARGET
         | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE | D3D11_FORMAT_SUPPORT_BLENDABLE;
      if (SUCCEEDED(d3d11->device->lpVtbl->CheckFormatSupport(d3d11->device,
                  DXGI_FORMAT_R16G16B16A16_FLOAT, &support))
            && (support & required) == required)
         format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      for (i = 0; i < 2; i++)
      {
         d3d11_texture_t *t = &d3d11->bloom.tex[i];
         d3d11_release_texture(t);
         memset(t, 0, sizeof(*t));
         t->desc.Width     = VIDEO_SCALE_W(bloom_dims);
         t->desc.Height    = VIDEO_SCALE_H(bloom_dims);
         t->desc.Format    = format;
         t->desc.Usage     = D3D11_USAGE_DEFAULT;
         t->desc.BindFlags = D3D11_BIND_RENDER_TARGET;
         if (!d3d11_init_texture_ex(d3d11->device, t, false)
               || !t->view || !t->rt_view)
            goto error;
      }
      d3d11->bloom.passes = menu_bloom_plan(d3d11->bloom.plan, bloom_dims,
            format == DXGI_FORMAT_R16G16B16A16_FLOAT);
      for (i = 0; i < MENU_BLOOM_PASSES; i++)
      {
         D3D11_BUFFER_DESC desc;
         D3D11_SUBRESOURCE_DATA init;
         Release(d3d11->bloom.params[i]);
         d3d11->bloom.params[i] = NULL;
         if (i >= d3d11->bloom.passes)
            continue;
         desc.ByteWidth           = sizeof(d3d11->bloom.plan[i].params);
         desc.Usage               = D3D11_USAGE_IMMUTABLE;
         desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
         desc.CPUAccessFlags      = 0;
         desc.MiscFlags           = 0;
         desc.StructureByteStride = 0;
         init.pSysMem             = d3d11->bloom.plan[i].params;
         init.SysMemPitch         = 0;
         init.SysMemSlicePitch    = 0;
         if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device,
                     &desc, &init, &d3d11->bloom.params[i])))
            goto error;
      }
      d3d11->bloom.dims = bloom_dims;
   }
   ctx->lpVtbl->OMGetRenderTargets(ctx, 1, &d3d11->bloom.target,
         &d3d11->bloom.depth);
   ctx->lpVtbl->RSGetViewports(ctx, &count, &d3d11->bloom.viewport);
   ctx->lpVtbl->RSGetState(ctx, &d3d11->bloom.raster);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &d3d11->bloom.tex[0].rt_view, NULL);
   ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_disabled);
   vp.TopLeftX = vp.TopLeftY = 0;
   vp.Width    = VIDEO_SCALE_W(bloom_dims);
   vp.Height   = VIDEO_SCALE_H(bloom_dims);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
   ctx->lpVtbl->ClearRenderTargetView(ctx, d3d11->bloom.tex[0].rt_view, clear);
   return bloom_dims;
error:
   d3d11->bloom.failed = true;
   return 0;
}

static void gfx_display_d3d11_bloom_end(void *data, unsigned dims,
      bool defer)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   D3D11DeviceContext ctx = d3d11->context;
   D3D11ShaderResourceView empty = NULL;
   unsigned i;
   (void)dims;
   (void)defer;
   ctx->lpVtbl->IASetInputLayout(ctx, NULL);
   ctx->lpVtbl->VSSetShader(ctx, d3d11->bloom.shader.vs, NULL, 0);
   ctx->lpVtbl->PSSetShader(ctx, d3d11->bloom.shader.ps, NULL, 0);
   ctx->lpVtbl->GSSetShader(ctx, NULL, NULL, 0);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
         &d3d11->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   ctx->lpVtbl->IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   for (i = 0; i < d3d11->bloom.passes; i++)
   {
      const menu_bloom_pass_t *pass = &d3d11->bloom.plan[i];
      D3D11RenderTargetView target  = pass->dst == MENU_BLOOM_OUTPUT
         ? d3d11->bloom.target : d3d11->bloom.tex[pass->dst].rt_view;
      ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d11->bloom.params[i]);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &empty);
      ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &target, NULL);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1,
            &d3d11->bloom.tex[pass->src].view);
      ctx->lpVtbl->OMSetBlendState(ctx,
            pass->add ? d3d11->bloom.blend : d3d11->blend_disable,
            NULL, D3D11_DEFAULT_SAMPLE_MASK);
      if (pass->dst == MENU_BLOOM_OUTPUT)
         ctx->lpVtbl->RSSetViewports(ctx, 1, &d3d11->bloom.viewport);
      else
      {
         D3D11_VIEWPORT vp = d3d11->bloom.viewport;
         vp.TopLeftX = vp.TopLeftY = 0;
         vp.Width = VIDEO_SCALE_W(d3d11->bloom.dims);
         vp.Height = VIDEO_SCALE_H(d3d11->bloom.dims);
         ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
      }
      ctx->lpVtbl->Draw(ctx, 4, 0);
   }
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &empty);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &d3d11->bloom.target, d3d11->bloom.depth);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &d3d11->bloom.viewport);
   ctx->lpVtbl->RSSetState(ctx, d3d11->bloom.raster);
   ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d11->ubo);
   Release(d3d11->bloom.target);
   Release(d3d11->bloom.depth);
   Release(d3d11->bloom.raster);
}

static void gfx_display_d3d11_blend_begin(void *data)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;
   d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_enable, NULL, D3D11_DEFAULT_SAMPLE_MASK);
}

static void gfx_display_d3d11_blend_end(void *data)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;
   d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_disable, NULL, D3D11_DEFAULT_SAMPLE_MASK);
}

/* Compiles a menu effect the menu driver installed, from its SM4 HLSL.
 * Runs on the drawing thread, when the first effect is drawn, for every
 * effect installed so far. NULL when it will not compile; the effect is
 * then not drawn, and not tried again until the driver is remade. */
static void *gfx_display_d3d11_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   static const D3D11_INPUT_ELEMENT_DESC mesh_desc[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
   };
   static const D3D11_INPUT_ELEMENT_DESC quad_desc[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,
         0, offsetof(d3d11_vertex_t, position), D3D11_INPUT_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,
         0, offsetof(d3d11_vertex_t, texcoord), D3D11_INPUT_PER_VERTEX_DATA, 0 },
   };
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   struct d3d11_effect *fx;
   bool mesh;
   if (     !d3d11 || !desc || !desc->d3d_program
         || d3d11->effect_count >= countof(d3d11->effects))
      return NULL;
   fx   = &d3d11->effects[d3d11->effect_count];
   mesh = (desc->flags & GFX_EFFECT_MESH) != 0;
   memset(&fx->shader, 0, sizeof(fx->shader));
   if (!d3d11_init_shader(d3d11->device, desc->d3d_program,
            strlen(desc->d3d_program), NULL, "VSMain", "PSMain", NULL,
            mesh ? mesh_desc : quad_desc,
            mesh ? countof(mesh_desc) : countof(quad_desc),
            &fx->shader, D3D11_FEATURE_LEVEL_HINT_DONTCARE))
   {
      d3d11_release_shader(&fx->shader);
      return NULL;
   }
   fx->flags = desc->flags;
   d3d11->effect_count++;
   return fx;
}

static void gfx_display_d3d11_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   bool mask            = false;
   int vertex_count     = 1;
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
#ifdef HAVE_DXGI_HDR
   bool linear          = false;
#endif

   if (!d3d11 || !draw)
      return;

   switch (draw->effect ? 1 : 0)
   {
      case 1:
         {
            d3d11_shader_t *shader = &((struct d3d11_effect*)draw->effect)->shader;
            d3d11->context->lpVtbl->IASetInputLayout(d3d11->context, shader->layout);
            d3d11->context->lpVtbl->VSSetShader(d3d11->context, shader->vs, NULL, 0);
            d3d11->context->lpVtbl->PSSetShader(d3d11->context, shader->ps, NULL, 0);
            d3d11->context->lpVtbl->GSSetShader(d3d11->context, shader->gs, NULL, 0);
         }

         d3d11->context->lpVtbl->Draw(d3d11->context, draw->coords->vertices, 0);
         d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_enable, NULL, D3D11_DEFAULT_SAMPLE_MASK);

         {
            d3d11_shader_t *shader = d3d11_sprite_shader(d3d11);
            d3d11->context->lpVtbl->IASetInputLayout(d3d11->context, shader->layout);
            d3d11->context->lpVtbl->VSSetShader(d3d11->context, shader->vs, NULL, 0);
            d3d11->context->lpVtbl->PSSetShader(d3d11->context, shader->ps, NULL, 0);
            d3d11->context->lpVtbl->GSSetShader(d3d11->context, shader->gs, NULL, 0);
         }
         {
            UINT stride = sizeof(d3d11_sprite_t);
            UINT offset = 0;
            d3d11->context->lpVtbl->IASetVertexBuffers(
                  d3d11->context, 0, 1,
                  &d3d11->sprites.vbo, &stride, &offset);
         }
         d3d11->context->lpVtbl->IASetPrimitiveTopology(d3d11->context, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
         return;
   }

   if (draw->coords->vertex && draw->coords->tex_coord && draw->coords->color)
      vertex_count = draw->coords->vertices;

   if (     (!(d3d11->flags & D3D11_ST_FLAG_SPRITES_ENABLE))
         || (vertex_count > d3d11->sprites.capacity))
      return;

   {
      D3D11_MAPPED_SUBRESOURCE mapped_vbo;
      d3d11_sprite_t*          sprite = NULL;
      /* Rewinding the ring is where the GPU may still be reading:
       * DISCARD renames the buffer, so in-flight draws keep theirs. */
      D3D11_MAP map_type = D3D11_MAP_WRITE_NO_OVERWRITE;

      if (d3d11->sprites.offset + vertex_count > d3d11->sprites.capacity)
      {
         d3d11->sprites.offset = 0;
         map_type              = D3D11_MAP_WRITE_DISCARD;
      }

      d3d11->context->lpVtbl->Map(
            d3d11->context, (D3D11Resource)d3d11->sprites.vbo, 0, map_type, 0, &mapped_vbo);

      sprite = (d3d11_sprite_t*)mapped_vbo.pData + d3d11->sprites.offset;

      if (vertex_count == 1)
      {
         sprite->pos.x    = VIDEO_POS_X(draw->pos) / (float)d3d11->viewport.Width;
         sprite->pos.y    =
            (float)VIDEO_POS_FLIP_Y(d3d11->viewport.Height, draw->pos, draw->dims) / (float)d3d11->viewport.Height;
         sprite->pos.w    = VIDEO_SCALE_W(draw->dims) / (float)d3d11->viewport.Width;
         sprite->pos.h    = VIDEO_SCALE_H(draw->dims) / (float)d3d11->viewport.Height;

         sprite->coords.u = 0.0f;
         sprite->coords.v = 0.0f;
         sprite->coords.w = 1.0f;
         sprite->coords.h = 1.0f;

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
            d3d11_vertex_t* v = (d3d11_vertex_t*)sprite;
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

         {
            d3d11_shader_t *shader = &d3d11->shaders[VIDEO_SHADER_STOCK_BLEND];
            d3d11->context->lpVtbl->IASetInputLayout(d3d11->context, shader->layout);
            d3d11->context->lpVtbl->VSSetShader(d3d11->context, shader->vs, NULL, 0);
            d3d11->context->lpVtbl->PSSetShader(d3d11->context, shader->ps, NULL, 0);
            d3d11->context->lpVtbl->GSSetShader(d3d11->context, shader->gs, NULL, 0);
         }
         d3d11->context->lpVtbl->IASetPrimitiveTopology(d3d11->context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      }

      d3d11->context->lpVtbl->Unmap(d3d11->context, (D3D11Resource)d3d11->sprites.vbo, 0);
   }

   {
      d3d11_texture_t *texture = draw->texture
         ? (d3d11_texture_t*)draw->texture : &d3d11->sprites.white;
      /* The menu composite does any HDR encoding after these draws. */
      mask = texture->desc.ArraySize > 1 && texture->desc.Format == DXGI_FORMAT_R8_UNORM;
      if (mask)
         d3d11->context->lpVtbl->PSSetShader(d3d11->context,
               d3d11->sprites.mask_ps, NULL, 0);
      d3d11->context->lpVtbl->PSSetShaderResources(
            d3d11->context, 0, 1, &texture->view);
      d3d11->context->lpVtbl->PSSetSamplers(
            d3d11->context, 0, 1, (D3D11SamplerState*)&texture->sampler);
#ifdef HAVE_DXGI_HDR
      /* A texture wider than eight bits keeps its precision only in a
       * UI layer that can hold it; a half-float one is linear scRGB and
       * goes through the entry that inverts the composite's encode. */
      if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      {
         if (     texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
               || texture->desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM)
            if (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE)
               d3d11->flags |= D3D11_ST_FLAG_UI_WIDE;
         linear = vertex_count == 1
            && texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
         if (linear)
            d3d11->context->lpVtbl->PSSetShader(d3d11->context,
                  d3d11->sprites.shader_linear_hdr.ps, NULL, 0);
      }
#endif
   }

   if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC
         && vertex_count == 1 && d3d11->sprites.shader_plastic.ps)
      d3d11->context->lpVtbl->PSSetShader(d3d11->context,
            d3d11->sprites.shader_plastic.ps, NULL, 0);

   d3d11->context->lpVtbl->Draw(d3d11->context, vertex_count,
         d3d11->sprites.offset);
   d3d11->sprites.offset += vertex_count;
   if (mask || (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC && vertex_count == 1))
      d3d11->context->lpVtbl->PSSetShader(d3d11->context, d3d11_sprite_shader(d3d11)->ps, NULL, 0);
#ifdef HAVE_DXGI_HDR
   if (linear)
      d3d11->context->lpVtbl->PSSetShader(d3d11->context,
            d3d11_sprite_shader(d3d11)->ps, NULL, 0);
#endif

   if (vertex_count > 1)
   {
      d3d11_shader_t *shader = d3d11_sprite_shader(d3d11);
      d3d11->context->lpVtbl->IASetInputLayout(d3d11->context, shader->layout);
      d3d11->context->lpVtbl->VSSetShader(d3d11->context, shader->vs, NULL, 0);
      d3d11->context->lpVtbl->PSSetShader(d3d11->context, shader->ps, NULL, 0);
      d3d11->context->lpVtbl->GSSetShader(d3d11->context, shader->gs, NULL, 0);
      d3d11->context->lpVtbl->IASetPrimitiveTopology(d3d11->context, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   }
}

/* The slot whose buffers hold @mesh, made the first time it is drawn;
 * -1 when they cannot be had, and the mesh is streamed */
static int d3d11_mesh_slot(d3d11_video_t *d3d11,
      const gfx_display_mesh_t *mesh)
{
   D3D11_BUFFER_DESC desc;
   D3D11_SUBRESOURCE_DATA data;
   uint64_t oldest = (uint64_t)-1;
   int slot        = -1;
   unsigned i;

   for (i = 0; i < ARRAY_SIZE(d3d11->meshes); i++)
   {
      if (d3d11->meshes[i].vbo && d3d11->meshes[i].id == mesh->id)
         return (int)i;
      if (!d3d11->meshes[i].vbo)
      {
         if (slot < 0 || d3d11->meshes[slot].vbo)
            slot = (int)i;
      }
      else if ((slot < 0 || d3d11->meshes[slot].vbo)
            && d3d11->meshes[i].last_draw < oldest)
      {
         oldest = d3d11->meshes[i].last_draw;
         slot   = (int)i;
      }
   }
   if (slot < 0)
      return -1;
   Release(d3d11->meshes[slot].vbo);
   Release(d3d11->meshes[slot].ibo);
   d3d11->meshes[slot].id = 0;

   desc.Usage               = D3D11_USAGE_IMMUTABLE;
   desc.ByteWidth           = mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t);
   desc.BindFlags           = D3D11_BIND_VERTEX_BUFFER;
   desc.CPUAccessFlags      = 0;
   desc.MiscFlags           = 0;
   desc.StructureByteStride = 0;
   data.pSysMem             = mesh->vertices;
   data.SysMemPitch         = 0;
   data.SysMemSlicePitch    = 0;
   if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, &data,
               &d3d11->meshes[slot].vbo)))
   {
      d3d11->meshes[slot].vbo = NULL;
      return -1;
   }
   if (mesh->indices)
   {
      desc.ByteWidth = mesh->index_count * sizeof(uint16_t);
      desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
      data.pSysMem   = mesh->indices;
      if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, &data,
                  &d3d11->meshes[slot].ibo)))
      {
         d3d11->meshes[slot].ibo = NULL;
         Release(d3d11->meshes[slot].vbo);
         return -1;
      }
   }
   d3d11->meshes[slot].id = mesh->id;
   return slot;
}

/* Discard renames the upload store; no vertex expansion or staging copy. */
static bool d3d11_mesh_stream_fill(d3d11_video_t *d3d11,
      const gfx_display_mesh_t *mesh)
{
   const gfx_display_mesh_stream_t *stream = (const gfx_display_mesh_stream_t*)mesh->vertices;
   D3D11_BUFFER_DESC desc;
   unsigned capacity = gfx_display_mesh_stream_capacity_for(mesh->vertex_count);
   bool written;
   D3D11_MAPPED_SUBRESOURCE mapped;
   if (!capacity) return false;
   if (d3d11->mesh_stream_capacity < mesh->vertex_count)
   {
      D3D11Buffer buffer = NULL;
      memset(&desc, 0, sizeof(desc));
      desc.Usage = D3D11_USAGE_DYNAMIC;
      desc.ByteWidth = capacity * sizeof(gfx_display_mesh_vertex_t);
      desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
      if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, NULL, &buffer))) return false;
      Release(d3d11->mesh_stream);
      d3d11->mesh_stream = buffer;
      d3d11->mesh_stream_capacity = capacity;
   }
   if (FAILED(d3d11->context->lpVtbl->Map(d3d11->context,
               (D3D11Resource)d3d11->mesh_stream, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return false;
   written = gfx_display_mesh_stream_fill(stream, mesh->vertex_count,
         (gfx_display_mesh_vertex_t*)mapped.pData);
   d3d11->context->lpVtbl->Unmap(d3d11->context, (D3D11Resource)d3d11->mesh_stream, 0);
   return written;
}

static bool gfx_display_d3d11_mesh_draw_static(void *data, unsigned video_dims,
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
   D3D11_MAPPED_SUBRESOURCE mapped;
   D3D11BlendState blend    = NULL;
   FLOAT blend_factor[4];
   UINT sample_mask         = 0;
   UINT stride              = sizeof(gfx_display_mesh_vertex_t);
   UINT offset              = 0;
   d3d11_video_t *d3d11     = (d3d11_video_t*)data;
   d3d11_texture_t *tex;
   D3D11DeviceContext ctx;
   int slot = -1;
   D3D11Buffer vbo;
   d3d11_shader_t *shader;

   (void)video_dims;
   if (!d3d11 || !mesh || !d3d11->mesh_ubo) return false;
   shader = mesh->music ? &d3d11->music_shader : &d3d11->mesh_shader;
   if (!shader->vs || !shader->ps) return false;
   tex = texture ? (d3d11_texture_t*)texture : &d3d11->sprites.white;
   if (!mesh->id)
   {
      if (!d3d11_mesh_stream_fill(d3d11, mesh)) return false;
      vbo = d3d11->mesh_stream;
   }
   else
   {
      if ((slot = d3d11_mesh_slot(d3d11, mesh)) < 0) return false;
      d3d11->meshes[slot].last_draw = ++d3d11->mesh_draws;
      vbo = d3d11->meshes[slot].vbo;
   }
   ctx = d3d11->context;

   /* Through the same MVP the quads go through, so the display's 0..1
    * space lands where theirs does */
   if (FAILED(ctx->lpVtbl->Map(ctx, (D3D11Resource)d3d11->mesh_ubo, 0,
               D3D11_MAP_WRITE_DISCARD, 0, &mapped)) || !mapped.pData)
      return false;
   ubo = (struct mesh_ubo*)mapped.pData;
   video_mvp_unit_mesh(ubo->mvp.data, mvp, 0);
   memcpy(ubo->tint, tint, sizeof(ubo->tint));
   memset(ubo->music, 0, sizeof(ubo->music));
   if (mesh->music)
   {
      memcpy(ubo->music, mesh->music, sizeof(ubo->music));
      ubo->music[7] = tex->desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? 1.0f : 0.0f;
   }
   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)d3d11->mesh_ubo, 0);

   /* Meshes are drawn blended, as every driver draws them */
   ctx->lpVtbl->OMGetBlendState(ctx, &blend, blend_factor, &sample_mask);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blend_enable, NULL,
         D3D11_DEFAULT_SAMPLE_MASK);

   ctx->lpVtbl->IASetInputLayout(ctx, shader->layout);
   ctx->lpVtbl->VSSetShader(ctx, shader->vs, NULL, 0);
   ctx->lpVtbl->PSSetShader(ctx, shader->ps, NULL, 0);
   ctx->lpVtbl->GSSetShader(ctx, NULL, NULL, 0);
   ctx->lpVtbl->VSSetConstantBuffers(ctx, 0, 1, &d3d11->mesh_ubo);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &tex->view);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1, (D3D11SamplerState*)&tex->sampler);
   if (mesh->music)
   {
      ctx->lpVtbl->VSSetShaderResources(ctx, 0, 1, &tex->view);
      ctx->lpVtbl->VSSetSamplers(ctx, 0, 1, (D3D11SamplerState*)&tex->sampler);
   }
   ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &vbo,
         &stride, &offset);
   ctx->lpVtbl->IASetPrimitiveTopology(ctx,
         mesh->topology == GFX_MESH_TRIANGLE_STRIP
         ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
         : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   if (mesh->id && mesh->indices)
   {
      ctx->lpVtbl->IASetIndexBuffer(ctx, d3d11->meshes[slot].ibo,
            DXGI_FORMAT_R16_UINT, 0);
      ctx->lpVtbl->DrawIndexed(ctx, mesh->index_count, 0, 0);
   }
   else
      ctx->lpVtbl->Draw(ctx, mesh->vertex_count, 0);

   if (mesh->music)
   {
      D3D11ShaderResourceView empty = NULL;
      ctx->lpVtbl->VSSetShaderResources(ctx, 0, 1, &empty);
   }
   /* Back to what the quads after this one draw with */
   ctx->lpVtbl->OMSetBlendState(ctx, blend, blend_factor, sample_mask);
   Release(blend);
   ctx->lpVtbl->VSSetConstantBuffers(ctx, 0, 1, &d3d11->ubo);
   {
      d3d11_shader_t *shader = d3d11_sprite_shader(d3d11);
      UINT sprite_stride     = sizeof(d3d11_sprite_t);
      ctx->lpVtbl->IASetInputLayout(ctx, shader->layout);
      ctx->lpVtbl->VSSetShader(ctx, shader->vs, NULL, 0);
      ctx->lpVtbl->PSSetShader(ctx, shader->ps, NULL, 0);
      ctx->lpVtbl->GSSetShader(ctx, shader->gs, NULL, 0);
      ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &d3d11->sprites.vbo,
            &sprite_stride, &offset);
   }
   ctx->lpVtbl->IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   return true;
}
static bool gfx_display_d3d11_mesh_draw(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   if (!mesh) return false;
   return gfx_display_d3d11_mesh_draw_static(data, video_dims, mesh, mvp, texture, tint);
}


static void gfx_display_d3d11_draw_pipeline(gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data, unsigned video_dims)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   const struct d3d11_effect *fx;

   if (!d3d11 || !draw || !(fx = (const struct d3d11_effect*)draw->effect))
      return;

   if (fx->flags & GFX_EFFECT_MESH)
   {
      /* From the mesh's own buffer, its position only */
      const gfx_display_mesh_t *mesh = p_disp->effect_mesh;
      UINT stride = sizeof(gfx_display_mesh_vertex_t);
      UINT offset = 0;
      int slot;
      /* Nothing to draw it from */
      if (!mesh || (slot = d3d11_mesh_slot(d3d11, mesh)) < 0)
      {
         draw->coords->vertices = 0;
         return;
      }
      d3d11->meshes[slot].last_draw = ++d3d11->mesh_draws;
      d3d11->context->lpVtbl->IASetVertexBuffers(
            d3d11->context, 0, 1,
            &d3d11->meshes[slot].vbo, &stride, &offset);
      draw->coords->vertices = p_disp->effect_vertices;
      if (fx->flags & (GFX_EFFECT_BLEND_ADD | GFX_EFFECT_BLEND_SCREEN))
         d3d11->context->lpVtbl->OMSetBlendState(
               d3d11->context, (fx->flags & GFX_EFFECT_BLEND_ADD)
                  ? d3d11->blend_ribbon : d3d11->blend_pipeline,
               NULL, D3D11_DEFAULT_SAMPLE_MASK);
   }
   else
   {
      UINT stride = sizeof(d3d11_vertex_t);
      UINT offset = 0;
      d3d11->context->lpVtbl->IASetVertexBuffers(
            d3d11->context, 0, 1,
            &d3d11->frame.vbo, &stride, &offset);
      draw->coords->vertices = 4;
   }

   d3d11->context->lpVtbl->IASetPrimitiveTopology(
         d3d11->context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

   d3d11->ubo_values.time = p_disp->effect_time;
   d3d11->ubo_values.alpha = draw->color ? draw->color[3] : 1.0f;

   {
      /* Only the ribbon reads its data: written straight from
       * gfx_display */
      const float *ribbon = (fx->flags & GFX_EFFECT_RIBBON)
         ? gfx_display_ribbon_data(p_disp) : NULL;
      D3D11_MAPPED_SUBRESOURCE mapped_ubo;
      if (     SUCCEEDED(d3d11->context->lpVtbl->Map(
                  d3d11->context, (D3D11Resource)d3d11->ubo,
                  0, D3D11_MAP_WRITE_DISCARD, 0, &mapped_ubo))
            && mapped_ubo.pData)
      {
         d3d11_uniform_t *ubo = (d3d11_uniform_t*)mapped_ubo.pData;
         memcpy(ubo, &d3d11->ubo_values, offsetof(d3d11_uniform_t, ribbon));
         if (ribbon)
            memcpy(ubo->ribbon, ribbon, sizeof(ubo->ribbon));
         d3d11->context->lpVtbl->Unmap(d3d11->context,
               (D3D11Resource)d3d11->ubo, 0);
      }
   }
}

void gfx_display_d3d11_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   D3D11_RECT rect;
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;

   if (!d3d11)
      return;

   rect.left            = x;
   rect.top             = y;
   rect.right           = width  + x;
   rect.bottom          = height + y;

   d3d11->context->lpVtbl->RSSetScissorRects(d3d11->context, 1, &rect);
}

void gfx_display_d3d11_scissor_end(void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   D3D11_RECT rect;
   d3d11_video_t *d3d11  = (d3d11_video_t*)data;

   if (!d3d11)
      return;

   rect.left            = 0;
   rect.top             = 0;
   rect.right           = video_width;
   rect.bottom          = video_height;

   d3d11->context->lpVtbl->RSSetScissorRects(d3d11->context, 1, &rect);
}


/*
 * FONT DRIVER
 */

typedef struct
{
   d3d11_texture_t               texture;
   const font_renderer_driver_t* font_driver;
   void*                         font_data;
   struct font_atlas*            atlas;
   /* Glyph sprites gathered while a raster block is bound, drawn as
    * one batch by d3d11_font_flush_block(). */
   d3d11_sprite_t*               acc;
   video_font_raster_block_t*    block;
   d3d11_video_t*                d3d11;
   /* An RGBA8 texture's texels, when the device samples no A8: white
    * with the coverage as alpha, for UpdateSubresource, grown to the
    * largest region asked for and kept */
   uint32_t*                     expand;
   size_t                        expand_size;
   unsigned                      acc_count;
   unsigned                      acc_cap;
} d3d11_font_t;

static void d3d11_font_update_atlas_region(
      D3D11DeviceContext ctx, d3d11_font_t *font, unsigned xy0, unsigned xy1);

/* (Re)makes the font texture at the atlas's size and uploads all of
 * it: on first draw, and when the atlas has grown. The context keeps a
 * released texture alive for draws already recorded against it. When
 * the new texture cannot be made the old one stays, and the cells it
 * holds keep being uploaded into it. */
static void d3d11_font_make_texture(d3d11_video_t *d3d11,
      d3d11_font_t *font)
{
   d3d11_texture_t texture;
   memset(&texture, 0, sizeof(texture));
   texture.sampler     = d3d11->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_BORDER];
   texture.desc.Width  = font->atlas->width;
   texture.desc.Height = font->atlas->height;
   texture.desc.Format = (font->atlas->format == FONT_ATLAS_FORMAT_A16)
         ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_A8_UNORM;
   /* A device that samples no A8 - some of feature level 9 - takes the
    * coverage as the alpha of white RGBA8, which every feature level
    * samples and the font shader reads the same way. No fallback a
    * format list offers past A8 keeps the coverage in alpha. */
   if (texture.desc.Format == DXGI_FORMAT_A8_UNORM)
   {
      UINT support    = 0;
      const UINT need = D3D11_FORMAT_SUPPORT_TEXTURE2D
                      | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
      if (     FAILED(d3d11->device->lpVtbl->CheckFormatSupport(
                  d3d11->device, DXGI_FORMAT_A8_UNORM, &support))
            || (support & need) != need)
         texture.desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   }
   if (     !d3d11_init_texture(d3d11->device, &texture)
         || !texture.staging || !texture.view)
   {
      d3d11_release_texture(&texture);
      return;
   }
   d3d11_release_texture(&font->texture);
   font->texture = texture;
   if (     font->atlas->format == FONT_ATLAS_FORMAT_A16
         || font->texture.desc.Format != DXGI_FORMAT_A8_UNORM)
      /* the generic path's conversion table covers neither R16 nor
       * coverage into RGBA8's alpha; stage the whole atlas through the
       * region helper, which does both, instead */
      d3d11_font_update_atlas_region(d3d11->context, font, 0,
            VIDEO_SCALE_PACK(font->atlas->width, font->atlas->height));
   else
      d3d11_update_texture(
            d3d11->context, font->atlas->width, font->atlas->height, font->atlas->width,
            DXGI_FORMAT_A8_UNORM, font->atlas->buffer, &font->texture);
   font->atlas->dirty = false;
}

static void * d3d11_font_init(void* data, const char* font_path,
      float font_size, bool is_threaded)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;
   d3d11_font_t*  font  = (d3d11_font_t*)calloc(1, sizeof(*font));
   bool           want_a16 = false;

   if (!font)
      return NULL;

#ifdef HAVE_DXGI_HDR
   /* When outputting HDR, ask the font renderer for a
    * higher-precision coverage atlas (same policy as d3d12) */
   want_a16 = (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE) ? true : false;
#endif

   /* Layout and drawing populate the atlas on demand. Upload dirty
    * glyphs before drawing instead of rasterizing all ASCII at init. */
   if (!font_renderer_create_with_preload(
             &font->font_driver, &font->font_data, font_path, font_size,
             want_a16 ? FONT_ATLAS_FORMAT_A16 : FONT_ATLAS_FORMAT_A8, false))
   {
      free(font);
      return NULL;
   }

   font->d3d11               = d3d11;
   font->atlas               = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, up to the largest 2D texture the feature
    * level guarantees */
   {
      unsigned max_tex = 2048;
      if (d3d11->supportedFeatureLevel >= D3D_FEATURE_LEVEL_11_0)
         max_tex = 16384;
      else if (d3d11->supportedFeatureLevel >= D3D_FEATURE_LEVEL_10_0)
         max_tex = 8192;
      else if (d3d11->supportedFeatureLevel >= D3D_FEATURE_LEVEL_9_3)
         max_tex = 4096;
      font->atlas->max_dims = VIDEO_SCALE_PACK(max_tex, max_tex);
   }
   /* Measuring text needs the CPU atlas only. The first draw creates
    * the texture at the size reached during layout. */
   return font;
}

static void d3d11_font_free(void* data, bool is_threaded)
{
   d3d11_font_t* font = (d3d11_font_t*)data;

   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   Release(font->texture.handle);
   Release(font->texture.staging);
   Release(font->texture.view);
   free(font->expand);
   free(font->acc);
   free(font);
}

static int d3d11_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   d3d11_font_t *font = (d3d11_font_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* Update only the atlas dirty rectangles @r[0..@n) of the font
 * texture: map the staging texture once, copy each one's rows, and
 * issue a boxed CopySubresourceRegion for each - or, with the staging
 * texture still the GPU's, hand each one's rows to UpdateSubresource.
 * The generic d3d11_update_texture() re-uploads the whole surface. */
static void d3d11_font_update_atlas_rects(D3D11DeviceContext ctx,
      d3d11_font_t *font, const unsigned (*r)[2], unsigned n)
{
   unsigned i, y, kept = 0;
   D3D11_BOX box[FONT_ATLAS_DIRTY_MAX];
   D3D11_MAPPED_SUBRESOURCE mapped;
   HRESULT hr;
   size_t esz = (font->atlas->format == FONT_ATLAS_FORMAT_A16)
         ? sizeof(uint16_t) : sizeof(uint8_t);
   /* An RGBA8 texture, for a device that samples no A8: white, the
    * coverage its alpha */
   bool rgba  = font->texture.desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;

   if (n > FONT_ATLAS_DIRTY_MAX)
      n = FONT_ATLAS_DIRTY_MAX;
   for (i = 0; i < n; i++)
   {
      unsigned x0 = VIDEO_SCALE_W(r[i][0]);
      unsigned y0 = VIDEO_SCALE_H(r[i][0]);
      unsigned x1 = VIDEO_SCALE_W(r[i][1]);
      unsigned y1 = VIDEO_SCALE_H(r[i][1]);
      /* Within the texture as well as the atlas: an atlas the texture
       * could not follow is larger than it */
      if (x1 > (unsigned)font->texture.desc.Width)
         x1 = (unsigned)font->texture.desc.Width;
      if (y1 > (unsigned)font->texture.desc.Height)
         y1 = (unsigned)font->texture.desc.Height;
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

   /* The staging texture may still be the GPU's from the last glyphs:
    * those go in through the driver instead, which never waits */
   hr = ctx->lpVtbl->Map(ctx, (D3D11Resource)font->texture.staging, 0,
         D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
   {
      for (i = 0; i < kept; i++)
      {
         if (rgba)
         {
            unsigned x;
            unsigned w = box[i].right - box[i].left;
            unsigned h = box[i].bottom - box[i].top;
            if ((size_t)w * h > font->expand_size)
            {
               uint32_t *buf = (uint32_t*)malloc((size_t)w * h
                     * sizeof(uint32_t));
               if (!buf)
                  continue;
               free(font->expand);
               font->expand      = buf;
               font->expand_size = (size_t)w * h;
            }
            for (y = 0; y < h; y++)
            {
               const uint8_t *src = font->atlas->buffer
                  + (size_t)(box[i].top + y) * font->atlas->width
                  + box[i].left;
               for (x = 0; x < w; x++)
                  font->expand[(size_t)y * w + x] =
                     ((uint32_t)src[x] << 24) | 0x00FFFFFFu;
            }
            ctx->lpVtbl->UpdateSubresource(ctx,
                  (D3D11Resource)font->texture.handle, 0, &box[i],
                  font->expand, (UINT)(w * sizeof(uint32_t)), 0);
         }
         else
            ctx->lpVtbl->UpdateSubresource(ctx,
                  (D3D11Resource)font->texture.handle, 0, &box[i],
                  font->atlas->buffer
                     + ((size_t)box[i].top * font->atlas->width
                        + box[i].left) * esz,
                  (UINT)(font->atlas->width * esz), 0);
      }
      return;
   }
   if (FAILED(hr))
      return;

   for (i = 0; i < kept; i++)
      for (y = box[i].top; y < box[i].bottom; y++)
      {
         const uint8_t *src = font->atlas->buffer
               + ((size_t)y * font->atlas->width + box[i].left) * esz;
         if (rgba)
         {
            unsigned x;
            uint32_t *dst = (uint32_t*)((uint8_t*)mapped.pData
                  + y * mapped.RowPitch) + box[i].left;
            for (x = 0; x < box[i].right - box[i].left; x++)
               dst[x] = ((uint32_t)src[x] << 24) | 0x00FFFFFFu;
         }
         else
            memcpy((uint8_t*)mapped.pData + y * mapped.RowPitch
                        + (size_t)box[i].left * esz,
                   src, (size_t)(box[i].right - box[i].left) * esz);
      }

   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)font->texture.staging, 0);

   for (i = 0; i < kept; i++)
      ctx->lpVtbl->CopySubresourceRegion(
            ctx, (D3D11Resource)font->texture.handle, 0,
            box[i].left, box[i].top, 0,
            (D3D11Resource)font->texture.staging, 0, &box[i]);
}

/* The atlas region @xy0..@xy1, as one rectangle */
static void d3d11_font_update_atlas_region(
      D3D11DeviceContext ctx, d3d11_font_t *font, unsigned xy0, unsigned xy1)
{
   unsigned r[1][2];
   r[0][0] = xy0;
   r[0][1] = xy1;
   d3d11_font_update_atlas_rects(ctx, font, (const unsigned (*)[2])r, 1);
}

static void d3d11_font_draw_sprites(d3d11_video_t *d3d11,
      d3d11_font_t *font, unsigned start_offset, unsigned total_count);
static void d3d11_font_upload_atlas(d3d11_video_t *d3d11,
      d3d11_font_t *font);

static void d3d11_font_render_msg(
      void *userdata,
      void* data,
      const char* msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   float line_height;
   int drop_x, drop_y;
   struct font_line_metrics *line_metrics = NULL;
   enum text_alignment text_align;
   const struct font_glyph* glyph_q;
   unsigned color, color_dark, r, g, b, alpha;
   float x, y, scale, drop_mod, drop_alpha;
   bool have_drop;
   unsigned total_count;
   unsigned start_offset;
   D3D11_MAPPED_SUBRESOURCE mapped_vbo;
   D3D11_MAP map_type = D3D11_MAP_WRITE_NO_OVERWRITE;
   HRESULT hr;
   d3d11_sprite_t *v                = NULL;
   d3d11_font_t *font               = (d3d11_font_t*)data;
   d3d11_video_t *d3d11             = (d3d11_video_t*)userdata;
   unsigned width                   = VIDEO_SCALE_W(d3d11->vp.full_dims);
   unsigned height                  = VIDEO_SCALE_H(d3d11->vp.full_dims);
   const struct font_glyph* (*get_glyph)(void*, uint32_t) = NULL;
   void *font_data                  = NULL;
   float inv_vp_w, inv_vp_h, inv_tex_w, inv_tex_h;
   float scale_inv_vp_w, scale_inv_vp_h;
   float win_w;
   int   drop_x_px, drop_y_px;
   int   base_lx;

   if (!font || !msg || !*msg)
      return;
   if (!(d3d11->flags & D3D11_ST_FLAG_SPRITES_ENABLE))
      return;

   /* Asked for before anything is laid out: it may have grown, and the
    * texture coordinates are taken from the texture's size */
   if (font->font_driver && font->font_data)
   {
      font->atlas = font->font_driver->get_atlas(font->font_data);
      if (     font->texture.desc.Width  != font->atlas->width
            || font->texture.desc.Height != font->atlas->height)
         d3d11_font_make_texture(d3d11, font);
   }
   if (!font->texture.view)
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


   get_glyph                  = font->font_driver->get_glyph;
   font_data                  = font->font_data;

   glyph_q     = font->font_driver
      ? get_glyph(font_data, '?') : NULL;
   font->font_driver->get_line_metrics(font_data, &line_metrics);
   line_height = line_metrics->height * scale / height;

   have_drop   = (drop_x || drop_y);
   color_dark  = 0;
   if (have_drop)
   {
      unsigned r_dark    = r * drop_mod;
      unsigned g_dark    = g * drop_mod;
      unsigned b_dark    = b * drop_mod;
      unsigned alpha_drk = alpha * drop_alpha;
      color_dark         = DXGI_COLOR_RGBA(r_dark, g_dark, b_dark, alpha_drk);
   }

   /* Precompute reciprocals and scale*reciprocal products once. */
   inv_vp_w        = rp.x_scale / (float)d3d11->viewport.Width;
   win_w           = width / rp.x_scale;
   inv_vp_h        = 1.0f / (float)d3d11->viewport.Height;
   inv_tex_w       = 1.0f / (float)font->texture.desc.Width;
   inv_tex_h       = 1.0f / (float)font->texture.desc.Height;
   scale_inv_vp_w  = scale * inv_vp_w;
   scale_inv_vp_h  = scale * inv_vp_h;

   /* Precompute the drop-shadow pixel offset once.  The shadow
    * sprite positions are the foreground positions shifted by this constant,
    * so both can be emitted from a single glyph lookup. */
   drop_x_px = have_drop
      ? (int)roundf((x + scale * drop_x / win_w) * win_w)
        - (int)roundf(x * win_w)
      : 0;
   drop_y_px = have_drop
      ? (int)roundf((1.0f - (y + scale * drop_y / height)) * height)
        - (int)roundf((1.0f - y) * height)
      : 0;

   /* Base lx depends only on x and width â€” constant across lines. */
   base_lx = (int)roundf(x * win_w);

   /* Capacity check without strlen: scan the message once to
    * count bytes while also finding newlines.  The byte count is a
    * conservative upper bound on glyph count (UTF-8 multi-byte sequences
    * produce fewer glyphs than bytes). */
   {
      const char *p  = msg;
      size_t total_bytes = 0;
      size_t need;
      while (*p)
      {
         p++;
         total_bytes++;
      }
      need = have_drop ? total_bytes * 2 : total_bytes;
      if (font->block)
      {
         /* Gather into the block; the draw happens at flush */
         unsigned want = font->acc_count + (unsigned)need;
         if (want > font->acc_cap)
         {
            unsigned cap = font->acc_cap ? font->acc_cap : 512;
            d3d11_sprite_t *acc;
            while (cap < want)
               cap *= 2;
            if (!(acc = (d3d11_sprite_t*)realloc(font->acc,
                        cap * sizeof(*acc))))
               return;
            font->acc     = acc;
            font->acc_cap = cap;
         }
         mapped_vbo.pData = font->acc;
         start_offset     = font->acc_count;
      }
      else
      {
         if (d3d11->sprites.offset + need > (unsigned)d3d11->sprites.capacity)
         {
            d3d11->sprites.offset = 0;
            map_type              = D3D11_MAP_WRITE_DISCARD;
         }

         /* Single Map for the entire message (all lines, shadow + foreground). */
         hr = d3d11->context->lpVtbl->Map(
               d3d11->context, (D3D11Resource)d3d11->sprites.vbo,
               0, map_type, 0, &mapped_vbo);

         if (FAILED(hr))
            return;
         start_offset = d3d11->sprites.offset;
      }
   }

   v = (d3d11_sprite_t*)mapped_vbo.pData + start_offset;

   /* Each line's shadow sprites go ahead of its glyph sprites, so the
    * shadows draw behind the text. With a shadow the line is measured
    * first: knowing its glyph count, every sprite is written straight
    * to its slot - shadow k at v_line + k, glyph k at v_line + n + k.
    * Right and centred lines are shifted once their advance is known,
    * and their shadows taken from the shifted glyphs. */
   {
      d3d11_sprite_t *v_line = v;
      unsigned n             = 0;
      unsigned k             = 0;
      bool line_ok           = false;
      int lx                 = base_lx;
      int fg_ly              = 0;
      int fx                 = 0;
      int fy                 = 0;
      int sx                 = 0;
      int sy                 = 0;
      int capacity           = font->block
         ? (int)(font->acc_cap - start_offset) : d3d11->sprites.capacity;
      bool need_align        = (text_align == TEXT_ALIGN_RIGHT
                                 || text_align == TEXT_ALIGN_CENTER);

#define D3D11_FONT_SPRITE(dst, px, py, glyph, col) \
      do \
      { \
         (dst)->pos.x           = ((px) + (glyph)->draw_offset_x * scale) * inv_vp_w; \
         (dst)->pos.y           = ((py) + (glyph)->draw_offset_y * scale) * inv_vp_h; \
         (dst)->pos.w           = VIDEO_SCALE_W((glyph)->dims) * scale_inv_vp_w; \
         (dst)->pos.h           = VIDEO_SCALE_H((glyph)->dims) * scale_inv_vp_h; \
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

#define FONT_LAYOUT_ALIGNED have_drop
      /* An empty line, or one too long for the sprite buffer, is not
       * looked up either */
#define FONT_LAYOUT_SKIP(line, bytes) \
      ((bytes) == 0 || (bytes) > (unsigned)capacity)
#define FONT_LAYOUT_LINE(line, width, count, bytes) \
      do \
      { \
         (void)(width); \
         line_ok = ((bytes) > 0 && (bytes) <= (unsigned)capacity); \
         fg_ly   = (int)roundf((1.0f - (y - (float)(line) * line_height)) \
               * height); \
         fx      = lx; \
         fy      = fg_ly; \
         sx      = lx + drop_x_px; \
         sy      = fg_ly + drop_y_px; \
         v_line  = v; \
         n       = (count); \
         k       = 0; \
      } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         /* This driver keeps its own truncating pen */ \
         (void)(pen_x); \
         (void)(pen_y); \
         if (!line_ok) \
            break; \
         if (!have_drop) \
            D3D11_FONT_SPRITE(v_line + k, fx, fy, glyph, color); \
         else \
         { \
            D3D11_FONT_SPRITE(v_line + n + k, fx, fy, glyph, color); \
            if (!need_align) \
            { \
               D3D11_FONT_SPRITE(v_line + k, sx, sy, glyph, color_dark); \
               sx += (glyph)->advance_x * scale; \
               sy += (glyph)->advance_y * scale; \
            } \
         } \
         k++; \
         fx += (glyph)->advance_x * scale; \
         fy += (glyph)->advance_y * scale; \
      } while (0)
#define FONT_LAYOUT_LINE_END() \
      do \
      { \
         d3d11_sprite_t *fg = have_drop ? v_line + n : v_line; \
         if (!line_ok) \
            break; \
         /* Right and centred: shift the line by its advance */ \
         if (need_align) \
         { \
            float shift_vp; \
            int advance_px = fx - lx; \
            if (text_align == TEXT_ALIGN_RIGHT) \
               shift_vp = -(float)advance_px * inv_vp_w; \
            else /* TEXT_ALIGN_CENTER */ \
               shift_vp = -(float)(advance_px / 2) * inv_vp_w; \
            if (shift_vp != 0.0f) \
            { \
               unsigned j; \
               for (j = 0; j < k; j++) \
                  fg[j].pos.x += shift_vp; \
            } \
            if (have_drop) \
            { \
               unsigned j; \
               float dx_vp = (float)drop_x_px * inv_vp_w; \
               float dy_vp = (float)drop_y_px * inv_vp_h; \
               for (j = 0; j < k; j++) \
               { \
                  v_line[j]            = fg[j]; \
                  v_line[j].pos.x     += dx_vp; \
                  v_line[j].pos.y     += dy_vp; \
                  v_line[j].colors[0]  = color_dark; \
                  v_line[j].colors[1]  = color_dark; \
                  v_line[j].colors[2]  = color_dark; \
                  v_line[j].colors[3]  = color_dark; \
               } \
            } \
         } \
         v = fg + k; \
      } while (0)
#include "../font_layout.h"
#undef D3D11_FONT_SPRITE
   }

   total_count = (unsigned)(v
         - ((d3d11_sprite_t*)mapped_vbo.pData + start_offset));

   if (font->block)
   {
      /* The atlas goes up once, at flush, for every glyph the block's
       * strings discovered; the renderer keeps merging the rectangle */
      font->acc_count                  += total_count;
      font->block->carr.coords.vertices = font->acc_count;
      return;
   }

   d3d11_font_upload_atlas(d3d11, font);

   /* Single Unmap for the entire message. */
   d3d11->context->lpVtbl->Unmap(
         d3d11->context, (D3D11Resource)d3d11->sprites.vbo, 0);

   if (!total_count)
      return;

   d3d11_font_draw_sprites(d3d11, font, start_offset, total_count);
}

/* Uploads the atlas rectangle dirtied since the last upload. No-op
 * when nothing is dirty. */
static void d3d11_font_upload_atlas(d3d11_video_t *d3d11,
      d3d11_font_t *font)
{
   if (font->atlas->dirty)
   {
      if (font->texture.staging)
      {
         unsigned i, n = font_atlas_dirty_rects(font->atlas);
         unsigned r[FONT_ATLAS_DIRTY_MAX][2];
         for (i = 0; i < n; i++)
            font_atlas_dirty_rect(font->atlas, i, &r[i][0], &r[i][1]);
         d3d11_font_update_atlas_rects(d3d11->context, font,
               (const unsigned (*)[2])r, n);
      }
      font->atlas->dirty = false;
   }
}

/* Draws total_count glyph sprites already in the sprite ring at
 * start_offset with the atlas bound. */
static void d3d11_font_draw_sprites(d3d11_video_t *d3d11,
      d3d11_font_t *font, unsigned start_offset, unsigned total_count)
{
   {
      d3d11_texture_t *texture = (d3d11_texture_t*)&font->texture;
      d3d11->context->lpVtbl->PSSetShaderResources(
            d3d11->context, 0, 1, &texture->view);
      d3d11->context->lpVtbl->PSSetSamplers(
            d3d11->context, 0, 1,
            (D3D11SamplerState*)&texture->sampler);
   }
   d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_enable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);

   /* Single draw call + single shader swap for all lines combined. */
#ifdef HAVE_DXGI_HDR
   if (     (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && (font->atlas->format == FONT_ATLAS_FORMAT_A16))
      d3d11->context->lpVtbl->PSSetShader(
            d3d11->context, d3d11->sprites.shader_font_a16_hdr.ps, NULL, 0);
   else
#endif
   d3d11->context->lpVtbl->PSSetShader(
         d3d11->context, d3d11_sprite_font_shader(d3d11)->ps, NULL, 0);
   if (font->block && font->block->xmb_plastic)
   {
      D3D11PixelShader plastic = font->atlas->format == FONT_ATLAS_FORMAT_A16
         ? d3d11->sprites.shader_font_plastic_a16.ps
         : d3d11->sprites.shader_font_plastic.ps;
      if (plastic)
         d3d11->context->lpVtbl->PSSetShader(
               d3d11->context, plastic, NULL, 0);
   }
   d3d11->context->lpVtbl->Draw(
         d3d11->context, total_count, start_offset);
   d3d11->context->lpVtbl->PSSetShader(
         d3d11->context, d3d11_sprite_shader(d3d11)->ps, NULL, 0);

   d3d11->sprites.offset = start_offset + total_count;
}

static void d3d11_font_bind_block(void *data, void *userdata)
{
   d3d11_font_t *font = (d3d11_font_t*)data;
   if (font)
      font->block = (video_font_raster_block_t*)userdata;
}

static void d3d11_font_flush_block(unsigned dims, void *data)
{
   D3D11_MAPPED_SUBRESOURCE mapped_vbo;
   D3D11_MAP map_type  = D3D11_MAP_WRITE_NO_OVERWRITE;
   d3d11_font_t *font  = (d3d11_font_t*)data;
   d3d11_video_t *d3d11;
   unsigned count, start_offset;

   if (!font || !font->block || !font->acc_count)
      return;
   d3d11 = font->d3d11;
   if (!d3d11 || !(d3d11->flags & D3D11_ST_FLAG_SPRITES_ENABLE))
   {
      font->acc_count = 0;
      return;
   }

   count = font->acc_count;
   if (count > (unsigned)d3d11->sprites.capacity)
      count = (unsigned)d3d11->sprites.capacity;
   if (d3d11->sprites.offset + count > (unsigned)d3d11->sprites.capacity)
   {
      d3d11->sprites.offset = 0;
      map_type              = D3D11_MAP_WRITE_DISCARD;
   }
   start_offset = d3d11->sprites.offset;

   if (SUCCEEDED(d3d11->context->lpVtbl->Map(
               d3d11->context, (D3D11Resource)d3d11->sprites.vbo,
               0, map_type, 0, &mapped_vbo)))
   {
      memcpy((d3d11_sprite_t*)mapped_vbo.pData + start_offset,
            font->acc, count * sizeof(d3d11_sprite_t));
      d3d11->context->lpVtbl->Unmap(
            d3d11->context, (D3D11Resource)d3d11->sprites.vbo, 0);
      d3d11_font_upload_atlas(d3d11, font);
      d3d11_font_draw_sprites(d3d11, font, start_offset, count);
   }
   font->acc_count = 0;
}

static const struct font_glyph* d3d11_font_get_glyph(void *data, uint32_t code)
{
   d3d11_font_t* font = (d3d11_font_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph((void*)font->font_data, code);
   return NULL;
}

static bool d3d11_font_get_line_metrics(void* data, struct font_line_metrics **metrics)
{
   d3d11_font_t* font = (d3d11_font_t*)data;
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

static INLINE void d3d11_release_shader(d3d11_shader_t* shader)
{
   Release(shader->layout);
   Release(shader->vs);
   Release(shader->ps);
   Release(shader->gs);
}

static uint32_t d3d11_get_flags(void *data)
{
   uint32_t flags       = 0;
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;

#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   /* a borderless fullscreen toggle restyles the window; see
    * d3d11_set_video_mode() */
   if (win32_fullscreen_in_place())
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_IN_PLACE);
      BIT32_SET(flags, GFX_CTX_FLAGS_WINDOW_RESIZE_IN_PLACE);
      BIT32_SET(flags, GFX_CTX_FLAGS_FULLSCREEN_EXCLUSIVE_IN_PLACE);
   }
#endif
   BIT32_SET(flags, GFX_CTX_FLAGS_CUSTOMIZABLE_FRAME_LATENCY);
   BIT32_SET(flags, GFX_CTX_FLAGS_MENU_FRAME_FILTERING);
   BIT32_SET(flags, GFX_CTX_FLAGS_OVERLAY_BEHIND_MENU_SUPPORTED);
   BIT32_SET(flags, GFX_CTX_FLAGS_BLACK_FRAME_INSERTION);
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
   BIT32_SET(flags, GFX_CTX_FLAGS_SUBFRAME_SHADERS);
   BIT32_SET(flags, GFX_CTX_FLAGS_FAST_TOGGLE_SHADERS);
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE);
#endif
   if (d3d11 && retro_atomic_load_acquire_int(&d3d11->views.allowed))
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
#ifdef D3D11_WINDOWS
      /* Screens in windows of their own, each with its own swapchain
       * in its display's HDR mode */
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_WINDOWS);
#endif
   }
   if (d3d11 && retro_atomic_load_acquire_int(&d3d11->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);

   return flags;
}

#ifdef HAVE_OVERLAY
/* The page goes, the sprite buffer stays: d3d11_overlay_sprites_begin()
 * reuses it for the next page while it is big enough. Releasing it
 * here, at the top of every page load, left that reuse with nothing
 * to reuse and made a page switch a CreateBuffer. */
static void d3d11_free_overlay_page(d3d11_video_t* d3d11)
{
   int i;
   if (!d3d11->overlays.borrowed)
      for (i = 0; i < d3d11->overlays.count; i++)
         d3d11_release_texture(&d3d11->overlays.textures[i]);
   free(d3d11->overlays.textures);
   d3d11->overlays.textures     = NULL;
   d3d11->overlays.count        = 0;
   d3d11->overlays.borrowed     = false;
}

static void d3d11_free_overlays(d3d11_video_t* d3d11)
{
   d3d11_free_overlay_page(d3d11);
   Release(d3d11->overlays.vbo);
   free(d3d11->overlays.shadow);
   d3d11->overlays.vbo          = NULL;
   d3d11->overlays.shadow       = NULL;
   d3d11->overlays.vbo_capacity = 0;
}

/* Sprite @index of the page, to be written - or NULL when there is no
 * such sprite: no page loaded, a page whose load failed, an index off
 * the end of it. The setters are called whenever the frontend likes,
 * not only after a load that worked. */
static d3d11_sprite_t *d3d11_overlay_sprite(d3d11_video_t *d3d11,
      unsigned index)
{
   if (     !d3d11
         || !d3d11->overlays.shadow
         || (int)index >= d3d11->overlays.count)
      return NULL;
   d3d11->overlays.dirty = true;
   return &d3d11->overlays.shadow[index];
}

/* The page's sprite buffer and its copy, reused across pages while big
 * enough, and @num sprites reset to the whole screen in white. The
 * draw uploads them. */
static bool d3d11_overlay_sprites_begin(d3d11_video_t *d3d11,
      unsigned num)
{
   unsigned i;
   d3d11_sprite_t *sprites;

   if (!d3d11->overlays.vbo || d3d11->overlays.vbo_capacity < (int)num)
   {
      D3D11_BUFFER_DESC desc;
      Release(d3d11->overlays.vbo);
      free(d3d11->overlays.shadow);
      d3d11->overlays.vbo          = NULL;
      d3d11->overlays.vbo_capacity = 0;
      if (!(d3d11->overlays.shadow = (d3d11_sprite_t*)malloc(
                  num * sizeof(d3d11_sprite_t))))
         return false;
      desc.ByteWidth           = sizeof(d3d11_sprite_t) * num;
      desc.Usage               = D3D11_USAGE_DYNAMIC;
      desc.BindFlags           = D3D11_BIND_VERTEX_BUFFER;
      desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags           = 0;
      desc.StructureByteStride = 0;
      if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device,
                  &desc, NULL, &d3d11->overlays.vbo)))
         return false;
      d3d11->overlays.vbo_capacity = num;
   }

   sprites = d3d11->overlays.shadow;
   for (i = 0; i < num; i++)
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
   d3d11->overlays.dirty = true;
   return true;
}

static void d3d11_overlay_vertex_rotate(
      void* data, unsigned index,
      float x, float y, float w, float h, float radians)
{
   d3d11_sprite_t* sprite = d3d11_overlay_sprite((d3d11_video_t*)data, index);

   if (!sprite)
      return;

   sprite->params.rotation = radians;
   sprite->pos.x = x;
   sprite->pos.y = y;
   sprite->pos.w = w;
   sprite->pos.h = h;
}

static void d3d11_overlay_vertex_geom(void *data, unsigned index,
      float x, float y, float w, float h)
{
   d3d11_overlay_vertex_rotate(data, index, x, y, w, h, 0.0f);
}

static void d3d11_overlay_tex_geom(
      void* data, unsigned index,
      float u, float v, float w, float h)
{
   d3d11_sprite_t* sprite = d3d11_overlay_sprite((d3d11_video_t*)data, index);

   if (!sprite)
      return;

   sprite->coords.u = u;
   sprite->coords.v = v;
   sprite->coords.w = w;
   sprite->coords.h = h;
}

static void d3d11_overlay_set_tint(void* data, unsigned index, uint32_t rgb)
{
   d3d11_sprite_t* sprite = d3d11_overlay_sprite((d3d11_video_t*)data, index);
   if (!sprite)
      return;
   sprite->colors[0] = DXGI_COLOR_RGBA(rgb >> 16, (rgb >> 8) & 255, rgb & 255,
         sprite->colors[0] >> 24);
   sprite->colors[1] = sprite->colors[2] = sprite->colors[3] = sprite->colors[0];
}

static void d3d11_overlay_set_alpha(void* data, unsigned index, float mod)
{
   d3d11_sprite_t* sprite = d3d11_overlay_sprite((d3d11_video_t*)data, index);

   if (!sprite)
      return;

   sprite->colors[0] = (sprite->colors[0] & 0xffffffu) | ((uint32_t)VIDEO_ALPHA_BYTE(mod) << 24);
   sprite->colors[1] = sprite->colors[0];
   sprite->colors[2] = sprite->colors[0];
   sprite->colors[3] = sprite->colors[0];
}

static bool d3d11_overlay_load(void* data, const void* image_data, unsigned num_images)
{
   unsigned                    i;
   d3d11_video_t*              d3d11  = (d3d11_video_t*)data;
   const struct texture_image* images = (const struct texture_image*)image_data;

   if (!d3d11)
      return false;

   d3d11_free_overlay_page(d3d11);
   if (!num_images)
      return true;
   d3d11->overlays.textures = (d3d11_texture_t*)calloc(
         num_images, sizeof(d3d11_texture_t));
   if (!d3d11->overlays.textures)
      return false;
   d3d11->overlays.count    = num_images;

   /* No sprites, no page: not a count the draw and the setters would
    * take at its word against a buffer that is not there. */
   if (!d3d11_overlay_sprites_begin(d3d11, num_images))
   {
      d3d11_free_overlay_page(d3d11);
      return false;
   }

   for (i = 0; i < num_images; i++)
   {
      d3d11->overlays.textures[i].desc.Width  = images[i].width;
      d3d11->overlays.textures[i].desc.Height = images[i].height;
      d3d11->overlays.textures[i].desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;

      d3d11_release_texture(&d3d11->overlays.textures[i]);
      d3d11_init_texture(d3d11->device, &d3d11->overlays.textures[i]);

      if (d3d11->overlays.textures[i].staging)
         d3d11_update_texture(
               d3d11->context, images[i].width,
               images[i].height, 0, DXGI_FORMAT_B8G8R8A8_UNORM,
               images[i].pixels, &d3d11->overlays.textures[i]);
   }

   return true;
}

/* A page of the pack's textures: copies of d3d11_gfx_load_texture's
 * d3d11_texture_t per image to draw from, the sprite buffer reused
 * and reset, and nothing uploaded, created or released. */
static bool d3d11_overlay_load_textures(void* data,
      const uintptr_t* textures, unsigned num_textures)
{
   unsigned                    i;
   d3d11_video_t*              d3d11  = (d3d11_video_t*)data;

   if (!d3d11)
      return false;

   d3d11_free_overlay_page(d3d11);
   if (!num_textures)
      return true;
   d3d11->overlays.textures = (d3d11_texture_t*)calloc(
         num_textures, sizeof(d3d11_texture_t));
   if (!d3d11->overlays.textures)
      return false;
   d3d11->overlays.count    = num_textures;
   d3d11->overlays.borrowed = true;

   if (!d3d11_overlay_sprites_begin(d3d11, num_textures))
   {
      d3d11_free_overlay_page(d3d11);
      return false;
   }
   for (i = 0; i < num_textures; i++)
      d3d11->overlays.textures[i] = *(const d3d11_texture_t*)textures[i];

   return true;
}

static void d3d11_overlay_enable(void* data, bool state)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   if (!d3d11)
      return;

   if (state)
      d3d11->flags |=  D3D11_ST_FLAG_OVERLAYS_ENABLE;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_OVERLAYS_ENABLE;
   win32_show_cursor(d3d11, state);
}

static void d3d11_overlay_full_screen(void* data, bool enable)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   if (!d3d11)
      return;

   if (enable)
      d3d11->flags |=  D3D11_ST_FLAG_OVERLAYS_FULLSCREEN;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_OVERLAYS_FULLSCREEN;
}

static void d3d11_get_overlay_interface(
      void* data, const video_overlay_interface_t** iface)
{
   static const video_overlay_interface_t overlay_interface = {
      d3d11_overlay_enable,      d3d11_overlay_load,        d3d11_overlay_load_textures,
      d3d11_overlay_tex_geom,    d3d11_overlay_vertex_geom, d3d11_overlay_full_screen,
      d3d11_overlay_set_alpha, NULL, d3d11_overlay_vertex_rotate,
      d3d11_overlay_set_tint,
   };

   *iface = &overlay_interface;
}

/* The overlay in @vp: the window's, fullscreen or across a touch
 * screen's own window, else the frame's */
static void d3d11_render_overlay(d3d11_video_t *d3d11,
      const D3D11_VIEWPORT *vp)
{
   int i;

   /* What the setters changed since the last frame, in one map. A
    * discard hands this frame a buffer of its own, so the last frame's
    * draw keeps what it read. */
   if (d3d11->overlays.dirty && d3d11->overlays.count > 0)
   {
      D3D11_MAPPED_SUBRESOURCE mapped_vbo;
      if (SUCCEEDED(d3d11->context->lpVtbl->Map(d3d11->context,
                  (D3D11Resource)d3d11->overlays.vbo, 0,
                  D3D11_MAP_WRITE_DISCARD, 0, &mapped_vbo)))
      {
         memcpy(mapped_vbo.pData, d3d11->overlays.shadow,
               d3d11->overlays.count * sizeof(d3d11_sprite_t));
         d3d11->context->lpVtbl->Unmap(d3d11->context,
               (D3D11Resource)d3d11->overlays.vbo, 0);
         d3d11->overlays.dirty = false;
      }
   }

   d3d11->context->lpVtbl->RSSetViewports(d3d11->context, 1, vp);

   d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_enable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);
   {
      UINT stride = sizeof(d3d11_sprite_t);
      UINT offset = 0;
      d3d11->context->lpVtbl->IASetVertexBuffers(
            d3d11->context, 0, 1, &d3d11->overlays.vbo, &stride, &offset);
   }
   d3d11->context->lpVtbl->PSSetSamplers(
         d3d11->context, 0, 1,
         &d3d11->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);

   for (i = 0; i < d3d11->overlays.count; i++)
   {
      d3d11->context->lpVtbl->PSSetShaderResources(
            d3d11->context, 0, 1,
            &d3d11->overlays.textures[i].view);
      d3d11->context->lpVtbl->Draw(d3d11->context, 1, i);
   }
}
#endif

#ifdef HAVE_DXGI_HDR
/* Settings update CPU state only. Compare the variable fields after the
 * draw has selected its game or UI encoding. The projection is fixed. */
static void d3d11_hdr_ubo_update(d3d11_video_t *d3d11)
{
   D3D11_MAPPED_SUBRESOURCE mapped_ubo;

   const uint8_t *values = (const uint8_t*)&d3d11->hdr.ubo_values
         + offsetof(dxgi_hdr_uniform_t, source_size);
   if (!d3d11->hdr.ubo || !d3d11->context)
      return;
   if (d3d11->hdr.uploaded_valid &&
         !memcmp(d3d11->hdr.uploaded, values, sizeof(d3d11->hdr.uploaded)))
      return;
   if (FAILED(d3d11->context->lpVtbl->Map(
         d3d11->context, (D3D11Resource)d3d11->hdr.ubo, 0,
         D3D11_MAP_WRITE_DISCARD, 0, &mapped_ubo)))
      return;
   *(dxgi_hdr_uniform_t*)mapped_ubo.pData = d3d11->hdr.ubo_values;
   d3d11->context->lpVtbl->Unmap(d3d11->context, (D3D11Resource)d3d11->hdr.ubo, 0);
   memcpy(d3d11->hdr.uploaded, values, sizeof(d3d11->hdr.uploaded));
   d3d11->hdr.uploaded_valid = true;
}

static void d3d11_set_hdr_menu_nits(void *data, float menu_nits)
{
   d3d11_video_t* d3d11                   = (d3d11_video_t*)data;

   d3d11->hdr.menu_nits        = menu_nits;
}

static void d3d11_set_hdr_paper_white_nits(void* data, float paper_white_nits)
{
   d3d11_video_t      *d3d11              = (d3d11_video_t*)data;

   d3d11->hdr.ubo_values.paper_white_nits = paper_white_nits;

   if(d3d11->chain.shader_preset)
   {
      size_t i;
      for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
         d3d11->chain.pass[i].paper_white_nits  = paper_white_nits;
   }
}

static void d3d11_set_hdr_expand_gamut(void* data, unsigned expand_gamut)
{
   d3d11_video_t* d3d11                   = (d3d11_video_t*)data;

   d3d11->hdr.ubo_values.expand_gamut     = expand_gamut;

   if(d3d11->chain.shader_preset)
   {
      size_t i;
      for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
         d3d11->chain.pass[i].expand_gamut     = expand_gamut;
   }
}

static void d3d11_set_hdr_scanlines(void* data, bool scanlines)
{
   d3d11_video_t* d3d11                   = (d3d11_video_t*)data;

   d3d11->hdr.ubo_values.scanlines     = scanlines ? 1.0f : 0.0f;

   if(d3d11->chain.shader_preset)
   {
      size_t i;
      for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
         d3d11->chain.pass[i].scanlines     = scanlines ? 1.0f : 0.0f;
   }
}

static void d3d11_set_hdr_subpixel_layout(void* data, unsigned subpixel_layout)
{
   d3d11_video_t* d3d11                   = (d3d11_video_t*)data;

   d3d11->hdr.ubo_values.subpixel_layout  = subpixel_layout;

   if(d3d11->chain.shader_preset)
   {
      size_t i;
      for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
         d3d11->chain.pass[i].subpixel_layout     = subpixel_layout;
   }
}

/* Only the slang passes set these. */
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
static void d3d11_set_hdr_inverse_tonemap(d3d11_video_t* d3d11, bool inverse_tonemap)
{

   d3d11->hdr.ubo_values.inverse_tonemap  = inverse_tonemap ? 1.0f : 0.0f;

   if(d3d11->chain.shader_preset)
   {
      size_t i;
      for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
         d3d11->chain.pass[i].inverse_tonemap     = inverse_tonemap ? 1.0f : 0.0f;
   }
}

static void d3d11_set_hdr10(d3d11_video_t* d3d11, bool hdr10)
{
   d3d11->hdr.ubo_values.hdr10  = hdr10 ? 1.0f : 0.0f;

   if(d3d11->chain.shader_preset)
   {
      size_t i;
      for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
         d3d11->chain.pass[i].hdr10     = hdr10 ? 1.0f : 0.0f;
   }
}

static void d3d11_hdr_apply_preset(d3d11_video_t *d3d11)
{
   settings_t *settings         = config_get_ptr();
   unsigned menu_hdr_mode       = d3d11->hdr_mode_latched;
   enum glslang_format last_fmt =
      (d3d11->chain.shader_preset && d3d11->chain.shader_preset->passes)
      ? d3d11->chain.pass[d3d11->chain.shader_preset->passes - 1].semantics.format
      : SLANG_FORMAT_UNKNOWN;
   float inv, h10;
   unsigned hm;

   d3d11_hdr_content_ubo(d3d11, true, menu_hdr_mode, &inv, &h10, &hm);
   d3d11->hdr.ubo_values.hdr_mode = hm;
   d3d11_set_hdr_inverse_tonemap(d3d11, inv > 0.0f);
   d3d11_set_hdr10(d3d11, h10 > 0.0f);

   if (menu_hdr_mode == 2) /* scRGB */
   {
      if (hm == 2 && last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM)
      {
         d3d11_set_hdr_scanlines(d3d11, false);
         settings->bools.video_hdr_scanlines = false;
      }
      d3d11->flags |= D3D11_ST_FLAG_RESIZE_CHAIN;
   }
   else /* HDR10 */
   {
      if (inv == 0.0f && h10 == 0.0f)
         d3d11->flags |= D3D11_ST_FLAG_RESIZE_CHAIN;
      else if (last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM)
      {
         d3d11_set_hdr_scanlines(d3d11, false);
         settings->bools.video_hdr_scanlines = false;
         d3d11->flags |= D3D11_ST_FLAG_RESIZE_CHAIN;
      }
   }
}
#endif
#endif

static void d3d11_set_filtering(void* data, unsigned index,
      bool smooth, bool ctx_scaling)
{
   int i;
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   d3d11->chain.frame_rect.rebuild |= d3d11->chain.frame_rect.smooth != smooth;
   d3d11->chain.frame_rect.smooth   = smooth;

   if (smooth)
   {
      for (i = 0; i < RARCH_WRAP_MAX; i++)
         d3d11->samplers[RARCH_FILTER_UNSPEC][i] = d3d11->samplers[RARCH_FILTER_LINEAR][i];
   }
   else
   {
      for (i = 0; i < RARCH_WRAP_MAX; i++)
         d3d11->samplers[RARCH_FILTER_UNSPEC][i] = d3d11->samplers[RARCH_FILTER_NEAREST][i];
   }
}

static void d3d11_gfx_set_rotation(void* data, unsigned rotation)
{
   float radians, cosine, sine;
   D3D11_MAPPED_SUBRESOURCE mapped_ubo;
   d3d11_video_t*  d3d11   = (d3d11_video_t*)data;

   if (!d3d11 || (d3d11->frame.rotation_valid && d3d11->frame.rotation == rotation))
      return;

   radians                 = rotation * (M_PI / 2.0f);
   cosine                  = cosf(radians);
   sine                    = sinf(radians);
   video_mvp_affine(d3d11->mvp.data, d3d11->ubo_values.mvp.data,
         cosine, -sine, sine, cosine, 0, 0, 0);

   /* Retry after a failed upload, even if the caller switches back. */
   d3d11->frame.rotation_valid = false;
   if (SUCCEEDED(d3d11->context->lpVtbl->Map(
            d3d11->context, (D3D11Resource)d3d11->frame.ubo, 0,
            D3D11_MAP_WRITE_DISCARD, 0, &mapped_ubo)))
   {
      *(math_matrix_4x4*)mapped_ubo.pData = d3d11->mvp;
      d3d11->context->lpVtbl->Unmap(d3d11->context, (D3D11Resource)d3d11->frame.ubo, 0);
      d3d11->frame.rotation       = rotation;
      d3d11->frame.rotation_valid = true;
   }
}

static void d3d11_update_viewport(d3d11_video_t *d3d11, bool force_full)
{
   video_driver_update_viewport(&d3d11->vp, force_full,
         (d3d11->flags & D3D11_ST_FLAG_KEEP_ASPECT) ? true : false, true);

   d3d11->frame.viewport.TopLeftX = VIDEO_POS_X(d3d11->vp.pos);
   d3d11->frame.viewport.TopLeftY = VIDEO_POS_Y(d3d11->vp.pos);
   d3d11->frame.viewport.Width    = VIDEO_SCALE_W(d3d11->vp.dims);
   d3d11->frame.viewport.Height   = VIDEO_SCALE_H(d3d11->vp.dims);
   d3d11->frame.viewport.MinDepth = 0.0f;
   d3d11->frame.viewport.MaxDepth = 1.0f;

   if (d3d11->chain.shader_preset
         && (  d3d11->chain.output_size.x != VIDEO_SCALE_W(d3d11->vp.dims)
            || d3d11->chain.output_size.y != VIDEO_SCALE_H(d3d11->vp.dims)))
      d3d11->flags           |= D3D11_ST_FLAG_RESIZE_RTS;

   d3d11->chain.output_size.x = VIDEO_SCALE_W(d3d11->vp.dims);
   d3d11->chain.output_size.y = VIDEO_SCALE_H(d3d11->vp.dims);
   d3d11->chain.output_size.z = 1.0f / VIDEO_SCALE_W(d3d11->vp.dims);
   d3d11->chain.output_size.w = 1.0f / VIDEO_SCALE_H(d3d11->vp.dims);

   d3d11->flags              &= ~D3D11_ST_FLAG_RESIZE_VIEWPORT;
}

static void d3d11_semantics_free(pass_semantics_t *sem)
{
   unsigned i;
   free(sem->textures);
   for (i = 0; i < SLANG_CBUFFER_MAX; i++) free(sem->cbuffers[i].uniforms);
   memset(sem, 0, sizeof(*sem));
}
/* @c's history frames, and whether pass @i reads its feedback: a lent
 * preset's are in @c's lent state */
static int d3d11_chain_history(const d3d11_chain_t *c)
{
   return c->lent ? c->lent->history_size : c->shader_preset->history_size;
}

static bool d3d11_chain_feedback(const d3d11_chain_t *c, unsigned i)
{
   return c->lent ? c->lent->feedback[i]
      : c->shader_preset->pass[i].feedback;
}

/* What @c holds let go, but for history[0], which the frame is
 * uploaded into without a chain; @c's preset too unless it is @shared
 * (another chain's, which a view's chain reads). */
static void d3d11_chain_free(d3d11_chain_t *c, bool shared)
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
      d3d11_release_shader(&c->pass[i].shader);
      d3d11_release_shader(&c->pass[i].viewer_shader);
      d3d11_semantics_free(&c->pass[i].viewer_semantics);
      d3d11_pass_release_rt(&c->pass[i]);
      d3d11_release_texture(&c->pass[i].feedback);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         free(c->pass[i].semantics.cbuffers[j].uniforms);
         Release(c->pass[i].buffers[j]);
      }
   }
   memset(c->pass, 0, sizeof(c->pass));

   for (i = 1; (int)i <= d3d11_chain_history(c); i++)
      d3d11_release_texture(&c->history[i]);
   memset(&c->history[1], 0,
         sizeof(c->history[1]) * d3d11_chain_history(c));

   for (i = 0; i < c->shader_preset->luts; i++)
      d3d11_release_texture(&c->luts[i]);
   memset(c->luts, 0, sizeof(c->luts));

   if (!shared)
      free(c->shader_preset);
   c->shader_preset = NULL;
}

/* Own or image chain @c let go by a holder: freed with the last, then a
 * clone's template let go too */
static void d3d11_own_unref(d3d11_chain_t *c)
{
   d3d11_chain_t *tpl;
   if (!c || --c->refs)
      return;
   tpl = c->tpl;
   d3d11_chain_free(c, true);
   d3d11_release_texture(&c->history[0]);
   /* a template; a clone of the main chain has no lent state */
   if (!tpl)
      slang_lent_free(c->lent);
   free(c);
   d3d11_own_unref(tpl);
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* A template for lent preset @preset's passes, which only reads it,
 * held once */
static d3d11_chain_t *d3d11_own_template(const struct video_shader *preset)
{
   d3d11_chain_t *c = (d3d11_chain_t*)calloc(1, sizeof(*c));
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

static void d3d11_views_free_chains(d3d11_video_t *d3d11, unsigned first);

/* @c's passes reading sensors, counted as readers in *@counted */
static void d3d11_sensor_readers_sync(const d3d11_chain_t *c,
      unsigned *counted)
{
   unsigned i, n = 0;
   if (c->shader_preset)
      for (i = 0; i < c->shader_preset->passes; i++)
         if (c->pass[i].semantics.reads_sensors)
            n++;
   input_driver_shader_sensors_sync(counted, n);
}

/* Image screens' chains copied from the main chain: they go with its
 * passes and are made again */
static void d3d11_views_images_free(d3d11_video_t *d3d11)
{
   unsigned i;
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (d3d11->views.chains.image[i] && !d3d11->views.chains.image_gen[i])
      {
         d3d11_own_unref((d3d11_chain_t*)d3d11->views.chains.image[i]);
         d3d11->views.chains.image[i] = NULL;
      }
   d3d11->views.own.image_failed = 0;
}

/* The media viewer's chain, which its next draw makes again */
static void d3d11_media_chain_free(d3d11_video_t *d3d11)
{
   if (d3d11->media_shader_chain)
   {
      d3d11_chain_free(d3d11->media_shader_chain, true);
      d3d11_release_texture(&d3d11->media_shader_chain->history[0]);
      free(d3d11->media_shader_chain);
      d3d11->media_shader_chain = NULL;
   }
   d3d11->media_shader_attempted = false;
}

static void d3d11_free_shader_preset(d3d11_video_t* d3d11)
{
   /* The views' chains read its preset */
   d3d11_views_free_chains(d3d11, 0);
   d3d11_views_images_free(d3d11);
   d3d11_media_chain_free(d3d11);
   slang_lent_free(d3d11->viewer_lent);
   d3d11->viewer_lent   = NULL;
   d3d11->viewer_wanted = false;
   d3d11->viewer_tried  = false;
   d3d11->views.chains.preset_failed = false;
   d3d11_chain_free(&d3d11->chain, false);
   d3d11->flags &= ~(D3D11_ST_FLAG_INIT_HISTORY | D3D11_ST_FLAG_RESIZE_RTS);
   d3d11_sensor_readers_sync(&d3d11->chain, &d3d11->sensor_readers);
}

/* ---- Deferred (per-frame) shader loading for D3D11 ---- */

typedef struct d3d11_deferred_pass
{
   d3d11_shader_t    shader;
   d3d11_shader_t    viewer_shader;
   pass_semantics_t  viewer_semantics;
   char *viewer_vs_src, *viewer_ps_src;
   bool viewer;   /* viewer_only: it reads the frame */
   pass_semantics_t  semantics;
   D3D11Buffer       buffers[SLANG_CBUFFER_MAX];
   /* The pass's HLSL and the name it is compiled under, handed from the
    * step to the build, which frees them */
   char             *vs_src;
   char             *ps_src;
   char             *path;
} d3d11_deferred_pass_t;

/* A pass is built - its stages compiled, its objects made - on the
 * task threads, several at once, after the step that processed it.
 * The load and each build hold a reference to the state; the builds a
 * load still waits on are counted in building. */
typedef struct d3d11_deferred_state
{
   retro_atomic_int_t        refs;
   retro_atomic_int_t        building;
   retro_atomic_int_t        failed;   /* a build failed: the load ends */
   struct video_shader      *shader_preset;
   d3d11_deferred_pass_t     passes[GFX_MAX_SHADERS];
   struct slang_text_target  text;     /* what the steps want of a pass */
   unsigned                  shader_model;
   enum d3d11_feature_level_hint feat_level_hint;
   /* read at begin: the step's thread reads no driver state */
   bool                      frame_rect;
   bool                      frame_smooth;
   bool                      viewer_colour;
   /* d3d11_viewer_load_begin(): shader_preset is the chain's, only read,
    * with what a pass would write to it in viewer_lent */
   slang_lent_t              *viewer_lent;
   bool                      viewer_only;
   bool                      viewer_now; /* waited for: no tasks */
   /* A screen's load: the template its passes go into, its lent preset
    * read through shader_preset, and the LUTs they read, made on
    * the task thread for the finalize to install */
   d3d11_chain_t            *tpl;
   d3d11_texture_t           luts[GFX_MAX_TEXTURES];
   d3d_pass_codes_t          codes;    /* what the builds compiled */
} d3d11_deferred_state_t;

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Feature Level 11.0 and up should all support Shader Model 5.0 */
static unsigned d3d11_shader_model(d3d11_video_t *d3d11,
      enum d3d11_feature_level_hint *hint)
{
   switch (d3d11->supportedFeatureLevel)
   {
      case D3D_FEATURE_LEVEL_11_0:
         *hint = D3D11_FEATURE_LEVEL_HINT_11_0;
         return 50;
      case D3D_FEATURE_LEVEL_11_1:
         *hint = D3D11_FEATURE_LEVEL_HINT_11_1;
         return 50;
      case D3D_FEATURE_LEVEL_12_0:
         *hint = D3D11_FEATURE_LEVEL_HINT_12_0;
         return 50;
      case D3D_FEATURE_LEVEL_12_1:
         *hint = D3D11_FEATURE_LEVEL_HINT_12_1;
         return 50;
      default:
         break;
   }
   *hint = D3D11_FEATURE_LEVEL_HINT_DONTCARE;
   return 40;
}
#endif

static unsigned d3d11_hdr_output_mode(const d3d11_video_t *video)
{
#ifdef HAVE_DXGI_HDR
   if (video->flags & D3D11_ST_FLAG_HDR_ENABLE)
      return video->chain_bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16 ? 2 :
         (video->chain_bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_10 ? 1 : 0);
#else
   (void)video;
#endif
   return 0;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
static bool d3d11_load_luts(d3d11_video_t *d3d11);
#endif

#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
/* A load for the preset on screen: its passes' variants for HDR pictures,
 * which one was drawn without. False if there are none to build. */
static bool d3d11_viewer_load_begin(d3d11_video_t *d3d11,
      shader_load_deferred_t *deferred)
{
   unsigned i;
   d3d11_deferred_state_t *ds;
   bool wanted        = d3d11->viewer_wanted;
   d3d11->viewer_wanted = false;
   if (     !wanted || d3d11->viewer_tried || !d3d11->chain.shader_preset
         || !(d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE))
      return false;
   if (!(ds = (d3d11_deferred_state_t*)calloc(1, sizeof(*ds))))
      return false;
   if (!(ds->viewer_lent = (slang_lent_t*)calloc(1, sizeof(*ds->viewer_lent))))
   {
      free(ds);
      return false;
   }
   retro_atomic_int_init(&ds->refs, 1);
   retro_atomic_int_init(&ds->building, 0);
   retro_atomic_int_init(&ds->failed, 0);
   d3d_pass_codes_init(&ds->codes);
   ds->viewer_only           = true;
   /* the chain's, which stays while a load is under way */
   ds->shader_preset         = d3d11->chain.shader_preset;
   ds->shader_model          = d3d11_shader_model(d3d11, &ds->feat_level_hint);
   for (i = 0; i < ds->shader_preset->passes; i++)
      ds->passes[i].viewer   = d3d11->chain.pass[i].semantics.reads_frame;
   deferred->total_passes    = ds->shader_preset->passes;
   deferred->step_any_thread = d3d_compiler_load();
   deferred->driver_data     = ds;
   return true;
}

/* Those built are the chain's, and the viewer's next chain has them */
static void d3d11_viewer_install(d3d11_video_t *d3d11,
      d3d11_deferred_state_t *ds)
{
   unsigned i;
   d3d11_media_chain_free(d3d11);
   for (i = 0; i < ds->shader_preset->passes; i++)
   {
      d3d11_pass_t *pass         = &d3d11->chain.pass[i];
      d3d11_deferred_pass_t *from = &ds->passes[i];
      if (!from->viewer_shader.ps || pass->viewer_shader.ps)
         continue;
      pass->viewer_shader       = from->viewer_shader;
      memset(&from->viewer_shader, 0, sizeof(from->viewer_shader));
      pass->viewer_semantics    = from->viewer_semantics;
      memset(&from->viewer_semantics, 0, sizeof(from->viewer_semantics));
   }
   slang_lent_free(d3d11->viewer_lent);
   d3d11->viewer_lent  = ds->viewer_lent;
   ds->viewer_lent     = NULL;
   d3d11->viewer_tried = true;
}
#endif

static bool d3d11_shader_load_begin(void *data,
      shader_load_deferred_t *deferred)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   d3d11_deferred_state_t *ds;

   if (!d3d11)
      return false;

   if (deferred->type != RARCH_SHADER_SLANG)
      return false;

   if (deferred->views)
#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
      return d3d11_viewer_load_begin(d3d11, deferred);
#else
      return false;
#endif

   ds = (d3d11_deferred_state_t*)calloc(1, sizeof(*ds));
   if (!ds)
      return false;
   retro_atomic_int_init(&ds->refs, 1);
   retro_atomic_int_init(&ds->building, 0);
   retro_atomic_int_init(&ds->failed, 0);

   /* A screen's preset was parsed by the frontend */
   if (deferred->lent)
   {
      if (     !(ds->tpl = d3d11_own_template(deferred->lent))
            || !video_shader_check_hdr_output(deferred->lent,
               d3d11_hdr_output_mode(d3d11)))
      {
         d3d11_own_unref(ds->tpl);
         free(ds);
         return false;
      }
      ds->shader_preset = ds->tpl->shader_preset;
   }
   else
   {
      ds->shader_preset = video_shader_deferred_preset(deferred);
      if (     !ds->shader_preset
            || !video_shader_check_hdr_output(ds->shader_preset, d3d11_hdr_output_mode(d3d11)))
      {
         free(ds->shader_preset);
         free(ds);
         return false;
      }
   }

   ds->shader_model = d3d11_shader_model(d3d11, &ds->feat_level_hint);

   deferred->total_passes = ds->shader_preset->passes;

   RARCH_LOG("[D3D11] Deferred: prepared %u passes for \"%s\".\n",
         deferred->total_passes, deferred->preset_path);

   /* A pass is D3DCompile and the device's object creation, both
    * free-threaded; the context is used in the finalizing step only.
    * So the passes may be built on the task thread, and their builds
    * several at once, with the compiler loaded here first. */
   deferred->step_any_thread = d3d_compiler_load();
   ds->text.hlsl             = true;
   ds->text.version          = ds->shader_model;
   deferred->text            = &ds->text;
   deferred->preset          = ds->shader_preset;
   ds->frame_rect            = (d3d11->flags & D3D11_ST_FLAG_HW_IFACE_ENABLE) != 0;
   /* A template's clones sample by their views' Filters: a nearest one
    * reads the frame rewritten for smooth too, but under border wrap
    * fades its outer half texel */
   ds->frame_smooth          = ds->tpl || d3d11->chain.frame_rect.smooth;
   if (ds->tpl)
      ds->tpl->frame_rect.smooth = ds->frame_smooth;
#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
   /* no viewer for a screen's own chain */
   ds->viewer_colour = !ds->tpl && d3d11->viewer_used
      && (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE) != 0;
#endif
   d3d_pass_codes_init(&ds->codes);
   deferred->driver_data     = ds;
   return true;
#else
   return false;
#endif
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* False, and nothing in @sem, if the pass can't: the viewer draws with the
 * pass's own then, as where a stage does not compile. */
static bool d3d11_process_viewer(struct video_shader *preset,
      slang_lent_t *lent, unsigned i,
      unsigned model, semantics_map_t *map, float *rows, pass_semantics_t *sem)
{
   map->viewer_colour = true;
   map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR0] = rows;
   map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR1] = rows + 4;
   map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR2] = rows + 8;
   if (lent ? slang_process_lent(preset, lent, i, RARCH_SHADER_HLSL, model,
            map, sem)
         : slang_process(preset, i, RARCH_SHADER_HLSL, model, map, sem))
      return true;
   RARCH_WARN("[D3D11] Pass %u can't convert a viewer's HDR picture.\n", i);
   d3d11_semantics_free(sem);
   return false;
}

/* A pass's two stages in @out, compiled or taken from @codes, and the
 * layout of what it draws unless @out has one; without @vs its vertex
 * stage is left alone. On any thread. */
static bool d3d11_pass_stages(D3D11Device device, d3d_pass_codes_t *codes,
      const char *vs, const char *ps, const char *path,
      d3d11_shader_t *out, enum d3d11_feature_level_hint hint)
{
   static const D3D11_INPUT_ELEMENT_DESC desc[] = {
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d11_vertex_t, position),
         D3D11_INPUT_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d11_vertex_t, texcoord),
         D3D11_INPUT_PER_VERTEX_DATA, 0 },
   };
   bool sm5              = hint != D3D11_FEATURE_LEVEL_HINT_DONTCARE;
   const char *vs_target = sm5 ? "vs_5_0" : "vs_4_0";
   const char *ps_target = sm5 ? "ps_5_0" : "ps_4_0";
   d3d_pass_code_t code;

   if (vs && d3d_pass_code_get(codes, vs, path, vs_target, &code))
   {
      device->lpVtbl->CreateVertexShader(device, code.data, code.len,
            NULL, &out->vs);
      if (!out->layout)
         device->lpVtbl->CreateInputLayout(device, desc, countof(desc),
               code.data, code.len, &out->layout);
   }
   if (d3d_pass_code_get(codes, ps, path, ps_target, &code))
      device->lpVtbl->CreatePixelShader(device, code.data, code.len,
            NULL, &out->ps);
   return out->vs && out->ps && out->layout;
}

/* The stages of a pass that reads the frame, for a viewer's; a vertex
 * stage no different from the pass's own, @same_vs, is that one. None are
 * left if one fails: the viewer draws with the pass's own, and an HDR
 * picture without the preset (d3d11_viewer_built()). */
static void d3d11_compile_viewer(D3D11Device device,
      d3d_pass_codes_t *codes, const char *vs,
      const char *ps, const char *path, d3d11_shader_t *out,
      d3d11_shader_t *original, bool same_vs,
      enum d3d11_feature_level_hint hint)
{
   if (same_vs && original->vs)
   {
      out->vs = original->vs;
      out->vs->lpVtbl->AddRef(out->vs);
   }
   out->layout = original->layout;
   if (out->layout)
      out->layout->lpVtbl->AddRef(out->layout);
   if (!d3d11_pass_stages(device, codes, out->vs ? NULL : vs, ps, path,
         out, hint))
   {
      d3d11_release_shader(out);
      memset(out, 0, sizeof(*out));
   }
}

/* The last holder frees what the passes made: the load's, or a build
 * still running when the load ended. */
static void d3d11_deferred_state_unref(d3d11_deferred_state_t *ds)
{
   unsigned i;

   if (retro_atomic_fetch_add_int(&ds->refs, -1) != 1)
      return;

   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      unsigned j;
      d3d11_release_shader(&ds->passes[i].shader);
      d3d11_release_shader(&ds->passes[i].viewer_shader);
      d3d11_semantics_free(&ds->passes[i].viewer_semantics);
      free(ds->passes[i].viewer_vs_src);
      free(ds->passes[i].viewer_ps_src);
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

/* The load lets go: the preset now, the passes with the last build. */
static void d3d11_deferred_state_free(d3d11_deferred_state_t *ds)
{
   unsigned i;

   if (!ds)
      return;

   /* to the builds not begun: there is no load to build for */
   retro_atomic_store_release_int(&ds->failed, 1);
   d3d_pass_codes_drop(&ds->codes);

   if (ds->viewer_only)
      ds->shader_preset = NULL;
   slang_lent_free(ds->viewer_lent);
   ds->viewer_lent      = NULL;
   if (ds->tpl)
   {
      d3d11_own_unref(ds->tpl);
      ds->tpl           = NULL;
      ds->shader_preset = NULL;
   }
   for (i = 0; i < GFX_MAX_TEXTURES; i++)
      d3d11_release_texture(&ds->luts[i]);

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

   d3d11_deferred_state_unref(ds);
}

/* Pass @i's stages compiled and its objects made, on whichever thread:
 * everything it reads was written before the handoff and nothing else
 * writes it until building drops. */
static void d3d11_deferred_build_pass(D3D11Device device,
      d3d11_deferred_state_t *ds, unsigned i)
{
   d3d11_deferred_pass_t *p = &ds->passes[i];
   unsigned j;

   if (p->ps_src)
      d3d11_pass_stages(device, &ds->codes, p->vs_src, p->ps_src, p->path,
            &p->shader, ds->feat_level_hint);

   if (p->viewer_vs_src)
      d3d11_compile_viewer(device, &ds->codes,
            p->viewer_vs_src, p->viewer_ps_src, p->path,
            &p->viewer_shader, &p->shader,
            p->vs_src && !strcmp(p->viewer_vs_src, p->vs_src),
            ds->feat_level_hint);
   free(p->viewer_vs_src);
   free(p->viewer_ps_src);
   p->viewer_vs_src = p->viewer_ps_src = NULL;
   free(p->vs_src);
   free(p->ps_src);
   free(p->path);
   p->vs_src = NULL;
   p->ps_src = NULL;
   p->path   = NULL;

   /* the pass is the chain's already */
   if (ds->viewer_only)
      return;

   if (!p->shader.vs || !p->shader.ps)
   {
      if (!retro_atomic_load_acquire_int(&ds->codes.dropped))
         RARCH_ERR("[D3D11] Deferred: failed to compile shader for pass %u.\n", i);
      retro_atomic_store_release_int(&ds->failed, 1);
      return;
   }

   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      D3D11_BUFFER_DESC buf_desc;
      buf_desc.ByteWidth           = p->semantics.cbuffers[j].size;
      buf_desc.Usage               = D3D11_USAGE_DYNAMIC;
      buf_desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
      buf_desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
      buf_desc.MiscFlags           = 0;
      buf_desc.StructureByteStride = 0;

      if (!buf_desc.ByteWidth)
         continue;

      if (FAILED(device->lpVtbl->CreateBuffer(device, &buf_desc, NULL, &p->buffers[j])))
      {
         retro_atomic_store_release_int(&ds->failed, 1);
         return;
      }
   }
}

struct d3d11_build_task
{
   D3D11Device             device;  /* one reference */
   d3d11_deferred_state_t *ds;      /* one reference */
   unsigned                pass;
};

static void d3d11_build_task_handler(retro_task_t *task)
{
   struct d3d11_build_task *b = (struct d3d11_build_task*)task->state;
   /* nor is one still queued as the program ends begun */
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      retro_atomic_store_release_int(&b->ds->failed, 1);
   /* a load that ended needs none of what is still queued */
   if (!retro_atomic_load_acquire_int(&b->ds->failed))
      d3d11_deferred_build_pass(b->device, b->ds, b->pass);
   /* publishes the pass to the step that waits on building */
   retro_atomic_fetch_add_int(&b->ds->building, -1);
   Release(b->device);
   d3d11_deferred_state_unref(b->ds);
   free(b);
   task->state = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Pass @i built beside the frame and the other passes when the task
 * queue runs on threads; here and now otherwise. */
static void d3d11_deferred_build(d3d11_video_t *d3d11,
      d3d11_deferred_state_t *ds, unsigned i)
{
   struct d3d11_build_task *b;
   retro_task_t *task;

   if (     task_queue_is_threaded() && !ds->viewer_now
         && (b = (struct d3d11_build_task*)malloc(sizeof(*b))))
   {
      if ((task = task_init()))
      {
         b->device = d3d11->device;
         b->ds     = ds;
         b->pass   = i;
         d3d11->device->lpVtbl->AddRef(d3d11->device);
         retro_atomic_fetch_add_int(&ds->refs, 1);
         retro_atomic_fetch_add_int(&ds->building, 1);
         task->handler = d3d11_build_task_handler;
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
         Release(d3d11->device);
         free(task);
      }
      free(b);
   }
   d3d11_deferred_build_pass(d3d11->device, ds, i);
}
#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* A hardware core's frame may lie in the corner of a larger texture:
 * the preset's passes are rewritten to read it there where they can,
 * through @c's frame_rect. */
static void d3d11_frame_rect_semantics(d3d11_chain_t *c,
      semantics_map_t *map, bool enabled, bool smooth)
{
   if (!enabled)
      return;
   map->uniforms[SLANG_SEMANTIC_ORIGINAL_RECT]   = c->frame_rect.values;
   map->uniforms[SLANG_SEMANTIC_ORIGINAL_CLAMP]  = c->frame_rect.values + 4;
   map->uniforms[SLANG_SEMANTIC_ORIGINAL_TEXELS] = c->frame_rect.values + 8;
   map->frame_smooth                             = smooth;
}
#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* The built passes of @ds into @c */
static void d3d11_deferred_install(d3d11_deferred_state_t *ds,
      d3d11_chain_t *c, unsigned passes)
{
   unsigned i;
   for (i = 0; i < passes; i++)
   {
      c->pass[i].viewer_shader = ds->passes[i].viewer_shader;
      memset(&ds->passes[i].viewer_shader, 0, sizeof(ds->passes[i].viewer_shader));
      c->pass[i].viewer_semantics = ds->passes[i].viewer_semantics;
      memset(&ds->passes[i].viewer_semantics, 0, sizeof(ds->passes[i].viewer_semantics));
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

/* @lut's file made into the texture @t, all but its smaller levels: on
 * any thread. False when the file can't be read; a texture the device
 * won't make is left without a view. */
static bool d3d11_lut_read(D3D11Device device, d3d11_texture_t *t,
      const struct video_shader_lut *lut)
{
   struct texture_image image;
   D3D11_SUBRESOURCE_DATA data[16];
   unsigned i;

   memset(&image, 0, sizeof(image));
   image.supports_rgba = true;
   if (!image_texture_load(&image, lut->path))
   {
      RARCH_ERR("[D3D11] Failed to load LUT: \"%s\".\n", lut->path);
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
   t->desc.Usage            = D3D11_USAGE_IMMUTABLE;
   t->desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
   if (lut->mipmap)
   {
      unsigned span       = image.width | image.height;
      t->desc.Usage       = D3D11_USAGE_DEFAULT;
      t->desc.BindFlags  |= D3D11_BIND_RENDER_TARGET;
      t->desc.MiscFlags   = D3D11_RESOURCE_MISC_GENERATE_MIPS;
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
      RARCH_ERR("[D3D11] Failed to create LUT texture (%ux%u).\n",
            image.width, image.height);
      t->handle = NULL;
   }
   else
   {
      D3D11_SHADER_RESOURCE_VIEW_DESC view_desc;
      view_desc.Format                    = t->desc.Format;
      view_desc.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
      view_desc.Texture2D.MostDetailedMip = 0;
      view_desc.Texture2D.MipLevels       = t->desc.MipLevels;
      device->lpVtbl->CreateShaderResourceView(device,
            (D3D11Resource)t->handle, &view_desc, &t->view);
      t->size_data.x = image.width;
      t->size_data.y = image.height;
      t->size_data.z = 1.0f / image.width;
      t->size_data.w = 1.0f / image.height;
   }
   image_texture_free(&image);
   return true;
}

/* @c's new LUTs' smaller levels */
static void d3d11_luts_mipmap(d3d11_video_t *d3d11, d3d11_chain_t *c)
{
   unsigned i;
   for (i = 0; i < c->shader_preset->luts; i++)
      if (c->luts[i].view && c->luts[i].desc.MipLevels > 1)
         d3d11->context->lpVtbl->GenerateMips(d3d11->context, c->luts[i].view);
}

/* The LUTs the passes made for @c read, made into @ds for its finalize to
 * install; false if one can't be read */
static bool d3d11_deferred_luts_read(D3D11Device device,
      d3d11_deferred_state_t *ds,
      const d3d11_chain_t *c)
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
      if (read[i] && !d3d11_lut_read(device, &ds->luts[i], &preset->lut[i]))
         return false;
   return true;
}

/* The LUTs @ds made, moved into @c's, on the video thread */
static void d3d11_deferred_luts_install(d3d11_video_t *d3d11,
      d3d11_deferred_state_t *ds, d3d11_chain_t *c)
{
   unsigned i;
   for (i = 0; i < c->shader_preset->luts; i++)
   {
      if (!ds->luts[i].handle)
         continue;
      c->luts[i] = ds->luts[i];
      memset(&ds->luts[i], 0, sizeof(ds->luts[i]));
   }
   d3d11_luts_mipmap(d3d11, c);
}

static void d3d11_own_finalize(d3d11_video_t *d3d11,
      shader_load_deferred_t *deferred, d3d11_deferred_state_t *ds);
#endif

static bool d3d11_shader_load_step(void *data,
      shader_load_deferred_t *deferred)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d11_video_t *d3d11          = (d3d11_video_t*)data;
   d3d11_deferred_state_t *ds    =
      (d3d11_deferred_state_t*)deferred->driver_data;
   unsigned pass                 = deferred->current_pass;
   d3d11_chain_t *c;

   if (!d3d11 || !ds)
   {
      deferred->state = SHADER_LOAD_FAILED;
      return false;
   }
   /* a screen's load builds into its template */
   c = ds->tpl ? ds->tpl : &d3d11->chain;

   /* A build that failed ends the load at the next step, as one that
    * failed in the step itself did; builds still running let go of the
    * state when they return. */
   if (     retro_atomic_load_acquire_int(&ds->failed)
         && deferred->state == SHADER_LOAD_COMPILING)
   {
      d3d11_deferred_state_free(ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   if (pass < deferred->total_passes)
   {
      d3d11_texture_t *source;
      unsigned i = pass;

      if (!ds->viewer_only)
         RARCH_LOG("[D3D11] Deferred: compiling pass %u/%u...\n",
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
                  ? &c->mvp_last_pass : &d3d11->identity,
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
#ifdef HAVE_DXGI_HDR
               &c->pass[i].hdr_mode,
               &c->pass[i].paper_white_nits,
               &c->pass[i].scanlines,
               &c->pass[i].subpixel_layout,
               &c->pass[i].expand_gamut,
               &c->pass[i].inverse_tonemap,
               &c->pass[i].hdr10
#endif
            }
         };

         semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_ALIAS] =
               semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_NITS];
#ifdef HAVE_DXGI_HDR
         semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS] =
               &c->pass[i].peak_nits;
         semantics_map.uniforms[SLANG_SEMANTIC_MAX_NITS_ALIAS] =
               semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS];
         semantics_map.uniforms[SLANG_SEMANTIC_ENABLE_HDR] =
               &c->pass[i].enable_hdr;
#endif
         semantics_map.uniforms[SLANG_SEMANTIC_SOURCE_HDR] =
               &c->pass[i].source_hdr;
         semantics_map.uniforms[SLANG_SEMANTIC_PASSTHROUGH] =
               &c->pass[i].passthrough;
         semantics_map.uniforms[SLANG_SEMANTIC_SWAP_COUNT] =
            &c->pass[i].swap_count;
         d3d11_frame_rect_semantics(c, &semantics_map, ds->frame_rect,
               ds->frame_smooth);
         semantics_map.include_cache = deferred->include_cache;
         if (ds->viewer_only)
         {
            if (     ds->passes[i].viewer
                  && d3d11_process_viewer(ds->shader_preset,
                     ds->viewer_lent, i, ds->shader_model,
                     &semantics_map,
                     c->pass[i].viewer_colour_rows,
                     &ds->passes[i].viewer_semantics))
            {
               ds->passes[i].viewer_vs_src  = ds->viewer_lent->vertex[i];
               ds->passes[i].viewer_ps_src  = ds->viewer_lent->fragment[i];
               ds->viewer_lent->vertex[i]   = NULL;
               ds->viewer_lent->fragment[i] = NULL;
               ds->passes[i].path = strdup(ds->shader_preset->pass[i].source.path);
               d3d11_deferred_build(d3d11, ds, i);
            }
            deferred->current_pass++;
            return true;
         }
         if (!(ds->tpl
                  ? slang_process_lent(ds->shader_preset, c->lent, i,
                     RARCH_SHADER_HLSL, ds->shader_model, &semantics_map,
                     &ds->passes[i].semantics)
                  : slang_process(
                  ds->shader_preset, i, RARCH_SHADER_HLSL,
                  ds->shader_model, &semantics_map,
                  &ds->passes[i].semantics)))
         {
            RARCH_ERR("[D3D11] Deferred: failed to process pass %u.\n", i);
            d3d11_deferred_state_free(ds);
            deferred->state       = SHADER_LOAD_FAILED;
            deferred->driver_data = NULL;
            return false;
         }

         /* The HLSL to the build, which compiles it and makes the
          * pass's objects */
         if (ds->tpl)
         {
            ds->passes[i].vs_src = c->lent->vertex[i];
            ds->passes[i].ps_src = c->lent->fragment[i];
            c->lent->vertex[i]   = NULL;
            c->lent->fragment[i] = NULL;
         }
         else
         {
            ds->passes[i].vs_src = ds->shader_preset->pass[i].source.string.vertex;
            ds->passes[i].ps_src = ds->shader_preset->pass[i].source.string.fragment;
            ds->shader_preset->pass[i].source.string.vertex   = NULL;
            ds->shader_preset->pass[i].source.string.fragment = NULL;
         }
         ds->passes[i].path   = strdup(ds->shader_preset->pass[i].source.path);
         if (     ds->viewer_colour && ds->passes[i].semantics.reads_frame
               && d3d11_process_viewer(ds->shader_preset, NULL, i, ds->shader_model,
                  &semantics_map, c->pass[i].viewer_colour_rows,
                  &ds->passes[i].viewer_semantics))
         {
            ds->passes[i].viewer_vs_src = ds->shader_preset->pass[i].source.string.vertex;
            ds->passes[i].viewer_ps_src = ds->shader_preset->pass[i].source.string.fragment;
            ds->shader_preset->pass[i].source.string.vertex = NULL;
            ds->shader_preset->pass[i].source.string.fragment = NULL;
         }
         d3d11_deferred_build(d3d11, ds, i);
         /* the LUTs read here, off the video thread, once every pass has
          * said which it reads */
         if (     i == ds->shader_preset->passes - 1
               && !d3d11_deferred_luts_read(d3d11->device, ds,
                  ds->tpl ? ds->tpl : &d3d11->chain))
         {
            d3d11_deferred_state_free(ds);
            deferred->state       = SHADER_LOAD_FAILED;
            deferred->driver_data = NULL;
            return false;
         }
      }

      deferred->current_pass++;
      /* a build made here and now that failed ends the load now */
      if (retro_atomic_load_acquire_int(&ds->failed))
      {
         d3d11_deferred_state_free(ds);
         deferred->state       = SHADER_LOAD_FAILED;
         deferred->driver_data = NULL;
         return false;
      }
      return true;
   }

   /* Cancellation check */
   if (deferred->state != SHADER_LOAD_COMPILING)
   {
      RARCH_LOG("[D3D11] Deferred: cancelled, cleaning up.\n");
      d3d11_deferred_state_free(ds);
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
      d3d11_deferred_state_free(ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   /* All passes compiled â€” install */
   RARCH_LOG("[D3D11] Deferred: finalizing...\n");

#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
   if (ds->viewer_only)
   {
      d3d11_viewer_install(d3d11, ds);
      d3d11_deferred_state_free(ds);
      deferred->state       = SHADER_LOAD_DONE;
      deferred->driver_data = NULL;
      return false;
   }
#endif

   if (ds->tpl)
   {
      d3d11_own_finalize(d3d11, deferred, ds);
      d3d11_deferred_state_free(ds);
      deferred->driver_data = NULL;
      return false;
   }

   d3d11->context->lpVtbl->Flush(d3d11->context);
   d3d11_free_shader_preset(d3d11);

   /* Install preset */
   d3d11->chain.shader_preset = ds->shader_preset;
   ds->shader_preset    = NULL;

   d3d11_deferred_install(ds, &d3d11->chain, deferred->total_passes);
   d3d11_sensor_readers_sync(&d3d11->chain, &d3d11->sensor_readers);

   d3d11_deferred_luts_install(d3d11, ds, &d3d11->chain);

#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      d3d11_hdr_apply_preset(d3d11);
#endif

   d3d11->flags |= D3D11_ST_FLAG_INIT_HISTORY | D3D11_ST_FLAG_RESIZE_RTS;
   /* Passes built before a change of the smooth setting. */
   d3d11->chain.frame_rect.rebuild = true;
   d3d11->views.shader_active      = config_get_ptr()->bools.video_shader_enable;
   d3d11_views_compose_reset(d3d11);
   d3d11_views_publish(d3d11);

   d3d11->viewer_tried = ds->viewer_colour;
   d3d11->viewer_used  = false;
   deferred->state = SHADER_LOAD_DONE;
   RARCH_LOG("[D3D11] Deferred: shader loaded successfully.\n");

   /* with the decoded LUTs */
   d3d11_deferred_state_free(ds);
   deferred->driver_data = NULL;
   return false;
#else
   deferred->state = SHADER_LOAD_FAILED;
   return false;
#endif
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* The preset's LUTs some pass samples or takes the size of, loaded
 * once every pass is processed; one no pass reads is never decoded. */
static bool d3d11_load_luts(d3d11_video_t *d3d11)
{
   unsigned i;
   uint8_t read[GFX_MAX_TEXTURES];
   d3d11_chain_t *c                  = &d3d11->chain;
   const struct video_shader *preset = c->shader_preset;
   memset(read, 0, sizeof(read));
   for (i = 0; i < preset->passes; i++)
      slang_semantics_luts_read(&c->pass[i].semantics,
            &c->luts[0].view, &c->luts[0].size_data,
            sizeof(*c->luts), preset->luts, read);
   for (i = 0; i < preset->luts; i++)
      if (     read[i]
            && !d3d11_lut_read(d3d11->device, &c->luts[i], &preset->lut[i]))
         return false;
   d3d11_luts_mipmap(d3d11, c);
   return true;
}
#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Pass @i of the preset built: its stages processed and compiled, its
 * buffers made. */
static bool d3d11_pass_build(d3d11_video_t *d3d11, unsigned i,
      unsigned shader_model, enum d3d11_feature_level_hint feat_level_hint,
      void *include_cache, d3d_pass_codes_t *codes)
{
   int j;
   d3d11_texture_t *source = i ? &d3d11->chain.pass[i - 1].rt
      : &d3d11->chain.history[0];
   /* clang-format off */
   semantics_map_t semantics_map = {
      {
         /* Original */
         { &d3d11->chain.history[0].view, 0,
            &d3d11->chain.history[0].size_data, 0},

         /* Source */
         { &source->view, 0,
            &source->size_data, 0},

         /* OriginalHistory */
         { &d3d11->chain.history[0].view, sizeof(*d3d11->chain.history),
            &d3d11->chain.history[0].size_data, sizeof(*d3d11->chain.history)},

         /* PassOutput */
         { &d3d11->chain.pass[0].rt.view, sizeof(*d3d11->chain.pass),
            &d3d11->chain.pass[0].rt.size_data, sizeof(*d3d11->chain.pass)},

         /* PassFeedback */
         { &d3d11->chain.pass[0].feedback.view, sizeof(*d3d11->chain.pass),
            &d3d11->chain.pass[0].feedback.size_data, sizeof(*d3d11->chain.pass)},

         /* User */
         { &d3d11->chain.luts[0].view, sizeof(*d3d11->chain.luts),
            &d3d11->chain.luts[0].size_data, sizeof(*d3d11->chain.luts)},
      },
      {
         i == d3d11->chain.shader_preset->passes - 1 ? &d3d11->chain.mvp_last_pass : &d3d11->identity, /* MVP */
         &d3d11->chain.pass[i].rt.size_data,    /* OutputSize */
         &d3d11->chain.output_size,       /* FinalViewportSize */
         &d3d11->chain.pass[i].frame_count,     /* FrameCount */
         &d3d11->chain.pass[i].frame_direction, /* FrameDirection */
         &d3d11->chain.pass[i].frame_time_delta,/* FrameTimeDelta */
         &d3d11->chain.pass[i].original_fps,    /* OriginalFPS */
         &d3d11->chain.pass[i].rotation,        /* Rotation */
         &d3d11->chain.pass[i].core_aspect,     /* OriginalAspect */
         &d3d11->chain.pass[i].core_aspect_rot, /* OriginalAspectRotated */
         &d3d11->chain.pass[i].total_subframes, /* TotalSubFrames */
         &d3d11->chain.pass[i].current_subframe,/* CurrentSubFrame */
#ifdef HAVE_DXGI_HDR
         &d3d11->chain.pass[i].hdr_mode,        /* HDRMode */
         &d3d11->chain.pass[i].paper_white_nits,/* BrightnessNits */
         &d3d11->chain.pass[i].scanlines,       /* Scanlines */
         &d3d11->chain.pass[i].subpixel_layout, /* SubpixelLayout */
         &d3d11->chain.pass[i].expand_gamut,    /* ExpandGamut */
         &d3d11->chain.pass[i].inverse_tonemap, /* InverseTonemap */
         &d3d11->chain.pass[i].hdr10            /* HDR10 */
#endif /* HAVE_DXGI_HDR */
      }
   };
   /* clang-format on */

   semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_ALIAS] =
         semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_NITS];
#ifdef HAVE_DXGI_HDR
   semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS] =
         &d3d11->chain.pass[i].peak_nits;
   semantics_map.uniforms[SLANG_SEMANTIC_MAX_NITS_ALIAS] =
         semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS];
   semantics_map.uniforms[SLANG_SEMANTIC_ENABLE_HDR] =
         &d3d11->chain.pass[i].enable_hdr;
#endif
   semantics_map.uniforms[SLANG_SEMANTIC_SOURCE_HDR] =
         &d3d11->chain.pass[i].source_hdr;
   semantics_map.uniforms[SLANG_SEMANTIC_PASSTHROUGH] =
         &d3d11->chain.pass[i].passthrough;
   semantics_map.uniforms[SLANG_SEMANTIC_SWAP_COUNT] =
         &d3d11->chain.pass[i].swap_count;
   d3d11_frame_rect_semantics(&d3d11->chain, &semantics_map,
         (d3d11->flags & D3D11_ST_FLAG_HW_IFACE_ENABLE) != 0,
         d3d11->chain.frame_rect.smooth);
   semantics_map.include_cache = include_cache;
   if (!slang_process(
            d3d11->chain.shader_preset, i, RARCH_SHADER_HLSL, shader_model,
            &semantics_map,
            &d3d11->chain.pass[i].semantics))
      return false;

   {
      d3d11_pass_stages(d3d11->device, codes,
            d3d11->chain.shader_preset->pass[i].source.string.vertex,
            d3d11->chain.shader_preset->pass[i].source.string.fragment,
            d3d11->chain.shader_preset->pass[i].source.path,
            &d3d11->chain.pass[i].shader, feat_level_hint);

      free(d3d11->chain.shader_preset->pass[i].source.string.vertex);
      free(d3d11->chain.shader_preset->pass[i].source.string.fragment);

      d3d11->chain.shader_preset->pass[i].source.string.vertex   = NULL;
      d3d11->chain.shader_preset->pass[i].source.string.fragment = NULL;

      if (!d3d11->chain.pass[i].shader.vs || !d3d11->chain.pass[i].shader.ps)
         return false;
   }

#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
   /* or, built again, the preset had it */
   if (     (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && (d3d11->viewer_used || d3d11->viewer_tried)
         && d3d11->chain.pass[i].semantics.reads_frame
         && d3d11_process_viewer(d3d11->chain.shader_preset, NULL, i, shader_model,
               &semantics_map, d3d11->chain.pass[i].viewer_colour_rows,
               &d3d11->chain.pass[i].viewer_semantics))
   {
      d3d11_compile_viewer(d3d11->device, codes,
            d3d11->chain.shader_preset->pass[i].source.string.vertex,
            d3d11->chain.shader_preset->pass[i].source.string.fragment,
            d3d11->chain.shader_preset->pass[i].source.path,
            &d3d11->chain.pass[i].viewer_shader, &d3d11->chain.pass[i].shader,
            false, feat_level_hint);
      free(d3d11->chain.shader_preset->pass[i].source.string.vertex);
      free(d3d11->chain.shader_preset->pass[i].source.string.fragment);
      d3d11->chain.shader_preset->pass[i].source.string.vertex = NULL;
      d3d11->chain.shader_preset->pass[i].source.string.fragment = NULL;
   }
#endif

   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      D3D11_BUFFER_DESC desc;
      desc.ByteWidth           = d3d11->chain.pass[i].semantics.cbuffers[j].size;
      desc.Usage               = D3D11_USAGE_DYNAMIC;
      desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags           = 0;
      desc.StructureByteStride = 0;

      if (!desc.ByteWidth)
         continue;

      if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device,
                  &desc, NULL, &d3d11->chain.pass[i].buffers[j]))) return false;
   }
   return true;
}

static void d3d11_pass_release_programs(d3d11_pass_t *pass)
{
   unsigned j;
   d3d11_release_shader(&pass->shader);
   d3d11_release_shader(&pass->viewer_shader);
   memset(&pass->shader, 0, sizeof(pass->shader));
   memset(&pass->viewer_shader, 0, sizeof(pass->viewer_shader));
   d3d11_semantics_free(&pass->semantics);
   d3d11_semantics_free(&pass->viewer_semantics);
   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      Release(pass->buffers[j]);
      pass->buffers[j] = NULL;
   }
}

/* The passes that read the frame for an unspecified filter, built
 * again for the smooth setting they were not built for. */
static void d3d11_frame_rect_rebuild(d3d11_video_t *d3d11)
{
   unsigned i;
   unsigned shader_model;
   enum d3d11_feature_level_hint hint;
   d3d_pass_codes_t codes;

   d3d11->chain.frame_rect.rebuild = false;
   if (!d3d11->chain.shader_preset)
      return;
   /* The views' chains are copies of the passes rebuilt here */
   d3d11_views_free_chains(d3d11, 0);
   d3d11_views_images_free(d3d11);
   shader_model = d3d11_shader_model(d3d11, &hint);
   d3d_pass_codes_init(&codes);
   for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
   {
      pass_semantics_t *sem = &d3d11->chain.pass[i].semantics;
      if (!sem->frame_unspec || sem->frame_smooth == d3d11->chain.frame_rect.smooth)
         continue;
      d3d11_pass_release_programs(&d3d11->chain.pass[i]);
      if (!d3d11_pass_build(d3d11, i, shader_model, hint, NULL,
               &codes))
      {
         /* Built as it was, which it was before. */
         bool smooth               = d3d11->chain.frame_rect.smooth;
         RARCH_ERR("[D3D11] Pass %u did not build for the smooth "
               "setting.\n", i);
         d3d11_pass_release_programs(&d3d11->chain.pass[i]);
         d3d11->chain.frame_rect.smooth  = !smooth;
         d3d11_pass_build(d3d11, i, shader_model, hint, NULL, &codes);
         d3d11->chain.frame_rect.smooth  = smooth;
      }
   }
   d3d_pass_codes_free(&codes);
}

#endif

static bool d3d11_gfx_set_shader(void* data, enum rarch_shader_type type, const char* path)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   enum d3d11_feature_level_hint feat_level_hint;
   unsigned         i;
   unsigned         shader_model;
   void*            include_cache = NULL;
   d3d_pass_codes_t codes;
   d3d11_video_t*   d3d11  = (d3d11_video_t*)data;

   if (!d3d11)
      return false;

   shader_model = d3d11_shader_model(d3d11, &feat_level_hint);

   d3d11->context->lpVtbl->Flush(d3d11->context);
   d3d11_free_shader_preset(d3d11);
   d3d11->upload.held.held_src = NULL;

   if (!path || !*path)
   {
#ifdef HAVE_DXGI_HDR
      if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      {
         float inv, h10;
         unsigned hm;

         d3d11_hdr_content_ubo(d3d11, false, d3d11->hdr_mode_latched,
               &inv, &h10, &hm);
         d3d11->hdr.ubo_values.hdr_mode = hm;
         d3d11_set_hdr_inverse_tonemap(d3d11, inv > 0.0f);
         d3d11_set_hdr10(d3d11, h10 > 0.0f);
      }
#endif /* HAVE_DXGI_HDR */

      d3d11->views.shader_active = false;
      d3d11_views_compose_reset(d3d11);
      d3d11_views_publish(d3d11);
      return true;
   }

   if (type != RARCH_SHADER_SLANG)
   {
      RARCH_WARN("[D3D11] Only Slang shaders are supported. Falling back to stock.\n");
      d3d11->views.shader_active = false;
      d3d11_views_compose_reset(d3d11);
      d3d11_views_publish(d3d11);
      return false;
   }

   d3d11->chain.shader_preset = (struct video_shader*)calloc(1, sizeof(*d3d11->chain.shader_preset));

   if (!video_shader_load_preset_beside(path, d3d11->chain.shader_preset, NULL,
            &include_cache)
         || !video_shader_check_hdr_output(d3d11->chain.shader_preset, d3d11_hdr_output_mode(d3d11)))
   {
      glslang_include_cache_free(include_cache);
      goto error;
   }

   d3d_pass_codes_init(&codes);
   for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
      if (!d3d11_pass_build(d3d11, i, shader_model, feat_level_hint,
               include_cache, &codes))
         break;
   glslang_include_cache_free(include_cache);
   d3d_pass_codes_free(&codes);
   if (i < d3d11->chain.shader_preset->passes)
      goto error;
   d3d11_sensor_readers_sync(&d3d11->chain, &d3d11->sensor_readers);

#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      d3d11_hdr_apply_preset(d3d11);
#endif /* HAVE_DXGI_HDR */

   if (!d3d11_load_luts(d3d11))
      goto error;

#ifdef HAVE_DXGI_HDR
   d3d11->viewer_tried = d3d11->viewer_used
      && (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE);
   d3d11->viewer_used  = false;
#endif
   d3d11->flags |= D3D11_ST_FLAG_INIT_HISTORY | D3D11_ST_FLAG_RESIZE_RTS;
   d3d11->views.shader_active = config_get_ptr()->bools.video_shader_enable;
   d3d11_views_compose_reset(d3d11);
   d3d11_views_publish(d3d11);

   return true;

error:
   d3d11_free_shader_preset(d3d11);
   d3d11->views.shader_active = false;
   d3d11_views_compose_reset(d3d11);
   d3d11_views_publish(d3d11);
#endif
   return false;
}

static void d3d11_hw_ring_free(d3d11_video_t *d3d11);
static bool d3d11_hw_v2_lock_context(void *data);
static void d3d11_hw_v2_unlock_context(void *data);
static void d3d11_hw_v2_set_texture(void *data, ID3D11Texture2D *texture);
static void d3d11_hw_v2_protect_context(d3d11_video_t *d3d11);
static unsigned d3d11_hw_v2_get_sync_index(void *data);
static unsigned d3d11_hw_v2_get_sync_index_mask(void *data);
static void d3d11_hw_v2_wait_sync_index(void *data);

static void d3d11_gfx_free(void* data)
{
   int i;
   uint32_t video_st_flags;
   d3d11_video_t* d3d11           = (d3d11_video_t*)data;
   video_driver_state_t *video_st = video_state_get_ptr();

   if (!d3d11)
      return;

#ifdef D3D11_WINDOWS
   /* Before the device: each window's swapchain is on it */
   d3d11_windows_free(d3d11);
#endif
   if (d3d11->flags & D3D11_ST_FLAG_WAITABLE_SWAPCHAINS)
      CloseHandle(d3d11->frameLatencyWaitableObject);
   Release(d3d11->retained);
   d3d11->retained = NULL;
   d3d11_hw_ring_free(d3d11);
   d3d11_record_free(d3d11);
#ifdef D3D11_FRAME_IMPORT
   d3d11_frame_import_deinit(d3d11);
#endif


#ifdef HAVE_OVERLAY
   d3d11_free_overlays(d3d11);
#endif

   d3d11_free_shader_preset(d3d11);
   d3d11_views_own_free(d3d11);

   d3d11_release_texture(&d3d11->chain.history[0]);
   d3d11_release_texture(&d3d11->sw_direct.texture);
   d3d11_sw_lend_release(d3d11);
   for (i = 0; i < D3D11_FRAME_MEM_MAX; i++)
      d3d11_frame_mem_free(d3d11, (uintptr_t)i + 1);
   d3d11_views_release(d3d11);
   Release(d3d11->frame.ubo);
   Release(d3d11->frame.vbo);

   while (d3d11->planar)
   {
      d3d11_planar_t *p = d3d11->planar;
      d3d11->planar     = p->next;
      d3d11_planar_destroy(p);
   }
   Release(d3d11->planar_cs);
   Release(d3d11->planar_cb);
   Release(d3d11->planar_array_cs);

   d3d11_release_texture(&d3d11->menu.texture);
   Release(d3d11->menu.vbo);
   d3d11_release_texture(&d3d11->sprites.white);

#ifdef HAVE_DXGI_HDR
   Release(d3d11->hdr.ubo);
   Release(d3d11->hdr.ps_readback);
#endif

   d3d11_release_shader(&d3d11->sprites.shader);
   Release(d3d11->sprites.mask_ps);
   d3d11_release_shader(&d3d11->sprites.shader_font);
   d3d11_release_shader(&d3d11->sprites.shader_plastic);
   d3d11_release_shader(&d3d11->sprites.shader_font_plastic);
   d3d11_release_shader(&d3d11->sprites.shader_font_plastic_a16);
#ifdef HAVE_DXGI_HDR
   d3d11_release_shader(&d3d11->sprites.shader_hdr);
   d3d11_release_shader(&d3d11->sprites.shader_font_hdr);
   d3d11_release_shader(&d3d11->sprites.shader_font_a16_hdr);
   d3d11_release_shader(&d3d11->sprites.shader_linear_hdr);
   Release(d3d11->sprites.hdr_cb);
#endif
   Release(d3d11->sprites.vbo);

   for (i = 0; i < GFX_MAX_SHADERS; i++)
      d3d11_release_shader(&d3d11->shaders[i]);
   for (i = 0; i < (int)d3d11->effect_count; i++)
      d3d11_release_shader(&d3d11->effects[i].shader);
   d3d11->effect_count = 0;

   d3d11_release_shader(&d3d11->music_shader);
   d3d11_release_shader(&d3d11->mesh_shader);
   Release(d3d11->mesh_stream);
   Release(d3d11->mesh_ubo);
   for (i = 0; i < (int)ARRAY_SIZE(d3d11->meshes); i++)
   {
      Release(d3d11->meshes[i].vbo);
      Release(d3d11->meshes[i].ibo);
      d3d11->meshes[i].id = 0;
   }
   Release(d3d11->blend_pipeline);
   Release(d3d11->blend_ribbon);
   d3d11_bloom_free(d3d11);

   Release(d3d11->ubo);

   Release(d3d11->blend_enable);
   Release(d3d11->blend_disable);

   for (i = 0; i < RARCH_WRAP_MAX; i++)
   {
      Release(d3d11->samplers[RARCH_FILTER_LINEAR][i]);
      Release(d3d11->samplers[RARCH_FILTER_NEAREST][i]);
   }

#ifdef HAVE_DXGI_HDR
   d3d11_release_texture(&d3d11->back_buffer);
#endif

   Release(d3d11->scissor_enabled);
   Release(d3d11->scissor_disabled);
#ifdef HAVE_RECORD_PYROWAVE_D3D11
   Release(d3d11->pyrowave_capture);
#endif
   Release(d3d11->swapChain);
   Release(d3d11->factory);
   /* Direct3D 11 puts off destroying what is released until the
    * context is flushed, and the context can outlive this driver (it
    * is cached for a hardware-rendered core). A swap chain that is
    * still there holds on to the window, and DXGI makes no second one
    * on a window that has one: so it is destroyed now, for the driver
    * that may take the window. */
   if (d3d11->context)
   {
      d3d11->context->lpVtbl->ClearState(d3d11->context);
      d3d11->context->lpVtbl->Flush(d3d11->context);
   }

   video_st_flags                  = (uint32_t)retro_atomic_load_relaxed_int(&video_st->flags);
   if (video_st_flags & VIDEO_FLAG_CACHE_CONTEXT)
   {
      cached_device_d3d11          = d3d11->device;
      cached_context_d3d11         = d3d11->context;
      cached_supportedFeatureLevel = d3d11->supportedFeatureLevel;
   }
   else
   {
      d3d_driver_pacing_free(&d3d11->driver_pacing, d3d11->device);
      Release(d3d11->context);
      Release(d3d11->device);
   }

   for (i = 0; i < D3D11_MAX_GPU_COUNT; i++)
   {
      if (d3d11->adapters[i])
      {
         Release(d3d11->adapters[i]);
         d3d11->adapters[i] = NULL;
      }
   }

#ifdef HAVE_DXGI_HDR
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT | VIDEO_FLAG_HDR10_SUPPORT | VIDEO_FLAG_SCRGB_SUPPORT);
#endif

#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   /* left up for the next D3D11 driver, where it can be */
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
   if (video_driver_get_gpu_api_devices(GFX_CTX_DIRECT3D11_API) == d3d11->gpu_list)
      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D11_API, NULL);
   free(d3d11->gpu_list);
   free(d3d11);
}

static bool d3d11_init_swapchain(d3d11_video_t* d3d11,
      int width, int height,
      D3D11Device        *cached_device,
      D3D11DeviceContext *cached_context,
      void *corewindow)
{
   HWND hwnd                               = (HWND)corewindow;
#ifdef __WINRT__
   IDXGIFactory2* dxgiFactory              = NULL;
#else
   IDXGIFactory*  dxgiFactory              = NULL;
   IDXGIFactory5* dxgiFactory5             = NULL;
#endif
   IDXGIDevice* dxgiDevice                 = NULL;
   IDXGIAdapter* adapter                   = NULL;
   UINT                 flags              = 0;
   D3D_FEATURE_LEVEL
      requested_feature_levels[]           =
      {
         D3D_FEATURE_LEVEL_11_0,
         D3D_FEATURE_LEVEL_10_1,
         D3D_FEATURE_LEVEL_10_0
      };
#ifdef __WINRT__
   /* UWP requires the use of newer version of the factory which requires newer version of this struct */
   DXGI_SWAP_CHAIN_DESC1 desc              = {{0}};
#else
   DXGI_SWAP_CHAIN_DESC desc               = {{0}};
#endif
   UINT number_feature_levels              = ARRAY_SIZE(requested_feature_levels);

#ifdef HAVE_DXGI_HDR
   DXGI_COLOR_SPACE_TYPE color_space;

   d3d11->chain_formats[DXGI_SWAPCHAIN_BIT_DEPTH_8]    = DXGI_FORMAT_R8G8B8A8_UNORM;
   d3d11->chain_formats[DXGI_SWAPCHAIN_BIT_DEPTH_10]   = DXGI_FORMAT_R10G10B10A2_UNORM;
   d3d11->chain_formats[DXGI_SWAPCHAIN_BIT_DEPTH_16]   = DXGI_FORMAT_R16G16B16A16_FLOAT;
#endif

#ifdef HAVE_DXGI_HDR
   if (dxgi_check_display_hdr_support(d3d11->factory, hwnd))
      d3d11->flags                        |=  D3D11_ST_FLAG_HDR_SUPPORT;
   else
      d3d11->flags                        &= ~D3D11_ST_FLAG_HDR_SUPPORT;

   if (!(d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT))
      d3d11->flags                        &= ~D3D11_ST_FLAG_HDR_ENABLE;

   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
   {
      d3d11->chain_bit_depth   = (d3d11->hdr_mode_latched == 2)
         ? DXGI_SWAPCHAIN_BIT_DEPTH_16 : DXGI_SWAPCHAIN_BIT_DEPTH_10;
   }
   else
   {
      /* SDR.  A 10-bit swapchain here removes the final-pass
       * quantisation for chains that darken heavily (CRT beam
       * profiles, aperture grilles) without pulling in the HDR
       * pipeline.  Opt-in; G22/P709 is correct for both depths. */
      settings_t *settings     = config_get_ptr();
      d3d11->swapchain_bit_depth_latched = settings->uints.video_swapchain_bit_depth;
      d3d11->chain_bit_depth   = (settings->uints.video_swapchain_bit_depth == 2)
         ? DXGI_SWAPCHAIN_BIT_DEPTH_10 : DXGI_SWAPCHAIN_BIT_DEPTH_8;
   }
#endif

#ifdef __WINRT__
   /* Flip model forces us to do double-buffering */
   desc.BufferCount                        = 2;

   desc.Width                              = width;
   desc.Height                             = height;
#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT)
      desc.Format                          = d3d11->chain_formats[
         d3d11->chain_bit_depth];
   else
#endif
      desc.Format                          = DXGI_FORMAT_R8G8B8A8_UNORM;
#else
   desc.BufferCount                        = 2;

   desc.BufferDesc.Width                   = width;
   desc.BufferDesc.Height                  = height;
#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT)
      desc.BufferDesc.Format               = d3d11->chain_formats[
         d3d11->chain_bit_depth];
   else
#endif
      desc.BufferDesc.Format               = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.BufferDesc.RefreshRate.Numerator   = 60;
   desc.BufferDesc.RefreshRate.Denominator = 1;
#endif
   /* Shader input too: the backdrop blur and the PyroWave capture read
    * the buffer in place */
   desc.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT
                                           | DXGI_USAGE_SHADER_INPUT;
#ifdef HAVE_WINDOW
   desc.OutputWindow                       = hwnd;
#endif
   desc.SampleDesc.Count                   = 1;
   desc.SampleDesc.Quality                 = 0;
#ifdef HAVE_WINDOW
   desc.Windowed                           = TRUE;
#endif

#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
   flags                                  |= D3D11_CREATE_DEVICE_DEBUG;
#endif

   if (*cached_device && *cached_context)
   {
      d3d11->device                = *cached_device;
      d3d11->context               = *cached_context;
      d3d11->supportedFeatureLevel = cached_supportedFeatureLevel;
      cached_supportedFeatureLevel = (D3D_FEATURE_LEVEL)0;
      *cached_device               = NULL;
      *cached_context              = NULL;
   }
   else
   {
      if (FAILED(D3D11CreateDevice(
                  (IDXGIAdapter*)d3d11->adapter,
                  D3D_DRIVER_TYPE_HARDWARE, NULL, flags,
                  requested_feature_levels, number_feature_levels,
                  D3D11_SDK_VERSION, &d3d11->device,
                  &d3d11->supportedFeatureLevel, &d3d11->context)))
         return false;
      switch (d3d11->supportedFeatureLevel)
      {
         case D3D_FEATURE_LEVEL_9_1:
            RARCH_LOG("[D3D11] Device created (Feature Level: 9.1)\n");
            break;
         case D3D_FEATURE_LEVEL_9_2:
            RARCH_LOG("[D3D11] Device created (Feature Level: 9.2)\n");
            break;
         case D3D_FEATURE_LEVEL_9_3:
            RARCH_LOG("[D3D11] Device created (Feature Level: 9.3)\n");
            break;
         case D3D_FEATURE_LEVEL_10_0:
            RARCH_LOG("[D3D11] Device created (Feature Level: 10.0)\n");
            break;
         case D3D_FEATURE_LEVEL_10_1:
            RARCH_LOG("[D3D11] Device created (Feature Level: 10.1)\n");
            break;
         case D3D_FEATURE_LEVEL_11_0:
            RARCH_LOG("[D3D11] Device created (Feature Level: 11.0)\n");
            break;
         case D3D_FEATURE_LEVEL_11_1:
            RARCH_LOG("[D3D11] Device created (Feature Level: 11.1)\n");
            break;
         case D3D_FEATURE_LEVEL_12_0:
            RARCH_LOG("[D3D11] Device created (Feature Level: 12.0)\n");
            break;
         case D3D_FEATURE_LEVEL_12_1:
            RARCH_LOG("[D3D11] Device created (Feature Level: 12.1)\n");
            break;
         default:
            RARCH_LOG("[D3D11] Device created (Feature Level: N/A)\n");
            break;
      }
   }

   /* Feature level 9 cannot sample a swap chain's buffer */
   if (d3d11->supportedFeatureLevel < D3D_FEATURE_LEVEL_10_0)
      desc.BufferUsage &= ~DXGI_USAGE_SHADER_INPUT;

   d3d11->device->lpVtbl->QueryInterface(
         d3d11->device, uuidof(IDXGIDevice), (void**)&dxgiDevice);
   dxgiDevice->lpVtbl->GetAdapter(dxgiDevice, &adapter);
#if defined(__ID3D11Device3_INTERFACE_DEFINED__) \
      || (defined(__MINGW64_VERSION_MAJOR) && __MINGW64_VERSION_MAJOR >= 12)
   if (adapter)
   {
      D3D11_FEATURE_DATA_D3D11_OPTIONS2 caps;
      DXGI_ADAPTER_DESC gpu;
      if (SUCCEEDED(d3d11->device->lpVtbl->CheckFeatureSupport(d3d11->device,
                  D3D11_FEATURE_D3D11_OPTIONS2, &caps, sizeof(caps)))
            && !caps.UnifiedMemoryArchitecture
            && SUCCEEDED(adapter->lpVtbl->GetDesc(adapter, &gpu)))
         video_state_get_ptr()->local_memory_mb = (unsigned)(gpu.DedicatedVideoMemory >> 20);
   }
#endif

#ifdef __WINRT__
#if defined(WINAPI_FAMILY) && (WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP)
   /* On phone, no swap effects are supported. */
   /* TODO/FIXME - need to verify if this is needed and if
    * flip model cannot be used here */
   desc.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;
#else
   d3d11->flags |= D3D11_ST_FLAG_HAS_FLIP_MODEL
      | D3D11_ST_FLAG_HAS_ALLOW_TEARING;
   desc.Flags                              = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
   if (d3d11->flags & D3D11_ST_FLAG_WAITABLE_SWAPCHAINS)
      desc.Flags                          |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
   desc.SwapEffect                         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
#endif

   adapter->lpVtbl->GetParent(
         adapter, uuidof(IDXGIFactory2), (void**)&dxgiFactory);
   if (FAILED(dxgiFactory->lpVtbl->CreateSwapChainForCoreWindow(
               dxgiFactory, (IUnknown*)d3d11->device, corewindow,
               &desc, NULL, (IDXGISwapChain1**)&d3d11->swapChain)))
      return false;
#else
   if (d3d11->flags & D3D11_ST_FLAG_WAITABLE_SWAPCHAINS)
      desc.Flags                          |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
   desc.SwapEffect                         = DXGI_SWAP_EFFECT_DISCARD;

   adapter->lpVtbl->GetParent(
         adapter, uuidof(IDXGIFactory1), (void**)&dxgiFactory);

   /* Check for ALLOW_TEARING support before trying to use it.
    * Also don't use the flip model if it's not supported, because then we can't uncap our
    * present rate. */
#ifdef __cplusplus
   if (SUCCEEDED(dxgiFactory->lpVtbl->QueryInterface(dxgiFactory,
      libretro_IID_IDXGIFactory5, (void**)&dxgiFactory5)))
#else
   if (SUCCEEDED(dxgiFactory->lpVtbl->QueryInterface(
      dxgiFactory, &libretro_IID_IDXGIFactory5, (void**)&dxgiFactory5)))
#endif
   {
      BOOL allow_tearing_supported = FALSE;
      if (SUCCEEDED(dxgiFactory5->lpVtbl->CheckFeatureSupport(
         dxgiFactory5, DXGI_FEATURE_PRESENT_ALLOW_TEARING,
         &allow_tearing_supported, sizeof(allow_tearing_supported)))
         && allow_tearing_supported)
      {
         desc.SwapEffect            = DXGI_SWAP_EFFECT_FLIP_DISCARD;
         desc.Flags                |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
         d3d11->flags              |= D3D11_ST_FLAG_HAS_FLIP_MODEL
                                    | D3D11_ST_FLAG_HAS_ALLOW_TEARING;

         RARCH_LOG("[D3D11] Flip model and tear control supported and enabled.\n");
      }

      dxgiFactory5->lpVtbl->Release(dxgiFactory5);
   }

   if (FAILED(DXGICreateSwapChain((DXGIFactory1)dxgiFactory,
               d3d11->device, &desc, &d3d11->swapChain)))
   {
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
      /* On a window taken from the last driver the likelier reason is
       * the window, not the swap model: the caller makes a new window
       * and comes back, rather than this settling for less. */
      if (win32_window_was_taken())
      {
         dxgiFactory->lpVtbl->Release(dxgiFactory);
         adapter->lpVtbl->Release(adapter);
         dxgiDevice->lpVtbl->Release(dxgiDevice);
         /* the device goes back where the second attempt takes it
          * from, instead of a second one being made */
         *cached_device               = d3d11->device;
         *cached_context              = d3d11->context;
         cached_supportedFeatureLevel = d3d11->supportedFeatureLevel;
         d3d11->device                = NULL;
         d3d11->context               = NULL;
         return false;
      }
#endif
      RARCH_WARN("[D3D11] Failed to create swapchain with flip model, try non-flip model.\n");

      /* Failed to create swapchain, try non-flip model */
      desc.SwapEffect           =  DXGI_SWAP_EFFECT_DISCARD;
      desc.Flags               &= ~DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
      d3d11->flags             &= ~(D3D11_ST_FLAG_HAS_FLIP_MODEL
                                  | D3D11_ST_FLAG_HAS_ALLOW_TEARING
                                   );

      if (FAILED(dxgiFactory->lpVtbl->CreateSwapChain(
                  dxgiFactory, (IUnknown*)d3d11->device,
                  &desc, (IDXGISwapChain**)&d3d11->swapChain)))
      {
         /* Last, buffers only drawn into: the blur then copies */
         desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
         if (FAILED(dxgiFactory->lpVtbl->CreateSwapChain(
                     dxgiFactory, (IUnknown*)d3d11->device,
                     &desc, (IDXGISwapChain**)&d3d11->swapChain)))
            return false;
      }
   }

#ifdef HAVE_WINDOW
   /* Don't let DXGI mess with the full screen state,
    * because otherwise we end up with a mismatch
    * between the window size and the buffers.
    * RetroArch only uses windowed mode (see above). */
   if (FAILED(dxgiFactory->lpVtbl->MakeWindowAssociation(dxgiFactory, desc.OutputWindow, DXGI_MWA_NO_ALT_ENTER)))
   {
      RARCH_ERR("[D3D11] Failed to make disable DXGI ALT+ENTER handling.\n");
   }
#endif

#endif    /* __WINRT__ */

   if (     (d3d11->flags & D3D11_ST_FLAG_WAITABLE_SWAPCHAINS)
         && (d3d11->flags & D3D11_ST_FLAG_VSYNC)
         && dxgi_swapchain_waitable(d3d11->swapChain)
         && (d3d11->frameLatencyWaitableObject = DXGIGetFrameLatencyWaitableObject(d3d11->swapChain)))
   {
      settings_t* settings      = config_get_ptr();
      int8_t opt_latency        = settings->ints.video_max_frame_latency;
      UINT max_latency          = 0;
      UINT cur_latency          = 0;

      if (opt_latency < 1)
      {
         max_latency            = 1;
         d3d11->wait_for_vblank = (!opt_latency) ? 1 : -1;
      }
      else
      {
         max_latency            = opt_latency;
         d3d11->wait_for_vblank = 0;
      }

      DXGISetMaximumFrameLatency(d3d11->swapChain, max_latency);
      DXGIGetMaximumFrameLatency(d3d11->swapChain, &cur_latency);
      RARCH_LOG("[D3D11] Requesting %u maximum frame latency, using %u%s.\n",
            max_latency,
            cur_latency,
            ((d3d11->wait_for_vblank < 0) ? " with WaitForVBlank before Present" :
             (d3d11->wait_for_vblank > 0) ? " with WaitForVBlank after Present"  : ""));
   }

#ifdef HAVE_DXGI_HDR
  /* Check display HDR support and
     initialize ST.2084 support to match
     the display's support. */
   color_space                 =
        (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      ? ((d3d11->chain_bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16)
         ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709      /* scRGB */
         : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)  /* HDR10 */
      : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

   dxgi_swapchain_color_space(
         d3d11->swapChain,
         &d3d11->chain_color_space,
         color_space);
   dxgi_hdr_outcome_publish(
         (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT) ? true : false,
         color_space, d3d11->chain_color_space, d3d11->hdr_mode_latched);
   dxgi_set_hdr_metadata(
         d3d11->swapChain,
         (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT) ? true : false,
         d3d11->chain_bit_depth,
         d3d11->chain_color_space,
         d3d11->hdr.max_output_nits,
         d3d11->hdr.min_output_nits,
         d3d11->hdr.max_cll,
         d3d11->hdr.max_fall,
         d3d11->hdr.display_peak);

   /* SDR draws directly into the swap chain. A later switch to HDR
    * creates the composite target in the resize path. */
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
   {
      d3d11->back_buffer.desc.Width              = width;
      d3d11->back_buffer.desc.Height             = height;
      d3d11->back_buffer.desc.Format             = d3d11_back_buffer_format(d3d11, false);
      d3d11->back_buffer_req                     = d3d11->back_buffer.desc.Format;
      d3d11->back_buffer.desc.BindFlags          = D3D11_BIND_RENDER_TARGET;
      d3d11_init_texture(d3d11->device, &d3d11->back_buffer);
   }
#endif

#ifdef HAVE_RECORD_PYROWAVE_D3D11
   {
      DXGI_SWAP_CHAIN_DESC actual;
      if (SUCCEEDED(d3d11->swapChain->lpVtbl->GetDesc(d3d11->swapChain, &actual)))
         retro_atomic_store_release_int(&d3d11->pyrowave_format, actual.BufferDesc.Format);
   }
#endif
   dxgiFactory->lpVtbl->Release(dxgiFactory);
   adapter->lpVtbl->Release(adapter);
   dxgiDevice->lpVtbl->Release(dxgiDevice);

   return true;
}

#ifdef HAVE_RECORD_PYROWAVE_D3D11
bool video_d3d11_pyrowave_source_attach(void *data)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   D3D11Texture2D buffer = NULL;
   HRESULT hr;
   if (!d3d11 || d3d11->supportedFeatureLevel < D3D_FEATURE_LEVEL_11_0) return false;
   if (d3d11->pyrowave_capture) return true;
   hr = d3d11->swapChain->lpVtbl->GetBuffer(d3d11->swapChain, 0,
         uuidof(ID3D11Texture2D), (void**)&buffer);
   if (FAILED(hr)) return false;
   hr = d3d11->device->lpVtbl->CreateShaderResourceView(d3d11->device,
         (D3D11Resource)buffer, NULL, &d3d11->pyrowave_capture);
   Release(buffer);
   return SUCCEEDED(hr);
}
void video_d3d11_pyrowave_source_detach(void *data)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (d3d11) { Release(d3d11->pyrowave_capture); d3d11->pyrowave_capture = NULL; }
}
#endif

static void *d3d11_gfx_init(const video_info_t* video)
{
   unsigned       i;
#ifdef HAVE_MONITOR
   MONITORINFOEX  current_mon;
   HMONITOR       hm_to_use;
   WNDCLASSEX     wndclass = { 0 };
#endif
   settings_t*    settings = config_get_ptr();
   d3d11_video_t* d3d11    = (d3d11_video_t*)calloc(1, sizeof(*d3d11));

   if (!d3d11)
      return NULL;
#ifdef HAVE_RECORD_PYROWAVE_D3D11
   retro_atomic_int_init(&d3d11->pyrowave_format, 0);
#endif
#ifdef HAVE_DXGI_HDR
   d3d11->hdr_mode_latched = video_driver_hdr_main()->mode;
#endif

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
   /* the window may be left up for the next D3D11 driver, and taken
    * from the last: d3d11_gfx_free() and the swap chain's creation
    * below do what that needs */
   win32_window_tag("d3d11");
   win32_window_init(&wndclass, true, NULL);
#endif

   win32_monitor_info(&current_mon, &hm_to_use, &d3d11->cur_mon_id);
#endif

   d3d11->vp.full_dims   = video->dims;

#ifdef HAVE_MONITOR
   if (!VIDEO_SCALE_W(d3d11->vp.full_dims))
      VIDEO_SCALE_PUT_W(d3d11->vp.full_dims, current_mon.rcMonitor.right - current_mon.rcMonitor.left);
   if (!VIDEO_SCALE_H(d3d11->vp.full_dims))
      VIDEO_SCALE_PUT_H(d3d11->vp.full_dims, current_mon.rcMonitor.bottom - current_mon.rcMonitor.top);
#endif

   if (!win32_set_video_mode(d3d11, d3d11->vp.full_dims, video->fullscreen))
   {
      RARCH_ERR("[D3D11] win32_set_video_mode failed.\n");
      goto error;
   }

   /* the swap chain is made the size the window really is */
   d3d11->vp.full_dims = win32_window_client_dims(d3d11->vp.full_dims);

#ifdef __WINRT__
   DXGICreateFactory2(&d3d11->factory);
#else
   DXGICreateFactory1(&d3d11->factory);
#endif
#ifdef HAVE_DXGI_HDR
   d3d11->hdr.max_output_nits             = 1000.0f;
   d3d11->hdr.min_output_nits             = 0.001f;
   d3d11->hdr.max_cll                     = 0.0f;
   d3d11->hdr.max_fall                    = 0.0f;
   d3d11->hdr.display_peak                = video_driver_hdr_metadata_peak(0.0f);
   if (d3d11->hdr_mode_latched > 0)
      d3d11->flags |=  D3D11_ST_FLAG_HDR_ENABLE;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_HDR_ENABLE;
#endif

   if (settings->bools.video_waitable_swapchains)
      d3d11->flags |=  D3D11_ST_FLAG_WAITABLE_SWAPCHAINS;

   if (video->vsync)
      d3d11->flags |=  D3D11_ST_FLAG_VSYNC;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_VSYNC;

   if (video->source_hdr10)
      d3d11->flags |=  D3D11_ST_FLAG_SOURCE_HDR10;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_SOURCE_HDR10;
   if (video->source_fp16)
      d3d11->flags |=  D3D11_ST_FLAG_SOURCE_FP16;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_SOURCE_FP16;

#ifdef __WINRT__
   if (!d3d11_init_swapchain(d3d11,
            VIDEO_SCALE_W(d3d11->vp.full_dims),
            VIDEO_SCALE_H(d3d11->vp.full_dims),
            &cached_device_d3d11,
            &cached_context_d3d11,
            uwp_get_corewindow()
            ))
      goto error;
#else
   if (!d3d11_init_swapchain(d3d11,
            VIDEO_SCALE_W(d3d11->vp.full_dims),
            VIDEO_SCALE_H(d3d11->vp.full_dims),
            &cached_device_d3d11,
            &cached_context_d3d11,
            main_window.hwnd
            ))
   {
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
      /* On a window the last driver left up, DXGI may refuse a swap
       * chain - something of the old one is still alive on it. Then
       * the window is not worth having: a new one, and once more. */
      if (     !win32_window_was_taken()
            || !win32_window_remake(d3d11, d3d11->vp.full_dims,
                  video->fullscreen)
            || !d3d11_init_swapchain(d3d11,
                  VIDEO_SCALE_W(d3d11->vp.full_dims),
                  VIDEO_SCALE_H(d3d11->vp.full_dims),
                  &cached_device_d3d11,
                  &cached_context_d3d11,
                  main_window.hwnd))
#endif
         goto error;
   }
#endif

   /* no input driver of this driver's own: the frontend starts the
    * one that goes with a Windows window */
   input_driver_video_window(INPUT_WINDOW_WINDOWS, NULL);
#ifdef D3D11_WINDOWS
   d3d11_windows_take(d3d11);
#endif

   {
      static const math_matrix_4x4 identity = VIDEO_MVP_IDENTITY;
      d3d11->identity = identity;
   }

   video_driver_set_output_dims(d3d11->vp.full_dims);
   d3d11->viewport.Width  = VIDEO_SCALE_W(d3d11->vp.full_dims);
   d3d11->viewport.Height = VIDEO_SCALE_H(d3d11->vp.full_dims);
   d3d11->scissor.right   = VIDEO_SCALE_W(d3d11->vp.full_dims);
   d3d11->scissor.bottom  = VIDEO_SCALE_H(d3d11->vp.full_dims);

   d3d11->flags          |=  D3D11_ST_FLAG_RESIZE_VIEWPORT;

   if (video->force_aspect)
      d3d11->flags       |=  D3D11_ST_FLAG_KEEP_ASPECT;
   else
      d3d11->flags       &= ~D3D11_ST_FLAG_KEEP_ASPECT;

   if (video->source_fp16
         && (!(d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
            || d3d11->chain_bit_depth != DXGI_SWAPCHAIN_BIT_DEPTH_16))
   {
      /* The source is refused, not the driver: no reason to write
       * another one to the config and quit, as below. The frontend may
       * come back without the source. */
      d3d11_gfx_free(d3d11);
      return NULL;
   }

   d3d11->format          = video->source_fp16
      ? DXGI_FORMAT_R16G16B16A16_FLOAT : video->source_10bit
         ? DXGI_FORMAT_R10G10B10A2_UNORM
         : ((video->rgb32)
         ? DXGI_FORMAT_B8G8R8X8_UNORM : DXGI_FORMAT_B5G6R5_UNORM);

   d3d11->chain.history[0].desc.Format = d3d11->format;
   d3d11->chain.history[0].desc.Usage  = D3D11_USAGE_DEFAULT;
   d3d11->chain.history[0].desc.Width  = 4;
   d3d11->chain.history[0].desc.Height = 4;

   d3d11_release_texture(&d3d11->chain.history[0]);
   d3d11_init_texture(d3d11->device, &d3d11->chain.history[0]);

   d3d11->menu.texture.desc.Usage = D3D11_USAGE_DEFAULT;

   video_mvp_unit(d3d11->ubo_values.mvp.data, 0);

   d3d11->ubo_values.OutputSize.width  = d3d11->viewport.Width;
   d3d11->ubo_values.OutputSize.height = d3d11->viewport.Height;

   {
      D3D11_SUBRESOURCE_DATA ubo_data;
      D3D11_BUFFER_DESC      desc;
      const float unit_z       = d3d11->ubo_values.mvp.data[10];
      desc.ByteWidth           = sizeof(d3d11->ubo_values);
      desc.Usage               = D3D11_USAGE_DYNAMIC;
      desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags           = 0;
      desc.StructureByteStride = 0;

      ubo_data.pSysMem          = &d3d11->ubo_values.mvp;
      ubo_data.SysMemPitch      = 0;
      ubo_data.SysMemSlicePitch = 0;

      d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, &ubo_data,
            &d3d11->ubo);

      /* The stock shader uses the prefix only. Flatten Z for rotation. */
      desc.ByteWidth = offsetof(d3d11_uniform_t, ribbon);
      d3d11->ubo_values.mvp.data[10] = 0.0f;
      d3d11->mvp = d3d11->ubo_values.mvp;
      if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device,
                  &desc, &ubo_data, &d3d11->frame.ubo)))
         goto error;
      d3d11->ubo_values.mvp.data[10] = unit_z;
      d3d11->frame.rotation       = 0;
      d3d11->frame.rotation_valid = true;
   }

#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
   {
      D3D11_BUFFER_DESC      desc;
      D3D11_SUBRESOURCE_DATA ubo_data;

      d3d11->hdr.ubo_values.mvp              =
         d3d11->ubo_values.mvp;
      d3d11->hdr.ubo_values.source_size.width   = 0.0f;
      d3d11->hdr.ubo_values.source_size.height  = 0.0f;
      d3d11->hdr.ubo_values.output_size.width   = d3d11->chain.output_size.x;
      d3d11->hdr.ubo_values.output_size.height  = d3d11->chain.output_size.y;
      d3d11->hdr.menu_nits        =
         video_driver_hdr_main()->menu_nits;
      d3d11->hdr.ubo_values.paper_white_nits =
         video_driver_hdr_main()->paper_white_nits;
      d3d11->hdr.ubo_values.scanlines    =
         settings->bools.video_hdr_scanlines;
      d3d11->hdr.ubo_values.subpixel_layout    =
         settings->uints.video_hdr_subpixel_layout;
      d3d11->hdr.ubo_values.expand_gamut    =
         settings->uints.video_hdr_expand_gamut;
      d3d11_hdr_content_ubo(d3d11, false, d3d11->hdr_mode_latched,
            &d3d11->hdr.ubo_values.inverse_tonemap,
            &d3d11->hdr.ubo_values.hdr10,
            &d3d11->hdr.ubo_values.hdr_mode);

      desc.ByteWidth                       = sizeof(dxgi_hdr_uniform_t);
      desc.Usage                           = D3D11_USAGE_DYNAMIC;
      desc.BindFlags                       = D3D11_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags                  = D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags                       = 0;
      desc.StructureByteStride             = 0;

      ubo_data.pSysMem                     = &d3d11->hdr.ubo_values.mvp;
      ubo_data.SysMemPitch                 = 0;
      ubo_data.SysMemSlicePitch            = 0;

      d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, &ubo_data,
            &d3d11->hdr.ubo);
   }
#endif

   {
      D3D11_SAMPLER_DESC desc = { D3D11_FILTER_MIN_MAG_MIP_POINT };
      desc.MaxAnisotropy      = 1;
      desc.ComparisonFunc     = D3D11_COMPARISON_NEVER;
      desc.MinLOD             = -D3D11_FLOAT32_MAX;
      desc.MaxLOD             = D3D11_FLOAT32_MAX;

      /* Initialize samplers */
      for (i = 0; i < RARCH_WRAP_MAX; i++)
      {
         switch (i)
         {
            case RARCH_WRAP_BORDER:
               desc.AddressU = D3D11_TEXTURE_ADDRESS_BORDER;
               break;

            case RARCH_WRAP_EDGE:
               desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
               break;

            case RARCH_WRAP_REPEAT:
               desc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
               break;

            case RARCH_WRAP_MIRRORED_REPEAT:
               desc.AddressU = D3D11_TEXTURE_ADDRESS_MIRROR;
               break;
         }

         desc.AddressV = desc.AddressU;
         desc.AddressW = desc.AddressU;
         desc.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;

         d3d11->device->lpVtbl->CreateSamplerState(d3d11->device, &desc,
               &d3d11->samplers[RARCH_FILTER_LINEAR][i]);

         desc.Filter   = D3D11_FILTER_MIN_MAG_MIP_POINT;

         d3d11->device->lpVtbl->CreateSamplerState(d3d11->device, &desc,
               &d3d11->samplers[RARCH_FILTER_NEAREST][i]);
      }
   }

   d3d11_set_filtering(d3d11, 0, video->smooth, video->ctx_scaling);

   {
      static const uint32_t white = 0xffffffff;
      d3d11->sprites.white.desc.Width  = 1;
      d3d11->sprites.white.desc.Height = 1;
      d3d11->sprites.white.desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d3d11->sprites.white.sampler     =
         d3d11->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
      d3d11_init_texture(d3d11->device, &d3d11->sprites.white);
      if (d3d11->sprites.white.staging)
         d3d11_update_texture(d3d11->context, 1, 1, 0,
               DXGI_FORMAT_B8G8R8A8_UNORM, &white, &d3d11->sprites.white);
   }

   {
      D3D11_BUFFER_DESC desc;
      d3d11_vertex_t vertices[] = {
         { { 0.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 0.0f, 1.0f }, { 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },

         { { -1.0f, -1.0f }, { 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { -1.0f,  1.0f }, { 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 1.0f,  -1.0f }, { 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
         { { 1.0f,   1.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      };
      D3D11_SUBRESOURCE_DATA vertex_data;

      vertex_data.pSysMem          = vertices;
      vertex_data.SysMemPitch      = 0;
      vertex_data.SysMemSlicePitch = 0;

      desc.ByteWidth               = sizeof(vertices);
      desc.Usage                   = D3D11_USAGE_IMMUTABLE;
      desc.BindFlags               = D3D11_BIND_VERTEX_BUFFER;
      desc.CPUAccessFlags          = 0;
      desc.MiscFlags               = 0;
      desc.StructureByteStride     = 0;

      d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, &vertex_data,
            &d3d11->frame.vbo);
      desc.Usage                   = D3D11_USAGE_DYNAMIC;
      desc.CPUAccessFlags          = D3D11_CPU_ACCESS_WRITE;
      d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, &vertex_data,
            &d3d11->menu.vbo);

      d3d11->sprites.capacity  = 16 * 1024;
      desc.ByteWidth           = sizeof(d3d11_sprite_t) * d3d11->sprites.capacity;
      d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc, NULL,
            &d3d11->sprites.vbo);
   }

#ifdef HAVE_DXGI_HDR
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
   {
      D3D11_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
            offsetof(d3d11_vertex_t, position),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
            offsetof(d3d11_vertex_t, texcoord),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
            offsetof(d3d11_vertex_t, color),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
      };


      static const char shader[] =
"hdr"
         ;

      if (!d3d11_init_shader(
               d3d11->device, shader, sizeof(shader),
               NULL, "VSMain", "PSMain", NULL, desc,
               countof(desc), &d3d11->shaders[VIDEO_SHADER_STOCK_HDR],
               D3D11_FEATURE_LEVEL_HINT_DONTCARE
               ))
         goto error;


   }
#endif

   {
      D3D11_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d11_vertex_t, position),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d11_vertex_t, texcoord),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d11_vertex_t, color),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
      };

      static const char shader[] =
"opaque"
         ;

      if (!d3d11_init_shader(
               d3d11->device, shader, sizeof(shader), NULL, "VSMain", "PSMain", NULL, desc,
               countof(desc), &d3d11->shaders[VIDEO_SHADER_STOCK_BLEND],
               D3D11_FEATURE_LEVEL_HINT_DONTCARE
               ))
         goto error;
   }

   /* gfx_display meshes, read as stored: three floats, then two 16-bit
    * and four 8-bit normalised integers. Without them meshes are
    * streamed through draw() instead. */
   {
      D3D11_BUFFER_DESC buf_desc;
      D3D11_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, 12,
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16,
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
      };
      static const char shader[] =
"mesh"
         ;
      if (!d3d11_init_shader(
               d3d11->device, shader, sizeof(shader), NULL, "VSMain", "PSMain", NULL, desc,
               countof(desc), &d3d11->mesh_shader,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         d3d11_release_shader(&d3d11->mesh_shader);
      if (!d3d11_init_shader(
               d3d11->device, "music_mesh", sizeof("music_mesh"), NULL, "VSMain", "PSMain", NULL, desc,
               countof(desc), &d3d11->music_shader,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         d3d11_release_shader(&d3d11->music_shader);


      buf_desc.ByteWidth           = sizeof(math_matrix_4x4) + 12 * sizeof(float);
      buf_desc.Usage               = D3D11_USAGE_DYNAMIC;
      buf_desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
      buf_desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
      buf_desc.MiscFlags           = 0;
      buf_desc.StructureByteStride = 0;
      if (FAILED(d3d11->device->lpVtbl->CreateBuffer(
               d3d11->device, &buf_desc, NULL, &d3d11->mesh_ubo)))
         d3d11->mesh_ubo = NULL;
   }

   {
      D3D11_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d11_sprite_t, pos),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d11_sprite_t, coords),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d11_sprite_t, colors[0]),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d11_sprite_t, colors[1]),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d11_sprite_t, colors[2]),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 3, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d11_sprite_t, colors[3]),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "PARAMS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d11_sprite_t, params),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
      };

      static const char shader[] =
"sprite"
         ;

      d3d11_init_shader(d3d11->device, shader, sizeof(shader), NULL,
            NULL, "PSMainXMB", NULL, NULL, 0,
            &d3d11->sprites.shader_plastic,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE);
      d3d11_init_shader(d3d11->device, shader, sizeof(shader), NULL,
            NULL, "PSMainXMBFont", NULL, NULL, 0,
            &d3d11->sprites.shader_font_plastic,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE);
      d3d11_init_shader(d3d11->device, shader, sizeof(shader), NULL,
            NULL, "PSMainXMBFontA16", NULL, NULL, 0,
            &d3d11->sprites.shader_font_plastic_a16,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE);
      if (!d3d11_init_shader(
               d3d11->device, shader,
               sizeof(shader), NULL, "VSMain", "PSMain", "GSMain", desc,
               countof(desc), &d3d11->sprites.shader,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         goto error;
      /* Font and linear draws switch only the pixel shader. Keep the
       * active sprite layout, vertex shader and geometry shader. */
      if (!d3d11_init_shader(
               d3d11->device, shader,
               sizeof(shader), NULL, NULL, "PSMainA8", NULL,
               NULL, 0, &d3d11->sprites.shader_font,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         goto error;
#ifdef HAVE_DXGI_HDR
      if (!d3d11_init_shader(
               d3d11->device, shader,
               sizeof(shader), NULL, "VSMain", "PSMainHDR", "GSMain", desc,
               countof(desc), &d3d11->sprites.shader_hdr,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         goto error;
      if (!d3d11_init_shader(
               d3d11->device, shader,
               sizeof(shader), NULL, NULL, "PSMainA8HDR", NULL,
               NULL, 0, &d3d11->sprites.shader_font_hdr,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         goto error;
      if (!d3d11_init_shader(
               d3d11->device, shader,
               sizeof(shader), NULL, NULL, "PSMainA16HDR", NULL,
               NULL, 0, &d3d11->sprites.shader_font_a16_hdr,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         goto error;
      if (!d3d11_init_shader(
               d3d11->device, shader,
               sizeof(shader), NULL, NULL, "PSMainLinearHDR", NULL,
               NULL, 0, &d3d11->sprites.shader_linear_hdr,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         goto error;

      {
         D3D11_BUFFER_DESC cb_desc;
         cb_desc.ByteWidth           = 16; /* mode, nits, expand, pad */
         cb_desc.Usage               = D3D11_USAGE_DYNAMIC;
         cb_desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
         cb_desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
         cb_desc.MiscFlags           = 0;
         cb_desc.StructureByteStride = 0;
         d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &cb_desc,
               NULL, &d3d11->sprites.hdr_cb);
      }
#endif
   }


   {
      D3D11_BLEND_DESC blend_desc = { 0 };

      blend_desc.AlphaToCoverageEnable                 = FALSE;
      blend_desc.IndependentBlendEnable                = FALSE;
      blend_desc.RenderTarget[0].BlendEnable           = TRUE;
      blend_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
      blend_desc.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
      blend_desc.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
      /* Alpha accumulates as coverage: under HDR the menu and widgets
       * are drawn into a UI layer composited by its alpha, and anything
       * drawn with less than full alpha - a snowflake, a plastic icon's
       * body, a glyph's edge - would otherwise lower it there and show
       * darker than what is under it. The swapchain's alpha is not
       * shown, so nothing drawn straight to it changes. */
      blend_desc.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
      blend_desc.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_INV_SRC_ALPHA;
      blend_desc.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
      blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
      d3d11->device->lpVtbl->CreateBlendState(d3d11->device, &blend_desc,
            &d3d11->blend_enable);

      blend_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_ONE;
      blend_desc.RenderTarget[0].DestBlend             = D3D11_BLEND_ONE;
      d3d11->device->lpVtbl->CreateBlendState(d3d11->device, &blend_desc,
            &d3d11->blend_ribbon);

      blend_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_DEST_COLOR;
      d3d11->device->lpVtbl->CreateBlendState(d3d11->device, &blend_desc,
            &d3d11->blend_pipeline);

      blend_desc.RenderTarget[0].BlendEnable           = FALSE;
      d3d11->device->lpVtbl->CreateBlendState(d3d11->device, &blend_desc,
            &d3d11->blend_disable);
   }
   {
      D3D11_RASTERIZER_DESC desc;

      desc.FillMode              = D3D11_FILL_SOLID;
      desc.CullMode              = D3D11_CULL_NONE;
      desc.FrontCounterClockwise = false;
      desc.DepthBias             = 0;
      desc.DepthBiasClamp        = 0.0f;
      desc.SlopeScaledDepthBias  = 0.0f;
      desc.DepthClipEnable       = FALSE;
      desc.MultisampleEnable     = FALSE;
      desc.AntialiasedLineEnable = FALSE;

      desc.ScissorEnable         = TRUE;
      d3d11->device->lpVtbl->CreateRasterizerState(d3d11->device, &desc,
            &d3d11->scissor_enabled);
      desc.ScissorEnable         = FALSE;
      d3d11->device->lpVtbl->CreateRasterizerState(d3d11->device, &desc,
            &d3d11->scissor_disabled);
   }


   if (video_driver_get_hw_context()->context_type  == RETRO_HW_CONTEXT_D3D11)
   {
      d3d11->flags                     |= D3D11_ST_FLAG_HW_IFACE_ENABLE;
      d3d11->hw_iface.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D11;
      d3d11->hw_iface.interface_version = RETRO_HW_RENDER_INTERFACE_D3D11_VERSION;
      d3d11->hw_iface.handle            = d3d11;
      d3d11->hw_iface.device            = d3d11->device;
      d3d11->hw_iface.context           = d3d11->context;
      d3d11->hw_iface.featureLevel      = d3d11->supportedFeatureLevel;
      d3d11->hw_iface.D3DCompile        = D3DCompile;
      /* Version 2 only for a core that asked for it; every other core
       * compares interface_version against 1 and refuses anything else. */
      if (     d3d11_hw_interface_negotiated_version()
               >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2
            && !d3d11->hw_v2.lock_ready)
      {
         /* Out of memory for the turns' wait leaves the core version 1 */
         if (!(d3d11->hw_v2.lock_ready = d3d11_turns_init(&d3d11->hw_v2.lock)))
            d3d11_turns_deinit(&d3d11->hw_v2.lock);
      }
      if (     d3d11_hw_interface_negotiated_version()
               >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2
            && d3d11->hw_v2.lock_ready)
      {
         /* A fresh context is nobody's: the core's first lock_context
          * says so, and it binds everything. */
         d3d11->hw_v2.frontend_used         = true;
         d3d11->hw_v2.active                = true;
         d3d11_hw_v2_protect_context(d3d11);
         d3d11->hw_iface.interface_version  = RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
         d3d11->hw_iface.lock_context       = d3d11_hw_v2_lock_context;
         d3d11->hw_iface.unlock_context     = d3d11_hw_v2_unlock_context;
         d3d11->hw_iface.set_texture        = d3d11_hw_v2_set_texture;
         d3d11->hw_iface.get_sync_index      = d3d11_hw_v2_get_sync_index;
         d3d11->hw_iface.get_sync_index_mask = d3d11_hw_v2_get_sync_index_mask;
         d3d11->hw_iface.wait_sync_index     = d3d11_hw_v2_wait_sync_index;
         RARCH_LOG("[D3D11] Hardware render interface version %u.\n",
               d3d11->hw_iface.interface_version);
      }
   }

   {
      int         i = 0;
      int gpu_index = settings->ints.d3d11_gpu_index;

      if (d3d11->gpu_list)
         free(d3d11->gpu_list);

      d3d11->gpu_list = gfx_gpu_names_new();

      for (;;)
      {
         char str[128];

         DXGI_ADAPTER_DESC desc = {0};

         str[0] = '\0';

#ifdef __WINRT__
         if (FAILED(DXGIEnumAdapters2(d3d11->factory, i, &d3d11->adapter)))
            break;
#else
         if (FAILED(DXGIEnumAdapters1(d3d11->factory, i, &d3d11->adapter)))
            break;
#endif

         IDXGIAdapter_GetDesc(d3d11->adapter, &desc);

         utf16_to_char_string((const uint16_t*)
               desc.Description, str, sizeof(str));

         RARCH_LOG("[D3D11] Found GPU #%d: \"%s\".\n", i, str);

         gfx_gpu_names_append(&d3d11->gpu_list, str);

         if (i < D3D11_MAX_GPU_COUNT)
            d3d11->adapters[i] = d3d11->adapter;

         i++;
      }

      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D11_API, d3d11->gpu_list);

      /* The device the index was chosen as, wherever the list now
       * puts it */
      gpu_index = video_driver_gpu_index_resolve(GFX_CTX_DIRECT3D11_API,
            gpu_index, d3d11->gpu_list);

      if (0 <= gpu_index && gpu_index < i && gpu_index < D3D11_MAX_GPU_COUNT)
      {
         RARCH_LOG("[D3D11] Using GPU #%d: \"%s\".\n", gpu_index, gfx_gpu_name_at(d3d11->gpu_list, gpu_index));
         d3d11->current_adapter = d3d11->adapters[gpu_index];
         d3d11->adapter         = d3d11->current_adapter;
      }
      else
      {
         RARCH_WARN("[D3D11] Invalid GPU index %d, using first device found.\n", gpu_index);
         d3d11->current_adapter = d3d11->adapters[0];
         d3d11->adapter         = d3d11->current_adapter;
      }
   }

#ifdef D3D11_FRAME_IMPORT
   d3d11_frame_import_init(d3d11);
#endif
   d3d11->views.alpha_value   = 255;
   d3d11->views.shader_active = settings->bools.video_shader_enable;
   d3d11_views_init(d3d11);
   /* Read before the first frame */
   retro_atomic_store_release_int(&d3d11->views.fallback,
         d3d11_views_whole(d3d11, true,
               settings->uints.video_shader_subframes > 1
            && settings->bools.video_scan_subframes) ? 1 : 0);
   d3d11_views_publish(d3d11);
   return d3d11;

error:
   d3d11_gfx_free(d3d11);

#ifdef HAVE_OPENGL
   video_driver_force_fallback("gl");
#elif !defined(__WINRT__)
#ifdef HAVE_OPENGL1
   video_driver_force_fallback("gl1");
#else
   video_driver_force_fallback("gdi");
#endif
#endif

   return NULL;
}

static void d3d11_chain_init_history(d3d11_video_t *d3d11, d3d11_chain_t *c,
      unsigned width, unsigned height)
{
   int i;

   /* TODO/FIXME: Should we init history to max_width/max_height instead ?
    * to prevent out of memory errors happening several frames later
    * and to reduce memory fragmentation */
   for (i = 0; i < c->shader_preset->history_size + 1; i++)
   {
      c->history[i].desc.Width  = width;
      c->history[i].desc.Height = height;
      c->history[i].desc.Format = c->history[0].desc.Format;
      c->history[i].desc.Usage  = c->history[0].desc.Usage;
      d3d11_release_texture(&c->history[i]);
      d3d11_init_texture(d3d11->device, &c->history[i]);
      /* TODO/FIXME: clear texture ?  */
   }
   d3d11->flags &= ~D3D11_ST_FLAG_INIT_HISTORY;
}

/* @c's render targets for a frame of width x height drawn over vp_dims */
/* Whether @sem samples @rt: as Source, as PassOutputN, or as
 * whatever else names it. A texture semantic points at the view it
 * binds (the semantics map's), not at the texture. */
static bool d3d11_semantics_read(const pass_semantics_t *sem,
      const d3d11_texture_t *rt)
{
   const texture_sem_t *t = sem->textures;
   if (!t)
      return false;
   for (; t->stage_mask; t++)
      if (t->texture_data == (const void*)&rt->view)
         return true;
   return false;
}

/* Which render target each offscreen pass of @c draws into
 * (d3d11_chain_init_render_targets()).
 *
 * A pass's output is read by the passes after it up to the last one
 * that samples it (as Source, or as PassOutputN); after that its
 * texture holds nothing anyone reads again this frame. A later pass of
 * the same size, format and mip generation draws into that texture
 * instead of making one of its own, the way a long chain ping-pongs
 * between a few targets: it borrows the owner's d3d11_texture_t
 * (rt_owner), its handle, views and size.
 *
 * What keeps a target of its own:
 * - the last pass, whose output the frame is drawn from;
 * - a pass read through PassFeedback;
 * - a pass whose output is read by itself or an earlier pass, which
 *   reads the last frame's;
 * - every pass while rolling scanline subframes are on, each subframe
 *   drawing a band over what the earlier ones left;
 * - every pass of a chain with fewer than three offscreen passes. */
typedef struct
{
   unsigned last[GFX_MAX_SHADERS];   /* the last pass reading each */
   unsigned busy[GFX_MAX_SHADERS];   /* an owner's: its last reader */
   bool     pinned[GFX_MAX_SHADERS];
   unsigned num_offscreen;           /* 0: nothing shares */
} d3d11_share_plan_t;

/* Who reads each offscreen pass's output, before any target is made */
static void d3d11_chain_plan_reads(const d3d11_chain_t *c,
      d3d11_share_plan_t *plan)
{
   unsigned i, k;
   unsigned passes     = c->shader_preset->passes;
   plan->num_offscreen = passes ? passes - 1 : 0;
   if (c->rt_banded || plan->num_offscreen < 3 || passes > GFX_MAX_SHADERS)
   {
      plan->num_offscreen = 0;
      return;
   }
   for (i = 0; i < plan->num_offscreen; i++)
   {
      plan->last[i]   = i + 1;
      plan->pinned[i] = d3d11_chain_feedback(c, i);
   }
   for (k = 0; k < passes; k++)
   {
      for (i = 0; i < plan->num_offscreen; i++)
      {
         if (     !d3d11_semantics_read(&c->pass[k].semantics,
                     &c->pass[i].rt)
               && !d3d11_semantics_read(&c->pass[k].viewer_semantics,
                     &c->pass[i].rt))
            continue;
         if (i >= k)
            plan->pinned[i] = true;
         else if (k > plan->last[i])
            plan->last[i]   = k;
      }
   }
}

/* Pass @i, its target described, borrows an earlier pass's whose
 * output no pass reads any more by the time it draws: true, the
 * borrowed one taken, when it does; false, nothing taken, when the
 * pass makes its own. */
static bool d3d11_chain_borrow_target(d3d11_chain_t *c,
      unsigned i, d3d11_share_plan_t *plan)
{
   unsigned j;
   d3d11_pass_t *pass = &c->pass[i];
   if (i >= plan->num_offscreen)
      return false;
   plan->busy[i] = plan->last[i];
   if (plan->pinned[i])
      return false;
   for (j = 0; j < i; j++)
   {
      const d3d11_pass_t *owner = &c->pass[j];
      if (     !owner->rt_owner
            && !plan->pinned[j]
            && owner->rt.handle
            && plan->busy[j]          <  i
            && owner->rt.desc.Width     == pass->rt.desc.Width
            && owner->rt.desc.Height    == pass->rt.desc.Height
            && owner->rt.desc.Format    == pass->rt.desc.Format
            && owner->rt.desc.MiscFlags == pass->rt.desc.MiscFlags)
      {
         plan->busy[j]  = plan->last[i];
         pass->rt       = owner->rt;
         pass->rt_owner = j + 1;
         c->rt_shared   = true;
         return true;
      }
   }
   return false;
}

static void d3d11_chain_init_render_targets(d3d11_video_t *d3d11,
      d3d11_chain_t *c, unsigned width, unsigned height, unsigned vp_dims)
{
   size_t i;
   int rot;
   bool last_pass;
   unsigned orig_width  = width;  /* frame size before any pass rescales it */
   unsigned orig_height = height;
   d3d11_share_plan_t share_plan;
   c->mvp_last_pass = d3d11->ubo_values.mvp;
   rot                  = c->upright ? 0
      : video_driver_get_rotation_snapshot();

   /* Each pass's target made or borrowed in turn: a borrowed one let
    * go first, the plan worked out before any is made. */
   for (i = 0; i < c->shader_preset->passes; i++)
      if (c->pass[i].rt_owner)
         d3d11_pass_release_rt(&c->pass[i]);
   c->rt_shared = false;
   d3d11_chain_plan_reads(c, &share_plan);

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
               width = (rot % 2 ? VIDEO_SCALE_H(vp_dims) : VIDEO_SCALE_W(vp_dims)) * pass->fbo.scale_x;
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
               height = (rot % 2 ? VIDEO_SCALE_W(vp_dims) : VIDEO_SCALE_H(vp_dims)) * pass->fbo.scale_y;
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
         width  = rot % 2 ? VIDEO_SCALE_H(vp_dims) : VIDEO_SCALE_W(vp_dims);
         height = rot % 2 ? VIDEO_SCALE_W(vp_dims) : VIDEO_SCALE_H(vp_dims);
      }

      RARCH_DBG("[D3D11] Updating framebuffer size %ux%u.\n", width, height);

	  last_pass = i == (c->shader_preset->passes - 1);


      if (     !last_pass
			|| d3d11_chain_feedback(c, i)
            || (width  != VIDEO_SCALE_W(vp_dims))
            || (height != VIDEO_SCALE_H(vp_dims)))
      {
         c->pass[i].viewport.Width    = width;
         c->pass[i].viewport.Height   = height;
         c->pass[i].viewport.MinDepth = 0.0;
         c->pass[i].viewport.MaxDepth = 1.0;
         c->pass[i].rt.desc.Width     = width;
         c->pass[i].rt.desc.Height    = height;
         c->pass[i].rt.desc.BindFlags = D3D11_BIND_RENDER_TARGET;
         c->pass[i].rt.desc.Format    = glslang_format_to_dxgi(c->pass[i].semantics.format);

		 if (!last_pass)
		 {
			/* mipmap refers to the input of the pass */
		    struct video_shader_pass* nextPass = &c->shader_preset->pass[i + 1];
		    if (nextPass && nextPass->mipmap
		          && !dxgi_format_is_integer(c->pass[i].rt.desc.Format))
		    {
		       c->pass[i].rt.desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
		    }
		 }

         d3d11_release_texture(&c->pass[i].rt);
         if (!d3d11_chain_borrow_target(c, (unsigned)i, &share_plan))
            d3d11_init_texture(d3d11->device, &c->pass[i].rt);

         if (d3d11_chain_feedback(c, i))
         {
            static const float clear_color[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            c->pass[i].feedback.desc = c->pass[i].rt.desc;
            d3d11_release_texture(&c->pass[i].feedback);
            d3d11_init_texture(d3d11->device, &c->pass[i].feedback);
            if (c->pass[i].rt.rt_view)
               d3d11->context->lpVtbl->ClearRenderTargetView(d3d11->context,
                     c->pass[i].rt.rt_view, clear_color);
            if (c->pass[i].feedback.rt_view)
               d3d11->context->lpVtbl->ClearRenderTargetView(d3d11->context,
                     c->pass[i].feedback.rt_view, clear_color);
         }
      }
      else
      {
         c->mvp_last_pass = d3d11->mvp;

		 if (rot % 2)
		 {
			unsigned tmp = width;
			width = height;
			height = tmp;
		 }

         c->pass[i].rt.size_data.x = width;
         c->pass[i].rt.size_data.y = height;
         c->pass[i].rt.size_data.z = 1.0f / width;
         c->pass[i].rt.size_data.w = 1.0f / height;
      }
   }

   d3d11->flags &= ~D3D11_ST_FLAG_RESIZE_RTS;
}

static INLINE void d3d11_wait_for_vblank(d3d11_video_t* d3d11)
{
   IDXGIOutput *pOutput;
   DXGIGetContainingOutput(d3d11->swapChain, &pOutput);
   DXGIWaitForVBlank(pOutput);
   Release(pOutput);
}

static void d3d11_record_free(d3d11_video_t *d3d11)
{
   unsigned i;
   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      Release(d3d11->record.staging[i]);
      d3d11->record.staging[i] = NULL;
   }
   record_ring_reset(&d3d11->record.ring);
   d3d11->record.dims   = 0;
   d3d11->record.enable = false;
}

/* Queues a copy of this frame's back buffer, before it is presented.
 * Starts over when the back buffer changes size or format. */
static bool d3d11_record_capture(d3d11_video_t *d3d11)
{
   D3D11Texture2D back_buffer = NULL;
   D3D11_TEXTURE2D_DESC desc;
   unsigned i, dims;
   int slot;
   unsigned made              = 0;

   d3d11->swapChain->lpVtbl->GetBuffer(d3d11->swapChain, 0,
         uuidof(ID3D11Texture2D), (void**)&back_buffer);
   if (!back_buffer)
      return false;
   back_buffer->lpVtbl->GetDesc(back_buffer, &desc);
   dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);

   if (     !d3d11->record.enable
         || d3d11->record.dims   != dims
         || d3d11->record.format != desc.Format)
      d3d11_record_free(d3d11);

   for (i = 0; i < RECORD_RING_SLOTS; i++)
      if (d3d11->record.staging[i])
         made |= 1u << i;
   /* A screenshot needs just one staging texture: they are made as a
    * recording comes to need them. */
   if (     (slot = record_ring_slot(&d3d11->record.ring, 0, made)) >= 0
         && !d3d11->record.staging[slot])
   {
      desc.Usage          = D3D11_USAGE_STAGING;
      desc.BindFlags      = 0;
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      desc.MiscFlags      = 0;
      if (FAILED(d3d11->device->lpVtbl->CreateTexture2D(d3d11->device,
                  &desc, NULL, &d3d11->record.staging[slot])))
      {
         RARCH_ERR("[D3D11] Recording staging texture failed.\n");
         d3d11->record.staging[slot] = NULL;
         slot                       = -1;
      }
      else
      {
         d3d11->record.dims   = dims;
         d3d11->record.format = desc.Format;
         d3d11->record.enable = true;
      }
   }
   if (slot >= 0)
   {
      d3d11->context->lpVtbl->CopyResource(d3d11->context,
            (D3D11Resource)d3d11->record.staging[slot],
            (D3D11Resource)back_buffer);
      record_ring_shown(&d3d11->record.ring, slot);
   }
   Release(back_buffer);
   return slot >= 0;
}

/* A screenshot under way (read_viewport_begin): the visible part of its
 * frame, on its way into a texture of its own. The thread of the driver
 * asks for the rows and gives them back; who encodes them reads them. */
typedef struct d3d11_screenshot
{
   d3d11_video_t *driver;
   D3D11Texture2D staging;
   D3D11_MAPPED_SUBRESOURCE map;
   uint8_t *converted;           /* of a format no PNG is made from */
   DXGI_FORMAT format;
   unsigned dims;
   float paper_white, max_nits, min_nits;
   bool failed;
} d3d11_screenshot_t;

/* The part of the back buffer that the viewport shows, before Present */
static void d3d11_screenshot_capture(d3d11_video_t *d3d11,
      d3d11_screenshot_t *shot)
{
   D3D11Texture2D back_buffer = NULL;
   D3D11_TEXTURE2D_DESC desc;
   D3D11_BOX box;
   int left, top, right, bottom;

   d3d11->swapChain->lpVtbl->GetBuffer(d3d11->swapChain, 0,
         uuidof(ID3D11Texture2D), (void**)&back_buffer);
   if (!back_buffer)
      return;
   back_buffer->lpVtbl->GetDesc(back_buffer, &desc);
   left   = MAX(VIDEO_POS_X(d3d11->vp.pos), 0);
   top    = MAX(VIDEO_POS_Y(d3d11->vp.pos), 0);
   right  = MIN(VIDEO_POS_X(d3d11->vp.pos)
         + (int)VIDEO_SCALE_W(d3d11->vp.dims), (int)desc.Width);
   bottom = MIN(VIDEO_POS_Y(d3d11->vp.pos)
         + (int)VIDEO_SCALE_H(d3d11->vp.dims), (int)desc.Height);
   if (right > left && bottom > top)
   {
      desc.Width          = (UINT)(right - left);
      desc.Height         = (UINT)(bottom - top);
      desc.MipLevels      = 1;
      desc.ArraySize      = 1;
      desc.Usage          = D3D11_USAGE_STAGING;
      desc.BindFlags      = 0;
      /* R,G,B,A is swapped in it */
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags      = 0;
      box.left            = (UINT)left;
      box.top             = (UINT)top;
      box.front           = 0;
      box.right           = (UINT)right;
      box.bottom          = (UINT)bottom;
      box.back            = 1;
      if (SUCCEEDED(d3d11->device->lpVtbl->CreateTexture2D(d3d11->device,
                  &desc, NULL, &shot->staging)))
      {
         d3d11->context->lpVtbl->CopySubresourceRegion(d3d11->context,
               (D3D11Resource)shot->staging, 0, 0, 0, 0,
               (D3D11Resource)back_buffer, 0, &box);
         shot->format = desc.Format;
         shot->dims   = VIDEO_SCALE_PACK(desc.Width, desc.Height);
      }
   }
   Release(back_buffer);
}

/* Under the wrapper the main thread does not wait for this, or for the
 * release: it may be in a core that has the context. */
static bool d3d11_screenshot_poll(void *handle, bool block)
{
   d3d11_screenshot_t *shot = (d3d11_screenshot_t*)handle;
   d3d11_video_t *d3d11     = shot->driver;
   HRESULT hr;
   if (shot->map.pData || shot->failed)
      return true;
   if (d3d11->hw_v2.active)
      d3d11_turns_enter(&d3d11->hw_v2.lock);
   hr = d3d11->context->lpVtbl->Map(d3d11->context,
         (D3D11Resource)shot->staging, 0, D3D11_MAP_READ_WRITE,
         block ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &shot->map);
   if (d3d11->hw_v2.active)
      d3d11_turns_leave(&d3d11->hw_v2.lock);
   if (SUCCEEDED(hr))
      return true;
   shot->map.pData = NULL;
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      return false;
   RARCH_ERR("[D3D11] Screenshot staging map failed: 0x%08lx.\n",
         (unsigned long)hr);
   shot->failed = true;
   return true;
}

static const void *d3d11_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   d3d11_screenshot_t *shot = (d3d11_screenshot_t*)handle;
   uint8_t *rows            = (uint8_t*)shot->map.pData;
   *pitch                   = (ptrdiff_t)shot->map.RowPitch;
   return rows ? dxgi_screenshot_rows(rows, pitch, &shot->format, shot->dims,
         shot->paper_white, &shot->converted) : NULL;
}

#ifdef HAVE_DXGI_HDR
static bool d3d11_screenshot_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   d3d11_screenshot_t *shot = (d3d11_screenshot_t*)handle;
   const uint8_t *rows      = (const uint8_t*)shot->map.pData;
   if (rows)
      dxgi_screenshot_rows_hdr(rgb, rows, shot->map.RowPitch, shot->format,
            shot->dims, shot->max_nits, shot->min_nits, meta);
   return rows != NULL;
}
#endif

static void d3d11_screenshot_release(void *handle)
{
   d3d11_screenshot_t *shot = (d3d11_screenshot_t*)handle;
   d3d11_video_t *d3d11     = shot->driver;
   if (shot->map.pData)
   {
      if (d3d11->hw_v2.active)
         d3d11_turns_enter(&d3d11->hw_v2.lock);
      d3d11->context->lpVtbl->Unmap(d3d11->context,
            (D3D11Resource)shot->staging, 0);
      if (d3d11->hw_v2.active)
         d3d11_turns_leave(&d3d11->hw_v2.lock);
   }
   Release(shot->staging);
   free(shot->converted);
   free(shot);
}

static bool d3d11_gfx_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   d3d11_screenshot_t *shot;

   if (     !d3d11
         || !(shot = (d3d11_screenshot_t*)calloc(1, sizeof(*shot))))
      return false;

   shot->driver = d3d11;
   d3d11->shot  = shot;
   video_driver_cached_frame();
   d3d11->shot  = NULL;
   if (!shot->staging)
   {
      d3d11_screenshot_release(shot);
      return false;
   }

   rb->handle       = shot;
   rb->release      = d3d11_screenshot_release;
   rb->dims         = shot->dims;
   rb->holds_driver = true;
   rb->poll         = d3d11_screenshot_poll;
   rb->wait         = d3d11_screenshot_wait;
   rb->wait_hdr     = NULL;
#ifdef HAVE_DXGI_HDR
   shot->paper_white = d3d11->hdr.ubo_values.paper_white_nits;
   shot->max_nits    = d3d11->hdr.max_output_nits;
   shot->min_nits    = d3d11->hdr.min_output_nits;
   if (     hdr
         && (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && dxgi_screenshot_is_hdr(shot->format))
   {
      rb->wait     = NULL;
      rb->wait_hdr = d3d11_screenshot_wait_hdr;
   }
#else
   (void)hdr;
#endif
   return true;
}

/* Copies the current backbuffer into the retained texture, creating or
 * resizing that texture to match the swapchain when it does not. */
static void d3d11_retain_backbuffer(d3d11_video_t *d3d11)
{
   D3D11Texture2D back_buffer = NULL;
   D3D11_TEXTURE2D_DESC desc;

   d3d11->swapChain->lpVtbl->GetBuffer(d3d11->swapChain, 0,
         uuidof(ID3D11Texture2D), (void**)&back_buffer);
   if (!back_buffer)
      return;
   back_buffer->lpVtbl->GetDesc(back_buffer, &desc);

   if (     !d3d11->retained
         || d3d11->retained_dims != VIDEO_SCALE_PACK(desc.Width,
               desc.Height))
   {
      Release(d3d11->retained);
      d3d11->retained        = NULL;
      desc.BindFlags         = 0;
      desc.MiscFlags         = 0;
      desc.CPUAccessFlags    = 0;
      desc.Usage             = D3D11_USAGE_DEFAULT;
      d3d11->device->lpVtbl->CreateTexture2D(d3d11->device, &desc, NULL,
            &d3d11->retained);
      d3d11->retained_dims   = VIDEO_SCALE_PACK(desc.Width, desc.Height);
   }

   if (d3d11->retained)
      d3d11->context->lpVtbl->CopyResource(d3d11->context,
            (D3D11Resource)d3d11->retained, (D3D11Resource)back_buffer);
   Release(back_buffer);
}

/* Replays the group the retaining frame made: its light presents, then
 * its dark ones, so BFI keeps its strobe pattern through a repeat. Each
 * present waits on the frame latency object as frame() does, so the
 * cadence comes from the swapchain when it can. Returns swaps made. */
/* --- libretro_d3d11.h version 2 ----------------------------------------
 *
 * The immediate context is shared with the core by taking turns. Only
 * two of this driver's entry points can run while the core is running:
 * the frame, and the repeat of the last one; and a screenshot's poll and
 * release and a recording's read, which take the lock themselves. Everything else reaches the
 * video thread as a command the main thread waits for, and the main
 * thread is not inside the core while it waits - the core may not hold
 * the lock across a return from retro_run. So those two take the lock,
 * and nothing else needs to. */

static void d3d11_hw_v2_enter(d3d11_video_t *d3d11)
{
   if (!d3d11->hw_v2.active)
      return;
   d3d11_turns_enter(&d3d11->hw_v2.lock);
   d3d11->hw_v2.frontend_used = true;
}

static void d3d11_hw_v2_leave(d3d11_video_t *d3d11)
{
   if (d3d11->hw_v2.active)
      d3d11_turns_leave(&d3d11->hw_v2.lock);
}

/* The frame blocks in places that do not touch the context at all -
 * the waitable swapchain's latency wait, the wait for vertical blank -
 * and holding the lock through those keeps the core off the context for
 * most of a refresh, every refresh: a core that needs six milliseconds
 * of a sixteen millisecond frame was held to 48 fps by them. The lock is
 * given up around such a wait and taken again after it. What the core
 * does to the pipeline state meanwhile does not matter where these are
 * used: before the frame has bound anything, or after it has issued its
 * last draw. With no wrapper in front the frame runs on the core's
 * thread inside the core's own lock, and giving up one level of a
 * recursive lock there changes nothing, as it should. */
static void d3d11_hw_v2_yield_begin(d3d11_video_t *d3d11)
{
   if (d3d11->hw_v2.active)
      d3d11_turns_leave(&d3d11->hw_v2.lock);
}

static void d3d11_hw_v2_yield_end(d3d11_video_t *d3d11)
{
   if (!d3d11->hw_v2.active)
      return;
   d3d11_turns_enter(&d3d11->hw_v2.lock);
   d3d11->hw_v2.frontend_used = true;
}

/* ID3D10Multithread, which a D3D11 immediate context has answered for
 * since Windows 7. Declared here to the extent it is used. */
typedef struct d3d11_mt d3d11_mt_t;
typedef struct
{
   HRESULT (STDMETHODCALLTYPE *QueryInterface)(d3d11_mt_t*, REFIID, void**);
   ULONG   (STDMETHODCALLTYPE *AddRef)(d3d11_mt_t*);
   ULONG   (STDMETHODCALLTYPE *Release)(d3d11_mt_t*);
   void    (STDMETHODCALLTYPE *Enter)(d3d11_mt_t*);
   void    (STDMETHODCALLTYPE *Leave)(d3d11_mt_t*);
   BOOL    (STDMETHODCALLTYPE *SetMultithreadProtected)(d3d11_mt_t*, BOOL);
   BOOL    (STDMETHODCALLTYPE *GetMultithreadProtected)(d3d11_mt_t*);
} d3d11_mt_vtbl_t;
struct d3d11_mt { const d3d11_mt_vtbl_t *lpVtbl; };

/* Present is the one blocking call in the frame that does touch the
 * context. With the runtime's multithread protection on, the runtime
 * serialises it against the core's calls itself, for as long as it
 * actually needs the context and no longer, and the lock can be given up
 * around it too. Without it, Present stays under the lock. */
static void d3d11_hw_v2_protect_context(d3d11_video_t *d3d11)
{
   static const GUID iid_mt = { 0x9b7e4e00, 0x342c, 0x4106,
      { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } };
   d3d11_mt_t *mt = NULL;
   d3d11->hw_v2.present_unlocked = false;
   if (     FAILED(d3d11->context->lpVtbl->QueryInterface(d3d11->context,
               RETRO_GUID_REF(iid_mt), (void**)&mt))
         || !mt)
      return;
   mt->lpVtbl->SetMultithreadProtected(mt, TRUE);
   d3d11->hw_v2.present_unlocked = mt->lpVtbl->GetMultithreadProtected(mt) ? true : false;
   mt->lpVtbl->Release(mt);
}

static bool d3d11_hw_v2_lock_context(void *data)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   bool used;
   /* With no wrapper in front the frontend is this thread and never
    * waits. */
   d3d11_turns_enter(&d3d11->hw_v2.lock);
   used                       = d3d11->hw_v2.frontend_used;
   d3d11->hw_v2.frontend_used = false;
   return used;
}

static void d3d11_hw_v2_unlock_context(void *data)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   d3d11_turns_leave(&d3d11->hw_v2.lock);
}

/* No threaded wrapper in front: the frame that follows, inside
 * video_refresh, reads this. The reference is dropped there. */
static void d3d11_hw_v2_set_texture(void *data, ID3D11Texture2D *texture)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (texture)
      texture->lpVtbl->AddRef(texture);
   Release(d3d11->hw_v2.texture);
   d3d11->hw_v2.texture = texture;
}

/* Version 3 with no wrapper in front: the frame reads the texture inside
 * video_refresh, so there is one sync index and nothing to wait for. */
static unsigned d3d11_hw_v2_get_sync_index(void *data)      { (void)data; return 0; }
static unsigned d3d11_hw_v2_get_sync_index_mask(void *data) { (void)data; return 1; }
static void     d3d11_hw_v2_wait_sync_index(void *data)     { (void)data; }

/* The repeat of the last frame waits for the display exactly as the
 * frame does, and with a core slower than the display it runs on every
 * refresh the frame does not: at 120 Hz under a 60 fps core that is
 * every other one. It gives the lock up around its waits as the frame
 * does (d3d11_hw_v2_yield_begin). */
/* Every present of the swapchain, with Driver Pacing's markers
 * around it: the frame's own, or one out of band on the same frame */
static void d3d11_present(d3d11_video_t *d3d11, unsigned sync_interval,
      unsigned flags)
{
   d3d_driver_pacing_present_begin(&d3d11->driver_pacing, d3d11->device);
   DXGIPresent(d3d11->swapChain, sync_interval, flags);
   d3d_driver_pacing_present_end(&d3d11->driver_pacing, d3d11->device);
}

/* A frame's turn on the latency object (dxgi_latency_wait). @block waits
 * for the last frame to be off the GPU; a fast-forward stays one ahead
 * of it, which has the CPU and the GPU at work on different frames. */
static void d3d11_latency_wait(d3d11_video_t *d3d11, bool block)
{
   if (!(d3d11->flags & D3D11_ST_FLAG_WAITABLE_SWAPCHAINS))
      return;
   d3d11_hw_v2_yield_begin(d3d11);
   dxgi_latency_wait(d3d11->frameLatencyWaitableObject,
         &d3d11->latency_owed, block ? 0 : 1);
   d3d11_hw_v2_yield_end(d3d11);
}

static unsigned d3d11_present_last_body(void *data);

static unsigned d3d11_present_last(void *data)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   unsigned ret;
   if (!d3d11)
      return 0;
   d3d11_hw_v2_enter(d3d11);
   ret = d3d11_present_last_body(data);
   d3d11_hw_v2_leave(d3d11);
   return ret;
}

static unsigned d3d11_present_last_body(void *data)
{
   unsigned i;
   unsigned done          = 0;
   d3d11_video_t *d3d11   = (d3d11_video_t*)data;
   D3D11DeviceContext context;
   unsigned present_flags;

   if (!d3d11 || !d3d11->retained || !d3d11->swapChain)
      return 0;

   context       = d3d11->context;
   present_flags = (d3d11->flags & D3D11_ST_FLAG_HAS_ALLOW_TEARING)
         && !d3d11->swap_interval ? DXGI_PRESENT_ALLOW_TEARING : 0;

   for (i = 0; i < d3d11->retained_light; i++)
   {
      D3D11Texture2D back_buffer = NULL;
      D3D11_TEXTURE2D_DESC desc;

      d3d11_latency_wait(d3d11, true);

      d3d11->swapChain->lpVtbl->GetBuffer(d3d11->swapChain, 0,
            uuidof(ID3D11Texture2D), (void**)&back_buffer);
      if (!back_buffer)
      {
         DXGI_LATENCY_UNUSED(d3d11->latency_owed);
         return done;
      }
      back_buffer->lpVtbl->GetDesc(back_buffer, &desc);
      if (d3d11->retained_dims != VIDEO_SCALE_PACK(desc.Width,
               desc.Height))
      {
         Release(back_buffer);
         DXGI_LATENCY_UNUSED(d3d11->latency_owed);
         return done;
      }
      context->lpVtbl->CopyResource(context,
            (D3D11Resource)back_buffer, (D3D11Resource)d3d11->retained);
      Release(back_buffer);
      if (d3d11->hw_v2.present_unlocked)
         d3d11_hw_v2_yield_begin(d3d11);
      d3d11_present(d3d11, d3d11->swap_interval, present_flags);
      if (d3d11->hw_v2.present_unlocked)
         d3d11_hw_v2_yield_end(d3d11);
      done++;
   }

   for (i = 0; i < d3d11->retained_dark; i++)
   {
      D3D11Texture2D back_buffer  = NULL;
      D3D11RenderTargetView rtv   = NULL;

      d3d11_latency_wait(d3d11, true);

      d3d11->swapChain->lpVtbl->GetBuffer(d3d11->swapChain, 0,
            uuidof(ID3D11Texture2D), (void**)&back_buffer);
      if (!back_buffer)
      {
         DXGI_LATENCY_UNUSED(d3d11->latency_owed);
         return done;
      }
      d3d11->device->lpVtbl->CreateRenderTargetView(d3d11->device,
            (D3D11Resource)back_buffer, NULL, &rtv);
      Release(back_buffer);
      if (!rtv)
      {
         DXGI_LATENCY_UNUSED(d3d11->latency_owed);
         return done;
      }
      context->lpVtbl->OMSetRenderTargets(context, 1, &rtv, NULL);
      context->lpVtbl->ClearRenderTargetView(context, rtv, d3d11->clearcolor);
      if (d3d11->hw_v2.present_unlocked)
         d3d11_hw_v2_yield_begin(d3d11);
      d3d11_present(d3d11, d3d11->swap_interval, present_flags);
      if (d3d11->hw_v2.present_unlocked)
         d3d11_hw_v2_yield_end(d3d11);
      Release(rtv);
      done++;
   }
   return done;
}

/* The display timestamp of the most recent present, from DXGI's frame
 * statistics, converted to the QPC-based clock cpu_features_get_time_usec()
 * keeps on Windows. 0 when the swapchain cannot say (windowed blit
 * model, or statistics disjoint after a mode change). */
/* The vblank the most recent present went out on, for display pacing.
 * The swapchain's statistics say so only while they describe that
 * present: a present made with sync interval 0, tearing allowed, is on
 * no vblank, and leaves them at the last one that was - a time the
 * presenter would step forward by a rounded period, drifting off the
 * display's grid the longer it stays. Then, and whenever the statistics
 * cannot be had, the compositor's own last vblank, as the Vulkan
 * driver reads it on Windows. */
static unsigned d3d11_driver_pacing_set(void *data, unsigned mode)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11)
      return VIDEO_DRIVER_PACING_REASON_DRIVER;
   return d3d_driver_pacing_set(&d3d11->driver_pacing, d3d11->device, mode);
}

static bool d3d11_driver_pacing_wait(void *data, uint64_t frame_id,
      uint64_t next_id, unsigned max_wait_us)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11)
      return false;
   (void)next_id;
   return d3d_driver_pacing_wait(&d3d11->driver_pacing, d3d11->device,
         frame_id, max_wait_us);
}

static void d3d11_driver_pacing_mark(void *data, uint64_t frame_id,
      unsigned marker)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11)
      return;
   d3d_driver_pacing_mark(&d3d11->driver_pacing, d3d11->device,
         frame_id, marker);
}

static bool d3d11_present_immediate(void *data)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   /* as d3d11_gfx_frame() chooses DXGI_PRESENT_ALLOW_TEARING */
   if (     !d3d11
         || !(d3d11->flags & D3D11_ST_FLAG_HAS_ALLOW_TEARING)
         ||  (d3d11->flags & D3D11_ST_FLAG_VSYNC))
      return false;
#if !defined(__WINRT__) && !defined(_XBOX)
   /* ...and it tears only past the compositor: of the output the
    * window is on now */
#ifdef HAVE_D3DKMT
   if (d3d11->flips_generation != win32_d3dkmt_generation())
   {
      d3d11->flips_generation = win32_d3dkmt_generation();
      d3d11->flags           &= ~D3D11_ST_FLAG_FLIPS_ASKED;
   }
#endif
   if (!(d3d11->flags & D3D11_ST_FLAG_FLIPS_ASKED))
   {
      d3d11->flags |=  D3D11_ST_FLAG_FLIPS_ASKED;
      if (dxgi_chain_flips_fullscreen(d3d11->swapChain))
         d3d11->flags |=  D3D11_ST_FLAG_FLIPS_FULLSCREEN;
      else
         d3d11->flags &= ~D3D11_ST_FLAG_FLIPS_FULLSCREEN;
   }
   return (d3d11->flags & D3D11_ST_FLAG_FLIPS_FULLSCREEN) != 0;
#else
   return true;
#endif
}

static retro_time_t d3d11_get_last_present_time(void *data)
{
   DXGI_FRAME_STATISTICS stats;
   UINT last_present    = 0;
   static LARGE_INTEGER freq;
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;

   if (!d3d11 || !d3d11->swapChain)
      return 0;
   if (     SUCCEEDED(d3d11->swapChain->lpVtbl->GetFrameStatistics(
               d3d11->swapChain, &stats))
         && SUCCEEDED(d3d11->swapChain->lpVtbl->GetLastPresentCount(
               d3d11->swapChain, &last_present))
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

static void d3d11_frame_mem_free(void *data, uintptr_t id)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   unsigned i = (unsigned)(id - 1);
   if (!d3d11 || !id || id > D3D11_FRAME_MEM_MAX || !d3d11->frame_mem[i].texture)
      return;
   if (d3d11->frame_mem[i].valid)
   {
      if (retro_atomic_load_acquire_int(&d3d11->frame_mem[i].cache_exposed))
         video_driver_cached_frame_retire();
      d3d11->context->lpVtbl->Unmap(d3d11->context,
            (D3D11Resource)d3d11->frame_mem[i].texture, 0);
   }
   Release(d3d11->frame_mem[i].texture);
   d3d11->frame_mem[i].texture = NULL;
   d3d11->frame_mem[i].valid = false;
}

static void *d3d11_frame_mem_alloc(void *data, size_t size, uintptr_t *id,
      bool *cached, unsigned *pitch_align)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   D3D11_TEXTURE2D_DESC desc;
   unsigned i, edge = 1, width, height, bpp;
   /* The stock renderer already avoids a GPU copy. Use staging only when
    * a history preset needs that copy regardless of the CPU upload path. */
   if (!d3d11 || !d3d11->context || !size
         || !d3d11->chain.shader_preset || !d3d11->chain.shader_preset->history_size
         || (d3d11->flags & D3D11_ST_FLAG_HW_IFACE_ENABLE)
         || (d3d11->format != DXGI_FORMAT_B8G8R8X8_UNORM
            && d3d11->format != DXGI_FORMAT_B5G6R5_UNORM))
      return NULL;
   bpp = dxgi_format_bytes(d3d11->format);
   while ((uint64_t)edge * edge * bpp < size && edge < 16384)
      edge <<= 1;
   if ((uint64_t)edge * edge * bpp < size)
      return NULL;
   width = d3d11->chain.history[0].desc.Format == d3d11->format
      ? d3d11->chain.history[0].desc.Width : 0;
   if (!width || width > 16384
         || size / ((size_t)width * bpp)
            + (size % ((size_t)width * bpp) != 0) > 16384)
      width = edge;
   height = (unsigned)(size / ((size_t)width * bpp)
         + (size % ((size_t)width * bpp) != 0));
   for (i = 0; i < D3D11_FRAME_MEM_MAX; i++)
      if (!d3d11->frame_mem[i].texture)
         break;
   if (i == D3D11_FRAME_MEM_MAX)
      return NULL;
   retro_atomic_int_init(&d3d11->frame_mem[i].cache_exposed, 0);
   memset(&desc, 0, sizeof(desc));
   desc.Width = width;
   desc.Height = height;
   desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
   desc.Format = d3d11->format;
   desc.Usage = D3D11_USAGE_STAGING;
   desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
   if (FAILED(d3d11->device->lpVtbl->CreateTexture2D(d3d11->device,
               &desc, NULL, &d3d11->frame_mem[i].texture)))
      return NULL;
   if (FAILED(d3d11->context->lpVtbl->Map(d3d11->context,
               (D3D11Resource)d3d11->frame_mem[i].texture, 0,
               D3D11_MAP_READ_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT,
               &d3d11->frame_mem[i].mapped)))
   {
      d3d11_frame_mem_free(d3d11, (uintptr_t)i + 1);
      return NULL;
   }
   d3d11->frame_mem[i].valid = true;
   if (     !d3d11->frame_mem[i].mapped.pData
         || ((uintptr_t)d3d11->frame_mem[i].mapped.pData & 15)
         || d3d11->frame_mem[i].mapped.RowPitch < width * bpp
         || d3d11->frame_mem[i].mapped.RowPitch > (size_t)-1 / height)
   {
      d3d11_frame_mem_free(d3d11, (uintptr_t)i + 1);
      return NULL;
   }
   d3d11->frame_mem[i].width = width;
   d3d11->frame_mem[i].height = height;
   d3d11->frame_mem[i].format = d3d11->format;
   *pitch_align = d3d11->frame_mem[i].mapped.RowPitch;
   *cached = true;
   *id = (uintptr_t)i + 1;
   return d3d11->frame_mem[i].mapped.pData;
}

static bool d3d11_frame_mem_ready(void *data, uintptr_t id)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   unsigned i = (unsigned)(id - 1);
   if (!d3d11 || !id || id > D3D11_FRAME_MEM_MAX || !d3d11->frame_mem[i].texture)
      return false;
   if (!d3d11->frame_mem[i].valid)
   {
      if (FAILED(d3d11->context->lpVtbl->Map(d3d11->context,
                  (D3D11Resource)d3d11->frame_mem[i].texture, 0,
                  D3D11_MAP_READ_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT,
                  &d3d11->frame_mem[i].mapped)))
         return false;
      d3d11->frame_mem[i].valid = true;
   }
   return true;
}

static bool d3d11_frame_mem_map(void *data, uintptr_t id,
      video_frame_memory_t *mapping)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   unsigned i = (unsigned)(id - 1);
   if (!d3d11 || !id || id > D3D11_FRAME_MEM_MAX || !d3d11->frame_mem[i].valid)
      return false;
   mapping->cache_exposed = &d3d11->frame_mem[i].cache_exposed;
   mapping->data = d3d11->frame_mem[i].mapped.pData;
   mapping->pitch = d3d11->frame_mem[i].mapped.RowPitch;
   mapping->width = d3d11->frame_mem[i].width;
   mapping->height = d3d11->frame_mem[i].height;
   if (mapping->pitch > (size_t)-1 / mapping->height)
      return false;
   mapping->size = mapping->pitch * (mapping->height - 1)
      + (size_t)mapping->width * dxgi_format_bytes(d3d11->frame_mem[i].format);
   mapping->format = d3d11->frame_mem[i].format == DXGI_FORMAT_B8G8R8X8_UNORM
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
   return mapping->data && !((uintptr_t)mapping->data & 15);
}

static bool d3d11_frame_mem_push(d3d11_video_t *d3d11,
      D3D11DeviceContext ctx, const void *frame, unsigned width,
      unsigned height, unsigned pitch)
{
   unsigned i;
   d3d11_texture_t *hist = &d3d11->chain.history[0];
   if (!frame || !width || !height || !pitch || !hist->handle
         || !d3d11->chain.shader_preset || !d3d11->chain.shader_preset->history_size
         || hist->desc.Format != d3d11->format
         || hist->desc.Width != width || hist->desc.Height != height)
      return false;
   for (i = 0; i < D3D11_FRAME_MEM_MAX; i++)
   {
      uintptr_t base, src = (uintptr_t)frame;
      size_t off, size;
      unsigned bpp, x, y;
      D3D11_BOX box;
      bool exposed;
      if (!d3d11->frame_mem[i].valid
            || d3d11->frame_mem[i].format != d3d11->format
            || d3d11->frame_mem[i].mapped.RowPitch != pitch)
         continue;
      base = (uintptr_t)d3d11->frame_mem[i].mapped.pData;
      bpp = dxgi_format_bytes(d3d11->format);
      size = (size_t)pitch * (d3d11->frame_mem[i].height - 1)
         + (size_t)d3d11->frame_mem[i].width * bpp;
      if (src < base || src - base >= size)
         continue;
      off = (size_t)(src - base);
      if (off % pitch % bpp)
         return false;
      x = (unsigned)(off % pitch / bpp);
      y = (unsigned)(off / pitch);
      if (x >= d3d11->frame_mem[i].width || width > d3d11->frame_mem[i].width - x
            || height > d3d11->frame_mem[i].height - y)
         return false;
      exposed = retro_atomic_load_acquire_int(&d3d11->frame_mem[i].cache_exposed) != 0;
      if (exposed && !video_driver_cached_frame_try_retire((const void*)base, size))
         return false;
      box.left = x; box.top = y; box.front = 0;
      box.right = x + width; box.bottom = y + height; box.back = 1;
      ctx->lpVtbl->Unmap(ctx, (D3D11Resource)d3d11->frame_mem[i].texture, 0);
      d3d11->frame_mem[i].valid = false;
      if (exposed)
         retro_atomic_store_release_int(&d3d11->frame_mem[i].cache_exposed, 0);
      ctx->lpVtbl->CopySubresourceRegion(ctx, (D3D11Resource)hist->handle,
            0, 0, 0, 0, (D3D11Resource)d3d11->frame_mem[i].texture, 0, &box);
      return true;
   }
   return false;
}

/* The view to draw a version 3 core's texture through. A core rotates a
 * few textures, so a view per texture is made once and found again. */
/* Writes a software frame into sw_direct's texture, made or remade at
 * its size first. False when it can't be: the frame takes the staging
 * path instead. */
static bool d3d11_sw_direct_upload(d3d11_video_t *d3d11,
      D3D11DeviceContext ctx, unsigned width, unsigned height,
      unsigned pitch, const void *frame)
{
   D3D11_MAPPED_SUBRESOURCE mapped;
   d3d11_texture_t *tex = &d3d11->sw_direct.texture;

   if (     !tex->handle
         || tex->desc.Width        != width
         || tex->desc.Height       != height
         || d3d11->sw_direct.format != d3d11->format)
   {
      GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
      d3d11_release_texture(tex);
      memset(tex, 0, sizeof(*tex));
      tex->desc.Width          = width;
      tex->desc.Height         = height;
      tex->desc.Format         = d3d11->format;
      tex->desc.Usage          = D3D11_USAGE_DYNAMIC;
      d3d11->sw_direct.format  = d3d11->format;
      if (     !d3d11_init_texture_ex(d3d11->device, tex, false)
            || !tex->view)
      {
         d3d11_release_texture(tex);
         memset(tex, 0, sizeof(*tex));
         return false;
      }
   }

   if (FAILED(ctx->lpVtbl->Map(ctx, (D3D11Resource)tex->handle, 0,
               D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      return false;
   dxgi_copy(width, height, d3d11->format, pitch, frame,
         tex->desc.Format, mapped.RowPitch, mapped.pData);
   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)tex->handle, 0);
   return true;
}

/* The lent slots go, unmapped first. A cached frame may point into a
 * mapped one, so it is retired before the memory goes. */
static void d3d11_sw_lend_release(d3d11_video_t *d3d11)
{
   unsigned i;
   if (d3d11->sw_lend.mapped_bits)
      video_driver_cached_frame_retire();
   for (i = 0; i < D3D11_SW_LEND_SLOTS; i++)
   {
      if (d3d11->sw_lend.mapped_bits & (1u << i))
         d3d11->context->lpVtbl->Unmap(d3d11->context,
               (D3D11Resource)d3d11->sw_lend.staging[i], 0);
      Release(d3d11->sw_lend.staging[i]);
      d3d11->sw_lend.staging[i] = NULL;
   }
   d3d11->sw_lend.mapped_bits = 0;
   d3d11->sw_lend.dims        = 0;
   d3d11->sw_lend.last        = 0;
}

/* Lends the core a staging slot to render its frame into. Only where
 * the frame can go into chain.history[0] by a copy on the GPU - the
 * texture at the frame's size and in the frame's format - and only for
 * a slot the GPU is done copying from: one still busy is passed over
 * and none is ever waited for; the core then renders into its own
 * buffer this once. Declined too when the slot's row pitch is not the
 * frame's tight pitch, as cores tend to ignore fb->pitch. */
static bool d3d11_get_current_software_framebuffer(void *data,
      struct retro_framebuffer *fb)
{
   d3d11_video_t   *d3d11 = (d3d11_video_t*)data;
   d3d11_texture_t *hist;
   unsigned bpp, dims, k;

   if (     !d3d11 || !fb || !d3d11->context
         || (d3d11->flags & D3D11_ST_FLAG_HW_IFACE_ENABLE)
         || (     d3d11->format != DXGI_FORMAT_B8G8R8X8_UNORM
               && d3d11->format != DXGI_FORMAT_B5G6R5_UNORM))
      return false;
   hist = &d3d11->chain.history[0];
   bpp  = dxgi_format_bytes(d3d11->format);
   dims = VIDEO_SCALE_PACK(fb->width, fb->height);
   /* The loan is the size asked for, which history[0] need not be: a
    * core may push a window inside it, history[0] at the window's size */
   if (     !hist->handle
         || hist->desc.Format != d3d11->format)
      return false;

   if (     d3d11->sw_lend.dims   != dims
         || d3d11->sw_lend.format != d3d11->format)
   {
      D3D11_TEXTURE2D_DESC desc = hist->desc;
      d3d11_sw_lend_release(d3d11);
      desc.Width              = fb->width;
      desc.Height             = fb->height;
      desc.MipLevels          = 1;
      desc.ArraySize          = 1;
      desc.SampleDesc.Count   = 1;
      desc.SampleDesc.Quality = 0;
      desc.BindFlags          = 0;
      desc.MiscFlags          = 0;
      desc.Usage              = D3D11_USAGE_STAGING;
      /* Read as well: a core may read back what it rendered */
      desc.CPUAccessFlags     = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      for (k = 0; k < D3D11_SW_LEND_SLOTS; k++)
      {
         d3d11->device->lpVtbl->CreateTexture2D(d3d11->device, &desc,
               NULL, &d3d11->sw_lend.staging[k]);
         if (!d3d11->sw_lend.staging[k])
         {
            d3d11_sw_lend_release(d3d11);
            return false;
         }
      }
      d3d11->sw_lend.dims   = dims;
      d3d11->sw_lend.format = d3d11->format;
   }

   for (k = 1; k < D3D11_SW_LEND_SLOTS; k++)
   {
      unsigned slot = (d3d11->sw_lend.last + k) % D3D11_SW_LEND_SLOTS;
      unsigned bit  = 1u << slot;
      if (!(d3d11->sw_lend.mapped_bits & bit))
      {
         if (FAILED(d3d11->context->lpVtbl->Map(d3d11->context,
                     (D3D11Resource)d3d11->sw_lend.staging[slot], 0,
                     D3D11_MAP_READ_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT,
                     &d3d11->sw_lend.mapped[slot])))
            continue;
         d3d11->sw_lend.mapped_bits |= bit;
      }
      if (d3d11->sw_lend.mapped[slot].RowPitch != fb->width * bpp)
         return false;
      fb->data         = d3d11->sw_lend.mapped[slot].pData;
      fb->pitch        = d3d11->sw_lend.mapped[slot].RowPitch;
      fb->format       = (d3d11->format == DXGI_FORMAT_B8G8R8X8_UNORM)
         ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565;
      fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;
      return true;
   }
   return false;
}

/* The lent slot @frame was pushed from, or -1 for a frame from
 * anywhere else; the slot is remembered as the one the cached frame
 * may now point into. The frame may be a window inside the slot, as a
 * core cropping its overscan pushes one: *x and *y say where it starts. */
static int d3d11_sw_lend_find(d3d11_video_t *d3d11, const void *frame,
      unsigned width, unsigned height, unsigned pitch,
      unsigned *x, unsigned *y)
{
   unsigned k;
   unsigned lend_w = VIDEO_SCALE_W(d3d11->sw_lend.dims);
   unsigned lend_h = VIDEO_SCALE_H(d3d11->sw_lend.dims);
   unsigned bpp    = dxgi_format_bytes(d3d11->sw_lend.format);
   if (!d3d11->sw_lend.mapped_bits || !width || !height || !bpp)
      return -1;
   for (k = 0; k < D3D11_SW_LEND_SLOTS; k++)
   {
      const uint8_t *base;
      size_t off;
      if (     !(d3d11->sw_lend.mapped_bits & (1u << k))
            || d3d11->sw_lend.mapped[k].RowPitch != pitch)
         continue;
      base = (const uint8_t*)d3d11->sw_lend.mapped[k].pData;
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
      d3d11->sw_lend.last = k;
      return (int)k;
   }
   return -1;
}

/* A frame pushed from lent slot @slot into chain.history[0], copied
 * there on the GPU. Unmapped for the copy, so the cached frame, which
 * points into the slot, is retired: a redraw draws history[0] as it
 * stands. False when history[0] no longer takes it. */
static bool d3d11_sw_lend_push(d3d11_video_t *d3d11,
      D3D11DeviceContext ctx, int slot, unsigned x, unsigned y,
      unsigned width, unsigned height)
{
   D3D11_BOX box;
   d3d11_texture_t *hist = &d3d11->chain.history[0];
   if (     slot < 0
         || !hist->handle
         || hist->desc.Format != d3d11->sw_lend.format
         || hist->desc.Width  != width
         || hist->desc.Height != height)
      return false;
   box.left   = x;
   box.top    = y;
   box.front  = 0;
   box.right  = x + width;
   box.bottom = y + height;
   box.back   = 1;
   if (!video_driver_cached_frame_try_retire(d3d11->sw_lend.mapped[slot].pData,
            (size_t)d3d11->sw_lend.mapped[slot].RowPitch
               * VIDEO_SCALE_H(d3d11->sw_lend.dims)))
      return false;
   ctx->lpVtbl->Unmap(ctx,
         (D3D11Resource)d3d11->sw_lend.staging[slot], 0);
   d3d11->sw_lend.mapped_bits &= ~(1u << slot);
   ctx->lpVtbl->CopySubresourceRegion(ctx, (D3D11Resource)hist->handle,
         0, 0, 0, 0, (D3D11Resource)d3d11->sw_lend.staging[slot], 0, &box);
   return true;
}

/* Whether a preset's passes may read the frame where it is, through
 * hw_direct.view, as Original and as the first pass's Source: when it
 * keeps no history, which is copied out of chain.history[0], and the
 * frame is in a texture of one level, @texture's, or with NULL
 * sw_direct's - the whole of it, or its corner when every pass reads
 * the frame through the rectangle. */
static bool d3d11_preset_reads_in_place(d3d11_video_t *d3d11,
      D3D11Texture2D texture, unsigned width, unsigned height)
{
   unsigned i;
   D3D11_TEXTURE2D_DESC desc;
   if (d3d11->chain.shader_preset->history_size)
      return false;
   if (!texture)
      return true;
   texture->lpVtbl->GetDesc(texture, &desc);
   if (     desc.MipLevels != 1 || desc.ArraySize != 1
         || desc.Width < width  || desc.Height < height)
      return false;
   if (desc.Width == width && desc.Height == height)
      return true;
   for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
      if (!d3d11->chain.pass[i].semantics.frame_in_place)
         return false;
   return true;
}

static D3D11ShaderResourceView d3d11_hw_direct_view(d3d11_video_t *d3d11,
      D3D11Texture2D texture)
{
   unsigned i;
   D3D11ShaderResourceView view = NULL;
   unsigned n = sizeof(d3d11->hw_direct.cache) / sizeof(d3d11->hw_direct.cache[0]);

   for (i = 0; i < n; i++)
      if (d3d11->hw_direct.cache[i].texture == texture)
         return d3d11->hw_direct.cache[i].view;

   if (FAILED(d3d11->device->lpVtbl->CreateShaderResourceView(d3d11->device,
               (D3D11Resource)texture, NULL, &view)) || !view)
      return NULL;

   i = d3d11->hw_direct.next;
   d3d11->hw_direct.next = (i + 1) % n;
   if (d3d11->hw_direct.view == d3d11->hw_direct.cache[i].view)
      d3d11->hw_direct.view = NULL;
   Release(d3d11->hw_direct.cache[i].view);
   Release(d3d11->hw_direct.cache[i].texture);
   texture->lpVtbl->AddRef(texture);
   d3d11->hw_direct.cache[i].texture = texture;
   d3d11->hw_direct.cache[i].view    = view;
   return view;
}

static void d3d11_hw_direct_free(d3d11_video_t *d3d11)
{
   unsigned i;
   for (i = 0; i < sizeof(d3d11->hw_direct.cache) / sizeof(d3d11->hw_direct.cache[0]); i++)
   {
      Release(d3d11->hw_direct.cache[i].view);
      Release(d3d11->hw_direct.cache[i].texture);
   }
   memset(&d3d11->hw_direct, 0, sizeof(d3d11->hw_direct));
}

static unsigned d3d11_chain_passthrough(const d3d11_video_t *video,
      const d3d11_chain_t *c)
{
   enum glslang_format format = SLANG_FORMAT_UNKNOWN;
   if (!d3d11_hdr_output_mode(video) || !c->shader_preset
         || !c->shader_preset->passes)
      return 0;
#ifdef D3D11_FRAME_IMPORT
   if (video->movie_texture)
      return 0;
#endif
   if (c->pass[c->shader_preset->passes - 1].semantics.explicit_format)
      format = c->pass[c->shader_preset->passes - 1].semantics.format;
   if (format == SLANG_FORMAT_UNKNOWN)
   {
      if (video->flags & D3D11_ST_FLAG_SOURCE_FP16)
         format = SLANG_FORMAT_R16G16B16A16_SFLOAT;
      else if (video->flags & D3D11_ST_FLAG_SOURCE_HDR10)
         format = SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
   }
   format = glslang_hdr_output_encoding(c->shader_preset, format);
   return format == SLANG_FORMAT_R16G16B16A16_SFLOAT
      || format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
}

/* Each pass's values for this frame: every pass of one frame sees the
 * same frame. @one_subframe: shader sub-frames are not drawn. */
static void d3d11_chain_frame(d3d11_video_t *d3d11, d3d11_chain_t *c,
      const video_frame_info_t *video_info, uint64_t frame_count,
      bool one_subframe)
{
   unsigned i;
   unsigned passthrough = d3d11_chain_passthrough(d3d11, c);
   uint32_t frame_time_delta = (uint32_t)video_driver_get_frame_time_delta_usec();
   float    original_fps     = video_driver_get_original_fps();
   uint32_t rotation         = video_driver_get_rotation_snapshot();
   float    core_aspect      = video_driver_get_core_aspect();
   float    core_aspect_rot  = core_aspect;
#ifdef HAVE_REWIND
   int32_t  frame_direction  = state_manager_frame_is_reversed() ? -1 : 1;
#else
   int32_t  frame_direction  = 1;
#endif
   /* OriginalAspectRotated: 1 / aspect for 90 and 270 rotated content */
   if (     rotation == VIDEO_ROTATION_90_DEG
         || rotation == VIDEO_ROTATION_270_DEG)
      core_aspect_rot = 1 / core_aspect_rot;
   c->sensor_frame = frame_count;

   for (i = 0; i < c->shader_preset->passes; i++)
   {
      d3d11_pass_t *pass = &c->pass[i];
      if (d3d11_chain_feedback(c, i))
      {
         d3d11_texture_t tmp = pass->feedback;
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
      if (!(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
      {
         pass->total_subframes  = one_subframe
            ? 1 : video_info->shader_subframes;
         pass->current_subframe = 1;
         pass->swap_count       = (uint32_t)video_info->swap_count;
      }
      pass->passthrough = passthrough;
      pass->source_hdr = (d3d11->flags & D3D11_ST_FLAG_SOURCE_HDR10) ? 1 : 0;
#ifdef D3D11_FRAME_IMPORT
      if (d3d11->movie_texture)
         pass->source_hdr = 0;
#endif
#ifdef HAVE_DXGI_HDR
      /* From the driver's latches: the HDR pokes store into
       * hdr.ubo_values (blocking commands under the wrapper) and init
       * seeds them, so the frame never reads live settings here. */
      pass->hdr_mode = d3d11_hdr_output_mode(d3d11);
      pass->enable_hdr = pass->hdr_mode ? 1.0f : 0.0f;
      if (pass->hdr_mode)
      {
         pass->paper_white_nits = d3d11->hdr.ubo_values.paper_white_nits;
         pass->peak_nits        = video_info->hdr_max_nits;
         pass->scanlines        = d3d11->hdr.ubo_values.scanlines;
         pass->subpixel_layout  = d3d11->hdr.ubo_values.subpixel_layout;
         pass->expand_gamut     = d3d11->hdr.ubo_values.expand_gamut;
      }
      else
      {
         pass->paper_white_nits = 0.0f;
         pass->peak_nits        = 0.0f;
         pass->scanlines        = 0.0f;
         pass->subpixel_layout  = 0;
         pass->expand_gamut     = 0;
      }
#endif
   }
}

/* Pass @i's shaders, constants, textures and samplers, bound; with
 * @frame_view, the frame read there in place of history[0]. */
static void d3d11_chain_bind_pass(d3d11_video_t *d3d11, d3d11_chain_t *c,
      unsigned i, D3D11ShaderResourceView frame_view)
{
   unsigned j;
   D3D11RenderTargetView null_rt                         = NULL;
   D3D11ShaderResourceView null_srvs[SLANG_NUM_BINDINGS] = { NULL };
   D3D11ShaderResourceView textures[SLANG_NUM_BINDINGS]  = { NULL };
   D3D11SamplerState       samplers[SLANG_NUM_BINDINGS]  = { NULL };
   D3D11DeviceContext context                            = d3d11->context;
   d3d11_pass_t *pass                                    = &c->pass[i];
   const float *sensors                                  =
      pass->semantics.reads_sensors
      ? input_driver_sensor_snapshot_borrow(c->sensor_frame) : NULL;
   texture_sem_t *texture_sem;

   context->lpVtbl->IASetInputLayout(context, pass->shader.layout);
   context->lpVtbl->VSSetShader(context, pass->shader.vs, NULL, 0);
   context->lpVtbl->PSSetShader(context, pass->shader.ps, NULL, 0);
   context->lpVtbl->GSSetShader(context, pass->shader.gs, NULL, 0);

   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      D3D11Buffer    buffer     = pass->buffers[j];
      cbuffer_sem_t* buffer_sem = &pass->semantics.cbuffers[j];

      if (buffer_sem->stage_mask && buffer_sem->uniforms)
      {
         D3D11_MAPPED_SUBRESOURCE res;
         uniform_sem_t*           uniform = buffer_sem->uniforms;

         if (SUCCEEDED(context->lpVtbl->Map(context, (D3D11Resource)buffer,
                     0, D3D11_MAP_WRITE_DISCARD, 0, &res)))
         {
            while (uniform->size)
            {
               if (uniform->param)
               {
                  float v = video_shader_param_get(uniform->param);
                  memcpy((uint8_t*)res.pData + uniform->offset,
                        &v, sizeof(v));
               }
               else if (uniform->sensor)
                  memcpy((uint8_t*)res.pData + uniform->offset,
                        sensors + uniform->sensor - 1, uniform->size);
               else if (uniform->data)
                  memcpy((uint8_t*)res.pData + uniform->offset,
                        uniform->data, uniform->size);
               uniform++;
            }
            context->lpVtbl->Unmap(context, (D3D11Resource)buffer, 0);
         }

         if (buffer_sem->stage_mask & SLANG_STAGE_VERTEX_MASK)
            context->lpVtbl->VSSetConstantBuffers(context,
                  buffer_sem->binding, 1, &buffer);
         if (buffer_sem->stage_mask & SLANG_STAGE_FRAGMENT_MASK)
            context->lpVtbl->PSSetConstantBuffers(context,
                  buffer_sem->binding, 1, &buffer);
      }
   }

   /* Unbind all SRVs first to break any SRV->RT hazard from a previous
    * pass's output still being bound as a texture while becoming this
    * pass's render target */
   context->lpVtbl->PSSetShaderResources(context, 0, SLANG_NUM_BINDINGS,
         null_srvs);
   context->lpVtbl->OMSetRenderTargets(context, 1, &null_rt, NULL);

   for (texture_sem = pass->semantics.textures; texture_sem->stage_mask;
         texture_sem++)
   {
      int binding       = texture_sem->binding;
      textures[binding] = *(D3D11ShaderResourceView*)texture_sem->texture_data;
      /* The frame where it is, not copied into history[0]
       * (d3d11_preset_reads_in_place). */
      if (     frame_view
            && texture_sem->texture_data == (void*)&c->history[0].view)
         textures[binding] = frame_view;
      samplers[binding] = d3d11->samplers[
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
static d3d11_texture_t *d3d11_chain_render(d3d11_video_t *d3d11,
      d3d11_chain_t *c, D3D11ShaderResourceView frame_view,
      const video_frame_info_t *rolling)
{
   unsigned i;
   d3d11_texture_t *texture   = c->history;
   D3D11DeviceContext context = d3d11->context;

   for (i = 0; i < c->shader_preset->passes; i++)
   {
      d3d11_pass_t *pass = &c->pass[i];

      /* Each draw of a view's last pass binds it, at that draw's size */
      if (!pass->rt.handle && c != &d3d11->chain)
         return NULL;
      d3d11_chain_bind_pass(d3d11, c, i, frame_view);
      if (!pass->rt.handle)
         return NULL;

      context->lpVtbl->OMSetRenderTargets(context, 1, &pass->rt.rt_view,
            NULL);
      context->lpVtbl->RSSetViewports(context, 1, &pass->viewport);
#ifdef D3D11_ROLLING_SCANLINE_SIMULATION
      {
         D3D11_RECT scissor_rect;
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

      if (i == c->shader_preset->passes - 1)
         context->lpVtbl->Draw(context, 4, 0);
      else
         context->lpVtbl->Draw(context, 4, 4);

      if (pass->rt.desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS)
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
   float compose[4];
} d3d11_views_ubo_t;

/* What a frame's placement draws read: the frame, the texture it is
 * in and the target the placements go into */
struct d3d11_views_draw
{
   const video_frame_info_t *video_info;
   D3D11RenderTargetView target;
   D3D11ShaderResourceView src;
   D3D11ShaderResourceView src_unorm;
   unsigned src_dims;
   unsigned src_unorm_dims;
   /* The views are read in the main preset's HDR encoding */
   bool hdr;
   bool compose_ready;
};

static void d3d11_views_draw_direct(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest);
static void d3d11_views_draw_image(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, unsigned screen,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest, d3d11_chain_t *c);
static void d3d11_views_draw_pass(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, d3d11_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut);
static void d3d11_views_compose(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, const video_views_placement_t *p,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      d3d11_chain_t *c, bool nearest, bool again);
static void d3d11_views_alpha(d3d11_video_t *d3d11, unsigned alpha);
static void d3d11_views_fill(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha);
static bool d3d11_views_make(d3d11_video_t *d3d11, d3d11_texture_t *t,
      unsigned dims);
static bool d3d11_views_retire(d3d11_video_t *d3d11, d3d11_texture_t *t);
static void d3d11_views_bind(d3d11_video_t *d3d11);
static d3d11_chain_t *d3d11_chain_clone(d3d11_video_t *d3d11,
      d3d11_chain_t *src, bool viewer);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
static d3d11_chain_t *d3d11_views_image_create(d3d11_video_t *d3d11,
      unsigned s);
#endif

/* The views compositor, with these calls bound in. The stock chain's
 * views are drawn straight from the frame in their screen's filter, so
 * their chain is the main one, never drawn; a preset's are copies of the
 * main chain's, which read its parameters. */
#define VV_FN(name)                     d3d11_vv_##name
#define VV_DRV                          d3d11_video_t
#define VV_CHAIN                        d3d11_chain_t
#define VV_PER_SCREEN
#define VV_STOCK_FILTER_AT_DRAW
#define VV_CREATE_STOCK(drv, n)         ((void*)&(drv)->chain)
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct d3d11_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     d3d11_views_draw_direct(p, d, v, r, c, n)
#define VV_PASS(p, d, f, r, c, a)       d3d11_views_draw_pass(p, d, f, r, c)
#define VV_COMPOSE(p, d, pl, r, c, f, n, a) \
   d3d11_views_compose(p, d, pl, r, c, f, n, a)
#define VV_ALPHA(p, d, a)               d3d11_views_alpha(p, a)
#define VV_FILL(p, d, c, a)             d3d11_views_fill(p, d, c, a)
#define VV_IMAGE_MAP(p, d)              (&(d)->video_info->views)
#define VV_IMAGE(p, d, s, r, c, n, ch)  d3d11_views_draw_image(p, d, s, r, \
      c, n, ch)
#define VV_TARGET                       d3d11_texture_t
#define VV_TARGET_MAKE(drv, t, dims)    d3d11_views_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        d3d11_views_retire(drv, t)
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
#define VV_OWN_RETIRE(p, c, s, g)       (d3d11_own_unref(c), true)
#define VV_OWN_FREE(p, c)               d3d11_own_unref(c)
#define VV_OWN_CLONE(p, t)              d3d11_chain_clone(p, t, false)
#define VV_IMAGE_CREATE(p, s, xr)       d3d11_views_image_create(p, s)
#ifdef D3D11_WINDOWS
#define VV_WINDOWS
#endif
#endif
#include "../video_views_draw.h"

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* The image screens with a place this frame: in the main window's
 * layout, blank too, or in a screen window */
static unsigned d3d11_views_images_placed(
      const video_frame_info_t *video_info)
{
#ifdef D3D11_WINDOWS
   return d3d11_vv_images_placed(&video_info->views,
         &video_info->views_layout,
         video_info->windows ? video_info->windows->window_screens : NULL);
#else
   return d3d11_vv_own_placed(&video_info->views_layout, true);
#endif
}

/* The views of @video_info's map whose screens have a place this frame,
 * as views_placed (video_views_draw.h) has it */
static unsigned d3d11_views_placed(const video_frame_info_t *video_info)
{
#ifdef D3D11_WINDOWS
   return d3d11_vv_views_placed(&video_info->views,
         &video_info->views_layout,
         video_info->windows ? video_info->windows->window_screens : NULL);
#else
   return d3d11_vv_own_placed(&video_info->views_layout, false);
#endif
}

/* The views the screen windows' last picks wanted own chains for, as
 * windows_wanted (video_views_draw.h) has it */
static unsigned d3d11_views_windows_wanted(const d3d11_video_t *d3d11,
      const video_frame_info_t *video_info)
{
#ifdef D3D11_WINDOWS
   unsigned w;
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   if (!video_info->windows)
      return 0;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      wanted[w] = d3d11->windows.win[w].picks.wanted;
   return d3d11_vv_windows_wanted(&video_info->views,
         video_info->windows->window_screens, wanted);
#else
   return 0;
#endif
}

/* The image screens the screen windows' last picks wanted chains for,
 * of the screens each still holds that still want one */
static unsigned d3d11_views_windows_images_wanted(const d3d11_video_t *d3d11,
      const video_frame_info_t *video_info)
{
#ifdef D3D11_WINDOWS
   unsigned w;
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   if (!video_info->windows)
      return 0;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      wanted[w] = d3d11->windows.win[w].picks.images_wanted;
   return d3d11_vv_windows_images_wanted(&video_info->views,
         video_info->windows->window_screens, wanted);
#else
   return 0;
#endif
}
#endif

#ifdef HAVE_DXGI_HDR
/* What the views draw, by the driver's actual HDR encoding decision. */
static unsigned d3d11_views_content(const d3d11_video_t *d3d11,
      bool shader_active)
{
   enum glslang_format fmt;
   bool linear_scrgb = false;
   if (!(d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE))
      return D3D11_VIEWS_CONTENT_SDR;
   fmt = d3d11_hdr_content_format(d3d11, shader_active, &linear_scrgb);
   if (fmt == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32)
      return D3D11_VIEWS_CONTENT_PQ;
   if (fmt == SLANG_FORMAT_R16G16B16A16_SFLOAT)
      return (linear_scrgb
            || d3d11->chain_bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16)
         ? D3D11_VIEWS_CONTENT_LINEAR : D3D11_VIEWS_CONTENT_PQ;
   return D3D11_VIEWS_CONTENT_SDR;
}
#endif

static int d3d11_srgb_unorm_slot(DXGI_FORMAT fmt, DXGI_FORMAT *unorm_out)
{
   switch (fmt)
   {
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
         if (unorm_out)
            *unorm_out = DXGI_FORMAT_R8G8B8A8_UNORM;
         return 0;
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
         if (unorm_out)
            *unorm_out = DXGI_FORMAT_B8G8R8A8_UNORM;
         return 1;
      case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
         if (unorm_out)
            *unorm_out = DXGI_FORMAT_B8G8R8X8_UNORM;
         return 2;
      default:
         break;
   }
   return -1;
}

static DXGI_FORMAT d3d11_format_unorm_of_srgb(DXGI_FORMAT fmt)
{
   DXGI_FORMAT unorm = DXGI_FORMAT_UNKNOWN;
   d3d11_srgb_unorm_slot(fmt, &unorm);
   return unorm;
}

static DXGI_FORMAT d3d11_views_srv_unorm(D3D11ShaderResourceView view)
{
   D3D11_SHADER_RESOURCE_VIEW_DESC desc;
   if (!view)
      return DXGI_FORMAT_UNKNOWN;
   view->lpVtbl->GetDesc(view, &desc);
   return d3d11_format_unorm_of_srgb(desc.Format);
}

static bool d3d11_views_ensure_unorm(d3d11_video_t *d3d11,
      d3d11_texture_t *t, unsigned dims, DXGI_FORMAT fmt)
{
   unsigned w = VIDEO_SCALE_W(dims);
   unsigned h = VIDEO_SCALE_H(dims);
   if (!w || !h || fmt == DXGI_FORMAT_UNKNOWN)
      return false;
   if (     t->handle && t->view
         && t->desc.Width  == w
         && t->desc.Height == h
         && t->desc.Format == fmt)
      return true;
   d3d11_views_retire(d3d11, t);
   if (t == &d3d11->views.src_unorm)
      d3d11->views.src_unorm_copied = false;
   t->desc.Width     = w;
   t->desc.Height    = h;
   t->desc.Format    = fmt;
   t->desc.Usage     = D3D11_USAGE_DEFAULT;
   t->desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   if (     !d3d11_init_texture_ex(d3d11->device, t, false)
         || !t->handle || !t->view
         || t->desc.Format != fmt)
   {
      d3d11_views_retire(d3d11, t);
      return false;
   }
   return true;
}

static bool d3d11_format_stack_unorm(DXGI_FORMAT fmt)
{
   return fmt == DXGI_FORMAT_R8G8B8A8_UNORM
      || fmt == DXGI_FORMAT_B8G8R8A8_UNORM
      || fmt == DXGI_FORMAT_B8G8R8X8_UNORM
      || fmt == DXGI_FORMAT_R10G10B10A2_UNORM;
}

static bool d3d11_views_preset_hdr(const d3d11_video_t *d3d11,
      bool shader_active)
{
#ifdef HAVE_DXGI_HDR
   if (d3d11_views_content(d3d11, shader_active) != D3D11_VIEWS_CONTENT_SDR)
      return true;
#endif
   if (     shader_active
         && d3d11->chain.shader_preset
         && d3d11->chain.shader_preset->passes)
   {
      int mode = video_shader_get_hdr_mode(d3d11->chain.shader_preset);
      if (mode > 0 || (mode < 0 && d3d11->chain.shader_preset->slang_final_hdr))
         return true;
   }
   return false;
}

/* Views: not without their shaders, nor from an HDR10 or scRGB frame,
 * which the back buffer would take as SDR. Under HDR output they draw
 * into the back buffer, which the HDR pass encodes into the swapchain. */
static bool d3d11_views_allowed(const d3d11_video_t *d3d11)
{
   return !d3d11->views.failed
      && !(d3d11->flags & (D3D11_ST_FLAG_SOURCE_HDR10
            | D3D11_ST_FLAG_SOURCE_FP16));
}

static bool d3d11_views_blends_ready(const d3d11_video_t *d3d11,
      bool shader_active)
{
   return d3d11_views_allowed(d3d11)
      && d3d11->views.compose_ready
      && !d3d11->views.compose_failed
      && !d3d11_views_preset_hdr(d3d11, shader_active);
}

/* The UI drawn once per eye: not under HDR output, whose UI goes
 * through the HDR pass whole */
static bool d3d11_views_ui_per_eye_ok(const d3d11_video_t *d3d11)
{
#ifdef HAVE_DXGI_HDR
   return !(d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE);
#else
   return true;
#endif
}

static void d3d11_views_publish(d3d11_video_t *d3d11)
{
   unsigned caps = 0;
#ifdef HAVE_DXGI_HDR
   retro_atomic_store_release_int(&d3d11->texture_hdr_enabled,
         (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE) != 0);
#endif
   retro_atomic_store_release_int(&d3d11->views.allowed,
         d3d11_views_allowed(d3d11) ? 1 : 0);
   if (d3d11_views_allowed(d3d11) && d3d11->views.rect.ps)
   {
      caps = VIDEO_VIEWS_CAP_UPRIGHT;
      if (d3d11_views_blends_ready(d3d11, d3d11->views.shader_active))
         caps |= VIDEO_VIEWS_CAP_BLENDS;
   }
   video_driver_views_publish_caps(caps);
}

static void d3d11_views_compose_fail(d3d11_video_t *d3d11, unsigned dims)
{
   d3d11->views.compose_output_dims = dims;
   if (!d3d11->views.compose_failed)
   {
      d3d11->views.compose_failed = true;
      d3d11_views_publish(d3d11);
   }
}

static void d3d11_views_compose_reset(d3d11_video_t *d3d11)
{
   d3d11->views.compose_failed      = false;
   d3d11->views.compose_output_dims = 0;
   if (!d3d11->views.stack_target.made)
      d3d11->views.stack_target.dims = 0;
   if (!d3d11->views.member_target.made)
      d3d11->views.member_target.dims = 0;
}

/* Without a map, whether one would be drawn whole: views not allowed,
 * a @rolling scanline, or the chains its views would take could not be
 * made */
static bool d3d11_views_whole(const d3d11_video_t *d3d11,
      bool shader_active, bool rolling)
{
   bool stock = !shader_active || !d3d11->chain.shader_preset
      || !d3d11->chain.shader_preset->passes;
   return !d3d11_views_allowed(d3d11) || rolling
      || d3d11->views.chains.stock_failed
      || (   !stock && d3d11->views.chains.preset_failed
          && d3d11->views.chains.drew_preset);
}

static void d3d11_views_release(d3d11_video_t *d3d11)
{
   unsigned i;
   d3d11_release_shader(&d3d11->views.rect);
   d3d11_release_shader(&d3d11->views.layer);
   d3d11_release_shader(&d3d11->views.anaglyph);
   d3d11_release_shader(&d3d11->views.interlaced);
   d3d11_release_shader(&d3d11->views.compose);
   Release(d3d11->views.ubo);
   Release(d3d11->views.blend_ui);
   Release(d3d11->views.blend_layer);
   Release(d3d11->views.blend_alpha);
   Release(d3d11->views.blend_fill);
   for (i = 0; i < 4; i++)
   {
      Release(d3d11->views.blend_stack[i]);
      d3d11->views.blend_stack[i] = NULL;
   }
   d3d11_views_retire(d3d11, &d3d11->views.canvas);
   d3d11_views_retire(d3d11, &d3d11->views.stack_canvas);
   d3d11_views_retire(d3d11, &d3d11->views.member);
   d3d11_views_retire(d3d11, &d3d11->views.src_unorm);
   for (i = 0; i < D3D11_VIEWS_FINAL_UNORM_SLOTS; i++)
      d3d11_views_retire(d3d11, &d3d11->views.final_unorm[i]);
   d3d11_views_retire(d3d11, &d3d11->views.ui);
   memset(&d3d11->views.canvas_target, 0, sizeof(d3d11->views.canvas_target));
   memset(&d3d11->views.stack_target,  0, sizeof(d3d11->views.stack_target));
   memset(&d3d11->views.member_target, 0, sizeof(d3d11->views.member_target));
   memset(&d3d11->views.ui_target,     0, sizeof(d3d11->views.ui_target));
   d3d11->views.compose_ready  = false;
   d3d11->views.compose_failed = false;
}

/* The shaders, constants and blend states views draw with. */
static void d3d11_views_init(d3d11_video_t *d3d11)
{
   static const char shader[] =
"views"
      ;
   D3D11_INPUT_ELEMENT_DESC desc[3];
   D3D11_BUFFER_DESC buf_desc;
   D3D11_BLEND_DESC blend_desc;
   D3D11Device dev = d3d11->device;
   unsigned i;
   bool ok;
   bool compose_ok;

   desc[0].SemanticName         = "POSITION";
   desc[0].SemanticIndex        = 0;
   desc[0].Format               = DXGI_FORMAT_R32G32_FLOAT;
   desc[0].InputSlot            = 0;
   desc[0].AlignedByteOffset    = offsetof(d3d11_vertex_t, position);
   desc[0].InputSlotClass       = D3D11_INPUT_PER_VERTEX_DATA;
   desc[0].InstanceDataStepRate = 0;
   desc[1]                      = desc[0];
   desc[1].SemanticName         = "TEXCOORD";
   desc[1].AlignedByteOffset    = offsetof(d3d11_vertex_t, texcoord);
   desc[2]                      = desc[0];
   desc[2].SemanticName         = "COLOR";
   desc[2].Format               = DXGI_FORMAT_R32G32B32A32_FLOAT;
   desc[2].AlignedByteOffset    = offsetof(d3d11_vertex_t, color);

   d3d11->views.tried = true;
   ok = d3d11_init_shader(dev, shader, sizeof(shader), NULL,
            "VSMain", "PSRect", NULL, desc, 3, &d3d11->views.rect,
            D3D11_FEATURE_LEVEL_HINT_DONTCARE)
      && d3d11_init_shader(dev, shader, sizeof(shader), NULL,
            NULL, "PSLayer", NULL, NULL, 0, &d3d11->views.layer,
            D3D11_FEATURE_LEVEL_HINT_DONTCARE)
      && d3d11_init_shader(dev, shader, sizeof(shader), NULL,
            NULL, "PSAnaglyph", NULL, NULL, 0, &d3d11->views.anaglyph,
            D3D11_FEATURE_LEVEL_HINT_DONTCARE)
      && d3d11_init_shader(dev, shader, sizeof(shader), NULL,
            NULL, "PSInterlaced", NULL, NULL, 0, &d3d11->views.interlaced,
            D3D11_FEATURE_LEVEL_HINT_DONTCARE);

   buf_desc.ByteWidth           = sizeof(d3d11_views_ubo_t);
   buf_desc.Usage               = D3D11_USAGE_DYNAMIC;
   buf_desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
   buf_desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
   buf_desc.MiscFlags           = 0;
   buf_desc.StructureByteStride = 0;
   dev->lpVtbl->CreateBuffer(dev, &buf_desc, NULL, &d3d11->views.ubo);

   memset(&blend_desc, 0, sizeof(blend_desc));
   blend_desc.RenderTarget[0].BlendEnable           = TRUE;
   blend_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
   blend_desc.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
   blend_desc.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
   blend_desc.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
   blend_desc.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_INV_SRC_ALPHA;
   blend_desc.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
   blend_desc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d11->views.blend_ui);
   blend_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_ONE;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d11->views.blend_layer);
   blend_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_BLEND_FACTOR;
   blend_desc.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_BLEND_FACTOR;
   blend_desc.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_BLEND_FACTOR;
   blend_desc.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_INV_BLEND_FACTOR;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d11->views.blend_alpha);
   blend_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_ZERO;
   blend_desc.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
   dev->lpVtbl->CreateBlendState(dev, &blend_desc, &d3d11->views.blend_fill);

   compose_ok = d3d11_init_shader(dev, shader, sizeof(shader), NULL,
         NULL, "PSCompose", NULL, NULL, 0, &d3d11->views.compose,
         D3D11_FEATURE_LEVEL_HINT_DONTCARE);
   if (compose_ok)
   {
      D3D11_BLEND_DESC stack_desc;
      UINT8 rgb_mask = D3D11_COLOR_WRITE_ENABLE_RED
         | D3D11_COLOR_WRITE_ENABLE_GREEN
         | D3D11_COLOR_WRITE_ENABLE_BLUE;
      memset(&stack_desc, 0, sizeof(stack_desc));
      stack_desc.RenderTarget[0].BlendEnable           = TRUE;
      stack_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_ONE;
      stack_desc.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
      stack_desc.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
      stack_desc.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
      stack_desc.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
      stack_desc.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
      stack_desc.RenderTarget[0].RenderTargetWriteMask = rgb_mask;
      dev->lpVtbl->CreateBlendState(dev, &stack_desc,
            &d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_ALPHA]);
      stack_desc.RenderTarget[0].DestBlend             = D3D11_BLEND_ONE;
      dev->lpVtbl->CreateBlendState(dev, &stack_desc,
            &d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_ADD]);
      stack_desc.RenderTarget[0].SrcBlend              = D3D11_BLEND_DEST_COLOR;
      stack_desc.RenderTarget[0].DestBlend             = D3D11_BLEND_ZERO;
      dev->lpVtbl->CreateBlendState(dev, &stack_desc,
            &d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_MULTIPLY]);
      stack_desc.RenderTarget[0].BlendEnable           = FALSE;
      dev->lpVtbl->CreateBlendState(dev, &stack_desc,
            &d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_NONE]);
   }
   d3d11->views.compose_ready = compose_ok
      && d3d11->views.compose.ps
      && d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_ALPHA]
      && d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_ADD]
      && d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_MULTIPLY]
      && d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_NONE];
   if (!d3d11->views.compose_ready)
   {
      d3d11_release_shader(&d3d11->views.compose);
      memset(&d3d11->views.compose, 0, sizeof(d3d11->views.compose));
      for (i = 0; i < 4; i++)
      {
         Release(d3d11->views.blend_stack[i]);
         d3d11->views.blend_stack[i] = NULL;
      }
   }

   if (     ok
         && d3d11->views.rect.vs && d3d11->views.rect.ps
         && d3d11->views.rect.layout
         && d3d11->views.layer.ps && d3d11->views.anaglyph.ps
         && d3d11->views.interlaced.ps && d3d11->views.ubo
         && d3d11->views.blend_ui && d3d11->views.blend_layer
         && d3d11->views.blend_alpha && d3d11->views.blend_fill)
      return;
   RARCH_WARN("[D3D11] Views can't be drawn: their shaders failed.\n");
   d3d11_views_release(d3d11);
   memset(&d3d11->views.rect,       0, sizeof(d3d11->views.rect));
   memset(&d3d11->views.layer,      0, sizeof(d3d11->views.layer));
   memset(&d3d11->views.anaglyph,   0, sizeof(d3d11->views.anaglyph));
   memset(&d3d11->views.interlaced, 0, sizeof(d3d11->views.interlaced));
   memset(&d3d11->views.compose,    0, sizeof(d3d11->views.compose));
   d3d11->views.ubo         = NULL;
   d3d11->views.blend_ui    = NULL;
   d3d11->views.blend_layer = NULL;
   d3d11->views.blend_alpha = NULL;
   d3d11->views.blend_fill  = NULL;
   d3d11->views.failed      = true;
}

static bool d3d11_views_retire(d3d11_video_t *d3d11, d3d11_texture_t *t)
{
   (void)d3d11;
   d3d11_release_texture(t);
   memset(t, 0, sizeof(*t));
   return true;
}

/* A render target of RGBA8 sized dims */
static bool d3d11_views_make(d3d11_video_t *d3d11, d3d11_texture_t *t,
      unsigned dims)
{
   memset(t, 0, sizeof(*t));
   t->desc.Width     = VIDEO_SCALE_W(dims);
   t->desc.Height    = VIDEO_SCALE_H(dims);
   t->desc.Format    = DXGI_FORMAT_R8G8B8A8_UNORM;
   t->desc.Usage     = D3D11_USAGE_DEFAULT;
   t->desc.BindFlags = D3D11_BIND_RENDER_TARGET;
   if (     d3d11_init_texture_ex(d3d11->device, t, false)
         && t->view && t->rt_view)
      return true;
   RARCH_WARN("[D3D11] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   d3d11_views_retire(d3d11, t);
   return false;
}

/* Writes the views constants: @mvp, the part of the texture drawn,
 * where its filtering stops, and optional stack compose parameters. */
static void d3d11_views_ubo(d3d11_video_t *d3d11, const math_matrix_4x4 *mvp,
      const float *rect, const float *clamp, const float *compose)
{
   D3D11_MAPPED_SUBRESOURCE m;
   d3d11_views_ubo_t *ubo;
   if (FAILED(d3d11->context->lpVtbl->Map(d3d11->context,
               (D3D11Resource)d3d11->views.ubo, 0, D3D11_MAP_WRITE_DISCARD,
               0, &m)))
      return;
   ubo      = (d3d11_views_ubo_t*)m.pData;
   ubo->mvp = *mvp;
   memcpy(ubo->rect,  rect,  sizeof(ubo->rect));
   memcpy(ubo->clamp, clamp, sizeof(ubo->clamp));
   if (compose)
      memcpy(ubo->compose, compose, sizeof(ubo->compose));
   else
      memset(ubo->compose, 0, sizeof(ubo->compose));
   d3d11->context->lpVtbl->Unmap(d3d11->context,
         (D3D11Resource)d3d11->views.ubo, 0);
}

/* A top-left rectangle as a viewport */
static void d3d11_views_vp(const video_views_rect_t *r, D3D11_VIEWPORT *vp)
{
   vp->TopLeftX = (float)VIDEO_POS_X(r->pos);
   vp->TopLeftY = (float)VIDEO_POS_Y(r->pos);
   vp->Width    = (float)VIDEO_SCALE_W(r->dims);
   vp->Height   = (float)VIDEO_SCALE_H(r->dims);
   vp->MinDepth = 0.0f;
   vp->MaxDepth = 1.0f;
}

/* View @view of the frame over @dst, cut to @cut, as the stock chain
 * draws a copy of it: the same texels, sampled nearest when @nearest,
 * stopping at the view's edge as at a texture's. A preset view's last
 * pass may have bound its own stages before. */
static void d3d11_views_draw_direct(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest)
{
   D3D11_VIEWPORT vp;
   D3D11_RECT sc;
   float rect[4], clamp[4];
   D3D11DeviceContext ctx           = d3d11->context;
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
   d3d11_views_bind(d3d11);
   d3d11_views_ubo(d3d11, &d3d11->mvp, rect, clamp, NULL);
   ctx->lpVtbl->PSSetShader(ctx, d3d11->views.rect.ps, NULL, 0);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &d->src);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
         &d3d11->samplers[nearest ? RARCH_FILTER_NEAREST
         : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);

   d3d11_views_vp(dst, &vp);
   sc.left   = VIDEO_POS_X(cut->pos);
   sc.top    = VIDEO_POS_Y(cut->pos);
   sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
   sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
   ctx->lpVtbl->RSSetScissorRects(ctx, 1, &sc);
   ctx->lpVtbl->Draw(ctx, 4, 0);
}

/* Draws @view over the whole of @vp through @shader's pixel shader,
 * unrotated. */
static void d3d11_views_quad(d3d11_video_t *d3d11, d3d11_shader_t *shader,
      D3D11ShaderResourceView view, D3D11SamplerState sampler,
      const D3D11_VIEWPORT *vp)
{
   static const float whole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
   D3D11DeviceContext ctx      = d3d11->context;
   d3d11_views_ubo(d3d11, &d3d11->ubo_values.mvp, whole, whole, NULL);
   ctx->lpVtbl->PSSetShader(ctx, shader->ps, NULL, 0);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &view);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1, &sampler);
   ctx->lpVtbl->RSSetViewports(ctx, 1, vp);
   ctx->lpVtbl->Draw(ctx, 4, 0);
}

/* The vertex stage, constants and quad every views draw uses */
static void d3d11_views_bind(d3d11_video_t *d3d11)
{
   UINT stride            = sizeof(d3d11_vertex_t);
   UINT offset            = 0;
   D3D11DeviceContext ctx = d3d11->context;
   ctx->lpVtbl->IASetPrimitiveTopology(ctx,
         D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &d3d11->frame.vbo,
         &stride, &offset);
   ctx->lpVtbl->IASetInputLayout(ctx, d3d11->views.rect.layout);
   ctx->lpVtbl->VSSetShader(ctx, d3d11->views.rect.vs, NULL, 0);
   ctx->lpVtbl->GSSetShader(ctx, NULL, NULL, 0);
   ctx->lpVtbl->VSSetConstantBuffers(ctx, 0, 1, &d3d11->views.ubo);
   ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d11->views.ubo);
}

/* The draws that follow at @alpha, by a constant blend the shaders' own
 * alpha takes no part in; at 255 not blended */
static void d3d11_views_alpha(d3d11_video_t *d3d11, unsigned alpha)
{
   float factor[4];
   D3D11DeviceContext ctx = d3d11->context;
   d3d11->views.alpha_value = alpha;
   if (alpha >= 255)
   {
      ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blend_disable, NULL,
            D3D11_DEFAULT_SAMPLE_MASK);
      return;
   }
   factor[0] = factor[1] = factor[2] = factor[3] = (float)alpha / 255.0f;
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->views.blend_alpha, factor,
         D3D11_DEFAULT_SAMPLE_MASK);
}

/* @cut black at @alpha, for a blank inset: darkened under a quad whose
 * colour the blend takes none of, then d3d11_views_alpha's blend again.
 * The quad samples the frame, not a pass's float target, whose NaN a
 * zero factor would not hide. */
static void d3d11_views_fill(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha)
{
   D3D11_VIEWPORT vp;
   D3D11_RECT sc;
   float factor[4];
   D3D11DeviceContext ctx = d3d11->context;
   factor[0] = factor[1] = factor[2] = factor[3] = (float)alpha / 255.0f;
   d3d11_views_bind(d3d11);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->views.blend_fill, factor,
         D3D11_DEFAULT_SAMPLE_MASK);
   d3d11_views_vp(cut, &vp);
   sc.left   = VIDEO_POS_X(cut->pos);
   sc.top    = VIDEO_POS_Y(cut->pos);
   sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
   sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
   ctx->lpVtbl->RSSetScissorRects(ctx, 1, &sc);
   d3d11_views_quad(d3d11, &d3d11->views.rect, d->src,
         d3d11->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_EDGE], &vp);
   d3d11_views_alpha(d3d11, alpha);
}

/* Screen @screen's picture whole over @dst, cut to @cut, its first row
 * at the top and never turned (black under views in an HDR encoding,
 * which only its chain writes); or chain @c's last pass, its Filter the
 * chain's. A chain's last pass may have bound its own stages. */
static void d3d11_views_draw_image(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, unsigned screen,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest, d3d11_chain_t *c)
{
   D3D11_VIEWPORT vp;
   D3D11_RECT sc;
   D3D11DeviceContext ctx = d3d11->context;
   d3d11_texture_t *tex   = (d3d11_texture_t*)
      d->video_info->views.image_tex[screen];

   if (c)
   {
      d3d11_views_draw_pass(d3d11, d, c, dst, cut);
      return;
   }
   d3d11_views_bind(d3d11);
   d3d11_views_vp(dst, &vp);
   sc.left   = VIDEO_POS_X(cut->pos);
   sc.top    = VIDEO_POS_Y(cut->pos);
   sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
   sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
   ctx->lpVtbl->RSSetScissorRects(ctx, 1, &sc);
   /* A null view samples black */
   d3d11_views_quad(d3d11, &d3d11->views.rect, d->hdr ? NULL : tex->view,
         d3d11->samplers[nearest ? RARCH_FILTER_NEAREST
         : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE], &vp);
}

/* A COM reference more, where there is the object */
static void d3d11_add_ref(void *object)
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
static d3d11_chain_t *d3d11_chain_clone(d3d11_video_t *d3d11,
      d3d11_chain_t *src, bool viewer)
{
   unsigned i, j;
   const char *lo   = (const char*)src;
   const char *hi   = lo + sizeof(*src);
   d3d11_chain_t *c = (d3d11_chain_t*)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
#define D3D11_REBASE(ptr) (((const char*)(ptr) >= lo && (const char*)(ptr) < hi) \
      ? (void*)((char*)c + ((const char*)(ptr) - lo)) : (void*)(ptr))

   c->shader_preset = src->shader_preset;
   c->lent          = src->lent;
   c->frame_rect    = src->frame_rect;
   c->mvp_last_pass = src->mvp_last_pass;
   for (i = 0; i < src->shader_preset->luts; i++)
   {
      c->luts[i] = src->luts[i];
      d3d11_add_ref(c->luts[i].handle);
      d3d11_add_ref(c->luts[i].view);
      d3d11_add_ref(c->luts[i].rt_view);
   }
   for (i = 0; i < src->shader_preset->passes; i++)
   {
      const d3d11_pass_t *sp = &src->pass[i];
      d3d11_pass_t *pass     = &c->pass[i];
      const pass_semantics_t *sem = viewer && sp->viewer_shader.ps
         ? &sp->viewer_semantics : &sp->semantics;
      pass->shader           = viewer && sp->viewer_shader.ps ? sp->viewer_shader : sp->shader;
      d3d11_add_ref(pass->shader.vs);
      d3d11_add_ref(pass->shader.ps);
      d3d11_add_ref(pass->shader.gs);
      d3d11_add_ref(pass->shader.layout);
      pass->semantics          = *sem;
      pass->semantics.textures = NULL;
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
         pass->semantics.cbuffers[j].uniforms = NULL;
      if (sem->textures)
      {
         int k;
         int n = sem->texture_count + 1;
         if (!(pass->semantics.textures = (texture_sem_t*)malloc(
                     n * sizeof(*pass->semantics.textures))))
            goto error;
         memcpy(pass->semantics.textures, sem->textures,
               n * sizeof(*pass->semantics.textures));
         for (k = 0; k < n; k++)
            pass->semantics.textures[k].texture_data =
               D3D11_REBASE(pass->semantics.textures[k].texture_data);
      }
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         const cbuffer_sem_t *sb = &sem->cbuffers[j];
         if (sb->uniforms)
         {
            int k;
            int n = sb->uniform_count + 1;
            uniform_sem_t *u = (uniform_sem_t*)malloc(n * sizeof(*u));
            if (!u)
               goto error;
            memcpy(u, sb->uniforms, n * sizeof(*u));
            for (k = 0; k < n; k++)
               u[k].data = D3D11_REBASE(u[k].data);
            pass->semantics.cbuffers[j].uniforms = u;
         }
         if (sb->size)
         {
            D3D11_BUFFER_DESC desc;
            desc.ByteWidth           = sb->size;
            desc.Usage               = D3D11_USAGE_DYNAMIC;
            desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
            desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
            desc.MiscFlags           = 0;
            desc.StructureByteStride = 0;
            if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device,
                        &desc, NULL, &pass->buffers[j])))
               goto error;
         }
      }
   }
#undef D3D11_REBASE
   c->refs = 1;
   /* An own chain's clone holds its template, whose lent state its
    * passes read, and counts its passes reading sensors */
   if (src->lent)
   {
      c->tpl = src;
      src->refs++;
      d3d11_sensor_readers_sync(c, &c->sensor_readers);
   }
   return c;

error:
   d3d11_chain_free(c, true);
   free(c);
   return NULL;
}

/* Frees the views' chains from index @first on */
static void d3d11_views_free_chains(d3d11_video_t *d3d11, unsigned first)
{
   unsigned i;
   for (i = first; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      d3d11_chain_t *c = (d3d11_chain_t*)d3d11->views.chains.preset[i];
      if (c)
      {
         d3d11_chain_free(c, true);
         d3d11_release_texture(&c->history[0]);
         free(c);
      }
      d3d11->views.chains.preset[i] = NULL;
   }
}

/* A preset chain for each of views [0, count) that has none, copied
 * from the main chain: nothing is compiled or read again. */
static void d3d11_views_build_chains(d3d11_video_t *d3d11)
{
   unsigned i;
   for (i = 0; i < d3d11->views.chains.count; i++)
      if (     !d3d11->views.chains.preset[i]
            && !(d3d11->views.chains.preset[i] =
               d3d11_chain_clone(d3d11, &d3d11->chain, false)))
         break;
   d3d11->views.chains.preset_failed = i < d3d11->views.chains.count;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Image screen @s's chain from the main chain, whose preset it borrows
 * until d3d11_free_shader_preset() drops it */
static d3d11_chain_t *d3d11_views_image_create(d3d11_video_t *d3d11,
      unsigned s)
{
   d3d11_chain_t *c = NULL;
   if (     d3d11->chain.shader_preset && d3d11->chain.shader_preset->passes
         && (c = d3d11_chain_clone(d3d11, &d3d11->chain, false)))
      return c;
   RARCH_ERR("[D3D11] Failed to create screen %u's preset.\n", s + 1);
   return NULL;
}
#endif

/* Own, image and pending chains, and the templates they come from */
static void d3d11_views_own_free(d3d11_video_t *d3d11)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d11_vv_own_clear(d3d11, &d3d11->views.own, &d3d11->views.chains);
#endif
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Whether @c's last pass writes HDR: a screen's file draws only where
 * the views are SDR */
static bool d3d11_own_writes_hdr(const d3d11_chain_t *c)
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
static void d3d11_own_finalize(d3d11_video_t *d3d11,
      shader_load_deferred_t *deferred, d3d11_deferred_state_t *ds)
{
   d3d11_chain_t *tpl = ds->tpl;
   ds->tpl            = NULL;
   ds->shader_preset  = NULL;
   d3d11_deferred_install(ds, tpl, deferred->total_passes);
   d3d11_deferred_luts_install(d3d11, ds, tpl);
   deferred->state    = d3d11_vv_own_finalize(d3d11, &d3d11->views.own, tpl,
         deferred->screen_slot, deferred->screen_gen,
         !d3d11_own_writes_hdr(tpl)) ? SHADER_LOAD_DONE : SHADER_LOAD_FAILED;
}
#endif

/* View @v's chain made ready and its passes drawn into their render
 * targets, but for a last pass that draws into each placement: the
 * view read where it lies in @src, or for a real frame put into
 * history[0], behind the history the preset keeps - a software frame's
 * @sw written straight in, a hardware frame's copied out of @src.
 * @vp_dims is the size its first placement is drawn at. */
static void d3d11_views_chain_frame(d3d11_video_t *d3d11, d3d11_chain_t *c,
      const struct retro_video_view *v, unsigned vp_dims,
      D3D11ShaderResourceView src, unsigned src_dims, bool in_place,
      bool fresh, const void *sw, unsigned pitch)
{
   unsigned dims = VIDEO_SCALE_PACK(v->width, v->height);
   bool borrow = !in_place && c->media_owner
      && d3d11_media_pool_begin(c->media_owner);
   if (c->history_borrowed != borrow) c->history_made = false;
   c->history_borrowed = borrow;

   if (in_place)
   {
      c->frame_view = src;
#ifdef HAVE_SLANG
      slang_rect_values(c->frame_rect.values, dims,
            VIDEO_SCALE_PACK(v->x, v->y), src_dims);
#endif
   }
   else
   {
      c->frame_view = NULL;
      if (fresh && (borrow || gfx_media_history_needed(c->media_history,
               d3d11_chain_history(c) + 1)))
      {
         unsigned k;
         unsigned n = d3d11_chain_history(c) + 1;
         D3D11_TEXTURE2D_DESC desc;
         D3D11_BOX box;
         D3D11Resource res = NULL;
         /* Written by the CPU, or copied into by the GPU */
         D3D11_USAGE usage = sw ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
         if (sw)
            desc.Format = d3d11->format;
         else
         {
            src->lpVtbl->GetResource(src, &res);
            ((D3D11Texture2D)res)->lpVtbl->GetDesc((D3D11Texture2D)res,
                  &desc);
         }
         if (     !c->history_made
               || !c->history[0].handle || !c->history[0].view
               || c->history[0].desc.Width  != v->width
               || c->history[0].desc.Height != v->height
               || c->history[0].desc.Usage  != usage
               || c->frame_format           != desc.Format)
         {
            for (k = 0; k < n; k++)
            {
               d3d11_release_texture(&c->history[k]);
               memset(&c->history[k], 0, sizeof(c->history[k]));
               c->history[k].desc.Width  = v->width;
               c->history[k].desc.Height = v->height;
               c->history[k].desc.Format = desc.Format;
               c->history[k].desc.Usage  = usage;
               d3d11_init_texture_ex(d3d11->device, &c->history[k], false);
            }
            c->frame_format = desc.Format;
            c->history_made = true;
         }
         else if (n > 1)
         {
            d3d11_texture_t tmp = c->history[n - 1];
            for (k = n - 1; k > 0; k--)
               c->history[k] = c->history[k - 1];
            c->history[0] = tmp;
         }
         if (borrow)
         {
            d3d11_texture_t *h = &c->history[0];
            d3d11_release_texture(h);
            memset(h, 0, sizeof(*h));
            h->desc = c->media_owner->desc;
            h->size_data = c->media_owner->size_data;
            h->handle = c->media_owner->handle;
            h->view = c->media_owner->view;
            h->handle->lpVtbl->AddRef(h->handle);
            h->view->lpVtbl->AddRef(h->view);
            gfx_media_history_written(c->media_history);
            Release(res);
         }
         else if (sw)
         {
            D3D11_MAPPED_SUBRESOURCE mapped;
            unsigned bpp = d3d11->format == DXGI_FORMAT_R16G16B16A16_FLOAT
               ? 8 : (d3d11->format == DXGI_FORMAT_B5G6R5_UNORM ? 2 : 4);
            if (     c->history[0].handle
                  && SUCCEEDED(d3d11->context->lpVtbl->Map(d3d11->context,
                        (D3D11Resource)c->history[0].handle, 0,
                        D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
            {
               dxgi_copy(v->width, v->height, d3d11->format, pitch,
                     (const uint8_t*)sw + (size_t)v->y * pitch
                     + (size_t)v->x * bpp,
                     c->history[0].desc.Format, mapped.RowPitch,
                     mapped.pData);
               d3d11->context->lpVtbl->Unmap(d3d11->context,
                     (D3D11Resource)c->history[0].handle, 0);
            }
         }
         else
         {
            box.left   = v->x;
            box.top    = v->y;
            box.front  = 0;
            box.right  = v->x + v->width;
            box.bottom = v->y + v->height;
            box.back   = 1;
            if (c->history[0].handle && c->history[0].view)
            {
               d3d11->context->lpVtbl->CopySubresourceRegion(d3d11->context,
                     (D3D11Resource)c->history[0].handle, 0, 0, 0, 0, res, 0,
                     &box);
               gfx_media_history_written(c->media_history);
            }
            else
               c->history_made = false;
            Release(res);
         }
      }
#ifdef HAVE_SLANG
      slang_rect_values(c->frame_rect.values, dims, 0, dims);
#endif
   }

   if (c->rt_frame_dims != dims || c->rt_vp_dims != vp_dims)
   {
      d3d11_chain_init_render_targets(d3d11, c, v->width, v->height,
            vp_dims);
      c->rt_frame_dims = dims;
      c->rt_vp_dims    = vp_dims;
   }
   c->output_size.x = VIDEO_SCALE_W(vp_dims);
   c->output_size.y = VIDEO_SCALE_H(vp_dims);
   c->output_size.z = 1.0f / VIDEO_SCALE_W(vp_dims);
   c->output_size.w = 1.0f / VIDEO_SCALE_H(vp_dims);
}

/* A placement through its view's chain: its last pass drawn into the
 * placement, or the render target it drew into placed there */
static void d3d11_views_draw_pass(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, d3d11_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut)
{
   D3D11_VIEWPORT vp;
   D3D11_RECT sc;
   UINT stride                = sizeof(d3d11_vertex_t);
   UINT offset                = 0;
   D3D11DeviceContext context = d3d11->context;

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
      d3d11_views_bind(d3d11);
      d3d11_views_ubo(d3d11, c->upright || c == d3d11->media_shader_chain
            ? &d3d11->ubo_values.mvp : &d3d11->mvp, whole, clamp, NULL);
      context->lpVtbl->PSSetShader(context, d3d11->views.rect.ps, NULL, 0);
      context->lpVtbl->PSSetShaderResources(context, 0, 1, &c->final->view);
      context->lpVtbl->PSSetSamplers(context, 0, 1,
            &d3d11->samplers[c->unspec][RARCH_WRAP_EDGE]);
   }
   else
   {
      /* This placement's OutputSize and FinalViewportSize, for this
       * draw only: the passes ran sized for the first placement */
      d3d11_pass_t *last = &c->pass[c->shader_preset->passes - 1];
      float4_t out_size  = last->rt.size_data;
      float4_t vp_size   = c->output_size;
      /* Turned as d3d11_chain_init_render_targets turns it */
      bool turned        = !c->upright
            && (video_driver_get_rotation_snapshot() % 2);
      c->output_size.x     = (float)VIDEO_SCALE_W(dst->dims);
      c->output_size.y     = (float)VIDEO_SCALE_H(dst->dims);
      c->output_size.z     = 1.0f / c->output_size.x;
      c->output_size.w     = 1.0f / c->output_size.y;
      last->rt.size_data.x = turned ? c->output_size.y : c->output_size.x;
      last->rt.size_data.y = turned ? c->output_size.x : c->output_size.y;
      last->rt.size_data.z = turned ? c->output_size.w : c->output_size.z;
      last->rt.size_data.w = turned ? c->output_size.z : c->output_size.w;
      d3d11_chain_bind_pass(d3d11, c, c->shader_preset->passes - 1,
            c->frame_view);
      last->rt.size_data   = out_size;
      c->output_size       = vp_size;
      context->lpVtbl->IASetPrimitiveTopology(context,
            D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      context->lpVtbl->IASetVertexBuffers(context, 0, 1, &d3d11->frame.vbo,
            &stride, &offset);
   }
   context->lpVtbl->OMSetRenderTargets(context, 1, &d->target, NULL);
   d3d11_views_vp(dst, &vp);
   sc.left   = VIDEO_POS_X(cut->pos);
   sc.top    = VIDEO_POS_Y(cut->pos);
   sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
   sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
   context->lpVtbl->RSSetViewports(context, 1, &vp);
   context->lpVtbl->RSSetScissorRects(context, 1, &sc);
   context->lpVtbl->Draw(context, 4, 0);
}

static void d3d11_views_compose_draw(d3d11_video_t *d3d11,
      D3D11RenderTargetView target, D3D11ShaderResourceView src_view,
      const math_matrix_4x4 *mvp, const float *rect, const float *clamp,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool linear, const float *opts)
{
   D3D11_VIEWPORT vp;
   D3D11_RECT sc;
   D3D11ShaderResourceView none = NULL;
   D3D11DeviceContext ctx       = d3d11->context;
   unsigned style               = (unsigned)opts[1];
   if (style > RETRO_VIDEO_SCREEN_BLEND_NONE)
      style = RETRO_VIDEO_SCREEN_BLEND_NONE;

   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &target, NULL);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->views.blend_stack[style], NULL,
         D3D11_DEFAULT_SAMPLE_MASK);
   d3d11_views_bind(d3d11);
   d3d11_views_ubo(d3d11, mvp, rect, clamp, opts);
   ctx->lpVtbl->PSSetShader(ctx, d3d11->views.compose.ps, NULL, 0);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &src_view);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
         &d3d11->samplers[linear ? RARCH_FILTER_LINEAR
         : RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE]);
   d3d11_views_vp(dst, &vp);
   sc.left   = VIDEO_POS_X(cut->pos);
   sc.top    = VIDEO_POS_Y(cut->pos);
   sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
   sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
   ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_enabled);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
   ctx->lpVtbl->RSSetScissorRects(ctx, 1, &sc);
   ctx->lpVtbl->Draw(ctx, 4, 0);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
   d3d11_views_alpha(d3d11, d3d11->views.alpha_value);
}

static void d3d11_views_draw_last_pass(d3d11_video_t *d3d11,
      d3d11_chain_t *c, D3D11RenderTargetView target,
      D3D11BlendState blend_state, const math_matrix_4x4 *mvp,
      unsigned turn, const video_views_rect_t *dst,
      const video_views_rect_t *cut)
{
   static const D3D11ShaderResourceView null_srvs[SLANG_NUM_BINDINGS] = { NULL };
   D3D11_VIEWPORT vp;
   D3D11_RECT sc;
   UINT stride                = sizeof(d3d11_vertex_t);
   UINT offset                = 0;
   D3D11DeviceContext context = d3d11->context;
   d3d11_pass_t *last         = &c->pass[c->shader_preset->passes - 1];
   float4_t out_size          = last->rt.size_data;
   float4_t vp_size           = c->output_size;
   math_matrix_4x4 old_mvp    = c->mvp_last_pass;
   bool turned                = (turn % 2) != 0;

   c->mvp_last_pass     = *mvp;
   c->output_size.x     = (float)VIDEO_SCALE_W(dst->dims);
   c->output_size.y     = (float)VIDEO_SCALE_H(dst->dims);
   c->output_size.z     = 1.0f / c->output_size.x;
   c->output_size.w     = 1.0f / c->output_size.y;
   last->rt.size_data.x = turned ? c->output_size.y : c->output_size.x;
   last->rt.size_data.y = turned ? c->output_size.x : c->output_size.y;
   last->rt.size_data.z = turned ? c->output_size.w : c->output_size.z;
   last->rt.size_data.w = turned ? c->output_size.z : c->output_size.w;
   d3d11_chain_bind_pass(d3d11, c, c->shader_preset->passes - 1,
         c->frame_view);
   c->mvp_last_pass     = old_mvp;
   last->rt.size_data   = out_size;
   c->output_size       = vp_size;

   context->lpVtbl->IASetPrimitiveTopology(context,
         D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   context->lpVtbl->IASetVertexBuffers(context, 0, 1, &d3d11->frame.vbo,
         &stride, &offset);
   context->lpVtbl->OMSetRenderTargets(context, 1, &target, NULL);
   if (blend_state)
      context->lpVtbl->OMSetBlendState(context, blend_state, NULL,
            D3D11_DEFAULT_SAMPLE_MASK);
   d3d11_views_vp(dst, &vp);
   sc.left   = VIDEO_POS_X(cut->pos);
   sc.top    = VIDEO_POS_Y(cut->pos);
   sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
   sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
   context->lpVtbl->RSSetState(context, d3d11->scissor_enabled);
   context->lpVtbl->RSSetViewports(context, 1, &vp);
   context->lpVtbl->RSSetScissorRects(context, 1, &sc);
   context->lpVtbl->Draw(context, 4, 0);
   context->lpVtbl->PSSetShaderResources(context, 0, SLANG_NUM_BINDINGS,
         null_srvs);
}

static void d3d11_views_compose(d3d11_video_t *d3d11,
      const struct d3d11_views_draw *d, const video_views_placement_t *p,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      d3d11_chain_t *c, bool nearest, bool again)
{
   static const float whole[4]   = { 0.0f, 0.0f, 1.0f, 1.0f };
   const video_views_map_t *map  = &d->video_info->views;
   unsigned flags                = p->flags;
   bool image                    = (flags & VIDEO_VIEWS_PLACEMENT_IMAGE) != 0;
   bool blank                    = (flags & VIDEO_VIEWS_PLACEMENT_BLANK) != 0;
   bool layer                    = (flags & VIDEO_VIEWS_PLACEMENT_LAYER) != 0;
   bool member                   = map->stack.count && d->compose_ready
      && (layer || (flags & VIDEO_VIEWS_PLACEMENT_STACK_ROOT));
   unsigned screen               = image ? p->view : map->views[p->view].screen;
   unsigned style                = layer ? VIDEO_VIEWS_PLACEMENT_BLEND(flags)
      : RETRO_VIDEO_SCREEN_BLEND_NONE;
   math_matrix_4x4 scratch;
   const math_matrix_4x4 *mvp;
   float rect[4], clamp[4], opts[4];
   D3D11ShaderResourceView src_view;
   D3D11DeviceContext ctx        = d3d11->context;

   (void)again;
   if (layer && !member)
      return;

   mvp = video_views_member_mvp(&d3d11->ubo_values.mvp, p, &scratch);

   if (c)
   {
      if (c->final)
      {
         float tw = (float)c->final->desc.Width;
         float th = (float)c->final->desc.Height;
         D3D11SamplerState sampler =
            (!c->lent && c->unspec == RARCH_FILTER_UNSPEC && nearest)
            ? d3d11->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE]
            : d3d11->samplers[c->unspec][RARCH_WRAP_EDGE];
         bool linear = sampler
            == d3d11->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
         if (member && d->compose_ready)
         {
            D3D11ShaderResourceView final_view = c->final->view;
            DXGI_FORMAT unorm_fmt              = DXGI_FORMAT_UNKNOWN;
            int unorm_slot = d3d11_srgb_unorm_slot(c->final->desc.Format,
                  &unorm_fmt);
            d3d11_texture_t *final_u = unorm_slot >= 0
               ? &d3d11->views.final_unorm[unorm_slot] : NULL;
            memcpy(rect, whole, sizeof(rect));
            clamp[0] = 0.5f / tw;
            clamp[1] = 0.5f / th;
            clamp[2] = 1.0f - 0.5f / tw;
            clamp[3] = 1.0f - 0.5f / th;
            if (     final_u
                  && final_u->handle
                  && final_u->view
                  && final_u->desc.Format == unorm_fmt
                  && final_u->desc.Width >= c->final->desc.Width
                  && final_u->desc.Height >= c->final->desc.Height)
            {
               D3D11_BOX box;
               float fw   = (float)final_u->desc.Width;
               float fh   = (float)final_u->desc.Height;
               box.left   = 0;
               box.top    = 0;
               box.front  = 0;
               box.right  = c->final->desc.Width;
               box.bottom = c->final->desc.Height;
               box.back   = 1;
               ctx->lpVtbl->CopySubresourceRegion(ctx,
                     (D3D11Resource)final_u->handle,
                     0, 0, 0, 0, (D3D11Resource)c->final->handle, 0, &box);
               final_view = final_u->view;
               rect[0]    = 0.0f;
               rect[1]    = 0.0f;
               rect[2]    = tw / fw;
               rect[3]    = th / fh;
               clamp[0]   = 0.5f / fw;
               clamp[1]   = 0.5f / fh;
               clamp[2]   = rect[2] - 0.5f / fw;
               clamp[3]   = rect[3] - 0.5f / fh;
            }
            opts[0] = layer ? map->stack.layers[screen].opacity : 1.0f;
            opts[1] = (float)style;
            opts[2] = (float)(image && (map->image_argb & (1u << p->view)));
            opts[3] = linear ? 1.0f : 0.0f;
            d3d11_views_compose_draw(d3d11, d->target, final_view,
                  mvp, rect, clamp, dst, cut, linear, opts);
         }
         else
         {
            D3D11_VIEWPORT vp;
            D3D11_RECT sc;
            D3D11ShaderResourceView none = NULL;
            clamp[0] = 0.5f / tw;
            clamp[1] = 0.5f / th;
            clamp[2] = 1.0f - 0.5f / tw;
            clamp[3] = 1.0f - 0.5f / th;
            ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &d->target, NULL);
            d3d11_views_bind(d3d11);
            d3d11_views_ubo(d3d11, mvp, whole, clamp, NULL);
            ctx->lpVtbl->PSSetShader(ctx, d3d11->views.rect.ps, NULL, 0);
            ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &c->final->view);
            ctx->lpVtbl->PSSetSamplers(ctx, 0, 1, &sampler);
            d3d11_views_vp(dst, &vp);
            sc.left   = VIDEO_POS_X(cut->pos);
            sc.top    = VIDEO_POS_Y(cut->pos);
            sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
            sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
            ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
            ctx->lpVtbl->RSSetScissorRects(ctx, 1, &sc);
            ctx->lpVtbl->Draw(ctx, 4, 0);
            ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
         }
         return;
      }

      if (!layer || style == RETRO_VIDEO_SCREEN_BLEND_NONE)
      {
         d3d11_views_draw_last_pass(d3d11, c, d->target,
               (member && d->compose_ready)
                  ? d3d11->views.blend_stack[RETRO_VIDEO_SCREEN_BLEND_NONE]
                  : NULL,
               mvp, VIDEO_VIEWS_PLACEMENT_TURN(flags), dst, cut);
         if (member && d->compose_ready)
            d3d11_views_alpha(d3d11, d3d11->views.alpha_value);
         return;
      }

      if (!d3d11->views.member_target.made)
         return;
      {
         video_views_rect_t mv;
         float mw = (float)d3d11->views.member.desc.Width;
         float mh = (float)d3d11->views.member.desc.Height;
         mv.pos   = 0;
         mv.dims  = dst->dims;
         d3d11_views_draw_last_pass(d3d11, c, d3d11->views.member.rt_view,
               d3d11->blend_disable, mvp,
               VIDEO_VIEWS_PLACEMENT_TURN(flags), &mv, &mv);
         rect[0]  = 0.0f;
         rect[1]  = 0.0f;
         rect[2]  = (float)VIDEO_SCALE_W(dst->dims) / mw;
         rect[3]  = (float)VIDEO_SCALE_H(dst->dims) / mh;
         clamp[0] = 0.5f / mw;
         clamp[1] = 0.5f / mh;
         clamp[2] = rect[2] - 0.5f / mw;
         clamp[3] = rect[3] - 0.5f / mh;
         opts[0]  = map->stack.layers[screen].opacity;
         opts[1]  = (float)style;
         opts[2]  = (float)(image && (map->image_argb & (1u << p->view)));
         opts[3]  = 0.0f;
         d3d11_views_compose_draw(d3d11, d->target,
               d3d11->views.member.view, &d3d11->ubo_values.mvp,
               rect, clamp, dst, cut, false, opts);
      }
      return;
   }

   if (blank)
   {
      src_view = d3d11->sprites.white.view;
      memcpy(rect, whole, sizeof(rect));
      clamp[0] = clamp[1] = clamp[2] = clamp[3] = 0.5f;
   }
   else if (image)
   {
      d3d11_texture_t *tex = (d3d11_texture_t*)map->image_tex[p->view];
      float tw, th;
      if (!tex || !tex->view)
         return;
      tw       = (float)tex->desc.Width;
      th       = (float)tex->desc.Height;
      src_view = d->hdr ? NULL : tex->view;
      memcpy(rect, whole, sizeof(rect));
      clamp[0] = 0.5f / tw;
      clamp[1] = 0.5f / th;
      clamp[2] = 1.0f - 0.5f / tw;
      clamp[3] = 1.0f - 0.5f / th;
   }
   else
   {
      const struct retro_video_view *v = &map->views[p->view];
      bool use_unorm = member && d->compose_ready && d->src_unorm;
      unsigned dims  = use_unorm ? d->src_unorm_dims : d->src_dims;
      float tw       = (float)VIDEO_SCALE_W(dims);
      float th       = (float)VIDEO_SCALE_H(dims);
      src_view       = use_unorm ? d->src_unorm : d->src;
      rect[0]        = (float)v->x / tw;
      rect[1]        = (float)v->y / th;
      rect[2]        = (float)(v->x + v->width)  / tw;
      rect[3]        = (float)(v->y + v->height) / th;
      clamp[0]       = rect[0] + 0.5f / tw;
      clamp[1]       = rect[1] + 0.5f / th;
      clamp[2]       = rect[2] - 0.5f / tw;
      clamp[3]       = rect[3] - 0.5f / th;
   }

   if (member && d->compose_ready)
   {
      opts[0] = layer ? map->stack.layers[screen].opacity : 1.0f;
      opts[1] = (float)style;
      opts[2] = blank ? -1.0f
         : (float)(image && (map->image_argb & (1u << p->view)));
      opts[3] = !nearest ? 1.0f : 0.0f;
      d3d11_views_compose_draw(d3d11, d->target, src_view, mvp,
            rect, clamp, dst, cut, !nearest, opts);
      return;
   }

   {
      D3D11_VIEWPORT vp;
      D3D11_RECT sc;
      D3D11ShaderResourceView none = NULL;
      ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &d->target, NULL);
      d3d11_views_bind(d3d11);
      d3d11_views_ubo(d3d11, mvp, rect, clamp, NULL);
      ctx->lpVtbl->PSSetShader(ctx, d3d11->views.rect.ps, NULL, 0);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &src_view);
      ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
            &d3d11->samplers[nearest ? RARCH_FILTER_NEAREST
            : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
      d3d11_views_vp(dst, &vp);
      sc.left   = VIDEO_POS_X(cut->pos);
      sc.top    = VIDEO_POS_Y(cut->pos);
      sc.right  = sc.left + (LONG)VIDEO_SCALE_W(cut->dims);
      sc.bottom = sc.top  + (LONG)VIDEO_SCALE_H(cut->dims);
      ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
      ctx->lpVtbl->RSSetScissorRects(ctx, 1, &sc);
      ctx->lpVtbl->Draw(ctx, 4, 0);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
   }
}

static bool d3d11_views_has_stack(const video_views_layout_t *layout)
{
   unsigned i;
   for (i = 0; i < layout->num_placements; i++)
      if (layout->placements[i].flags
            & (VIDEO_VIEWS_PLACEMENT_STACK_ROOT | VIDEO_VIEWS_PLACEMENT_LAYER))
         return true;
   return false;
}

static d3d11_chain_t *d3d11_views_placement_chain(
      const video_frame_info_t *info, const video_views_placement_t *p,
      d3d11_chain_t **chains, const video_views_picks_t *picks,
      unsigned direct)
{
   if (p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE)
      return info->views.image_tex[p->view]
         ? (d3d11_chain_t*)picks->image[p->view] : NULL;
   return (direct & (1u << p->view)) ? NULL : chains[p->view];
}

static bool d3d11_views_chains_in_place(const video_frame_info_t *video_info,
      d3d11_chain_t *const *chains, unsigned direct)
{
   unsigned i;
   bool any = false;
   for (i = 0; i < video_info->views.num_views; i++)
   {
      unsigned k;
      const d3d11_chain_t *c = chains[i];
      if (!c || (direct & (1u << i)))
         continue;
      any = true;
      if (d3d11_chain_history(c))
         return false;
      for (k = 0; k < c->shader_preset->passes; k++)
         if (!c->pass[k].semantics.frame_in_place)
            return false;
   }
   return any;
}

static bool d3d11_views_prepare_compose(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info,
      const video_views_layout_t *layout, d3d11_chain_t **chains,
      const video_views_picks_t *picks, unsigned direct, bool all_areas,
      unsigned target_dims, bool views_stack, bool views_unorm,
      unsigned *used_out)
{
   unsigned i;
   unsigned used       = 0;
   unsigned member_dims = 0;
   bool need_src_unorm = false;

   if (used_out)
      *used_out = 0;

   if (views_unorm)
   {
      if (!d3d11_vv_target_ensure(d3d11, &d3d11->views.stack_target,
               &d3d11->views.stack_canvas, target_dims))
         return false;
      used |= D3D11_VIEWS_USED_STACK_CANVAS;
   }

   if (views_stack)
   {
      for (i = 0; i < layout->num_placements; i++)
      {
         video_views_rect_t cut;
         const video_views_placement_t *p = &layout->placements[i];
         bool layer  = (p->flags & VIDEO_VIEWS_PLACEMENT_LAYER) != 0;
         bool member = layer || (p->flags & VIDEO_VIEWS_PLACEMENT_STACK_ROOT);
         d3d11_chain_t *c;
         if (     !member
               || (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
               || (!all_areas && p->area)
               || !video_views_visible(layout, p, target_dims, &cut))
            continue;
         c = d3d11_views_placement_chain(video_info, p, chains, picks, direct);
         if (!c)
         {
            if (!(p->flags & VIDEO_VIEWS_PLACEMENT_IMAGE))
               need_src_unorm = true;
            continue;
         }
         if (     layer
               && VIDEO_VIEWS_PLACEMENT_BLEND(p->flags)
                  != RETRO_VIDEO_SCREEN_BLEND_NONE)
            member_dims = VIDEO_SCALE_MAX(member_dims, p->dst.dims);
      }
   }

   if (need_src_unorm)
   {
      D3D11ShaderResourceView src_view = d3d11->hw_direct.view
         ? d3d11->hw_direct.view : d3d11->chain.history[0].view;
      DXGI_FORMAT src_unorm_fmt        = d3d11_views_srv_unorm(src_view);
      if (src_unorm_fmt != DXGI_FORMAT_UNKNOWN)
      {
         if (!d3d11_views_ensure_unorm(d3d11, &d3d11->views.src_unorm,
                  d3d11->views.frame_dims, src_unorm_fmt))
            return false;
         used |= D3D11_VIEWS_USED_SRC_UNORM;
      }
   }

   if (member_dims)
   {
      unsigned w        = (VIDEO_SCALE_W(member_dims) + 63u) & ~63u;
      unsigned h        = (VIDEO_SCALE_H(member_dims) + 63u) & ~63u;
      unsigned capacity = VIDEO_SCALE_MAX(member_dims,
            VIDEO_SCALE_MIN(target_dims, VIDEO_SCALE_PACK(w, h)));
      if (!d3d11_vv_target_ensure(d3d11, &d3d11->views.member_target,
               &d3d11->views.member,
               VIDEO_SCALE_MAX(d3d11->views.member_target.dims, capacity)))
         return false;
      used |= D3D11_VIEWS_USED_MEMBER;
   }

   if (used_out)
      *used_out = used;
   d3d11->views.compose_used |= used;
   return true;
}

/* Retire shared compose targets only when neither main nor any secondary
 * window used them on a fresh frame. */
static void d3d11_views_compose_gc(d3d11_video_t *d3d11)
{
   unsigned k;
   unsigned used = d3d11->views.compose_used;
   if (!(used & D3D11_VIEWS_USED_STACK_CANVAS)
         && d3d11->views.stack_target.made)
      d3d11_vv_target_drop(d3d11, &d3d11->views.stack_target,
            &d3d11->views.stack_canvas);
   if (!(used & D3D11_VIEWS_USED_MEMBER)
         && d3d11->views.member_target.made)
      d3d11_vv_target_drop(d3d11, &d3d11->views.member_target,
            &d3d11->views.member);
   if (!(used & D3D11_VIEWS_USED_SRC_UNORM)
         && d3d11->views.src_unorm.handle)
      d3d11_views_retire(d3d11, &d3d11->views.src_unorm);
   for (k = 0; k < D3D11_VIEWS_FINAL_UNORM_SLOTS; k++)
      if (!(used & (D3D11_VIEWS_USED_FINAL_UNORM << k))
            && d3d11->views.final_unorm[k].handle)
         d3d11_views_retire(d3d11, &d3d11->views.final_unorm[k]);
}

/* Whether this frame draws its views, with each drawn view's chain
 * picked and the rectangle its first placement takes; in *blend whether
 * they draw into the canvas, in *direct the views, a bit a view, drawn
 * straight from the frame (the stock chain's), in *in_place whether the
 * other views' chains read each view where it lies in the frame, and in
 * *copies whether they take copies of theirs instead. @hdr: the views
 * are read in the HDR encoding of the main preset, which only its
 * chains write; a map with a screen drawn otherwise is drawn whole. */
static bool d3d11_views_setup(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, const void *frame, bool hdr,
      DXGI_FORMAT target_fmt, bool *blend, bool *stack_unorm,
      unsigned *direct, bool *in_place, bool *copies,
      d3d11_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks, bool *compose_retry)
{
   unsigned i;
   bool views;
   bool all_areas;
   unsigned target_dims;
   bool views_stack;
   bool views_unorm;
   unsigned chained                   = 0;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen = video_info->views.num_views && layout->offscreen;
   bool stock     = !video_info->shader_active
      || !d3d11->chain.shader_preset || !d3d11->chain.shader_preset->passes;

   *stack_unorm   = false;
   *compose_retry = false;
   if (video_info->views.num_views && !d3d11->views.tried)
      d3d11_views_init(d3d11);
   /* Anaglyph and interlaced draw both eyes into the canvas, or without
    * one only the left eye's area into the window. */
   *blend = offscreen && !d3d11->views.failed
      && d3d11_vv_target_ensure(d3d11, &d3d11->views.canvas_target,
            &d3d11->views.canvas, layout->canvas_dims);
   /* A real frame without the blend modes frees the canvas. */
   if (frame && !offscreen)
      d3d11_vv_target_drop(d3d11, &d3d11->views.canvas_target,
            &d3d11->views.canvas);
   /* Without a preset every view is drawn from the frame alike */
   hdr = hdr && !stock;
   /* A rolling scanline is drawn by the frame's own draw. */
   views = video_info->views.num_views
      && d3d11_views_allowed(d3d11)
      && !(hdr && ((video_info->views.unshaded | video_info->views.own)
            & ~(video_info->views.left_out | video_info->views.blank)))
      && !(video_info->shader_subframes > 1 && video_info->scan_subframes)
      && video_views_fit_frame(&video_info->views,
            d3d11->views.frame_dims);
   if (views && !stock)
      d3d11_views_build_chains(d3d11);
   all_areas   = *blend || !layout->offscreen;
   target_dims = *blend ? layout->canvas_dims : video_info->dims;
   views = views
      && d3d11_vv_pick_chains(d3d11, &d3d11->views.chains,
            &video_info->views, layout, stock, all_areas, target_dims,
            chains, rects, picks);
   *blend    = views && *blend;
   *direct   = views ? picks->stocked : 0;
   views_stack = views && d3d11_views_blends_ready(d3d11, video_info->shader_active)
      && video_info->views.stack.count && d3d11_views_has_stack(layout);
   views_unorm = views_stack && !*blend
      && !d3d11_format_stack_unorm(target_fmt);
   if (!d3d11_views_prepare_compose(d3d11, video_info, layout, chains, picks,
            *direct, all_areas, target_dims, views_stack, views_unorm, NULL))
   {
      d3d11_views_compose_fail(d3d11, video_info->dims);
      *compose_retry = true;
      *blend         = false;
      *direct        = 0;
      *in_place      = false;
      *copies        = false;
      return false;
   }
   *stack_unorm = views_unorm;
   for (i = 0; views && i < video_info->views.num_views; i++)
      if (chains[i] && !(*direct & (1u << i)))
         chained |= 1u << i;
   /* Chains keeping no history whose passes all read the frame where it
    * lies read each view there too: no copy. */
   *in_place = chained != 0
      && d3d11_views_chains_in_place(video_info, chains, *direct);
   *copies = chained && !*in_place;
   if (*direct && !d3d11->views.direct_seen)
   {
      d3d11->views.direct_seen = true;
      RARCH_LOG("[D3D11] Views drawn straight from the frame.\n");
   }
   if (*in_place && !d3d11->views.in_place_seen)
   {
      d3d11->views.in_place_seen = true;
      RARCH_LOG("[D3D11] Views' presets read the frame where it lies.\n");
   }
   return views;
}

/* What each views draw of a frame reads: the frame's texture, and for
 * chains a software frame's pixels each view is written straight in
 * from, whether they read the view in place, and whether the frame is
 * a @fresh one, which pushes their history; whether the game's views
 * take the stock chain (@stock) */
struct d3d11_views_src
{
   uint64_t frame_count;
   D3D11ShaderResourceView view;
   const void *sw;
   unsigned pitch;
   unsigned direct;
   /* Image screens whose chains have run this frame */
   unsigned imaged;
   bool stock;
   bool in_place;
   bool fresh;
   bool one_subframe;
   /* The views are read in the main preset's HDR encoding */
   bool hdr;
   bool compose;
   bool stack_unorm;
};

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Image screen @s's chain @c made ready to read its picture whole, and
 * its passes drawn but for a last pass that draws into each placement,
 * the first @vp_dims in size */
static void d3d11_views_image_passes(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, d3d11_chain_t *c, unsigned s,
      unsigned vp_dims, bool fresh, uint64_t frame_count,
      bool one_subframe)
{
   unsigned i;
   struct retro_video_view v;
   const video_views_map_t *map = &video_info->views;
   d3d11_texture_t *tex         = (d3d11_texture_t*)map->image_tex[s];

   memset(&v, 0, sizeof(v));
   v.width  = VIDEO_SCALE_W(map->image_dims[s]);
   v.height = VIDEO_SCALE_H(map->image_dims[s]);
   /* a file's passes that set no filter take the screen's */
   if (c->lent)
      c->unspec = (map->nearest & (1u << s))
         ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR;
   c->upright              = true;
   c->history[0].size_data = tex->size_data;
   /* history is taken from the picture once it can be, then again only
    * until each slot holds it after a change. Copied, not borrowed: an
    * update of the picture spares only the media chain's history. */
   gfx_media_history_begin(&tex->media_history, (uintptr_t)c,
         c->media_source == (uintptr_t)tex, c->history_made
            && c->history[0].handle && c->history[0].view
            && c->rt_frame_dims == map->image_dims[s]);
   c->media_source  = (uintptr_t)tex;
   c->media_history = &tex->media_history;
   d3d11_views_chain_frame(d3d11, c, &v, vp_dims, tex->view,
         map->image_dims[s], !d3d11_chain_history(c),
         fresh || !c->history_made, NULL, 0);
   c->media_history = NULL;
   c->mvp_last_pass = d3d11->ubo_values.mvp;
   d3d11_chain_frame(d3d11, c, video_info, frame_count, one_subframe);
   for (i = 0; i < c->shader_preset->passes; i++)
   {
      c->pass[i].rotation        = 0;
      c->pass[i].source_hdr      = 0;
      c->pass[i].core_aspect     = map->image_aspect[s];
      c->pass[i].core_aspect_rot = map->image_aspect[s];
   }
   c->final = d3d11_chain_render(d3d11, c, c->frame_view, NULL);
}
#endif

/* Draws @layout's views of @src into @rtv, sized @dims, or with @blend
 * into @canvas, whose halves one pass then blends into @rtv: those in
 * @src's direct, a bit a view, straight from the frame, the others each
 * through its chain in @chains, whose passes are drawn first; image
 * screens through the chains @picks gives them, whose passes are drawn
 * first unless in @src's imaged. Returns the image screens drawn
 * through their chains. */
static unsigned d3d11_views_render(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info,
      const video_views_layout_t *layout, unsigned dims,
      const d3d11_texture_t *canvas, d3d11_chain_t **chains,
      const video_views_picks_t *picks,
      const video_views_rect_t *rects, D3D11RenderTargetView rtv,
      bool blend, const struct d3d11_views_src *src)
{
   static const float clear[4]        = { 0.0f, 0.0f, 0.0f, 0.0f };
   static const float clear_opaque[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   unsigned i;
   struct d3d11_views_draw d;
   D3D11ShaderResourceView none       = NULL;
   D3D11DeviceContext ctx             = d3d11->context;
   D3D11ShaderResourceView view       = src->view;
   bool views_stack                   = src->compose
      && d3d11_views_blends_ready(d3d11, video_info->shader_active)
      && video_info->views.stack.count
      && d3d11_views_has_stack(layout);
   bool views_unorm                   = views_stack && !blend
      && src->stack_unorm && d3d11->views.stack_target.made;
   D3D11RenderTargetView target       = blend ? canvas->rt_view
      : views_unorm ? d3d11->views.stack_canvas.rt_view : rtv;
   unsigned imaged                    = 0;
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d11_chain_t *image_chains[RETRO_VIDEO_SCREENS_MAX];
   video_views_rect_t image_rects[RETRO_VIDEO_SCREENS_MAX];

   imaged = d3d11_vv_imaged(layout, &video_info->views,
         blend || !layout->offscreen,
         blend ? layout->canvas_dims : dims, picks,
         image_chains, image_rects);
#endif

   /* Secondary windows run after main UI/sprites, which leave scissor,
    * alpha blend, point topology and the sprite VBO bound. */
   {
      UINT stride = sizeof(d3d11_vertex_t);
      UINT offset = 0;
      ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_disabled);
      ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blend_disable, NULL,
            D3D11_DEFAULT_SAMPLE_MASK);
      ctx->lpVtbl->IASetPrimitiveTopology(ctx,
            D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &d3d11->frame.vbo,
            &stride, &offset);
   }

   for (i = 0; i < video_info->views.num_views; i++)
   {
      d3d11_chain_t *c = chains[i];
      if (!c || (src->direct & (1u << i)))
         continue;
      /* an own chain's passes that set no filter take its view's */
      if (c->lent)
         c->unspec = (picks->nearest & (1u << i))
            ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR;
      d3d11_views_chain_frame(d3d11, c, &video_info->views.views[i],
            rects[i].dims, view, d3d11->views.src_dims, src->in_place,
            src->fresh, src->sw, src->pitch);
      d3d11_chain_frame(d3d11, c, video_info, src->frame_count,
            src->one_subframe);
      c->final = d3d11_chain_render(d3d11, c, c->frame_view, NULL);
   }
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   for (i = 0; i < RETRO_VIDEO_SCREENS_MAX; i++)
      if (imaged & ~src->imaged & (1u << i))
         d3d11_views_image_passes(d3d11, video_info, image_chains[i], i,
               image_rects[i].dims, src->fresh, src->frame_count,
               src->one_subframe);
#endif

   d3d11->views.alpha_value      = 255;
   d3d11->views.compose_used_cur = 0;
   d.src_unorm                   = NULL;
   d.src_unorm_dims              = 0;
   if (views_stack)
   {
      unsigned final_dims[D3D11_VIEWS_FINAL_UNORM_SLOTS];
      DXGI_FORMAT final_fmt[D3D11_VIEWS_FINAL_UNORM_SLOTS];
      unsigned k;
      unsigned dst_dims     = blend ? layout->canvas_dims : dims;
      bool all_areas        = blend || !layout->offscreen;
      memset(final_dims, 0, sizeof(final_dims));
      memset(final_fmt,  0, sizeof(final_fmt));
      for (i = 0; i < layout->num_placements; i++)
      {
         video_views_rect_t cut;
         d3d11_chain_t *c;
         const video_views_placement_t *p = &layout->placements[i];
         if (     !(p->flags & (VIDEO_VIEWS_PLACEMENT_LAYER
                     | VIDEO_VIEWS_PLACEMENT_STACK_ROOT))
               || (p->flags & VIDEO_VIEWS_PLACEMENT_BLANK)
               || (!all_areas && p->area)
               || !video_views_visible(layout, p, dst_dims, &cut))
            continue;
         c = d3d11_views_placement_chain(video_info, p, chains, picks,
               src->direct);
         if (c && c->final)
         {
            DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
            int slot        = d3d11_srgb_unorm_slot(c->final->desc.Format,
                  &fmt);
            if (slot >= 0)
            {
               final_dims[slot] = VIDEO_SCALE_MAX(final_dims[slot],
                     VIDEO_SCALE_PACK(c->final->desc.Width,
                        c->final->desc.Height));
               final_fmt[slot]  = fmt;
            }
         }
      }
      for (k = 0; k < D3D11_VIEWS_FINAL_UNORM_SLOTS; k++)
      {
         unsigned cur_dims;
         if (!final_dims[k])
            continue;
         cur_dims = d3d11->views.final_unorm[k].handle
            ? VIDEO_SCALE_PACK(d3d11->views.final_unorm[k].desc.Width,
                  d3d11->views.final_unorm[k].desc.Height) : 0;
         if (!d3d11_views_ensure_unorm(d3d11, &d3d11->views.final_unorm[k],
                  VIDEO_SCALE_MAX(cur_dims, final_dims[k]), final_fmt[k]))
         {
            d3d11_views_compose_fail(d3d11, video_info->dims);
            views_stack = false;
            views_unorm = false;
            target      = blend ? canvas->rt_view : rtv;
            break;
         }
         d3d11->views.compose_used     |= D3D11_VIEWS_USED_FINAL_UNORM << k;
         d3d11->views.compose_used_cur |= D3D11_VIEWS_USED_FINAL_UNORM << k;
      }

      if (     views_stack && d3d11->views.src_unorm.handle
            && d3d11->views.src_unorm.view
            && d3d11_views_srv_unorm(src->view)
               == d3d11->views.src_unorm.desc.Format)
      {
         if (!d3d11->views.src_unorm_copied)
         {
            D3D11Resource res = NULL;
            src->view->lpVtbl->GetResource(src->view, &res);
            if (res)
            {
               D3D11_BOX box;
               box.left   = 0;
               box.top    = 0;
               box.front  = 0;
               box.right  = d3d11->views.src_unorm.desc.Width;
               box.bottom = d3d11->views.src_unorm.desc.Height;
               box.back   = 1;
               ctx->lpVtbl->CopySubresourceRegion(ctx,
                     (D3D11Resource)d3d11->views.src_unorm.handle,
                     0, 0, 0, 0, res, 0, &box);
               Release(res);
               d3d11->views.src_unorm_copied = true;
            }
         }
         if (d3d11->views.src_unorm_copied)
         {
            d.src_unorm      = d3d11->views.src_unorm.view;
            d.src_unorm_dims = VIDEO_SCALE_PACK(
                  d3d11->views.src_unorm.desc.Width,
                  d3d11->views.src_unorm.desc.Height);
         }
      }
   }

   d3d11_views_bind(d3d11);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &target, NULL);
   if (blend || views_stack)
      ctx->lpVtbl->ClearRenderTargetView(ctx, target,
            views_stack ? clear_opaque : clear);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blend_disable, NULL,
         D3D11_DEFAULT_SAMPLE_MASK);
   ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_enabled);

   d.video_info    = video_info;
   d.target        = target;
   d.src           = src->view;
   d.src_dims      = d3d11->views.src_dims;
   d.hdr           = src->hdr;
   d.compose_ready = views_stack;
   d3d11_vv_draw_placements(d3d11, &d, layout, chains,
         blend || !layout->offscreen,
         blend ? layout->canvas_dims : dims, picks, src->direct);
   ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_disabled);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blend_disable, NULL,
         D3D11_DEFAULT_SAMPLE_MASK);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);

   if (blend)
   {
      D3D11_VIEWPORT vp;
      vp.TopLeftX = 0.0f;
      vp.TopLeftY = 0.0f;
      vp.Width    = (float)VIDEO_SCALE_W(dims);
      vp.Height   = (float)VIDEO_SCALE_H(dims);
      vp.MinDepth = 0.0f;
      vp.MaxDepth = 1.0f;
      ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, NULL);
      d3d11_views_bind(d3d11);
      d3d11_views_quad(d3d11,
            (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
            ? &d3d11->views.interlaced : &d3d11->views.anaglyph,
            canvas->view,
            d3d11->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE], &vp);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
   }
   else if (views_unorm)
   {
      D3D11_VIEWPORT vp;
      vp.TopLeftX = 0.0f;
      vp.TopLeftY = 0.0f;
      vp.Width    = (float)VIDEO_SCALE_W(dims);
      vp.Height   = (float)VIDEO_SCALE_H(dims);
      vp.MinDepth = 0.0f;
      vp.MaxDepth = 1.0f;
      ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, NULL);
      d3d11_views_bind(d3d11);
      d3d11_views_quad(d3d11, &d3d11->views.rect,
            d3d11->views.stack_canvas.view,
            d3d11->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE], &vp);
      ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
   }
   return imaged;
}

/* Moves UI drawing into the UI layer, laid out at one eye's size */
static void d3d11_views_ui_begin(d3d11_video_t *d3d11,
      video_frame_info_t *video_info)
{
   static const float clear[4]        = { 0.0f, 0.0f, 0.0f, 0.0f };
   D3D11DeviceContext ctx             = d3d11->context;
   const video_views_layout_t *layout = &video_info->views_layout;
   unsigned w                         = VIDEO_SCALE_W(layout->ui_dims);
   unsigned h                         = VIDEO_SCALE_H(layout->ui_dims);

   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &d3d11->views.ui.rt_view, NULL);
   ctx->lpVtbl->ClearRenderTargetView(ctx, d3d11->views.ui.rt_view, clear);

   /* Menus and widgets size from video_info->dims, fonts from the
    * viewport and vp.full_dims. */
   video_views_ui_enter(&d3d11->views.saved, &video_info->dims,
         &d3d11->vp.full_dims, layout->ui_dims);
   d3d11->views.saved_viewport = d3d11->viewport;
   d3d11->views.saved_scissor  = d3d11->scissor;
   d3d11->views.saved_blend    = d3d11->blend_enable;
   d3d11->viewport.TopLeftX    = 0.0f;
   d3d11->viewport.TopLeftY    = 0.0f;
   d3d11->viewport.Width       = (float)w;
   d3d11->viewport.Height      = (float)h;
   d3d11->scissor.left         = 0;
   d3d11->scissor.top          = 0;
   d3d11->scissor.right        = (LONG)w;
   d3d11->scissor.bottom       = (LONG)h;
   d3d11->blend_enable         = d3d11->views.blend_ui;
   ctx->lpVtbl->RSSetViewports(ctx, 1, &d3d11->viewport);
}

/* Back onto @rtv, and the UI layer into each eye's area. It was drawn
 * over transparent black, so its colour is premultiplied. */
static void d3d11_views_ui_end(d3d11_video_t *d3d11,
      video_frame_info_t *video_info, D3D11RenderTargetView rtv)
{
   unsigned a;
   D3D11ShaderResourceView none       = NULL;
   D3D11DeviceContext ctx             = d3d11->context;
   const video_views_layout_t *layout = &video_info->views_layout;
   /* Only full side by side places it unscaled. */
   D3D11SamplerState sampler          = d3d11->samplers[
      (layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
      ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];

   d3d11->blend_enable  = d3d11->views.saved_blend;
   d3d11->viewport      = d3d11->views.saved_viewport;
   d3d11->scissor       = d3d11->views.saved_scissor;
   video_views_ui_leave(&d3d11->views.saved, &video_info->dims,
         &d3d11->vp.full_dims);

   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &rtv, NULL);
   d3d11_views_bind(d3d11);
   ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_disabled);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->views.blend_layer, NULL,
         D3D11_DEFAULT_SAMPLE_MASK);
   for (a = 0; a < layout->num_areas; a++)
   {
      D3D11_VIEWPORT vp;
      d3d11_views_vp(&layout->areas[a], &vp);
      d3d11_views_quad(d3d11, &d3d11->views.layer, d3d11->views.ui.view,
            sampler, &vp);
   }
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &d3d11->viewport);
   ctx->lpVtbl->RSSetState(ctx, d3d11->scissor_enabled);
}

static void d3d11_set_view_count(void *data, unsigned count)
{
   unsigned i;
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11)
      return;
   d3d11->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   for (i = d3d11->views.chains.count; i < RETRO_VIDEO_VIEWS_MAX; i++)
      d3d11->views.chains.stock[i] = NULL;
   d3d11_views_free_chains(d3d11, d3d11->views.chains.count);
}

/* The frame that first draws a view copies its chain: nothing to load */
static bool d3d11_grow_view_count(void *data, unsigned count)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11)
      return false;
   d3d11->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   return true;
}

static void d3d11_sprites_begin(d3d11_video_t *d3d11)
{
   ID3D11DeviceContext *context = d3d11->context;
   context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
   {
      d3d11_shader_t *shader = d3d11_sprite_shader(d3d11);
      context->lpVtbl->IASetInputLayout(context, shader->layout);
      context->lpVtbl->VSSetShader(context, shader->vs, NULL, 0);
      context->lpVtbl->PSSetShader(context, shader->ps, NULL, 0);
      context->lpVtbl->GSSetShader(context, shader->gs, NULL, 0);
   }
   context->lpVtbl->IASetPrimitiveTopology(context,
         D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   context->lpVtbl->VSSetConstantBuffers(context, 0, 1, &d3d11->ubo);
   context->lpVtbl->PSSetConstantBuffers(
         context, 0, 1, &d3d11->ubo);
   {
      UINT stride = sizeof(d3d11_sprite_t);
      UINT offset = 0;
      context->lpVtbl->IASetVertexBuffers(
            context, 0, 1, &d3d11->sprites.vbo, &stride, &offset);
   }
   d3d11->flags          |= D3D11_ST_FLAG_SPRITES_ENABLE;
}

/* The backdrop over the bound target, under the game's last pass.
 * @hdr: 0 leaves the image SDR, for the composite to encode; 1 encodes
 * it as HDR10, 2 as scRGB. Leaves the frame's strip topology, vertex
 * buffer and blend state. */
static void d3d11_backdrop_draw(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, float hdr)
{
   D3D11_MAPPED_SUBRESOURCE mapped_vbo;
   UINT stride                  = sizeof(d3d11_vertex_t);
   UINT offset                  = 0;
   ID3D11DeviceContext *context = d3d11->context;
   d3d11_texture_t *texture     = (d3d11_texture_t*)video_info->backdrop_texture;
   D3D11_MAP map_type           = D3D11_MAP_WRITE_NO_OVERWRITE;
   struct video_backdrop_quad quads[VIDEO_BACKDROP_QUADS_MAX];
   d3d11_sprite_t *sprite;
   int i;
   int n                        = (int)video_backdrop_quads(video_info->dims,
         video_info->backdrop_dims, video_info->backdrop_scale,
         video_info->backdrop_zoom, quads);

   if (d3d11->sprites.offset + n > d3d11->sprites.capacity)
   {
      d3d11->sprites.offset = 0;
      map_type              = D3D11_MAP_WRITE_DISCARD;
   }
   if (     !d3d11->sprites.vbo
         || FAILED(context->lpVtbl->Map(context,
               (D3D11Resource)d3d11->sprites.vbo, 0, map_type, 0,
               &mapped_vbo)))
      return;
   sprite = (d3d11_sprite_t*)mapped_vbo.pData + d3d11->sprites.offset;
   for (i = 0; i < n; i++, sprite++)
   {
      float rect[8];
      video_backdrop_quad_rect(&quads[i], video_info->dims,
            video_info->backdrop_dims, rect);
      sprite->pos.x           = rect[0];
      sprite->pos.y           = rect[1];
      sprite->pos.w           = rect[2];
      sprite->pos.h           = rect[3];
      sprite->coords.u        = rect[4];
      sprite->coords.v        = rect[5];
      sprite->coords.w        = rect[6];
      sprite->coords.h        = rect[7];
      sprite->params.scaling  = 1.0f;
      sprite->params.rotation = 0.0f;
      sprite->colors[0]       = 0xFFFFFFFF;
      sprite->colors[1]       = 0xFFFFFFFF;
      sprite->colors[2]       = 0xFFFFFFFF;
      sprite->colors[3]       = 0xFFFFFFFF;
   }
   context->lpVtbl->Unmap(context, (D3D11Resource)d3d11->sprites.vbo, 0);

   d3d11_sprites_begin(d3d11);
#ifdef HAVE_DXGI_HDR
   if (hdr == 0.0f)
      context->lpVtbl->PSSetShader(context, d3d11->sprites.shader.ps, NULL, 0);
   else
   {
      D3D11_MAPPED_SUBRESOURCE cb_map;
      if (SUCCEEDED(context->lpVtbl->Map(context,
                  (D3D11Resource)d3d11->sprites.hdr_cb, 0,
                  D3D11_MAP_WRITE_DISCARD, 0, &cb_map)))
      {
         float *vals = (float*)cb_map.pData;
         vals[0]     = hdr;
         vals[1]     = d3d11->hdr.menu_nits;
         vals[2]     = (float)d3d11->hdr.ubo_values.expand_gamut;
         vals[3]     = 0.0f;
         context->lpVtbl->Unmap(context,
               (D3D11Resource)d3d11->sprites.hdr_cb, 0);
      }
      context->lpVtbl->PSSetConstantBuffers(context, 1, 1,
            &d3d11->sprites.hdr_cb);
   }
#else
   (void)hdr;
#endif
   context->lpVtbl->OMSetBlendState(context, d3d11->blend_enable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);
   context->lpVtbl->PSSetShaderResources(context, 0, 1, &texture->view);
   context->lpVtbl->PSSetSamplers(context, 0, 1,
         &d3d11->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   context->lpVtbl->Draw(context, n, d3d11->sprites.offset);
   d3d11->sprites.offset += n;

   d3d11->flags &= ~D3D11_ST_FLAG_SPRITES_ENABLE;
   context->lpVtbl->OMSetBlendState(context, d3d11->blend_disable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);
   context->lpVtbl->IASetPrimitiveTopology(context,
         D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   context->lpVtbl->IASetVertexBuffers(context, 0, 1,
         &d3d11->frame.vbo, &stride, &offset);
}

#ifdef HAVE_MENU
static void d3d11_menu_texture_draw(d3d11_video_t *d3d11)
{
   ID3D11DeviceContext *context = d3d11->context;
   if (    (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE)
         && d3d11->menu.texture.handle)
   {
      if (d3d11->flags & D3D11_ST_FLAG_MENU_FULLSCREEN)
         context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
      else if (d3d11->views.active)
      {
         /* d3d11->vp is the whole window while views draw, so fit the
          * menu to this pass's target here. */
         struct video_viewport vp;
         D3D11_VIEWPORT menu_vp;
         vp.full_dims     = VIDEO_SCALE_PACK(
               (unsigned)d3d11->viewport.Width,
               (unsigned)d3d11->viewport.Height);
         video_driver_update_viewport(&vp, false,
               (d3d11->flags & D3D11_ST_FLAG_KEEP_ASPECT) ? true : false,
               false);
         menu_vp.TopLeftX = (float)VIDEO_POS_X(vp.pos);
         menu_vp.TopLeftY = (float)VIDEO_POS_Y(vp.pos);
         menu_vp.Width    = (float)VIDEO_SCALE_W(vp.dims);
         menu_vp.Height   = (float)VIDEO_SCALE_H(vp.dims);
         menu_vp.MinDepth = 0.0f;
         menu_vp.MaxDepth = 1.0f;
         context->lpVtbl->RSSetViewports(context, 1, &menu_vp);
      }
      else
         context->lpVtbl->RSSetViewports(context, 1, &d3d11->frame.viewport);

      {
         d3d11_shader_t *shader = &d3d11->shaders[VIDEO_SHADER_STOCK_BLEND];
         context->lpVtbl->IASetInputLayout(context, shader->layout);
         context->lpVtbl->VSSetShader(context, shader->vs, NULL, 0);
         context->lpVtbl->PSSetShader(context, shader->ps, NULL, 0);
         context->lpVtbl->GSSetShader(context, shader->gs, NULL, 0);
      }
      {
         UINT stride = sizeof(d3d11_vertex_t);
         UINT offset = 0;
         d3d11->context->lpVtbl->IASetVertexBuffers(
               d3d11->context, 0, 1, &d3d11->menu.vbo, &stride, &offset);
      }
      context->lpVtbl->VSSetConstantBuffers(context, 0, 1, &d3d11->ubo);
      {
         d3d11_texture_t *texture = (d3d11_texture_t*)&d3d11->menu.texture;
         d3d11->context->lpVtbl->PSSetShaderResources(
               d3d11->context, 0, 1,
               &texture->view);
         d3d11->context->lpVtbl->PSSetSamplers(
               d3d11->context, 0, 1,
               (D3D11SamplerState*)&texture->sampler);
      }
      context->lpVtbl->OMSetBlendState(context, d3d11->blend_enable,
            NULL, D3D11_DEFAULT_SAMPLE_MASK);
      context->lpVtbl->IASetPrimitiveTopology(context,
            D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      context->lpVtbl->Draw(context, 4, 0);
      d3d11_sprites_begin(d3d11);
   }
}
#endif

#ifdef D3D11_WINDOWS
/* Events a frame takes from the windows */
#define D3D11_WINDOW_EVENTS 8

/* Window @w's swapchain and canvas let go of */
static void d3d11_window_release(d3d11_video_t *d3d11,
      struct d3d11_window *win)
{
   d3d11_vv_target_drop(d3d11, &win->canvas_target, &win->canvas);
#ifdef HAVE_DXGI_HDR
   d3d11_release_texture(&win->hdr_source);
   memset(&win->hdr_source, 0, sizeof(win->hdr_source));
#endif
   Release(win->rtv);
   Release(win->swap_chain);
   win->rtv        = NULL;
   win->swap_chain = NULL;
   win->dims       = 0;
}

/* Window @w let go: its swapchain, then the window, which @keep leaves
 * up for the next driver, and input stops mapping into it */
static void d3d11_window_retire(d3d11_video_t *d3d11, unsigned w,
      bool keep)
{
   struct d3d11_window *win = &d3d11->windows.win[w];
   d3d11_window_release(d3d11, win);
#ifdef HAVE_DXGI_HDR
   video_driver_set_hdr_window_outcome(w, 0);
#endif
   if (keep)
      win32_video_window_keep(d3d11, &win->native);
   else
      win32_video_window_destroy(d3d11, &win->native);
   video_driver_publish_window_layout(w, 0, 0, NULL, NULL, 0, 0);
   memset(win, 0, sizeof(*win));
   d3d11->windows.held.live &= ~(1u << w);
}

/* At teardown: each window kept as last drawn, and any left over gone */
static void d3d11_windows_free(d3d11_video_t *d3d11)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (d3d11->windows.held.live & (1u << w))
         d3d11_window_retire(d3d11, w, true);
   win32_video_windows_free(d3d11, win32_video_window_destroy);
#ifdef HAVE_DXGI_HDR
   Release(d3d11->windows.hdr_ubo);
   d3d11->windows.hdr_ubo = NULL;
   Release(d3d11->windows.hdr_sprite_cb);
   d3d11->windows.hdr_sprite_cb = NULL;
   d3d11_release_shader(&d3d11->windows.hdr_to_sdr);
#endif
}

/* @win's buffers' format: its HDR mode's, else 8-bit SDR */
static DXGI_FORMAT d3d11_window_format(const struct d3d11_window *win)
{
#ifdef HAVE_DXGI_HDR
   if (win->hdr_made == 2)
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
   if (win->hdr_made == 1)
      return DXGI_FORMAT_R10G10B10A2_UNORM;
#endif
   return DXGI_FORMAT_R8G8B8A8_UNORM;
}

#ifdef HAVE_DXGI_HDR
/* Window @w's HDR mode for this frame, by its display's setting and
 * whether that display is in HDR (asked of its output once it is made,
 * moved or its settings change), and its outcome published where it
 * changed. */
static void d3d11_window_hdr_pick(d3d11_video_t *d3d11,
      const video_windows_frame_t *f, unsigned w, unsigned content)
{
   unsigned word, made;
   struct d3d11_window *win = &d3d11->windows.win[w];
   unsigned asked           = video_windows_held_hdr_values(f,
         &d3d11->windows.held, w)->mode;
   bool colour, output;
   /* Asked of its swapchain only here, not each frame */
   if (win->hdr_flags & D3D11_WINDOW_HDR_CHECK)
   {
      float peak = 0.0f;
      if (dxgi_swapchain_has_color_space(win->swap_chain))
         win->hdr_flags |=  D3D11_WINDOW_HDR_COLOUR;
      else
         win->hdr_flags &= ~D3D11_WINDOW_HDR_COLOUR;
      if (     (win->hdr_flags & D3D11_WINDOW_HDR_COLOUR)
            && dxgi_swapchain_output_hdr(win->swap_chain, &peak))
         win->hdr_flags |=  D3D11_WINDOW_HDR_OUTPUT;
      else
         win->hdr_flags &= ~D3D11_WINDOW_HDR_OUTPUT;
      win->hdr_peak_nits  = peak;
      win->hdr_flags     &= ~D3D11_WINDOW_HDR_CHECK;
      win->hdr_flags     |=  D3D11_WINDOW_HDR_SEND;
   }
   colour = (win->hdr_flags & D3D11_WINDOW_HDR_COLOUR) != 0;
   output = colour && (win->hdr_flags & D3D11_WINDOW_HDR_OUTPUT);
   if (asked > 2)
      asked = 0;
   made = 0;
   if (asked && output)
      made = asked;
   if (made != win->hdr_made)
   {
      win->hdr_made   = (uint8_t)made;
      win->hdr_flags |= D3D11_WINDOW_HDR_SEND;
   }
   /* Drawn through the HDR pass, but for content that pass would copy
    * as it is: then the views draw straight into its buffers, with no
    * source and no pass */
   if (     (made == 1 && content == D3D11_VIEWS_CONTENT_PQ)
         || (made == 2 && content == D3D11_VIEWS_CONTENT_LINEAR))
      win->hdr_flags &= ~D3D11_WINDOW_HDR_ENCODED;
   else if (made || (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE))
      win->hdr_flags |=  D3D11_WINDOW_HDR_ENCODED;
   else
      win->hdr_flags &= ~D3D11_WINDOW_HDR_ENCODED;
   word = video_hdr_outcome_on(video_hdr_outcome_table(made, asked,
            output ? 1 : 0,
            output ? 2 : 0,
              !colour ? VIDEO_HDR_REASON_NOT_SUPPORTED
            : !output ? VIDEO_HDR_REASON_DISPLAY_SDR
            : VIDEO_HDR_REASON_NONE),
         video_windows_held_ordinal(f, &d3d11->windows.held, w));
   if (word != win->hdr_outcome)
   {
      win->hdr_outcome = word;
      video_driver_set_hdr_window_outcome(w, word);
   }
}

/* @win's colour space and HDR10 metadata, once its buffers are in its
 * mode's format */
static void d3d11_window_hdr_send(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, struct d3d11_window *win)
{
   if (!(win->hdr_flags & D3D11_WINDOW_HDR_SEND))
      return;
   win->hdr_flags &= ~D3D11_WINDOW_HDR_SEND;
   dxgi_swapchain_color_space(win->swap_chain, &win->color_space,
           (win->hdr_made == 1) ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
         : (win->hdr_made == 2) ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
         : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
   dxgi_set_hdr_metadata(win->swap_chain, win->hdr_made != 0,
           (win->hdr_made == 1) ? DXGI_SWAPCHAIN_BIT_DEPTH_10
         : (win->hdr_made == 2) ? DXGI_SWAPCHAIN_BIT_DEPTH_16
         : DXGI_SWAPCHAIN_BIT_DEPTH_8,
         win->color_space, d3d11->hdr.max_output_nits,
         d3d11->hdr.min_output_nits, d3d11->hdr.max_cll,
         d3d11->hdr.max_fall,
         (video_info->hdr_use_display_peak && win->hdr_peak_nits > 0.0f)
         ? win->hdr_peak_nits : video_info->hdr_display_peak);
}

/* @win's HDR pass source at @dims, in the smallest format that holds
 * @content: made again as either changes */
static bool d3d11_window_hdr_source(d3d11_video_t *d3d11,
      struct d3d11_window *win, unsigned dims, unsigned content)
{
   DXGI_FORMAT format =
        (content == D3D11_VIEWS_CONTENT_LINEAR)
      ? DXGI_FORMAT_R16G16B16A16_FLOAT
      : (content == D3D11_VIEWS_CONTENT_PQ)
      ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
   if (     win->hdr_source.handle
         && win->hdr_source.desc.Width  == VIDEO_SCALE_W(dims)
         && win->hdr_source.desc.Height == VIDEO_SCALE_H(dims)
         && win->hdr_source.desc.Format == format)
      return true;
   d3d11_release_texture(&win->hdr_source);
   memset(&win->hdr_source, 0, sizeof(win->hdr_source));
   win->hdr_source.desc.Width     = VIDEO_SCALE_W(dims);
   win->hdr_source.desc.Height    = VIDEO_SCALE_H(dims);
   win->hdr_source.desc.Format    = format;
   win->hdr_source.desc.Usage     = D3D11_USAGE_DEFAULT;
   win->hdr_source.desc.BindFlags = D3D11_BIND_RENDER_TARGET;
   if (     d3d11_init_texture_ex(d3d11->device, &win->hdr_source, false)
         && win->hdr_source.view && win->hdr_source.rt_view)
      return true;
   d3d11_release_texture(&win->hdr_source);
   memset(&win->hdr_source, 0, sizeof(win->hdr_source));
   return false;
}

/* The windows' HDR pass values and, with @to_sdr, its tonemap to SDR:
 * made the first time they are needed */
static bool d3d11_windows_hdr_pass(d3d11_video_t *d3d11, bool to_sdr)
{
   if (!d3d11->windows.hdr_ubo)
   {
      D3D11_BUFFER_DESC desc;
      desc.ByteWidth           = sizeof(dxgi_hdr_uniform_t);
      desc.Usage               = D3D11_USAGE_DYNAMIC;
      desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
      desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
      desc.MiscFlags           = 0;
      desc.StructureByteStride = 0;
      if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc,
                  NULL, &d3d11->windows.hdr_ubo)))
      {
         d3d11->windows.hdr_ubo = NULL;
         return false;
      }
   }
   if (to_sdr && !d3d11->windows.hdr_to_sdr.ps)
   {
      static const char shader[] =
"hdr"
         ;
      D3D11_INPUT_ELEMENT_DESC desc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
            offsetof(d3d11_vertex_t, position),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
            offsetof(d3d11_vertex_t, texcoord),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
            offsetof(d3d11_vertex_t, color),
            D3D11_INPUT_PER_VERTEX_DATA, 0 },
      };
      if (!d3d11_init_shader(d3d11->device, shader, sizeof(shader),
               NULL, "VSMain", "PSMainToSDR", NULL, desc, countof(desc),
               &d3d11->windows.hdr_to_sdr,
               D3D11_FEATURE_LEVEL_HINT_DONTCARE))
         return false;
   }
   return true;
}

/* An encoded window's HDR pass: hdr_source into its buffer at @dims,
 * from @content at its display's @values */
static void d3d11_window_hdr_encode(d3d11_video_t *d3d11,
      struct d3d11_window *win, unsigned dims, unsigned content,
      const video_hdr_values_t *values)
{
   D3D11_VIEWPORT vp;
   D3D11_MAPPED_SUBRESOURCE mapped;
   UINT stride                          = sizeof(d3d11_vertex_t);
   UINT offset                          = 0;
   D3D11ShaderResourceView none         = NULL;
   D3D11DeviceContext ctx               = d3d11->context;
   const d3d11_shader_t *shader         = (win->hdr_made == 0
         && content != D3D11_VIEWS_CONTENT_SDR)
      ? &d3d11->windows.hdr_to_sdr
      : &d3d11->shaders[VIDEO_SHADER_STOCK_HDR];
   if (FAILED(ctx->lpVtbl->Map(ctx, (D3D11Resource)d3d11->windows.hdr_ubo,
               0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      return;
   {
      dxgi_hdr_uniform_t *ubo     = (dxgi_hdr_uniform_t*)mapped.pData;
      ubo->mvp                    = d3d11->ubo_values.mvp;
      ubo->source_size.width      = (float)VIDEO_SCALE_W(dims);
      ubo->source_size.height     = (float)VIDEO_SCALE_H(dims);
      ubo->output_size.width      = (float)VIDEO_SCALE_W(dims);
      ubo->output_size.height     = (float)VIDEO_SCALE_H(dims);
      ubo->paper_white_nits       = values->paper_white_nits;
      ubo->subpixel_layout        = d3d11->hdr.ubo_values.subpixel_layout;
      ubo->scanlines              = 0.0f;
      ubo->expand_gamut           = d3d11->hdr.ubo_values.expand_gamut;
      ubo->inverse_tonemap        = 0.0f;
      ubo->hdr10                  = 0.0f;
      ubo->hdr_mode               = 0;
      if (win->hdr_made == 1)
      {
         /* HDR10: SDR and linear encoded, PQ as it is */
         if (content == D3D11_VIEWS_CONTENT_SDR)
         {
            ubo->inverse_tonemap  = 1.0f;
            ubo->hdr10            = 1.0f;
         }
         else if (content == D3D11_VIEWS_CONTENT_LINEAR)
            ubo->hdr_mode         = 4;
      }
      else if (win->hdr_made == 2)
         /* scRGB: SDR and PQ converted, linear as it is */
         ubo->hdr_mode            =
              (content == D3D11_VIEWS_CONTENT_SDR) ? 2
            : (content == D3D11_VIEWS_CONTENT_PQ)  ? 3 : 0;
      else
         /* SDR: SDR as it is, HDR tonemapped down (PSMainToSDR) */
         ubo->hdr_mode            =
              (content == D3D11_VIEWS_CONTENT_PQ)     ? 1
            : (content == D3D11_VIEWS_CONTENT_LINEAR) ? 2 : 0;
   }
   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)d3d11->windows.hdr_ubo, 0);

   vp.TopLeftX = 0.0f;
   vp.TopLeftY = 0.0f;
   vp.Width    = (float)VIDEO_SCALE_W(dims);
   vp.Height   = (float)VIDEO_SCALE_H(dims);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &win->rtv, NULL);
   ctx->lpVtbl->OMSetBlendState(ctx, d3d11->blend_disable, NULL,
         D3D11_DEFAULT_SAMPLE_MASK);
   ctx->lpVtbl->RSSetViewports(ctx, 1, &vp);
   ctx->lpVtbl->IASetPrimitiveTopology(ctx,
         D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   ctx->lpVtbl->IASetVertexBuffers(ctx, 0, 1, &d3d11->frame.vbo,
         &stride, &offset);
   ctx->lpVtbl->IASetInputLayout(ctx, shader->layout);
   ctx->lpVtbl->VSSetShader(ctx, shader->vs, NULL, 0);
   ctx->lpVtbl->PSSetShader(ctx, shader->ps, NULL, 0);
   ctx->lpVtbl->GSSetShader(ctx, NULL, NULL, 0);
   ctx->lpVtbl->VSSetConstantBuffers(ctx, 0, 1, &d3d11->windows.hdr_ubo);
   ctx->lpVtbl->PSSetConstantBuffers(ctx, 0, 1, &d3d11->windows.hdr_ubo);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &win->hdr_source.view);
   ctx->lpVtbl->PSSetSamplers(ctx, 0, 1,
         &d3d11->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);
   ctx->lpVtbl->Draw(ctx, 4, 0);
   ctx->lpVtbl->PSSetShaderResources(ctx, 0, 1, &none);
}

#ifdef HAVE_OVERLAY
/* The overlay across an encoded window, over its HDR pass: the HDR
 * sprite entries, encoding for its mode at its display's menu
 * brightness, or the plain ones for an SDR window; the main window's
 * sprite values put back after */
static void d3d11_window_hdr_overlay(d3d11_video_t *d3d11,
      struct d3d11_window *win, unsigned dims,
      const video_hdr_values_t *values)
{
   D3D11_VIEWPORT vp;
   D3D11DeviceContext ctx       = d3d11->context;
   const d3d11_shader_t *shader = win->hdr_made
      ? &d3d11->sprites.shader_hdr : &d3d11->sprites.shader;
   if (win->hdr_made)
   {
      D3D11_MAPPED_SUBRESOURCE mapped;
      if (!d3d11->windows.hdr_sprite_cb)
      {
         D3D11_BUFFER_DESC desc;
         desc.ByteWidth           = 4 * sizeof(float);
         desc.Usage               = D3D11_USAGE_DYNAMIC;
         desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
         desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
         desc.MiscFlags           = 0;
         desc.StructureByteStride = 0;
         if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device,
                     &desc, NULL, &d3d11->windows.hdr_sprite_cb)))
         {
            d3d11->windows.hdr_sprite_cb = NULL;
            return;
         }
      }
      if (FAILED(ctx->lpVtbl->Map(ctx,
                  (D3D11Resource)d3d11->windows.hdr_sprite_cb, 0,
                  D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
         return;
      /* As the main window's sprites take them: encode (1 HDR10, 2
       * scRGB), the nits, the gamut */
      ((float*)mapped.pData)[0] = (float)win->hdr_made;
      ((float*)mapped.pData)[1] = values->menu_nits;
      ((float*)mapped.pData)[2] =
         (float)d3d11->hdr.ubo_values.expand_gamut;
      ((float*)mapped.pData)[3] = 0.0f;
      ctx->lpVtbl->Unmap(ctx, (D3D11Resource)d3d11->windows.hdr_sprite_cb,
            0);
   }
   vp.TopLeftX = 0.0f;
   vp.TopLeftY = 0.0f;
   vp.Width    = (float)VIDEO_SCALE_W(dims);
   vp.Height   = (float)VIDEO_SCALE_H(dims);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &win->rtv, NULL);
   d3d11_sprites_begin(d3d11);
   /* The entries for this window's mode, not the main window's */
   ctx->lpVtbl->IASetInputLayout(ctx, shader->layout);
   ctx->lpVtbl->VSSetShader(ctx, shader->vs, NULL, 0);
   ctx->lpVtbl->PSSetShader(ctx, shader->ps, NULL, 0);
   ctx->lpVtbl->GSSetShader(ctx, shader->gs, NULL, 0);
   if (win->hdr_made)
      ctx->lpVtbl->PSSetConstantBuffers(ctx, 1, 1,
            &d3d11->windows.hdr_sprite_cb);
   d3d11_render_overlay(d3d11, &vp);
   d3d11->flags &= ~D3D11_ST_FLAG_SPRITES_ENABLE;
   if (win->hdr_made && d3d11->sprites.hdr_cb)
      ctx->lpVtbl->PSSetConstantBuffers(ctx, 1, 1, &d3d11->sprites.hdr_cb);
}
#endif
#endif

/* The render target on @win's buffer */
static bool d3d11_window_target(d3d11_video_t *d3d11,
      struct d3d11_window *win)
{
   D3D11Texture2D buffer = NULL;
   HRESULT hr            = win->swap_chain->lpVtbl->GetBuffer(
         win->swap_chain, 0, uuidof(ID3D11Texture2D), (void**)&buffer);
   if (FAILED(hr))
      return false;
   hr = d3d11->device->lpVtbl->CreateRenderTargetView(d3d11->device,
         (D3D11Resource)buffer, NULL, &win->rtv);
   Release(buffer);
   if (SUCCEEDED(hr))
      return true;
   win->rtv = NULL;
   return false;
}

/* @win's swapchain on its window, at its size, flipped and torn as the
 * main one where the system can: a window never waits for its display */
static bool d3d11_window_chain(d3d11_video_t *d3d11,
      struct d3d11_window *win)
{
   DXGI_SWAP_CHAIN_DESC desc;
   HRESULT hr;
   IDXGIDevice *dxgi_device = NULL;
   IDXGIAdapter *adapter    = NULL;
   DXGIFactory1 factory     = NULL;
   bool flip                = (d3d11->flags & D3D11_ST_FLAG_HAS_FLIP_MODEL)
      != 0;
   bool tear                = flip
      && (d3d11->flags & D3D11_ST_FLAG_HAS_ALLOW_TEARING);

   desc.BufferDesc.Width                   = VIDEO_SCALE_W(win->native.dims);
   desc.BufferDesc.Height                  = VIDEO_SCALE_H(win->native.dims);
   desc.BufferDesc.RefreshRate.Numerator   = 0;
   desc.BufferDesc.RefreshRate.Denominator = 1;
   desc.BufferDesc.Format                  = d3d11_window_format(win);
   desc.BufferDesc.ScanlineOrdering        =
      DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
   desc.BufferDesc.Scaling                 = DXGI_MODE_SCALING_UNSPECIFIED;
   desc.SampleDesc.Count                   = 1;
   desc.SampleDesc.Quality                 = 0;
   desc.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
   desc.BufferCount                        = flip ? 2 : 1;
   desc.OutputWindow                       = (HWND)win->native.surface;
   desc.Windowed                           = TRUE;
   desc.SwapEffect                         = flip
      ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_DISCARD;
   desc.Flags                              = tear
      ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

   if (FAILED(d3d11->device->lpVtbl->QueryInterface(d3d11->device,
               uuidof(IDXGIDevice), (void**)&dxgi_device)))
      return false;
   hr = dxgi_device->lpVtbl->GetAdapter(dxgi_device, &adapter);
   if (SUCCEEDED(hr))
      hr = adapter->lpVtbl->GetParent(adapter, uuidof(IDXGIFactory1),
            (void**)&factory);
   if (SUCCEEDED(hr))
   {
      hr = DXGICreateSwapChain(factory, d3d11->device, &desc,
            &win->swap_chain);
      /* Alt+Enter is RetroArch's, as on the main window */
      if (SUCCEEDED(hr))
         factory->lpVtbl->MakeWindowAssociation(factory, desc.OutputWindow,
               DXGI_MWA_NO_ALT_ENTER);
   }
   Release(factory);
   Release(adapter);
   Release(dxgi_device);
   if (FAILED(hr))
   {
      win->swap_chain = NULL;
      return false;
   }
   win->dims          = win->native.dims;
   win->format        = desc.BufferDesc.Format;
#ifdef HAVE_DXGI_HDR
   /* Its output is asked once there is a swapchain to ask */
   win->hdr_flags    |= D3D11_WINDOW_HDR_CHECK | D3D11_WINDOW_HDR_SEND;
#endif
   win->chain_flags   = desc.Flags;
   win->present_flags = DXGI_PRESENT_DO_NOT_WAIT
      | (tear ? DXGI_PRESENT_ALLOW_TEARING : 0);
   return d3d11_window_target(d3d11, win);
}

/* @win's buffers at its window's size, made or resized as it changes */
static bool d3d11_window_fit(d3d11_video_t *d3d11, struct d3d11_window *win)
{
   D3D11RenderTargetView none = NULL;
   DXGI_FORMAT format         = d3d11_window_format(win);
   if (!win->swap_chain)
      return d3d11_window_chain(d3d11, win);
   if (win->dims == win->native.dims && win->format == format)
      return win->rtv != NULL;
   Release(win->rtv);
   win->rtv = NULL;
   d3d11->context->lpVtbl->OMSetRenderTargets(d3d11->context, 1, &none,
         NULL);
   if (FAILED(DXGIResizeBuffers(win->swap_chain, 0,
               VIDEO_SCALE_W(win->native.dims),
               VIDEO_SCALE_H(win->native.dims), format,
               win->chain_flags)))
      return false;
   win->dims   = win->native.dims;
   win->format = format;
#ifdef HAVE_DXGI_HDR
   win->hdr_flags |= D3D11_WINDOW_HDR_SEND;
#endif
   return d3d11_window_target(d3d11, win);
}

/* The windows the last driver left up, taken where the screens still
 * want them */
static void d3d11_windows_take(d3d11_video_t *d3d11)
{
   static const video_views_layout_t no_layout = {0};
   static const video_views_map_t no_map = {0};
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      struct d3d11_window *win = &d3d11->windows.win[w];
      unsigned display         = 0;
      /* Not one a GL context set a pixel format on */
      if (!win32_video_window_take(d3d11, w, &win->native, &display, 0))
         continue;
      d3d11->windows.held.live       |= 1u << w;
      d3d11->windows.held.display[w]  = display;
      video_driver_publish_window_layout(w, win->native.generation,
            display, &no_layout, &no_map, 0, win->native.dims);
   }
}

/* Window @w's screens back in the main window: closed by the @user
 * until the next restore or an edit of their rows, failed until the
 * next retry */
static void d3d11_window_attach(d3d11_video_t *d3d11,
      const video_windows_frame_t *f, unsigned w, bool user)
{
   if (user)
   {
      video_driver_close_windows(f, f->window_places[w]);
      d3d11->windows.held.closed_edit[w] = f->settings[w].edit;
      d3d11->windows.held.closed        |= 1u << w;
   }
   else
   {
      video_driver_attach_windows(f->window_places[w], f->retry);
      d3d11->windows.held.failed        |= 1u << w;
   }
   if (d3d11->windows.held.live & (1u << w))
      d3d11_window_retire(d3d11, w, false);
}

/* What @f asks of window @w, at the generation it has */
static void d3d11_window_request(d3d11_video_t *d3d11,
      const video_windows_frame_t *f, unsigned w,
      video_window_request_t *out)
{
   memset(out, 0, sizeof(*out));
   out->screen     = w;
   out->screens    = f->window_places[w] & ~(f->core.over | f->core.layer);
   out->generation = d3d11->windows.win[w].native.generation;
   out->settings   = f->settings[w];
   out->display    = f->display;
}

static bool d3d11_window_can_compose(const d3d11_video_t *d3d11,
      const video_frame_info_t *video_info,
      const struct d3d11_views_src *src)
{
   return src->compose
      && d3d11_views_blends_ready(d3d11, video_info->shader_active)
      && video_info->views.stack.count != 0;
}

static bool d3d11_window_prepare_compose(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, struct d3d11_window *win,
      const video_views_layout_t *layout, d3d11_chain_t **chains,
      const video_views_picks_t *picks, unsigned direct, bool all_areas,
      unsigned target_dims, bool blend, unsigned content,
      bool can_compose, bool *win_stack, bool *win_unorm, bool *in_place)
{
   DXGI_FORMAT target_fmt = win->format;
   unsigned used          = 0;
   if (*in_place && !d3d11_views_chains_in_place(video_info, chains, direct))
      *in_place = false;
   *win_stack = can_compose && d3d11_views_has_stack(layout);
   *win_unorm = false;
   if (!*win_stack)
   {
      win->compose_used = 0;
      return true;
   }
#ifdef HAVE_DXGI_HDR
   if (win->hdr_flags & D3D11_WINDOW_HDR_ENCODED)
      target_fmt = (content == D3D11_VIEWS_CONTENT_LINEAR)
         ? DXGI_FORMAT_R16G16B16A16_FLOAT
         : (content == D3D11_VIEWS_CONTENT_PQ)
         ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
#else
   (void)content;
#endif
   *win_unorm = !blend && !d3d11_format_stack_unorm(target_fmt);
   if (!d3d11_views_prepare_compose(d3d11, video_info, layout, chains,
            picks, direct, all_areas, target_dims, *win_stack, *win_unorm,
            &used))
   {
      win->compose_used = 0;
      return false;
   }
   win->compose_used = (uint8_t)used;
   return true;
}

/* Window @w for @f's screens, shown once its swapchain is on it */
static bool d3d11_window_make(d3d11_video_t *d3d11,
      const video_windows_frame_t *f, unsigned w)
{
   video_views_names_t names;
   video_window_request_t request;
   struct d3d11_window *win = &d3d11->windows.win[w];

   memset(win, 0, sizeof(*win));
   d3d11_window_request(d3d11, f, w, &request);
   /* Read once: a rename shows when the window is made again */
   video_driver_get_screen_names(&names);
   strlcpy(request.name, names.name[video_window_title_screen(&request)],
         sizeof(request.name));
   request.generation = video_driver_window_generation();
   if (     !request.generation
         || !win32_video_window_create(d3d11, &request, &win->native))
      return false;
   d3d11->windows.held.live       |= 1u << w;
   d3d11->windows.held.display[w]  = f->display;
   if (!d3d11_window_chain(d3d11, win))
   {
      d3d11_window_retire(d3d11, w, false);
      return false;
   }
   win32_video_window_show(&win->native);
   return true;
}

/* Window @w drawn: its screens as the main window's views were this
 * frame, from the same frame texture, and presented without waiting.
 * A view whose preset chain the main window ran this frame is drawn
 * there only, as its history moves once a frame. False where nothing
 * was drawn, which leaves its last image. */
static bool d3d11_window_draw(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, unsigned w,
      d3d11_chain_t *const *main_chains, struct d3d11_views_src *src,
      unsigned content)
{
   static const float black[4]    = { 0.0f, 0.0f, 0.0f, 1.0f };
   unsigned i, caps, target_dims;
   HRESULT hr;
   d3d11_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   struct d3d11_views_src wsrc;
   bool blend                     = false;
   bool all_areas                 = false;
   bool can_compose               = d3d11_window_can_compose(d3d11,
         video_info, src);
   bool win_stack                 = false;
   bool win_unorm                 = false;
   bool retried                   = false;
   const video_windows_frame_t *f = video_info->windows;
   struct d3d11_window *win       = &d3d11->windows.win[w];
   video_views_layout_t *layout;
   unsigned dims                  = win->native.dims;

   if (     !f->window_screens[w]
         || !win->native.configured || !win->native.presentable
         || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return false;
#ifdef HAVE_DXGI_HDR
   d3d11_window_hdr_pick(d3d11, f, w, content);
#endif
   if (!d3d11_window_fit(d3d11, win))
   {
      RARCH_WARN("[D3D11] A screen window can't be drawn. "
            "What it shows stays in the main window.\n");
      d3d11_window_attach(d3d11, f, w, false);
      return false;
   }
pick_window:
   caps = can_compose ? f->core.stack.caps
      : (f->core.stack.caps & ~VIDEO_VIEWS_CAP_BLENDS);
   /* Laid out in the slot it is published in: no copy of it, nor a
    * layout again while it is laid out from the same */
   if (!(layout = video_driver_window_layout_lent_caps(f,
         &video_info->views_settings, w, f->window_screens[w], dims, caps)))
      return false;
   blend = layout->offscreen
      && d3d11_vv_target_ensure(d3d11, &win->canvas_target, &win->canvas,
            layout->canvas_dims);
   if (!layout->offscreen)
      d3d11_vv_target_drop(d3d11, &win->canvas_target, &win->canvas);
   all_areas   = blend || !layout->offscreen;
   target_dims = blend ? layout->canvas_dims : dims;
   if (!d3d11_vv_pick_chains(d3d11, &d3d11->views.chains,
            &video_info->views, layout, src->stock, all_areas,
            target_dims, chains, rects, &win->picks))
      return false;
   win->picked = video_views_stack_members(&video_info->views,
         f->window_screens[w]);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (!(win->picks.stocked & (1u << i)) && main_chains[i] == chains[i])
         chains[i] = NULL;
   /* Its stock views straight from the frame, as the main window's */
   wsrc        = *src;
   wsrc.direct = win->picks.stocked;
   if (!d3d11_window_prepare_compose(d3d11, video_info, win, layout, chains,
            &win->picks, wsrc.direct, all_areas, target_dims, blend, content,
            can_compose, &win_stack, &win_unorm, &wsrc.in_place))
   {
      if (!retried)
      {
         can_compose = false;
         retried     = true;
         goto pick_window;
      }
      return false;
   }
   wsrc.compose     = win_stack;
   wsrc.stack_unorm = win_unorm;
#ifdef HAVE_DXGI_HDR
   d3d11_window_hdr_send(d3d11, video_info, win);
   if (win->hdr_flags & D3D11_WINDOW_HDR_ENCODED)
   {
      if (     !d3d11_window_hdr_source(d3d11, win, dims, content)
            || !d3d11_windows_hdr_pass(d3d11, win->hdr_made == 0
               && content != D3D11_VIEWS_CONTENT_SDR))
      {
         RARCH_WARN("[D3D11] A screen window's HDR pass can't be made. "
               "What it shows stays in the main window.\n");
         d3d11_window_attach(d3d11, f, w, false);
         return false;
      }
      /* The views into its source, then its HDR pass over the whole
       * buffer, which needs no clear */
      d3d11->context->lpVtbl->ClearRenderTargetView(d3d11->context,
            win->hdr_source.rt_view, black);
      src->imaged |= d3d11_views_render(d3d11, video_info, layout, dims,
            &win->canvas, chains, &win->picks, rects, win->hdr_source.rt_view,
            blend, &wsrc);
      win->compose_used |= (uint8_t)d3d11->views.compose_used_cur;
      d3d11_window_hdr_encode(d3d11, win, dims, content,
            video_windows_held_hdr_values(f, &d3d11->windows.held, w));
#ifdef HAVE_OVERLAY
      /* The overlay across the whole window, as its touches are read */
      if (     f->ui[VIDEO_WINDOW_UI_OVERLAY].window == w
            && (d3d11->flags & D3D11_ST_FLAG_OVERLAYS_ENABLE))
         d3d11_window_hdr_overlay(d3d11, win, dims,
               video_windows_held_hdr_values(f, &d3d11->windows.held, w));
#endif
   }
   else
#endif
   {
   /* A flipped buffer comes back undefined */
   d3d11->context->lpVtbl->ClearRenderTargetView(d3d11->context, win->rtv,
         black);
   src->imaged |= d3d11_views_render(d3d11, video_info, layout, dims,
         &win->canvas, chains, &win->picks, rects, win->rtv, blend, &wsrc);
   win->compose_used |= (uint8_t)d3d11->views.compose_used_cur;
#ifdef HAVE_OVERLAY
   /* The overlay across the whole window, as its touches are read;
    * encoded for an HDR window's own mode */
#ifdef HAVE_DXGI_HDR
   if (     f->ui[VIDEO_WINDOW_UI_OVERLAY].window == w
         && (d3d11->flags & D3D11_ST_FLAG_OVERLAYS_ENABLE)
         && win->hdr_made)
      d3d11_window_hdr_overlay(d3d11, win, dims,
            video_windows_held_hdr_values(f, &d3d11->windows.held, w));
   else
#endif
   if (     f->ui[VIDEO_WINDOW_UI_OVERLAY].window == w
         && (d3d11->flags & D3D11_ST_FLAG_OVERLAYS_ENABLE))
   {
      D3D11_VIEWPORT vp;
      vp.TopLeftX = 0.0f;
      vp.TopLeftY = 0.0f;
      vp.Width    = (float)VIDEO_SCALE_W(dims);
      vp.Height   = (float)VIDEO_SCALE_H(dims);
      vp.MinDepth = 0.0f;
      vp.MaxDepth = 1.0f;
      d3d11_sprites_begin(d3d11);
      d3d11_render_overlay(d3d11, &vp);
      d3d11->flags &= ~D3D11_ST_FLAG_SPRITES_ENABLE;
   }
#endif
   }
   hr = DXGIPresent(win->swap_chain, 0, win->present_flags);
   /* A full queue keeps its last image: no wait for it */
   if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING)
   {
      RARCH_WARN("[D3D11] A screen window can't be presented. "
            "What it shows stays in the main window.\n");
      d3d11_window_attach(d3d11, f, w, false);
      return false;
   }
   video_driver_publish_window_layout(w, win->native.generation,
         d3d11->windows.held.display[w], layout, &f->core, f->core_dims,
         dims);
   return true;
}

/* The screens' own windows for this frame: their events taken, made,
 * let go of, and those that show screens drawn after the main window's
 * views and before its present, which stays the only one that waits.
 * @views: the main window drew views, of @src, through @main_chains. */
static VIDEO_NOINLINE void d3d11_windows_draw(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, bool views,
      d3d11_chain_t *const *main_chains, const struct d3d11_views_src *src,
      unsigned content)
{
   unsigned w, retire, create;
   unsigned closed                = 0;
   unsigned user_closed           = 0;
   bool drawn                     = false;
   const video_windows_frame_t *f = video_info->windows;

   if (d3d11->windows.held.live)
   {
      unsigned i, count;
      video_window_event_t events[D3D11_WINDOW_EVENTS];
      count = win32_video_window_poll(d3d11, events, D3D11_WINDOW_EVENTS);
      for (i = 0; i < count; i++)
      {
         unsigned id = events[i].screen;
         if (     !id || id >= RETRO_VIDEO_VIEWS_MAX
               || !(d3d11->windows.held.live & (1u << id))
               || d3d11->windows.win[id].native.generation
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
                    && (d3d11->windows.held.made_known & (1u << id)))
         {
            video_driver_publish_window_bounds(id,
                  d3d11->windows.held.made_screens[id],
                  d3d11->windows.held.made[id].edit, events[i].save_pos,
                  events[i].save_dims, events[i].save_moved);
            video_windows_held_saved(&d3d11->windows.held, id,
                  events[i].save_pos, events[i].save_dims,
                  events[i].save_moved);
#ifdef HAVE_DXGI_HDR
            /* It may be on another display now */
            d3d11->windows.win[id].hdr_flags |= D3D11_WINDOW_HDR_CHECK;
#endif
         }
         else if (     events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_GAIN
                    || events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_LOSS)
            video_driver_publish_window_focus(id, events[i].generation,
                  events[i].kind == VIDEO_WINDOW_EVENT_FOCUS_GAIN);
      }
   }
   if (!f)
   {
      unsigned screens = video_windows_close_held(&d3d11->windows.held,
            user_closed, video_info->windows_suppressed, &retire);
      if (screens)
         video_driver_close_held_windows(&d3d11->windows.held, screens);
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (retire & (1u << w))
            d3d11_window_retire(d3d11, w, false);
      return;
   }
   video_windows_steps(&d3d11->windows.held, f, &retire, &create);
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (retire & (1u << w))
         d3d11_window_retire(d3d11, w, false);
   /* Marked after steps(), which clears the marks when this frame's
    * counts moved, so a closed window waits for the next one */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (closed & (1u << w))
            && (f->window_screens[w] || f->window_ui[w]))
         d3d11_window_attach(d3d11, f, w, (user_closed & (1u << w)) != 0);
   create &= ~closed;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      if (!(create & (1u << w)) || d3d11_window_make(d3d11, f, w))
         continue;
      RARCH_WARN("[D3D11] A screen window can't be made. "
            "What it shows stays in the main window.\n");
      d3d11_window_attach(d3d11, f, w, false);
   }
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (d3d11->windows.held.update & d3d11->windows.held.live & (1u << w))
      {
         video_window_request_t request;
         d3d11_window_request(d3d11, f, w, &request);
         win32_video_window_update(d3d11, &d3d11->windows.win[w].native,
               &request);
#ifdef HAVE_DXGI_HDR
         /* An edit can move it to another display */
         d3d11->windows.win[w].hdr_flags |= D3D11_WINDOW_HDR_CHECK;
#endif
      }
   /* Views the main window drew whole are not drawn here either; a
    * kept window keeps its last image */
   if (!views)
      return;
   {
      struct d3d11_views_src wsrc = *src;
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      {
         if (!(d3d11->windows.held.live & (1u << w)))
            continue;
         if (f->window_keep & (1u << w))
         {
            d3d11->views.compose_used |= d3d11->windows.win[w].compose_used;
            continue;
         }
         if (d3d11_window_draw(d3d11, video_info, w, main_chains, &wsrc,
                  content))
            drawn = true;
      }
   }
   if (drawn)
      d3d11->context->lpVtbl->OMSetRenderTargets(d3d11->context, 0, NULL,
            NULL);
}

/* Whether a screen window draws a view straight from the frame: one of
 * a screen drawn without a shader, or one its last picks drew stock */
static bool d3d11_windows_stocked(const d3d11_video_t *d3d11,
      const video_frame_info_t *video_info)
{
   unsigned w, screens;
   unsigned drawn                 = 0;
   const video_windows_frame_t *f = video_info->windows;
   if (!f)
      return false;
   /* A kept window keeps its last image; a screen its last picks were
    * not for (a window made or taken, an inset or layer joining) has
    * none yet */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      unsigned members;
      const struct d3d11_window *win = &d3d11->windows.win[w];
      if (!f->window_screens[w] || (f->window_keep & (1u << w)))
         continue;
      members = video_views_stack_members(&video_info->views,
            f->window_screens[w]);
      if (     ((members & ~video_info->views.image) & ~win->picked)
            || win->picks.stocked)
         return true;
      drawn |= f->window_screens[w];
   }
   screens = video_views_stack_members(&video_info->views,
         f->plan.separate_mask & drawn) & ~video_info->views.image;
   if (screens & video_info->views.unshaded)
      return true;
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   if (screens & video_info->views.own)
   {
      unsigned i;
      for (i = 0; i < video_info->views.num_views; i++)
      {
         unsigned slot;
         int gen;
         bool nearest;
         if (!(screens & (1u << video_info->views.views[i].screen)))
            continue;
         if (     d3d11_vv_own_of(&video_info->views, &d3d11->views.chains,
                     i, &slot, &gen, &nearest)
               && (   (d3d11->views.chains.own_failed & (1u << i))
                   || !d3d11_vv_own_built(&d3d11->views.chains, i, slot,
                         gen, nearest)))
            return true;
      }
   }
#endif
   return false;
}
#endif

#ifdef HAVE_DXGI_HDR
/* As init picks it: the HDR depths only where the display can show
 * HDR. SDR honours the setting the creation path honours, or a 10-bit
 * SDR chain is torn straight back down. */
static enum dxgi_swapchain_bit_depth d3d11_chain_bit_depth(
      const d3d11_video_t *d3d11, unsigned hdr_mode)
{
   if (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT)
   {
      if (hdr_mode == 2)
         return DXGI_SWAPCHAIN_BIT_DEPTH_16;
      if (hdr_mode == 1)
         return DXGI_SWAPCHAIN_BIT_DEPTH_10;
   }
   return (d3d11->swapchain_bit_depth_latched == 2)
      ? DXGI_SWAPCHAIN_BIT_DEPTH_10 : DXGI_SWAPCHAIN_BIT_DEPTH_8;
}
#endif

static bool d3d11_gfx_frame_body(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info);

/* The lock is recursive: the frame calls itself for black frame
 * insertion, and with no wrapper in front it runs inside video_refresh,
 * where the core already holds the lock. */
static bool d3d11_gfx_frame(
      void*               data,
      const void*         frame,
      unsigned dims,
      uint64_t            frame_count,
      unsigned            pitch,
      const char*         msg,
      video_frame_info_t* video_info)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   bool ret;
   if (!d3d11)
      return false;
#ifdef HAVE_DXGI_HDR
   d3d11->hdr.display_peak = video_info->hdr_display_peak;
#endif
   d3d11->media_shader_info = video_info;
   d3d11->media_shader_frame = frame_count;
   d3d11_hw_v2_enter(d3d11);
#ifdef D3D11_FRAME_IMPORT
   frame = d3d11_movie_prepare(d3d11, frame);
#endif
   ret = d3d11_gfx_frame_body(data, frame, dims, frame_count,
         pitch, msg, video_info);
   d3d11_hw_v2_leave(d3d11);
   return ret;
}

static bool d3d11_gfx_frame_body(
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
   unsigned i, k, m;
   d3d11_texture_t* texture       = NULL;
   D3D11RenderTargetView rtv      = NULL;
   d3d11_video_t* d3d11           = (d3d11_video_t*)data;
   D3D11DeviceContext context     = d3d11->context;
   bool vsync                     = (d3d11->flags & D3D11_ST_FLAG_VSYNC) ? true : false;
   unsigned present_flags         = (!vsync && (d3d11->flags & D3D11_ST_FLAG_HAS_ALLOW_TEARING))
         ? DXGI_PRESENT_ALLOW_TEARING : 0;
   const char *stat_text          = video_info->stat_text;
   unsigned video_width           = VIDEO_SCALE_W(video_info->dims);
   unsigned video_height          = VIDEO_SCALE_H(video_info->dims);
   bool statistics_show           = video_info->statistics_show;
   struct font_params* osd_params = (struct font_params*)&video_info->osd_stat_params;
   bool menu_is_alive             = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
   bool overlay_behind_menu       = video_info->overlay_behind_menu;
   d3d11_chain_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   struct d3d11_views_src views_src;
   video_views_picks_t view_picks;
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   unsigned views_placed;
   unsigned views_images_placed;
   unsigned views_images_wanted;
#endif
   bool views                     = false;
   bool views_blend               = false;
   bool views_stack_unorm         = false;
   bool views_compose_retry       = false;
   bool views_compose_retried     = false;
   unsigned views_direct          = 0;
   DXGI_FORMAT views_target_fmt   = DXGI_FORMAT_R8G8B8A8_UNORM;
   bool views_in_place            = false;
   bool views_copies              = false;
   bool views_per_eye             = false;
#ifdef HAVE_OVERLAY
   /* Across a screen's own window (VIDEO_WINDOW_UI_OVERLAY), not here */
   bool overlay_away              = video_info->windows
      && video_info->windows->ui[VIDEO_WINDOW_UI_OVERLAY].window;
#endif
   bool views_ui                  = false;
   /* A software frame a preset may draw as views: written once the
    * views are decided, straight into each view's texture if they are */
   bool sw_pending                = false;
   bool sw_upload                 = false;
   /* The lent slot it was rendered into, or -1 */
   int sw_lend_slot               = -1;
   unsigned sw_lend_x             = 0;
   unsigned sw_lend_y             = 0;
   unsigned black_frame_insertion = video_info->black_frame_insertion;
   int bfi_light_frames;
   unsigned n;
   bool nonblock_state            = video_info->input_driver_nonblock_state;
   bool runloop_is_slowmotion     = video_info->runloop_is_slowmotion;
   bool runloop_is_paused         = video_info->runloop_is_paused;
#ifdef HAVE_GFX_WIDGETS
   bool widgets_active            = video_info->widgets_active;
#endif
#ifdef HAVE_DXGI_HDR
   int shader_hdr_mode = video_info->shader_active
      ? video_shader_get_hdr_mode(d3d11->chain.shader_preset) : -1;
   bool video_hdr_enable          = video_info->hdr_mode > 0;
   bool hdr_borrowed              = false;
   DXGI_FORMAT back_buffer_format = (video_info->shader_active
         && d3d11->chain.shader_preset && d3d11->chain.shader_preset->passes)
      ? glslang_format_to_dxgi(d3d11->chain.pass[d3d11->chain.shader_preset->passes - 1].semantics.format)
      : d3d11->chain_formats[d3d11->chain_bit_depth];
   /* Only use a back buffer when the shader's final pass format has LOWER
    * precision than the swapchain. Higher precision (e.g. RGBA16F shader
    * writing to a 10-bit HDR10 swapchain) is just a precision downsize
    * that the hardware handles â€” no hidden HDR pass needed. */
   DXGI_FORMAT swapchain_format   = d3d11->chain_formats[d3d11->chain_bit_depth];
   /* Views under HDR output draw into the back buffer and reach the
    * swapchain through the HDR pass */
   bool use_back_buffer           = shader_hdr_mode == 0
      || (back_buffer_format != swapchain_format
         && !(back_buffer_format == DXGI_FORMAT_R16G16B16A16_FLOAT
            && swapchain_format == DXGI_FORMAT_R10G10B10A2_UNORM))
      || ((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
            && video_info->views.num_views);
#endif

#ifdef HAVE_RECORD_PYROWAVE_D3D11
   D3D11ShaderResourceView pyrowave_view = NULL;
   if (video_info->recording_pyrowave_receive)
   {
      static D3D11ShaderResourceView const none[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT] = {NULL};
      context->lpVtbl->PSSetShaderResources(context, 0, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT, none);
      pyrowave_view = (D3D11ShaderResourceView)record_pyrowave_receiver_d3d11_frame(video_info->recording_gpu,
            &dims, !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK), video_info);
      frame = pyrowave_view ? RETRO_HW_FRAME_BUFFER_VALID : NULL;
      width = VIDEO_SCALE_W(dims); height = VIDEO_SCALE_H(dims);
   }
#endif

   /* The released frame's simulation ends where its Direct3D work
    * begins */
   d3d_driver_pacing_frame_begin(&d3d11->driver_pacing, d3d11->device,
         video_info->driver_pacing_id, video_info->driver_pacing_interval_us);

   d3d11_latency_wait(d3d11, !nonblock_state);

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   if (d3d11->chain.frame_rect.rebuild)
      d3d11_frame_rect_rebuild(d3d11);
#endif

#ifdef HAVE_DXGI_HDR
   {
      enum dxgi_swapchain_bit_depth desired_bit_depth =
         d3d11_chain_bit_depth(d3d11, video_info->hdr_mode);

      /* The mode asked, not HDR_ENABLE: the display check clears
       * that on a display that cannot show HDR */
      if (     (d3d11->flags & D3D11_ST_FLAG_RESIZE_CHAIN)
            || (d3d11->hdr_mode_latched != video_info->hdr_mode)
            || (d3d11->chain_bit_depth != desired_bit_depth))
#else
   if (d3d11->flags & D3D11_ST_FLAG_RESIZE_CHAIN)
#endif
   {
      UINT swapchain_flags        = (d3d11->flags & D3D11_ST_FLAG_HAS_ALLOW_TEARING)
            ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

      if (d3d11->flags & D3D11_ST_FLAG_WAITABLE_SWAPCHAINS)
         swapchain_flags         |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
#ifdef HAVE_RECORD_PYROWAVE_D3D11
      video_d3d11_pyrowave_source_detach(d3d11);
#endif
      /* The blur's view of the buffer is a reference to it */
      Release(d3d11->blur.target_view);
      d3d11->blur.target_view = NULL;
      d3d11->blur.target_res  = NULL;

#ifdef HAVE_DXGI_HDR
      /* The display first: the depth follows what it shows now, or a
       * move onto an HDR display rebuilds the chain twice */
#ifdef __WINRT__
      if (dxgi_check_display_hdr_support(d3d11->factory, uwp_get_corewindow()))
         d3d11->flags |=  D3D11_ST_FLAG_HDR_SUPPORT;
      else
         d3d11->flags &= ~D3D11_ST_FLAG_HDR_SUPPORT;
#else
      if (dxgi_check_display_hdr_support(d3d11->factory, main_window.hwnd))
         d3d11->flags |=  D3D11_ST_FLAG_HDR_SUPPORT;
      else
         d3d11->flags &= ~D3D11_ST_FLAG_HDR_SUPPORT;
#endif
      desired_bit_depth = d3d11_chain_bit_depth(d3d11, video_info->hdr_mode);

      /* Unbind all render targets before ResizeBuffers â€”
       * the debug layer requires no outstanding references
       * to back buffer resources during the resize */
      {
         D3D11RenderTargetView null_rt = NULL;
         context->lpVtbl->OMSetRenderTargets(context, 1, &null_rt, NULL);
      }
      context->lpVtbl->Flush(context);

      if (FAILED(DXGIResizeBuffers(d3d11->swapChain, 0, 0, 0,
                  d3d11->chain_formats[desired_bit_depth], swapchain_flags)))
      {
         video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
         return false;
      }
#else
      /* Unbind all render targets before ResizeBuffers â€”
       * the debug layer requires no outstanding references
       * to back buffer resources during the resize */
      {
         D3D11RenderTargetView null_rt = NULL;
         context->lpVtbl->OMSetRenderTargets(context, 1, &null_rt, NULL);
      }
      context->lpVtbl->Flush(context);

      if (FAILED(DXGIResizeBuffers(d3d11->swapChain, 0, 0, 0,
                  DXGI_FORMAT_UNKNOWN, swapchain_flags)))
      {
         video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
         return false;
      }
#endif

#ifdef HAVE_DXGI_HDR
      if (video_hdr_enable)
         d3d11->flags |=  D3D11_ST_FLAG_HDR_ENABLE;
      else
         d3d11->flags &= ~D3D11_ST_FLAG_HDR_ENABLE;
      d3d11->chain_bit_depth = desired_bit_depth;
      d3d11->hdr_mode_latched = video_info->hdr_mode;
#endif

      d3d11->viewport.Width                     = video_width;
      d3d11->viewport.Height                    = video_height;
      d3d11->scissor.right                      = video_width;
      d3d11->scissor.bottom                     = video_height;

      d3d11->ubo_values.OutputSize.width        = d3d11->viewport.Width;
      d3d11->ubo_values.OutputSize.height       = d3d11->viewport.Height;

      d3d11->flags                              &= ~(D3D11_ST_FLAG_RESIZE_CHAIN
            | D3D11_ST_FLAG_FLIPS_ASKED);
      d3d11->flags                              |=  D3D11_ST_FLAG_RESIZE_VIEWPORT;

      video_driver_set_output_dims(VIDEO_SCALE_PACK(video_width, video_height));
      d3d11_vv_target_drop(d3d11, &d3d11->views.stack_target,
            &d3d11->views.stack_canvas);
      d3d11_vv_target_drop(d3d11, &d3d11->views.member_target,
            &d3d11->views.member);
      d3d11_views_retire(d3d11, &d3d11->views.src_unorm);
      {
         unsigned k;
         for (k = 0; k < D3D11_VIEWS_FINAL_UNORM_SLOTS; k++)
            d3d11_views_retire(d3d11, &d3d11->views.final_unorm[k]);
      }
      d3d11_views_compose_reset(d3d11);
#ifdef HAVE_RECORD_PYROWAVE_D3D11
      {
         DXGI_SWAP_CHAIN_DESC resized;
         memset(&resized, 0, sizeof(resized));
         if (SUCCEEDED(d3d11->swapChain->lpVtbl->GetDesc(d3d11->swapChain, &resized)))
            retro_atomic_store_release_int(&d3d11->pyrowave_format, resized.BufferDesc.Format);
         if (video_info->recording_pyrowave && !video_info->recording_pyrowave_receive)
            video_d3d11_pyrowave_source_attach(d3d11);
      }
#endif

#ifdef HAVE_DXGI_HDR
      if (!(d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT))
         d3d11->flags &= ~D3D11_ST_FLAG_HDR_ENABLE;

      if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      {
         DXGI_COLOR_SPACE_TYPE color_space =
              (d3d11->chain_bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16)
            ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709      /* scRGB */
            : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;  /* HDR10 */

         if (     !d3d11->back_buffer.handle
               || d3d11->back_buffer.desc.Width  != video_width
               || d3d11->back_buffer.desc.Height != video_height
               || d3d11->back_buffer_req != d3d11_back_buffer_format(
                     d3d11, video_info->shader_active))
         {
            d3d11_release_texture(&d3d11->back_buffer);
            memset(&d3d11->back_buffer, 0, sizeof(d3d11->back_buffer));
            d3d11->back_buffer.desc.Width     = video_width;
            d3d11->back_buffer.desc.Height    = video_height;
            d3d11->back_buffer.desc.Format    = d3d11_back_buffer_format(
                  d3d11, video_info->shader_active);
            d3d11->back_buffer_req            = d3d11->back_buffer.desc.Format;
            d3d11->back_buffer.desc.BindFlags = D3D11_BIND_RENDER_TARGET;
            d3d11_init_texture(d3d11->device, &d3d11->back_buffer);
         }

         dxgi_swapchain_color_space(
               d3d11->swapChain,
               &d3d11->chain_color_space,
               color_space);
         dxgi_hdr_outcome_publish(
               (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT) ? true : false,
               color_space, d3d11->chain_color_space, d3d11->hdr_mode_latched);
      }
      else
      {
         if (d3d11->back_buffer.handle)
         {
            d3d11_release_texture(&d3d11->back_buffer);
            memset(&d3d11->back_buffer, 0, sizeof(d3d11->back_buffer));
         }
         dxgi_swapchain_color_space(
               d3d11->swapChain,
               &d3d11->chain_color_space,
               DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
         dxgi_hdr_outcome_publish(
               (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT) ? true : false,
               DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
               d3d11->chain_color_space, d3d11->hdr_mode_latched);
      }

      dxgi_set_hdr_metadata(
            d3d11->swapChain,
            (d3d11->flags & D3D11_ST_FLAG_HDR_SUPPORT) ? true : false,
            d3d11->chain_bit_depth,
            d3d11->chain_color_space,
            d3d11->hdr.max_output_nits,
            d3d11->hdr.min_output_nits,
            d3d11->hdr.max_cll,
            d3d11->hdr.max_fall,
            d3d11->hdr.display_peak);
#endif
   }
#ifdef HAVE_DXGI_HDR
   } /* close desired_bit_depth scope */
#endif

   {
       D3D11Texture2D back_buffer = NULL;
       if (     FAILED(d3d11->swapChain->lpVtbl->GetBuffer(d3d11->swapChain,
                      0, uuidof(ID3D11Texture2D), (void**)&back_buffer))
             || FAILED(d3d11->device->lpVtbl->CreateRenderTargetView(
                      d3d11->device, (D3D11Resource)back_buffer, NULL, &rtv)))
       {
          Release(back_buffer);
          video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
          return false;
       }
       Release(back_buffer);
   }

#if 0
   /* Custom viewport doesn't call apply_state_changes, so we can't rely on this for now */
   if (d3d11->resize_viewport)
#endif
      d3d11_update_viewport(d3d11, d3d11->views.active);

   if (frame && width && height)
   {
      D3D11Texture2D hw_texture = NULL;
      if (frame == RETRO_HW_FRAME_BUFFER_VALID)
      {
          D3D11_SHADER_RESOURCE_VIEW_DESC hw_desc;
          D3D11ShaderResourceView hw_view = NULL;
#ifdef HAVE_RECORD_PYROWAVE_D3D11
          if (pyrowave_view)
          {
             hw_view = pyrowave_view;
             hw_view->lpVtbl->AddRef(hw_view);
             d3d11->hw_direct.eligible = true;
          }
          else
#endif
          if (d3d11->hw_ring.present)
          {
             /* The ring's texture for this frame, from the core's
              * deferred context; PS slot 0 on this context has nothing
              * to do with it. */
             hw_texture             = d3d11->hw_ring.present;
             /* Version 2's present_slot already took this frame's
              * reference. */
             if (!d3d11->hw_v2.active)
                hw_texture->lpVtbl->AddRef(hw_texture);
             hw_desc.Format         = d3d11->hw_ring.present_format;
             d3d11->hw_ring.present = NULL;
          }
          else if (d3d11->hw_v2.texture)
          {
             /* Version 2, no wrapper in front: the texture the core
              * named. The reference set_texture took becomes this
              * frame's. */
             D3D11_TEXTURE2D_DESC v2_desc;
             hw_texture           = d3d11->hw_v2.texture;
             d3d11->hw_v2.texture = NULL;
             if (d3d11->hw_iface.interface_version
                   >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2)
                d3d11->hw_direct.eligible = true;
             hw_texture->lpVtbl->GetDesc(hw_texture, &v2_desc);
             hw_desc.Format       = v2_desc.Format;
          }
          else
             context->lpVtbl->PSGetShaderResources(context, 0, 1, &hw_view);

          if (!hw_view && !hw_texture)
          {
             RARCH_WARN("[D3D11] HW render: no SRV bound at slot 0.\n");
          }
          else
          {
             if (hw_view)
             {
                hw_view->lpVtbl->GetDesc(hw_view, &hw_desc);
                hw_view->lpVtbl->GetResource(hw_view, (D3D11Resource*)&hw_texture);
             }

             if (d3d11->chain.history[0].desc.Format != hw_desc.Format)
             {
                 d3d11->chain.history[0].desc.Width  = width;
                 d3d11->chain.history[0].desc.Height = height;
                 d3d11->chain.history[0].desc.Format = hw_desc.Format;
                 d3d11_release_texture(&d3d11->chain.history[0]);
                 d3d11_init_texture(d3d11->device, &d3d11->chain.history[0]);

                 d3d11->flags       |= D3D11_ST_FLAG_INIT_HISTORY;
             }

             Release(hw_view);
          }
      }

      if (d3d11->chain.shader_preset)
      {
         if (     (d3d11->chain.history[0].desc.Width  != width)
               || (d3d11->chain.history[0].desc.Height != height))
            d3d11->flags |= D3D11_ST_FLAG_RESIZE_RTS;

#ifdef D3D11_ROLLING_SCANLINE_SIMULATION
         /* Rolling scanline subframes draw each pass in bands over
          * what the earlier subframes left: every pass keeps its own
          * target while they are on (d3d11_chain_borrow_target()). */
         {
            bool banded = video_info->shader_subframes > 1
               && video_info->scan_subframes;
            if (banded != d3d11->chain.rt_banded)
            {
               d3d11->chain.rt_banded = banded;
               if (!banded || d3d11->chain.rt_shared)
                  d3d11->flags |= D3D11_ST_FLAG_RESIZE_RTS;
            }
         }
#endif

         if (d3d11->flags & D3D11_ST_FLAG_RESIZE_RTS)
         {
            /* Release all Render Targets (RT) first to avoid memory fragmentation */
            for (i = 0; i < d3d11->chain.shader_preset->passes; i++)
            {
               d3d11_pass_release_rt(&d3d11->chain.pass[i]);
               d3d11_release_texture(&d3d11->chain.pass[i].feedback);
               memset(&d3d11->chain.pass[i].rt, 0, sizeof(d3d11->chain.pass[i].rt));
               memset(&d3d11->chain.pass[i].feedback, 0, sizeof(d3d11->chain.pass[i].feedback));
            }
         }

         if (d3d11->chain.shader_preset->history_size)
         {
            if (d3d11->flags & D3D11_ST_FLAG_INIT_HISTORY)
            {
               d3d11_chain_init_history(d3d11, &d3d11->chain, width, height);
               d3d11->flags &= ~D3D11_ST_FLAG_INIT_HISTORY;
            }
            else
            {
               int k;
               d3d11_texture_t tmp = d3d11->chain.history[d3d11->chain.shader_preset->history_size];
               for (k = d3d11->chain.shader_preset->history_size; k > 0; k--)
                  d3d11->chain.history[k] = d3d11->chain.history[k - 1];
               d3d11->chain.history[0] = tmp;
               d3d11->upload.held.held_src = NULL;
            }
         }
      }

      /* Either no history, or we moved a texture of a different size in the front slot */
      if (     d3d11->chain.history[0].desc.Width  != width
            || d3d11->chain.history[0].desc.Height != height)
      {
         GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
         d3d11->upload.held.held_src = NULL;
         d3d11->chain.history[0].desc.Width  = width;
         d3d11->chain.history[0].desc.Height = height;
         d3d11_release_texture(&d3d11->chain.history[0]);
         d3d11_init_texture(d3d11->device, &d3d11->chain.history[0]);
      }

      if (d3d11->flags & D3D11_ST_FLAG_RESIZE_RTS)
      {
         d3d11_chain_init_render_targets(d3d11, &d3d11->chain, width, height,
               d3d11->vp.dims);
         d3d11->flags &= ~D3D11_ST_FLAG_RESIZE_RTS;
      }

      /* A frame that arrives any other way is drawn from
       * chain.history[0] as always, which is its size. */
      {
         unsigned tex_dims = VIDEO_SCALE_PACK(width, height);
         if (!hw_texture || !d3d11->hw_direct.eligible
               || (     d3d11->chain.shader_preset && video_info->shader_active
                    && !d3d11_preset_reads_in_place(d3d11, hw_texture,
                       width, height)))
            d3d11->hw_direct.view = NULL;
         else
         {
            D3D11_TEXTURE2D_DESC desc;
            hw_texture->lpVtbl->GetDesc(hw_texture, &desc);
            tex_dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);
            if (     d3d11->chain.shader_preset && video_info->shader_active
                  && (desc.Width != width || desc.Height != height)
                  && !d3d11->chain.frame_rect.seen)
            {
               d3d11->chain.frame_rect.seen = true;
               RARCH_LOG("[D3D11] Preset reads frames where the core leaves "
                     "them.\n");
            }
            d3d11->hw_direct.view = d3d11_hw_direct_view(d3d11, hw_texture);
         }
         d3d11->views.src_dims   = tex_dims;
         d3d11->views.frame_dims = VIDEO_SCALE_PACK(width, height);
#ifdef HAVE_SLANG
         slang_rect_values(d3d11->chain.frame_rect.values,
               VIDEO_SCALE_PACK(width, height), 0, tex_dims);
#else
         (void)tex_dims;
#endif
      }
      d3d11->hw_direct.eligible = false;

      if (hw_texture && d3d11->hw_direct.view)
      {
         /* Version 3, nothing between the core's texture and the screen
          * but the draw below: no copy. The cache holds the texture. */
         Release(hw_texture);
         hw_texture = NULL;
      }
      else if (hw_texture)
      {
          D3D11_BOX frame_box;
          frame_box.left   = 0;
          frame_box.top    = 0;
          frame_box.front  = 0;
          frame_box.right  = width;
          frame_box.bottom = height;
          frame_box.back   = 1;
          context->lpVtbl->CopySubresourceRegion(
                context,
                (D3D11Resource)d3d11->chain.history[0].handle,
                0, 0, 0, 0,
                (D3D11Resource)hw_texture, 0, &frame_box);
          Release(hw_texture);
          hw_texture = NULL;
      }
      else if (d3d11->chain.history[0].staging
            && frame != RETRO_HW_FRAME_BUFFER_VALID)
      {
         sw_pending   = true;
         sw_lend_slot = d3d11_sw_lend_find(d3d11, frame,
               width, height, pitch, &sw_lend_x, &sw_lend_y);
      }
   }

   if (     d3d11->views.compose_failed
         && d3d11->views.compose_output_dims != video_info->dims)
      d3d11_views_compose_reset(d3d11);
   d3d11->views.shader_active = video_info->shader_active;
#ifdef HAVE_DXGI_HDR
   views_target_fmt = ((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && use_back_buffer)
      ? d3d11_back_buffer_format(d3d11, video_info->shader_active)
      : d3d11->chain_formats[d3d11->chain_bit_depth];
#endif
   d3d11->views.src_unorm_copied = false;
pick_views:
   d3d11->views.compose_used = 0;
   if (     video_info->views.stack.count
         && !d3d11_views_blends_ready(d3d11, video_info->shader_active))
      video_driver_views_without_blends(video_info, video_info->dims);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   views_placed        = d3d11_views_placed(video_info);
   views_images_placed = d3d11_views_images_placed(video_info);
   /* Retires are never refused here: no failed image chain is held */
   d3d11_vv_own_take(d3d11, &d3d11->views.own, &d3d11->views.chains,
         &video_info->views, views_placed, views_images_placed);
#endif
   memset(&view_picks, 0, sizeof(view_picks));
   views = d3d11_views_setup(d3d11, video_info, frame,
#ifdef HAVE_DXGI_HDR
         d3d11_views_content(d3d11, video_info->shader_active)
            != D3D11_VIEWS_CONTENT_SDR,
#else
         false,
#endif
         views_target_fmt, &views_blend, &views_stack_unorm,
         &views_direct, &views_in_place, &views_copies, view_chains,
         view_rects, &view_picks, &views_compose_retry);
   if (views_compose_retry && !views_compose_retried)
   {
      views_compose_retried = true;
      goto pick_views;
   }
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   views_images_wanted = (views ? view_picks.images_wanted : 0)
      | d3d11_views_windows_images_wanted(d3d11, video_info);
   d3d11_vv_own_settle_templates(d3d11, &d3d11->views.own,
         &d3d11->views.chains, &video_info->views,
         (views ? view_picks.wanted : 0)
         | d3d11_views_windows_wanted(d3d11, video_info), views_placed,
         views_images_wanted, views_images_placed);
   if (views)
      d3d11_vv_image_build(d3d11, &d3d11->views.own, &d3d11->views.chains,
            &video_info->views, views_images_wanted, false);
#endif
   /* Views through a preset have theirs written straight in
    * (d3d11_views_chain_frame); otherwise, and beside views drawn
    * straight from it, here or in a screen window, a software frame is
    * drawn from where it was written, by the stock chain, a preset that
    * reads it in place or the preset views' copies of it. */
   sw_upload = sw_pending && (!views_copies || views_direct
#ifdef D3D11_WINDOWS
         || d3d11_windows_stocked(d3d11, video_info)
#endif
         );
   if (sw_pending && !sw_upload)
   {
      d3d11->hw_direct.view = NULL;
      /* Not uploaded: no repeat of it is kept */
      d3d11->upload.held.held_src = NULL;
      if (!d3d11->views.written_seen)
      {
         d3d11->views.written_seen = true;
         RARCH_LOG("[D3D11] Views' presets have each view of a software "
               "frame written straight in.\n");
      }
   }
   if (sw_upload)
   {
      /* The cached frame redrawn: already where the last upload put
       * it, and drawn from there again */
      if (     d3d11->format == d3d11->upload.format
            && (const void*)d3d11->chain.shader_preset == d3d11->upload.preset
            && video_info->shader_active == d3d11->upload.shader_active
            && video_frame_held_is(&d3d11->upload.held, frame,
               VIDEO_SCALE_PACK(width, height), pitch, video_info))
      {
         if (d3d11->upload.direct)
            d3d11->hw_direct.view = d3d11->sw_direct.texture.view;
      }
      else
      {
         bool direct = false;
         d3d11->upload.held.held_src = NULL;
         if (video_info->shader_active && d3d11_frame_mem_push(d3d11,
                  context, frame, width, height, pitch))
            GFX_INSTR_INC(GFX_INSTR_FRAME_MEM);
         /* Rendered into a lent slot: copied on the GPU, drawn from
          * history[0] like any staged frame */
         else if (d3d11_sw_lend_push(d3d11, context, sw_lend_slot,
                  sw_lend_x, sw_lend_y, width, height))
            GFX_INSTR_INC(GFX_INSTR_FRAME_LENT_WINDOW);
         else if ((   views_copies
                   || !(d3d11->chain.shader_preset && video_info->shader_active)
                   || d3d11_preset_reads_in_place(d3d11, NULL,
                      width, height))
               && d3d11_sw_direct_upload(d3d11, context,
                  width, height, pitch, frame))
         {
            GFX_INSTR_INC(GFX_INSTR_FRAME_COPY_HOST);
            d3d11->hw_direct.view = d3d11->sw_direct.texture.view;
            direct                = true;
         }
         else
         {
            GFX_INSTR_INC(GFX_INSTR_FRAME_COPY_HOST);
            d3d11_update_texture(context, width, height, pitch,
                  d3d11->format, frame, &d3d11->chain.history[0]);
         }
         if (!(  d3d11->chain.shader_preset
               && d3d11->chain.shader_preset->history_size))
         {
            video_frame_held_set(&d3d11->upload.held, frame,
                  VIDEO_SCALE_PACK(width, height), pitch, video_info);
            d3d11->upload.format        = d3d11->format;
            d3d11->upload.preset        = d3d11->chain.shader_preset;
            d3d11->upload.shader_active = video_info->shader_active;
            d3d11->upload.direct        = direct;
         }
      }
   }
   sw_pending = sw_pending && !sw_upload;
   /* d3d11->vp is the whole window while views draw. */
   if (views != d3d11->views.active)
   {
      d3d11->views.active = views;
      d3d11_update_viewport(d3d11, views);
   }
   /* With no map: whether one would be drawn whole */
   if (!video_views_chains_behind(&d3d11->views.chains, &video_info->views))
      retro_atomic_store_release_int(&d3d11->views.fallback,
            (video_info->views.num_views ? !views
             : d3d11_views_whole(d3d11, video_info->shader_active,
                     video_info->shader_subframes > 1
                  && video_info->scan_subframes)) ? 1 : 0);
   d3d11_views_publish(d3d11);

#ifdef D3D11_ROLLING_SCANLINE_SIMULATION
   if (      (video_info->shader_subframes > 1)
         &&  (video_info->scan_subframes)
         &&  !black_frame_insertion
         &&  !nonblock_state
         &&  !runloop_is_slowmotion
         &&  !runloop_is_paused
         &&  (!(d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE)))
      context->lpVtbl->RSSetState(context, d3d11->scissor_enabled);
   else
#endif /* D3D11_ROLLING_SCANLINE_SIMULATION  */
   {
      context->lpVtbl->RSSetState(context, d3d11->scissor_disabled);
   }

   d3d11->context->lpVtbl->OMSetBlendState(
         d3d11->context, d3d11->blend_disable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);
   context->lpVtbl->IASetPrimitiveTopology(context, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   {
      UINT stride = sizeof(d3d11_vertex_t);
      UINT offset = 0;
      d3d11->context->lpVtbl->IASetVertexBuffers(
            d3d11->context, 0, 1, &d3d11->frame.vbo, &stride, &offset);
   }

   texture = d3d11->chain.history;

   if (d3d11->chain.shader_preset && video_info->shader_active && !views)
   {
      const video_frame_info_t *rolling = NULL;
      bool one_subframe = black_frame_insertion || nonblock_state
         || runloop_is_slowmotion || runloop_is_paused
         || (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE);
#ifdef D3D11_ROLLING_SCANLINE_SIMULATION
      if (     !one_subframe && video_info->shader_subframes > 1
            && video_info->scan_subframes)
         rolling = video_info;
#endif
      d3d11_chain_frame(d3d11, &d3d11->chain, video_info, frame_count,
            one_subframe);
      texture = d3d11_chain_render(d3d11, &d3d11->chain,
            d3d11->hw_direct.view, rolling);
#ifdef HAVE_DXGI_HDR
      if (use_back_buffer && d3d11_hdr_borrow_final(d3d11, texture, video_info))
      {
         hdr_borrowed = true;
         use_back_buffer = false;
      }
#endif
   }


#ifdef HAVE_DXGI_HDR
   if ((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && use_back_buffer)
   {
      DXGI_FORMAT want_fmt = d3d11_back_buffer_format(
            d3d11, video_info->shader_active);
      if (     !d3d11->back_buffer.handle
            || d3d11->back_buffer.desc.Width  != video_width
            || d3d11->back_buffer.desc.Height != video_height
            || d3d11->back_buffer_req         != want_fmt)
      {
         d3d11_release_texture(&d3d11->back_buffer);
         memset(&d3d11->back_buffer, 0, sizeof(d3d11->back_buffer));
         d3d11->back_buffer.desc.Width     = video_width;
         d3d11->back_buffer.desc.Height    = video_height;
         d3d11->back_buffer.desc.Format    = want_fmt;
         d3d11->back_buffer_req            = want_fmt;
         d3d11->back_buffer.desc.BindFlags = D3D11_BIND_RENDER_TARGET;
         d3d11_init_texture(d3d11->device, &d3d11->back_buffer);
      }
      context->lpVtbl->OMSetRenderTargets(context, 1,
            &d3d11->back_buffer.rt_view, NULL);
      context->lpVtbl->ClearRenderTargetView(context,
             d3d11->back_buffer.rt_view, d3d11->clearcolor);
   }
   else
#endif
   {
      context->lpVtbl->OMSetRenderTargets(context, 1, &rtv, NULL);
      context->lpVtbl->ClearRenderTargetView(context, rtv, d3d11->clearcolor);
   }

   if (video_info->backdrop_texture && !views)
   {
      D3D11RenderTargetView target = rtv;
      float hdr                    = 0.0f;
#ifdef HAVE_DXGI_HDR
      if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
      {
         if (use_back_buffer)
            target = d3d11->back_buffer.rt_view;
         else
            hdr    = (swapchain_format == DXGI_FORMAT_R16G16B16A16_FLOAT)
               ? 2.0f : 1.0f;
      }
#endif
      d3d11_backdrop_draw(d3d11, video_info, hdr);
      /* No texture: the chain's last pass, bound, draws to the target */
      if (!texture && d3d11->chain.shader_preset)
      {
         d3d11_chain_bind_pass(d3d11, &d3d11->chain,
               d3d11->chain.shader_preset->passes - 1,
               d3d11->hw_direct.view);
         context->lpVtbl->OMSetRenderTargets(context, 1, &target, NULL);
      }
   }

   context->lpVtbl->RSSetViewports(context, 1, &d3d11->frame.viewport);

   if (texture && !views)
   {
#ifdef HAVE_DXGI_HDR
      if((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && !use_back_buffer)
      {
         d3d11_shader_t *shader = &d3d11->shaders[VIDEO_SHADER_STOCK_HDR];
         context->lpVtbl->IASetInputLayout(context, shader->layout);
         context->lpVtbl->VSSetShader(context, shader->vs, NULL, 0);
         context->lpVtbl->PSSetShader(context, shader->ps, NULL, 0);
         context->lpVtbl->GSSetShader(context, shader->gs, NULL, 0);

         {
            d3d11->hdr.ubo_values.source_size.width   = hdr_borrowed ? texture->desc.Width : width;
            d3d11->hdr.ubo_values.source_size.height  = hdr_borrowed ? texture->desc.Height : height;

            d3d11->hdr.ubo_values.output_size.width   = d3d11->chain.output_size.x;
            d3d11->hdr.ubo_values.output_size.height  = d3d11->chain.output_size.y;

            /* scanlines already lives in ubo_values: the poke wrote
             * it there, or the menu-scanline suppression around this
             * frame did; re-reading settings here was redundant and
             * a live read from the video thread. */

            d3d11_hdr_content_ubo(d3d11, video_info->shader_active,
                  d3d11_hdr_output_mode(d3d11),
                  &d3d11->hdr.ubo_values.inverse_tonemap,
                  &d3d11->hdr.ubo_values.hdr10,
                  &d3d11->hdr.ubo_values.hdr_mode);

            d3d11_hdr_ubo_update(d3d11);
         }

         context->lpVtbl->VSSetConstantBuffers(context, 0, 1, &d3d11->hdr.ubo);
         context->lpVtbl->PSSetConstantBuffers(context, 0, 1, &d3d11->hdr.ubo);      
      }
      else
#endif
      {
         d3d11_shader_t *shader = &d3d11->shaders[VIDEO_SHADER_STOCK_BLEND];
         context->lpVtbl->IASetInputLayout(context, shader->layout);
         context->lpVtbl->VSSetShader(context, shader->vs, NULL, 0);
         context->lpVtbl->PSSetShader(context, shader->ps, NULL, 0);
         context->lpVtbl->GSSetShader(context, shader->gs, NULL, 0);

         context->lpVtbl->VSSetConstantBuffers(context, 0, 1, &d3d11->frame.ubo);
      }

      /* The core's own texture when the frame was handed over that way
       * and nothing - no shader pass - has put another in its place;
       * SDR and HDR draw it through this one binding alike. */
      if (d3d11->hw_direct.view && texture == d3d11->chain.history)
         context->lpVtbl->PSSetShaderResources(
               context, 0, 1,
               &d3d11->hw_direct.view);
      else
         context->lpVtbl->PSSetShaderResources(
               context, 0, 1,
               &texture->view);
      context->lpVtbl->PSSetSamplers(
            context, 0, 1,
            &d3d11->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);
   }

#ifdef D3D11_ROLLING_SCANLINE_SIMULATION
   if (      (video_info->shader_subframes > 1)
         &&  (video_info->scan_subframes)
         &&  !black_frame_insertion
         &&  !nonblock_state
         &&  !runloop_is_slowmotion
         &&  !runloop_is_paused
         &&  (!(d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE)))
   {
      D3D11_RECT scissor_rect;

      scissor_rect.left   = 0;
      scissor_rect.top    = (unsigned int)(((float)video_height / (float)video_info->shader_subframes)
                              * (float)video_info->current_subframe);
      scissor_rect.right  = video_width ;
      scissor_rect.bottom = (unsigned int)(((float)video_height / (float)video_info->shader_subframes)
                              * (float)(video_info->current_subframe + 1));

      d3d11->context->lpVtbl->RSSetScissorRects(d3d11->context, 1,
            &scissor_rect);
   }
   else
      d3d11->context->lpVtbl->RSSetScissorRects(d3d11->context, 1, &d3d11->scissor);
#endif /* D3D11_ROLLING_SCANLINE_SIMULATION */

   if (views)
   {
      views_src.frame_count  = frame_count;
      views_src.view         = d3d11->hw_direct.view
         ? d3d11->hw_direct.view : d3d11->chain.history[0].view;
      views_src.sw           = sw_pending ? frame : NULL;
      views_src.pitch        = pitch;
      views_src.direct       = views_direct;
      views_src.imaged       = 0;
      views_src.stock        = !video_info->shader_active
         || !d3d11->chain.shader_preset
         || !d3d11->chain.shader_preset->passes;
#ifdef HAVE_DXGI_HDR
      views_src.hdr          = !views_src.stock
         && d3d11_views_content(d3d11, video_info->shader_active)
            != D3D11_VIEWS_CONTENT_SDR;
#else
      views_src.hdr          = false;
#endif
      views_src.compose      = true;
      views_src.stack_unorm  = views_stack_unorm;
      views_src.in_place     = views_in_place;
      views_src.fresh        = frame != NULL;
      views_src.one_subframe = black_frame_insertion || nonblock_state
         || runloop_is_slowmotion || runloop_is_paused
         || (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE);
      /* An image screen's chain runs once a frame: a window draws
       * what it drew here */
      views_src.imaged = d3d11_views_render(d3d11, video_info,
            &video_info->views_layout, video_info->dims,
            &d3d11->views.canvas, view_chains, &view_picks, view_rects,
#ifdef HAVE_DXGI_HDR
            ((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE) && use_back_buffer)
            ? d3d11->back_buffer.rt_view :
#endif
            rtv, views_blend, &views_src);
   }
   else if (   video_info->shader_active
            && d3d11->chain.shader_preset
            && d3d11->chain.shader_preset->backdrop_blend)
   {
      context->lpVtbl->OMSetBlendState(context, d3d11->blend_enable,
            NULL, D3D11_DEFAULT_SAMPLE_MASK);
      context->lpVtbl->Draw(context, 4, 0);
      context->lpVtbl->OMSetBlendState(context, d3d11->blend_disable,
            NULL, D3D11_DEFAULT_SAMPLE_MASK);
   }
   else
      context->lpVtbl->Draw(context, 4, 0);

#ifdef HAVE_DXGI_HDR
   /* Copy over back buffer to swap chain render targets */
   if ((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && use_back_buffer)
   {
      ID3D11ShaderResourceView* nullSRV[1] = {NULL};
      context->lpVtbl->OMSetRenderTargets(context, 1, &rtv, NULL);
      context->lpVtbl->ClearRenderTargetView(context, rtv, d3d11->clearcolor);
      context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
      context->lpVtbl->RSSetScissorRects(context, 1, &d3d11->scissor);

      {
         d3d11_shader_t *shader = &d3d11->shaders[VIDEO_SHADER_STOCK_HDR];
         context->lpVtbl->IASetInputLayout(context, shader->layout);
         context->lpVtbl->VSSetShader(context, shader->vs, NULL, 0);
         context->lpVtbl->PSSetShader(context, shader->ps, NULL, 0);
         context->lpVtbl->GSSetShader(context, shader->gs, NULL, 0);
      }

      {
         const float    prev_iscanlines            = d3d11->hdr.ubo_values.scanlines;
         const float    prev_inverse_tonemap       = d3d11->hdr.ubo_values.inverse_tonemap;
         const float    prev_hdr10                 = d3d11->hdr.ubo_values.hdr10;
         const unsigned prev_hdr_mode              = d3d11->hdr.ubo_values.hdr_mode;

         d3d11->hdr.ubo_values.source_size.width   = d3d11->chain.output_size.x;
         d3d11->hdr.ubo_values.source_size.height  = d3d11->chain.output_size.y;

         d3d11->hdr.ubo_values.output_size.width   = d3d11->chain.output_size.x;
         d3d11->hdr.ubo_values.output_size.height  = d3d11->chain.output_size.y;

         d3d11->hdr.ubo_values.scanlines           = 0.0f;

         d3d11_hdr_content_ubo(d3d11, video_info->shader_active,
               d3d11_hdr_output_mode(d3d11),
               &d3d11->hdr.ubo_values.inverse_tonemap,
               &d3d11->hdr.ubo_values.hdr10,
               &d3d11->hdr.ubo_values.hdr_mode);

         d3d11_hdr_ubo_update(d3d11);

         d3d11->hdr.ubo_values.scanlines        = prev_iscanlines;
         d3d11->hdr.ubo_values.inverse_tonemap  = prev_inverse_tonemap;
         d3d11->hdr.ubo_values.hdr10            = prev_hdr10;
         d3d11->hdr.ubo_values.hdr_mode         = prev_hdr_mode;
      }

      context->lpVtbl->VSSetConstantBuffers(context, 0, 1, &d3d11->hdr.ubo);
      context->lpVtbl->PSSetConstantBuffers(context, 0, 1, &d3d11->hdr.ubo);

      context->lpVtbl->PSSetShaderResources(
            context, 0, 1,
            &d3d11->back_buffer.view);

      context->lpVtbl->Draw(context, 4, 0);

      context->lpVtbl->PSSetShaderResources(
            context, 0, 1, nullSRV);
   }

#ifdef HAVE_DXGI_HDR
   /* Drive the HDR sprite entries: encode when UI draws directly
    * into the HDR swapchain this frame; pass through (mode 0) when
    * the menu composite will encode later. Mirrors the d3d12
    * driver. */
   if (d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE)
   {
      D3D11_MAPPED_SUBRESOURCE cb_map;
      float vals[4];

      vals[0] = 0.0f;
      vals[1] = d3d11->hdr.menu_nits;
      vals[2] = (float)d3d11->hdr.ubo_values.expand_gamut;
      vals[3] = 0.0f;

      if (!(d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE))
         vals[0] = (swapchain_format == DXGI_FORMAT_R16G16B16A16_FLOAT)
               ? 2.0f : 1.0f;

      if (SUCCEEDED(context->lpVtbl->Map(context,
                  (D3D11Resource)d3d11->sprites.hdr_cb, 0,
                  D3D11_MAP_WRITE_DISCARD, 0, &cb_map)))
      {
         memcpy(cb_map.pData, vals, sizeof(vals));
         context->lpVtbl->Unmap(context,
               (D3D11Resource)d3d11->sprites.hdr_cb, 0);
      }
      context->lpVtbl->PSSetConstantBuffers(context, 1, 1,
            &d3d11->sprites.hdr_cb);
   }
#endif

   if((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE) && 
      (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE))
   {
      static const float clear_colour[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
      /* The UI layer takes the format the menu has asked for, before
       * it is drawn into: the content composite is done with it. */
      if (     d3d11->back_buffer.handle
            && d3d11->back_buffer_req != d3d11_back_buffer_format(
                  d3d11, video_info->shader_active))
      {
         d3d11->back_buffer_req         = d3d11_back_buffer_format(
               d3d11, video_info->shader_active);
         d3d11->back_buffer.desc.Format = d3d11->back_buffer_req;
         d3d11_release_texture(&d3d11->back_buffer);
         d3d11_init_texture(d3d11->device, &d3d11->back_buffer);
      }
      context->lpVtbl->OMSetRenderTargets(context, 1,
            &d3d11->back_buffer.rt_view, NULL);

      context->lpVtbl->ClearRenderTargetView(context,
             d3d11->back_buffer.rt_view, clear_colour);
   }
#endif

   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   /* Under HDR output the UI is drawn whole, through the HDR UI pass */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout,
         d3d11_views_allowed(d3d11) && d3d11_views_ui_per_eye_ok(d3d11));
   /* A real frame without it frees the UI layer. */
   if (frame && !views_per_eye)
      d3d11_vv_target_drop(d3d11, &d3d11->views.ui_target,
            &d3d11->views.ui);
   /* Drawn and composited only when there is UI; overlays are hidden. */
   views_ui = VIDEO_VIEWS_UI_WANTED(views_per_eye,
         (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE), msg, statistics_show,
         video_info->widgets_visible)
      && d3d11_vv_target_ensure(d3d11, &d3d11->views.ui_target,
            &d3d11->views.ui, video_info->views_layout.ui_dims);
   if (views_ui)
      d3d11_views_ui_begin(d3d11, video_info);

   context->lpVtbl->RSSetState(context, d3d11->scissor_enabled);
   d3d11->context->lpVtbl->RSSetScissorRects(d3d11->context, 1, &d3d11->scissor);
   context->lpVtbl->OMSetBlendState(context, d3d11->blend_enable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);



   d3d11_sprites_begin(d3d11);

#ifdef HAVE_OVERLAY
   /* Touch overlays would straddle both eyes. */
   if (     (d3d11->flags & D3D11_ST_FLAG_OVERLAYS_ENABLE) && overlay_behind_menu
         && !views_per_eye && !overlay_away)
      d3d11_render_overlay(d3d11,
            (d3d11->flags & D3D11_ST_FLAG_OVERLAYS_FULLSCREEN)
            ? &d3d11->viewport : &d3d11->frame.viewport);
#endif

#ifdef HAVE_MENU
#ifndef HAVE_GFX_WIDGETS
   if (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE)
#endif
   {
      context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
      {
         UINT stride = sizeof(d3d11_sprite_t);
         UINT offset = 0;
         context->lpVtbl->IASetVertexBuffers(
               context, 0, 1, &d3d11->sprites.vbo, &stride, &offset);
      }
   }
#endif

#ifdef HAVE_MENU
   if (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE)
   {
      bool post_menu = menu_driver_frame_before_texture(menu_is_alive, video_info);
      d3d11_menu_texture_draw(d3d11);
      if (post_menu)
         menu_driver_frame_after_texture(video_info);
   }
   else
#endif
      if (statistics_show)
   {
      if (osd_params)
      {
         context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
         d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_enable,
               NULL, D3D11_DEFAULT_SAMPLE_MASK);
         {
            UINT stride = sizeof(d3d11_sprite_t);
            UINT offset = 0;
            context->lpVtbl->IASetVertexBuffers(
                  context, 0, 1, &d3d11->sprites.vbo, &stride, &offset);
         }
         font_driver_render_msg(d3d11,
               stat_text, video_info->stat_text_len,
               (const struct font_params*)osd_params, NULL);
      }
   }

#ifdef HAVE_OVERLAY
   if (     (d3d11->flags & D3D11_ST_FLAG_OVERLAYS_ENABLE) && !overlay_behind_menu
         && !views_per_eye && !overlay_away)
      d3d11_render_overlay(d3d11,
            (d3d11->flags & D3D11_ST_FLAG_OVERLAYS_FULLSCREEN)
            ? &d3d11->viewport : &d3d11->frame.viewport);
#endif

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
   {
      /* d3d11_render_overlay binds d3d11->overlays.vbo as the
       * input vertex buffer and may set a non-screen viewport
       * (d3d11->frame.viewport when the overlay isn't
       * fullscreen).  gfx_display_d3d11_draw writes its sprite
       * vertices into d3d11->sprites.vbo via Map() but reads
       * back from whatever buffer is currently bound, so without
       * restoring the binding here the widget draws fetch the
       * wrong vertex stream and silently produce nothing on
       * screen â€” the widget state machine still runs, the
       * sprites still get written, but the Draw() reads from
       * overlays.vbo instead.  Mirror the OSD-msg block below:
       * screen viewport, sprite vbo, sprite blend state. */
      UINT stride = sizeof(d3d11_sprite_t);
      UINT offset = 0;
      context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
      d3d11->context->lpVtbl->OMSetBlendState(d3d11->context,
            d3d11->blend_enable,
            NULL, D3D11_DEFAULT_SAMPLE_MASK);
      context->lpVtbl->IASetVertexBuffers(
            context, 0, 1, &d3d11->sprites.vbo, &stride, &offset);
      gfx_widgets_frame(video_info);
   }
#endif

   if (msg && *msg)
   {
      UINT stride = sizeof(d3d11_sprite_t);
      UINT offset = 0;
      context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
      d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_enable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);
      context->lpVtbl->IASetVertexBuffers(
            context, 0, 1, &d3d11->sprites.vbo, &stride, &offset);
      font_driver_render_msg(d3d11, msg, strlen(msg), NULL, NULL);
   }
   d3d11->flags &= ~D3D11_ST_FLAG_SPRITES_ENABLE;

   if (views_ui)
      d3d11_views_ui_end(d3d11, video_info, rtv);

#if defined(_WIN32) && !defined(__WINRT__)
   video_driver_update_title(NULL);
#endif

#ifdef HAVE_DXGI_HDR
   /* Copy over back buffer to swap chain render targets */
   if((d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE) && 
      (d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE))
   {
      ID3D11ShaderResourceView* nullSRV[1] = {NULL};
      context->lpVtbl->OMSetRenderTargets(context, 1, &rtv, NULL);
      context->lpVtbl->RSSetViewports(context, 1, &d3d11->viewport);
      context->lpVtbl->RSSetScissorRects(context, 1, &d3d11->scissor);

      {
         d3d11_shader_t *shader = &d3d11->shaders[VIDEO_SHADER_STOCK_HDR];
         context->lpVtbl->IASetInputLayout(context, shader->layout);
         context->lpVtbl->VSSetShader(context, shader->vs, NULL, 0);
         context->lpVtbl->PSSetShader(context, shader->ps, NULL, 0);
         context->lpVtbl->GSSetShader(context, shader->gs, NULL, 0);
      }

      {
         const float    prev_iscanlines            = d3d11->hdr.ubo_values.scanlines;
         const float    prev_inverse_tonemap       = d3d11->hdr.ubo_values.inverse_tonemap;
         const float    prev_hdr10                 = d3d11->hdr.ubo_values.hdr10;
         const unsigned prev_hdr_mode              = d3d11->hdr.ubo_values.hdr_mode;
         const float    prev_paper_white_nits      = d3d11->hdr.ubo_values.paper_white_nits;

         d3d11->hdr.ubo_values.scanlines           = 0.0f;

         /* Menu/overlay composite: use menu_nits for SDR menu brightness */
         d3d11->hdr.ubo_values.paper_white_nits    = d3d11->hdr.menu_nits;

         if (d3d11_hdr_output_mode(d3d11) == 2) /* scRGB: menu source is SDR */
         {
            d3d11->hdr.ubo_values.inverse_tonemap  = 0.0f;
            d3d11->hdr.ubo_values.hdr10            = 0.0f;
            d3d11->hdr.ubo_values.hdr_mode         = 2;
         }
         else /* HDR10: the back buffer was cleared to transparent black
               * before the UI drew into it, so by this pass it holds only
               * the SDR UI -- regardless of whether the core supplies PQ
               * frames.  The game reached the swapchain through the
               * back-buffer pass above and this pass alpha-blends the UI
               * over it, so encode the UI at menu_nits unconditionally.
               * Branching to passthrough on D3D11_ST_FLAG_SOURCE_HDR10
               * here treated the source as game content, which it is not:
               * that landed the UI's SDR code values raw in the PQ
               * swapchain, where code 1.0 means 10000 nits. */
         {
            d3d11->hdr.ubo_values.inverse_tonemap  = 1.0f;
            d3d11->hdr.ubo_values.hdr10            = 1.0f;
            d3d11->hdr.ubo_values.hdr_mode         = 0;
         }

         d3d11_hdr_ubo_update(d3d11);

         d3d11->hdr.ubo_values.scanlines        = prev_iscanlines;
         d3d11->hdr.ubo_values.inverse_tonemap  = prev_inverse_tonemap;
         d3d11->hdr.ubo_values.hdr10            = prev_hdr10;
         d3d11->hdr.ubo_values.hdr_mode         = prev_hdr_mode;
         d3d11->hdr.ubo_values.paper_white_nits = prev_paper_white_nits;
      }

      context->lpVtbl->VSSetConstantBuffers(context, 0, 1, &d3d11->hdr.ubo);
      context->lpVtbl->PSSetConstantBuffers(context, 0, 1, &d3d11->hdr.ubo);
      context->lpVtbl->PSSetShaderResources(
            context, 0, 1,
            &d3d11->back_buffer.view);
      context->lpVtbl->PSSetSamplers(
            context, 0, 1,
            &d3d11->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);
      {
         UINT stride = sizeof(d3d11_vertex_t);
         UINT offset = 0;
         context->lpVtbl->IASetVertexBuffers(
               context, 0, 1, &d3d11->frame.vbo, &stride, &offset);
      }

      context->lpVtbl->RSSetState(context, d3d11->scissor_disabled);
      d3d11->context->lpVtbl->OMSetBlendState(d3d11->context, d3d11->blend_enable,
         NULL, D3D11_DEFAULT_SAMPLE_MASK);
      context->lpVtbl->IASetPrimitiveTopology(context,
            D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

      context->lpVtbl->Draw(context, 4, 0);

      context->lpVtbl->PSSetShaderResources(
            context, 0, 1, nullSRV);
      context->lpVtbl->RSSetState(context, d3d11->scissor_enabled);
      context->lpVtbl->IASetPrimitiveTopology(context,
            D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
   }
#endif

#ifdef D3D11_WINDOWS
   /* Not from the BFI light dupes */
   if (     (video_info->windows || d3d11->windows.held.live
            || d3d11->windows.held.failed || d3d11->windows.held.closed
            || (d3d11->windows.held.closed_screens
               && !video_info->windows_suppressed))
         && !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
      d3d11_windows_draw(d3d11, video_info, views, view_chains, &views_src,
#ifdef HAVE_DXGI_HDR
            d3d11_views_content(d3d11, video_info->shader_active)
#else
            0
#endif
            );
#endif
   if (frame && !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
      d3d11_views_compose_gc(d3d11);

   /* The backbuffer is undefined after a flip-model present, so the
    * copy is taken now. Not from the BFI light dupes, which recurse in
    * here with the dupe lock held and would only copy the same image. */
   if (     video_info->retain_output
         && !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
   {
      d3d11_retain_backbuffer(d3d11);
      d3d11->retained_light = 1;
      d3d11->retained_dark  = 0;
   }

   if (     d3d11->shot
         && !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
   {
      d3d11_screenshot_capture(d3d11, d3d11->shot);
      d3d11->shot = NULL;
   }

   /* The recorder's copy of this frame, queued behind the render so
    * the GPU does it in its own time; read_viewport picks it up frames
    * later. Torn down when recording stops. */
   d3d11->record.streaming = video_info->gpu_recording;
   if (     video_info->gpu_recording
         || (d3d11->flags & D3D11_ST_FLAG_READBACK_PENDING))
   {
      d3d11->flags &= ~D3D11_ST_FLAG_READBACK_PENDING;
      d3d11_record_capture(d3d11);
   }
   else if (d3d11->record.enable)
      d3d11_record_free(d3d11);

#ifdef HAVE_RECORD_PYROWAVE_D3D11
   if (video_info->recording_pyrowave && !video_info->recording_pyrowave_receive
         && !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
   {
      context->lpVtbl->OMSetRenderTargets(context, 0, NULL, NULL);
      record_pyrowave_d3d11_frame(video_info->recording_gpu, d3d11->pyrowave_capture,
            (unsigned)retro_atomic_load_acquire_int(&d3d11->pyrowave_format),
            VIDEO_SCALE_PACK(video_width, video_height), d3d11->vp.pos, d3d11->vp.dims,
            d3d11_hdr_output_mode(d3d11), video_info->recording_gpu_timestamp,
            video_info->recording_pyrowave_duration, video_info->recording_gpu_capture);
   }
#endif

   if (vsync && d3d11->wait_for_vblank < 0)
   {
      d3d11->context->lpVtbl->Flush(d3d11->context);
      d3d11_hw_v2_yield_begin(d3d11);
      d3d11_wait_for_vblank(d3d11);
      d3d11_hw_v2_yield_end(d3d11);
      d3d11_present(d3d11, 0,
            present_flags | ((d3d11->flags & D3D11_ST_FLAG_HAS_ALLOW_TEARING) ? DXGI_PRESENT_ALLOW_TEARING : 0)
      );
   }
   else
   {
      /* A present that waits for the display does its waiting inside
       * the call. */
      if (d3d11->hw_v2.present_unlocked)
         d3d11_hw_v2_yield_begin(d3d11);
      d3d11_present(d3d11, d3d11->swap_interval, present_flags);
      if (d3d11->hw_v2.present_unlocked)
         d3d11_hw_v2_yield_end(d3d11);
   }

   if (vsync && d3d11->wait_for_vblank > 0)
   {
      d3d11_hw_v2_yield_begin(d3d11);
      d3d11_wait_for_vblank(d3d11);
      d3d11_hw_v2_yield_end(d3d11);
   }

   if (
           black_frame_insertion
        && !(d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE)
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
      if (bfi_light_frames > 0 && !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
      {
         d3d11->flags |= D3D11_ST_FLAG_FRAME_DUPE_LOCK;
         while (bfi_light_frames > 0)
         {
            if (!(d3d11_gfx_frame(d3d11, NULL, 0, frame_count, 0, msg, video_info)))
            {
               d3d11->flags &= ~D3D11_ST_FLAG_FRAME_DUPE_LOCK;
               return false;
            }
            --bfi_light_frames;
         }
         d3d11->flags &= ~D3D11_ST_FLAG_FRAME_DUPE_LOCK;
      }

      for (n = 0; n < video_info->bfi_dark_frames; ++n)
      {
         if (!(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
         {
            d3d11_latency_wait(d3d11, true);
            context->lpVtbl->OMSetRenderTargets(context, 1, &rtv, NULL);
            context->lpVtbl->ClearRenderTargetView(context, rtv, d3d11->clearcolor);
            d3d11_present(d3d11, d3d11->swap_interval, present_flags);
         }
      }

      /* The group this frame made, for present_last() to replay. */
      if (     video_info->retain_output
            && !(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK))
      {
         d3d11->retained_light = 1 + (video_info->black_frame_insertion
               - video_info->bfi_dark_frames);
         d3d11->retained_dark  = video_info->bfi_dark_frames;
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
         &&  (!(d3d11->flags & D3D11_ST_FLAG_MENU_ENABLE))
         &&  (!(d3d11->flags & D3D11_ST_FLAG_FRAME_DUPE_LOCK)))
   {
      d3d11->flags |= D3D11_ST_FLAG_FRAME_DUPE_LOCK;
      for (k = 1; k < video_info->shader_subframes; k++)
      {
#ifdef D3D11_ROLLING_SCANLINE_SIMULATION
         video_info->current_subframe = k;
#endif /* D3D11_ROLLING_SCANLINE_SIMULATION */

         if (d3d11->chain.shader_preset)
            for (m = 0; m < d3d11->chain.shader_preset->passes; m++)
            {
               d3d11->chain.pass[m].total_subframes = video_info->shader_subframes;
               d3d11->chain.pass[m].current_subframe = k+1;
               d3d11->chain.pass[m].swap_count       = (uint32_t)(video_info->swap_count + k);
            }
         if (!d3d11_gfx_frame(d3d11, NULL, 0, frame_count, 0, msg,
                  video_info))
         {
            d3d11->flags &= ~D3D11_ST_FLAG_FRAME_DUPE_LOCK;
            return false;
         }
      }
      d3d11->flags &= ~D3D11_ST_FLAG_FRAME_DUPE_LOCK;
   }

   Release(rtv);

   return true;
}

static void d3d11_gfx_set_nonblock_state(void* data,
      bool toggle,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   if (!d3d11)
      return;

   if (toggle || !swap_interval)
      d3d11->flags     &= ~D3D11_ST_FLAG_VSYNC;
   else
      d3d11->flags     |=  D3D11_ST_FLAG_VSYNC;

   d3d11->swap_interval = (!toggle) ? swap_interval : 0;
}

static bool d3d11_gfx_alive(void* data)
{
   bool quit;
   bool resize_chain    = false;
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   win32_check_window(NULL, &quit, &resize_chain, &d3d11->vp.full_dims);

   /* Set until the frame that resizes the chain clears it: this may be
    * asked again before that frame, and no resize then is not news. */
   if (resize_chain)
      d3d11->flags |=  D3D11_ST_FLAG_RESIZE_CHAIN;

   if (     (d3d11->flags & D3D11_ST_FLAG_RESIZE_CHAIN)
         && (VIDEO_SCALE_W(d3d11->vp.full_dims)  != 0)
         && (VIDEO_SCALE_H(d3d11->vp.full_dims) != 0))
      video_driver_set_output_dims(d3d11->vp.full_dims);

   return !quit;
}

static bool d3d11_gfx_suppress_screensaver(void* data, bool enable) { return false; }
static bool d3d11_gfx_has_windowed(void* data) { return true; }

static struct video_shader* d3d11_gfx_get_current_shader(void* data)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   if (!d3d11)
      return NULL;

   return d3d11->chain.shader_preset;
}

static void d3d11_gfx_viewport_info(void* data, struct video_viewport* vp)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   *vp = d3d11->vp;
}

#ifdef HAVE_DXGI_HDR
/* Native HDR screenshot read-back: copies the presented HDR backbuffer
 * raw (no tone-map) and converts to 48-bit RGB via the shared
 * dxgi_hdr_readback_to_rgb16 decoder, mirroring the vulkan and d3d12
 * implementations. The staging mechanics intentionally mirror
 * d3d11_gfx_read_viewport below. */
static bool d3d11_gfx_read_viewport_hdr(void *data, uint16_t *buffer,
      bool is_idle, struct rpng_hdr_metadata *out_meta)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;
   ID3D11Texture2D* BackBuffer = NULL;
   DXGISwapChain m_SwapChain;
   ID3D11Texture2D* BackBufferStagingTexture = NULL;
   D3D11_TEXTURE2D_DESC StagingDesc;
   D3D11_MAPPED_SUBRESOURCE Map;
   unsigned read_dims;
   bool is_scrgb;
   bool ret = false;
   float max_cll  = 0.0f;
   float max_fall = 0.0f;

   if (!d3d11)
      return false;

   /* Need an active HDR swapchain; SDR falls back to read_viewport. */
   if (!(d3d11->flags & D3D11_ST_FLAG_HDR_ENABLE))
      return false;
   if (!buffer)
      return true;

   /* The redraw may resize the swapchain. Do not retain a backbuffer
    * across it, or copy a changed extent into the caller's old buffer. */
   read_dims = d3d11->vp.dims;
   if (!is_idle)
      video_driver_cached_frame();
   if (d3d11->vp.dims != read_dims)
      return false;

   m_SwapChain = d3d11->swapChain;
#ifdef __cplusplus
   m_SwapChain->lpVtbl->GetBuffer(m_SwapChain, 0, IID_ID3D11Texture2D, (void**)(&BackBuffer));
#else
   m_SwapChain->lpVtbl->GetBuffer(m_SwapChain, 0, &IID_ID3D11Texture2D, (void*)(&BackBuffer));
#endif

   if (!BackBuffer)
      return false;

   BackBuffer->lpVtbl->GetDesc(BackBuffer, &StagingDesc);

   is_scrgb = (StagingDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT);
   if (!is_scrgb && (StagingDesc.Format != DXGI_FORMAT_R10G10B10A2_UNORM))
   {
      BackBuffer->lpVtbl->Release(BackBuffer);
      return false;
   }

   StagingDesc.Usage          = D3D11_USAGE_STAGING;
   StagingDesc.BindFlags      = 0;
   StagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   StagingDesc.MiscFlags      = 0;

   d3d11->device->lpVtbl->CreateTexture2D(d3d11->device, &StagingDesc, NULL, &BackBufferStagingTexture);
   if (!BackBufferStagingTexture)
   {
      BackBuffer->lpVtbl->Release(BackBuffer);
      return false;
   }

   d3d11->context->lpVtbl->CopyResource(d3d11->context,
         (D3D11Resource)BackBufferStagingTexture, (D3D11Resource)BackBuffer);

   if (SUCCEEDED(d3d11->context->lpVtbl->Map(d3d11->context,
               (D3D11Resource)BackBufferStagingTexture, 0, D3D11_MAP_READ, 0, &Map)))
   {
      unsigned vp_x      = (VIDEO_POS_X(d3d11->vp.pos) > 0) ? VIDEO_POS_X(d3d11->vp.pos) : 0;
      unsigned vp_y      = (VIDEO_POS_Y(d3d11->vp.pos) > 0) ? VIDEO_POS_Y(d3d11->vp.pos) : 0;
      unsigned vp_width  = VIDEO_SCALE_W(d3d11->vp.dims);
      unsigned vp_height = VIDEO_SCALE_H(d3d11->vp.dims);
      unsigned full_w    = VIDEO_SCALE_W(d3d11->vp.full_dims);
      unsigned full_h    = VIDEO_SCALE_H(d3d11->vp.full_dims);

      if (vp_width  > full_w)
         vp_width        = full_w;
      if (vp_height > full_h)
         vp_height       = full_h;

      dxgi_readback_clamp_window(StagingDesc.Width, StagingDesc.Height,
            &vp_x, &vp_y, &vp_width, &vp_height);

      ret = dxgi_hdr_readback_to_rgb16(StagingDesc.Format,
            Map.pData, Map.RowPitch, vp_x, vp_y, vp_width, vp_height,
            buffer, &max_cll, &max_fall);

      d3d11->context->lpVtbl->Unmap(d3d11->context,
            (D3D11Resource)BackBufferStagingTexture, 0);
   }

   BackBufferStagingTexture->lpVtbl->Release(BackBufferStagingTexture);
   BackBuffer->lpVtbl->Release(BackBuffer);

   if (!ret)
      return false;

   d3d11->hdr.max_cll  = max_cll;
   d3d11->hdr.max_fall = max_fall;

   if (out_meta)
      dxgi_hdr_meta_fill(out_meta, is_scrgb,
            d3d11->hdr.max_cll, d3d11->hdr.max_fall,
            d3d11->hdr.max_output_nits, d3d11->hdr.min_output_nits);

   return true;
}
#endif /* HAVE_DXGI_HDR */

/* The copy in @slot. False without @block while the GPU is at it yet. */
static bool d3d11_record_fetch(d3d11_video_t *d3d11, int slot,
      uint8_t *buffer, bool bgrx, bool block, bool *ret)
{
   D3D11_TEXTURE2D_DESC desc;
   D3D11_MAPPED_SUBRESOURCE mapped;
   D3D11Texture2D staging = d3d11->record.staging[slot];
   float paper_white = 0.0f;
   HRESULT hr = d3d11->context->lpVtbl->Map(d3d11->context, (D3D11Resource)staging,
         0, D3D11_MAP_READ, block ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      return false;
   if (FAILED(hr))
   {
      RARCH_ERR("[D3D11] Recording staging map failed: 0x%08lx.\n",
            (unsigned long)hr);
      *ret = false;
      return true;
   }
   staging->lpVtbl->GetDesc(staging, &desc);
#ifdef HAVE_DXGI_HDR
   paper_white = d3d11->hdr.ubo_values.paper_white_nits;
#endif
   *ret = dxgi_readback_pixels(buffer, mapped.pData, mapped.RowPitch,
         desc.Format, desc.Width, desc.Height, &d3d11->vp, bgrx, paper_white);
   d3d11->context->lpVtbl->Unmap(d3d11->context, (D3D11Resource)staging, 0);
   return true;
}

static bool d3d11_read_viewport(void* data, uint8_t* buffer, bool is_idle,
      bool bgrx)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;
   unsigned read_dims;
   int slot;
   bool ret = false;

   if (!d3d11)
      return false;

   if (d3d11->record.enable && d3d11->record.streaming)
   {
      /* The next frame in turn. The recorder treats false as "not this
       * frame" and tries again; the GPU is waited for only where the
       * recording would get too far behind. */
      record_ring_t *ring = &d3d11->record.ring;
      if (     (slot = record_ring_next(ring)) < 0
            || !d3d11_record_fetch(d3d11, slot, buffer, bgrx,
                  ring->behind >= RECORD_RING_FULL, &ret))
         return false;
      record_ring_read(ring, slot);
      return ret;
   }

   /* A screenshot: the frame drawn again, its back buffer copied before
    * Present; idle, the back buffer as it stands. That copy is waited
    * for. */
   read_dims     = d3d11->vp.dims;
   d3d11->flags |= D3D11_ST_FLAG_READBACK_PENDING;
   if (!is_idle)
      video_driver_cached_frame();
   /* A redraw can apply a pending resize, and the caller sized its
    * buffer before it. */
   if (d3d11->vp.dims != read_dims)
   {
      d3d11->flags &= ~D3D11_ST_FLAG_READBACK_PENDING;
      return false;
   }
   if (d3d11->flags & D3D11_ST_FLAG_READBACK_PENDING)
   {
      d3d11->flags &= ~D3D11_ST_FLAG_READBACK_PENDING;
      if (!d3d11_record_capture(d3d11))
         return false;
   }
   if (!d3d11->record.enable)
      return false;
   d3d11_record_fetch(d3d11, d3d11->record.ring.newest, buffer, bgrx, true,
         &ret);
   return ret;
}

static bool d3d11_gfx_read_viewport(void* data, uint8_t* buffer, bool is_idle)
{
   return d3d11_read_viewport(data, buffer, is_idle, false);
}

static bool d3d11_gfx_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   *bottom_up = false;
   return d3d11_read_viewport(data, buffer, is_idle, true);
}

static void d3d11_set_menu_texture_frame(
      void* data, const void* frame, bool rgb32,
      unsigned dims, float alpha)
{
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   d3d11_video_t* d3d11    = (d3d11_video_t*)data;
   settings_t*    settings = config_get_ptr();
   bool menu_linear_filter = settings->bools.menu_linear_filter;
   DXGI_FORMAT    format   = rgb32 ? DXGI_FORMAT_B8G8R8A8_UNORM :
      (DXGI_FORMAT)DXGI_FORMAT_EX_A4R4G4B4_UNORM;

   if (
         d3d11->menu.texture.desc.Width  != width ||
         d3d11->menu.texture.desc.Height != height ||
         d3d11->menu.source_format != format)
   {
      d3d11->menu.texture.desc.Format = format;
      d3d11->menu.texture.desc.Width  = width;
      d3d11->menu.texture.desc.Height = height;
      d3d11_release_texture(&d3d11->menu.texture);
      d3d11_init_texture(d3d11->device, &d3d11->menu.texture);
      d3d11->menu.source_format = format;
   }

   if (d3d11->menu.texture.staging)
      d3d11_update_texture(d3d11->context, width, height, 0,
            format, frame, &d3d11->menu.texture);
   d3d11->menu.texture.sampler = d3d11->samplers
      [menu_linear_filter
         ? RARCH_FILTER_LINEAR
         : RARCH_FILTER_NEAREST][RARCH_WRAP_DEFAULT];
}

static void d3d11_set_menu_texture_enable(void* data, bool state, bool full_screen)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   if (!d3d11)
      return;

   if (state)
      d3d11->flags |=  D3D11_ST_FLAG_MENU_ENABLE;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_MENU_ENABLE;

   if (full_screen)
      d3d11->flags |=  D3D11_ST_FLAG_MENU_FULLSCREEN;
   else
      d3d11->flags &= ~D3D11_ST_FLAG_MENU_FULLSCREEN;
}

static void d3d11_gfx_set_aspect_ratio(void* data, unsigned aspect_ratio_idx)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   if (d3d11)
      d3d11->flags |= D3D11_ST_FLAG_KEEP_ASPECT | D3D11_ST_FLAG_RESIZE_VIEWPORT;
}

static void d3d11_gfx_apply_state_changes(void* data)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;
   if (d3d11)
   {
      settings_t *settings = config_get_ptr();
      /* Blocking command: main is parked, so this settings read
       * cannot race, and the frame's resize path reads the latch. */
      d3d11->swapchain_bit_depth_latched =
            settings->uints.video_swapchain_bit_depth;
      d3d11->flags |= D3D11_ST_FLAG_RESIZE_VIEWPORT;
   }
}

static void d3d11_gfx_set_osd_msg(
      void* data, const char *msg, size_t msg_len,
      const struct font_params *params, void *font)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;

   if (d3d11 && (d3d11->flags & D3D11_ST_FLAG_SPRITES_ENABLE))
      font_driver_render_msg(d3d11, msg, msg_len, params, font);
}

#ifdef HAVE_THREADS
typedef struct
{
   d3d11_video_t               *d3d11;
   struct texture_image        *image;
   enum texture_filter_type     filter_type;
   uintptr_t                    handle;
} d3d11_texture_cmd_t;
#endif

/* 8-bit 4:2:0 in, RGBA out: the chroma of each 2x2 block from the one
 * sample it shares, as the CPU conversion does, either order */
static const char d3d11_planar_cs_src[] =
"planar11"
;

/* The shader and its constants, made on the first planar texture; a
 * failure turns planar textures off */
static bool d3d11_planar_init(d3d11_video_t *d3d11)
{
   D3DBlob blob = NULL;
   D3D11_BUFFER_DESC desc;
   if (d3d11->planar_cs)
      return true;
   if (retro_atomic_load_acquire_int(&d3d11->planar_failed))
      return false;
   retro_atomic_store_release_int(&d3d11->planar_failed, 1);
   if (!d3d_builtin_shader_named(d3d11_planar_cs_src, "main", "cs_5_0", &blob))
      return false;
   d3d11->device->lpVtbl->CreateComputeShader(d3d11->device,
         blob->lpVtbl->GetBufferPointer(blob),
         blob->lpVtbl->GetBufferSize(blob), NULL, &d3d11->planar_cs);
   Release(blob);
   if (!d3d11->planar_cs)
      return false;
   desc.ByteWidth           = 80;
   desc.Usage               = D3D11_USAGE_DYNAMIC;
   desc.BindFlags           = D3D11_BIND_CONSTANT_BUFFER;
   desc.CPUAccessFlags      = D3D11_CPU_ACCESS_WRITE;
   desc.MiscFlags           = 0;
   desc.StructureByteStride = 0;
   if (FAILED(d3d11->device->lpVtbl->CreateBuffer(d3d11->device, &desc,
         NULL, &d3d11->planar_cb)))
   {
      Release(d3d11->planar_cs);
      d3d11->planar_cs = NULL;
      return false;
   }
   retro_atomic_store_release_int(&d3d11->planar_failed, 0);
   return true;
}

#ifdef D3D11_FRAME_IMPORT
#define D3D11_IMPORT_TEXTURES 64

static bool d3d11_planar_array_init(d3d11_video_t *video)
{
   D3DBlob blob = NULL;
   if (video->planar_array_cs)
      return true;
   if (!d3d_builtin_shader_named("planar11_array", "main", "cs_5_0", &blob))
      return false;
   video->device->lpVtbl->CreateComputeShader(video->device,
         blob->lpVtbl->GetBufferPointer(blob),
         blob->lpVtbl->GetBufferSize(blob), NULL, &video->planar_array_cs);
   Release(blob);
   if (!video->planar_array_cs)
      return false;
   return true;
}

#define D3D11_IMPORT_FENCES   8

/* What an imported texture opened of its producer's handles, kept
 * while they name the same objects: the producer and its generation
 * (video_frame_import_t::layout) unchanged. */
typedef struct d3d11_import
{
   void                     *owner;
   unsigned                  gen;
   unsigned                  num_tex;
   unsigned                  num_fences;
   uint64_t                  tex_handle[D3D11_IMPORT_TEXTURES];
   ID3D11Texture2D          *tex[D3D11_IMPORT_TEXTURES];
   bool                      array[D3D11_IMPORT_TEXTURES];
   unsigned                  slice[D3D11_IMPORT_TEXTURES];
   D3D11ShaderResourceView   luma[D3D11_IMPORT_TEXTURES];
   D3D11ShaderResourceView   chroma[D3D11_IMPORT_TEXTURES];
   uint64_t                  fence_handle[D3D11_IMPORT_FENCES];
   ID3D11Fence              *fence[D3D11_IMPORT_FENCES];
} d3d11_import_t;

static void d3d11_import_clear(d3d11_import_t *imp)
{
   unsigned i;
   for (i = 0; i < imp->num_tex; i++)
   {
      Release(imp->luma[i]);
      Release(imp->chroma[i]);
      Release(imp->tex[i]);
   }
   for (i = 0; i < imp->num_fences; i++)
      Release(imp->fence[i]);
   imp->num_tex    = 0;
   imp->num_fences = 0;
}
#endif

static void d3d11_planar_destroy(d3d11_planar_t *p)
{
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      Release(p->plane_view[i]);
      Release(p->plane[i]);
   }
   for (i = 0; i < GFX_MAX_FRAME_HISTORY + 2; i++)
      Release(p->media_uavs[i]);
   Release(p->uav);
#ifdef D3D11_FRAME_IMPORT
   if (p->import)
   {
      d3d11_import_clear(p->import);
      free(p->import);
   }
#endif
   free(p);
}

/* @handle's planes, when it is a planar texture */
static void d3d11_planar_forget(d3d11_video_t *d3d11, uintptr_t handle)
{
   d3d11_planar_t **cur = &d3d11->planar;
   while (*cur)
   {
      d3d11_planar_t *p = *cur;
      if ((uintptr_t)p->texture == handle)
      {
         *cur = p->next;
         d3d11_planar_destroy(p);
         return;
      }
      cur = &p->next;
   }
}

/* A plane the conversion reads from where it is written */
static bool d3d11_planar_plane(D3D11Device device, unsigned w, unsigned h,
      DXGI_FORMAT fmt, D3D11Texture2D *tex, D3D11ShaderResourceView *view)
{
   D3D11_TEXTURE2D_DESC desc;
   desc.Width              = w;
   desc.Height             = h;
   desc.MipLevels          = 1;
   desc.ArraySize          = 1;
   desc.Format             = fmt;
   desc.SampleDesc.Count   = 1;
   desc.Usage              = D3D11_USAGE_DYNAMIC;
   desc.BindFlags          = D3D11_BIND_SHADER_RESOURCE;
   desc.SampleDesc.Quality = 0;
   desc.CPUAccessFlags     = D3D11_CPU_ACCESS_WRITE;
   desc.MiscFlags          = 0;
   return SUCCEEDED(device->lpVtbl->CreateTexture2D(device, &desc, NULL,
            tex))
      && SUCCEEDED(device->lpVtbl->CreateShaderResourceView(device,
            (D3D11Resource)*tex, NULL, view));
}

/* @h rows of @w bytes, @stride apart, into @plane. The last ones may still
 * be the GPU's to read: they are left to it, and this never waits. */
static bool d3d11_planar_write(D3D11DeviceContext ctx, D3D11Texture2D plane,
      const uint8_t *src, unsigned stride, unsigned w, unsigned h)
{
   D3D11_MAPPED_SUBRESOURCE mapped;
   uint8_t *dst;
   unsigned y;
   if (FAILED(ctx->lpVtbl->Map(ctx, (D3D11Resource)plane, 0,
               D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      return false;
   dst = (uint8_t*)mapped.pData;
   if (mapped.RowPitch == stride)
      memcpy(dst, src, (size_t)stride * (h - 1) + w);
   else
      for (y = 0; y < h; y++)
         memcpy(dst + (size_t)y * mapped.RowPitch,
               src + (size_t)y * stride, w);
   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)plane, 0);
   return true;
}

/* The dispatch that converts @views' planes into @uav's texture */
static bool d3d11_planar_convert(d3d11_video_t *d3d11,
      D3D11UnorderedAccessView uav, D3D11ShaderResourceView *views,
      unsigned width, unsigned height, unsigned yuv, bool interleaved,
      bool swap, unsigned sample_kind, const video_color_metadata_t *color, bool fp16,
      const unsigned *region)
{
   D3D11DeviceContext ctx          = d3d11->context;
   D3D11ShaderResourceView none[3];
   D3D11UnorderedAccessView no_uav = NULL;
   D3D11Buffer no_cb = NULL;
   D3D11_MAPPED_SUBRESOURCE mapped;
   float k[6], hdr[4];

   if (region && !d3d11->planar_array_cs)
      return false;
   if (!video_import_color(&yuv, color, k, hdr))
      return false;
   if (fp16)
      hdr[3] = -1.0f;
   if (FAILED(ctx->lpVtbl->Map(ctx, (D3D11Resource)d3d11->planar_cb, 0,
         D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
      return false;
   {
      float    *f = (float*)mapped.pData;
      uint32_t *u = (uint32_t*)mapped.pData + 8;
      memcpy((float*)mapped.pData + 12, hdr, sizeof(hdr));
      if (region)
         memcpy((uint32_t*)mapped.pData + 16, region, 4 * sizeof(*region));
      f[0] = k[0];
      f[1] = k[1];
      f[2] = k[2];
      f[3] = k[3];
      f[4] = k[4];
      f[5] = k[5];
      f[6] = interleaved ? 1.0f : 0.0f;
      f[7] = swap ? 1.0f : 0.0f;
      u[0] = width;
      u[1] = height;
      u[2] = sample_kind;
      u[3] = (yuv & IMAGE_YUV_FLAG_FULL_RANGE) ? 1 : 0;
   }
   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)d3d11->planar_cb, 0);

   ctx->lpVtbl->CSSetShader(ctx, region ? d3d11->planar_array_cs
         : d3d11->planar_cs, NULL, 0);
   ctx->lpVtbl->CSSetConstantBuffers(ctx, 0, 1, &d3d11->planar_cb);
   ctx->lpVtbl->CSSetShaderResources(ctx, 0, 3, views);
   ctx->lpVtbl->CSSetUnorderedAccessViews(ctx, 0, 1, &uav, NULL);
   ctx->lpVtbl->Dispatch(ctx, (width + 7) / 8, (height + 7) / 8, 1);
   /* Nothing of it stays bound: the texture is drawn from next */
   none[0] = none[1] = none[2] = NULL;
   ctx->lpVtbl->CSSetUnorderedAccessViews(ctx, 0, 1, &no_uav, NULL);
   ctx->lpVtbl->CSSetShaderResources(ctx, 0, 3, none);
   ctx->lpVtbl->CSSetConstantBuffers(ctx, 0, 1, &no_cb);
   ctx->lpVtbl->CSSetShader(ctx, NULL, NULL, 0);
   return true;
}

/* Each pooled output has a cached UAV. Choose storage with no history
 * readers before touching planes or dispatching; publish only on success. */
static D3D11UnorderedAccessView d3d11_planar_writable(d3d11_video_t *video,
      d3d11_planar_t *p, D3D11ShaderResourceView *destination)
{
   d3d11_texture_t *t = p->texture;
   D3D11ShaderResourceView view = t->view;
   unsigned i;
   *destination = view;
   if (!t->media_versions) return p->uav;
   if (!(view = d3d11_media_writable(video, t))) return NULL;
   for (i = 0; i < t->media_version_count; i++)
      if (t->media_versions[i] == view) break;
   if (i == t->media_version_count) return NULL;
   if (!p->media_uavs[i])
   {
      if (i == 0)
      {
         p->media_uavs[i] = p->uav;
         p->uav->lpVtbl->AddRef(p->uav);
      }
      else
      {
         D3D11Resource resource = NULL;
         HRESULT hr;
         view->lpVtbl->GetResource(view, &resource);
         hr = video->device->lpVtbl->CreateUnorderedAccessView(video->device,
               resource, NULL, &p->media_uavs[i]);
         Release(resource);
         if (FAILED(hr) || !p->media_uavs[i]) return NULL;
      }
   }
   *destination = view;
   return p->media_uavs[i];
}

/* The planes of @image into @p's, from where they lie, and the dispatch
 * that converts them into its texture */
static enum video_texture_update d3d11_planar_update(d3d11_video_t *d3d11,
      d3d11_planar_t *p, const struct texture_image *image)
{
   const struct texture_planar *tp = image->planar;
   D3D11DeviceContext ctx          = d3d11->context;
   const uint8_t *c0;
   unsigned c0_stride;
   unsigned cw = (image->width  + 1) / 2;
   unsigned ch = (image->height + 1) / 2;
   D3D11ShaderResourceView destination;
   D3D11UnorderedAccessView uav;
   bool swap;

   if (     !tp || !tp->planes[0] || !tp->planes[1] || !tp->planes[2]
         || p->texture->desc.Width  != image->width
         || p->texture->desc.Height != image->height)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (tp->chroma_step == 1 && !p->interleaved)
   {
      swap      = false;
      c0        = tp->planes[1];
      c0_stride = tp->strides[1];
   }
   else if (tp->chroma_step == 2 && p->interleaved
         && tp->planes[2] == tp->planes[1] + 1)
   {
      swap      = false;
      c0        = tp->planes[1];
      c0_stride = tp->strides[1];
   }
   else if (tp->chroma_step == 2 && p->interleaved
         && tp->planes[1] == tp->planes[2] + 1)
   {
      swap      = true;
      c0        = tp->planes[2];
      c0_stride = tp->strides[2];
   }
   else
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   if (!(uav = d3d11_planar_writable(d3d11, p, &destination)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (     !d3d11_planar_write(ctx, p->plane[0], tp->planes[0],
               tp->strides[0], image->width, image->height)
         || !d3d11_planar_write(ctx, p->plane[1], c0, c0_stride,
               p->interleaved ? cw * 2 : cw, ch)
         || (!p->interleaved && !d3d11_planar_write(ctx, p->plane[2],
               tp->planes[2], tp->strides[2], cw, ch)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!d3d11_planar_convert(d3d11, uav, p->plane_view, image->width,
            image->height, tp->yuv, p->interleaved, swap, false, NULL, false, NULL))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   d3d11_media_publish(p->texture, destination);
   p->texture->media_history.copies = 0;
   p->texture->media_history.managed = true;
   return VIDEO_TEXTURE_UPDATE_DONE;
}

/* A texture for planar frames: RGBA8 a compute shader writes, its planes
 * beside it, and the first frame converted into it */
static uintptr_t d3d11_planar_load(d3d11_video_t *d3d11,
      const struct texture_image *image, enum texture_filter_type filter)
{
   const struct texture_planar *tp = image->planar;
   D3D11Device device = d3d11->device;
   d3d11_texture_t *texture;
   d3d11_planar_t  *p;
   unsigned cw = (image->width  + 1) / 2;
   unsigned ch = (image->height + 1) / 2;

   if (     !image->width || !image->height
         || (tp->chroma_step != 1 && tp->chroma_step != 2)
         || !d3d11_planar_init(d3d11))
      return 0;
   if (!(texture = (d3d11_texture_t*)calloc(1, sizeof(*texture))))
      return 0;
   if (!(p = (d3d11_planar_t*)calloc(1, sizeof(*p))))
   {
      free(texture);
      return 0;
   }
   p->texture       = texture;
   p->interleaved   = tp->chroma_step == 2;
   texture->sampler = d3d11->samplers[
         (filter == TEXTURE_FILTER_NEAREST
          || filter == TEXTURE_FILTER_MIPMAP_NEAREST)
         ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
   texture->desc.Width     = image->width;
   texture->desc.Height    = image->height;
   texture->desc.Format    = DXGI_FORMAT_R8G8B8A8_UNORM;
   texture->desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
   if (     !d3d11_init_texture_ex(device, texture, false)
         || texture->desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM
         || FAILED(device->lpVtbl->CreateUnorderedAccessView(device,
               (D3D11Resource)texture->handle, NULL, &p->uav))
         || !d3d11_planar_plane(device, image->width, image->height,
               DXGI_FORMAT_R8_UNORM, &p->plane[0], &p->plane_view[0])
         || !d3d11_planar_plane(device, cw, ch, p->interleaved
               ? DXGI_FORMAT_R8G8_UNORM : DXGI_FORMAT_R8_UNORM,
               &p->plane[1], &p->plane_view[1])
         || (!p->interleaved && !d3d11_planar_plane(device, cw, ch,
               DXGI_FORMAT_R8_UNORM, &p->plane[2], &p->plane_view[2]))
         || d3d11_planar_update(d3d11, p, image)
               != VIDEO_TEXTURE_UPDATE_DONE)
   {
      d3d11_planar_destroy(p);
      d3d11_release_texture(texture);
      free(texture);
      return 0;
   }
   texture->media_borrowable = true;
   p->next       = d3d11->planar;
   d3d11->planar = p;
   return (uintptr_t)texture;
}

#ifdef D3D11_FRAME_IMPORT
static const GUID d3d11_iid_texture2d =
   { 0x6f15aaf2, 0xd208, 0x4e89, { 0x9a, 0xb4, 0x48, 0x95, 0x35, 0xd3, 0x4f, 0x9c } };
static const GUID d3d11_iid_fence =
   { 0xaffde9d1, 0x1df7, 0x4bb7, { 0x8a, 0x34, 0x0f, 0x46, 0x25, 0x1d, 0xab, 0x80 } };
static const GUID d3d11_iid_device5 =
   { 0x8ffde202, 0xa0e7, 0x45df, { 0x9e, 0x01, 0xe8, 0x37, 0x80, 0x1b, 0x5e, 0xa0 } };
static const GUID d3d11_iid_context4 =
   { 0x917600da, 0xf58c, 0x4c33, { 0x98, 0xd8, 0x3e, 0x15, 0xb3, 0x90, 0xfa, 0x24 } };

/* The NV12/P010 texture behind @handle, opened once, and its planes' views;
 * -1 when it cannot be read as a @w x @h frame */
static int d3d11_import_tex(d3d11_video_t *d3d11, d3d11_import_t *imp,
      uint64_t handle, unsigned w, unsigned h, unsigned pixfmt,
      unsigned slice, unsigned crop_x, unsigned crop_y)
{
   D3D11_SHADER_RESOURCE_VIEW_DESC vd;
   D3D11_TEXTURE2D_DESC desc;
   ID3D11Texture2D *tex = NULL;
   unsigned i;
   bool packed = pixfmt == IMAGE_PIXFMT_YUV8_FP16 || pixfmt == IMAGE_PIXFMT_YUV10_FP16;

   for (i = 0; i < imp->num_tex; i++)
      if (imp->tex_handle[i] == handle && imp->slice[i] == slice)
      {
         tex = imp->tex[i];
         break;
      }
   if (!tex && (imp->num_tex >= D3D11_IMPORT_TEXTURES
         || FAILED(d3d11->device5->lpVtbl->OpenSharedResource1(d3d11->device5,
               (HANDLE)(uintptr_t)handle, RETRO_GUID_REF(d3d11_iid_texture2d), (void**)&tex))))
      return -1;
   tex->lpVtbl->GetDesc(tex, &desc);
   if (desc.Format != (packed ? DXGI_FORMAT_R16G16B16A16_FLOAT : pixfmt == IMAGE_PIXFMT_P010
               ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12)
         || !w || !h || desc.MipLevels != 1 || desc.SampleDesc.Count != 1
         || slice >= desc.ArraySize || crop_x > desc.Width
         || crop_y > desc.Height || w > desc.Width - crop_x
         || h > desc.Height - crop_y || ((crop_x | crop_y) & 1))
   {
      if (i == imp->num_tex) Release(tex);
      return -1;
   }
   if (i < imp->num_tex)
      return (int)i;
   memset(&vd, 0, sizeof(vd));
   imp->array[i] = desc.ArraySize > 1 || desc.Width != w || desc.Height != h;
   vd.ViewDimension = imp->array[i] ? D3D11_SRV_DIMENSION_TEXTURE2DARRAY
      : D3D11_SRV_DIMENSION_TEXTURE2D;
   if (imp->array[i])
   {
      vd.Texture2DArray.MipLevels = 1;
      vd.Texture2DArray.ArraySize = 1;
      vd.Texture2DArray.FirstArraySlice = slice;
   }
   else
      vd.Texture2D.MipLevels = 1;
   vd.Format                    = packed ? DXGI_FORMAT_R16G16B16A16_FLOAT : pixfmt == IMAGE_PIXFMT_P010
      ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
   if (FAILED(d3d11->device->lpVtbl->CreateShaderResourceView(d3d11->device,
         (D3D11Resource)tex, &vd, &imp->luma[i])))
      imp->luma[i] = NULL;
   vd.Format                    = pixfmt == IMAGE_PIXFMT_P010
      ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
   if (     !imp->luma[i]
         || (!packed && FAILED(d3d11->device->lpVtbl->CreateShaderResourceView(
               d3d11->device, (D3D11Resource)tex, &vd, &imp->chroma[i]))))
   {
      Release(imp->luma[i]);
      imp->luma[i]   = NULL;
      imp->chroma[i] = NULL;
      Release(tex);
      return -1;
   }
   imp->tex[i]        = tex;
   imp->tex_handle[i] = handle;
   imp->slice[i] = slice;
   imp->num_tex++;
   return (int)i;
}

/* The fence behind @handle, opened once; NULL when it cannot be */
static ID3D11Fence *d3d11_import_fence(d3d11_video_t *d3d11,
      d3d11_import_t *imp, uint64_t handle)
{
   ID3D11Fence *f = NULL;
   unsigned i;
   for (i = 0; i < imp->num_fences; i++)
      if (imp->fence_handle[i] == handle)
         return imp->fence[i];
   if (     imp->num_fences >= D3D11_IMPORT_FENCES
         || FAILED(d3d11->device5->lpVtbl->OpenSharedFence(d3d11->device5,
               (HANDLE)(uintptr_t)handle, RETRO_GUID_REF(d3d11_iid_fence), (void**)&f))
         || !f)
      return NULL;
   imp->fence[imp->num_fences]        = f;
   imp->fence_handle[imp->num_fences] = handle;
   imp->num_fences++;
   return f;
}

/* An RGBA texture imported frames convert into */
static d3d11_planar_t *d3d11_import_new(d3d11_video_t *d3d11, unsigned w,
      unsigned h, enum texture_filter_type filter, DXGI_FORMAT output_format)
{
   D3D11Device device = d3d11->device;
   d3d11_texture_t *texture;
   d3d11_planar_t  *p;

   if (!(texture = (d3d11_texture_t*)calloc(1, sizeof(*texture))))
      return NULL;
   if (     !(p = (d3d11_planar_t*)calloc(1, sizeof(*p)))
         || !(p->import = (d3d11_import_t*)calloc(1, sizeof(*p->import))))
   {
      free(p);
      free(texture);
      return NULL;
   }
   p->texture       = texture;
   p->interleaved   = true;
   texture->sampler = d3d11->samplers[
         (filter == TEXTURE_FILTER_NEAREST
          || filter == TEXTURE_FILTER_MIPMAP_NEAREST)
         ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
   texture->desc.Width     = w;
   texture->desc.Height    = h;
   texture->desc.Format    = output_format;
   texture->desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
   if (     !d3d11_init_texture_ex(device, texture, false)
         || texture->desc.Format != output_format
         || FAILED(device->lpVtbl->CreateUnorderedAccessView(device,
               (D3D11Resource)texture->handle, NULL, &p->uav)))
   {
      d3d11_planar_destroy(p);
      d3d11_release_texture(texture);
      free(texture);
      return NULL;
   }
   p->next       = d3d11->planar;
   d3d11->planar = p;
   return p;
}

static enum video_texture_update d3d11_import_texture(void *data,
      uintptr_t *id, const video_frame_import_t *f,
      enum texture_filter_type filter)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   D3D11ShaderResourceView destination;
   D3D11UnorderedAccessView uav;
   D3D11ShaderResourceView views[3];
   d3d11_planar_t *p    = NULL;
   d3d11_import_t *imp;
   ID3D11Fence *wait    = NULL;
   ID3D11Fence *done    = NULL;
   unsigned w, h, region[4];
   bool ok;
   DXGI_FORMAT output_format;
   int t;

   if (     !d3d11 || !id || !f || !d3d11->context4
         || (f->pixfmt != IMAGE_PIXFMT_NV12 && f->pixfmt != IMAGE_PIXFMT_YUV8_FP16
            && f->pixfmt != IMAGE_PIXFMT_YUV10_FP16 && f->pixfmt != IMAGE_PIXFMT_P010)
         || !(d3d11->import_formats & f->pixfmt) || !f->image
         || !d3d11_planar_init(d3d11))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (f->output_pixfmt && f->output_pixfmt != IMAGE_PIXFMT_8888
         && f->output_pixfmt != IMAGE_PIXFMT_FP16)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   output_format = f->output_pixfmt == IMAGE_PIXFMT_FP16
      ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;

   w = VIDEO_SCALE_W(f->dims);
   h = VIDEO_SCALE_H(f->dims);
   if (!w || !h)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (*id)
   {
      for (p = d3d11->planar; p; p = p->next)
         if ((uintptr_t)p->texture == *id)
            break;
      if (     !p || !p->import
            || p->texture->desc.Width  != w
            || p->texture->desc.Height != h
            || p->texture->desc.Format != output_format)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   else if (!(p = d3d11_import_new(d3d11, w, h, filter, output_format)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   /* another producer's handles: what was opened names other things */
   imp = p->import;
   if (imp->owner != f->owner || imp->gen != f->layout)
   {
      d3d11_import_clear(imp);
      imp->owner = f->owner;
      imp->gen   = f->layout;
   }
   if ((t = d3d11_import_tex(d3d11, imp, f->image, w, h, f->pixfmt,
            f->array_slice, f->crop_x, f->crop_y)) < 0)
   {
      d3d11_import_clear(imp);
      t = d3d11_import_tex(d3d11, imp, f->image, w, h, f->pixfmt,
            f->array_slice, f->crop_x, f->crop_y);
   }
   if (     t < 0
         || (imp->array[t] && !d3d11_planar_array_init(d3d11))
         || (f->wait && !(wait = d3d11_import_fence(d3d11, imp, f->wait)))
         || (f->done && !(done = d3d11_import_fence(d3d11, imp, f->done))))
   {
      if (!*id)
      {
         uintptr_t made = (uintptr_t)p->texture;
         d3d11_planar_forget(d3d11, made);
         d3d11_release_texture((d3d11_texture_t*)made);
         free((d3d11_texture_t*)made);
      }
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }

   if (!(uav = d3d11_planar_writable(d3d11, p, &destination)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (wait)
      d3d11->context4->lpVtbl->Wait(d3d11->context4, wait, f->wait_value);
   views[0] = imp->luma[t];
   views[1] = imp->chroma[t];
   views[2] = NULL;
   region[0] = f->crop_x; region[1] = f->crop_y;
   region[2] = 0; region[3] = 0;
   ok       = d3d11_planar_convert(d3d11, uav, views, w, h, f->yuv,
         true, false, f->pixfmt == IMAGE_PIXFMT_YUV8_FP16 ? 2
            : f->pixfmt == IMAGE_PIXFMT_YUV10_FP16 ? 3 : f->pixfmt == IMAGE_PIXFMT_P010, &f->color,
         p->texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT,
         imp->array[t] ? region : NULL);
   /* read or not, the producer may have it back */
   if (done)
      d3d11->context4->lpVtbl->Signal(d3d11->context4, done, f->done_value);
   if (!ok)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   d3d11_media_publish(p->texture, destination);
   p->texture->media_borrowable = true;
   p->texture->media_history.copies = 0;
   p->texture->media_history.managed = true;
   if (!*id)
      *id = (uintptr_t)p->texture;
   return VIDEO_TEXTURE_UPDATE_DONE;
}

/* Frames from another device's decoders, where both ends can share
 * them: the driver's device and context at the 11.4 interfaces, NV12/P010
 * shared and read in a shader */
static uintptr_t d3d11_gfx_load_texture_internal(
      d3d11_video_t* d3d11, struct texture_image* image,
      enum texture_filter_type filter_type);
static enum video_texture_update d3d11_gfx_update_texture_internal(
      d3d11_video_t *d3d11, uintptr_t handle,
      const struct texture_image *image);
static bool d3d11_gfx_supports_texture_format(void* data,
      enum texture_gpu_format fmt);

/* A movie frame in memory: its planes through the planar upload, which
 * copies them, into a texture of their own; released once copied. */
static enum video_texture_update d3d11_import_movie_planes(d3d11_video_t *v,
      const video_frame_import_t *f)
{
   struct texture_image img;
   enum video_texture_update result = VIDEO_TEXTURE_UPDATE_DONE;
   if (!d3d11_gfx_supports_texture_format(v, TEXTURE_GPU_FORMAT_YUV420))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   memset(&img, 0, sizeof(img));
   img.width  = VIDEO_SCALE_W(f->dims);
   img.height = VIDEO_SCALE_H(f->dims);
   img.planar = &f->planar;
   if (v->movie_texture && (!v->movie_cpu
            || ((d3d11_texture_t*)v->movie_texture)->desc.Width  != img.width
            || ((d3d11_texture_t*)v->movie_texture)->desc.Height != img.height))
      d3d11_import_movie_frame(v, NULL);
   if (v->movie_texture)
      result = d3d11_gfx_update_texture_internal(v, v->movie_texture, &img);
   else if (!(v->movie_texture = d3d11_gfx_load_texture_internal(v, &img, TEXTURE_FILTER_LINEAR)))
      result = VIDEO_TEXTURE_UPDATE_REFUSED;
   if (result != VIDEO_TEXTURE_UPDATE_DONE)
      return result;
   v->movie_cpu     = true;
   v->movie_pending = true;
   if (f->abandon)
      f->abandon(f->owner, f->done, f->done_value);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static enum video_texture_update d3d11_import_movie_frame(void *data,
      const video_frame_import_t *f)
{
   d3d11_video_t *v = (d3d11_video_t*)data;
   enum video_texture_update result;
   if (!v) return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!f)
   {
      if (v->movie_texture)
      {
         v->chain.history[0].desc.Format = v->format;
         v->chain.history[0].desc.Width = 0;
         v->flags |= D3D11_ST_FLAG_INIT_HISTORY | D3D11_ST_FLAG_RESIZE_RTS;
         Release(v->hw_v2.texture);
         v->hw_v2.texture = NULL;
      }
      d3d11_gfx_unload_texture_internal(v, v->movie_texture);
      v->movie_texture = 0;
      v->movie_pending = false;
      v->movie_cpu     = false;
      v->hw_direct.view = NULL;
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
   if (VIDEO_FRAME_IMPORT_IS_CPU(f))
      return d3d11_import_movie_planes(v, f);
   /* a decoder's frame imports into a texture made for it */
   if (v->movie_texture && v->movie_cpu)
      d3d11_import_movie_frame(v, NULL);
   result = d3d11_import_texture(v, &v->movie_texture, f, TEXTURE_FILTER_LINEAR);
   if (result == VIDEO_TEXTURE_UPDATE_DONE)
      v->movie_pending = true;
   return result;
}

static const void *d3d11_movie_prepare(d3d11_video_t *v, const void *frame)
{
   d3d11_texture_t *texture;
   if (!v) return frame;
   if (frame && frame != RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (v->movie_texture) d3d11_import_movie_frame(v, NULL);
      return frame;
   }
   if (!v->movie_texture || (!v->movie_pending && frame != RETRO_HW_FRAME_BUFFER_VALID))
      return frame;
   texture = (d3d11_texture_t*)v->movie_texture;
   v->movie_pending = false;
   Release(v->hw_v2.texture);
   texture->handle->lpVtbl->AddRef(texture->handle);
   v->hw_v2.texture = texture->handle;
   v->hw_direct.eligible = true;
   return RETRO_HW_FRAME_BUFFER_VALID;
}

static void d3d11_frame_import_init(d3d11_video_t *d3d11)
{
   D3D11_FEATURE_DATA_D3D11_OPTIONS4 opt4;
   UINT support = 0;

   if (     d3d11->supportedFeatureLevel < D3D_FEATURE_LEVEL_11_0
         || FAILED(d3d11->device->lpVtbl->QueryInterface(d3d11->device,
               RETRO_GUID_REF(d3d11_iid_device5), (void**)&d3d11->device5)))
   {
      d3d11->device5 = NULL;
      return;
   }
   opt4.ExtendedNV12SharedTextureSupported = FALSE;
   if (     FAILED(d3d11->context->lpVtbl->QueryInterface(d3d11->context,
               RETRO_GUID_REF(d3d11_iid_context4), (void**)&d3d11->context4))
         || FAILED(d3d11->device->lpVtbl->CheckFeatureSupport(d3d11->device,
               D3D11_FEATURE_D3D11_OPTIONS4, &opt4, sizeof(opt4)))
         || !opt4.ExtendedNV12SharedTextureSupported
         || FAILED(d3d11->device->lpVtbl->CheckFormatSupport(d3d11->device,
               DXGI_FORMAT_NV12, &support))
         || !(support & D3D11_FORMAT_SUPPORT_SHADER_LOAD)
         || !d3d11_planar_init(d3d11))
   {
      RARCH_LOG("[D3D11] No NV12 frames shared between devices: video previews decode on the CPU.\n");
      Release(d3d11->context4);
      Release(d3d11->device5);
      d3d11->context4 = NULL;
      d3d11->device5  = NULL;
      return;
   }
   d3d11->import_formats = IMAGE_PIXFMT_NV12;
   support = 0;
   if (SUCCEEDED(d3d11->device->lpVtbl->CheckFormatSupport(d3d11->device,
            DXGI_FORMAT_P010, &support))
         && (support & D3D11_FORMAT_SUPPORT_SHADER_LOAD))
      d3d11->import_formats |= IMAGE_PIXFMT_P010;
   d3d11->video_decode = d3d11_video_decode_init_formats(d3d11->device,
         d3d11->import_formats | (d3d11_planar_array_init(d3d11)
               ? D3D11_VIDEO_DECODE_SHADER_DPB : 0));
   {
      const settings_t *decode_settings = config_get_ptr();
      d3d11->nvdec_decode = d3d11->video_decode && d3d11_video_decode_nvdec_available(d3d11->adapter);
      if (d3d11->nvdec_decode)
         d3d11->import_formats |= IMAGE_PIXFMT_YUV8_FP16 | IMAGE_PIXFMT_YUV10_FP16;
      if (decode_settings && decode_settings->uints.video_hw_decode == VIDEO_HW_DECODE_NVDEC)
      {
         if (!d3d11->nvdec_decode || !d3d11_video_decode_select_nvdec())
            d3d11_video_decode_disable();
      }
      else if (decode_settings && decode_settings->uints.video_hw_decode != VIDEO_HW_DECODE_AUTO
            && decode_settings->uints.video_hw_decode != VIDEO_HW_DECODE_OFF
            && decode_settings->uints.video_hw_decode != VIDEO_HW_DECODE_D3D11VA)
         d3d11_video_decode_disable();
   }
   RARCH_LOG("[D3D11] Video previews %s.\n", d3d11->video_decode
         ? "decode on the GPU where it can" : "decode on the CPU");
}

static void d3d11_frame_import_deinit(d3d11_video_t *d3d11)
{
   d3d11_import_movie_frame(d3d11, NULL);
   if (d3d11->video_decode)
      d3d11_video_decode_deinit();
   d3d11->video_decode = false;
   d3d11->import_formats = 0;
   Release(d3d11->context4);
   Release(d3d11->device5);
   d3d11->context4     = NULL;
   d3d11->device5      = NULL;
}
#endif

static bool d3d11_get_device(void *data, video_device_info_t *info)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11 || !d3d11->device || !info)
      return false;
   info->api            = VIDEO_DEVICE_D3D11;
   info->device         = (void*)d3d11->device;
#ifdef HAVE_RECORD_PYROWAVE_D3D11
   info->queue = (void*)d3d11->context;
   info->output_format = (unsigned)retro_atomic_load_acquire_int(&d3d11->pyrowave_format);
   info->output_bit_depth = info->output_format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 16
      : info->output_format == DXGI_FORMAT_R10G10B10A2_UNORM ? 10 : 8;
#endif
#ifdef D3D11_FRAME_IMPORT
   if (d3d11->video_decode)
      info->decode_backends = 1u << VIDEO_HW_DECODE_D3D11VA;
   if (d3d11->nvdec_decode) info->decode_backends |= 1u << VIDEO_HW_DECODE_NVDEC;
   info->import_formats = d3d11->import_formats;
   /* movie frames in memory, through the planar upload */
   if (d3d11_gfx_supports_texture_format(d3d11, TEXTURE_GPU_FORMAT_YUV420))
      info->import_formats |= IMAGE_PIXFMT_I420;
#endif
   return true;
}

/* Inner load function -- performs all DeviceContext-touching work.
 * Must run on the same thread that owns the D3D11 immediate
 * context (ID3D11DeviceContext is NOT thread-safe). */
static uintptr_t d3d11_gfx_load_texture_internal(
      d3d11_video_t* d3d11, struct texture_image* image,
      enum texture_filter_type filter_type)
{
   d3d11_texture_t* texture = NULL;
   DXGI_FORMAT   src_format = image->fp16
         ? DXGI_FORMAT_R16G16B16A16_FLOAT
         : image->pix10
         ? DXGI_FORMAT_R10G10B10A2_UNORM
         : DXGI_FORMAT_B8G8R8A8_UNORM;

   if (!d3d11)
      return 0;
   if (image->planar)
      return d3d11_planar_load(d3d11, image, filter_type);

   texture = (d3d11_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return 0;

   switch (filter_type)
   {
      case TEXTURE_FILTER_MIPMAP_LINEAR:
#ifndef __WINRT__
         texture->desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
#endif
         /* fallthrough */
      case TEXTURE_FILTER_LINEAR:
         texture->sampler = d3d11->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
         break;
      case TEXTURE_FILTER_MIPMAP_NEAREST:
#ifndef __WINRT__
         texture->desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
#endif
         /* fallthrough */
      case TEXTURE_FILTER_NEAREST:
         texture->sampler = d3d11->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
         break;
   }

   texture->desc.Width  = image->width;
   texture->desc.Height = image->height;
   texture->desc.Format = src_format;

   /* A loaded texture has no staging twin until an in-place update
    * needs one: the image goes straight in */
   d3d11_release_texture(texture);
   if (!d3d11_init_texture_ex(d3d11->device, texture, false))
   {
      free(texture);
      return 0;
   }

   if (     texture->desc.Format == src_format
         && src_format != DXGI_FORMAT_R10G10B10A2_UNORM)
   {
      d3d11->context->lpVtbl->UpdateSubresource(d3d11->context,
            (D3D11Resource)texture->handle, 0, NULL, image->pixels,
            image->width * (image->fp16 ? 8 : 4), 0);
      if (texture->desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS)
         d3d11->context->lpVtbl->GenerateMips(d3d11->context, texture->view);
   }
   else
   {
      /* Another format than the image's: converted on the way through
       * the staging twin, without which there is no texture to hand out */
      d3d11_init_staging(d3d11->device, texture);
      if (!texture->staging)
      {
         d3d11_release_texture(texture);
         free(texture);
         return 0;
      }
      d3d11_update_texture(d3d11->context, image->width, image->height,
            0, src_format, image->pixels, texture);
   }

   texture->media_history.managed = true;
   texture->media_borrowable = true;
   texture->lend_bpp = image->fp16
      ? (texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 0)
      : (!image->pix10 && !image->supports_rgba && !image->compressed
            && texture->desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? 4 : 0);
   return (uintptr_t)texture;
}

/* Inner unload -- releases COM objects.  While COM Release is
 * itself thread-safe, doing it on a resource the GPU is still
 * referencing via the ImmediateContext's pending command stream
 * can cause the GPU to access freed memory.  Running unload on
 * the video thread serialises it with the context's draw calls. */
static void d3d11_gfx_unload_texture_internal(d3d11_video_t *d3d11,
      uintptr_t handle)
{
   d3d11_texture_t* texture = (d3d11_texture_t*)handle;

   if (!texture)
      return;
   if (d3d11)
      d3d11_planar_forget(d3d11, handle);

   d3d11_release_texture(texture);
   free(texture);
}

#ifdef HAVE_THREADS
static uintptr_t d3d11_texture_load_wrap(void *data)
{
   d3d11_texture_cmd_t *cmd = (d3d11_texture_cmd_t*)data;
   cmd->handle = d3d11_gfx_load_texture_internal(
         cmd->d3d11, cmd->image, cmd->filter_type);
   return 0;
}

static uintptr_t d3d11_texture_unload_wrap(void *data)
{
   d3d11_texture_cmd_t *cmd = (d3d11_texture_cmd_t*)data;
   d3d11_gfx_unload_texture_internal(cmd->d3d11, cmd->handle);
   return 0;
}
#endif

static uintptr_t d3d11_gfx_load_texture(
      void* video_data, void* data, bool threaded, enum texture_filter_type filter_type)
{
   d3d11_video_t*        d3d11 = (d3d11_video_t*)video_data;
   struct texture_image* image = (struct texture_image*)data;

#ifdef HAVE_THREADS
   /* ID3D11DeviceContext is NOT thread-safe.  When threaded
    * video is active, d3d11_gfx_frame runs on the video thread
    * and submits draws via d3d11->context.  If the main thread
    * concurrently calls context methods (Map/Unmap/
    * CopySubresourceRegion) from load_texture, the resulting
    * concurrent access is undefined behaviour.
    *
    * Dispatch to the video thread so all context access is
    * serialised on a single thread. */
   if (threaded)
   {
      d3d11_texture_cmd_t cmd;
      cmd.d3d11       = d3d11;
      cmd.image       = image;
      cmd.filter_type = filter_type;
      cmd.handle      = 0;
      video_thread_texture_handle(&cmd, d3d11_texture_load_wrap);
      return cmd.handle;
   }
#endif

   return d3d11_gfx_load_texture_internal(d3d11, image, filter_type);
}

static bool d3d11_texture_lend_map(d3d11_texture_lend_t *lend, unsigned slot)
{
   D3D11_MAPPED_SUBRESOURCE mapped;
   unsigned bit = 1u << slot;
   HRESULT hr;
   if (lend->valid & bit || lend->failed & bit)
      return true;
   hr = lend->context->lpVtbl->Map(lend->context,
         (D3D11Resource)lend->staging[slot], 0,
         D3D11_MAP_READ_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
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

static void *d3d11_gfx_texture_lend(void *data, uintptr_t id, unsigned slot,
      size_t pitch, size_t *out_pitch)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   d3d11_texture_t *texture = (d3d11_texture_t*)id;
   d3d11_texture_lend_t *lend;
   if (     !d3d11 || !d3d11->context || !texture || slot >= 2
         || !texture->lend_bpp || !texture->handle
         || texture->desc.MipLevels != 1
         || texture->desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS
         || pitch != (size_t)texture->desc.Width * texture->lend_bpp)
      return NULL;
   if (!texture->lend)
   {
      if (!(texture->lend = (d3d11_texture_lend_t*)calloc(1,
                  sizeof(*texture->lend))))
         return NULL;
      texture->lend->context = d3d11->context;
      d3d11->context->lpVtbl->AddRef(d3d11->context);
   }
   lend = texture->lend;
   if (!lend->staging[slot])
   {
      D3D11_TEXTURE2D_DESC desc = texture->desc;
      desc.BindFlags = desc.MiscFlags = 0;
      desc.Usage = D3D11_USAGE_STAGING;
      /* Surface replacement may read a loan before retiring it. */
      desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
      d3d11->device->lpVtbl->CreateTexture2D(d3d11->device, &desc, NULL,
            &lend->staging[slot]);
      if (!lend->staging[slot])
         return NULL;
   }
   if (     !d3d11_texture_lend_map(lend, slot) || lend->failed & (1u << slot)
         || lend->mapped[slot].RowPitch < pitch
         || (!out_pitch && lend->mapped[slot].RowPitch != pitch))
      return NULL;
   if (out_pitch)
      *out_pitch = lend->mapped[slot].RowPitch;
   return lend->mapped[slot].pData;
}

static bool d3d11_gfx_texture_lend_ready(void *data, uintptr_t id, unsigned slot)
{
   d3d11_texture_t *texture = (d3d11_texture_t*)id;
   (void)data;
   if (!texture || !texture->lend || slot >= 2
         || !texture->lend->staging[slot])
      return true;
   return d3d11_texture_lend_map(texture->lend, slot);
}

/* Same-size contents into a texture d3d11_gfx_load_texture made: the
 * staging texture it kept is mapped and copied into the resource, as
 * for the first upload. Immediate-context work, so the video thread's
 * when the wrapper is up. */
static enum video_texture_update d3d11_gfx_update_texture_internal(
      d3d11_video_t *d3d11, uintptr_t handle,
      const struct texture_image *image)
{
   D3D11_MAPPED_SUBRESOURCE mapped;
   D3D11_BOX box;
   D3D11DeviceContext ctx   = d3d11->context;
   d3d11_texture_t *texture = (d3d11_texture_t*)handle;
   D3D11Resource upload;
   D3D11ShaderResourceView destination;
   HRESULT hr;

   if (d3d11 && image->planar)
   {
      d3d11_planar_t *p = d3d11->planar;
      while (p && p->texture != texture)
         p = p->next;
      return p ? d3d11_planar_update(d3d11, p, image)
               : VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   if (     !d3d11 || !texture
         || texture->desc.Width  != image->width
         || texture->desc.Height != image->height)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   destination = texture->view;
   if (texture->media_versions
         && !(destination = d3d11_media_writable(d3d11, texture)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (texture->lend)
   {
      unsigned slot;
      for (slot = 0; slot < 2; slot++)
         if (image->pixels && image->pixels == texture->lend->mapped[slot].pData)
         {
            if (!(texture->lend->valid & (1u << slot)))
               return VIDEO_TEXTURE_UPDATE_DROPPED;
            if (image->pix10 || (image->fp16 ? 8u : 4u) != texture->lend_bpp
                  || (!image->fp16 && image->supports_rgba))
               return VIDEO_TEXTURE_UPDATE_REFUSED;
            upload = (D3D11Resource)texture->lend->staging[slot];
            ctx->lpVtbl->Unmap(ctx, upload, 0);
            texture->lend->valid &= ~(1u << slot);
            texture->lend->mapped[slot].pData = NULL;
            goto upload;
         }
   }
   if (!texture->staging)
      d3d11_init_staging(d3d11->device, texture);
   if (!texture->staging)
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   /* The staging texture the last update copied from may still be
    * the GPU's; a plain map would wait for it. This is a streaming
    * frame with a newer one behind it, so it is dropped instead and
    * the texture keeps what it shows. */
   hr = ctx->lpVtbl->Map(ctx, (D3D11Resource)texture->staging, 0,
         D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
   if (hr == DXGI_ERROR_WAS_STILL_DRAWING)
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   if (FAILED(hr))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   dxgi_copy(image->width, image->height,
         image->fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT
         : image->pix10 ? DXGI_FORMAT_R10G10B10A2_UNORM
         : DXGI_FORMAT_B8G8R8A8_UNORM, 0,
         image->pixels, texture->desc.Format, mapped.RowPitch, mapped.pData);
   ctx->lpVtbl->Unmap(ctx, (D3D11Resource)texture->staging, 0);
   upload = (D3D11Resource)texture->staging;

upload:
   d3d11_media_publish(texture, destination);
   box.left   = 0;
   box.top    = 0;
   box.front  = 0;
   box.right  = image->width;
   box.bottom = image->height;
   box.back   = 1;
   texture->media_history.copies = 0;
   ctx->lpVtbl->CopySubresourceRegion(ctx, (D3D11Resource)texture->handle,
         0, 0, 0, 0, upload, 0, &box);
   if (texture->desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS)
      ctx->lpVtbl->GenerateMips(ctx, texture->view);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

#ifdef HAVE_THREADS
static uintptr_t d3d11_texture_update_wrap(void *data)
{
   d3d11_texture_cmd_t *cmd = (d3d11_texture_cmd_t*)data;
   return (uintptr_t)d3d11_gfx_update_texture_internal(cmd->d3d11,
         cmd->handle, cmd->image);
}
#endif

static enum video_texture_update d3d11_gfx_update_texture(
      void *video_data, uintptr_t id, const struct texture_image *ti,
      bool threaded)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)video_data;
   if (!id || !ti || (!ti->pixels && !ti->planar))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

#ifdef HAVE_THREADS
   if (threaded)
   {
      d3d11_texture_cmd_t cmd;
      cmd.d3d11       = d3d11;
      cmd.image       = (struct texture_image*)ti;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      cmd.handle      = id;
      return (enum video_texture_update)video_thread_texture_handle(
            &cmd, d3d11_texture_update_wrap);
   }
#endif

   return d3d11_gfx_update_texture_internal(d3d11, id, ti);
}

static void d3d11_gfx_unload_texture(void* data,
      bool threaded, uintptr_t handle)
{
   if (!handle)
      return;

#ifdef HAVE_THREADS
   /* Same reasoning as load: serialise with the video thread's
    * use of the ImmediateContext so Release does not free a
    * resource while the context still has pending commands
    * referencing it. */
   if (threaded)
   {
      d3d11_texture_cmd_t cmd;
      cmd.d3d11       = (d3d11_video_t*)data;
      cmd.image       = NULL;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      cmd.handle      = handle;
      video_thread_texture_handle(&cmd, d3d11_texture_unload_wrap);
      return;
   }
#endif

   d3d11_gfx_unload_texture_internal((d3d11_video_t*)data, handle);
}

/* --- the threaded wrapper's hardware ring ------------------------------ */

/* The core's own context: deferred, so it records on the core's thread
 * and the immediate context - the video thread's - stays that thread's. */
static bool d3d11_hw_ring_context_new(void *data, void **ctx)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   D3D11DeviceContext deferred = NULL;
   D3D11DeviceContext proxy;
   if (!d3d11 || !d3d11->device || !ctx)
      return false;
   if (FAILED(d3d11->device->lpVtbl->CreateDeferredContext(d3d11->device, 0, &deferred)))
      return false;
   /* The core gets a proxy in front of the deferred context; the proxy
    * rewrites the one map a deferred context rejects and the cores do
    * not know to avoid. See d3d11_deferred_proxy.c. */
   proxy = d3d11_deferred_proxy_new(deferred);
   Release(deferred); /* the proxy holds its own reference */
   if (!proxy)
      return false;
   *ctx = proxy;
   return true;
}

static void d3d11_hw_ring_context_free(void *data, void *ctx)
{
   (void)data;
   Release((D3D11DeviceContext)ctx);
}

/* Main thread. Closes the core's recording into a command list and
 * takes the texture it left at PS slot 0 - the contract the driver's
 * own frame path reads from the immediate context - both into the
 * slot. The texture is referenced; the core is free to rebind. */
static bool d3d11_hw_ring_capture(void *data, unsigned slot,
      const void *source, unsigned format)
{
   d3d11_video_t *d3d11        = (d3d11_video_t*)data;
   /* The proxy is what the core holds; its bookkeeping must see the
    * FinishCommandList, so the calls go through it. */
   D3D11DeviceContext deferred = (D3D11DeviceContext)source;
   D3D11ShaderResourceView view = NULL;
   D3D11Texture2D texture       = NULL;
   ID3D11CommandList *list      = NULL;
   D3D11_SHADER_RESOURCE_VIEW_DESC desc;

   if (!d3d11 || !source || slot >= 3)
      return false;


   deferred->lpVtbl->PSGetShaderResources(deferred, 0, 1, &view);
   if (view)
   {
      view->lpVtbl->GetDesc(view, &desc);
      view->lpVtbl->GetResource(view, (D3D11Resource*)&texture);
      Release(view);
   }
   if (FAILED(deferred->lpVtbl->FinishCommandList(deferred,
               D3D11_HW_RING_KEEP_CONTEXT_STATE, &list)))
   {
      Release(texture);
      return false;
   }

   Release(d3d11->hw_ring.slot[slot].list);
   Release(d3d11->hw_ring.slot[slot].texture);
   d3d11->hw_ring.slot[slot].list    = list;
   d3d11->hw_ring.slot[slot].texture = texture;
   d3d11->hw_ring.slot[slot].format  = texture ? desc.Format : DXGI_FORMAT_UNKNOWN;
   return true;
}

/* Video thread: replays the slot's list on the immediate context, ahead
 * of the frame that reads the slot's texture. */
static bool d3d11_hw_ring_present_slot(void *data, unsigned slot)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11 || slot >= 3)
      return false;
   if (d3d11->hw_ring.slot[slot].list)
   {
      d3d11->context->lpVtbl->ExecuteCommandList(d3d11->context,
            d3d11->hw_ring.slot[slot].list, TRUE);
      Release(d3d11->hw_ring.slot[slot].list);
      d3d11->hw_ring.slot[slot].list = NULL;
   }
   if (d3d11->hw_v2.active)
   {
      /* Version 2: the reference is taken here, under the lock the
       * capture replaces the slot's texture under, and becomes the
       * frame's. One left over from a frame that never came is dropped. */
      d3d11_turns_enter(&d3d11->hw_v2.lock);
      Release(d3d11->hw_ring.present);
      d3d11->hw_ring.present        = d3d11->hw_ring.slot[slot].texture;
      d3d11->hw_ring.present_format = d3d11->hw_ring.slot[slot].format;
      if (d3d11->hw_ring.present)
         d3d11->hw_ring.present->lpVtbl->AddRef(d3d11->hw_ring.present);
      d3d11_turns_leave(&d3d11->hw_v2.lock);
      return d3d11->hw_ring.present != NULL;
   }
   d3d11->hw_ring.present        = d3d11->hw_ring.slot[slot].texture;
   d3d11->hw_ring.present_format = d3d11->hw_ring.slot[slot].format;
   return d3d11->hw_ring.present != NULL;
}

/* No GPU fence is needed: every use of the core's texture is ordered by
 * the immediate context, which is the only place anything executes.
 * What the ring waits for is the video thread having replayed a slot,
 * which the ring's own hand-over already says: the fences are
 * hw_fence_issued_*. */
/* Video thread, version 3: the frame reads the core's own texture. The
 * wrapper holds a reference to it for as long as the slot does; this
 * takes the frame's own, under the lock, as present_slot does for
 * version 2's copies. Nothing was copied on the core's thread. */
static bool d3d11_hw_ring_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   d3d11_video_t *d3d11   = (d3d11_video_t*)data;
   D3D11Texture2D texture = (D3D11Texture2D)image;
   D3D11_TEXTURE2D_DESC desc;
   (void)semaphores; (void)num_semaphores; (void)src_queue_family;
   (void)cmd; (void)num_cmd;
   if (!d3d11 || !texture || !d3d11->hw_v2.active)
      return false;
   texture->lpVtbl->GetDesc(texture, &desc);
   d3d11_turns_enter(&d3d11->hw_v2.lock);
   Release(d3d11->hw_ring.present);
   texture->lpVtbl->AddRef(texture);
   d3d11->hw_ring.present        = texture;
   d3d11->hw_ring.present_format = desc.Format;
   d3d11->hw_direct.eligible     = true;
   d3d11_turns_leave(&d3d11->hw_v2.lock);
   return true;
}

static void d3d11_hw_ring_free(d3d11_video_t *d3d11)
{
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      Release(d3d11->hw_ring.slot[i].list);
      Release(d3d11->hw_ring.slot[i].texture);
      d3d11->hw_ring.slot[i].list    = NULL;
      d3d11->hw_ring.slot[i].texture = NULL;
   }
   if (d3d11->hw_v2.active)
      Release(d3d11->hw_ring.present);
   d3d11->hw_ring.present = NULL;

   d3d11_hw_direct_free(d3d11);

   /* Version 2's state goes with the rest of the hardware handoff. */
   Release(d3d11->hw_v2.texture);
   d3d11->hw_v2.texture = NULL;
   d3d11->hw_v2.active  = false;
   if (d3d11->hw_v2.lock_ready)
   {
      d3d11_turns_deinit(&d3d11->hw_v2.lock);
      d3d11->hw_v2.lock_ready = false;
   }
}

static bool d3d11_get_hw_render_interface(
      void* data, const struct retro_hw_render_interface** iface)
{
   d3d11_video_t* d3d11 = (d3d11_video_t*)data;
   *iface               = (const struct retro_hw_render_interface*)
      &d3d11->hw_iface;
   return ((d3d11->flags & D3D11_ST_FLAG_HW_IFACE_ENABLE) > 0);
}

/* --- GPU-native BCn compressed-texture upload (PoC) --- */
static DXGI_FORMAT d3d11_dxgi_from_gpu_format(enum texture_gpu_format fmt)
{
   switch (fmt)
   {
      case TEXTURE_GPU_FORMAT_BC1: return DXGI_FORMAT_BC1_UNORM;
      case TEXTURE_GPU_FORMAT_BC2: return DXGI_FORMAT_BC2_UNORM;
      case TEXTURE_GPU_FORMAT_BC3: return DXGI_FORMAT_BC3_UNORM;
      case TEXTURE_GPU_FORMAT_BC4: return DXGI_FORMAT_BC4_UNORM;
      case TEXTURE_GPU_FORMAT_BC5: return DXGI_FORMAT_BC5_UNORM;
      case TEXTURE_GPU_FORMAT_BC7: return DXGI_FORMAT_BC7_UNORM;
      default:                     break;
   }
   return DXGI_FORMAT_UNKNOWN;
}

static bool d3d11_gfx_supports_texture_format(void* data,
      enum texture_gpu_format fmt)
{
   UINT        support = 0;
   d3d11_video_t* v = (d3d11_video_t*)data;
   DXGI_FORMAT dxgi    = d3d11_dxgi_from_gpu_format(fmt);
   /* R10G10B10A2_UNORM is what load and update make of a pix10 image,
    * and every feature level samples it. */
   if (fmt == TEXTURE_GPU_FORMAT_RGB10A2)
      return v && v->device;
   /* R16G16B16A16_FLOAT is sampled and filtered at every feature
    * level; load and update copy its rows as they are. */
   if (fmt == TEXTURE_GPU_FORMAT_RGBA16F)
      return v && v->device;
   /* A compute shader's typed store to R8G8B8A8 is feature level 11 */
   if (fmt == TEXTURE_GPU_FORMAT_YUV420
         || fmt == TEXTURE_GPU_FORMAT_YUV420_STRIDED)
      return v && v->device
         && !retro_atomic_load_acquire_int(&v->planar_failed)
         && v->supportedFeatureLevel >= D3D_FEATURE_LEVEL_11_0;
#ifdef HAVE_DXGI_HDR
   /* PSMainLinearHDR shows such a texture as linear scRGB while the
    * output is HDR; in SDR there is no linear light to show it in. */
   if (fmt == TEXTURE_GPU_FORMAT_SCRGB)
      return v && v->device
         && retro_atomic_load_acquire_int(&v->texture_hdr_enabled);
#endif
   if (!v || !v->device || dxgi == DXGI_FORMAT_UNKNOWN)
      return false;
   if (FAILED(v->device->lpVtbl->CheckFormatSupport(
         v->device, dxgi, &support)))
      return false;
   return (support & D3D11_FORMAT_SUPPORT_TEXTURE2D) != 0;
}

static uintptr_t d3d11_gfx_load_texture_compressed(void* video_data,
      const struct texture_compressed* tc, bool threaded,
      enum texture_filter_type filter_type)
{
   D3D11_SUBRESOURCE_DATA subres[IMAGE_MAX_MIPS];
   d3d11_video_t* v = (d3d11_video_t*)video_data;
   d3d11_texture_t* texture = NULL;
   DXGI_FORMAT dxgi        = DXGI_FORMAT_UNKNOWN;
   unsigned    block_bytes = 16;
   unsigned    i;

   (void)threaded;
   if (!v || !v->device || !tc || tc->num_mips == 0)
      return 0;
   dxgi = d3d11_dxgi_from_gpu_format(tc->format);
   if (dxgi == DXGI_FORMAT_UNKNOWN)
      return 0;
   if (     tc->format == TEXTURE_GPU_FORMAT_BC1
         || tc->format == TEXTURE_GPU_FORMAT_BC4)
      block_bytes = 8;

   if (!(texture = (d3d11_texture_t*)calloc(1, sizeof(*texture))))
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
   texture->desc.Usage            = D3D11_USAGE_IMMUTABLE;
   texture->desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

   if (FAILED(v->device->lpVtbl->CreateTexture2D(
         v->device, &texture->desc, subres, &texture->handle)))
   {
      free(texture);
      return 0;
   }

   {
      D3D11_SHADER_RESOURCE_VIEW_DESC view_desc;
      view_desc.Format                    = dxgi;
      view_desc.ViewDimension             = D3D_SRV_DIMENSION_TEXTURE2D;
      view_desc.Texture2D.MostDetailedMip = 0;
      view_desc.Texture2D.MipLevels       = tc->num_mips;
      v->device->lpVtbl->CreateShaderResourceView(v->device,
            (D3D11Resource)texture->handle, &view_desc, &texture->view);
   }

   texture->media_history.managed = true;
   texture->size_data.x = (float)tc->mips[0].width;
   texture->size_data.y = (float)tc->mips[0].height;
   texture->size_data.z = 1.0f / (float)tc->mips[0].width;
   texture->size_data.w = 1.0f / (float)tc->mips[0].height;
   return (uintptr_t)texture;
}

/* DXGI carries the present interval as the SyncInterval argument of
 * Present, whose largest value is four, so this driver holds a frame
 * for at most four display intervals. */
static unsigned d3d11_get_swap_interval_cap(void *data)
{
   (void)data;
   return 4;
}

/* Restyle the existing window and let check_window report its size.
 * A failed display-mode change falls back to driver reinitialization. */
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
static void d3d11_set_video_mode(void *data, unsigned dims, bool fullscreen)
{
   (void)data;
   if (!win32_window_set_fullscreen_exclusive(dims, fullscreen))
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
}
#endif

/* The frame texture follows each frame's size already; the new format
 * goes into its description and the next frame makes it again, as a
 * new size would, with the history textures after it. */
static bool d3d11_set_frame_format(void *data, bool rgb32,
      unsigned input_scale)
{
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;

   (void)input_scale;
   if (     !d3d11
         || (d3d11->flags & D3D11_ST_FLAG_HW_IFACE_ENABLE)
         || d3d11->format == DXGI_FORMAT_R10G10B10A2_UNORM
         || d3d11->format == DXGI_FORMAT_R16G16B16A16_FLOAT)
      return false;
   d3d11->format = rgb32
      ? DXGI_FORMAT_B8G8R8X8_UNORM : DXGI_FORMAT_B5G6R5_UNORM;
   if (d3d11->chain.history[0].desc.Format != d3d11->format)
   {
      d3d11->chain.history[0].desc.Format = d3d11->format;
      d3d11->chain.history[0].desc.Width  = 0;
      d3d11->flags                       |= D3D11_ST_FLAG_INIT_HISTORY;
   }
   return true;
}

/* On the wrapper's thread: the newest of the frames it has drawn that is
 * there. What it does not take in time is as good as never shown. */
static bool d3d11_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   int slot;
   record_ring_t *ring;
   unsigned not_there   = 0;
   bool ret             = false;
   d3d11_video_t *d3d11 = (d3d11_video_t*)data;
   if (!d3d11 || !d3d11->record.enable || !d3d11->record.streaming)
      return false;
   *bottom_up           = !bgrx;
   ring                 = &d3d11->record.ring;
   ring->shown          = false;
   /* Past the frame, so a hardware core may have the context */
   if (d3d11->hw_v2.active)
      d3d11_turns_enter(&d3d11->hw_v2.lock);
   while ((slot = record_ring_newest(ring, not_there)) >= 0)
   {
      if (d3d11_record_fetch(d3d11, slot, buffer, bgrx, false, &ret))
      {
         record_ring_skip(ring, slot);
         break;
      }
      not_there        |= 1u << slot;
   }
   if (d3d11->hw_v2.active)
      d3d11_turns_leave(&d3d11->hw_v2.lock);
   return ret;
}

/* Only immutable, ordinary menu sprites opt in. Each handle owns a
 * reference to the shared array and a view of one slice, so the usual
 * unload path works in any order. Never expose a partially built set. */
static bool d3d11_load_menu_masks(void *data, const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids)
{
   d3d11_video_t *video = (d3d11_video_t*)data;
   D3D11_TEXTURE2D_DESC desc = {0};
   D3D11_SHADER_RESOURCE_VIEW_DESC view = { DXGI_FORMAT_UNKNOWN };
   D3D11Texture2D array = NULL;
   D3D11ShaderResourceView all = NULL;
   UINT support = 0;
   UINT required = D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE;
   unsigned i, j, size, pixels;
   uint8_t *coverage;
   bool linear = filter == TEXTURE_FILTER_LINEAR || filter == TEXTURE_FILTER_MIPMAP_LINEAR;
   bool mip = filter == TEXTURE_FILTER_MIPMAP_LINEAR || filter == TEXTURE_FILTER_MIPMAP_NEAREST;
   bool ok = false;

   if (!video || !video->device || !video->context || count < 2 || count > 8
         || (!linear && !mip && filter != TEXTURE_FILTER_NEAREST))
      return false;
#ifdef HAVE_DXGI_HDR
   if (video->flags & D3D11_ST_FLAG_HDR_ENABLE)
      return false;
#endif
#ifdef __WINRT__
   mip = false;
#endif
   if (mip)
      required |= D3D11_FORMAT_SUPPORT_MIP_AUTOGEN | D3D11_FORMAT_SUPPORT_RENDER_TARGET;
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
            blob->lpVtbl->GetBufferSize(blob), NULL, &video->sprites.mask_ps);
      Release(blob);
      if (!video->sprites.mask_ps)
         return false;
   }

   if (!(coverage = gfx_menu_mask_pack(images, count)))
      return false;
   size = images[0].width;
   pixels = size * size;
   memset(ids, 0, count * sizeof(*ids));
   desc.Width = desc.Height = size;
   desc.MipLevels        = 1;
   desc.ArraySize        = count;
   desc.Format           = DXGI_FORMAT_R8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
   if (mip)
   {
      for (j = size; j > 1; j >>= 1)
         desc.MipLevels++;
      desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
      desc.MiscFlags  = D3D11_RESOURCE_MISC_GENERATE_MIPS;
   }
   if (FAILED(video->device->lpVtbl->CreateTexture2D(video->device,
               &desc, NULL, &array)))
      goto end;
   if (mip && FAILED(video->device->lpVtbl->CreateShaderResourceView(
               video->device, (D3D11Resource)array, NULL, &all)))
      goto end;
   view.Format                    = desc.Format;
   view.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
   view.Texture2DArray.MipLevels  = desc.MipLevels;
   view.Texture2DArray.ArraySize  = 1;
   for (i = 0; i < count; i++)
   {
      d3d11_texture_t *texture = (d3d11_texture_t*)calloc(1, sizeof(*texture));
      if (!texture)
         goto end;
      ids[i] = (uintptr_t)texture;
      texture->desc    = desc;
      texture->handle  = array;
      array->lpVtbl->AddRef(array);
      texture->sampler = video->samplers[linear ? RARCH_FILTER_LINEAR
            : RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
      view.Texture2DArray.FirstArraySlice = i;
      if (FAILED(video->device->lpVtbl->CreateShaderResourceView(video->device,
                  (D3D11Resource)array, &view, &texture->view)))
         goto end;
   }
   for (i = 0; i < count; i++)
      video->context->lpVtbl->UpdateSubresource(video->context,
            (D3D11Resource)array, i * desc.MipLevels, NULL,
            coverage + i * pixels, size, 0);
   if (all)
      video->context->lpVtbl->GenerateMips(video->context, all);
   ok = true;

end:
   if (!ok)
      for (i = 0; i < count; i++)
         d3d11_gfx_unload_texture_internal(video, ids[i]);
   Release(all);
   Release(array);
   free(coverage);
   return ok;
}

static const video_poke_interface_t d3d11_poke_interface = {
   d3d11_get_flags,
   d3d11_gfx_load_texture,
   d3d11_gfx_unload_texture,
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   d3d11_set_video_mode,
#else
   NULL, /* set_video_mode */
#endif
#ifdef __WINRT__
   /* UWP does not expose this information easily */
   NULL, /* get_refresh_rate */
#else
   NULL, /* refresh_rate - handled by display server */
#endif
   d3d11_set_filtering,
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
   d3d11_gfx_set_aspect_ratio,
   d3d11_gfx_apply_state_changes,
   d3d11_set_menu_texture_frame,
   d3d11_set_menu_texture_enable,
   d3d11_gfx_set_osd_msg,
   win32_show_cursor,
   NULL, /* grab_mouse_toggle */
   d3d11_gfx_get_current_shader,
   d3d11_get_current_software_framebuffer,
   d3d11_get_hw_render_interface,
#ifdef HAVE_DXGI_HDR
   d3d11_set_hdr_menu_nits,
   d3d11_set_hdr_paper_white_nits,
   d3d11_set_hdr_expand_gamut,
   d3d11_set_hdr_scanlines,
   d3d11_set_hdr_subpixel_layout,
#else
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* d3d11_set_hdr_subpixel_layout */
#endif
   d3d11_gfx_supports_texture_format,
   d3d11_gfx_load_texture_compressed,
   d3d11_present_last,
   d3d11_get_last_present_time,
   d3d11_hw_ring_install, /* version 3 frames: the core's own texture */
   hw_fence_issued_new,
   hw_fence_issued_free,
   hw_fence_issued_signal,
   hw_fence_issued_wait,
   d3d11_hw_ring_capture,
   d3d11_hw_ring_present_slot,
   d3d11_hw_ring_context_new,
   d3d11_hw_ring_context_free,
   NULL, /* hw_ring_framebuffer */
   d3d11_gfx_update_texture,
   d3d11_get_swap_interval_cap,
   d3d11_gfx_texture_lend,
   d3d11_gfx_texture_lend_ready,
   NULL, /* get_last_present_wait */
   d3d11_set_view_count,
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   d3d11_set_frame_format,
   d3d11_frame_mem_alloc,
   d3d11_frame_mem_ready,
   d3d11_frame_mem_free,
   d3d11_get_device,
#ifdef D3D11_FRAME_IMPORT
   d3d11_import_texture,
#else
   NULL, /* import_texture */
#endif
   NULL, /* get_last_present_sync */
   d3d11_record_read,
#ifdef D3D11_FRAME_IMPORT
   d3d11_import_movie_frame,
#else
   NULL, /* import_movie_frame */
#endif
   NULL, /* get_menu_framebuffer */
   NULL, /* menu_mem_alloc */
   0, /* menu_mem_pitch_align */
   true, /* texture_lend_per_write */
   d3d11_driver_pacing_set,
   d3d11_driver_pacing_wait,
   d3d11_driver_pacing_mark,
   NULL, /* prepare_import_texture */
   d3d11_frame_mem_map,
   d3d11_present_immediate,
   NULL, /* hw_context_destroyed */
   NULL, /* get_last_present_frame */
   d3d11_gfx_read_viewport_begin,
   d3d11_load_menu_masks,
   NULL, /* record_acquire */
   d3d11_grow_view_count,
   true  /* shader_off_posts */
};

static void d3d11_gfx_get_poke_interface(void* data,
      const video_poke_interface_t** iface)
{
   *iface = &d3d11_poke_interface;
}

#if defined(HAVE_GFX_WIDGETS)
static bool d3d11_gfx_widgets_enabled(void *data) { return true; }
#endif

static font_renderer_t d3d11_font = {
   d3d11_font_init,
   d3d11_font_free,
   d3d11_font_render_msg,
   "d3d11",
   d3d11_font_get_glyph,
   d3d11_font_bind_block,
   d3d11_font_flush_block,
   d3d11_font_get_message_width,
   d3d11_font_get_line_metrics
};


video_driver_t video_d3d11 = {
   d3d11_gfx_init,
   d3d11_gfx_frame,
   d3d11_gfx_set_nonblock_state,
   d3d11_gfx_alive,
   win32_has_focus,
   d3d11_gfx_suppress_screensaver,
   d3d11_gfx_has_windowed,
   d3d11_gfx_set_shader,
   d3d11_gfx_free,
   "d3d11",
   NULL, /* set_viewport */
   d3d11_gfx_set_rotation,
   d3d11_gfx_viewport_info,
   d3d11_gfx_read_viewport,
#ifdef HAVE_OVERLAY
   d3d11_get_overlay_interface,
#endif
   d3d11_gfx_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   d3d11_shader_load_begin,
   d3d11_shader_load_step,
#if defined(HAVE_GFX_WIDGETS)
   d3d11_gfx_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
#ifdef HAVE_DXGI_HDR
   d3d11_gfx_read_viewport_hdr,
#else
   NULL, /* read_viewport_hdr */
#endif
   &d3d11_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   d3d11_gfx_read_viewport_bgrx,
   true, /* max_geometry_in_place */
   true, /* views_images */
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

#ifdef HAVE_SLANG
#include "../common/hdr_viewer_colour.h"

#ifdef HAVE_DXGI_HDR
/* Whether each pass that reads the frame has its viewer's stages; one
 * that does not draws with its own */
static bool d3d11_viewer_built(const d3d11_chain_t *c)
{
   unsigned i;
   for (i = 0; i < c->shader_preset->passes; i++)
      if (!c->pass[i].viewer_shader.ps && c->pass[i].semantics.reads_frame)
         return false;
   return true;
}

/* Whether HDR pictures are drawn with the preset: not while a load builds
 * the variants of its passes that do, nor if one can't be had */
static bool d3d11_viewer_ready(d3d11_video_t *d3d11)
{
#ifdef HAVE_RSLC
   shader_load_deferred_t *d;
   d3d11->viewer_used = true;
   if (d3d11_viewer_built(&d3d11->chain))
      return true;
   if (d3d11->viewer_tried)
      return false;
   d3d11->viewer_wanted = true;
   if (video_driver_views_load_want())
      return false;
   if ((d = (shader_load_deferred_t*)calloc(1, sizeof(*d))))
   {
      d->type  = RARCH_SHADER_SLANG;
      d->views = true;
      d->state = SHADER_LOAD_COMPILING;
      if (d3d11_shader_load_begin(d3d11, d))
      {
         ((d3d11_deferred_state_t*)d->driver_data)->viewer_now = true;
         while (d3d11_shader_load_step(d3d11, d)) { }
      }
      free(d);
   }
   d3d11->viewer_tried = true;
   return d3d11_viewer_built(&d3d11->chain);
#else
   /* nothing else converts them */
   (void)d3d11;
   return false;
#endif
}
#endif

static bool gfx_display_d3d11_media_shader_draw(void *data, uintptr_t image,
      unsigned source_dims, unsigned video_dims, unsigned pos, unsigned dims)
{
   d3d11_video_t *video = (d3d11_video_t*)data;
   d3d11_texture_t *texture = (d3d11_texture_t*)image;
   d3d11_chain_t *chain;
   D3D11DeviceContext ctx;
   D3D11RenderTargetView target = NULL;
   D3D11DepthStencilView depth = NULL;
   D3D11_VIEWPORT viewport;
   D3D11_RECT scissor;
   UINT nvp = 1, nsc = 1;
   struct retro_video_view view;
   struct d3d11_views_draw draw;
   video_views_rect_t rect;
   unsigned pass_index;
   if (!video || !texture || !video->media_shader_info
         || !video->media_shader_info->shader_active
         || !video->chain.shader_preset) return false;
#ifdef HAVE_DXGI_HDR
   if ((video->flags & D3D11_ST_FLAG_HDR_ENABLE)
         && texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
         && !d3d11_viewer_ready(video)) return false;
#endif
   if (!video->media_shader_chain && !video->media_shader_attempted)
   {
      video->media_shader_attempted = true;
      video->media_shader_chain = d3d11_chain_clone(video, &video->chain, true);
   }
   if (!(chain = video->media_shader_chain)) return false;
   if (!video->views.tried) d3d11_views_init(video);
   if (video->views.failed) return false;
   ctx = video->context;
   ctx->lpVtbl->OMGetRenderTargets(ctx, 1, &target, &depth);
   ctx->lpVtbl->RSGetViewports(ctx, &nvp, &viewport);
   ctx->lpVtbl->RSGetScissorRects(ctx, &nsc, &scissor);
   memset(&view, 0, sizeof(view));
   view.width = VIDEO_SCALE_W(source_dims);
   view.height = VIDEO_SCALE_H(source_dims);
   d3d11_views_bind(video);
   gfx_media_history_begin(&texture->media_history, (uintptr_t)chain,
         chain->media_source == image, chain->history_made
            && chain->history[0].handle && chain->history[0].view
            && chain->rt_frame_dims == source_dims);
   chain->media_source = image;
   chain->media_history = &texture->media_history;
   chain->media_owner = texture;
   chain->history[0].size_data = texture->size_data;
   d3d11_views_chain_frame(video, chain, &view, dims, texture->view,
         source_dims, chain->shader_preset->history_size == 0, true, NULL, 0);
   chain->media_history = NULL;
   chain->media_owner = NULL;
   d3d11_chain_frame(video, chain, video->media_shader_info,
         video->media_shader_frame, true);
   chain->mvp_last_pass = video->ubo_values.mvp;
   for (pass_index = 0; pass_index < chain->shader_preset->passes; pass_index++)
   {
      chain->pass[pass_index].rotation = 0;
      chain->pass[pass_index].frame_direction = 1;
      chain->pass[pass_index].source_hdr = 0;
      chain->pass[pass_index].passthrough = 0;
#ifdef HAVE_DXGI_HDR
      chain->pass[pass_index].hdr_mode = 0;
      chain->pass[pass_index].enable_hdr = 0.0f;
      chain->pass[pass_index].hdr10 = 0.0f;
      chain->pass[pass_index].inverse_tonemap = 0.0f;
      hdr_viewer_colour_rows(chain->pass[pass_index].viewer_colour_rows,
            (video->flags & D3D11_ST_FLAG_HDR_ENABLE)
               && texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT,
            video->hdr.menu_nits, video->hdr.ubo_values.expand_gamut);
#endif
      chain->pass[pass_index].core_aspect = (float)view.width / view.height;
      chain->pass[pass_index].core_aspect_rot = chain->pass[pass_index].core_aspect;
   }
   chain->final = d3d11_chain_render(video, chain, chain->frame_view, NULL);
   memset(&draw, 0, sizeof(draw));
   draw.video_info = video->media_shader_info;
   draw.target = target;
   draw.src_dims = source_dims;
   rect.pos = VIDEO_POS_PACK(VIDEO_POS_X(pos), (int)VIDEO_SCALE_H(video_dims)
         - VIDEO_POS_Y(pos) - (int)VIDEO_SCALE_H(dims));
   rect.dims = dims;
   ctx->lpVtbl->OMSetBlendState(ctx, video->blend_disable, NULL, D3D11_DEFAULT_SAMPLE_MASK);
   ctx->lpVtbl->RSSetState(ctx, video->scissor_enabled);
   d3d11_views_draw_pass(video, &draw, chain, &rect, &rect);
   ctx->lpVtbl->OMSetRenderTargets(ctx, 1, &target, depth);
   d3d11_sprites_begin(video);
   ctx->lpVtbl->RSSetViewports(ctx, nvp, &viewport);
   ctx->lpVtbl->RSSetScissorRects(ctx, nsc, &scissor);
   Release(target);
   Release(depth);
   return true;
}
#endif

static enum video_texture_update gfx_display_d3d11_music_upload(void *data,
      uintptr_t handle, unsigned row, const void *pixels)
{
   d3d11_video_t *video = (d3d11_video_t*)data;
   d3d11_texture_t *texture = (d3d11_texture_t*)handle;
   D3D11_BOX box;
   if (!video || !texture || !pixels || !video->music_shader.vs
         || texture->desc.Width != 484 || texture->desc.Height != 256 || row >= 256
         || (texture->desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM
            && texture->desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) return VIDEO_TEXTURE_UPDATE_REFUSED;
   memset(&box, 0, sizeof(box));
   box.top = row; box.right = 484; box.bottom = row + 1; box.back = 1;
   video->context->lpVtbl->UpdateSubresource(video->context,
         (D3D11Resource)texture->handle, 0, &box, pixels, 484 * 4, 0);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

gfx_display_ctx_driver_t gfx_display_ctx_d3d11 = {
   gfx_display_d3d11_draw,
   gfx_display_d3d11_draw_pipeline,
   gfx_display_d3d11_blend_begin,
   gfx_display_d3d11_blend_end,
   NULL,                                     /* get_default_mvp */
   NULL,                                     /* get_default_vertices */
   NULL,                                     /* get_default_tex_coords */
   &d3d11_font,
   GFX_VIDEO_DRIVER_DIRECT3D11,
   "d3d11",
   true,
   true,
   gfx_display_d3d11_scissor_begin,
   gfx_display_d3d11_scissor_end,
   gfx_display_d3d11_mesh_draw,
   gfx_display_d3d11_bloom_begin,
   gfx_display_d3d11_bloom_end,
   NULL,                                     /* bloom_composite */
   gfx_display_d3d11_effect_install,
#ifdef HAVE_SLANG
   gfx_display_d3d11_media_shader_draw,
#else
   NULL,
#endif
   gfx_display_d3d11_blur_rect,
   gfx_display_d3d11_music_upload,
};
