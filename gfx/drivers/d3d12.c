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

/* Direct3D 12 driver.
 *
 * Minimum version : Direct3D 12.0 (2015)
 * Minimum OS      : Windows 7, Windows 8
 * Recommended OS  : Windows 10
 */

#define CINTERFACE
#define WIN32_LEAN_AND_MEAN

#include <string.h>
#include <math.h>
#include <malloc.h>

#include <retro_inline.h>
#include "../common/video_mvp.h"
#include "../common/video_views_mvp.h"
#include <retro_common_api.h>
#include <retro_timers.h>

#include <boolean.h>
#include <retro_math.h>
#include "../common/menu_ribbon_shader.h"
#include "../common/media_history.h"
#include "../common/media_history_ring.h"

#include <string/stdstring.h>
#include <file/file_path.h>
#include <encodings/utf.h>
#include "../gpu_names.h"
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <formats/image_yuv_blit.h>
#include "../common/video_import_color.h"

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
#include <dynamic/dylib.h>
#endif

#include <dxgi.h>

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif
#ifdef HAVE_GFX_WIDGETS
#include "../gfx_widgets.h"
#endif

#include "../../verbosity.h"
#include "../../configuration.h"
#include "../../record/drivers/record_nvenc.h"
#ifdef HAVE_PYROWAVE
#include "../../record/drivers/record_pyrowave.h"
#include "../../record/record_pyrowave_player_d3d12.h"
#include "../../record/record_pyrowave_receiver.h"
#endif
#include "../../retroarch.h"
#include "../common/menu_bloom.h"
#include "../font_driver.h"
#include "../gfx_instrument.h"
#include "../gfx_menu_mask.h"
#include "../video_frame_held.h"
#include "../common/record_ring.h"
#include "../../record/record_driver.h"
#include <retro_atomic.h>
#if defined(HAVE_THREADS) && defined(RETRO_ATOMIC_LOCK_FREE)
#define D3D12_RECORD_LEND
#endif
#include "../common/win32_common.h"
#include "../../performance_counters.h"
#include "../../menu/menu_driver.h"
#include "../video_shader_parse.h"
#ifdef HAVE_REWIND
#include "../../state_manager.h"
#endif
#include "../../input/input_driver.h"

#include "../common/d3d_common.h"
#include "../common/dxgi_common.h"
#ifdef HAVE_TEMPORAL_UPSCALER
#include "../common/d3d12_upscaler.h"
#include "../video_upscaler.h"
#endif
#include <libretro.h>
#include <libretro_d3d12.h>
#include "../common/d3d12_hw_interface.h"
#include "../common/d3d12_upload_heap.h"
#include "../common/d3dcompiler_common.h"
#include "../common/d3d_pass_code.h"
#include "../common/d3d_builtin.h"
#include <queues/task_queue.h>
/* slang_process.h is self-contained - it only defines types and
 * constants used by pass state.  The actual slang_process() call
 * sites remain guarded with HAVE_SLANG and a compiler that prints
 * text: SPIRV-Cross or rslc. */
#include "../drivers_shader/slang_process.h"
#include "../drivers_shader/slang_rect.h"
#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif

#ifdef __WINRT__
#include "../../os/uwp/uwp_func.h"
#include <compat/strl.h>
#endif

/* Frames rh264's D3D11 video backend decodes, opened through their
 * shared NT handles and fences (import_texture) */
#if (defined(HAVE_RMP4) || defined(HAVE_RWEBM)) && !defined(__WINRT__)
#define D3D12_FRAME_IMPORT
#include "../common/d3d11_video_decode.h"
#define D3D12_IMPORT_TEXTURES 8
#define D3D12_IMPORT_FENCES   8
#define D3D12_IMPORT_LISTS    4
#endif

#define D3D12_MAX_GPU_COUNT 16

#define D3D12_RESOURCE_TRANSITION(cmd, resource, state_before, state_after) \
{ \
   D3D12_RESOURCE_BARRIER _barrier; \
   _barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; \
   _barrier.Flags                  = D3D12_RESOURCE_BARRIER_FLAG_NONE; \
   _barrier.Transition.pResource   = resource; \
   _barrier.Transition.StateBefore = state_before; \
   _barrier.Transition.StateAfter  = state_after; \
   _barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; \
   cmd->lpVtbl->ResourceBarrier(cmd, 1, &_barrier); \
}

enum d3d12_video_flags
{
   D3D12_ST_FLAG_RESIZE_CHAIN          = (1 << 0),
   D3D12_ST_FLAG_KEEP_ASPECT           = (1 << 1),
   D3D12_ST_FLAG_RESIZE_VIEWPORT       = (1 << 2),
   D3D12_ST_FLAG_RESIZE_RTS            = (1 << 3),
   D3D12_ST_FLAG_INIT_HISTORY          = (1 << 4),
   D3D12_ST_FLAG_OVERLAYS_ENABLE       = (1 << 5),
   D3D12_ST_FLAG_OVERLAYS_FULLSCREEN   = (1 << 6),
   D3D12_ST_FLAG_SPRITES_ENABLE        = (1 << 7),
   D3D12_ST_FLAG_MENU_ENABLE           = (1 << 8),
   D3D12_ST_FLAG_MENU_FULLSCREEN       = (1 << 9),
   D3D12_ST_FLAG_HDR_SUPPORT           = (1 << 10),
   D3D12_ST_FLAG_HDR_ENABLE            = (1 << 11),
   D3D12_ST_FLAG_VSYNC                 = (1 << 12),
   D3D12_ST_FLAG_WAITABLE_SWAPCHAINS   = (1 << 13),
   D3D12_ST_FLAG_HW_IFACE_ENABLE       = (1 << 14),
   D3D12_ST_FLAG_FRAME_DUPE_LOCK       = (1 << 15),
   D3D12_ST_FLAG_DEVICE_REMOVED        = (1 << 16),
   /* The core's frames are already PQ-encoded Rec.2020 at absolute
    * luminance (RETRO_PIXEL_FORMAT_HDR10_2101010), so the HDR composition
    * must pass them through rather than encode them a second time. */
   D3D12_ST_FLAG_SOURCE_HDR10          = (1 << 17),
   D3D12_ST_FLAG_SOURCE_FP16           = (1 << 18),
   /* The swap chain's output flips a fullscreen window straight to
    * the scanout (dxgi_chain_flips_fullscreen), once asked: again
    * after each resize of the chain. */
   D3D12_ST_FLAG_FLIPS_FULLSCREEN      = (1 << 19),
   D3D12_ST_FLAG_FLIPS_ASKED           = (1 << 20)
};

#ifdef HAVE_DXGI_HDR
/* d3d12_views_content(): what the views draw under HDR output */
enum d3d12_views_content
{
   D3D12_VIEWS_CONTENT_SDR = 0,
   D3D12_VIEWS_CONTENT_PQ,
   D3D12_VIEWS_CONTENT_LINEAR
};
#endif

typedef enum
{
   ROOT_ID_TEXTURE_T = 0,
   ROOT_ID_SAMPLER_T,
   ROOT_ID_UBO,
   ROOT_ID_PC,
   ROOT_ID_MAX
} root_signature_parameter_index_t;

typedef enum
{
   CS_ROOT_ID_TEXTURE_T = 0,
   CS_ROOT_ID_UAV_T,
   CS_ROOT_ID_CONSTANTS,
   CS_ROOT_ID_MAX
} compute_root_index_t;

typedef const ID3D12PipelineState* D3D12PipelineStateRef;

/* auto-generated */

typedef ID3D12Object*                             D3D12Object;
typedef ID3D12DeviceChild*                        D3D12DeviceChild;
typedef ID3D12RootSignature*                      D3D12RootSignature;
typedef ID3D12RootSignatureDeserializer*          D3D12RootSignatureDeserializer;
typedef ID3D12VersionedRootSignatureDeserializer* D3D12VersionedRootSignatureDeserializer;
typedef ID3D12Pageable*                           D3D12Pageable;
typedef ID3D12Heap*                               D3D12Heap;
typedef ID3D12Resource*                           D3D12Resource;
typedef ID3D12CommandAllocator*                   D3D12CommandAllocator;
typedef ID3D12Fence*                              D3D12Fence;
typedef ID3D12PipelineState*                      D3D12PipelineState;
typedef ID3D12DescriptorHeap*                     D3D12DescriptorHeap;
typedef ID3D12QueryHeap*                          D3D12QueryHeap;
typedef ID3D12CommandSignature*                   D3D12CommandSignature;
typedef ID3D12CommandList*                        D3D12CommandList;
typedef ID3D12GraphicsCommandList*                D3D12GraphicsCommandList;
typedef ID3D12CommandQueue*                       D3D12CommandQueue;
typedef ID3D12Device*                             D3D12Device;
typedef ID3D12PipelineLibrary*                    D3D12PipelineLibrary;
#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
typedef ID3D12Debug*                              D3D12Debug;
typedef ID3D12DebugDevice*                        D3D12DebugDevice;
typedef ID3D12DebugCommandQueue*                  D3D12DebugCommandQueue;
typedef ID3D12DebugCommandList*                   D3D12DebugCommandList;
#ifdef DEVICE_DEBUG
typedef ID3D12DeviceRemovedExtendedDataSettings*  D3D12DeviceRemovedExtendedDataSettings;
#endif /* DEVICE_DEBUG */
#endif
typedef ID3D12InfoQueue*                          D3D12InfoQueue;

/* Constant slots for plain mesh draws: 256 bytes each, the alignment a
 * constant buffer view needs */
#define D3D12_MESH_CB_SIZE  256
/* Constant slots a frame for the glow and the backdrop blur */
#define D3D12_BLOOM_CB_SLOTS 16
#define D3D12_MESH_CB_SLOTS 256

/* Frames whose command lists the GPU may have in hand together. What a
 * frame's lists read and the CPU writes again the next frame - their
 * allocator, constants, sprites, view constants and shader pass
 * descriptor tables - is kept a slot apiece, and a frame takes the
 * slot after the last one's (d3d12_slot_begin). One frame is in flight
 * unless Driver Pacing releases the frames, whose sleep keeps the
 * queue short in its place: then two. */
#define D3D12_FRAMES 2
/* A constant buffer's slots lie this far apart: root views take
 * 256-byte aligned addresses */
#define D3D12_CB_STRIDE(size) (((UINT)(size) + 255u) & ~255u)

/* Most draws of a view's last pass in a frame */
#define D3D12_CHAIN_DRAWS (VIDEO_VIEWS_MAX_PLACEMENTS / RETRO_VIDEO_VIEWS_MAX)
/* The part of the sprite ring the frame being recorded writes */
#define D3D12_SPRITES_BASE(d3d12) \
   ((int)(d3d12)->queue.slot * (d3d12)->sprites.capacity)
#define D3D12_SPRITES_END(d3d12) \
   (D3D12_SPRITES_BASE(d3d12) + (d3d12)->sprites.capacity)

typedef struct
{
   D3D12DescriptorHeap         handle; /* descriptor pool */
   D3D12_DESCRIPTOR_HEAP_DESC  desc;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu; /* descriptor */
   D3D12_GPU_DESCRIPTOR_HANDLE gpu; /* descriptor */
   UINT                        stride;
   bool*                       map;
   int                         start;
} d3d12_descriptor_heap_t;

#ifndef ALIGN
#ifdef _MSC_VER
#define ALIGN(x) __declspec(align(x))
#else
#define ALIGN(x) __attribute__((aligned(x)))
#endif
#endif


typedef struct d3d12_vertex_t
{
   float position[2];
   float texcoord[2];
   float color[4];
} d3d12_vertex_t;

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
   struct
   {
      float scaling;
      float rotation;
   } params;
   UINT32 colors[4];
} d3d12_sprite_t;


/* What a planar texture's conversion reads: the planes where they were
 * written, in either of the texture's upload buffers, a view of each
 * (@src is the buffer a view is of) and of the texture written, and the
 * constants that say where in it the planes are */
typedef struct d3d12_planar
{
   D3D12Resource               src[2]; /* not held: the texture's */
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_uav;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_src[2];
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_uav;
   UINT                        pitch;
   UINT32                      constants[16];
} d3d12_planar_t;

#ifdef D3D12_FRAME_IMPORT
/* What an imported texture opened of its producer's handles, kept
 * while they name the same objects: the producer and its generation
 * (video_frame_import_t::layout) unchanged. Each texture has its two
 * plane views side by side, rewritten only once the last list that
 * read them has executed. */
typedef struct d3d12_import
{
   void                       *owner;
   unsigned                    gen;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_uav;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_uav;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_planes[D3D12_IMPORT_TEXTURES];
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_planes[D3D12_IMPORT_TEXTURES];
   uint64_t                    tex_handle[D3D12_IMPORT_TEXTURES];
   unsigned                    tex_slice[D3D12_IMPORT_TEXTURES];
   ID3D12Resource             *tex[D3D12_IMPORT_TEXTURES];
   UINT64                      tex_fence[D3D12_IMPORT_TEXTURES];
   uint64_t                    fence_handle[D3D12_IMPORT_FENCES];
   ID3D12Fence                *fence[D3D12_IMPORT_FENCES];
   unsigned                    num_fences;
   D3D12_RESOURCE_STATES        output_state;
} d3d12_import_t;

/* NV12 in, RGBA out: the luma and the interleaved chroma planes as two
 * views, each pixel taking the chroma its 2x2 block shares */
static const char d3d12_nv12_cs_src[] =
"nv12"
;
#endif

/* 8-bit 4:2:0 in, RGBA out: luma above the chroma in one buffer, each
 * pixel taking the chroma its 2x2 block shares, at a step and an
 * offset per channel that serve either layout and order */
static const char d3d12_planar_cs_src[] =
"planar12"
;


typedef struct d3d12_media_version d3d12_media_version_t;
typedef struct d3d12_texture
{
   gfx_media_history_t                media_history;
   d3d12_media_version_t            **media_versions;
   d3d12_media_version_t             *media_version;
   unsigned                           media_version_count;
   bool                               media_borrowable;
   D3D12Heap                          mask_heap;
   bool                               media_storage_only;
   bool                               media_compute;
   D3D12Resource                      handle;
   D3D12Resource                      upload_buffer;
   D3D12_RESOURCE_DESC                desc;
   /* The first view is SRV; the rest are mip UAVs, or one level-zero
    * UAV when media_compute retains a conversion output. */
   D3D12_CPU_DESCRIPTOR_HANDLE        cpu_descriptor[D3D12_MAX_TEXTURE_DIMENSION_2_TO_EXP + 1];
   D3D12_GPU_DESCRIPTOR_HANDLE        gpu_descriptor[D3D12_MAX_TEXTURE_DIMENSION_2_TO_EXP + 1];
   D3D12_GPU_DESCRIPTOR_HANDLE        sampler;
   D3D12_CPU_DESCRIPTOR_HANDLE        rt_view;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout;
   UINT                               num_rows;
   UINT64                             row_size_in_bytes;
   UINT64                             total_bytes;
   d3d12_descriptor_heap_t*           srv_heap;
   float4_t                           size_data;
   /* 0 = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; non-zero
    * overrides the SRV component mapping (see d3d12_init_texture) */
   UINT                               srv_mapping;
   bool                               dirty;
   /* Its mips are plain 2x2 averages, as presets expect, rather than
    * the wider filter weighted by alpha that suits icons */
   bool                               box_mips;
   /* The queue fence value the frame that last copied from the upload
    * buffer signals when it is done (d3d12_upload_texture); 0 when
    * nothing was ever copied. An in-place update writes the buffer
    * only past that value. */
   UINT64                             upload_fence;
   /* Lending (d3d12_texture_lend, on the driver's thread): upload memory a
    * producer writes itself. Slot 0 is upload_buffer, slot 1 a second
    * buffer of the same layout made on its first lend; once lent, each
    * stays mapped and is guarded by the fence of the frame that last
    * copied from it. pending is the buffer the next draw-time copy
    * reads, lent the slots handed out, a bit each. With nothing lent
    * neither is ever set and the texture uploads as it always has. */
   D3D12Resource                      upload_buffer2;
   uint8_t                           *lend_mapped[2];
   UINT64                             lend_fence[2];
   uint8_t                            pending;
   uint8_t                            lent;
   /* A planar texture's conversion (d3d12_planar_load); NULL else */
   d3d12_planar_t                    *planar;
#ifdef D3D12_FRAME_IMPORT
   /* An imported texture's: what it opened of its producer's */
   struct d3d12_import               *import;
#endif
} d3d12_texture_t;

/* A descriptor is immutable for the same lifetime as its GPU resource.
 * Pool ownership and history leases are separate references. */
struct d3d12_media_version
{
   d3d12_texture_t texture;
   unsigned refs;
   UINT64 read_serial;
};


/* The sampler heap: the driver's samplers, the rest the tables presets'
 * passes share (d3d12_sampler_table) */
#define D3D12_SAMPLER_HEAP_SIZE 2048

/* A sampler table passes share: the sampler each binding takes, as
 * d3d12_chain_samplers() keys it, and the passes holding it. Never
 * written again while it is held. */
struct d3d12_sampler_table
{
   D3D12_CPU_DESCRIPTOR_HANDLE table;
   unsigned                    refs;
   uint8_t                     key[SLANG_NUM_BINDINGS];
};

/* A texture is released and freed; anything else is a COM object
 * released once */
struct d3d12_retired
{
   d3d12_texture_t           *texture;
   IUnknown                  *object;
   struct d3d12_filter_chain *chain;
   UINT64                     fence;
   /* An own chain's slot and generation, held till it goes */
   unsigned                   slot;
   int                        gen;
};

typedef struct
{
   float width, height, time, alpha;
} d3d12_effect_params_t;

typedef struct ALIGN(16)
{
   math_matrix_4x4 mvp;
   d3d12_effect_params_t params;
   float ribbon[50][4];
} d3d12_uniform_t;

struct d3d12_pass_desc_cache
{
   /* Own the resource so its COM address cannot be recycled. */
   D3D12Resource srv_resource[SLANG_NUM_BINDINGS];
   DXGI_FORMAT   srv_format[SLANG_NUM_BINDINGS];
   UINT          srv_mip_levels[SLANG_NUM_BINDINGS];
   UINT          srv_mapping[SLANG_NUM_BINDINGS];
};

typedef struct d3d12_pass
{
   D3D12PipelineState              pipe;
   D3D12PipelineState              viewer_pipe;
   /* The last pass's pipe at the blend factor, for a translucent inset */
   D3D12PipelineState              alpha_pipe;
   pass_semantics_t                viewer_semantics;
   float                           viewer_colour_rows[12];
   D3D12Resource                   buffers[SLANG_CBUFFER_MAX];
   D3D12_CONSTANT_BUFFER_VIEW_DESC buffer_view[SLANG_CBUFFER_MAX];
   d3d12_texture_t                 rt;
   d3d12_texture_t                 feedback;
   /* rt is another pass's (d3d12_chain_borrow_target()): 1 + that
    * pass, 0 when rt is the pass's own; rt_view_own, the pass's own
    * render target view slot while it borrows */
   unsigned                        rt_owner;
   D3D12_CPU_DESCRIPTOR_HANDLE     rt_view_own;
   D3D12_VIEWPORT                  viewport;
   D3D12_RECT                      scissorRect;
   pass_semantics_t                semantics;
   uint32_t                        frame_count;
   int32_t                         frame_direction;
   uint32_t                        frame_time_delta;
   float                           original_fps;
   uint32_t                        rotation;
   uint32_t                        total_subframes;
   uint32_t                        current_subframe;
   uint32_t                        swap_count;
   float                           core_aspect;
   float                           core_aspect_rot;
   uint32_t                        source_hdr;
   uint32_t                        passthrough;
#ifdef HAVE_DXGI_HDR
   unsigned                        hdr_mode;
   float                           paper_white_nits;
   float                           peak_nits;
   float                           enable_hdr;
   float                           scanlines;
   unsigned                        subpixel_layout;
   unsigned                        expand_gamut;
   float                           inverse_tonemap;
   float                           hdr10;
#endif /* HAVE_DXGI_HDR */
   /* The texture tables, the first slot's and the second's
    * (D3D12_FRAMES): a frame rewrites its own while the GPU may still
    * read the last frame's. One sampler table serves both: what it
    * holds does not change. A main chain's pass has another that samples
    * nearest what the preset leaves to the smooth setting. */
   D3D12_GPU_DESCRIPTOR_HANDLE     textures;
   D3D12_GPU_DESCRIPTOR_HANDLE     textures_alt;
   D3D12_GPU_DESCRIPTOR_HANDLE     samplers;
   D3D12_GPU_DESCRIPTOR_HANDLE     samplers_nearest;
   /* Descriptor cache: avoids recreating SRVs every
    * frame when the underlying resources have not changed; a cache of
    * the views each texture table holds. */
   struct d3d12_pass_desc_cache desc_cache[D3D12_FRAMES];
} d3d12_pass_t;

/* A preset's chain: its passes, the frames and lookup textures they
 * read, and where in its texture they find the frame. history[0] is the
 * frame the first pass reads. */
typedef struct d3d12_filter_chain
{
   d3d12_pass_t         pass[GFX_MAX_SHADERS];
   struct video_shader *shader_preset;
   /* A screen's own chain: what processing its lent preset made, which
    * the preset does not hold; a clone's template; a template's holders:
    * its slot or load, and its clones; the shared sampler tables a
    * main chain or a template holds (sampler_tables index + 1), two sets
    * of one a pass, the second's passes that set no filter sampled
    * nearest; whether a clone's view samples them nearest */
   slang_lent_t               *lent;
   struct d3d12_filter_chain  *tpl;
   unsigned                    refs;
   uint8_t                     samplers_held[2][GFX_MAX_SHADERS];
   bool                        nearest;
   d3d12_texture_t      history[GFX_MAX_FRAME_HISTORY + 1];
   d3d12_texture_t      luts[GFX_MAX_TEXTURES];
   /* FinalViewportSize */
   float4_t             output_size;
   /* The last pass's MVP: the frame's for a pass drawing into the
    * target, else the identity a render target's pass takes */
   math_matrix_4x4      mvp_last_pass;
   /* Rotation applied to this chain's views, 0..3 CCW */
   uint8_t              rot;
   uint8_t              rt_rot;
   /* Where the frame lies in the texture a preset's passes read it
    * from: slang_rect.h's three vec4s, for the passes slang_process()
    * rewrote to read it there. With no history the passes read
    * hw_direct.current in place of history[0], in the corner of a
    * larger texture when all of them can. */
   struct
   {
      float values[12];
      bool  seen;
   } frame_rect;
   /* A view's chain (d3d12_chain_clone): its passes' render target
    * views, their descriptor tables, the frame and viewport its render
    * targets are sized for, whether its history is, the frame its first
    * pass reads in place of history[0] or NULL, and its last pass's
    * render target this frame, NULL when the last pass draws into each
    * placement. */
   d3d12_descriptor_heap_t     rtv_heap;
   D3D12_CPU_DESCRIPTOR_HANDLE tables;
   unsigned                    num_tables;
   unsigned                    rt_frame_dims;
   unsigned                    rt_vp_dims;
   /* Borrowed only during a media draw; no texture owner is retained. */
   gfx_media_history_t         *media_history;
   d3d12_texture_t             *media_owner;
   bool                        history_borrowed;
   uintptr_t                   media_source;
   gfx_media_history_ring_t     history_ring;
   unsigned                    history_slot;
   bool                        history_shared;
   bool                        history_made;
   D3D12Resource               frame_res;
   d3d12_texture_t            *final;
   /* Its last pass's draws into placements this frame */
   unsigned                    draws;
   /* The frame its passes read sensors for */
   uint64_t                    sensor_frame;
   /* An own chain's clone's passes reading sensors, counted as readers */
   unsigned                    sensor_readers;
   /* A pass draws into another's render target; rt_banded: rolling
    * scanline subframes are on, which keep every target to itself */
   bool                        rt_shared;
   bool                        rt_banded;
   /* The main chain that was, let go behind the fence with its preset
    * and lookup textures (d3d12_shader_preset_let_go) */
   bool                        whole;
} d3d12_filter_chain_t;


#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__) && !defined(_XBOX)
#define D3D12_WINDOWS
#define D3D12_WINDOW_BUFFERS 2

/* d3d12_window_fit(): whether a window's buffers are ready to draw */
enum d3d12_window_fit
{
   D3D12_WINDOW_FIT_FAILED = 0,
   D3D12_WINDOW_FIT_READY,
   /* Its buffers are still in flight: not drawn this frame */
   D3D12_WINDOW_FIT_LATER
};

/* A screen's own window: its swapchain, on the frame queue, made at
 * @dims in @format, the views' own; its buffers and their targets in
 * a heap of its own, whose last is the canvas's, as the main window's,
 * for the views anaglyph and interlaced blend. @drawn: recorded into
 * the frame's list into buffer @index, presented once it executes.
 * @picks: its last, whose chains the frame's settle wants; @picked, the
 * screens they were for. */
struct d3d12_window
{
   video_window_native_t   native;
   video_views_picks_t     picks;
   unsigned                picked;
   d3d12_texture_t         canvas;
   video_views_target_t    canvas_target;
   d3d12_descriptor_heap_t rtv_heap;
   DXGISwapChain           swap_chain;
   D3D12Resource           buffers[D3D12_WINDOW_BUFFERS];
   /* The layout drawn, in the slot it is published in */
   const video_views_layout_t *layout;
   /* Signalled behind the last Present of its buffers: once it is
    * done, neither a list nor a Present holds them */
   UINT64                  fence;
   DXGI_FORMAT             format;
   unsigned                dims;
   unsigned                index;
#ifdef HAVE_DXGI_HDR
   /* An encoded window's views are drawn into hdr_source, in the views'
    * format, and reach its swapchain through hdr_pipe, the HDR pass made
    * for its format (hdr_pipe_format) at its display's brightness */
   d3d12_texture_t         hdr_source;
   video_views_target_t    hdr_source_target;
   D3D12PipelineState      hdr_pipe;
   DXGI_FORMAT             hdr_pipe_format;
   DXGI_COLOR_SPACE_TYPE   color_space;
   /* Its display's peak as Windows reports it, 0 for none */
   float                   hdr_peak_nits;
   /* The video_hdr_outcome_table() word published for it */
   unsigned                hdr_outcome;
   /* Its swapchain's mode: 0 SDR, 1 HDR10, 2 scRGB */
   uint8_t                 hdr_made;
   uint8_t                 hdr_flags;    /* D3D12_WINDOW_HDR_* */
#endif
   bool                    drawn;
};

#ifdef HAVE_DXGI_HDR
enum d3d12_window_hdr_flags
{
   /* Its display is in HDR */
   D3D12_WINDOW_HDR_OUTPUT  = (1 << 0),
   /* Ask its output again: made, moved, or its settings changed */
   D3D12_WINDOW_HDR_CHECK   = (1 << 1),
   /* Drawn through hdr_pipe: an HDR swapchain, or an SDR one under the
    * main window's HDR output */
   D3D12_WINDOW_HDR_ENCODED = (1 << 2),
   /* hdr_pipe tonemaps HDR content down to SDR */
   D3D12_WINDOW_HDR_TO_SDR  = (1 << 3),
   /* Its colour space and metadata are sent once its buffers are */
   D3D12_WINDOW_HDR_SEND    = (1 << 4),
   /* Its swapchain takes a colour space (IDXGISwapChain3), as asked
    * with its output */
   D3D12_WINDOW_HDR_COLOUR  = (1 << 5)
};
#endif
#endif

typedef struct d3d12_frame_srv
{
   D3D12Resource               resource;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
} d3d12_frame_srv_t;

struct d3d12_effect
{
   D3DBlob vs;
   D3DBlob ps;
   D3D12PipelineState pipe;
   D3D12PipelineState glow;
   unsigned flags;
   bool tried;
   bool glow_tried;
};

typedef struct
{
   unsigned    cur_mon_id;
#ifdef __WINRT__
   DXGIFactory2 factory;
#else
   DXGIFactory1 factory;
#endif
   DXGIAdapter adapter;
   D3D12Device device;

#ifdef DEVICE_DEBUG
#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
   D3D12DebugDevice debug_device;
   D3D12InfoQueue info_queue;
   D3D12DeviceRemovedExtendedDataSettings device_removed_info;
#endif /* DEBUG */
#endif /* DEVICE_DEBUG */

   struct retro_hw_render_interface_d3d12 hw_iface;
   D3D12Resource hw_render_texture;
   DXGI_FORMAT hw_render_texture_format;
#ifdef HAVE_TEMPORAL_UPSCALER
   d3d12_upscaler_t *ngx;
   d3d12_upscaler_image_t ngx_out;
   unsigned ngx_in_dims;
#endif
   /* The threaded wrapper's hardware ring: a copy of the core's texture
    * per slot, captured on the core's thread with this list and
    * allocator, which are the main thread's own. See the hw_ring pokes
    * in video_poke_interface_t. */
   struct
   {
      D3D12Resource            texture[3];
      DXGI_FORMAT              format[3];
      unsigned                 width[3];
      unsigned                 height[3];
      D3D12CommandAllocator    allocator;
      D3D12GraphicsCommandList cmd;
      D3D12Fence               capture_fence;
      HANDLE                   capture_event;
      UINT64                   capture_value;
   } hw_ring;
   /* libretro_d3d12.h version 2, served by the driver itself (no
    * threaded wrapper in front). The frame is recorded inside
    * video_refresh and read by the GPU after it, so there is a sync
    * index a frame slot (D3D12_FRAMES): with one, the core waited for
    * the last frame to be off the GPU before it could give the GPU the
    * next. `done` is signalled behind each frame that reads a core's
    * texture; slot_value is the signal behind the last to read each
    * index's, which wait_sync_index waits. `index` is the next frame's,
    * `shown` that of the texture on screen, which repeats read again,
    * and `handed` a frame's texture not drawn yet. */
   struct
   {
      D3D12Fence done;
      HANDLE     done_event;
      UINT64     done_value;     /* last value queued for signal    */
      UINT64     slot_value[D3D12_FRAMES];
      unsigned   index;
      unsigned   shown;
      bool       handed;
      bool       frame_took_texture;
   } hw_v2;
   /* Interface version 2, no shader preset: the frame is drawn straight
    * from the core's texture, where the driver used to copy it into
    * filter.history[0] first and draw from that. A version 2 core keeps a
    * texture per sync index and leaves one alone until the frontend is
    * done with it, which is what makes this safe. A descriptor per
    * texture is made once and found again; eight are kept, with the
    * resources they are of, and the one unread longest makes room for
    * another. A core goes through its indices' textures and one or two
    * it draws into meanwhile. `eligible` is
    * set by whoever handed the frame's texture over; `current` is what
    * the frame on screen is drawn from, repeats of it included, until a
    * frame arrives another way. */
   struct
   {
      d3d12_frame_srv_t           cache[8];
      /* queue.fence behind the last frame that read each */
      UINT64                      cache_read[8];
#ifdef HAVE_TEMPORAL_UPSCALER
      d3d12_frame_srv_t           output[D3D12_FRAMES];
      uint64_t                    last_read[D3D12_FRAMES];
#endif
      D3D12Resource               current;
      D3D12_GPU_DESCRIPTOR_HANDLE current_gpu;
      bool                        eligible;
   } hw_direct;
   /* Views, drawn straight from the frame as the stock chain draws it;
    * with a preset the frame is drawn whole. A view's stock chain is
    * the driver itself. The canvas holds both eyes for anaglyph and
    * interlaced, the UI layer the UI drawn once for both eyes, both in
    * the swap chain's format, which the pipes are made for (format).
    * Each draw's constants take a slot of cb, from the first of the
    * frame's part (D3D12_FRAMES): the frame that last drew from it is
    * done with them. src_dims is the texture
    * the frame is in, frame_dims the frame. */
   struct
   {
      video_views_chains_t      chains;
      /* Scaled views for an upscaled frame (&views.scaled), or NULL. */
      const video_views_map_t  *map;
      video_views_map_t         scaled;
      /* Screens' own chains, and each slot's template, which its load
       * built and the views drawn through its file are cloned from */
      video_views_own_t         own;
      d3d12_texture_t           canvas;
      d3d12_texture_t           ui;
      video_views_target_t      canvas_target;
      video_views_target_t      ui_target;
      video_views_ui_dims_t     saved;
      D3D12_VIEWPORT            saved_viewport;
      D3D12_RECT                saved_scissor;
      D3D12PipelineState        rect;
      D3D12PipelineState        rect_alpha;
      D3D12PipelineState        fill;
      D3D12PipelineState        layer;
      D3D12PipelineState        anaglyph;
      D3D12PipelineState        interlaced;
      DXGI_FORMAT               format;
      /* Under HDR output, the back buffer's format this frame, which
       * views draw in before the HDR pass encodes them */
      DXGI_FORMAT               hdr_target_format;
      D3D12Resource             cb;
      uint8_t                  *cb_mapped;
      D3D12_GPU_VIRTUAL_ADDRESS cb_va;
      unsigned                  cb_next;
      unsigned                  src_dims;
      unsigned                  frame_dims;
      /* For get_flags on the main thread: whether views may be drawn,
       * and whether a map is drawn whole: the last frame's, or with
       * none whether one would be. */
      retro_atomic_int_t        allowed;
      retro_atomic_int_t        fallback;
      bool                      failed;
      bool                      active;
      /* Whether the placement draws blend at the blend factor */
      bool                      blended;
      bool                      direct_seen;
      bool                      in_place_seen;
      bool                      written_seen;
   } views;
#ifdef D3D12_WINDOWS
   /* The screens' own windows (video_windows.h), by window id; [0], the
    * main window, stays unused */
   struct
   {
      struct d3d12_window  win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t held;
   } windows;
#endif

   IDXGIAdapter1 *adapters[D3D12_MAX_GPU_COUNT];
   struct gfx_gpu_names *gpu_list;

   struct
   {
      D3D12CommandQueue        handle;
      /* A slot's lists are recorded from its allocator, which is reset
       * when the slot is taken again */
      D3D12CommandAllocator    allocator[D3D12_FRAMES];
      D3D12GraphicsCommandList cmd;
      D3D12Fence               fence;
      HANDLE                   fenceEvent;
      /* A fence wait gave up with the device not lost
       * (d3d12_fence_event_wait): the next gives up after one span */
      bool                     fenceStalled;
      UINT64                   fenceValue;
      /* fenceValue signalled once the frame's command list has
       * executed, before its Present: the latest list's */
      UINT64                   frameSignal;
      /* The last list's signal in each slot */
      UINT64                   slotSignal[D3D12_FRAMES];
      /* The slot being recorded, and how many frames may be in flight */
      unsigned                 slot;
      unsigned                 depth;
   } queue;

   struct
   {
      D3D12RootSignature      cs_rootSignature; /* descriptor layout */
      D3D12RootSignature      sl_rootSignature; /* descriptor layout */
      D3D12RootSignature      rootSignature;    /* descriptor layout */
      d3d12_descriptor_heap_t srv_heap;         /* ShaderResourceView descriptor heap */
      d3d12_descriptor_heap_t rtv_heap;         /* RenderTargetView descriptor heap */
      d3d12_descriptor_heap_t sampler_heap;
      /* The shader passes' second texture tables (D3D12_FRAMES) */
      D3D12_CPU_DESCRIPTOR_HANDLE pass_tables_alt;
   } desc;

   struct
   {
      HANDLE                      frameLatencyWaitableObject;
      /* Turns on it frames took ahead of it (d3d12_latency_wait) */
      int                         latency_owed;
      DXGISwapChain               handle;
      D3D12Resource               renderTargets[2];
      /* Copy of the last presented backbuffer, taken before the present
       * of a frame() that asked for it (retain_output), kept in
       * COPY_SOURCE between uses, and the group that frame put on
       * screen for present_last() to replay. */
      D3D12Resource               retained;
      /* The back buffer size the copy was made at, packed. */
      unsigned                    retained_dims;
      unsigned                    retained_light;
      unsigned                    retained_dark;
#ifdef HAVE_DXGI_HDR
      d3d12_texture_t             back_buffer;
      d3d12_texture_t             ui_buffer;
      DXGI_FORMAT                 current_rt_format;
#endif
      D3D12_CPU_DESCRIPTOR_HANDLE desc_handles[2];
      /* Each buffer's SRV, slots of their own in the SRV heap, which
       * the backdrop blur reads the buffer through */
      D3D12_CPU_DESCRIPTOR_HANDLE srv_cpu[2];
      D3D12_GPU_DESCRIPTOR_HANDLE srv_gpu[2];
      D3D12_VIEWPORT              viewport;
      D3D12_RECT                  scissorRect;
      float                       clearcolor[4];
      int                         frame_index;
      unsigned                    swap_interval;
#ifdef HAVE_DXGI_HDR
      enum dxgi_swapchain_bit_depth bit_depth;
      DXGI_COLOR_SPACE_TYPE       color_space;
      DXGI_FORMAT                 formats[DXGI_SWAPCHAIN_BIT_DEPTH_COUNT];
      DXGI_FORMAT                 hdr_pipe_format;
#endif
   } chain;

   struct
   {
      D3D12Resource                   vbo;
      D3D12_VERTEX_BUFFER_VIEW        vbo_view;
      D3D12_VIEWPORT                  viewport;
      D3D12_RECT                      scissorRect;
      unsigned                        rotation;
      unsigned                        mvp_stale;
   } frame;

   /* GET_CURRENT_SOFTWARE_FRAMEBUFFER's upload buffers, lent to the core
    * in turn: each ask gets the one the last frame pushed was not in, so
    * the cached frame stays where it is while the core draws the next.
    * A buffer is waited for only until the last frame that copied out of
    * it has executed, which the frame between has normally seen to.
    *
    * They live in a CUSTOM heap with CPU page property WRITE_BACK and
    * memory pool L0 (system memory): the CPU side is fully cached, so
    * the core gets fast reads AND fast writes, and the GPU reaches them
    * by the same path a D3D12_HEAP_TYPE_UPLOAD heap uses. Persistently
    * mapped: each mapping is valid for its buffer's lifetime. */
/* Three, so that one is free while the GPU still copies the frame
 * before last out of a second and the cached frame sits in a third */
#define D3D12_SW_FB_SLOTS 3
   struct
   {
      D3D12Resource                       buffer[D3D12_SW_FB_SLOTS];
      void                               *mapped[D3D12_SW_FB_SLOTS];
      /* The fence value behind the last frame that copied from each. */
      UINT64                              fence[D3D12_SW_FB_SLOTS];
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT  layout;
      UINT64                              total_bytes;
      /* The size the buffers were laid out for, packed. */
      unsigned                            dims;
      DXGI_FORMAT                         format;
      /* The buffer the last frame pushed from a loan was in. */
      unsigned                            last;
   } sw_fb;

   /* The threaded wrapper's frame buffers (frame_mem_alloc): mapped
    * WRITE_BACK buffers, as the lent ones are, that a frame is copied
    * out of on the GPU. fence is the value behind the last frame that
    * copied out of one. Frame-recording thread only. */
#define D3D12_FRAME_MEM_MAX 20
   struct
   {
      D3D12Resource                       buffer;
      void                               *mapped;
      UINT64                              size;
      UINT64                              fence;
      bool                                menu;
      bool                                pending;
   } frame_mem[D3D12_FRAME_MEM_MAX];

#ifdef HAVE_DXGI_HDR
   struct
   {
      dxgi_hdr_uniform_t               ubo_values;
      D3D12PipelineState               pso_readback; /* lazy: HDR -> SDR tonemap PSO for read_viewport */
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
      D3D12Resource            vbo;
      D3D12_VERTEX_BUFFER_VIEW vbo_view;
      d3d12_texture_t          texture;

      DXGI_FORMAT             source_format;
      float alpha;
      unsigned upload;
   } menu;

   struct
   {
      D3D12PipelineStateRef    pipe;
      D3D12PipelineState       pipe_blend;
      D3D12PipelineState       pipe_noblend;
      D3D12PipelineState       pipe_font;
      D3D12PipelineState       pipe_plastic;
      D3D12PipelineState       pipe_font_plastic;
#ifdef HAVE_DXGI_HDR      
      D3D12PipelineState       pipe_blend_hdr;
      D3D12PipelineState       pipe_noblend_hdr;
      D3D12PipelineState       pipe_font_hdr;
      D3D12PipelineState       pipe_plastic_hdr;
      D3D12PipelineState       pipe_font_plastic_hdr;
      /* RGBA16F textures (linear scRGB) on the swapchain's HDR format */
      D3D12PipelineState       pipe_linear_hdr;
      D3D12PipelineState       pipe_pq_hdr;
      /* The same pipes for an R16G16B16A16_FLOAT target - the UI layer
       * the menu is drawn into under HDR, and the scRGB swapchain -
       * whatever the swapchain's own format: see d3d12_rt_pipe */
      D3D12PipelineState       pipe_blend_f16;
      D3D12PipelineState       pipe_noblend_f16;
      D3D12PipelineState       pipe_font_f16;
      D3D12PipelineState       pipe_plastic_f16;
      D3D12PipelineState       pipe_font_plastic_f16;
      D3D12PipelineState       pipe_linear_f16;
      D3D12PipelineState       pipe_pq_f16;
      D3D12PipelineState       pipe_stock_blend_f16;
#endif 
      D3D12Resource            vbo;
      D3D12_VERTEX_BUFFER_VIEW vbo_view;
      /* Sampled by a quad drawn with no texture: solid colour */
      d3d12_texture_t          white;
      int                      offset;
      int                      capacity;
   } sprites;

#ifdef HAVE_OVERLAY
   struct
   {
      D3D12Resource            vbo;
      D3D12_VERTEX_BUFFER_VIEW vbo_view;
      /* What the page draws from, one per sprite: into textures[] for
       * a page made by load(), or the overlay pack's own
       * d3d12_texture_t for a page of load_textures. The pack's, not
       * copies of them: dirty, upload_fence and the upload buffer are
       * state of the one texture, and a copy goes stale the first
       * time either side uploads. */
      d3d12_texture_t**        refs;
      d3d12_texture_t*         textures;     /* owned; NULL when borrowed */
      /* The page's sprites as the setters leave them, vbo_capacity of
       * them; copied whole into the frame's slot of the buffer by the
       * draw when that slot is dirty, so a setter is a store and a
       * frame is at most one map. vbo_view is the first slot's. */
      d3d12_sprite_t*          shadow;
      int                      count;
      int                      vbo_capacity; /* sprites the vbo holds */
      /* refs are the overlay pack's (load_textures): drawn from,
       * never released here. */
      bool                     borrowed;
      /* The slots whose copy of the sprites is behind the shadow */
      unsigned                 dirty;
   } overlays;
#endif


   /* The preset's chain, which the frame is drawn through */
   d3d12_filter_chain_t filter;
   d3d12_filter_chain_t *media_shader_chain;
   bool media_shader_attempted;
   /* The HDR pictures' variants of the preset's passes: a load brings them
    * if the last preset drew one, else the first drawn asks for them */
   slang_lent_t *viewer_lent;    /* what the uniforms of some read */
   bool viewer_used;             /* drawn since the preset is on */
   bool viewer_wanted;           /* a load is to build them */
   bool viewer_tried;            /* those that can be had are there */
   d3d12_texture_t *media_shader_texture;
   UINT64 media_submit_serial;
   const video_frame_info_t *media_shader_info;
   uint64_t media_shader_frame;

   D3D12PipelineState              pipes[GFX_MAX_SHADERS];
   D3D12PipelineState              mipmapgen_pipe;
   D3D12PipelineState              boxmip_pipe;
   bool                            boxmip_tried;
   /* Planar textures' conversion; NULL where it did not compile */
   D3D12PipelineState              planar_pipe;
#ifdef D3D12_FRAME_IMPORT
   /* Imported NV12 frames' conversion, and the lists it is recorded
    * in, each free once import_done passes its value. A fence of their
    * own: a signal on the queue fence between a frame's recording and
    * its execution would take the value the frame's resources wait for */
   D3D12PipelineState              nv12_pipe;
   D3D12CommandAllocator           import_alloc[D3D12_IMPORT_LISTS];
   D3D12GraphicsCommandList        import_cmd[D3D12_IMPORT_LISTS];
   UINT64                          import_fence[D3D12_IMPORT_LISTS];
   D3D12Fence                      import_done;
   UINT64                          import_value;
   unsigned                        import_next;
   uintptr_t movie_texture;
   bool movie_pending;
   bool movie_cpu;      /* movie_texture holds frames from memory */
   bool movie_importing;
   unsigned                        import_formats;
   bool                            video_decode;
   bool                            nvdec_decode;
#endif
   math_matrix_4x4                 unit_mvp;
   float                           effect_width, effect_height;
   uint8_t                        *ubo_mapped;
   D3D12Resource                   ubo;
   D3D12_CONSTANT_BUFFER_VIEW_DESC ubo_view;
   /* Last submitted effect parameters, independent of pending resizes. */
   d3d12_effect_params_t           ubo_written;
   unsigned                        ubo_stale;
   DXGI_FORMAT                     format;
   D3D12_GPU_DESCRIPTOR_HANDLE     samplers[RARCH_FILTER_MAX][RARCH_WRAP_MAX];
   bool                            smooth; /* what an unspecified filter is */
   math_matrix_4x4                 mvp, identity;
   struct video_viewport           vp;
   /* gfx_display meshes the effects draw from, by mesh id, in upload
    * buffers of their own. One that gives way is retired until the
    * frame that last drew it has, as the font atlas's are. */
   struct
   {
      D3D12Resource            vbo;
      D3D12_VERTEX_BUFFER_VIEW view;
      D3D12_INDEX_BUFFER_VIEW  ibo_view;
      uint64_t                 last_draw;
      uint32_t                 id;
   } meshes[4];
   /* Plain meshes: their pipeline, and a ring of constant slots in an
    * upload buffer kept mapped, each tagged with the fence value of the
    * frame that last used it */
   D3D12PipelineState              mesh_pipe;
   D3D12PipelineState              music_pipe;
#ifdef HAVE_DXGI_HDR
   D3D12PipelineState              music_pipe_hdr, music_pipe_f16;
#endif
   struct
   {
      d3d12_texture_t tex[2];
      D3D12PipelineState pipes[3][2];
      /* Added onto a small image */
      D3D12PipelineState add;
      menu_bloom_pass_t plan[MENU_BLOOM_PASSES];
      unsigned passes;
      D3D12Resource cb;
      uint8_t *mapped;
      D3D12_GPU_VIRTUAL_ADDRESS cb_va;
      D3D12_CPU_DESCRIPTOR_HANDLE target;
      /* What target names: an image of the driver's, or with none the
       * swap chain's current buffer */
      d3d12_texture_t *target_tex;
      unsigned dims;
      unsigned slot;
      unsigned next;
      bool active;
      bool failed;
   } bloom;
   /* The menu's backdrop blur: the rect halved into tex[MENU_BLUR_COPY]
    * from the target itself where it is an image of the driver's drawn
    * whole, else from copy; blurred between tex[0] and tex[1]. Each
    * rests as a render target. */
   struct
   {
      d3d12_texture_t tex[3];
      d3d12_texture_t copy;
      /* Laid back over the rect by the blend factor, one a target
       * format as bloom.pipes */
      D3D12PipelineState mix[3];
      unsigned dims;
      bool failed;
   } blur;
   /* The pipeline state the menu effects are made from, and the
    * effects: their bytecode, compiled once when installed, and their
    * pipes, for the target format and for the glow's RGBA16F */
   D3D12_GRAPHICS_PIPELINE_STATE_DESC effect_desc;
   bool                            effect_desc_valid;
   struct d3d12_effect                               effects[16];
   unsigned                        effect_count;
   /* The target format the effect pipes in pipes[] were made for; they
    * are made again for another (the HDR UI layer is FP16) */
   DXGI_FORMAT                     effect_rt_format;
   /* Where buffers the CPU only writes go: the GPU upload heap where
    * the device maps all of its memory (resizable BAR), else the
    * upload heap. Set as soon as there is a device. */
   D3D12_HEAP_TYPE                 cpu_write_heap;
   D3D12Resource                   mesh_cb;
   uint8_t                        *mesh_cb_mapped;
   D3D12_GPU_VIRTUAL_ADDRESS       mesh_cb_va;
   UINT64                          mesh_cb_fence[D3D12_MESH_CB_SLOTS];
   unsigned                        mesh_cb_next;
   struct
   {
      D3D12Resource buffer;
      gfx_display_mesh_vertex_t *mapped;
      D3D12_VERTEX_BUFFER_VIEW view;
      UINT64 fence;
      unsigned capacity;
   } mesh_stream[3];
   struct
   {
      D3D12Resource vbo;
      UINT64        fence;
   } meshes_retired[4];
   unsigned                        meshes_retired_count;
   /* What was let go while a frame that may still read it is on the
    * GPU: released once the fence has passed the value each was
    * retired behind (d3d12_retire). */
   struct d3d12_retired           *retired;
   unsigned                        retired_count;
   unsigned                        retired_cap;
   struct d3d12_sampler_table      sampler_tables[
      D3D12_SAMPLER_HEAP_SIZE / SLANG_NUM_BINDINGS];
   uint64_t                        mesh_draws;

#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
   D3D12Debug debugController;
#endif
   uint32_t flags;
   retro_atomic_int_t texture_hdr_enabled;
#ifdef HAVE_PYROWAVE
   retro_atomic_int_t pyrowave_format;
   /* Borrow decoder resources until all display loans retire. */
   void *pyrowave_player;
   /* Render-owner borrow, cleared by detach before the client is freed. */
   void *pyrowave_receiver, *pyrowave_sender;
   void *pyrowave_last_image;
   D3D12Fence pyrowave_marker;
   D3D12GraphicsCommandList pyrowave_spare_cmd;
   D3D12CommandAllocator pyrowave_spare_allocator;
   bool pyrowave_quiescing, pyrowave_marker_submitted, pyrowave_retired;
   D3D12_CPU_DESCRIPTOR_HANDLE pyrowave_views[3];
#endif
   /* settings->uints.video_swapchain_bit_depth, seeded at init and
    * refreshed in apply_state_changes (a blocking command, so the
    * settings read inside it cannot race main): the frame's resize
    * handling consumes this instead of live settings on the video
    * thread. */
   unsigned swapchain_bit_depth_latched;
   int8_t wait_for_vblank;

   /* GPU recording and screenshots. While recording, every frame's
    * command list copies the back buffer into a readback buffer, a fence
    * value is signalled behind the list, and read_viewport maps them in
    * turn once their fence has passed. A GPU screenshot has its frame
    * copied the same way into a buffer of its own (read_viewport_begin),
    * or copies one frame into the ring with a list of its own and waits
    * for that; the next frame not recorded frees the ring. */
   struct
   {
      record_ring_t ring;
      D3D12Resource readback[RECORD_RING_SLOTS];
#ifdef D3D12_RECORD_LEND
      /* For whether each of those is lent */
      struct d3d12_record_loan *loan[RECORD_RING_SLOTS];
#endif
      UINT64        fence[RECORD_RING_SLOTS];
      unsigned      dims;
      DXGI_FORMAT   format;
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
      UINT64        total_bytes;
      bool          enable;
      bool          streaming;
      /* The next frame is a screenshot's, copied into this buffer */
      bool          shot;
      D3D12Resource shot_readback;
      UINT64        shot_fence;
      /* The ring's slot that the capture is for, or -1 */
      int           slot;
      /* Set by the capture recorded into a frame's list, consumed by
       * the signal after that list is executed. */
      bool          pending;
      /* Rings taken out of use - recording stopped, or the swapchain
       * changed size or format - whose buffers a command list still
       * in flight may name. Each is released once the queue fence has
       * passed the last capture recorded into it, never before.
       * Generations pile up only under a storm of resizes; when the
       * table is full the oldest is waited for, bounded. */
#define D3D12_RECORD_RETIRED 4
      struct
      {
         D3D12Resource readback[RECORD_RING_SLOTS];
         UINT64        fence;
      } retired[D3D12_RECORD_RETIRED];
      unsigned      retired_count;
   } record;
   d3d_driver_pacing_t driver_pacing;
   /* win32_d3dkmt_generation() as the output was asked
    * (D3D12_ST_FLAG_FLIPS_ASKED) */
   unsigned            flips_generation;
#ifdef HAVE_DXGI_HDR
   /* The main window's HDR mode the chain was last made for, latched
    * again at each of its rebuilds; the shader-load steps on the video
    * thread read this. */
   unsigned            hdr_mode_latched;
#endif
   /* The software frame filter.history[0] holds: a redraw of it is
    * drawn from there, not uploaded again. */
   struct
   {
      video_frame_held_t held;
      DXGI_FORMAT  format;
      /* What the device gives a texture for a frame of @format_asked:
       * not the same where it cannot sample it (d3d12_frame_format) */
      DXGI_FORMAT  format_asked;
      DXGI_FORMAT  format_given;
   } upload;
   /* Video-thread menu masks use either sampled R8 or mipmapped BGRA
    * with typed UAV stores. Keep their negotiated formats separate. */
   DXGI_FORMAT         mask_format[2];
   /* The filter chain's passes reading sensors, counted */
   unsigned            sensor_readers;
} d3d12_video_t;

/* An inset at its opacity, by the blend factor */
static D3D12_RENDER_TARGET_BLEND_DESC d3d12_blend_factor_desc = {
   TRUE,
   FALSE,
   D3D12_BLEND_BLEND_FACTOR,
   D3D12_BLEND_INV_BLEND_FACTOR,
   D3D12_BLEND_OP_ADD,
   D3D12_BLEND_BLEND_FACTOR,
   D3D12_BLEND_INV_BLEND_FACTOR,
   D3D12_BLEND_OP_ADD,
   D3D12_LOGIC_OP_NOOP,
   D3D12_COLOR_WRITE_ENABLE_ALL,
};

/* A frame's turn on the latency object (dxgi_latency_wait). @block waits
 * for the last frame to be off the GPU; a fast-forward goes on without,
 * which has the CPU and the GPU at work on different frames. */
static void d3d12_latency_wait(d3d12_video_t *d3d12, bool block)
{
   if (d3d12->flags & D3D12_ST_FLAG_WAITABLE_SWAPCHAINS)
      dxgi_latency_wait(d3d12->chain.frameLatencyWaitableObject,
            &d3d12->chain.latency_owed, block ? 0 : DXGI_LATENCY_OWED_MAX);
}

/* Every present of the swapchain, with Driver Pacing's markers
 * around it: the frame's own, or one out of band on the same frame */
static void d3d12_present(d3d12_video_t *d3d12, unsigned sync_interval,
      unsigned flags)
{
   d3d_driver_pacing_present_begin(&d3d12->driver_pacing, d3d12->device);
   DXGIPresent(d3d12->chain.handle, sync_interval, flags);
   d3d_driver_pacing_present_end(&d3d12->driver_pacing, d3d12->device);
}

#ifdef D3D12_FRAME_IMPORT
static void d3d12_frame_import_init(d3d12_video_t *d3d12);
static void d3d12_frame_import_deinit(d3d12_video_t *d3d12);
static const void *d3d12_movie_prepare(d3d12_video_t *d3d12, const void *frame);
static enum video_texture_update d3d12_import_movie_frame(void *data,
      const video_frame_import_t *f);
static void d3d12_gfx_unload_texture_internal(d3d12_video_t *d3d12, uintptr_t handle);
#endif

static void d3d12_record_free(d3d12_video_t *d3d12);
static void d3d12_sw_fb_free(d3d12_video_t *d3d12);
static void d3d12_record_teardown(d3d12_video_t *d3d12);
static void d3d12_views_release(d3d12_video_t *d3d12);
#ifdef D3D12_WINDOWS
static void d3d12_windows_free(d3d12_video_t *d3d12);
static void d3d12_windows_take(d3d12_video_t *d3d12);
#endif
static void d3d12_views_own_free(d3d12_video_t *d3d12);
static void d3d12_bloom_free(d3d12_video_t *d3d12);
static void d3d12_views_publish(d3d12_video_t *d3d12);
static bool d3d12_views_whole(const d3d12_video_t *d3d12,
      bool shader_active, bool rolling);

#define D3D12_ROLLING_SCANLINE_SIMULATION

typedef struct
{
   d3d12_texture_t               texture;
   const font_renderer_driver_t* font_driver;
   void*                         font_data;
   struct font_atlas*            atlas;
   d3d12_video_t*                d3d12; /* For GPU sync on free */
   /* Glyph sprites gathered while a raster block is bound, drawn as
    * one batch by d3d12_font_flush_block(). */
   d3d12_sprite_t*               acc;
   video_font_raster_block_t*    block;
   unsigned                      acc_count;
   unsigned                      acc_cap;
   /* The upload buffers, mapped for as long as the texture has them
    * (d3d12_font_map) */
   D3D12Resource                 map_buf[2];
   uint8_t*                      map_ptr[2];
   /* Pending atlas dirty rectangles, staged to the upload buffer on
    * the CPU and awaiting the boxed GPU copies at draw time; each its
    * corners in VIDEO_SCALE_PACK's layout */
   unsigned                      region_rect[FONT_ATLAS_DIRTY_MAX][2];
   unsigned                      region_rects;
   /* Textures the atlas outgrew, and the queue fence value past which
    * no command list still names them; released then, not waited for */
   struct
   {
      d3d12_texture_t            texture;
      UINT64                     fence;
   }                             retired[2];
   unsigned                      retired_count;
} d3d12_font_t;

/* Colour blends by the source's alpha; alpha itself accumulates as
 * coverage (one, inverse source alpha). Under HDR the menu and widgets
 * are drawn into a UI layer that is composited by its alpha, as is the
 * views UI layer: with alpha blended by itself, anything drawn with less
 * than full alpha - a snowflake, a plastic icon's body, an antialiased
 * glyph edge - would lower the layer's alpha where it lands and show
 * darker than what is under it. The swapchain's own alpha is not shown,
 * so nothing drawn straight to it changes. */
static D3D12_RENDER_TARGET_BLEND_DESC d3d12_blend_enable_desc = {
   TRUE,
   FALSE,
   D3D12_BLEND_SRC_ALPHA,
   D3D12_BLEND_INV_SRC_ALPHA,
   D3D12_BLEND_OP_ADD,
   D3D12_BLEND_ONE,
   D3D12_BLEND_INV_SRC_ALPHA,
   D3D12_BLEND_OP_ADD,
   D3D12_LOGIC_OP_NOOP,
   D3D12_COLOR_WRITE_ENABLE_ALL,
};

static D3D12_RENDER_TARGET_BLEND_DESC d3d12_blend_disable_desc = {
   FALSE,
   FALSE,
   D3D12_BLEND_SRC_ALPHA,
   D3D12_BLEND_INV_SRC_ALPHA,
   D3D12_BLEND_OP_ADD,
   D3D12_BLEND_SRC_ALPHA,
   D3D12_BLEND_INV_SRC_ALPHA,
   D3D12_BLEND_OP_ADD,
   D3D12_LOGIC_OP_NOOP,
   D3D12_COLOR_WRITE_ENABLE_ALL,
};

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
static dylib_t     d3d12_dll;

HRESULT WINAPI D3D12CreateDevice(
      IUnknown* pAdapter, D3D_FEATURE_LEVEL MinimumFeatureLevel, REFIID riid, void** ppDevice)
{
   static PFN_D3D12_CREATE_DEVICE fp;
   if (!d3d12_dll)
      if (!(d3d12_dll = dylib_load("d3d12.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!fp)
      if (!(fp = (PFN_D3D12_CREATE_DEVICE)dylib_proc(d3d12_dll,
                  "D3D12CreateDevice")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(pAdapter, MinimumFeatureLevel, riid, ppDevice);
}

HRESULT WINAPI D3D12GetDebugInterface(REFIID riid, void** ppvDebug)
{
   static PFN_D3D12_GET_DEBUG_INTERFACE fp;
   if (!d3d12_dll)
      if (!(d3d12_dll = dylib_load("d3d12.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!fp)
      if (!(fp = (PFN_D3D12_GET_DEBUG_INTERFACE)dylib_proc(d3d12_dll,
                  "D3D12GetDebugInterface")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(riid, ppvDebug);
}

HRESULT WINAPI D3D12SerializeRootSignature(
      const D3D12_ROOT_SIGNATURE_DESC* pRootSignature,
      D3D_ROOT_SIGNATURE_VERSION       Version,
      ID3DBlob**                       ppBlob,
      ID3DBlob**                       ppErrorBlob)
{
   static PFN_D3D12_SERIALIZE_ROOT_SIGNATURE fp;
   if (!d3d12_dll)
      if (!(d3d12_dll = dylib_load("d3d12.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!fp)
      if (!(fp = (PFN_D3D12_SERIALIZE_ROOT_SIGNATURE)dylib_proc(d3d12_dll,
                  "D3D12SerializeRootSignature")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(pRootSignature, Version, ppBlob, ppErrorBlob);
}

HRESULT WINAPI D3D12SerializeVersionedRootSignature(
      const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* pRootSignature,
      ID3DBlob**                                 ppBlob,
      ID3DBlob**                                 ppErrorBlob)
{
   static PFN_D3D12_SERIALIZE_VERSIONED_ROOT_SIGNATURE fp;
   if (!d3d12_dll)
      if (!(d3d12_dll = dylib_load("d3d12.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!fp)
      if (!(fp = (PFN_D3D12_SERIALIZE_VERSIONED_ROOT_SIGNATURE)dylib_proc(
                  d3d12_dll, "D3D12SerializeVersionedRootSignature")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return fp(pRootSignature, ppBlob, ppErrorBlob);
}
#endif

/*
 * D3D12 COMMON
 */
   static INLINE HRESULT
D3D12Map(void* resource, UINT subresource, D3D12_RANGE* read_range, void** data)
{
   return ((ID3D12Resource*)resource)
      ->lpVtbl->Map((ID3D12Resource*)resource, subresource, read_range, data);
}

static INLINE void D3D12Unmap(void* resource, UINT subresource, D3D12_RANGE* written_range)
{
   ((ID3D12Resource*)resource)
      ->lpVtbl->Unmap((ID3D12Resource*)resource, subresource, written_range);
}

static INLINE D3D12_GPU_VIRTUAL_ADDRESS D3D12GetGPUVirtualAddress(void* resource)
{
   return ((ID3D12Resource*)resource)->lpVtbl->GetGPUVirtualAddress((ID3D12Resource*)resource);
}

/* A buffer the CPU writes and the GPU reads, in a heap of @type: the
 * device's cpu_write_heap, or the upload heap for one the CPU also
 * reads back. */
   static D3D12_GPU_VIRTUAL_ADDRESS
d3d12_create_buffer(D3D12Device device, D3D12_HEAP_TYPE type,
      UINT size_in_bytes, D3D12Resource* buffer)
{
   HRESULT hr = d3d12_create_cpu_write_buffer(device, type,
         size_in_bytes, buffer);

   if (FAILED(hr) || !*buffer)
   {
      RARCH_ERR("[D3D12] Failed to create buffer of %u bytes (0x%08X).\n",
            size_in_bytes, (unsigned)hr);
      return 0;
   }

   return D3D12GetGPUVirtualAddress(*buffer);
}

/* A constant buffer of @size bytes a slot (D3D12_FRAMES) */
static void d3d12_cb_create(D3D12Device device, D3D12_HEAP_TYPE type,
      D3D12_CONSTANT_BUFFER_VIEW_DESC *view, UINT size,
      D3D12Resource *buffer)
{
   view->SizeInBytes    = size;
   view->BufferLocation = d3d12_create_buffer(device, type,
         D3D12_FRAMES * D3D12_CB_STRIDE(size), buffer);
}

/* Where slot @slot of the constant buffer @view lies */
static D3D12_GPU_VIRTUAL_ADDRESS d3d12_cb_slot(
      const D3D12_CONSTANT_BUFFER_VIEW_DESC *view, unsigned slot)
{
   return view->BufferLocation
      + (D3D12_GPU_VIRTUAL_ADDRESS)slot * D3D12_CB_STRIDE(view->SizeInBytes);
}

/* Root CBVs share one fenced upload slot. Keep queued draws disjoint. */
#ifdef HAVE_DXGI_HDR
#define D3D12_HDR_GAME_OFFSET D3D12_CB_STRIDE(sizeof(d3d12_uniform_t))
#define D3D12_HDR_POST_OFFSET (D3D12_HDR_GAME_OFFSET + D3D12_CB_STRIDE(sizeof(dxgi_hdr_uniform_t)))
#define D3D12_HDR_SPRITE_OFFSET (D3D12_HDR_POST_OFFSET + D3D12_CB_STRIDE(sizeof(dxgi_hdr_uniform_t)))
#define D3D12_MVP_OFFSET (D3D12_HDR_SPRITE_OFFSET + D3D12_CB_STRIDE(4 * sizeof(float)))
#else
#define D3D12_MVP_OFFSET D3D12_CB_STRIDE(sizeof(d3d12_uniform_t))
#endif
#define D3D12_SLOT_BYTES (D3D12_MVP_OFFSET + D3D12_CB_STRIDE(sizeof(math_matrix_4x4)))

/* The frame fence protects this slot. Its projection stays fixed. */
static d3d12_uniform_t *d3d12_effect_slot(d3d12_video_t *d3d12, unsigned slot)
{
   return (d3d12_uniform_t*)(d3d12->ubo_mapped
         + (size_t)slot * D3D12_CB_STRIDE(d3d12->ubo_view.SizeInBytes));
}

/* Upload only when the stock draw uses this slot after a rotation. */
static D3D12_GPU_VIRTUAL_ADDRESS d3d12_frame_mvp(d3d12_video_t *d3d12)
{
   unsigned slot = d3d12->queue.slot;
   if (d3d12->frame.mvp_stale & (1u << slot))
   {
      uint8_t *base = (uint8_t*)d3d12_effect_slot(d3d12, slot);
      memcpy(base + D3D12_MVP_OFFSET, &d3d12->mvp, sizeof(d3d12->mvp));
      d3d12->frame.mvp_stale &= ~(1u << slot);
   }
   return d3d12_cb_slot(&d3d12->ubo_view, slot) + D3D12_MVP_OFFSET;
}

static void d3d12_effect_write(d3d12_video_t *d3d12, unsigned slot,
      const float *ribbon)
{
   d3d12_uniform_t *ubo = d3d12_effect_slot(d3d12, slot);
   ubo->params = d3d12->ubo_written;
   if (ribbon)
      memcpy(ubo->ribbon, ribbon, sizeof(ubo->ribbon));
   d3d12->ubo_stale &= ~(1u << slot);
}

#ifdef HAVE_DXGI_HDR
static void d3d12_hdr_init_slots(d3d12_video_t *d3d12)
{
   unsigned slot;
   for (slot = 0; slot < D3D12_FRAMES; slot++)
   {
      uint8_t *base = (uint8_t*)d3d12_effect_slot(d3d12, slot);
      memcpy(base + D3D12_HDR_GAME_OFFSET, &d3d12->hdr.ubo_values, sizeof(dxgi_hdr_uniform_t));
      memcpy(base + D3D12_HDR_POST_OFFSET, &d3d12->hdr.ubo_values, sizeof(dxgi_hdr_uniform_t));
   }
}

static void d3d12_hdr_write(d3d12_video_t *d3d12, size_t offset)
{
   /* The unit projection never changes after initialization. */
   const size_t start = offsetof(dxgi_hdr_uniform_t, source_size);
   uint8_t *base = (uint8_t*)d3d12_effect_slot(d3d12, d3d12->queue.slot);
   memcpy(base + offset + start, (const uint8_t*)&d3d12->hdr.ubo_values + start,
         sizeof(dxgi_hdr_uniform_t) - start);
}
#endif

   static INLINE D3D12_CPU_DESCRIPTOR_HANDLE
D3D12GetCPUDescriptorHandleForHeapStart(D3D12DescriptorHeap descriptor_heap)
{
   D3D12_CPU_DESCRIPTOR_HANDLE out;
   ((void(STDMETHODCALLTYPE*)(ID3D12DescriptorHeap*, D3D12_CPU_DESCRIPTOR_HANDLE*))
    descriptor_heap->lpVtbl->GetCPUDescriptorHandleForHeapStart)(descriptor_heap, &out);
   return out;
}

   static INLINE D3D12_GPU_DESCRIPTOR_HANDLE
D3D12GetGPUDescriptorHandleForHeapStart(D3D12DescriptorHeap descriptor_heap)
{
   D3D12_GPU_DESCRIPTOR_HANDLE out;
   ((void(STDMETHODCALLTYPE*)(ID3D12DescriptorHeap*, D3D12_GPU_DESCRIPTOR_HANDLE*))
    descriptor_heap->lpVtbl->GetGPUDescriptorHandleForHeapStart)(descriptor_heap, &out);
   return out;
}

static D3D12_CPU_DESCRIPTOR_HANDLE d3d12_descriptor_heap_slot_alloc(d3d12_descriptor_heap_t* heap)
{
   int i;
   D3D12_CPU_DESCRIPTOR_HANDLE handle;

   handle.ptr = 0;

   for (i = heap->start; i < (int)heap->desc.NumDescriptors; i++)
   {
      if (!heap->map[i])
      {
         heap->map[i] = true;
         handle.ptr   = heap->cpu.ptr + i * heap->stride;
         heap->start  = i + 1;
         break;
      }
   }
   return handle;
}

/* @n slots side by side, for a descriptor table that spans them */
static D3D12_CPU_DESCRIPTOR_HANDLE d3d12_descriptor_heap_range_alloc(
      d3d12_descriptor_heap_t *heap, unsigned n)
{
   D3D12_CPU_DESCRIPTOR_HANDLE handle;
   unsigned i, j;
   handle.ptr = 0;
   for (i = (unsigned)heap->start; i + n <= heap->desc.NumDescriptors; i++)
   {
      j = 0;
      while (j < n && !heap->map[i + j])
         j++;
      if (j < n)
      {
         i += j;
         continue;
      }
      for (j = 0; j < n; j++)
         heap->map[i + j] = true;
      handle.ptr = heap->cpu.ptr + i * heap->stride;
      break;
   }
   return handle;
}

static void d3d12_descriptor_heap_range_free(d3d12_descriptor_heap_t *heap,
      D3D12_CPU_DESCRIPTOR_HANDLE handle, unsigned n)
{
   unsigned i, j;
   if (!heap || !handle.ptr)
      return;
   i = (unsigned)((handle.ptr - heap->cpu.ptr) / heap->stride);
   for (j = 0; j < n; j++)
      heap->map[i + j] = false;
   if (heap->start > (int)i)
      heap->start = (int)i;
}

/* Waits on a fence, in spans of this long.
 *
 * The GPU signals the fence when the work submitted before the signal
 * has retired. A device that has been reset or removed never signals,
 * and waiting without a bound for that one freezes the frontend thread
 * rather than the renderer - so after each span the device is asked
 * whether it is lost (d3d12_fence_event_wait), and for a lost one the
 * wait gives up: it is not going to read the resources either.
 *
 * A device that is not lost is waited for through D3D12_FENCE_WAIT_SPANS
 * of them. The GPU can stand still for several seconds with this device
 * intact - held up by another process's work, a hardware core's own
 * device among them, until Windows resets that one, which it takes its
 * time to notice and to do - and then goes on to run what was queued
 * here. Giving up at the first span and freeing what those lists use
 * handed the GPU freed memory when it resumed: a corrupt picture, or a
 * break in the debug layer at the final release.
 *
 * After all the spans the wait gives up as it did, on the old
 * assumption; a queue that is held for good (behind a core's fence
 * that never comes, say) must not freeze the frontend for good. Once
 * one wait has given up so, those after it give up after one span,
 * until a fence is reached in time again. */
#define D3D12_FENCE_WAIT_MS 2000
#define D3D12_FENCE_WAIT_SPANS 5

/* Waits, bounded, for the queue fence to reach @value: one of this
 * driver's own signals, so work queued behind it - a hardware core's
 * next frame - is not waited for. */
/* The device reported removed - a TDR, a mode switch it did not
 * survive: said once, with @hr from the call that noticed and the
 * device's own reason, and handed to the runloop, which rebuilds the
 * video driver on its own thread. */
static VIDEO_NOINLINE void d3d12_device_removed(d3d12_video_t *d3d12,
      HRESULT hr)
{
   HRESULT reason = d3d12->device->lpVtbl->GetDeviceRemovedReason(
         d3d12->device);
   if (SUCCEEDED(reason))
      return;
#ifdef HAVE_PYROWAVE
   if (d3d12->pyrowave_receiver)
   {
      d3d12->pyrowave_quiescing = true;
      record_pyrowave_receiver_d3d12_failed(d3d12->pyrowave_receiver);
   }
   if (d3d12->pyrowave_sender)
   {
      d3d12->pyrowave_quiescing = true;
      record_pyrowave_failed(d3d12->pyrowave_sender);
   }
#endif
   if (!(d3d12->flags & D3D12_ST_FLAG_DEVICE_REMOVED))
   {
      d3d12->flags |= D3D12_ST_FLAG_DEVICE_REMOVED;
      RARCH_ERR("[D3D12] The device was removed: 0x%08X (0x%08X).\n",
            (unsigned)reason, (unsigned)hr);
      video_driver_modify_disp_flags(VIDEO_FLAG_GPU_DEVICE_LOST, 0);
   }
}

/* Waits on @event, which @fence sets when it reaches @value, until it
 * does, the device is lost, or the spans are over: see
 * D3D12_FENCE_WAIT_MS. */
static VIDEO_NOINLINE void d3d12_fence_event_wait(d3d12_video_t *d3d12,
      D3D12Fence fence, UINT64 value, HANDLE event)
{
   unsigned span;
   unsigned spans = d3d12->queue.fenceStalled ? 1 : D3D12_FENCE_WAIT_SPANS;
   for (span = 0; span < spans; span++)
   {
      if (WaitForSingleObject(event, D3D12_FENCE_WAIT_MS) != WAIT_TIMEOUT)
      {
         d3d12->queue.fenceStalled = false;
         return;
      }
      if (fence->lpVtbl->GetCompletedValue(fence) >= value)
      {
         d3d12->queue.fenceStalled = false;
         return;
      }
      if (FAILED(d3d12->device->lpVtbl->GetDeviceRemovedReason(
                  d3d12->device)))
      {
         d3d12_device_removed(d3d12, DXGI_ERROR_DEVICE_REMOVED);
         return;
      }
      if (span == 0 && !d3d12->queue.fenceStalled)
         RARCH_WARN("[D3D12] The GPU has not finished its work after"
               " %u ms and the device is not lost: waiting on, as what"
               " it works with cannot be freed under it.\n",
               (unsigned)D3D12_FENCE_WAIT_MS);
   }
   if (!d3d12->queue.fenceStalled)
      RARCH_ERR("[D3D12] The GPU did not signal its fence within %u ms"
            " and the device does not say it is lost; going on without"
            " it.\n",
            (unsigned)(D3D12_FENCE_WAIT_MS * D3D12_FENCE_WAIT_SPANS));
   d3d12->queue.fenceStalled = true;
}

static void d3d12_fence_wait(d3d12_video_t *d3d12, UINT64 value)
{
   UINT64     done;
   D3D12Fence fence = d3d12->queue.fence;

   if (!fence)
      return;
   /* A removed device's fence reads as complete at the top of its range */
   if ((done = fence->lpVtbl->GetCompletedValue(fence)) >= value)
   {
      if (done == ~(UINT64)0)
         d3d12_device_removed(d3d12, DXGI_ERROR_DEVICE_REMOVED);
      return;
   }

   fence->lpVtbl->SetEventOnCompletion(fence, value,
         d3d12->queue.fenceEvent);

   d3d12_fence_event_wait(d3d12, fence, value, d3d12->queue.fenceEvent);
}

static void d3d12_frame_mem_free(void *data, uintptr_t id);

static void d3d12_queue_drain(d3d12_video_t *d3d12)
{
   /* A driver whose start-up failed before it had a queue is freed
    * through d3d12_gfx_free() like any other, which begins by
    * draining: with no device there is no queue and no fence, and
    * this used to call through both. Nothing was queued; nothing to
    * wait for. */
   if (!d3d12->queue.handle || !d3d12->queue.fence)
      return;

   d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
         d3d12->queue.fence, ++d3d12->queue.fenceValue);
   d3d12_fence_wait(d3d12, d3d12->queue.fenceValue);
}

/* The frame command list, recorded again from the slot's allocator.
 * With one frame in flight the last list is done first, as it has
 * always been; with more, a list after the frame's own (a black frame,
 * a repeat) follows it in the queue without waiting for it. The
 * allocator is reset whenever every list recorded from it has
 * executed: always with one frame in flight, and once the slot's last
 * frame is done with more. */
static void d3d12_cmd_begin(d3d12_video_t *d3d12, D3D12PipelineState pso)
{
   unsigned slot                   = d3d12->queue.slot;
   D3D12CommandAllocator allocator = d3d12->queue.allocator[slot];
   if (d3d12->queue.depth <= 1)
      d3d12_fence_wait(d3d12, d3d12->queue.frameSignal);
   if (     !d3d12->queue.fence
         || d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence)
            >= d3d12->queue.slotSignal[slot])
      allocator->lpVtbl->Reset(allocator);
   d3d12->queue.cmd->lpVtbl->Reset(d3d12->queue.cmd, allocator, pso);
}

/* The frame command list executed, and signalled behind: what it
 * copied or drew from is free once the fence reaches frameSignal, and
 * its slot once it reaches the slot's signal */
static void d3d12_execute_frame_lists(d3d12_video_t *d3d12)
{
#ifdef HAVE_TEMPORAL_UPSCALER
   ID3D12CommandList *lists[2];
   ID3D12GraphicsCommandList *setup = d3d12_upscaler_take_commands(d3d12->ngx);
   unsigned count = setup ? 2 : 1;
   lists[0] = (ID3D12CommandList*)setup;
   lists[1] = (ID3D12CommandList*)d3d12->queue.cmd;
   d3d12->queue.handle->lpVtbl->ExecuteCommandLists(d3d12->queue.handle,
         count, lists + 2 - count);
   d3d12_upscaler_signal_reload(d3d12->ngx, d3d12->queue.handle);
#else
   d3d12->queue.handle->lpVtbl->ExecuteCommandLists(d3d12->queue.handle, 1,
         (ID3D12CommandList* const*)&d3d12->queue.cmd);
#endif
   d3d12->media_submit_serial++;
}

static void d3d12_cmd_execute(d3d12_video_t *d3d12)
{
   d3d12->queue.cmd->lpVtbl->Close(d3d12->queue.cmd);
   d3d12_execute_frame_lists(d3d12);
   d3d12->queue.frameSignal = ++d3d12->queue.fenceValue;
   d3d12->queue.slotSignal[d3d12->queue.slot] = d3d12->queue.frameSignal;
   d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
         d3d12->queue.fence, d3d12->queue.frameSignal);
}

/* Everything the GPU has been given is done: what a frame changes in
 * place or lets go of, which the lists in flight may still read */
static void d3d12_queue_settle(d3d12_video_t *d3d12)
{
   if (d3d12)
      d3d12_fence_wait(d3d12, d3d12->queue.frameSignal);
}

/* A frame takes the next slot, free once the lists last recorded in it
 * have executed; with one frame in flight, once every list has. What
 * the slot keeps for the frame starts over: the sprites from the
 * slot's first, and the constants draws bind without writing as they
 * were last written. */
static void d3d12_slot_begin(d3d12_video_t *d3d12)
{
   unsigned slot = (d3d12->queue.slot + 1) % D3D12_FRAMES;
   d3d12_fence_wait(d3d12, (d3d12->queue.depth > 1)
         ? d3d12->queue.slotSignal[slot]
         : d3d12->queue.frameSignal);
   d3d12->queue.slot     = slot;
   d3d12->sprites.offset = (int)slot * d3d12->sprites.capacity;
   if (d3d12->ubo_stale & (1u << slot))
      d3d12_effect_write(d3d12, slot, NULL);
}

static void d3d12_retire(d3d12_video_t *d3d12,
      d3d12_texture_t *texture, IUnknown *object, UINT64 fence);

/* Whether a list given the GPU may still be running */
static bool d3d12_queue_busy(d3d12_video_t *d3d12)
{
   return d3d12 && d3d12->queue.fence
      && d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence)
         < d3d12->queue.frameSignal;
}

/* @texture let go, with its views. Given the driver, while a list that
 * may draw from it or whose views a texture made next would take is
 * still the GPU's, it goes behind the frame being recorded instead
 * (d3d12_retire), its description left for the texture made in its
 * place; with one frame in flight none is, at a frame's top. NULL
 * where nothing is in flight (a drained queue, a retired texture whose
 * fence has passed). */
static void d3d12_media_version_release(d3d12_video_t *video,
      d3d12_media_version_t *version);

static void d3d12_release_texture(d3d12_video_t *d3d12,
      d3d12_texture_t* texture)
{
   /* Dropping a history lease does not rewrite its descriptor. The pool
    * retains storage for reuse; its final release performs fence retirement. */
   if (!texture->media_versions && texture->media_version)
   {
      d3d12_media_version_release(d3d12, texture->media_version);
      memset(texture, 0, sizeof(*texture));
      return;
   }
   if (     (texture->handle || texture->planar)
         && d3d12_queue_busy(d3d12))
   {
      d3d12_texture_t *copy = (d3d12_texture_t*)malloc(sizeof(*copy));
      if (copy)
      {
         *copy                   = *texture;
         d3d12_retire(d3d12, copy, NULL, d3d12->queue.fenceValue + 1);
         texture->media_versions = NULL;
         texture->media_version = NULL;
         texture->media_version_count = 0;
         texture->handle         = NULL;
         texture->mask_heap      = NULL;
         texture->upload_buffer  = NULL;
         texture->upload_buffer2 = NULL;
         texture->planar         = NULL;
#ifdef D3D12_FRAME_IMPORT
         texture->import         = NULL;
#endif
         memset(texture->cpu_descriptor, 0, sizeof(texture->cpu_descriptor));
         texture->lend_mapped[0] = NULL;
         texture->lend_mapped[1] = NULL;
         texture->lent           = 0;
         texture->pending        = 0;
         return;
      }
      d3d12_queue_settle(d3d12);
   }

   if (texture->media_versions || texture->media_version)
   {
      unsigned i;
      if (texture->media_versions)
      {
         for (i = 0; i < texture->media_version_count; i++)
            d3d12_media_version_release(d3d12, texture->media_versions[i]);
         free(texture->media_versions);
      }
      else
         d3d12_media_version_release(d3d12, texture->media_version);
      texture->media_versions = NULL;
      texture->media_version = NULL;
      texture->media_version_count = 0;
      texture->handle = NULL;
      memset(texture->cpu_descriptor, 0, sizeof(texture->cpu_descriptor));
   }

   if (!texture->handle && !texture->upload_buffer && !texture->upload_buffer2
         && !texture->planar
#ifdef D3D12_FRAME_IMPORT
         && !texture->import
#endif
      )
      return;

   if (texture->srv_heap && (size_t)texture->desc.MipLevels + texture->media_compute
         <= countof(texture->cpu_descriptor))
   {
      int i;
      d3d12_descriptor_heap_t *heap            = texture->srv_heap;
      for (i = 0; i < texture->desc.MipLevels + texture->media_compute; i++)
      {
         D3D12_CPU_DESCRIPTOR_HANDLE handle    = texture->cpu_descriptor[i];
         if (handle.ptr)
         {
            unsigned _i                        = (unsigned)((handle.ptr - heap->cpu.ptr) / heap->stride);
            heap->map[_i]                      = false;
            if (heap->start > (int)_i)
               heap->start                     = _i;
         }
         texture->cpu_descriptor[i].ptr = 0;
      }
   }

   if (texture->planar)
   {
      d3d12_descriptor_heap_t *heap = texture->srv_heap;
      D3D12_CPU_DESCRIPTOR_HANDLE h[3];
      int i;
      h[0] = texture->planar->cpu_uav;
      h[1] = texture->planar->cpu_src[0];
      h[2] = texture->planar->cpu_src[1];
      for (i = 0; i < 3; i++)
         if (heap && h[i].ptr)
         {
            unsigned _i = (unsigned)((h[i].ptr - heap->cpu.ptr) / heap->stride);
            heap->map[_i] = false;
            if (heap->start > (int)_i)
               heap->start = _i;
         }
      free(texture->planar);
      texture->planar = NULL;
   }

#ifdef D3D12_FRAME_IMPORT
   /* Released behind the queue as the texture is: nothing reads them */
   if (texture->import)
   {
      d3d12_import_t *imp = texture->import;
      unsigned i;
      d3d12_descriptor_heap_range_free(texture->srv_heap, imp->cpu_uav, 1);
      for (i = 0; i < D3D12_IMPORT_TEXTURES; i++)
      {
         d3d12_descriptor_heap_range_free(texture->srv_heap,
               imp->cpu_planes[i], 2);
         Release(imp->tex[i]);
      }
      for (i = 0; i < imp->num_fences; i++)
         Release(imp->fence[i]);
      free(imp);
      texture->import = NULL;
   }
#endif

   Release(texture->handle);
   Release(texture->mask_heap);
   Release(texture->upload_buffer);
   Release(texture->upload_buffer2);
   texture->lend_mapped[0] = NULL;
   texture->lend_mapped[1] = NULL;
   texture->lent           = 0;
   texture->pending        = 0;
}

/* Pass @i's render target let go: its own released, one it borrows
 * from an earlier pass (d3d12_chain_borrow_target()) only forgotten,
 * its own render target view slot given back. */
static void d3d12_pass_release_rt(d3d12_video_t *d3d12, d3d12_pass_t *pass)
{
   if (pass->rt_owner)
   {
      memset(&pass->rt, 0, sizeof(pass->rt));
      pass->rt.rt_view = pass->rt_view_own;
      pass->rt_owner   = 0;
      return;
   }
   d3d12_release_texture(d3d12, &pass->rt);
}

static void d3d12_media_version_release(d3d12_video_t *video,
      d3d12_media_version_t *version)
{
   if (version && !--version->refs)
   {
      d3d12_release_texture(video, &version->texture);
      free(version);
   }
}

static void d3d12_views_chain_destroy(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c);

static void d3d12_retired_release(d3d12_video_t *d3d12,
      struct d3d12_retired *r)
{
   if (r->chain)
      d3d12_views_chain_destroy(d3d12, r->chain);
   if (r->texture)
   {
      d3d12_release_texture(NULL, r->texture);
      free(r->texture);
   }
   if (r->object)
      r->object->lpVtbl->Release(r->object);
}

/* Whether retired @i is a main chain whose preset, or lookup textures,
 * another that is retired still has: a view's, which goes first */
static bool d3d12_retired_read(const d3d12_video_t *d3d12, unsigned i)
{
   unsigned j;
   const d3d12_filter_chain_t *c = d3d12->retired[i].chain;
   if (c && c->whole)
      for (j = 0; j < d3d12->retired_count; j++)
         if (     j != i && d3d12->retired[j].chain
               && d3d12->retired[j].chain->shader_preset == c->shader_preset)
            return true;
   return false;
}

/* Releases what the fence has passed. Each leaves the ring before it is
 * released, which may retire more (a template's LUTs). */
static void d3d12_retired_tick(d3d12_video_t *d3d12)
{
   unsigned i;
   UINT64 done;

   if (!d3d12->retired_count)
      return;
   done = d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence);
   for (i = 0; i < d3d12->retired_count; )
   {
      if (     done >= d3d12->retired[i].fence
            && !d3d12_retired_read(d3d12, i))
      {
         struct d3d12_retired r = d3d12->retired[i];
         d3d12->retired[i]      = d3d12->retired[--d3d12->retired_count];
         d3d12_retired_release(d3d12, &r);
         /* it may have been the last to read one that was passed over */
         if (r.chain)
            i = 0;
      }
      else
         i++;
   }
}

/* After a queue drain: everything retired is past, or with @chains the
 * chains alone. Views' read a main chain's preset, retired or not, and
 * go before it does. */
static void d3d12_retired_flush(d3d12_video_t *d3d12, bool chains)
{
   unsigned i;
   for (i = 0; i < d3d12->retired_count; )
   {
      if (     (d3d12->retired[i].chain || !chains)
            && !d3d12_retired_read(d3d12, i))
      {
         struct d3d12_retired r = d3d12->retired[i];
         d3d12->retired[i]      = d3d12->retired[--d3d12->retired_count];
         d3d12_retired_release(d3d12, &r);
         i = 0;
      }
      else
         i++;
   }
}

/* Lets @texture or @object go behind the fence value @fence; without
 * a queue to wait on, or room to remember it, the queue is drained
 * and it goes now. */
/* Remembers @r; false when there is no queue or no room */
static bool d3d12_retired_push(d3d12_video_t *d3d12,
      const struct d3d12_retired *r)
{
   if (!d3d12->queue.handle || !d3d12->queue.fence)
      return false;
   d3d12_retired_tick(d3d12);
   if (d3d12->retired_count == d3d12->retired_cap)
   {
      unsigned cap = d3d12->retired_cap ? d3d12->retired_cap * 2 : 16;
      struct d3d12_retired *grown = (struct d3d12_retired*)realloc(
            d3d12->retired, cap * sizeof(*grown));
      if (!grown)
         return false;
      d3d12->retired     = grown;
      d3d12->retired_cap = cap;
   }
   d3d12->retired[d3d12->retired_count++] = *r;
   return true;
}

static void d3d12_retire(d3d12_video_t *d3d12,
      d3d12_texture_t *texture, IUnknown *object, UINT64 fence)
{
   struct d3d12_retired r;
   r.texture = texture;
   r.object  = object;
   r.chain   = NULL;
   r.fence   = fence;
   r.slot    = 0;
   r.gen     = 0;

   if (d3d12_retired_push(d3d12, &r))
      return;
   if (d3d12->queue.handle && d3d12->queue.fence)
      d3d12_queue_drain(d3d12);
   d3d12_retired_release(d3d12, &r);
}

static DXGI_FORMAT d3d12_get_closest_match(D3D12Device device, D3D12_FEATURE_DATA_FORMAT_SUPPORT* desired)
{
   DXGI_FORMAT  default_list[] = { desired->Format, DXGI_FORMAT_UNKNOWN };
   DXGI_FORMAT* format         = dxgi_get_format_fallback_list(desired->Format);

   if (!format)
      format                   = default_list;

   while (*format != DXGI_FORMAT_UNKNOWN)
   {
      D3D12_FEATURE_DATA_FORMAT_SUPPORT format_support = { *format };
      if (SUCCEEDED(device->lpVtbl->CheckFeatureSupport(
                  device, D3D12_FEATURE_FORMAT_SUPPORT, &format_support, sizeof(format_support)))
            && ((format_support.Support1 & desired->Support1) == desired->Support1)
            && ((format_support.Support2 & desired->Support2) == desired->Support2))
         break;
      format++;
   }
   return *format;
}

static unsigned d3d12_mip_levels(unsigned width, unsigned height,
      unsigned requested)
{
   unsigned levels = 1;
   unsigned span   = width | height;
   if (!requested)
      return 1;
   while (span > 1)
   {
      span >>= 1;
      levels++;
   }
   return requested < levels ? requested : levels;
}

static void d3d12_texture_upload_init_set(D3D12Device device,
      d3d12_texture_t *texture, unsigned count)
{
   D3D12_HEAP_PROPERTIES heap_props;
   D3D12_RESOURCE_DESC   buffer_desc;

   heap_props.Type                     = D3D12_HEAP_TYPE_UPLOAD;
   heap_props.CPUPageProperty          = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
   heap_props.MemoryPoolPreference     = D3D12_MEMORY_POOL_UNKNOWN;
   heap_props.CreationNodeMask         = 1;
   heap_props.VisibleNodeMask          = 1;

   device->lpVtbl->GetCopyableFootprints(
         device, &texture->desc, 0, 1, 0, &texture->layout, &texture->num_rows,
         &texture->row_size_in_bytes, &texture->total_bytes);

   buffer_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   buffer_desc.Alignment          = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
   buffer_desc.Width              = texture->total_bytes;
   if (count > 1)
      buffer_desc.Width = (UINT64)texture->layout.Footprint.RowPitch * texture->num_rows * count;
   buffer_desc.Height             = 1;
   buffer_desc.DepthOrArraySize   = 1;
   buffer_desc.MipLevels          = 1;
   buffer_desc.Format             = DXGI_FORMAT_UNKNOWN;
   buffer_desc.SampleDesc.Count   = 1;
   buffer_desc.SampleDesc.Quality = 0;
   buffer_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   buffer_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

   device->lpVtbl->CreateCommittedResource(
         device, &heap_props, D3D12_HEAP_FLAG_NONE, &buffer_desc,
         D3D12_RESOURCE_STATE_GENERIC_READ, NULL, uuidof(ID3D12Resource), (void**)&texture->upload_buffer);
}

static void d3d12_texture_upload_init(D3D12Device device,
      d3d12_texture_t *texture)
{
   d3d12_texture_upload_init_set(device, texture, 1);
}

/* The format filter.history[0] has for a software frame of @format, as
 * d3d12_init_texture() picks it: RGB565 is optional in Direct3D 12. The
 * device is asked when the frames' format changes, not each frame. */
static DXGI_FORMAT d3d12_frame_format(d3d12_video_t *d3d12,
      DXGI_FORMAT format)
{
   if (d3d12->upload.format_asked != format)
   {
      D3D12_FEATURE_DATA_FORMAT_SUPPORT wanted;
      wanted.Format   = format;
      wanted.Support1 = D3D12_FORMAT_SUPPORT1_TEXTURE2D
         | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE;
      wanted.Support2 = D3D12_FORMAT_SUPPORT2_NONE;
      d3d12->upload.format_given = d3d12_get_closest_match(
            d3d12->device, &wanted);
      d3d12->upload.format_asked = format;
   }
   return d3d12->upload.format_given;
}

typedef struct d3d12_mask_batch
{
   D3D12Heap heap;
   DXGI_FORMAT format;
   UINT64 stride;
   unsigned count;
   unsigned index;
} d3d12_mask_batch_t;

/* Each batch has identical, single-sample descriptions. Reserve disjoint
 * ranges for their entire lifetimes so no two icons ever alias. */
static bool d3d12_place_mask(D3D12Device device, d3d12_texture_t *texture,
      d3d12_mask_batch_t *batch, const D3D12_HEAP_PROPERTIES *props)
{
   if (!batch->index && batch->count > 1)
   {
      D3D12_RESOURCE_ALLOCATION_INFO info;
      D3D12_HEAP_DESC desc = {0};
      ((void(STDMETHODCALLTYPE*)(ID3D12Device*, D3D12_RESOURCE_ALLOCATION_INFO*,
            UINT, UINT, const D3D12_RESOURCE_DESC*))
            device->lpVtbl->GetResourceAllocationInfo)(
            device, &info, 0, 1, &texture->desc);
      if (!info.SizeInBytes || !info.Alignment
            || info.SizeInBytes % info.Alignment
            || info.SizeInBytes > UINT64_MAX / batch->count)
         return false;
      batch->stride    = info.SizeInBytes;
      desc.SizeInBytes = batch->stride * batch->count;
      desc.Properties  = *props;
      desc.Flags       = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
      if (FAILED(device->lpVtbl->CreateHeap(device, &desc,
                  uuidof(ID3D12Heap), (void**)&batch->heap)))
         return false;
   }
   if (!batch->heap || FAILED(device->lpVtbl->CreatePlacedResource(
               device, batch->heap, batch->stride * batch->index,
               &texture->desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
               NULL, uuidof(ID3D12Resource), (void**)&texture->handle)))
      return false;

   /* Individual icons can retire behind different fences. */
   texture->mask_heap = batch->heap;
   batch->heap->lpVtbl->AddRef(batch->heap);
   return true;
}

/* Whether @texture is sRGB with mips. A UAV cannot be sRGB, so its
 * resource is typeless, and its mips are encoded as they are stored. */
static bool d3d12_srgb_mips(const d3d12_texture_t *texture)
{
   return texture->box_mips && texture->desc.MipLevels > 1
         && texture->desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
}

/* @texture's resource, on any thread; its views are made on the video
 * thread, which has the heap */
static bool d3d12_init_texture_resource(D3D12Device device,
      d3d12_texture_t *texture, d3d12_mask_batch_t *batch)
{
   texture->desc.MipLevels = d3d12_mip_levels(
         (unsigned)texture->desc.Width, texture->desc.Height,
         texture->desc.MipLevels);

   {
      D3D12_FEATURE_DATA_FORMAT_SUPPORT format_support;
      D3D12_HEAP_PROPERTIES heap_props;
      D3D12_RESOURCE_DESC   res_desc;
      D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      HRESULT               hr;

      format_support.Format          = texture->desc.Format;
      format_support.Support1        = D3D12_FORMAT_SUPPORT1_TEXTURE2D
         | (dxgi_format_is_integer(texture->desc.Format)
               ? D3D12_FORMAT_SUPPORT1_SHADER_LOAD
               : D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE);
      format_support.Support2        = D3D12_FORMAT_SUPPORT2_NONE;

      heap_props.Type                = D3D12_HEAP_TYPE_DEFAULT;
      heap_props.CPUPageProperty     = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
      heap_props.MemoryPoolPreference= D3D12_MEMORY_POOL_UNKNOWN;
      heap_props.CreationNodeMask    = 1;
      heap_props.VisibleNodeMask     = 1;

      if (texture->desc.MipLevels > 1)
      {
         texture->desc.Flags        |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
         format_support.Support1    |= D3D12_FORMAT_SUPPORT1_MIP;
         if (!d3d12_srgb_mips(texture))
            format_support.Support2 |= D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE;
      }

      if (texture->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
      {
         format_support.Support1    |= D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
         initial_state              = D3D12_RESOURCE_STATE_RENDER_TARGET;
      }

      texture->desc.Dimension        = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      texture->desc.DepthOrArraySize = 1;
      texture->desc.SampleDesc.Count = 1;
      if (batch && batch->format != DXGI_FORMAT_UNKNOWN)
         texture->desc.Format = batch->format;
      else
      {
         texture->desc.Format = d3d12_get_closest_match(device, &format_support);
         if (batch)
            batch->format = texture->desc.Format;
      }

      res_desc                       = texture->desc;
      if (d3d12_srgb_mips(texture))
         res_desc.Format             = DXGI_FORMAT_R8G8B8A8_TYPELESS;

      if (texture->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
      {
         D3D12_CLEAR_VALUE clear_value;
         clear_value.Format               = texture->desc.Format;
         clear_value.Color[0]             = 0.0f;
         clear_value.Color[1]             = 0.0f;
         clear_value.Color[2]             = 0.0f;
         clear_value.Color[3]             = 0.0f;
         hr = device->lpVtbl->CreateCommittedResource(
               device, &heap_props, D3D12_HEAP_FLAG_NONE, &res_desc,
               initial_state, &clear_value, uuidof(ID3D12Resource), (void**)&texture->handle);
      }
      else if (batch && d3d12_place_mask(device, texture, batch, &heap_props))
         hr = S_OK;
      else
         hr = device->lpVtbl->CreateCommittedResource(
               device, &heap_props, D3D12_HEAP_FLAG_NONE, &res_desc,
               initial_state, NULL, uuidof(ID3D12Resource), (void**)&texture->handle);

      if (FAILED(hr) || !texture->handle)
      {
         RARCH_ERR("[D3D12] Failed to create texture %ux%u (0x%08X).\n",
               (unsigned)texture->desc.Width,
               (unsigned)texture->desc.Height,
               (unsigned)hr);
         return false;
      }
   }

   texture->size_data.x = texture->desc.Width;
   texture->size_data.y = texture->desc.Height;
   texture->size_data.z = 1.0f / texture->desc.Width;
   texture->size_data.w = 1.0f / texture->desc.Height;
   return true;
}

static bool d3d12_init_texture_views(D3D12Device device,
      d3d12_texture_t *texture)
{
   int i;

   {
      D3D12_SHADER_RESOURCE_VIEW_DESC desc = { texture->desc.Format };

      /* srv_mapping 0 selects the default component mapping; a
       * non-zero value overrides it (e.g. the HDR font atlas maps
       * alpha from the R16 channel so the A8 shader stays valid) */
      desc.Shader4ComponentMapping   = texture->srv_mapping
            ? texture->srv_mapping
            : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      desc.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE2D;
      desc.Texture2D.MipLevels       = texture->desc.MipLevels;

      texture->cpu_descriptor[0]     = d3d12_descriptor_heap_slot_alloc(texture->srv_heap);
      if (!texture->cpu_descriptor[0].ptr)
         return false;
      device->lpVtbl->CreateShaderResourceView(device, texture->handle, &desc, texture->cpu_descriptor[0]);
      texture->gpu_descriptor[0].ptr = texture->cpu_descriptor[0].ptr - texture->srv_heap->cpu.ptr +
         texture->srv_heap->gpu.ptr;
   }

   for (i = 1; i < texture->desc.MipLevels + texture->media_compute; i++)
   {
      D3D12_UNORDERED_ACCESS_VIEW_DESC desc = { DXGI_FORMAT_UNKNOWN };

      desc.Format                    = d3d12_srgb_mips(texture)
            ? DXGI_FORMAT_R8G8B8A8_UNORM : texture->desc.Format;
      desc.ViewDimension             = D3D12_UAV_DIMENSION_TEXTURE2D;
      desc.Texture2D.MipSlice        = texture->media_compute ? 0 : i;

      texture->cpu_descriptor[i]     = d3d12_descriptor_heap_slot_alloc(texture->srv_heap);
      if (!texture->cpu_descriptor[i].ptr) return false;
      device->lpVtbl->CreateUnorderedAccessView(
            device, (ID3D12Resource*)texture->handle, NULL, &desc, texture->cpu_descriptor[i]);
      texture->gpu_descriptor[i].ptr = texture->cpu_descriptor[i].ptr - texture->srv_heap->cpu.ptr +
         texture->srv_heap->gpu.ptr;
   }

   return true;
}

static void d3d12_init_texture_ex(D3D12Device device, d3d12_texture_t* texture,
      d3d12_mask_batch_t *batch)
{
   if (     !d3d12_init_texture_resource(device, texture, batch)
         || !d3d12_init_texture_views(device, texture))
      return;

   if (texture->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
   {
      D3D12_RENDER_TARGET_VIEW_DESC desc;
      memset(&desc, 0, sizeof(desc));
      desc.Format        = texture->desc.Format;
      desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
      device->lpVtbl->CreateRenderTargetView(device, (ID3D12Resource*)texture->handle, &desc, texture->rt_view);
   }
   else if (!texture->media_storage_only)
      d3d12_texture_upload_init(device, texture);
}

static void d3d12_init_texture(D3D12Device device, d3d12_texture_t* texture)
{
   d3d12_init_texture_ex(device, texture, NULL);
}

/* The pipeline for a preset's mips, made on first use. The preset's own
 * shaders were compiled just before, so the compiler is there. */
static D3D12PipelineState d3d12_boxmip_pipe(d3d12_video_t *d3d12)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   static const char src[] =
      "Texture2D<float4> t0 : register(t0);\n"
      "RWTexture2D<float4> u0 : register(u0);\n"
      "SamplerState s1 : register(s1);\n"
      "cbuffer CBr : register(b0)\n"
      "{ uint src_level; float2 texel_size; uint encode; };\n"
      "[numthreads(8, 8, 1)]\n"
      "void main(uint3 id : SV_DispatchThreadID)\n"
      "{\n"
      "   float4 c = t0.SampleLevel(s1, (id.xy + 0.5f) * texel_size, src_level);\n"
      "   if (encode)\n"
      "      c.rgb = c.rgb <= 0.0031308f ? c.rgb * 12.92f\n"
      "         : 1.055f * pow(abs(c.rgb), 1.0f / 2.4f) - 0.055f;\n"
      "   u0[id.xy] = c;\n"
      "}\n";
   if (!d3d12->boxmip_tried)
   {
      D3DBlob code         = NULL;
      d3d12->boxmip_tried  = true;
      if (d3d_compile(src, sizeof(src) - 1, "boxmip", "main", "cs_5_0", &code))
      {
         D3D12_COMPUTE_PIPELINE_STATE_DESC desc = { d3d12->desc.cs_rootSignature };
         desc.CS.pShaderBytecode = code->lpVtbl->GetBufferPointer(code);
         desc.CS.BytecodeLength  = code->lpVtbl->GetBufferSize(code);
         if (FAILED(d3d12->device->lpVtbl->CreateComputePipelineState(
                     d3d12->device, &desc, uuidof(ID3D12PipelineState),
                     (void**)&d3d12->boxmip_pipe)))
            d3d12->boxmip_pipe = NULL;
      }
      Release(code);
   }
#endif
   return d3d12->boxmip_pipe;
}

static void d3d12_generate_mipmaps(D3D12GraphicsCommandList cmd,
      d3d12_texture_t *texture, d3d12_video_t *d3d12)
{
   if (texture->desc.MipLevels > 1)
   {
      unsigned           i;
      D3D12PipelineState pipe = texture->box_mips
         ? d3d12_boxmip_pipe(d3d12) : NULL;
      if (!pipe)
         pipe                 = d3d12->mipmapgen_pipe;

      D3D12_RESOURCE_TRANSITION(cmd, texture->handle,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

      cmd->lpVtbl->SetComputeRootSignature(cmd, d3d12->desc.cs_rootSignature);
      cmd->lpVtbl->SetPipelineState(cmd, pipe);
      cmd->lpVtbl->SetComputeRootDescriptorTable(cmd, CS_ROOT_ID_TEXTURE_T, texture->gpu_descriptor[0]);

      for (i = 1; i < texture->desc.MipLevels; i++)
      {
         unsigned width  = (unsigned)(texture->desc.Width >> i);
         unsigned height = texture->desc.Height >> i;
         struct
         {
            uint32_t src_level;
            float    texel_size[2];
            uint32_t encode;
         } cbuffer;
         if (width == 0) width = 1;
         if (height == 0) height = 1;
         cbuffer.src_level    = i - 1;
         cbuffer.texel_size[0] = 1.0f / width;
         cbuffer.texel_size[1] = 1.0f / height;
         cbuffer.encode        = d3d12_srgb_mips(texture);

         {
            D3D12_RESOURCE_BARRIER barrier = { D3D12_RESOURCE_BARRIER_TYPE_TRANSITION };
            barrier.Transition.pResource   = texture->handle;
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            barrier.Transition.Subresource = i;
            cmd->lpVtbl->ResourceBarrier(cmd, 1, &barrier);
         }

         {
            UINT thread_group_count_x      = (width  + 0x7) >> 3;
            UINT thread_group_count_y      = (height + 0x7) >> 3;
            cmd->lpVtbl->SetComputeRootDescriptorTable(cmd, CS_ROOT_ID_UAV_T, texture->gpu_descriptor[i]);
            cmd->lpVtbl->SetComputeRoot32BitConstants(
                  cmd, CS_ROOT_ID_CONSTANTS, sizeof(cbuffer) / sizeof(uint32_t), &cbuffer, 0);
            cmd->lpVtbl->Dispatch(cmd, thread_group_count_x, thread_group_count_y, 1);
         }

         {
            D3D12_RESOURCE_BARRIER barrier = { D3D12_RESOURCE_BARRIER_TYPE_UAV };
            barrier.UAV.pResource          = texture->handle;
            cmd->lpVtbl->ResourceBarrier(cmd, 1, &barrier);
         }

         {
            D3D12_RESOURCE_BARRIER barrier = { D3D12_RESOURCE_BARRIER_TYPE_TRANSITION };
            barrier.Transition.pResource   = texture->handle;
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
            barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            barrier.Transition.Subresource = i;
            cmd->lpVtbl->ResourceBarrier(cmd, 1, &barrier);
         }
      }
      D3D12_RESOURCE_TRANSITION(cmd, texture->handle,
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   }
}

/* Copy @texture's pixels in from @upload_buffer laid out as @layout:
 * the texture's own upload buffer, or the driver's lent framebuffer.
 * @src_box, when given, is the part of that footprint to copy - a
 * window into a loan - and the texture is its size. */
static void d3d12_upload_texture_from(D3D12GraphicsCommandList cmd,
      d3d12_texture_t* texture, void *userdata,
      D3D12Resource upload_buffer,
      const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *layout,
      const D3D12_BOX *src_box)
{
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   d3d12_video_t* d3d12_ = (d3d12_video_t*)userdata;

   /* The copy goes into the command list of the frame being recorded,
    * which signals the next fence value at its end. */
   if (d3d12_)
      texture->upload_fence = d3d12_->queue.fenceValue + 1;

   src.pResource        = upload_buffer;
   src.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   src.PlacedFootprint  = *layout;

   dst.pResource        = texture->handle;
   dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   dst.SubresourceIndex = 0;

   D3D12_RESOURCE_TRANSITION(
         cmd,
         texture->handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_COPY_DEST);

   cmd->lpVtbl->CopyTextureRegion(cmd, &dst, 0, 0, 0, &src, src_box);

   D3D12_RESOURCE_TRANSITION(
         cmd,
         texture->handle,
         D3D12_RESOURCE_STATE_COPY_DEST,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

   d3d12_generate_mipmaps(cmd, texture, d3d12_);

   texture->dirty = false;
}

static void d3d12_planar_record(D3D12GraphicsCommandList cmd,
      d3d12_texture_t *texture, d3d12_video_t *d3d12);

static bool d3d12_media_pool_begin(d3d12_texture_t *t)
{
   d3d12_media_version_t *v;
   if (!t->media_borrowable || !t->handle
         || !t->cpu_descriptor[0].ptr || !t->gpu_descriptor[0].ptr
         || t->desc.MipLevels != 1 || t->srv_mapping)
      return false;
   if (t->media_versions) return true;
   if (t->planar && (!t->planar->cpu_uav.ptr || !t->planar->gpu_uav.ptr))
      return false;
#ifdef D3D12_FRAME_IMPORT
   if (t->import && (!t->import->cpu_uav.ptr || !t->import->gpu_uav.ptr))
      return false;
#endif
   t->media_versions = (d3d12_media_version_t**)calloc(
         GFX_MAX_FRAME_HISTORY + 2, sizeof(*t->media_versions));
   if (!t->media_versions) return false;
   if (!(v = (d3d12_media_version_t*)calloc(1, sizeof(*v))))
   {
      free(t->media_versions);t->media_versions = NULL;
      return false;
   }
   v->refs = 1;
   v->texture.desc = t->desc;
   v->texture.handle = t->handle;
   v->texture.cpu_descriptor[0] = t->cpu_descriptor[0];
   v->texture.gpu_descriptor[0] = t->gpu_descriptor[0];
   v->texture.srv_heap = t->srv_heap;
   v->texture.size_data = t->size_data;
   v->texture.media_storage_only = true;
   if (t->planar)
   {
      /* Transfer the existing level-zero UAV into the immutable version.
       * Its release follows the resource's fence, not the producer's close. */
      v->texture.media_compute = true;
      v->texture.cpu_descriptor[1] = t->planar->cpu_uav;
      v->texture.gpu_descriptor[1] = t->planar->gpu_uav;
      t->planar->cpu_uav.ptr = t->planar->gpu_uav.ptr = 0;
   }
#ifdef D3D12_FRAME_IMPORT
   else if (t->import)
   {
      v->texture.media_compute = true;
      v->texture.cpu_descriptor[1] = t->import->cpu_uav;
      v->texture.gpu_descriptor[1] = t->import->gpu_uav;
      t->import->cpu_uav.ptr = t->import->gpu_uav.ptr = 0;
   }
#endif
   t->media_versions[0] = t->media_version = v;
   t->media_version_count = 1;
   return true;
}

static bool d3d12_media_writable(d3d12_video_t *video, d3d12_texture_t *t)
{
   unsigned i;
   d3d12_media_version_t *v = NULL;
   for (i = 0; i < t->media_version_count; i++)
      if (t->media_versions[i]->refs == 1
#ifdef D3D12_FRAME_IMPORT
            && (!t->import || t->media_versions[i]->read_serial <= video->media_submit_serial)
#endif
         )
      {
         v = t->media_versions[i];
         break;
      }
   if (!v)
   {
      if (t->media_version_count == GFX_MAX_FRAME_HISTORY + 2
            || !(v = (d3d12_media_version_t*)calloc(1, sizeof(*v))))
         return false;
      v->refs = 1;
      v->texture.desc = t->desc;
      v->texture.srv_heap = t->srv_heap;
      v->texture.media_storage_only = true;
      v->texture.media_compute = t->planar != NULL
#ifdef D3D12_FRAME_IMPORT
         || t->import != NULL
#endif
         ;
      d3d12_init_texture(video->device, &v->texture);
      if (!v->texture.handle || !v->texture.cpu_descriptor[0].ptr
            || (v->texture.media_compute && !v->texture.cpu_descriptor[1].ptr)
            || v->texture.desc.Format != t->desc.Format)
      {
         d3d12_media_version_release(video, v);
         return false;
      }
      t->media_versions[t->media_version_count++] = v;
   }
   t->media_version = v;
   t->handle = v->texture.handle;
   t->cpu_descriptor[0] = v->texture.cpu_descriptor[0];
   t->gpu_descriptor[0] = v->texture.gpu_descriptor[0];
   return true;
}

static void d3d12_media_read_texture(d3d12_video_t *video,
      d3d12_texture_t *texture)
{
   if (texture->media_version)
      texture->media_version->read_serial = video->media_submit_serial + 1;
}

static void d3d12_upload_texture(D3D12GraphicsCommandList cmd,
      d3d12_texture_t* texture, void *userdata)
{
   unsigned k = texture->pending;
   if (texture->media_versions && (!userdata
         || !d3d12_media_writable((d3d12_video_t*)userdata, texture)))
      return;
   texture->media_history.copies = 0;
   if (texture->planar && userdata)
   {
      d3d12_planar_record(cmd, texture, (d3d12_video_t*)userdata);
      return;
   }
   d3d12_upload_texture_from(cmd, texture, userdata,
         k ? texture->upload_buffer2 : texture->upload_buffer,
         &texture->layout, NULL);
   texture->lend_fence[k] = texture->upload_fence;
}

static void d3d12_menu_upload(D3D12GraphicsCommandList cmd,
      d3d12_video_t *d3d12)
{
   if (d3d12->menu.upload)
   {
      unsigned slot = d3d12->menu.upload - 1;
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout = d3d12->menu.texture.layout;
      unsigned bpp = d3d12->menu.source_format == DXGI_FORMAT_B8G8R8A8_UNORM ? 4 : 2;
      unsigned pitch = (unsigned)d3d12->menu.texture.desc.Width * bpp;
      layout.Offset = 0;
      layout.Footprint.RowPitch = (pitch + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1)
         & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
      d3d12_upload_texture_from(cmd, &d3d12->menu.texture, d3d12,
            d3d12->frame_mem[slot].buffer, &layout, NULL);
      d3d12->frame_mem[slot].fence = d3d12->menu.texture.upload_fence;
      d3d12->frame_mem[slot].pending = false;
      d3d12->menu.upload = 0;
   }
   else
      d3d12_upload_texture(cmd, &d3d12->menu.texture, d3d12);
}

#define D3D12_FRAME_MAPPING_2101010 D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(2, 1, 0, 5)

static void d3d12_frame_mapping(D3D12Device device,
      d3d12_texture_t *texture, bool software)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC desc;
   UINT mapping = software && texture->desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM
      ? D3D12_FRAME_MAPPING_2101010 : 0;
   if (texture->srv_mapping == mapping)
      return;
   texture->srv_mapping = mapping;
   if (!texture->handle)
      return;
   desc.Format = texture->desc.Format;
   desc.Shader4ComponentMapping = mapping
      ? mapping : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
   desc.Texture2D.MostDetailedMip = 0;
   desc.Texture2D.MipLevels = texture->desc.MipLevels;
   desc.Texture2D.PlaneSlice = 0;
   desc.Texture2D.ResourceMinLODClamp = 0.0f;
   device->lpVtbl->CreateShaderResourceView(device, texture->handle,
         &desc, texture->cpu_descriptor[0]);
}

/* d3d12_frame_mapping() for a frame's texture, whose view a frame in
 * flight may still read: a view that changes then takes a slot of its
 * own, and the old goes behind the frame being recorded */
static void d3d12_frame_remap(d3d12_video_t *d3d12,
      d3d12_texture_t *texture, bool software)
{
   UINT mapping = software && texture->desc.Format == DXGI_FORMAT_R10G10B10A2_UNORM
      ? D3D12_FRAME_MAPPING_2101010 : 0;
   if (     texture->srv_mapping != mapping && texture->handle
         && texture->srv_heap && d3d12_queue_busy(d3d12))
   {
      d3d12_descriptor_heap_t *heap = texture->srv_heap;
      d3d12_texture_t *old          = (d3d12_texture_t*)calloc(1, sizeof(*old));
      D3D12_CPU_DESCRIPTOR_HANDLE slot;
      slot.ptr = 0;
      if (old)
         slot = d3d12_descriptor_heap_slot_alloc(heap);
      if (slot.ptr)
      {
         /* The old view alone, released with a reference of its own */
         AddRef(texture->handle);
         old->handle            = texture->handle;
         old->srv_heap          = heap;
         old->desc.MipLevels    = 1;
         old->cpu_descriptor[0] = texture->cpu_descriptor[0];
         d3d12_retire(d3d12, old, NULL, d3d12->queue.fenceValue + 1);
         texture->cpu_descriptor[0]     = slot;
         texture->gpu_descriptor[0].ptr = slot.ptr - heap->cpu.ptr
            + heap->gpu.ptr;
      }
      else
      {
         free(old);
         d3d12_queue_settle(d3d12);
      }
   }
   d3d12_frame_mapping(d3d12->device, texture, software);
}

static void d3d12_update_texture_into(
      int              width,
      int              height,
      int              pitch,
      DXGI_FORMAT      format,
      const void*      data,
      d3d12_texture_t* texture,
      ID3D12Resource  *resource)
{
   uint8_t *dst;
   D3D12_RANGE read_range;
   DXGI_FORMAT target_format = texture->desc.Format;

   if (!data || !resource)
      return;

   /* When pitch is 0, compute it from width and format bpp.
    * Some cores pass pitch=0 expecting the driver to infer it. */
   if (pitch == 0)
   {
      switch (format)
      {
         case DXGI_FORMAT_B8G8R8X8_UNORM:
         case DXGI_FORMAT_B8G8R8A8_UNORM:
         case DXGI_FORMAT_R8G8B8A8_UNORM:
         case DXGI_FORMAT_R10G10B10A2_UNORM:
            pitch = width * 4;
            break;
         case DXGI_FORMAT_R16G16B16A16_FLOAT:
            pitch = width * 8;
            break;
         case DXGI_FORMAT_B5G6R5_UNORM:
            pitch = width * 2;
            break;
         default:
            /* A4R4G4B4 and other 16-bit formats */
            pitch = width * 2;
            break;
      }
   }

   read_range.Begin         = 0;
   read_range.End           = 0;
   if (FAILED(resource->lpVtbl->Map(resource, 0, &read_range, (void**)&dst))
         || !dst)
      return;
   if (     format == DXGI_FORMAT_R10G10B10A2_UNORM
         && target_format == format
         && texture->srv_mapping == D3D12_FRAME_MAPPING_2101010)
      format = target_format = DXGI_FORMAT_R8G8B8A8_UNORM;
   dxgi_copy(width, height, format, pitch, data, target_format,
         texture->layout.Footprint.RowPitch, dst + texture->layout.Offset);
   resource->lpVtbl->Unmap(resource, 0, NULL);
   texture->dirty           = true;
}

static void d3d12_update_texture(
      int              width,
      int              height,
      int              pitch,
      DXGI_FORMAT      format,
      const void*      data,
      d3d12_texture_t* texture)
{
   d3d12_update_texture_into(width, height, pitch, format, data, texture,
         (ID3D12Resource*)texture->upload_buffer);
}

/*
 * DISPLAY DRIVER
 */

/* The pipe for the render target now bound: a pipe's RTVFormats must be
 * its target's. An R10G10B10A2 target is the HDR10 swapchain (or a
 * 10-bit SDR one), whose pipes are the _hdr set made for the
 * swapchain's format; an R16G16B16A16_FLOAT target is the UI layer the
 * menu is drawn into under HDR, or the scRGB swapchain, whose pipes are
 * the _f16 set; anything else takes the SDR pipe. */
static D3D12PipelineState d3d12_rt_pipe(const d3d12_video_t *d3d12,
      D3D12PipelineState sdr, D3D12PipelineState hdr,
      D3D12PipelineState f16)
{
#ifdef HAVE_DXGI_HDR
   if (d3d12->chain.current_rt_format == DXGI_FORMAT_R16G16B16A16_FLOAT)
      return f16 ? f16 : hdr;
   if (d3d12->chain.current_rt_format == DXGI_FORMAT_R10G10B10A2_UNORM)
      return hdr;
#endif
   return sdr;
}

static D3D12PipelineState d3d12_music_pipeline(const d3d12_video_t *d3d12)
{
#ifdef HAVE_DXGI_HDR
   return d3d12_rt_pipe(d3d12, d3d12->music_pipe,
         d3d12->music_pipe_hdr, d3d12->music_pipe_f16);
#else
   return d3d12->music_pipe;
#endif
}

static void gfx_display_d3d12_blend_begin(void *data)
{
   d3d12_video_t* d3d12         = (d3d12_video_t*)data;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;

#ifdef HAVE_DXGI_HDR
   d3d12->sprites.pipe = d3d12_rt_pipe(d3d12, d3d12->sprites.pipe_blend,
         d3d12->sprites.pipe_blend_hdr, d3d12->sprites.pipe_blend_f16);
#else
   d3d12->sprites.pipe = d3d12->sprites.pipe_blend;
#endif
   cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);
}

static void gfx_display_d3d12_blend_end(void *data)
{
   d3d12_video_t* d3d12         = (d3d12_video_t*)data;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
#ifdef HAVE_DXGI_HDR
   d3d12->sprites.pipe = d3d12_rt_pipe(d3d12, d3d12->sprites.pipe_noblend,
         d3d12->sprites.pipe_noblend_hdr, d3d12->sprites.pipe_noblend_f16);
#else
   d3d12->sprites.pipe = d3d12->sprites.pipe_noblend;
#endif
   cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);
}

/* @desc, its stages set, made whole and into a pipeline */
static void d3d12_create_pipeline(D3D12Device device,
      D3D12_GRAPHICS_PIPELINE_STATE_DESC *desc, D3D12PipelineState *out)
{
   desc->SampleMask               = UINT_MAX;
   desc->RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
   desc->RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
   desc->NumRenderTargets         = 1;
   desc->SampleDesc.Count         = 1;

   device->lpVtbl->CreateGraphicsPipelineState(device, desc, uuidof(ID3D12PipelineState), (void**)out);
}

static void d3d12_init_pipeline(
      D3D12Device                         device,
      D3DBlob                             vs_code,
      D3DBlob                             ps_code,
      D3DBlob                             gs_code,
      D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
      D3D12PipelineState*                 out);

/* The pipes made for one target format go when another is drawn into */
static void d3d12_effects_release_pipes(d3d12_video_t *d3d12)
{
   unsigned i;
   for (i = 0; i < d3d12->effect_count; i++)
   {
      Release(d3d12->effects[i].pipe);
      d3d12->effects[i].pipe  = NULL;
      d3d12->effects[i].tried = false;
   }
}

/* An effect's pipe for the target bound now, made from its bytecode
 * when it has none for it; NULL when it cannot be had, and the effect
 * is not drawn. One that will not build is not tried again until the
 * target or the driver changes. */
static D3D12PipelineState d3d12_effect_pipe(d3d12_video_t *d3d12,
      struct d3d12_effect *fx)
{
   static const D3D12_INPUT_ELEMENT_DESC mesh_desc[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
   };
   static const D3D12_INPUT_ELEMENT_DESC quad_desc[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, position),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, texcoord),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
   };
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
   bool glow                = d3d12->bloom.active;
   D3D12PipelineState *out  = glow ? &fx->glow : &fx->pipe;
   bool *tried              = glow ? &fx->glow_tried : &fx->tried;
#ifdef HAVE_DXGI_HDR
   /* An effect is drawn into the target bound now - under HDR the FP16
    * UI layer, not the swapchain the descriptor was made for - and a
    * pipe must be made for its target's format: those made for another
    * go, and are made again from the bytecode as they are drawn. */
   if (     d3d12->chain.current_rt_format != DXGI_FORMAT_UNKNOWN
         && d3d12->chain.current_rt_format != d3d12->effect_rt_format)
   {
      d3d12_effects_release_pipes(d3d12);
      d3d12->effect_rt_format = d3d12->chain.current_rt_format;
   }
#endif
   if (*out)
      return *out;
   if (*tried || !d3d12->effect_desc_valid)
      return NULL;
   *tried = true;

   desc                       = d3d12->effect_desc;
#ifdef HAVE_DXGI_HDR
   if (d3d12->effect_rt_format != DXGI_FORMAT_UNKNOWN)
      desc.RTVFormats[0]      = d3d12->effect_rt_format;
#endif
   if (glow)
      desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
   desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   if (fx->flags & (GFX_EFFECT_BLEND_ADD | GFX_EFFECT_BLEND_SCREEN))
   {
      desc.BlendState.RenderTarget[0].SrcBlend  =
         (fx->flags & GFX_EFFECT_BLEND_ADD)
         ? D3D12_BLEND_ONE : D3D12_BLEND_DEST_COLOR;
      desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
   }
   else
   {
      /* Standard alpha blending: the simple ribbon's multiplicative
       * blend would make white snowflakes vanish against coloured
       * backgrounds. Alpha accumulates as coverage, as every UI draw's
       * does (d3d12_blend_enable_desc): the HDR UI layer is composited
       * by it, and a flake must not lower it. */
      desc.BlendState.RenderTarget[0].SrcBlend       = D3D12_BLEND_SRC_ALPHA;
      desc.BlendState.RenderTarget[0].DestBlend      = D3D12_BLEND_INV_SRC_ALPHA;
      desc.BlendState.RenderTarget[0].BlendOp        = D3D12_BLEND_OP_ADD;
      desc.BlendState.RenderTarget[0].SrcBlendAlpha  = D3D12_BLEND_ONE;
      desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
      desc.BlendState.RenderTarget[0].BlendOpAlpha   = D3D12_BLEND_OP_ADD;
   }
   if (fx->flags & GFX_EFFECT_MESH)
   {
      desc.InputLayout.pInputElementDescs = mesh_desc;
      desc.InputLayout.NumElements        = countof(mesh_desc);
   }
   else
   {
      desc.InputLayout.pInputElementDescs = quad_desc;
      desc.InputLayout.NumElements        = countof(quad_desc);
   }
   d3d12_init_pipeline(d3d12->device, fx->vs, fx->ps, NULL, &desc, out);
   return *out;
}

static bool d3d12_builtin_shader(d3d12_video_t *d3d12,
      const char *program, const char *entry,
      const char *profile, D3DBlob *out)
{
   D3D12_FEATURE_DATA_SHADER_MODEL model;
   char native_profile[7];
   model.HighestShaderModel = D3D_SHADER_MODEL_6_0;
   memcpy(native_profile, profile, sizeof(native_profile));
   if (SUCCEEDED(d3d12->device->lpVtbl->CheckFeatureSupport(d3d12->device,
            D3D12_FEATURE_SHADER_MODEL, &model, sizeof(model)))
         && model.HighestShaderModel >= D3D_SHADER_MODEL_6_0)
      native_profile[3] = '6';
   return d3d_builtin_shader_named(program, entry, native_profile, out);
}

static void *gfx_display_d3d12_effect_install(void *data,
      const gfx_display_effect_desc_t *desc)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   struct d3d12_effect *fx;
   if (     !d3d12 || !desc || !desc->d3d_program
         || d3d12->effect_count >= countof(d3d12->effects))
      return NULL;
   fx   = &d3d12->effects[d3d12->effect_count];
   memset(fx, 0, sizeof(*fx));
   if (     !d3d12_builtin_shader(d3d12, desc->d3d_program, "VSMain", "vs_5_0", &fx->vs)
         || !d3d12_builtin_shader(d3d12, desc->d3d_program, "PSMain", "ps_5_0", &fx->ps))
   {
      Release(fx->vs);
      Release(fx->ps);
      return NULL;
   }
   fx->flags = desc->flags;
   d3d12->effect_count++;
   /* Its pipe for the target now, rather than when first drawn */
   if (!d3d12->bloom.active)
      d3d12_effect_pipe(d3d12, fx);
   return fx;
}

static unsigned d3d12_viewer_output_mode(const d3d12_filter_chain_t *chain)
{
   enum glslang_format format = SLANG_FORMAT_UNKNOWN;
   const pass_semantics_t *last;
   if (!chain->shader_preset || !chain->shader_preset->passes) return 0;
   last = &chain->pass[chain->shader_preset->passes - 1].semantics;
   if (last->explicit_format) format = last->format;
   format = glslang_hdr_output_encoding(chain->shader_preset, format);
   return format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32 ? 1
      : format == SLANG_FORMAT_R16G16B16A16_SFLOAT ? 2 : 0;
}

#ifdef HAVE_DXGI_HDR
static D3D12PipelineState d3d12_media_sprite_pipe(d3d12_video_t *d3d12,
      const d3d12_texture_t *texture)
{
   bool viewer = d3d12->media_shader_chain
      && texture == d3d12->media_shader_chain->final;
   unsigned mode = viewer ? d3d12_viewer_output_mode(d3d12->media_shader_chain)
      : texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2 : 0;
   return mode == 1
      ? d3d12_rt_pipe(d3d12, NULL, d3d12->sprites.pipe_pq_hdr,
            d3d12->sprites.pipe_pq_f16)
      : mode == 2
      ? d3d12_rt_pipe(d3d12, NULL, d3d12->sprites.pipe_linear_hdr,
            d3d12->sprites.pipe_linear_f16) : NULL;
}
#endif

/* DrawInstanced records a reference, not a copy. Never wrap onto
 * sprites already referenced by this frame's command list. Keep the
 * previous upload buffer alive through submission, including the other
 * slot, and bind the replacement only for subsequent draws. */
static bool d3d12_sprite_grow(d3d12_video_t *d3d12, unsigned capacity)
{
   D3D12Resource buffer = NULL;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   struct d3d12_retired old = {0};
   UINT bytes = (UINT)(capacity * D3D12_FRAMES * sizeof(d3d12_sprite_t));
   D3D12_GPU_VIRTUAL_ADDRESS address = d3d12_create_buffer(
         d3d12->device, D3D12_HEAP_TYPE_UPLOAD, bytes, &buffer);
   old.object = (IUnknown*)d3d12->sprites.vbo;
   old.fence  = d3d12->queue.fenceValue + 1;
   if (!address || !d3d12_retired_push(d3d12, &old))
   {
      Release(buffer);
      return false;
   }
   d3d12->sprites.vbo = buffer;
   d3d12->sprites.vbo_view.BufferLocation = address;
   d3d12->sprites.vbo_view.SizeInBytes = bytes;
   d3d12->sprites.capacity = (int)capacity;
   d3d12->sprites.offset = D3D12_SPRITES_BASE(d3d12);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
   return true;
}

static bool d3d12_sprite_reserve(d3d12_video_t *d3d12, size_t count)
{
   unsigned capacity = d3d12->sprites.capacity;
   if (count <= (size_t)(D3D12_SPRITES_END(d3d12) - d3d12->sprites.offset))
      return true;
   do
   {
      if (!capacity || capacity > UINT_MAX / D3D12_FRAMES / sizeof(d3d12_sprite_t) / 2)
         return false;
      capacity *= 2;
   } while (capacity < count);
   return d3d12_sprite_grow(d3d12, capacity);
}

static void gfx_display_d3d12_draw(gfx_display_ctx_draw_t *draw,
      void *data, unsigned video_dims)
{
   D3D12GraphicsCommandList cmd;
   D3D12PipelineState effect;
   int vertex_count     = 1;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
#ifdef HAVE_DXGI_HDR
   bool linear          = false;
#endif

   if (!d3d12 || !draw)
      return;

   cmd                  = d3d12->queue.cmd;

   switch (draw->effect ? 1 : 0)
   {
      case 1:
         /* Made by the pipeline call before this, or not at all */
         effect = d3d12->bloom.active
            ? ((struct d3d12_effect*)draw->effect)->glow
            : ((struct d3d12_effect*)draw->effect)->pipe;
         if (!effect)
            return;
         cmd->lpVtbl->SetPipelineState(cmd, effect);
         cmd->lpVtbl->DrawInstanced(cmd, draw->coords->vertices, 1, 0, 0);
         cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);
         cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
         cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
         return;
   }

   if (draw->coords->vertex && draw->coords->tex_coord && draw->coords->color)
      vertex_count = draw->coords->vertices;

   if (   (!(d3d12->flags & D3D12_ST_FLAG_SPRITES_ENABLE))
         || !d3d12_sprite_reserve(d3d12, vertex_count))
      return;

   {
      d3d12_sprite_t* sprite;
      D3D12_RANGE range;
      range.Begin           = 0;
      range.End             = 0;
      sprite = NULL;
      if (FAILED(D3D12Map(d3d12->sprites.vbo, 0, &range, (void**)&sprite))
            || !sprite)
         return;
      sprite += d3d12->sprites.offset;

      if (vertex_count == 1)
      {

         sprite->pos.x    = VIDEO_POS_X(draw->pos)      / (float)d3d12->chain.viewport.Width;
         sprite->pos.y    =
            (float)VIDEO_POS_FLIP_Y(d3d12->chain.viewport.Height, draw->pos, draw->dims) /
            (float)d3d12->chain.viewport.Height;
         sprite->pos.w    = VIDEO_SCALE_W(draw->dims)  / (float)d3d12->chain.viewport.Width;
         sprite->pos.h    = VIDEO_SCALE_H(draw->dims) / (float)d3d12->chain.viewport.Height;

         sprite->coords.u = 0.0f;
         sprite->coords.v = 0.0f;
         sprite->coords.w = 1.0f;
         sprite->coords.h = 1.0f;

         if (draw->scale_factor)
            sprite->params.scaling = draw->scale_factor;
         else
            sprite->params.scaling = 1.0f;

         sprite->params.rotation   = draw->rotation;

         if (draw->coords && draw->coords->color)
         {
            sprite->colors[3]      = DXGI_COLOR_RGBA(
                  0xFF * draw->coords->color[0],  0xFF * draw->coords->color[1],
                  0xFF * draw->coords->color[2],  0xFF * draw->coords->color[3]);
            sprite->colors[2]      = DXGI_COLOR_RGBA(
                  0xFF * draw->coords->color[4],  0xFF * draw->coords->color[5],
                  0xFF * draw->coords->color[6],  0xFF * draw->coords->color[7]);
            sprite->colors[1]      = DXGI_COLOR_RGBA(
                  0xFF * draw->coords->color[8],  0xFF * draw->coords->color[9],
                  0xFF * draw->coords->color[10], 0xFF * draw->coords->color[11]);
            sprite->colors[0]      = DXGI_COLOR_RGBA(
                  0xFF * draw->coords->color[12], 0xFF * draw->coords->color[13],
                  0xFF * draw->coords->color[14], 0xFF * draw->coords->color[15]);
         }
      }
      else
      {
         int          i;
         const float* vertex    = draw->coords->vertex;
         const float* tex_coord = draw->coords->tex_coord;
         const float* color     = draw->coords->color;

         for (i = 0; i < vertex_count; i++)
         {
            d3d12_vertex_t* v = (d3d12_vertex_t*)sprite;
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

#ifdef HAVE_DXGI_HDR
         cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
               d3d12->pipes[VIDEO_SHADER_STOCK_BLEND], d3d12->pipes[VIDEO_SHADER_STOCK_BLEND_HDR], d3d12->sprites.pipe_stock_blend_f16));
#else
         cmd->lpVtbl->SetPipelineState(cmd, d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);
#endif
         cmd->lpVtbl->IASetPrimitiveTopology(cmd,
               D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      }

      range.Begin = d3d12->sprites.offset * sizeof(*sprite);
      range.End   = (d3d12->sprites.offset + vertex_count) * sizeof(*sprite);
      D3D12Unmap(d3d12->sprites.vbo, 0, &range);
   }

   {
      d3d12_texture_t* texture = draw->texture
         ? (d3d12_texture_t*)draw->texture : &d3d12->sprites.white;
      if (texture->dirty)
      {
         d3d12_upload_texture(cmd, texture, d3d12);

         if (vertex_count > 1)
         {
#ifdef HAVE_DXGI_HDR
            cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
                  d3d12->pipes[VIDEO_SHADER_STOCK_BLEND], d3d12->pipes[VIDEO_SHADER_STOCK_BLEND_HDR], d3d12->sprites.pipe_stock_blend_f16));
#else
            cmd->lpVtbl->SetPipelineState(cmd, d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);
#endif
         }
         else
            cmd->lpVtbl->SetPipelineState(cmd,
                  (D3D12PipelineState)d3d12->sprites.pipe);
      }
      d3d12_media_read_texture(d3d12, texture);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T, texture->gpu_descriptor[0]);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T, texture->sampler);
#ifdef HAVE_DXGI_HDR
      if (vertex_count == 1 && (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE))
      {
         D3D12PipelineState pipe = d3d12_media_sprite_pipe(d3d12, texture);
         if (pipe)
         {
            cmd->lpVtbl->SetPipelineState(cmd, pipe);
            linear = true;
         }
      }
#endif
   }

   if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC && vertex_count == 1)
   {
#ifdef HAVE_DXGI_HDR
      D3D12PipelineState plastic = d3d12_rt_pipe(d3d12,
            d3d12->sprites.pipe_plastic, d3d12->sprites.pipe_plastic_hdr,
            d3d12->sprites.pipe_plastic_f16);
#else
      D3D12PipelineState plastic = d3d12->sprites.pipe_plastic;
#endif
      if (plastic)
         cmd->lpVtbl->SetPipelineState(cmd, plastic);
   }

   cmd->lpVtbl->DrawInstanced(cmd, vertex_count, 1, d3d12->sprites.offset, 0);
   d3d12->sprites.offset += vertex_count;
   if (draw->pipeline_id == VIDEO_SHADER_XMB_PLASTIC && vertex_count == 1)
      cmd->lpVtbl->SetPipelineState(cmd,
            (D3D12PipelineState)d3d12->sprites.pipe);
#ifdef HAVE_DXGI_HDR
   if (linear)
      cmd->lpVtbl->SetPipelineState(cmd,
            (D3D12PipelineState)d3d12->sprites.pipe);
#endif

   if (vertex_count > 1)
   {
      cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);
      cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
   }
}

/* The slot whose buffer holds @mesh's vertices, made the first time it
 * is drawn. A slot that gives way to it is retired until the GPU has
 * finished the frame being recorded; -1 when there is no slot to be had
 * this frame, and the effect is not drawn. */
static int d3d12_mesh_slot(d3d12_video_t *d3d12,
      const gfx_display_mesh_t *mesh)
{
   D3D12_RANGE read_range;
   void *mapped    = NULL;
   uint64_t oldest = (uint64_t)-1;
   UINT64 done     = d3d12->queue.fence->lpVtbl->GetCompletedValue(
         d3d12->queue.fence);
   int slot        = -1;
   unsigned i, kept;

   for (i = 0, kept = 0; i < d3d12->meshes_retired_count; i++)
   {
      if (done >= d3d12->meshes_retired[i].fence)
         Release(d3d12->meshes_retired[i].vbo);
      else
         d3d12->meshes_retired[kept++] = d3d12->meshes_retired[i];
   }
   d3d12->meshes_retired_count = kept;

   for (i = 0; i < ARRAY_SIZE(d3d12->meshes); i++)
   {
      if (d3d12->meshes[i].vbo && d3d12->meshes[i].id == mesh->id)
         return (int)i;
      if (!d3d12->meshes[i].vbo)
      {
         if (slot < 0 || d3d12->meshes[slot].vbo)
            slot = (int)i;
      }
      else if ((slot < 0 || d3d12->meshes[slot].vbo)
            && d3d12->meshes[i].last_draw < oldest)
      {
         oldest = d3d12->meshes[i].last_draw;
         slot   = (int)i;
      }
   }
   if (slot < 0)
      return -1;
   if (d3d12->meshes[slot].vbo)
   {
      if (d3d12->meshes_retired_count >= ARRAY_SIZE(d3d12->meshes_retired))
         return -1;
      /* This frame's command list may already name it; it signals the
       * next fence value when it is done */
      d3d12->meshes_retired[d3d12->meshes_retired_count].vbo   =
         d3d12->meshes[slot].vbo;
      d3d12->meshes_retired[d3d12->meshes_retired_count].fence =
         d3d12->queue.fenceValue + 1;
      d3d12->meshes_retired_count++;
      d3d12->meshes[slot].vbo = NULL;
      d3d12->meshes[slot].id  = 0;
   }

   /* Vertices, then any indices, in the one upload buffer */
   d3d12->meshes[slot].view.StrideInBytes  = sizeof(gfx_display_mesh_vertex_t);
   d3d12->meshes[slot].view.SizeInBytes    = mesh->vertex_count
      * sizeof(gfx_display_mesh_vertex_t);
   d3d12->meshes[slot].ibo_view.SizeInBytes = mesh->index_count
      * sizeof(uint16_t);
   d3d12->meshes[slot].ibo_view.Format      = DXGI_FORMAT_R16_UINT;
   d3d12->meshes[slot].view.BufferLocation = d3d12_create_buffer(
         d3d12->device, d3d12->cpu_write_heap,
         d3d12->meshes[slot].view.SizeInBytes
         + d3d12->meshes[slot].ibo_view.SizeInBytes,
         &d3d12->meshes[slot].vbo);
   d3d12->meshes[slot].ibo_view.BufferLocation =
      d3d12->meshes[slot].view.BufferLocation
      + d3d12->meshes[slot].view.SizeInBytes;
   if (!d3d12->meshes[slot].vbo)
      return -1;
   read_range.Begin = 0;
   read_range.End   = 0;
   if (FAILED(D3D12Map(d3d12->meshes[slot].vbo, 0, &read_range, &mapped))
         || !mapped)
   {
      Release(d3d12->meshes[slot].vbo);
      return -1;
   }
   memcpy(mapped, mesh->vertices, d3d12->meshes[slot].view.SizeInBytes);
   if (mesh->indices)
      memcpy((uint8_t*)mapped + d3d12->meshes[slot].view.SizeInBytes,
            mesh->indices, d3d12->meshes[slot].ibo_view.SizeInBytes);
   D3D12Unmap(d3d12->meshes[slot].vbo, 0, NULL);
   d3d12->meshes[slot].id = mesh->id;
   return slot;
}

/* The next of the mesh constant slots, unless the GPU may still read it:
 * each is tagged with the fence value of the frame that used it, and
 * the ring is not waited on - a draw that finds the next slot busy is
 * streamed instead */
static bool d3d12_mesh_cb_slot(d3d12_video_t *d3d12, unsigned *slot)
{
   UINT64 done = d3d12->queue.fence->lpVtbl->GetCompletedValue(
         d3d12->queue.fence);
   unsigned s  = d3d12->mesh_cb_next;
   if (d3d12->mesh_cb_fence[s] > done)
      return false;
   d3d12->mesh_cb_fence[s] = d3d12->queue.fenceValue + 1;
   d3d12->mesh_cb_next     = (s + 1) % D3D12_MESH_CB_SLOTS;
   *slot                   = s;
   return true;
}

/* Only completed upload stores may be rewritten or grown. Busy stores
 * decline the lend; the ordinary display streamer remains the fallback. */
static int d3d12_mesh_stream_fill(d3d12_video_t *d3d12,
      const gfx_display_mesh_t *mesh)
{
   const gfx_display_mesh_stream_t *stream = (const gfx_display_mesh_stream_t*)mesh->vertices;
   UINT64 done = d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence);
   unsigned i, capacity = gfx_display_mesh_stream_capacity_for(mesh->vertex_count);
   if (!capacity) return -1;
   for (i = 0; i < ARRAY_SIZE(d3d12->mesh_stream); i++)
   {
      if (d3d12->mesh_stream[i].fence > done) continue;
      if (d3d12->mesh_stream[i].capacity < mesh->vertex_count)
      {
         D3D12Resource buffer = NULL;
         D3D12_RANGE read_range = { 0, 0 };
         void *mapped = NULL;
         D3D12_GPU_VIRTUAL_ADDRESS address = d3d12_create_buffer(d3d12->device,
               d3d12->cpu_write_heap, (UINT64)capacity * sizeof(gfx_display_mesh_vertex_t), &buffer);
         if (!buffer) return -1;
         if (FAILED(D3D12Map(buffer, 0, &read_range, &mapped)) || !mapped)
         {
            Release(buffer);
            return -1;
         }
         Release(d3d12->mesh_stream[i].buffer);
         d3d12->mesh_stream[i].buffer = buffer;
         d3d12->mesh_stream[i].mapped = (gfx_display_mesh_vertex_t*)mapped;
         d3d12->mesh_stream[i].capacity = capacity;
         d3d12->mesh_stream[i].view.BufferLocation = address;
         d3d12->mesh_stream[i].view.StrideInBytes = sizeof(gfx_display_mesh_vertex_t);
      }
      if (!gfx_display_mesh_stream_fill(stream, mesh->vertex_count,
               d3d12->mesh_stream[i].mapped)) return -1;
      d3d12->mesh_stream[i].view.SizeInBytes = mesh->vertex_count * sizeof(gfx_display_mesh_vertex_t);
      d3d12->mesh_stream[i].fence = d3d12->queue.fenceValue + 1;
      return (int)i;
   }
   return -1;
}

static bool gfx_display_d3d12_mesh_draw_static(void *data, unsigned video_dims,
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
   D3D12GraphicsCommandList cmd;
   d3d12_video_t *d3d12  = (d3d12_video_t*)data;
   d3d12_texture_t *tex;
   unsigned cb;
   int slot;
   D3D12_VERTEX_BUFFER_VIEW *view;
   D3D12PipelineState pipeline;

   (void)video_dims;
   if (!d3d12 || !mesh || !d3d12->mesh_pipe || !d3d12->mesh_cb_mapped)
      return false;
   pipeline = mesh->music ? d3d12_music_pipeline(d3d12) : d3d12->mesh_pipe;
   if (!pipeline) return false;
   tex = texture ? (d3d12_texture_t*)texture : &d3d12->sprites.white;
#ifdef HAVE_DXGI_HDR
   /* Only music has target-format HDR pipelines. */
   if (     !mesh->music
         && ((d3d12->chain.current_rt_format == DXGI_FORMAT_R10G10B10A2_UNORM)
         || (d3d12->chain.current_rt_format == DXGI_FORMAT_R16G16B16A16_FLOAT)))
      return false;
#endif
   if (!d3d12_mesh_cb_slot(d3d12, &cb)) return false;
   if (!mesh->id)
   {
      if ((slot = d3d12_mesh_stream_fill(d3d12, mesh)) < 0) return false;
      view = &d3d12->mesh_stream[slot].view;
   }
   else
   {
      if ((slot = d3d12_mesh_slot(d3d12, mesh)) < 0) return false;
      d3d12->meshes[slot].last_draw = ++d3d12->mesh_draws;
      view = &d3d12->meshes[slot].view;
   }
   cmd = d3d12->queue.cmd;

   /* Through the same MVP the quads go through, so the display's 0..1
    * space lands where theirs does */
   ubo = (struct mesh_ubo*)(d3d12->mesh_cb_mapped
         + (size_t)cb * D3D12_MESH_CB_SIZE);
   video_mvp_unit_mesh(ubo->mvp.data, mvp, 0);
   memcpy(ubo->tint, tint, sizeof(ubo->tint));
   memset(ubo->music, 0, sizeof(ubo->music));
   if (mesh->music)
   {
      memcpy(ubo->music, mesh->music, sizeof(ubo->music));
      ubo->music[7] = tex->desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? 1.0f : 0.0f;
   }

   if (tex->dirty)
      d3d12_upload_texture(cmd, tex, d3d12);
   if (mesh->music) D3D12_RESOURCE_TRANSITION(cmd, tex->handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
   cmd->lpVtbl->SetPipelineState(cmd, pipeline);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
         d3d12->mesh_cb_va + (D3D12_GPU_VIRTUAL_ADDRESS)cb * D3D12_MESH_CB_SIZE);
   d3d12_media_read_texture(d3d12, tex);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
         tex->gpu_descriptor[0]);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
         tex->sampler);
   cmd->lpVtbl->IASetPrimitiveTopology(cmd,
         mesh->topology == GFX_MESH_TRIANGLE_STRIP
         ? D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP
         : D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, view);
   if (mesh->id && mesh->indices)
   {
      cmd->lpVtbl->IASetIndexBuffer(cmd, &d3d12->meshes[slot].ibo_view);
      cmd->lpVtbl->DrawIndexedInstanced(cmd, mesh->index_count, 1, 0, 0, 0);
   }
   else
      cmd->lpVtbl->DrawInstanced(cmd, mesh->vertex_count, 1, 0, 0);

   if (mesh->music) D3D12_RESOURCE_TRANSITION(cmd, tex->handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   /* Back to what the quads after this one draw with */
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot));
   cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);
   cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
   return true;
}
static bool gfx_display_d3d12_mesh_draw(void *data, unsigned video_dims,
      const gfx_display_mesh_t *mesh, const float *mvp,
      uintptr_t texture, const float *tint)
{
   if (!mesh) return false;
   return gfx_display_d3d12_mesh_draw_static(data, video_dims, mesh, mvp, texture, tint);
}


static void gfx_display_d3d12_draw_pipeline(gfx_display_ctx_draw_t *draw,
      gfx_display_t *p_disp,
      void *data, unsigned video_dims)
{
   D3D12GraphicsCommandList cmd;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   struct d3d12_effect *fx;

   if (!d3d12 || !draw || !(fx = (struct d3d12_effect*)draw->effect))
      return;

   /* Before anything is bound for it */
   if (!d3d12_effect_pipe(d3d12, fx))
      return;
   cmd                  = d3d12->queue.cmd;

   if (fx->flags & GFX_EFFECT_MESH)
   {
      /* From the mesh's own buffer, its position only */
      unsigned first;
      const gfx_display_mesh_t *mesh = gfx_display_effect_mesh_range(p_disp, &first);
      D3D12_VERTEX_BUFFER_VIEW view;
      UINT offset;
      int slot;
      /* Nothing to draw it from */
      if (!mesh || (slot = d3d12_mesh_slot(d3d12, mesh)) < 0)
      {
         draw->coords->vertices = 0;
         return;
      }
      d3d12->meshes[slot].last_draw = ++d3d12->mesh_draws;
      view = d3d12->meshes[slot].view;
      offset = first * view.StrideInBytes;
      view.BufferLocation += offset;
      view.SizeInBytes -= offset;
      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &view);
      draw->coords->vertices = p_disp->effect_vertices;
   }
   else
   {
      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->frame.vbo_view);
      draw->coords->vertices = 4;
   }
   cmd->lpVtbl->IASetPrimitiveTopology(cmd,
         D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

   d3d12->ubo_written.width  = d3d12->effect_width;
   d3d12->ubo_written.height = d3d12->effect_height;
   d3d12->ubo_written.time   = p_disp->effect_time;
   d3d12->ubo_written.alpha  = draw->color ? draw->color[3] : 1.0f;
   d3d12->ubo_stale          = (1u << D3D12_FRAMES) - 1u;
   d3d12_effect_write(d3d12, d3d12->queue.slot,
         (fx->flags & GFX_EFFECT_RIBBON) ? gfx_display_ribbon_data(p_disp) : NULL);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot));
}

static void gfx_display_d3d12_scissor_begin(void *data, unsigned video_dims,
      int x, int y, unsigned dims)
{
   unsigned width        = VIDEO_SCALE_W(dims);
   unsigned height       = VIDEO_SCALE_H(dims);
   D3D12_RECT rect;
   D3D12GraphicsCommandList cmd;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;

   if (!d3d12)
      return;

   cmd                  = d3d12->queue.cmd;

   rect.left            = x;
   rect.top             = y;
   rect.right           = width + x;
   rect.bottom          = height + y;

   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &rect);
}

static void gfx_display_d3d12_scissor_end(void *data, unsigned video_dims)
{
   unsigned video_width  = VIDEO_SCALE_W(video_dims);
   unsigned video_height = VIDEO_SCALE_H(video_dims);
   D3D12_RECT rect;
   D3D12GraphicsCommandList cmd;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;

   if (!d3d12)
      return;

   cmd                  = d3d12->queue.cmd;

   rect.left            = 0;
   rect.top             = 0;
   rect.right           = video_width;
   rect.bottom          = video_height;

   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &rect);
}

/*
 * FONT DRIVER
 */

/* The font texture's current upload buffer, mapped: each of its two
 * buffers is mapped once and stays mapped while the texture has it. */
static uint8_t *d3d12_font_map(d3d12_font_t *font)
{
   unsigned i;
   void *mapped       = NULL;
   D3D12Resource buf  = font->texture.upload_buffer;
   D3D12_RANGE none;
   if (!buf)
      return NULL;
   for (i = 0; i < 2; i++)
      if (font->map_buf[i] == buf)
         return font->map_ptr[i];
   none.Begin = 0;
   none.End   = 0;
   if (FAILED(buf->lpVtbl->Map(buf, 0, &none, &mapped)) || !mapped)
      return NULL;
   i                 = font->map_buf[0] ? 1 : 0;
   font->map_buf[i]  = buf;
   font->map_ptr[i]  = (uint8_t*)mapped;
   return font->map_ptr[i];
}

/* Lets go of the upload buffers' mappings, before the texture that has
 * them goes */
static void d3d12_font_unmap(d3d12_font_t *font)
{
   unsigned i;
   for (i = 0; i < 2; i++)
   {
      if (font->map_buf[i])
         font->map_buf[i]->lpVtbl->Unmap(font->map_buf[i], 0, NULL);
      font->map_buf[i] = NULL;
      font->map_ptr[i] = NULL;
   }
}

/* Stage the atlas dirty rectangle @xy0..@xy1 into the persistently
 * mapped upload buffer; previous contents are preserved, so untouched
 * rows remain valid. The matching boxed GPU copies are issued at draw
 * time by d3d12_font_upload_region(); the generic
 * d3d12_update_texture() / d3d12_upload_texture() pair re-transfers the
 * whole surface. */
static bool d3d12_font_update_atlas_region(d3d12_font_t *font,
      unsigned xy0, unsigned xy1)
{
   unsigned y;
   unsigned x0              = VIDEO_SCALE_W(xy0);
   unsigned y0              = VIDEO_SCALE_H(xy0);
   unsigned x1              = VIDEO_SCALE_W(xy1);
   unsigned y1              = VIDEO_SCALE_H(xy1);
   unsigned row_pitch       = font->texture.layout.Footprint.RowPitch;
   uint8_t *dst;

   /* Within the texture as well as the atlas: an atlas the texture
    * could not follow is larger than it */
   if (x1 > (unsigned)font->texture.desc.Width)
      x1 = (unsigned)font->texture.desc.Width;
   if (y1 > (unsigned)font->texture.desc.Height)
      y1 = (unsigned)font->texture.desc.Height;
   if (     x1 <= x0 || y1 <= y0
         || x1 > (unsigned)font->atlas->width
         || y1 > (unsigned)font->atlas->height)
      return true;
   if (!(dst = d3d12_font_map(font)))
      return false;

   {
      size_t esz = (font->atlas->format == FONT_ATLAS_FORMAT_A16)
            ? sizeof(uint16_t) : sizeof(uint8_t);
      for (y = y0; y < y1; y++)
         memcpy(dst + (size_t)y * row_pitch + (size_t)x0 * esz,
                font->atlas->buffer
                      + ((size_t)y * font->atlas->width + x0) * esz,
                (size_t)(x1 - x0) * esz);
   }

   font_dirty_rects_add(font->region_rect, &font->region_rects,
         xy0, VIDEO_SCALE_PACK(x1, y1));
   return true;
}


/* Allocate at the atlas's size. Layout may still add glyphs before
 * the first draw stages the full texture. */
static void d3d12_font_make_texture(d3d12_video_t *d3d12,
      d3d12_font_t *font)
{
   font->texture.sampler     = d3d12->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_BORDER];
   font->texture.desc.Width  = font->atlas->width;
   font->texture.desc.Height = font->atlas->height;
   if (font->atlas->format == FONT_ATLAS_FORMAT_A16)
   {
      /* 16-bit coverage: sample alpha from the R16 channel so the
       * A8 pixel shader entry keeps working unchanged */
      font->texture.desc.Format = DXGI_FORMAT_R16_UNORM;
      font->texture.srv_mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0);
   }
   else
      font->texture.desc.Format = DXGI_FORMAT_A8_UNORM;
   font->texture.srv_heap    = &d3d12->desc.srv_heap;
   d3d12_init_texture(d3d12->device, &font->texture);
   if (font->texture.handle && font->texture.upload_buffer)
   {
      font->atlas->dirty       = true;
      font->atlas->dirty_rects = 0;
      font->atlas->dirty_xy0   = 0;
      font->atlas->dirty_xy1   = VIDEO_SCALE_PACK(
            font->atlas->width, font->atlas->height);
   }
}

/* Releases the textures the fence has passed */
static void d3d12_font_reap(d3d12_video_t *d3d12, d3d12_font_t *font)
{
   unsigned i, kept = 0;
   UINT64 done = d3d12->queue.fence->lpVtbl->GetCompletedValue(
         d3d12->queue.fence);
   for (i = 0; i < font->retired_count; i++)
   {
      if (done >= font->retired[i].fence)
         d3d12_release_texture(NULL, &font->retired[i].texture);
      else
         font->retired[kept++] = font->retired[i];
   }
   font->retired_count = kept;
}

/* On first draw or growth, make a texture at the current size.
 * Retire any previous texture until
 * the frames still drawing from it are done - this frame's command
 * list, which signals the next fence value at its end, names only the
 * new one. With both retirement slots taken, or when the new texture
 * cannot be made, the old one stays and the cells it holds keep being
 * uploaded into it. */
static void d3d12_font_follow_atlas(d3d12_video_t *d3d12,
      d3d12_font_t *font)
{
   d3d12_texture_t old;
   if (font->retired_count)
      d3d12_font_reap(d3d12, font);
   if (     font->texture.desc.Width  == font->atlas->width
         && font->texture.desc.Height == font->atlas->height)
      return;
   if (font->retired_count >= sizeof(font->retired)
         / sizeof(font->retired[0]))
      return;
   old = font->texture;
   memset(&font->texture, 0, sizeof(font->texture));
   d3d12_font_unmap(font);
   font->region_rects = 0;
   d3d12_font_make_texture(d3d12, font);
   if (!font->texture.handle || !font->texture.upload_buffer)
   {
      d3d12_release_texture(NULL, &font->texture);
      font->texture = old;
      return;
   }
   if (!old.handle)
      return;
   font->retired[font->retired_count].texture = old;
   font->retired[font->retired_count].fence   =
      d3d12->queue.fenceValue + 1;
   font->retired_count++;
}

static void * d3d12_font_init(void* data, const char* font_path,
      float font_size, bool is_threaded)
{
   d3d12_video_t* d3d12       = (d3d12_video_t*)data;
   d3d12_font_t*  font        = (d3d12_font_t*)calloc(1, sizeof(*font));
   bool           want_a16    = false;

   if (!font)
      return NULL;

#ifdef HAVE_DXGI_HDR
   /* When outputting HDR, ask the font renderer for a
    * higher-precision coverage atlas */
   want_a16 =
         (d3d12->chain.current_rt_format == DXGI_FORMAT_R10G10B10A2_UNORM)
      || (d3d12->chain.current_rt_format == DXGI_FORMAT_R16G16B16A16_FLOAT);
#endif

   if (!font_renderer_create_with_preload(
            &font->font_driver,
            &font->font_data, font_path, font_size,
            want_a16 ? FONT_ATLAS_FORMAT_A16 : FONT_ATLAS_FORMAT_A8, false))
   {
      free(font);
      return NULL;
   }

   font->d3d12               = d3d12;
   font->atlas               = font->font_driver->get_atlas(font->font_data);
   /* The atlas may grow, up to the largest 2D texture D3D12 has */
   font->atlas->max_dims = VIDEO_SCALE_PACK(
         D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION,
         D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION);
   /* Measuring text needs only the CPU atlas. */
   return font;
}

static void d3d12_font_free(void* data, bool is_threaded)
{
   d3d12_font_t* font = (d3d12_font_t*)data;

   if (!font)
      return;

   if (font->font_driver && font->font_data)
      font->font_driver->free(font->font_data);

   /* The menu makes its fonts again when its layout changes: what the
    * GPU still draws from goes once it is done, no frame waits for it */
   d3d12_font_unmap(font);
   d3d12_release_texture(font->d3d12, &font->texture);
   {
      unsigned i;
      for (i = 0; i < font->retired_count; i++)
         d3d12_release_texture(font->d3d12, &font->retired[i].texture);
   }

   free(font->acc);
   free(font);
}

static int d3d12_font_get_message_width(void *data, const char *msg,
      size_t msg_len, float scale)
{
   d3d12_font_t *font = (d3d12_font_t*)data;
   if (!font)
      return 0;
   return font_renderer_get_message_width(font->font_driver,
         font->font_data, msg, msg_len, scale);
}

/* Issue the boxed copy for the staged rectangle */
static void d3d12_font_upload_region(D3D12GraphicsCommandList cmd,
      d3d12_font_t *font)
{
   unsigned i;
   D3D12_TEXTURE_COPY_LOCATION src, dst;

   src.pResource        = font->texture.upload_buffer;
   src.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   src.PlacedFootprint  = font->texture.layout;

   dst.pResource        = font->texture.handle;
   dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   dst.SubresourceIndex = 0;

   D3D12_RESOURCE_TRANSITION(
         cmd,
         font->texture.handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_COPY_DEST);

   for (i = 0; i < font->region_rects; i++)
   {
      D3D12_BOX box;
      box.left   = VIDEO_SCALE_W(font->region_rect[i][0]);
      box.top    = VIDEO_SCALE_H(font->region_rect[i][0]);
      box.front  = 0;
      box.right  = VIDEO_SCALE_W(font->region_rect[i][1]);
      box.bottom = VIDEO_SCALE_H(font->region_rect[i][1]);
      box.back   = 1;
      cmd->lpVtbl->CopyTextureRegion(cmd, &dst,
            box.left, box.top, 0, &src, &box);
   }
   /* The copies read the buffer until the frame being recorded is
    * done: only then may a later frame reuse it */
   if (font->d3d12)
      font->texture.upload_fence = font->d3d12->queue.fenceValue + 1;

   D3D12_RESOURCE_TRANSITION(
         cmd,
         font->texture.handle,
         D3D12_RESOURCE_STATE_COPY_DEST,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

   font->region_rects = 0;
}

static void d3d12_font_draw_sprites(d3d12_video_t *d3d12,
      d3d12_font_t *font, unsigned total_count);
static bool d3d12_texture_upload_turn(d3d12_video_t *d3d12,
      d3d12_texture_t *texture, bool wait);

/* Stages the atlas's dirty region in place over what the last copy
 * from the upload buffer read: while a frame in flight still reads it,
 * the second buffer takes its place, staged whole. A copy recorded in
 * the frame being recorded reads the buffer only once that frame is
 * submitted, and no cell drawn in a frame is staged again in it, so
 * staging over that copy's source waits for nothing - its fence is not
 * signalled before this frame is. */
static bool d3d12_font_stage_dirty(d3d12_video_t *d3d12, d3d12_font_t *font)
{
   unsigned i;
   bool whole           = false;
   D3D12Resource staged = font->texture.upload_buffer;
   if (font->texture.upload_fence != d3d12->queue.fenceValue + 1)
   {
      if (!d3d12_texture_upload_turn(d3d12, &font->texture, false))
         return false;
      if (font->texture.upload_buffer != staged)
         whole = true;
   }
   /* A fallback for A8 may have wider texels. Keep the format
    * conversion on that path, bounded by the current texture. */
   if (     font->atlas->format == FONT_ATLAS_FORMAT_A8
         && font->texture.desc.Format != DXGI_FORMAT_A8_UNORM)
   {
      d3d12_update_texture(
            (unsigned)font->texture.desc.Width, font->texture.desc.Height,
            font->atlas->width, DXGI_FORMAT_A8_UNORM,
            font->atlas->buffer, &font->texture);
      if (!font->texture.dirty)
         return false;
   }
   else if (whole)
   {
      /* What went into the other buffer is not in this one */
      font->region_rects = 0;
      if (!d3d12_font_update_atlas_region(font, 0,
               VIDEO_SCALE_PACK(font->atlas->width, font->atlas->height)))
         return false;
   }
   else
      for (i = 0; i < font_atlas_dirty_rects(font->atlas); i++)
      {
         unsigned xy0, xy1;
         font_atlas_dirty_rect(font->atlas, i, &xy0, &xy1);
         if (!d3d12_font_update_atlas_region(font, xy0, xy1))
            return false;
      }
   font->atlas->dirty = false;
   return true;
}

static void d3d12_font_render_msg(
      void *userdata,
      void* data,
      const char* msg, size_t msg_len,
      const struct font_params *params)
{
   font_params_resolved_t rp;
   float line_height;
   struct font_line_metrics *line_metrics = NULL;
   float                     x, y, scale, drop_mod, drop_alpha;
   int                       drop_x, drop_y;
   enum text_alignment       text_align;
   const struct font_glyph  *glyph_q;
   unsigned                  color, r, g, b, alpha;
   d3d12_video_t           *d3d12   = (d3d12_video_t*)userdata;
   d3d12_font_t*             font   = (d3d12_font_t*)data;
   unsigned                  width;
   unsigned                  height;
   D3D12_RANGE               range;
   d3d12_sprite_t           *vbo_start = NULL;
   d3d12_sprite_t           *v         = NULL;
   d3d12_sprite_t           *v_batch_start;
   unsigned                  total_count;
   size_t                    total_len;
   const struct font_glyph* (*get_glyph)(void*, uint32_t);
   void                     *font_data;
   float                     inv_vp_w, inv_vp_h;
   float                     inv_tex_w, inv_tex_h;
   int                       has_shadow;
   unsigned                  color_dark;
   float                     shadow_dx, shadow_dy;

   if (!font || !msg || !*msg)
      return;
   if (!d3d12 || (!(d3d12->flags & D3D12_ST_FLAG_SPRITES_ENABLE)))
      return;

   /* Asked for before anything is laid out: it may have grown, and the
    * texture coordinates are taken from the texture's size */
   if (font->font_driver && font->font_data)
   {
      font->atlas = font->font_driver->get_atlas(font->font_data);
      d3d12_font_follow_atlas(d3d12, font);
   }
   if (!font->texture.handle)
      return;

   width  = VIDEO_SCALE_W(d3d12->vp.full_dims);
   height = VIDEO_SCALE_H(d3d12->vp.full_dims);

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
   line_height = line_metrics->height * scale / height;

   get_glyph  = font->font_driver->get_glyph;
   font_data  = font->font_data;

   inv_vp_w   = rp.x_scale / (float)d3d12->chain.viewport.Width;
   inv_vp_h   = 1.0f / (float)d3d12->chain.viewport.Height;
   inv_tex_w  = 1.0f / (float)font->texture.desc.Width;
   inv_tex_h  = 1.0f / (float)font->texture.desc.Height;

   /* Pre-compute drop shadow state.  When active, the shadow sprite
    * is a constant pixel offset from the foreground sprite — we emit
    * both in a single pass over the message instead of walking the
    * string twice with separate UTF-8 decode + glyph lookups. */
   has_shadow = (drop_x || drop_y);
   if (has_shadow)
   {
      unsigned r_dark  = r * drop_mod;
      unsigned g_dark  = g * drop_mod;
      unsigned b_dark  = b * drop_mod;
      unsigned a_dark  = alpha * drop_alpha;
      color_dark       = DXGI_COLOR_RGBA(r_dark, g_dark, b_dark, a_dark);
      shadow_dx        = scale * drop_x * inv_vp_w;
      shadow_dy        = scale * drop_y * inv_vp_h;
   }
   else
   {
      color_dark       = 0;
      shadow_dx        = 0.0f;
      shadow_dy        = 0.0f;
   }

   total_len = msg_len;
   if (has_shadow)
      total_len *= 2;

   if (font->block)
   {
      /* Gather into the block; the draw happens at flush */
      unsigned want = font->acc_count + (unsigned)total_len;
      if (want > font->acc_cap)
      {
         unsigned cap = font->acc_cap ? font->acc_cap : 512;
         d3d12_sprite_t *acc;
         while (cap < want)
            cap *= 2;
         if (!(acc = (d3d12_sprite_t*)realloc(font->acc,
                     cap * sizeof(*acc))))
            return;
         font->acc     = acc;
         font->acc_cap = cap;
      }
      vbo_start = font->acc;
      v         = font->acc + font->acc_count;
   }
   else
   {
      if (!d3d12_sprite_reserve(d3d12, total_len))
         return;

      range.Begin = 0;
      range.End   = 0;
      /* A removed device maps nothing: there is no text this frame,
       * and the runloop is told to rebuild the driver */
      vbo_start   = NULL;
      {
         HRESULT hr = D3D12Map(d3d12->sprites.vbo, 0, &range,
               (void**)&vbo_start);
         if (FAILED(hr) || !vbo_start)
         {
            d3d12_device_removed(d3d12, hr);
            return;
         }
      }

      v           = vbo_start + d3d12->sprites.offset;
   }
   v_batch_start  = v;
   range.Begin    = (uintptr_t)v - (uintptr_t)vbo_start;

   /* One pass over the message: each glyph is looked up once and
    * written as its shadow sprite (if any) and then its foreground
    * sprite, so the shadow draws first. Right and centred lines are
    * shifted, shadows and all, once their advance is known. */
   {
      d3d12_sprite_t *line_v_first = v;
      bool line_ok                 = false;
      int xi                       = roundf(x * width / rp.x_scale);
      int lx                       = 0;
      int ly                       = 0;
      size_t line_cap              = font->block
         ? (size_t)(font->acc_cap - font->acc_count)
         : (size_t)d3d12->sprites.capacity;

#define FONT_LAYOUT_ALIGNED 0
      /* A line too long for the sprite buffer is not looked up either */
#define FONT_LAYOUT_SKIP(line, bytes) ((bytes) > line_cap)
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
      do \
      { \
         (void)(line_width); \
         (void)(count); \
         line_ok      = ((bytes) <= line_cap); \
         lx           = xi; \
         ly           = roundf((1.0f - (y - (float)(line) * line_height)) \
               * height); \
         line_v_first = v; \
      } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         float gx, gy, gw, gh, gu, gv, gtw, gth; \
         /* This driver keeps its own truncating pen */ \
         (void)(pen_x); \
         (void)(pen_y); \
         if (!line_ok) \
            break; \
         /* Position and texcoord once, shared with the shadow */ \
         gx  = (lx + ((glyph)->draw_offset_x * scale)) * inv_vp_w; \
         gy  = (ly + ((glyph)->draw_offset_y * scale)) * inv_vp_h; \
         gw  = VIDEO_SCALE_W((glyph)->dims) * scale * inv_vp_w; \
         gh  = VIDEO_SCALE_H((glyph)->dims) * scale * inv_vp_h; \
         gu  = VIDEO_SCALE_W((glyph)->atlas_pos) * inv_tex_w; \
         gv  = VIDEO_SCALE_H((glyph)->atlas_pos) * inv_tex_h; \
         gtw = VIDEO_SCALE_W((glyph)->dims) * inv_tex_w; \
         gth = VIDEO_SCALE_H((glyph)->dims) * inv_tex_h; \
         if (has_shadow) \
         { \
            v->pos.x           = gx + shadow_dx; \
            v->pos.y           = gy + shadow_dy; \
            v->pos.w           = gw; \
            v->pos.h           = gh; \
            v->coords.u        = gu; \
            v->coords.v        = gv; \
            v->coords.w        = gtw; \
            v->coords.h        = gth; \
            v->params.scaling  = 1; \
            v->params.rotation = 0; \
            v->colors[0]       = color_dark; \
            v->colors[1]       = color_dark; \
            v->colors[2]       = color_dark; \
            v->colors[3]       = color_dark; \
            v++; \
         } \
         v->pos.x           = gx; \
         v->pos.y           = gy; \
         v->pos.w           = gw; \
         v->pos.h           = gh; \
         v->coords.u        = gu; \
         v->coords.v        = gv; \
         v->coords.w        = gtw; \
         v->coords.h        = gth; \
         v->params.scaling  = 1; \
         v->params.rotation = 0; \
         v->colors[0]       = color; \
         v->colors[1]       = color; \
         v->colors[2]       = color; \
         v->colors[3]       = color; \
         v++; \
         lx                += (glyph)->advance_x * scale; \
         ly                += (glyph)->advance_y * scale; \
      } while (0)
#define FONT_LAYOUT_LINE_END() \
      do \
      { \
         if (line_ok && text_align != TEXT_ALIGN_LEFT) \
         { \
            int total_advance = lx - xi; \
            float shift; \
            d3d12_sprite_t *s; \
            if (text_align == TEXT_ALIGN_RIGHT) \
               shift = (float)total_advance * inv_vp_w; \
            else \
               shift = (float)(total_advance / 2) * inv_vp_w; \
            for (s = line_v_first; s < v; s++) \
               s->pos.x -= shift; \
         } \
      } while (0)
#include "../font_layout.h"
   }

   total_count = (unsigned)(v - v_batch_start);

   if (font->block)
   {
      font->acc_count                  += total_count;
      font->block->carr.coords.vertices = font->acc_count;
      return;
   }

   range.End = (uintptr_t)v - (uintptr_t)vbo_start;
   D3D12Unmap(d3d12->sprites.vbo, 0, &range);

   if (!total_count)
      return;

   d3d12_font_draw_sprites(d3d12, font, total_count);
}

/* Draws total_count glyph sprites already in the sprite ring at
 * sprites.offset with the atlas bound, and advances the ring. */
static void d3d12_font_draw_sprites(d3d12_video_t *d3d12,
      d3d12_font_t *font, unsigned total_count)
{
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;

   /* Stage once per draw, including any glyphs cached during layout.
    * If the GPU still reads the available buffers, leave the atlas
    * dirty for the next draw instead of waiting or showing stale ink. */
   if (font->atlas->dirty && !d3d12_font_stage_dirty(d3d12, font))
      return;
   if (font->texture.dirty)
      d3d12_upload_texture(cmd, &font->texture, d3d12);
   if (font->region_rects)
      d3d12_font_upload_region(cmd, font);

#ifdef HAVE_DXGI_HDR
   cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
         d3d12->sprites.pipe_font, d3d12->sprites.pipe_font_hdr, d3d12->sprites.pipe_font_f16));
#else
   cmd->lpVtbl->SetPipelineState(cmd, d3d12->sprites.pipe_font);
#endif
   if (font->block && font->block->xmb_plastic)
   {
#ifdef HAVE_DXGI_HDR
      D3D12PipelineState plastic = d3d12_rt_pipe(d3d12,
            d3d12->sprites.pipe_font_plastic,
            d3d12->sprites.pipe_font_plastic_hdr,
            d3d12->sprites.pipe_font_plastic_f16);
#else
      D3D12PipelineState plastic = d3d12->sprites.pipe_font_plastic;
#endif
      if (plastic)
         cmd->lpVtbl->SetPipelineState(cmd, plastic);
   }
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
         font->texture.gpu_descriptor[0]);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
         font->texture.sampler);
   cmd->lpVtbl->DrawInstanced(cmd, total_count, 1, d3d12->sprites.offset, 0);

   cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);

   d3d12->sprites.offset += total_count;
}

static void d3d12_font_bind_block(void *data, void *userdata)
{
   d3d12_font_t *font = (d3d12_font_t*)data;
   if (font)
      font->block = (video_font_raster_block_t*)userdata;
}

static void d3d12_font_flush_block(unsigned dims, void *data)
{
   D3D12_RANGE range;
   d3d12_sprite_t *vbo_start = NULL;
   d3d12_font_t *font        = (d3d12_font_t*)data;
   d3d12_video_t *d3d12;
   unsigned count;

   if (!font || !font->block || !font->acc_count)
      return;
   d3d12 = font->d3d12;
   if (!d3d12 || !(d3d12->flags & D3D12_ST_FLAG_SPRITES_ENABLE))
   {
      font->acc_count = 0;
      return;
   }

   count = font->acc_count;
   if (!d3d12_sprite_reserve(d3d12, count))
   {
      font->acc_count = 0;
      return;
   }

   range.Begin = 0;
   range.End   = 0;
   D3D12Map(d3d12->sprites.vbo, 0, &range, (void**)&vbo_start);
   if (vbo_start)
   {
      memcpy(vbo_start + d3d12->sprites.offset, font->acc,
            count * sizeof(d3d12_sprite_t));
      range.Begin = d3d12->sprites.offset * sizeof(d3d12_sprite_t);
      range.End   = range.Begin + count * sizeof(d3d12_sprite_t);
      D3D12Unmap(d3d12->sprites.vbo, 0, &range);
      d3d12_font_draw_sprites(d3d12, font, count);
   }
   font->acc_count = 0;
}

static const struct font_glyph* d3d12_font_get_glyph(
      void* data, uint32_t code)
{
   d3d12_font_t* font = (d3d12_font_t*)data;
   if (font && font->font_driver)
      return font->font_driver->get_glyph((void*)font->font_data, code);
   return NULL;
}

static bool d3d12_font_get_line_metrics(void* data, struct font_line_metrics **metrics)
{
   d3d12_font_t* font = (d3d12_font_t*)data;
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

static uint32_t d3d12_get_flags(void *data)
{
   uint32_t flags       = 0;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;

#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   /* a borderless fullscreen toggle restyles the window; see
    * d3d12_set_video_mode() */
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
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   BIT32_SET(flags, GFX_CTX_FLAGS_SHADERS_SLANG);
   BIT32_SET(flags, GFX_CTX_FLAGS_SUBFRAME_SHADERS);
   BIT32_SET(flags, GFX_CTX_FLAGS_FAST_TOGGLE_SHADERS);
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREEN_10BPC_SOURCE);
#endif
   if (d3d12 && retro_atomic_load_acquire_int(&d3d12->views.allowed))
   {
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS);
#ifdef D3D12_WINDOWS
      /* Screens in windows of their own, each with its own swapchain
       * in its display's HDR mode */
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_WINDOWS);
#endif
   }
   if (d3d12 && retro_atomic_load_acquire_int(&d3d12->views.fallback))
      BIT32_SET(flags, GFX_CTX_FLAGS_VIDEO_VIEWS_FALLBACK);

   return flags;
}

#ifdef HAVE_OVERLAY
/* The page goes, the sprite buffer stays for the next one
 * (d3d12_overlay_sprites_begin). Textures this driver made are still
 * the GPU's to read until the frame in flight is done, so they go
 * behind its fence; a borrowed page releases nothing. */
static void d3d12_overlay_texture_retire(d3d12_video_t *d3d12,
      d3d12_texture_t *texture)
{
   d3d12_texture_t *copy = (d3d12_texture_t*)malloc(sizeof(*copy));
   if (copy)
   {
      *copy = *texture;
      d3d12_retire(d3d12, copy, NULL, d3d12->queue.fenceValue + 1);
   }
   else
   {
      /* Between frames: the last one signalled has read it */
      d3d12_fence_wait(d3d12, d3d12->queue.fenceValue);
      d3d12_release_texture(d3d12, texture);
   }
   memset(texture, 0, sizeof(*texture));
}

static void d3d12_free_overlay_page(d3d12_video_t* d3d12)
{
   size_t i;
   if (     !d3d12->overlays.borrowed
         && d3d12->overlays.textures
         && d3d12->overlays.count)
      for (i = 0; i < (unsigned)d3d12->overlays.count; i++)
         d3d12_overlay_texture_retire(d3d12, &d3d12->overlays.textures[i]);
   free(d3d12->overlays.textures);
   free(d3d12->overlays.refs);
   d3d12->overlays.textures     = NULL;
   d3d12->overlays.refs         = NULL;
   d3d12->overlays.count        = 0;
   d3d12->overlays.borrowed     = false;
}

static void d3d12_free_overlays(d3d12_video_t* d3d12)
{
   d3d12_free_overlay_page(d3d12);
   if (d3d12->overlays.vbo)
      d3d12_retire(d3d12, NULL, (IUnknown*)d3d12->overlays.vbo,
            d3d12->queue.fenceValue + 1);
   free(d3d12->overlays.shadow);
   d3d12->overlays.vbo          = NULL;
   d3d12->overlays.shadow       = NULL;
   d3d12->overlays.vbo_capacity = 0;
}

/* A page's sprite buffer and its copy: reused across pages while big
 * enough, else made anew, the old one going behind the fence of the
 * frame that may still read it. @num sprites reset to the whole screen
 * in white; the draw copies them in. */
static bool d3d12_overlay_sprites_begin(d3d12_video_t *d3d12,
      unsigned num)
{
   unsigned i;
   d3d12_sprite_t *sprites;

   if (!d3d12->overlays.vbo || d3d12->overlays.vbo_capacity < (int)num)
   {
      if (d3d12->overlays.vbo)
         d3d12_retire(d3d12, NULL, (IUnknown*)d3d12->overlays.vbo,
               d3d12->queue.fenceValue + 1);
      free(d3d12->overlays.shadow);
      d3d12->overlays.vbo                     = NULL;
      d3d12->overlays.vbo_capacity            = 0;
      if (!(d3d12->overlays.shadow = (d3d12_sprite_t*)malloc(
                  num * sizeof(d3d12_sprite_t))))
         return false;
      d3d12->overlays.vbo_view.SizeInBytes    = sizeof(d3d12_sprite_t) * num;
      d3d12->overlays.vbo_view.StrideInBytes  = sizeof(d3d12_sprite_t);
      d3d12->overlays.vbo_view.BufferLocation = d3d12_create_buffer(
            d3d12->device, d3d12->cpu_write_heap,
            D3D12_FRAMES * d3d12->overlays.vbo_view.SizeInBytes,
            &d3d12->overlays.vbo);
      if (!d3d12->overlays.vbo)
         return false;
      d3d12->overlays.vbo_capacity            = num;
   }

   sprites = d3d12->overlays.shadow;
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
   d3d12->overlays.dirty = (1u << D3D12_FRAMES) - 1u;
   return true;
}

/* Sprite @index of the page, to be written - or NULL when there is no
 * such sprite: no page loaded, a page whose load failed, an index off
 * the end of it. The setters are called whenever the frontend likes,
 * not only after a load that worked. */
static d3d12_sprite_t *d3d12_overlay_sprite(d3d12_video_t *d3d12,
      unsigned index)
{
   if (     !d3d12
         || !d3d12->overlays.shadow
         || (int)index >= d3d12->overlays.count)
      return NULL;
   d3d12->overlays.dirty = (1u << D3D12_FRAMES) - 1u;
   return &d3d12->overlays.shadow[index];
}

static void
d3d12_overlay_vertex_rotate(void* data, unsigned index, float x, float y, float w, float h, float radians)
{
   d3d12_sprite_t* sprite = d3d12_overlay_sprite((d3d12_video_t*)data, index);

   if (!sprite)
      return;

   sprite->params.rotation = radians;
   sprite->pos.x = x;
   sprite->pos.y = y;
   sprite->pos.w = w;
   sprite->pos.h = h;
}

static void d3d12_overlay_vertex_geom(void *data, unsigned index,
      float x, float y, float w, float h)
{
   d3d12_overlay_vertex_rotate(data, index, x, y, w, h, 0.0f);
}

static void d3d12_overlay_tex_geom(void* data, unsigned index, float u, float v, float w, float h)
{
   d3d12_sprite_t* sprite = d3d12_overlay_sprite((d3d12_video_t*)data, index);

   if (!sprite)
      return;

   sprite->coords.u = u;
   sprite->coords.v = v;
   sprite->coords.w = w;
   sprite->coords.h = h;
}

static void d3d12_overlay_set_tint(void* data, unsigned index, uint32_t rgb)
{
   d3d12_sprite_t* sprite = d3d12_overlay_sprite((d3d12_video_t*)data, index);
   if (!sprite)
      return;
   sprite->colors[0] = DXGI_COLOR_RGBA(rgb >> 16, (rgb >> 8) & 255, rgb & 255,
         sprite->colors[0] >> 24);
   sprite->colors[1] = sprite->colors[2] = sprite->colors[3] = sprite->colors[0];
}

static void d3d12_overlay_set_alpha(void* data, unsigned index, float mod)
{
   d3d12_sprite_t* sprite = d3d12_overlay_sprite((d3d12_video_t*)data, index);

   if (!sprite)
      return;

   sprite->colors[0] = (sprite->colors[0] & 0xffffffu) | ((uint32_t)VIDEO_ALPHA_BYTE(mod) << 24);
   sprite->colors[1] = sprite->colors[0];
   sprite->colors[2] = sprite->colors[0];
   sprite->colors[3] = sprite->colors[0];
}

static bool d3d12_overlay_load(void* data, const void* image_data, unsigned num_images)
{
   size_t i;
   d3d12_video_t*              d3d12   = (d3d12_video_t*)data;
   const struct texture_image* images  = (const struct texture_image*)image_data;

   if (!d3d12)
      return false;

   d3d12_free_overlay_page(d3d12);
   if (!num_images)
      return true;
   d3d12->overlays.textures = (d3d12_texture_t*)calloc(num_images, sizeof(d3d12_texture_t));
   d3d12->overlays.refs     = (d3d12_texture_t**)calloc(num_images, sizeof(d3d12_texture_t*));
   /* No sprites, no page: not a count the draw and the setters would
    * take at its word against a buffer that is not there. */
   if (     !d3d12->overlays.textures
         || !d3d12->overlays.refs
         || !d3d12_overlay_sprites_begin(d3d12, num_images))
   {
      d3d12_free_overlay_page(d3d12);
      return false;
   }
   d3d12->overlays.count    = num_images;

   for (i = 0; i < num_images; i++)
   {
      d3d12->overlays.refs[i]                 = &d3d12->overlays.textures[i];
      d3d12->overlays.textures[i].desc.Width  = images[i].width;
      d3d12->overlays.textures[i].desc.Height = images[i].height;
      d3d12->overlays.textures[i].desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d3d12->overlays.textures[i].srv_heap    = &d3d12->desc.srv_heap;

      d3d12_release_texture(d3d12, &d3d12->overlays.textures[i]);
      d3d12_init_texture(d3d12->device, &d3d12->overlays.textures[i]);
      if (d3d12->overlays.textures[i].upload_buffer)
         d3d12_update_texture(
               images[i].width, images[i].height,
               0, DXGI_FORMAT_B8G8R8A8_UNORM, images[i].pixels,
               &d3d12->overlays.textures[i]);
   }

   return true;
}

/* A page of the pack's textures: d3d12_gfx_load_texture's own
 * d3d12_texture_t per image, drawn from in place. A texture still
 * marked dirty has its upload recorded by the first draw, once, for
 * every page it is on; an animated image's next frame marks the same
 * struct dirty and the draw sees it. The sprite buffer is reused and
 * reset, nothing is uploaded or made, and nothing is released or
 * waited for unless the page going away was one load() made. */
static bool d3d12_overlay_load_textures(void* data,
      const uintptr_t* textures, unsigned num_textures)
{
   size_t i;
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (!d3d12)
      return false;

   d3d12_free_overlay_page(d3d12);
   if (!num_textures)
      return true;
   for (i = 0; i < num_textures; i++)
      if (!textures[i])
         return false;
   d3d12->overlays.refs = (d3d12_texture_t**)calloc(num_textures, sizeof(d3d12_texture_t*));
   if (     !d3d12->overlays.refs
         || !d3d12_overlay_sprites_begin(d3d12, num_textures))
   {
      d3d12_free_overlay_page(d3d12);
      return false;
   }
   d3d12->overlays.count    = num_textures;
   d3d12->overlays.borrowed = true;
   for (i = 0; i < num_textures; i++)
      d3d12->overlays.refs[i] = (d3d12_texture_t*)textures[i];

   return true;
}

static void d3d12_overlay_enable(void* data, bool state)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (!d3d12)
      return;

   if (state)
      d3d12->flags |=  D3D12_ST_FLAG_OVERLAYS_ENABLE;
   else
      d3d12->flags &= ~D3D12_ST_FLAG_OVERLAYS_ENABLE;
   win32_show_cursor(d3d12, state);
}

static void d3d12_overlay_full_screen(void* data, bool enable)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (d3d12)
   {
      if (enable)
         d3d12->flags |=  D3D12_ST_FLAG_OVERLAYS_FULLSCREEN;
      else
         d3d12->flags &= ~D3D12_ST_FLAG_OVERLAYS_FULLSCREEN;
   }
}

static void d3d12_get_overlay_interface(void* data, const video_overlay_interface_t** iface)
{
   static const video_overlay_interface_t overlay_interface = {
      d3d12_overlay_enable,      d3d12_overlay_load,        d3d12_overlay_load_textures,
      d3d12_overlay_tex_geom,    d3d12_overlay_vertex_geom, d3d12_overlay_full_screen,
      d3d12_overlay_set_alpha, NULL, d3d12_overlay_vertex_rotate,
      d3d12_overlay_set_tint,
   };

   *iface = &overlay_interface;
}

/* The overlay in @vp, clipped to @scissor: the window's, fullscreen
 * or across a touch screen's own window, else the frame's */
static void d3d12_render_overlay(d3d12_video_t *d3d12,
      const D3D12_VIEWPORT *vp, const D3D12_RECT *scissor)
{
   size_t i;
   D3D12_VERTEX_BUFFER_VIEW vbo_view;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;

   cmd->lpVtbl->RSSetViewports(cmd, 1, vp);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, scissor);

   /* The frame's slot of the buffer */
   vbo_view                 = d3d12->overlays.vbo_view;
   vbo_view.BufferLocation += (D3D12_GPU_VIRTUAL_ADDRESS)d3d12->queue.slot
      * vbo_view.SizeInBytes;

   /* What the setters changed since the slot was last drawn from, in
    * one map. */
   if (     (d3d12->overlays.dirty & (1u << d3d12->queue.slot))
         && d3d12->overlays.count > 0)
   {
      D3D12_RANGE range;
      uint8_t *sprites = NULL;
      range.Begin   = 0;
      range.End     = 0;
      if (     SUCCEEDED(D3D12Map(d3d12->overlays.vbo, 0, &range,
                  (void**)&sprites))
            && sprites)
      {
         memcpy(sprites + (size_t)d3d12->queue.slot
               * d3d12->overlays.vbo_view.SizeInBytes,
               d3d12->overlays.shadow,
               d3d12->overlays.count * sizeof(d3d12_sprite_t));
         D3D12Unmap(d3d12->overlays.vbo, 0, NULL);
         d3d12->overlays.dirty &= ~(1u << d3d12->queue.slot);
      }
   }

   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &vbo_view);
   /* The overlay is drawn onto the swapchain's back buffer, which under
    * HDR is R10G10B10A2 or R16G16B16A16_FLOAT. pipe_blend is built for
    * an R8G8B8A8 target, and a draw whose pipeline disagrees with the
    * bound render target is invalid: the debug layer reports
    * RENDER_TARGET_FORMAT_MISMATCH_PIPELINE_STATE for every overlay
    * image of every frame, and without it the result is undefined.
    * Every other sprite draw in this file already picks the _hdr
    * pipeline by the same test. */
#ifdef HAVE_DXGI_HDR
   cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
         d3d12->sprites.pipe_blend, d3d12->sprites.pipe_blend_hdr, d3d12->sprites.pipe_blend_f16));
#else
   cmd->lpVtbl->SetPipelineState(cmd, d3d12->sprites.pipe_blend);
#endif

   cmd->lpVtbl->SetGraphicsRootDescriptorTable(
         cmd, ROOT_ID_SAMPLER_T,
         d3d12->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);

   for (i = 0; i < (unsigned)d3d12->overlays.count; i++)
   {
      d3d12_texture_t *tex = d3d12->overlays.refs[i];
      if (tex->dirty)
         d3d12_upload_texture(cmd, tex, d3d12);

      d3d12_media_read_texture(d3d12, tex);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(
            cmd, ROOT_ID_TEXTURE_T, tex->gpu_descriptor[0]);
      cmd->lpVtbl->DrawInstanced(cmd, 1, 1, (UINT)i, 0);
   }
}
#endif

#ifdef HAVE_DXGI_HDR
static DXGI_FORMAT d3d12_back_buffer_format(const d3d12_video_t *d3d12,
      bool shader_active)
{
   if (     shader_active
         && d3d12->filter.shader_preset
         && d3d12->filter.shader_preset->passes)
      return glslang_format_to_dxgi(
            d3d12->filter.pass[d3d12->filter.shader_preset->passes - 1].semantics.format);
   if (d3d12->flags & D3D12_ST_FLAG_SOURCE_FP16)
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
   return d3d12->chain.formats[d3d12->chain.bit_depth];
}

static void d3d12_hdr_content_target(d3d12_video_t *d3d12,
      unsigned width, unsigned height, DXGI_FORMAT format)
{
   if (     d3d12->chain.back_buffer.handle
         && d3d12->chain.back_buffer.desc.Width == width
         && d3d12->chain.back_buffer.desc.Height == height
         && d3d12->chain.back_buffer.desc.Format == format)
      return;

   d3d12->chain.back_buffer.desc.Width  = width;
   d3d12->chain.back_buffer.desc.Height = height;
   d3d12->chain.back_buffer.desc.Format = format;
   d3d12->chain.back_buffer.desc.Flags  =
      D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   d3d12->chain.back_buffer.srv_heap = &d3d12->desc.srv_heap;
   d3d12->chain.back_buffer.rt_view.ptr =
      d3d12->desc.rtv_heap.cpu.ptr
      + countof(d3d12->chain.renderTargets) * d3d12->desc.rtv_heap.stride;
   d3d12_release_texture(d3d12, &d3d12->chain.back_buffer);
   d3d12_init_texture(d3d12->device, &d3d12->chain.back_buffer);
}

/* The chain owns this texture until the queued HDR draw has read it. */
static bool d3d12_hdr_borrow_final(const d3d12_video_t *d3d12,
      const d3d12_texture_t *texture, const video_frame_info_t *info)
{
   const struct video_shader *preset = d3d12->filter.shader_preset;
   unsigned width = VIDEO_SCALE_W(info->dims);
   unsigned height = VIDEO_SCALE_H(info->dims);
   if (!(d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
         || !info->shader_active || !preset || !preset->passes
         || info->views.num_views || info->shader_subframes > 1
         || d3d12->hdr.ubo_values.scanlines != 0.0f)
      return false;
   return texture == &d3d12->filter.pass[preset->passes - 1].rt
      && texture->handle && texture->gpu_descriptor[0].ptr
      && texture->desc.Width == d3d12->frame.viewport.Width
      && texture->desc.Height == d3d12->frame.viewport.Height
      && d3d12->filter.pass[preset->passes - 1].rotation == 0
      && d3d12->frame.viewport.TopLeftX >= 0.0f
      && d3d12->frame.viewport.TopLeftY >= 0.0f
      && d3d12->frame.viewport.TopLeftX + d3d12->frame.viewport.Width <= width
      && d3d12->frame.viewport.TopLeftY + d3d12->frame.viewport.Height <= height
      && d3d12->frame.viewport.TopLeftX == (unsigned)d3d12->frame.viewport.TopLeftX
      && d3d12->frame.viewport.TopLeftY == (unsigned)d3d12->frame.viewport.TopLeftY;
}

static enum glslang_format d3d12_hdr_content_format(
      const d3d12_video_t *d3d12, bool shader_active, bool *linear_scrgb)
{
   const struct video_shader *preset = shader_active
      ? d3d12->filter.shader_preset : NULL;
   int shader_hdr_mode               = video_shader_get_hdr_mode(preset);
   enum glslang_format fmt           = SLANG_FORMAT_UNKNOWN;
   bool linear                       = false;

   /* Only a format declared by the shader (#pragma format) denotes
    * shader-owned HDR encoding; preset FBO flags do not. */
   if (     preset && preset->passes
         && d3d12->filter.pass[preset->passes - 1].semantics.explicit_format)
      fmt = d3d12->filter.pass[preset->passes - 1].semantics.format;

   if (fmt == SLANG_FORMAT_UNKNOWN
#ifdef D3D12_FRAME_IMPORT
         && !d3d12->movie_texture
#endif
      )
   {
      if (d3d12->flags & D3D12_ST_FLAG_SOURCE_FP16)
      {
         fmt    = SLANG_FORMAT_R16G16B16A16_SFLOAT;
         linear = true;
      }
      else if (d3d12->flags & D3D12_ST_FLAG_SOURCE_HDR10)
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

static void d3d12_hdr_content_ubo(const d3d12_video_t *d3d12,
      bool shader_active, unsigned out_mode,
      float *inverse_tonemap, float *hdr10, unsigned *hdr_mode)
{
   bool linear_scrgb = false;
   enum glslang_format fmt = d3d12_hdr_content_format(
         d3d12, shader_active, &linear_scrgb);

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

static void d3d12_set_hdr_menu_nits(void* data, float menu_nits)
{
   d3d12_video_t *d3d12                   = (d3d12_video_t*)data;
   d3d12->hdr.menu_nits        = menu_nits;
}

static void d3d12_set_hdr_paper_white_nits(void* data, float paper_white_nits)
{
   d3d12_video_t *d3d12                   = (d3d12_video_t*)data;

   d3d12->hdr.ubo_values.paper_white_nits = paper_white_nits;

   if (d3d12->filter.shader_preset)
   {
      unsigned i;
      for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
      {
         d3d12->filter.pass[i].paper_white_nits     = paper_white_nits;
      }
   }
}

static void d3d12_set_hdr_expand_gamut(void* data, unsigned expand_gamut)
{
   d3d12_video_t *d3d12                   = (d3d12_video_t*)data;

   d3d12->hdr.ubo_values.expand_gamut     = expand_gamut;

   if (d3d12->filter.shader_preset)
   {
      unsigned i;
      for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
      {
         d3d12->filter.pass[i].expand_gamut     = expand_gamut;
      }
   }
}

static void d3d12_set_hdr_scanlines(void* data, bool scanlines)
{
   d3d12_video_t *d3d12                   = (d3d12_video_t*)data;

   d3d12->hdr.ubo_values.scanlines        = scanlines ? 1.0f : 0.0f;

   if (d3d12->filter.shader_preset)
   {
      unsigned i;
      for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
      {
         d3d12->filter.pass[i].scanlines     = scanlines ? 1.0f : 0.0f;
      }
   }
}

static void d3d12_set_hdr_subpixel_layout(void* data, unsigned subpixel_layout)
{
   d3d12_video_t *d3d12                   = (d3d12_video_t*)data;

   d3d12->hdr.ubo_values.subpixel_layout  = subpixel_layout;

   if (d3d12->filter.shader_preset)
   {
      unsigned i;
      for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
      {
         d3d12->filter.pass[i].subpixel_layout     = subpixel_layout;
      }
   }
}

/* Only the slang passes set these. */
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
static void d3d12_set_hdr_inverse_tonemap(d3d12_video_t* d3d12, bool inverse_tonemap)
{
   d3d12->hdr.ubo_values.inverse_tonemap  = inverse_tonemap ? 1.0f : 0.0f;

   if (d3d12->filter.shader_preset)
   {
      unsigned i;
      for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
      {
         d3d12->filter.pass[i].inverse_tonemap     = inverse_tonemap ? 1.0f : 0.0f;
      }
   }
}

static void d3d12_set_hdr10(d3d12_video_t* d3d12, bool hdr10)
{
   d3d12->hdr.ubo_values.hdr10            = hdr10 ? 1.0f : 0.0f;

   if (d3d12->filter.shader_preset)
   {
      unsigned i;
      for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
      {
         d3d12->filter.pass[i].hdr10             = hdr10 ? 1.0f : 0.0f;
      }
   }
}

static void d3d12_hdr_apply_preset(d3d12_video_t *d3d12)
{
   settings_t *settings         = config_get_ptr();
   unsigned menu_hdr_mode       = d3d12->hdr_mode_latched;
   enum glslang_format last_fmt =
      (d3d12->filter.shader_preset && d3d12->filter.shader_preset->passes)
      ? d3d12->filter.pass[d3d12->filter.shader_preset->passes - 1].semantics.format
      : SLANG_FORMAT_UNKNOWN;
   float inv, h10;
   unsigned hm;

   d3d12_hdr_content_ubo(d3d12, true, menu_hdr_mode, &inv, &h10, &hm);
   d3d12->hdr.ubo_values.hdr_mode = hm;
   d3d12_set_hdr_inverse_tonemap(d3d12, inv > 0.0f);
   d3d12_set_hdr10(d3d12, h10 > 0.0f);

   if (menu_hdr_mode == 2) /* scRGB */
   {
      if (hm == 2 && last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM)
      {
         d3d12_set_hdr_scanlines(d3d12, false);
         settings->bools.video_hdr_scanlines = false;
      }
      d3d12->flags |= D3D12_ST_FLAG_RESIZE_CHAIN;
   }
   else /* HDR10 */
   {
      if (inv == 0.0f && h10 == 0.0f)
         d3d12->flags |= D3D12_ST_FLAG_RESIZE_CHAIN;
      else if (last_fmt == SLANG_FORMAT_R8G8B8A8_UNORM)
      {
         d3d12_set_hdr_scanlines(d3d12, false);
         settings->bools.video_hdr_scanlines = false;
         d3d12->flags |= D3D12_ST_FLAG_RESIZE_CHAIN;
      }
   }
}
#endif
#endif

static void d3d12_set_filtering(void* data, unsigned index, bool smooth, bool ctx_scaling)
{
   int i;
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   d3d12->smooth = smooth;
   for (i = 0; i < RARCH_WRAP_MAX; i++)
   {
      if (smooth)
         d3d12->samplers[RARCH_FILTER_UNSPEC][i] = d3d12->samplers[RARCH_FILTER_LINEAR][i];
      else
         d3d12->samplers[RARCH_FILTER_UNSPEC][i] = d3d12->samplers[RARCH_FILTER_NEAREST][i];
   }
}

static void d3d12_gfx_set_rotation(void* data, unsigned rotation)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12 || rotation == d3d12->frame.rotation)
      return;

   if (!rotation)
   {
      d3d12->mvp = d3d12->unit_mvp;
      d3d12->mvp.data[10] = 0.0f;
   }
   else
   {
      float radians = rotation * (M_PI / 2.0f);
      float cosine  = cosf(radians);
      float sine    = sinf(radians);
      video_mvp_affine(d3d12->mvp.data, d3d12->unit_mvp.data,
            cosine, -sine, sine, cosine, 0, 0, 0);
   }
   d3d12->frame.rotation  = rotation;
   d3d12->frame.mvp_stale = (1u << D3D12_FRAMES) - 1u;
   if (     d3d12->filter.shader_preset
         && d3d12->filter.shader_preset->passes
         && !d3d12->filter.pass[d3d12->filter.shader_preset->passes - 1].rt.handle)
      d3d12->filter.mvp_last_pass = d3d12->mvp;
}

static unsigned d3d12_base_rot(const d3d12_video_t *d3d12)
{
   return (d3d12->frame.rotation != ~0u)
      ? (d3d12->frame.rotation & 3u)
      : video_driver_get_rotation_snapshot();
}

static void d3d12_update_viewport(d3d12_video_t *d3d12, bool force_full)
{
   video_driver_update_viewport(&d3d12->vp, force_full,
         (d3d12->flags & D3D12_ST_FLAG_KEEP_ASPECT) ? true : false, true);

   d3d12->frame.viewport.TopLeftX = VIDEO_POS_X(d3d12->vp.pos);
   d3d12->frame.viewport.TopLeftY = VIDEO_POS_Y(d3d12->vp.pos);
   d3d12->frame.viewport.Width    = VIDEO_SCALE_W(d3d12->vp.dims);
   d3d12->frame.viewport.Height   = VIDEO_SCALE_H(d3d12->vp.dims);
   d3d12->frame.viewport.MinDepth = 0.0f;
   d3d12->frame.viewport.MaxDepth = 1.0f;

   /* Needed for UWP to be happy */
   d3d12->frame.scissorRect.top    = VIDEO_POS_Y(d3d12->vp.pos);
   d3d12->frame.scissorRect.left   = VIDEO_POS_X(d3d12->vp.pos);
   d3d12->frame.scissorRect.right  = VIDEO_POS_X(d3d12->vp.pos) + VIDEO_SCALE_W(d3d12->vp.dims);
   d3d12->frame.scissorRect.bottom = VIDEO_POS_Y(d3d12->vp.pos) + VIDEO_SCALE_H(d3d12->vp.dims);

   if (d3d12->filter.shader_preset
         && (  d3d12->filter.output_size.x != VIDEO_SCALE_W(d3d12->vp.dims)
            || d3d12->filter.output_size.y != VIDEO_SCALE_H(d3d12->vp.dims)))
      d3d12->flags           |= D3D12_ST_FLAG_RESIZE_RTS;

   d3d12->filter.output_size.x = VIDEO_SCALE_W(d3d12->vp.dims);
   d3d12->filter.output_size.y = VIDEO_SCALE_H(d3d12->vp.dims);
   d3d12->filter.output_size.z = 1.0f / VIDEO_SCALE_W(d3d12->vp.dims);
   d3d12->filter.output_size.w = 1.0f / VIDEO_SCALE_H(d3d12->vp.dims);

   d3d12->flags              &= ~D3D12_ST_FLAG_RESIZE_VIEWPORT;
}

/* @c's history frames, and whether pass @i reads its feedback: a lent
 * preset's are in @c's lent state */
static int d3d12_chain_history(const d3d12_filter_chain_t *c)
{
   return c->lent ? c->lent->history_size : c->shader_preset->history_size;
}

static bool d3d12_chain_feedback(const d3d12_filter_chain_t *c, unsigned i)
{
   return c->lent ? c->lent->feedback[i]
      : c->shader_preset->pass[i].feedback;
}

/* What @c holds let go, but for history[0], which the frame is
 * uploaded into without a chain; @c's preset and lookup textures too
 * unless it is @shared (a view's, which reads another chain's). After a
 * queue is past it. */
static void d3d12_chain_free(d3d12_filter_chain_t *c, bool shared)
{
   unsigned i, k;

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
      for (k = 0; k < D3D12_FRAMES; k++)
         for (j = 0; j < SLANG_NUM_BINDINGS; j++)
            Release(c->pass[i].desc_cache[k].srv_resource[j]);
      free(c->pass[i].semantics.textures);
      /* Every caller has drained, or the chain is retired */
      d3d12_pass_release_rt(NULL, &c->pass[i]);
      d3d12_release_texture(NULL, &c->pass[i].feedback);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         free(c->pass[i].semantics.cbuffers[j].uniforms);
         Release(c->pass[i].buffers[j]);
      }
      Release(c->pass[i].pipe);
      Release(c->pass[i].viewer_pipe);
      Release(c->pass[i].alpha_pipe);
      free(c->pass[i].viewer_semantics.textures);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
         free(c->pass[i].viewer_semantics.cbuffers[j].uniforms);
   }
   memset(c->pass, 0, sizeof(c->pass));

   for (i = 1; (int)i <= d3d12_chain_history(c); i++)
      d3d12_release_texture(NULL, &c->history[i]);
   memset(&c->history[1], 0,
         sizeof(c->history[1]) * d3d12_chain_history(c));

   if (!shared)
   {
      for (i = 0; i < c->shader_preset->luts; i++)
         d3d12_release_texture(NULL, &c->luts[i]);
      free(c->shader_preset);
   }
   memset(c->luts, 0, sizeof(c->luts));
   c->shader_preset = NULL;
}

/* @c's passes reading sensors, counted as readers in *@counted */
static void d3d12_sensor_readers_sync(const d3d12_filter_chain_t *c,
      unsigned *counted)
{
   unsigned i, n = 0;
   if (c->shader_preset)
      for (i = 0; i < c->shader_preset->passes; i++)
         if (c->pass[i].semantics.reads_sensors)
            n++;
   input_driver_shader_sensors_sync(counted, n);
}

/* The shared sampler tables @c holds let go; the slots of one freed
 * with its last holder. No frame on the GPU reads @c's any more. */
static void d3d12_chain_samplers_unref(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c)
{
   unsigned set, i;
   for (set = 0; set < 2; set++)
      for (i = 0; i < GFX_MAX_SHADERS; i++)
      {
         struct d3d12_sampler_table *t;
         if (!c->samplers_held[set][i])
            continue;
         t = &d3d12->sampler_tables[c->samplers_held[set][i] - 1];
         c->samplers_held[set][i] = 0;
         if (!--t->refs)
            d3d12_descriptor_heap_range_free(&d3d12->desc.sampler_heap,
                  t->table, SLANG_NUM_BINDINGS);
      }
}

/* Where the GPU finds shared table @id (sampler_tables index + 1) */
static UINT64 d3d12_sampler_table_gpu(const d3d12_video_t *d3d12, unsigned id)
{
   return d3d12->sampler_tables[id - 1].table.ptr
      - d3d12->desc.sampler_heap.cpu.ptr + d3d12->desc.sampler_heap.gpu.ptr;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* A pass's sampler at @handle: nearest or linear, wrapped @wrap */
static void d3d12_pass_sampler(d3d12_video_t *d3d12,
      D3D12_CPU_DESCRIPTOR_HANDLE handle, bool nearest, unsigned wrap)
{
   D3D12_SAMPLER_DESC desc;
   memset(&desc, 0, sizeof(desc));
   desc.Filter = nearest ? D3D12_FILTER_MIN_MAG_MIP_POINT
      : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
   switch (wrap)
   {
      case RARCH_WRAP_EDGE:
         desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
         break;
      case RARCH_WRAP_REPEAT:
         desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
         break;
      case RARCH_WRAP_MIRRORED_REPEAT:
         desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
         break;
      default:
         desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
         break;
   }
   desc.AddressV       = desc.AddressU;
   desc.AddressW       = desc.AddressU;
   desc.MaxAnisotropy  = 1;
   desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
   desc.MinLOD         = -D3D12_FLOAT32_MAX;
   desc.MaxLOD         =  D3D12_FLOAT32_MAX;
   d3d12->device->lpVtbl->CreateSampler(d3d12->device, &desc, handle);
}

/* A pass's shared sampler table for @key, a sampler a binding (0: none
 * sampled, else 1 + nearest * RARCH_WRAP_MAX + wrap): one whose bindings
 * the pass samples match, held once more, or one made, its other
 * bindings sampling as the first the pass samples. Its sampler_tables
 * index + 1; 0 when there is no room. */
static unsigned d3d12_sampler_table(d3d12_video_t *d3d12,
      const uint8_t *key)
{
   unsigned i, b;
   uint8_t fill                  = 0;
   struct d3d12_sampler_table *t = NULL;
   for (i = 0; i < countof(d3d12->sampler_tables); i++)
   {
      if (!d3d12->sampler_tables[i].refs)
      {
         if (!t)
            t = &d3d12->sampler_tables[i];
         continue;
      }
      for (b = 0; b < SLANG_NUM_BINDINGS; b++)
         if (key[b] && key[b] != d3d12->sampler_tables[i].key[b])
            break;
      if (b == SLANG_NUM_BINDINGS)
      {
         d3d12->sampler_tables[i].refs++;
         return i + 1;
      }
   }
   if (!t || !(t->table = d3d12_descriptor_heap_range_alloc(
               &d3d12->desc.sampler_heap, SLANG_NUM_BINDINGS)).ptr)
      return 0;
   for (b = 0; b < SLANG_NUM_BINDINGS && !fill; b++)
      fill = key[b];
   for (b = 0; b < SLANG_NUM_BINDINGS; b++)
   {
      unsigned code = (key[b] ? key[b] : fill ? fill : 1) - 1;
      D3D12_CPU_DESCRIPTOR_HANDLE handle;
      handle.ptr = t->table.ptr + b * d3d12->desc.sampler_heap.stride;
      t->key[b]  = (uint8_t)(code + 1);
      d3d12_pass_sampler(d3d12, handle, code >= RARCH_WRAP_MAX,
            code % RARCH_WRAP_MAX);
   }
   t->refs = 1;
   return (unsigned)(t - d3d12->sampler_tables) + 1;
}

/* @c's sampler tables, two sets of one a pass, shared: its passes that
 * set no filter sample linearly in the first, nearest in the second.
 * False, with none held, when there is no room. */
static bool d3d12_chain_samplers(d3d12_video_t *d3d12, d3d12_filter_chain_t *c)
{
   unsigned set, i;
   for (set = 0; set < 2; set++)
      for (i = 0; i < c->shader_preset->passes; i++)
      {
         uint8_t key[SLANG_NUM_BINDINGS];
         const texture_sem_t *sem = c->pass[i].semantics.textures;
         memset(key, 0, sizeof(key));
         for (; sem && sem->stage_mask; sem++)
            if (sem->binding < SLANG_NUM_BINDINGS)
               key[sem->binding] = (uint8_t)(1
                  + ((sem->filter == RARCH_FILTER_NEAREST
                     || (set && sem->filter == RARCH_FILTER_UNSPEC))
                     ? RARCH_WRAP_MAX : 0)
                  + (sem->wrap < RARCH_WRAP_MAX ? sem->wrap
                     : RARCH_WRAP_BORDER));
         if (!(c->samplers_held[set][i] = (uint8_t)d3d12_sampler_table(
                     d3d12, key)))
         {
            d3d12_chain_samplers_unref(d3d12, c);
            return false;
         }
      }
   return true;
}

/* The main chain's sampler tables, on its passes. False when there is no
 * room for them. */
static bool d3d12_main_samplers(d3d12_video_t *d3d12)
{
   unsigned i;
   d3d12_filter_chain_t *c = &d3d12->filter;
   if (!d3d12_chain_samplers(d3d12, c))
   {
      /* What was let go may hold them until the GPU is through */
      d3d12_queue_drain(d3d12);
      d3d12_retired_flush(d3d12, true);
      if (!d3d12_chain_samplers(d3d12, c))
      {
         RARCH_ERR("[D3D12] The preset samples in too many ways.\n");
         return false;
      }
   }
   for (i = 0; i < c->shader_preset->passes; i++)
   {
      c->pass[i].samplers.ptr         = d3d12_sampler_table_gpu(d3d12,
            c->samplers_held[0][i]);
      c->pass[i].samplers_nearest.ptr = d3d12_sampler_table_gpu(d3d12,
            c->samplers_held[1][i]);
   }
   return true;
}
#endif

/* Template @c let go by a holder: freed with the last, its lookup
 * textures and sampler tables too. Its clones drew; it never did, but a
 * frame still on the GPU may upload its LUTs (d3d12_own_luts_record). */
static void d3d12_own_unref(d3d12_video_t *d3d12, d3d12_filter_chain_t *c)
{
   unsigned i;
   if (!c || --c->refs)
      return;
   for (i = 0; i < c->shader_preset->luts; i++)
      d3d12_release_texture(d3d12, &c->luts[i]);
   d3d12_chain_samplers_unref(d3d12, c);
   d3d12_chain_free(c, true);
   slang_lent_free(c->lent);
   free(c);
}

static void d3d12_free_shader_preset(d3d12_video_t* d3d12)
{
   unsigned i;
   if (!d3d12->filter.shader_preset)
      return;
   /* The views' chains read its preset; every caller has drained */
   d3d12_retired_flush(d3d12, true);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      if (d3d12->views.chains.preset[i])
         d3d12_views_chain_destroy(d3d12,
               (d3d12_filter_chain_t*)d3d12->views.chains.preset[i]);
      d3d12->views.chains.preset[i] = NULL;
   }
   if (d3d12->media_shader_chain)
   {
      d3d12_views_chain_destroy(d3d12, d3d12->media_shader_chain);
      d3d12->media_shader_chain = NULL;
   }
   d3d12->media_shader_attempted = false;
   slang_lent_free(d3d12->viewer_lent);
   d3d12->viewer_lent   = NULL;
   d3d12->viewer_wanted = false;
   d3d12->viewer_tried  = false;
   d3d12->views.chains.preset_failed = false;
   d3d12_chain_samplers_unref(d3d12, &d3d12->filter);
   d3d12_chain_free(&d3d12->filter, false);
   d3d12->flags &= ~(D3D12_ST_FLAG_INIT_HISTORY | D3D12_ST_FLAG_RESIZE_RTS);
   d3d12_sensor_readers_sync(&d3d12->filter, &d3d12->sensor_readers);
}

static void d3d12_init_pipeline(
      D3D12Device                         device,
      D3DBlob                             vs_code,
      D3DBlob                             ps_code,
      D3DBlob                             gs_code,
      D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc,
      D3D12PipelineState*                 out)
{
   if (vs_code)
   {
      desc->VS.pShaderBytecode = vs_code->lpVtbl->GetBufferPointer(vs_code);
      desc->VS.BytecodeLength  = vs_code->lpVtbl->GetBufferSize(vs_code);
   }
   else
   {
      desc->VS.pShaderBytecode = NULL;
      desc->VS.BytecodeLength  = 0;
   }

   if (ps_code)
   {
      desc->PS.pShaderBytecode = ps_code->lpVtbl->GetBufferPointer(ps_code);
      desc->PS.BytecodeLength  = ps_code->lpVtbl->GetBufferSize(ps_code);
   }
   else
   {
      desc->PS.pShaderBytecode = NULL;
      desc->PS.BytecodeLength  = 0;
   }

   if (gs_code)
   {
      desc->GS.pShaderBytecode = gs_code->lpVtbl->GetBufferPointer(gs_code);
      desc->GS.BytecodeLength  = gs_code->lpVtbl->GetBufferSize(gs_code);
   }
   else
   {
      desc->GS.pShaderBytecode = NULL;
      desc->GS.BytecodeLength  = 0;
   }

   d3d12_create_pipeline(device, desc, out);
}

static void d3d12_views_free_chains(d3d12_video_t *d3d12, unsigned first);

/* The media viewer's chain let go behind the fence. False where it can't
 * be remembered: it is still there. */
static bool d3d12_media_chain_let_go(d3d12_video_t *d3d12)
{
   struct d3d12_retired r;
   if (!(r.chain = d3d12->media_shader_chain))
      return true;
   r.texture = NULL;
   r.object  = NULL;
   r.fence   = d3d12->queue.fenceValue + 1;
   r.slot    = 0;
   r.gen     = 0;
   if (!d3d12_retired_push(d3d12, &r))
      return false;
   d3d12->media_shader_chain = NULL;
   return true;
}

/* The main chain and its preset let go behind the fence, with nothing
 * waited for, and the views' and the media viewer's made from it. False
 * where one can't be remembered: it is still there, and reads the
 * preset. */
static bool d3d12_shader_preset_let_go(d3d12_video_t *d3d12)
{
   unsigned i;
   struct d3d12_retired r;
   d3d12_filter_chain_t *c   = &d3d12->filter;
   d3d12_filter_chain_t *old;
   if (!c->shader_preset)
      return false;
   r.texture           = NULL;
   r.object            = NULL;
   r.fence             = d3d12->queue.fenceValue + 1;
   r.slot              = 0;
   r.gen               = 0;
   d3d12_views_free_chains(d3d12, 0);
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (d3d12->views.chains.preset[i])
         return false;
   if (!d3d12_media_chain_let_go(d3d12))
      return false;
   if (!(old = (d3d12_filter_chain_t*)malloc(sizeof(*old))))
      return false;
   memcpy(old, c, sizeof(*old));
   /* The driver's: the frame is uploaded into it without a chain too */
   memset(&old->history[0], 0, sizeof(old->history[0]));
   memset(&old->rtv_heap, 0, sizeof(old->rtv_heap));
   old->tpl            = NULL;
   old->num_tables     = 0;
   old->tables.ptr     = 0;
   old->sensor_readers = 0;
   old->whole          = true;
   r.chain             = old;
   if (!d3d12_retired_push(d3d12, &r))
   {
      free(old);
      return false;
   }
   /* Its sampler tables with it, and the rest as d3d12_chain_free()
    * leaves it */
   memset(c->samplers_held, 0, sizeof(c->samplers_held));
   memset(c->pass, 0, sizeof(c->pass));
   memset(&c->history[1], 0,
         sizeof(c->history[1]) * d3d12_chain_history(c));
   memset(c->luts, 0, sizeof(c->luts));
   c->shader_preset                  = NULL;
   d3d12->media_shader_attempted     = false;
   slang_lent_free(d3d12->viewer_lent);
   d3d12->viewer_lent                = NULL;
   d3d12->viewer_wanted              = false;
   d3d12->viewer_tried               = false;
   d3d12->views.chains.preset_failed = false;
   d3d12->flags &= ~(D3D12_ST_FLAG_INIT_HISTORY | D3D12_ST_FLAG_RESIZE_RTS);
   d3d12_sensor_readers_sync(c, &d3d12->sensor_readers);
   return true;
}

/* The preset gone, and the queue drained only where it has to be. With
 * @next another comes, whose texture tables are its frame slot's, written
 * once that frame is through; its sampler tables are written before they
 * are first held (d3d12_sampler_table). */
static void d3d12_shader_preset_drop(d3d12_video_t *d3d12, bool next)
{
   if (     (  !d3d12->filter.shader_preset
            || d3d12_shader_preset_let_go(d3d12))
         && (  !next
            || (d3d12->desc.pass_tables_alt.ptr && d3d12->queue.fence)))
      return;
   d3d12_queue_drain(d3d12);
   d3d12_free_shader_preset(d3d12);
}

/* ---- Deferred (per-frame) shader loading for D3D12 ---- */

typedef struct d3d12_deferred_pass
{
   D3D12PipelineState     pipe;
   D3D12PipelineState     viewer_pipe;
   D3D12PipelineState     alpha_pipe;
   pass_semantics_t       viewer_semantics;
   char                  *viewer_vs_src, *viewer_ps_src;
   bool                   viewer; /* viewer_only: it reads the frame */
   pass_semantics_t       semantics;
   D3D12Resource          buffers[SLANG_CBUFFER_MAX];
   D3D12_CONSTANT_BUFFER_VIEW_DESC buffer_view[SLANG_CBUFFER_MAX];
   /* The pass's HLSL and the name it is compiled under, handed from the
    * step to the build, which frees them */
   char                  *vs_src;
   char                  *ps_src;
   char                  *path;
   bool                   last;   /* also built as alpha_pipe */
} d3d12_deferred_pass_t;

/* A pass is built - its stages compiled, its pipeline and buffers made
 * - on the task threads, several at once, after the step that
 * processed it.  The load and each build hold a reference to the
 * state; the builds a load still waits on are counted in building. */
typedef struct d3d12_deferred_state
{
   retro_atomic_int_t     refs;
   retro_atomic_int_t     building;
   retro_atomic_int_t     failed;   /* a build failed: the load ends */
   struct video_shader   *shader_preset;
   d3d12_deferred_pass_t  passes[GFX_MAX_SHADERS];
   struct slang_text_target  text;     /* what the steps want of a pass */
   bool                   frame_rect;   /* read at begin: the step's thread reads no flags */
   bool                   smooth;
   bool                   viewer_colour;
   /* d3d12_viewer_load_begin(): shader_preset is the chain's, only read,
    * with what a pass would write to it in viewer_lent */
   slang_lent_t           *viewer_lent;
   bool                   viewer_only;
   bool                   viewer_now; /* waited for: no tasks */
   /* A screen's load: the template its passes go into, its lent preset
    * read through shader_preset, and the LUTs they read, made on
    * the task thread for the finalize to install */
   d3d12_filter_chain_t  *tpl;
   d3d12_texture_t        luts[GFX_MAX_TEXTURES];
   d3d_pass_codes_t       codes;    /* what the builds compiled */
} d3d12_deferred_state_t;

static unsigned d3d12_hdr_output_mode(const d3d12_video_t *video)
{
#ifdef HAVE_DXGI_HDR
   if (video->flags & D3D12_ST_FLAG_HDR_ENABLE)
      return video->chain.bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16 ? 2 :
         (video->chain.bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_10 ? 1 : 0);
#else
   (void)video;
#endif
   return 0;
}

/* LUT @t uploaded by @cmd, which is the last to read its buffer */
static void d3d12_lut_record(d3d12_video_t *d3d12,
      D3D12GraphicsCommandList cmd, d3d12_texture_t *t)
{
   struct d3d12_retired r;
   d3d12_upload_texture(cmd, t, d3d12);
   r.texture = NULL;
   r.object  = (IUnknown*)t->upload_buffer;
   r.chain   = NULL;
   r.fence   = t->upload_fence;
   r.slot    = 0;
   r.gen     = 0;
   /* kept with the texture where it can't be remembered */
   if (d3d12_retired_push(d3d12, &r))
      t->upload_buffer = NULL;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* A LUT whose rows are decoded into its upload buffer */
struct d3d12_lut_rows
{
   D3D12Device      device;
   d3d12_texture_t *texture;
   uint8_t         *mapped;
   bool             mipmap;
};

static void *d3d12_lut_rows_begin(void *user, unsigned width, unsigned height)
{
   D3D12_RANGE read_range;
   struct d3d12_lut_rows *rows = (struct d3d12_lut_rows*)user;
   d3d12_texture_t *t          = rows->texture;

   t->desc.Width     = width;
   t->desc.Height    = height;
   t->desc.Format    = DXGI_FORMAT_R8G8B8A8_UNORM;
   t->desc.MipLevels = rows->mipmap ? UINT16_MAX : 0;
   t->box_mips       = true;
   /* typed as asked for on every device, the levels' UAVs too */
   if (     !d3d12_init_texture_resource(rows->device, t, NULL)
         || t->desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
      return NULL;
   d3d12_texture_upload_init(rows->device, t);

   read_range.Begin = 0;
   read_range.End   = 0;
   if (     !t->upload_buffer
         || FAILED(t->upload_buffer->lpVtbl->Map(t->upload_buffer, 0,
               &read_range, (void**)&rows->mapped)))
      rows->mapped  = NULL;
   if (!rows->mapped)
      return NULL;
   rows->mapped    += t->layout.Offset;
   return rows;
}

static void d3d12_lut_rows_put(void *user, unsigned y, const uint8_t *px)
{
   const struct d3d12_lut_rows *rows = (const struct d3d12_lut_rows*)user;
   memcpy(rows->mapped + (size_t)y * rows->texture->layout.Footprint.RowPitch,
         px, (size_t)rows->texture->desc.Width * sizeof(uint32_t));
}

static bool d3d12_lut_rows_finish(void *user, uint32_t **pixels,
      unsigned *width, unsigned *height)
{
   const struct d3d12_lut_rows *rows = (const struct d3d12_lut_rows*)user;
   *pixels               = NULL;
   *width                = (unsigned)rows->texture->desc.Width;
   *height               = rows->texture->desc.Height;
   rows->texture->dirty  = true;
   return true;
}

static void d3d12_lut_rows_release(void *user)
{
   struct d3d12_lut_rows *rows = (struct d3d12_lut_rows*)user;
   rows->texture->upload_buffer->lpVtbl->Unmap(
         rows->texture->upload_buffer, 0, NULL);
   rows->mapped                = NULL;
}

/* @lut's file made into the texture @t, all but its views, and staged for
 * a command list to upload: on any thread. False when the file can't be
 * read; a texture the device won't make is left without a handle. */
static bool d3d12_lut_read(D3D12Device device, d3d12_texture_t *t,
      const struct video_shader_lut *lut)
{
   struct texture_image image;
   image_texture_request_t req;
   struct d3d12_lut_rows rows;
   struct image_row_sink_context ctx;

   memset(t, 0, sizeof(*t));
   memset(&image, 0, sizeof(image));
   memset(&req, 0, sizeof(req));
   req.rgba          = true;
   rows.device       = device;
   rows.texture      = t;
   rows.mapped       = NULL;
   rows.mipmap       = lut->mipmap;
   ctx.sink.begin    = NULL;
   ctx.sink.put      = d3d12_lut_rows_put;
   ctx.sink.finish   = d3d12_lut_rows_finish;
   ctx.sink.release  = d3d12_lut_rows_release;
   ctx.begin_context = d3d12_lut_rows_begin;
   ctx.user          = &rows;

   if (!image_texture_load_request_sink(&image, lut->path, &req, 1, &ctx.sink))
   {
      RARCH_ERR("[D3D12] Failed to load LUT: \"%s\".\n", lut->path);
      d3d12_release_texture(NULL, t);
      memset(t, 0, sizeof(*t));
      return false;
   }

   /* Decoded whole, by a decoder without rows or for want of the
    * buffer */
   if (image.pixels)
   {
      d3d12_release_texture(NULL, t);
      memset(t, 0, sizeof(*t));
      t->desc.Width     = image.width;
      t->desc.Height    = image.height;
      t->desc.Format    = DXGI_FORMAT_R8G8B8A8_UNORM;
      t->desc.MipLevels = lut->mipmap ? UINT16_MAX : 0;
      t->box_mips       = true;
      if (d3d12_init_texture_resource(device, t, NULL))
      {
         d3d12_texture_upload_init(device, t);
         d3d12_update_texture(image.width, image.height, 0,
               DXGI_FORMAT_R8G8B8A8_UNORM, image.pixels, t);
      }
   }
   image_texture_free(&image);
   return true;
}

/* @luts, as d3d12_lut_read() made them, moved into @c's; the next frame's
 * command list uploads them */
static void d3d12_luts_install(d3d12_video_t *d3d12, d3d12_filter_chain_t *c,
      d3d12_texture_t *luts)
{
   unsigned i;
   for (i = 0; i < c->shader_preset->luts; i++)
   {
      d3d12_texture_t *t = &c->luts[i];
      if (!luts[i].handle)
         continue;
      *t          = luts[i];
      memset(&luts[i], 0, sizeof(luts[i]));
      t->srv_heap = &d3d12->desc.srv_heap;
      d3d12_init_texture_views(d3d12->device, t);
   }
}

/* The LUTs @read marks made into @luts, false if one can't be read: one
 * no pass samples or takes the size of is never decoded */
static bool d3d12_luts_read(D3D12Device device, d3d12_texture_t *luts,
      const struct video_shader *preset, const uint8_t *read)
{
   unsigned i;
   for (i = 0; i < preset->luts; i++)
      if (read[i] && !d3d12_lut_read(device, &luts[i], &preset->lut[i]))
         return false;
   return true;
}

/* The preset's LUTs, loaded once every pass is processed */
static bool d3d12_load_luts(d3d12_video_t *d3d12)
{
   unsigned i;
   bool ret;
   uint8_t read[GFX_MAX_TEXTURES];
   d3d12_filter_chain_t *c           = &d3d12->filter;
   const struct video_shader *preset = c->shader_preset;
   d3d12_texture_t *luts             = (d3d12_texture_t*)
      calloc(GFX_MAX_TEXTURES, sizeof(*luts));
   if (!luts)
      return false;
   memset(read, 0, sizeof(read));
   for (i = 0; i < preset->passes; i++)
      slang_semantics_luts_read(&c->pass[i].semantics,
            &c->luts[0], &c->luts[0].size_data,
            sizeof(*c->luts), preset->luts, read);
   ret = d3d12_luts_read(d3d12->device, luts, preset, read);
   /* on failure the preset's release takes those that were made */
   d3d12_luts_install(d3d12, c, luts);
   free(luts);
   return ret;
}
#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* A template for lent preset @preset's passes, which only reads it,
 * held once */
static d3d12_filter_chain_t *d3d12_own_template(
      const struct video_shader *preset)
{
   d3d12_filter_chain_t *c = (d3d12_filter_chain_t*)calloc(1, sizeof(*c));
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

#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
/* A load for the preset on screen: its passes' variants for HDR pictures,
 * which one was drawn without. False if there are none to build. */
static bool d3d12_viewer_load_begin(d3d12_video_t *d3d12,
      shader_load_deferred_t *deferred)
{
   unsigned i;
   d3d12_deferred_state_t *ds;
   bool wanted        = d3d12->viewer_wanted;
   d3d12->viewer_wanted = false;
   if (     !wanted || d3d12->viewer_tried || !d3d12->filter.shader_preset
         || !(d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE))
      return false;
   if (!(ds = (d3d12_deferred_state_t*)calloc(1, sizeof(*ds))))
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
   ds->shader_preset         = d3d12->filter.shader_preset;
   for (i = 0; i < ds->shader_preset->passes; i++)
      ds->passes[i].viewer   = d3d12->filter.pass[i].semantics.reads_frame;
   deferred->total_passes    = ds->shader_preset->passes;
   deferred->step_any_thread = d3d_compiler_load();
   deferred->driver_data     = ds;
   return true;
}

/* Those built are the chain's, and the viewer's next chain has them */
static void d3d12_viewer_install(d3d12_video_t *d3d12,
      d3d12_deferred_state_t *ds)
{
   unsigned i;
   d3d12->viewer_tried = true;
   /* No memory to let the viewer's chain go behind the fence: it stays,
    * and HDR pictures go without this preset */
   if (!d3d12_media_chain_let_go(d3d12))
      return;
   d3d12->media_shader_attempted = false;
   for (i = 0; i < ds->shader_preset->passes; i++)
   {
      d3d12_pass_t *pass         = &d3d12->filter.pass[i];
      d3d12_deferred_pass_t *from = &ds->passes[i];
      if (!from->viewer_pipe || pass->viewer_pipe)
         continue;
      pass->viewer_pipe         = from->viewer_pipe;
      from->viewer_pipe         = NULL;
      pass->viewer_semantics    = from->viewer_semantics;
      memset(&from->viewer_semantics, 0, sizeof(from->viewer_semantics));
   }
   slang_lent_free(d3d12->viewer_lent);
   d3d12->viewer_lent  = ds->viewer_lent;
   ds->viewer_lent     = NULL;
}
#endif

static bool d3d12_shader_load_begin(void *data,
      shader_load_deferred_t *deferred)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   d3d12_deferred_state_t *ds;

   if (!d3d12)
      return false;

   if (deferred->type != RARCH_SHADER_SLANG)
      return false;

   if (deferred->views)
#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
      return d3d12_viewer_load_begin(d3d12, deferred);
#else
      return false;
#endif

   ds = (d3d12_deferred_state_t*)calloc(1, sizeof(*ds));
   if (!ds)
      return false;
   retro_atomic_int_init(&ds->refs, 1);
   retro_atomic_int_init(&ds->building, 0);
   retro_atomic_int_init(&ds->failed, 0);

   /* A screen's preset was parsed by the frontend */
   if (deferred->lent)
   {
      if (     !(ds->tpl = d3d12_own_template(deferred->lent))
            || !video_shader_check_hdr_output(deferred->lent,
               d3d12_hdr_output_mode(d3d12)))
      {
         d3d12_own_unref(d3d12, ds->tpl);
         free(ds);
         return false;
      }
      ds->shader_preset = ds->tpl->shader_preset;
   }
   else
   {
      ds->shader_preset = video_shader_deferred_preset(deferred);
      if (     !ds->shader_preset
            || !video_shader_check_hdr_output(ds->shader_preset, d3d12_hdr_output_mode(d3d12)))
      {
         free(ds->shader_preset);
         free(ds);
         return false;
      }
   }

   deferred->total_passes = ds->shader_preset->passes;

   RARCH_LOG("[D3D12] Deferred: prepared %u passes for \"%s\".\n",
         deferred->total_passes, deferred->preset_path);

   /* A pass is D3DCompile and the device's object creation, both
    * free-threaded; the context is used in the finalizing step only.
    * So the passes may be built on the task thread, and their builds
    * several at once, with the compiler loaded here first. */
   deferred->step_any_thread = d3d_compiler_load();
   ds->text.hlsl             = true;
   ds->text.version          = 50;
   deferred->text            = &ds->text;
   deferred->preset          = ds->shader_preset;
   ds->frame_rect            = (d3d12->flags & D3D12_ST_FLAG_HW_IFACE_ENABLE) != 0;
   ds->smooth                = ds->tpl || d3d12->smooth;
#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
   /* no viewer for a screen's own chain */
   ds->viewer_colour = !ds->tpl && d3d12->viewer_used
      && (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) != 0;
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
 * pass's own then, and an HDR picture without the preset
 * (d3d12_viewer_built()), as where its pipeline can't be made. */
static bool d3d12_process_viewer(struct video_shader *preset,
      slang_lent_t *lent, unsigned i,
      semantics_map_t *map, float *rows, pass_semantics_t *sem)
{
   unsigned j;
   map->viewer_colour = true;
   map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR0] = rows;
   map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR1] = rows + 4;
   map->uniforms[SLANG_SEMANTIC_VIEWER_COLOUR2] = rows + 8;
   if (lent ? slang_process_lent(preset, lent, i, RARCH_SHADER_HLSL, 50,
            map, sem)
         : slang_process(preset, i, RARCH_SHADER_HLSL, 50, map, sem))
      return true;
   RARCH_WARN("[D3D12] Pass %u can't convert a viewer's HDR picture.\n", i);
   free(sem->textures);
   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      free(sem->cbuffers[j].uniforms);
   memset(sem, 0, sizeof(*sem));
   return false;
}

/* A pass's pipeline into @format, its two stages compiled or taken from
 * @codes; unless @alpha is NULL, that is one that blends by the factor.
 * On any thread. */
static bool d3d12_pass_pipeline(D3D12Device device, D3D12RootSignature root,
      d3d_pass_codes_t *codes, const char *vs, const char *ps,
      const char *path, glslang_format format,
      D3D12PipelineState *out, D3D12PipelineState *alpha)
{
   static const D3D12_INPUT_ELEMENT_DESC input[] = {
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d12_vertex_t, position),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d12_vertex_t, texcoord),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
   };
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = { root };
   d3d_pass_code_t vs_code, ps_code;

   if (     !d3d_pass_code_get(codes, vs, path, "vs_5_0", &vs_code)
         || !d3d_pass_code_get(codes, ps, path, "ps_5_0", &ps_code))
      return false;

   desc.VS.pShaderBytecode             = vs_code.data;
   desc.VS.BytecodeLength              = vs_code.len;
   desc.PS.pShaderBytecode             = ps_code.data;
   desc.PS.BytecodeLength              = ps_code.len;
   desc.BlendState.RenderTarget[0].RenderTargetWriteMask =
      D3D12_COLOR_WRITE_ENABLE_ALL;
   desc.RTVFormats[0]                  = glslang_format_to_dxgi(format);
   desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   desc.InputLayout.pInputElementDescs = input;
   desc.InputLayout.NumElements        = countof(input);
   d3d12_create_pipeline(device, &desc, out);
   if (alpha)
   {
      desc.BlendState.RenderTarget[0]  = d3d12_blend_factor_desc;
      d3d12_create_pipeline(device, &desc, alpha);
   }
   return *out != NULL;
}

/* The last holder frees what the passes made: the load's, or a build
 * still running when the load ended. */
static void d3d12_deferred_state_unref(d3d12_deferred_state_t *ds)
{
   unsigned i;

   if (retro_atomic_fetch_add_int(&ds->refs, -1) != 1)
      return;

   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      unsigned j;
      Release(ds->passes[i].pipe);
      Release(ds->passes[i].viewer_pipe);
      Release(ds->passes[i].alpha_pipe);
      free(ds->passes[i].viewer_semantics.textures);
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
         free(ds->passes[i].viewer_semantics.cbuffers[j].uniforms);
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

/* The load lets go: the LUTs and the preset now, the passes with the
 * last build. */
static void d3d12_deferred_state_free(
      d3d12_video_t *d3d12,
      d3d12_deferred_state_t *ds)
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
      d3d12_own_unref(d3d12, ds->tpl);
      ds->tpl           = NULL;
      ds->shader_preset = NULL;
   }
   for (i = 0; i < GFX_MAX_TEXTURES; i++)
      d3d12_release_texture(NULL, &ds->luts[i]);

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

   d3d12_deferred_state_unref(ds);
}

/* Pass @i's stages compiled and its pipeline and buffers made, on
 * whichever thread: everything it reads was written before the handoff
 * and nothing else writes it until building drops. */
static void d3d12_deferred_build_pass(D3D12Device device,
      D3D12RootSignature root, D3D12_HEAP_TYPE heap,
      d3d12_deferred_state_t *ds, unsigned i)
{
   d3d12_deferred_pass_t *p = &ds->passes[i];
   unsigned j;

   if (p->ps_src)
      d3d12_pass_pipeline(device, root, &ds->codes, p->vs_src, p->ps_src,
            p->path, p->semantics.format, &p->pipe,
            p->last ? &p->alpha_pipe : NULL);

   if (p->viewer_vs_src)
      d3d12_pass_pipeline(device, root, &ds->codes,
            p->viewer_vs_src, p->viewer_ps_src, p->path,
            p->viewer_semantics.format, &p->viewer_pipe, NULL);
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

   if (!p->pipe)
   {
      if (!retro_atomic_load_acquire_int(&ds->codes.dropped))
         RARCH_ERR("[D3D12] Deferred: failed to create pipeline for pass %u.\n", i);
      retro_atomic_store_release_int(&ds->failed, 1);
      return;
   }

   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      unsigned size = p->semantics.cbuffers[j].size;
      if (!size) continue;
      d3d12_cb_create(device, heap, &p->buffer_view[j], size, &p->buffers[j]);
      if (!p->buffers[j])
      {
         retro_atomic_store_release_int(&ds->failed, 1);
         return;
      }
   }
}

struct d3d12_build_task
{
   D3D12Device             device;  /* one reference */
   D3D12RootSignature      root;    /* one reference */
   D3D12_HEAP_TYPE         heap;
   d3d12_deferred_state_t *ds;      /* one reference */
   unsigned                pass;
};

static void d3d12_build_task_handler(retro_task_t *task)
{
   struct d3d12_build_task *b = (struct d3d12_build_task*)task->state;
   /* nor is one still queued as the program ends begun */
   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      retro_atomic_store_release_int(&b->ds->failed, 1);
   /* a load that ended needs none of what is still queued */
   if (!retro_atomic_load_acquire_int(&b->ds->failed))
      d3d12_deferred_build_pass(b->device, b->root, b->heap, b->ds, b->pass);
   /* publishes the pass to the step that waits on building */
   retro_atomic_fetch_add_int(&b->ds->building, -1);
   Release(b->root);
   Release(b->device);
   d3d12_deferred_state_unref(b->ds);
   free(b);
   task->state = NULL;
   task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
}

/* Pass @i built beside the frame and the other passes when the task
 * queue runs on threads; here and now otherwise. */
static void d3d12_deferred_build(d3d12_video_t *d3d12,
      d3d12_deferred_state_t *ds, unsigned i)
{
   struct d3d12_build_task *b;
   retro_task_t *task;

   if (     task_queue_is_threaded() && !ds->viewer_now
         && (b = (struct d3d12_build_task*)malloc(sizeof(*b))))
   {
      if ((task = task_init()))
      {
         b->device = d3d12->device;
         b->root   = d3d12->desc.sl_rootSignature;
         b->heap   = d3d12->cpu_write_heap;
         b->ds     = ds;
         b->pass   = i;
         b->device->lpVtbl->AddRef(b->device);
         b->root->lpVtbl->AddRef(b->root);
         retro_atomic_fetch_add_int(&ds->refs, 1);
         retro_atomic_fetch_add_int(&ds->building, 1);
         task->handler = d3d12_build_task_handler;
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
         Release(b->root);
         Release(b->device);
         free(task);
      }
      free(b);
   }
   d3d12_deferred_build_pass(d3d12->device, d3d12->desc.sl_rootSignature,
         d3d12->cpu_write_heap, ds, i);
}

/* A hardware core's frame may lie in the corner of a larger texture:
 * the preset's passes are rewritten to read it there where they can,
 * through @c's frame_rect. */
static void d3d12_frame_rect_semantics(d3d12_filter_chain_t *c,
      semantics_map_t *map, bool enabled, bool smooth)
{
   if (!enabled)
      return;
   map->uniforms[SLANG_SEMANTIC_ORIGINAL_RECT]   = c->frame_rect.values;
   map->uniforms[SLANG_SEMANTIC_ORIGINAL_CLAMP]  = c->frame_rect.values + 4;
   map->uniforms[SLANG_SEMANTIC_ORIGINAL_TEXELS] = c->frame_rect.values + 8;
   /* An own chain's is rewritten for smooth: its nearest samplers read
    * it too, but under border wrap fade the frame's outer half texel */
   map->frame_smooth                             = smooth;
}
#endif

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* The built passes of @ds into @c */
static void d3d12_deferred_install(d3d12_deferred_state_t *ds,
      d3d12_filter_chain_t *c, unsigned passes)
{
   unsigned i;
   for (i = 0; i < passes; i++)
   {
      c->pass[i].viewer_pipe = ds->passes[i].viewer_pipe;
      ds->passes[i].viewer_pipe = NULL;
      c->pass[i].viewer_semantics = ds->passes[i].viewer_semantics;
      memset(&ds->passes[i].viewer_semantics, 0, sizeof(ds->passes[i].viewer_semantics));
      c->pass[i].pipe = ds->passes[i].pipe;
      ds->passes[i].pipe  = NULL; /* ownership transferred */
      c->pass[i].alpha_pipe = ds->passes[i].alpha_pipe;
      ds->passes[i].alpha_pipe = NULL;

      c->pass[i].semantics = ds->passes[i].semantics;
      memset(&ds->passes[i].semantics, 0,
            sizeof(ds->passes[i].semantics));

      memcpy(c->pass[i].buffers,
            ds->passes[i].buffers,
            sizeof(ds->passes[i].buffers));
      memset(ds->passes[i].buffers, 0,
            sizeof(ds->passes[i].buffers));

      memcpy(c->pass[i].buffer_view,
            ds->passes[i].buffer_view,
            sizeof(ds->passes[i].buffer_view));
   }
}

/* The LUTs the passes made for @c read, made into @ds for its finalize to
 * install; false if one can't be read */
static bool d3d12_deferred_luts_read(D3D12Device device,
      d3d12_deferred_state_t *ds,
      const d3d12_filter_chain_t *c)
{
   unsigned i;
   uint8_t read[GFX_MAX_TEXTURES];
   const struct video_shader *preset = ds->shader_preset;
   memset(read, 0, sizeof(read));
   for (i = 0; i < preset->passes; i++)
      slang_semantics_luts_read(&ds->passes[i].semantics,
            &c->luts[0], &c->luts[0].size_data,
            sizeof(*c->luts), preset->luts, read);
   return d3d12_luts_read(device, ds->luts, preset, read);
}

static void d3d12_own_finalize(d3d12_video_t *d3d12,
      shader_load_deferred_t *deferred, d3d12_deferred_state_t *ds);
#endif

static bool d3d12_shader_load_step(void *data,
      shader_load_deferred_t *deferred)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d12_video_t *d3d12          = (d3d12_video_t*)data;
   d3d12_deferred_state_t *ds    =
      (d3d12_deferred_state_t*)deferred->driver_data;
   unsigned pass                 = deferred->current_pass;
   d3d12_filter_chain_t *c;

   if (!d3d12 || !ds)
   {
      deferred->state = SHADER_LOAD_FAILED;
      return false;
   }
   /* a screen's load builds into its template */
   c = ds->tpl ? ds->tpl : &d3d12->filter;

   /* A build that failed ends the load at the next step, as one that
    * failed in the step itself did; builds still running let go of the
    * state when they return. */
   if (     retro_atomic_load_acquire_int(&ds->failed)
         && deferred->state == SHADER_LOAD_COMPILING)
   {
      d3d12_deferred_state_free(d3d12, ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   if (pass < deferred->total_passes)
   {
      d3d12_texture_t *source;
      unsigned i = pass;

      if (!ds->viewer_only)
         RARCH_LOG("[D3D12] Deferred: compiling pass %u/%u...\n",
               pass + 1, deferred->total_passes);

      /* Build semantics map pointing at real c->pass[].rt and
       * c->history[] — the pointers are stored but only dereferenced
       * at render time after completion. */
      source = (i == 0)
         ? &c->history[0]
         : &c->pass[i - 1].rt;

      {
         semantics_map_t semantics_map = {
            {
               { &c->history[0], 0,
                  &c->history[0].size_data, 0 },
               { source, 0,
                  &source->size_data, 0 },
               { &c->history[0],
                  sizeof(*c->history),
                  &c->history[0].size_data,
                  sizeof(*c->history) },
               { &c->pass[0].rt, sizeof(*c->pass),
                  &c->pass[0].rt.size_data,
                  sizeof(*c->pass) },
               { &c->pass[0].feedback, sizeof(*c->pass),
                  &c->pass[0].feedback.size_data,
                  sizeof(*c->pass) },
               /* the LUTs are the chain's, loaded at the install */
               { &c->luts[0], sizeof(*c->luts),
                  &c->luts[0].size_data, sizeof(*c->luts) },
            },
            {
               i == ds->shader_preset->passes - 1
                  ? &c->mvp_last_pass : &d3d12->identity,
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
         d3d12_frame_rect_semantics(c, &semantics_map, ds->frame_rect,
               ds->smooth);
         semantics_map.include_cache = deferred->include_cache;
         if (ds->viewer_only)
         {
            if (     ds->passes[i].viewer
                  && d3d12_process_viewer(ds->shader_preset,
                     ds->viewer_lent, i, &semantics_map,
                     c->pass[i].viewer_colour_rows,
                     &ds->passes[i].viewer_semantics))
            {
               ds->passes[i].viewer_vs_src  = ds->viewer_lent->vertex[i];
               ds->passes[i].viewer_ps_src  = ds->viewer_lent->fragment[i];
               ds->viewer_lent->vertex[i]   = NULL;
               ds->viewer_lent->fragment[i] = NULL;
               ds->passes[i].path = strdup(ds->shader_preset->pass[i].source.path);
               d3d12_deferred_build(d3d12, ds, i);
            }
            deferred->current_pass++;
            return true;
         }
         if (!(ds->tpl
                  ? slang_process_lent(ds->shader_preset, c->lent, i,
                     RARCH_SHADER_HLSL, 50, &semantics_map,
                     &ds->passes[i].semantics)
                  : slang_process(
                  ds->shader_preset, i, RARCH_SHADER_HLSL, 50,
                  &semantics_map, &ds->passes[i].semantics)))
         {
            RARCH_ERR("[D3D12] Deferred: failed to process pass %u.\n", i);
            d3d12_deferred_state_free(d3d12, ds);
            deferred->state      = SHADER_LOAD_FAILED;
            deferred->driver_data = NULL;
            return false;
         }

         /* The HLSL to the build, which compiles it and makes the
          * pass's pipeline and buffers */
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
               && d3d12_process_viewer(ds->shader_preset, NULL, i, &semantics_map,
                  d3d12->filter.pass[i].viewer_colour_rows,
                  &ds->passes[i].viewer_semantics))
         {
            ds->passes[i].viewer_vs_src = ds->shader_preset->pass[i].source.string.vertex;
            ds->passes[i].viewer_ps_src = ds->shader_preset->pass[i].source.string.fragment;
            ds->shader_preset->pass[i].source.string.vertex = NULL;
            ds->shader_preset->pass[i].source.string.fragment = NULL;
         }
         ds->passes[i].last = i + 1 == deferred->total_passes;
         d3d12_deferred_build(d3d12, ds, i);
         /* the LUTs read here, off the video thread, once every pass has
          * said which it reads */
         if (     ds->passes[i].last
               && !d3d12_deferred_luts_read(d3d12->device, ds, c))
         {
            d3d12_deferred_state_free(d3d12, ds);
            deferred->state       = SHADER_LOAD_FAILED;
            deferred->driver_data = NULL;
            return false;
         }
      }

      deferred->current_pass++;
      /* a build made here and now that failed ends the load now */
      if (retro_atomic_load_acquire_int(&ds->failed))
      {
         d3d12_deferred_state_free(d3d12, ds);
         deferred->state       = SHADER_LOAD_FAILED;
         deferred->driver_data = NULL;
         return false;
      }
      return true;
   }

   /* Cancellation check */
   if (deferred->state != SHADER_LOAD_COMPILING)
   {
      RARCH_LOG("[D3D12] Deferred: cancelled, cleaning up.\n");
      d3d12_deferred_state_free(d3d12, ds);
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
      d3d12_deferred_state_free(d3d12, ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   /* All passes compiled — install */
   RARCH_LOG("[D3D12] Deferred: finalizing...\n");

#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
   if (ds->viewer_only)
   {
      d3d12_viewer_install(d3d12, ds);
      d3d12_deferred_state_free(d3d12, ds);
      deferred->state       = SHADER_LOAD_DONE;
      deferred->driver_data = NULL;
      return false;
   }
#endif

   if (ds->tpl)
   {
      d3d12_own_finalize(d3d12, deferred, ds);
      d3d12_deferred_state_free(d3d12, ds);
      deferred->driver_data = NULL;
      return false;
   }

   d3d12_shader_preset_drop(d3d12, true);

   /* Install preset */
   d3d12->filter.shader_preset = ds->shader_preset;
   ds->shader_preset    = NULL; /* ownership transferred */
   d3d12_deferred_install(ds, &d3d12->filter, deferred->total_passes);
   if (!d3d12_main_samplers(d3d12)) /* and drained */
   {
      d3d12_free_shader_preset(d3d12);
      d3d12_deferred_state_free(d3d12, ds);
      deferred->state       = SHADER_LOAD_FAILED;
      deferred->driver_data = NULL;
      return false;
   }

   /* Install per-pass state */
   {
      unsigned i;
      for (i = 0; i < deferred->total_passes; i++)
      {
         /* Set up descriptor heap pointers */
#ifdef HAVE_DXGI_HDR
         d3d12->filter.pass[i].rt.rt_view.ptr =
            d3d12->desc.rtv_heap.cpu.ptr +
            (countof(d3d12->chain.renderTargets) + 1 + (2 * i))
            * d3d12->desc.rtv_heap.stride;
#else
         d3d12->filter.pass[i].rt.rt_view.ptr =
            d3d12->desc.rtv_heap.cpu.ptr +
            (countof(d3d12->chain.renderTargets) + (2 * i))
            * d3d12->desc.rtv_heap.stride;
#endif
         d3d12->filter.pass[i].feedback.rt_view.ptr =
            d3d12->filter.pass[i].rt.rt_view.ptr +
            d3d12->desc.rtv_heap.stride;

         /* The tables d3d12_init_descriptors() made the pass, which
          * d3d12_chain_free() forgot */
         d3d12->filter.pass[i].textures.ptr =
            d3d12->desc.srv_heap.gpu.ptr +
            i * SLANG_NUM_BINDINGS * d3d12->desc.srv_heap.stride;
         d3d12->filter.pass[i].textures_alt.ptr =
            d3d12->desc.pass_tables_alt.ptr
            ? d3d12->desc.pass_tables_alt.ptr - d3d12->desc.srv_heap.cpu.ptr
               + d3d12->desc.srv_heap.gpu.ptr
               + i * SLANG_NUM_BINDINGS * d3d12->desc.srv_heap.stride
            : 0;
      }
      d3d12_sensor_readers_sync(&d3d12->filter, &d3d12->sensor_readers);
   }

   d3d12_luts_install(d3d12, &d3d12->filter, ds->luts);

#ifdef HAVE_DXGI_HDR
   if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
      d3d12_hdr_apply_preset(d3d12);
#endif

   d3d12->flags |= D3D12_ST_FLAG_INIT_HISTORY | D3D12_ST_FLAG_RESIZE_RTS;

   d3d12->viewer_tried = ds->viewer_colour;
   d3d12->viewer_used  = false;
   deferred->state = SHADER_LOAD_DONE;
   RARCH_LOG("[D3D12] Deferred: shader loaded successfully.\n");

   /* with the decoded LUTs */
   d3d12_deferred_state_free(d3d12, ds);
   deferred->driver_data = NULL;
   return false;
#else
   deferred->state = SHADER_LOAD_FAILED;
   return false;
#endif
}

static bool d3d12_gfx_set_shader(void* data, enum rarch_shader_type type, const char* path)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   size_t i;
   void*            include_cache = NULL;
   d3d_pass_codes_t codes;
   d3d12_texture_t* source = NULL;
   d3d12_video_t*   d3d12  = (d3d12_video_t*)data;

   if (!d3d12)
      return false;

   if (!path || !*path || type != RARCH_SHADER_SLANG)
      d3d12_shader_preset_drop(d3d12, false);
   else
   {
      d3d12_queue_drain(d3d12);
      d3d12_free_shader_preset(d3d12);
   }
   d3d12->upload.held.held_src = NULL;

   if (!path || !*path)
   {
#ifdef HAVE_DXGI_HDR
      if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
      {
         float inv, h10;
         unsigned hm;

         d3d12_hdr_content_ubo(d3d12, false, d3d12->hdr_mode_latched,
               &inv, &h10, &hm);
         d3d12->hdr.ubo_values.hdr_mode = hm;
         d3d12_set_hdr_inverse_tonemap(d3d12, inv > 0.0f);
         d3d12_set_hdr10(d3d12, h10 > 0.0f);
      }
#endif /* HAVE_DXGI_HDR */

      return true;
   }

   if (type != RARCH_SHADER_SLANG)
   {
      RARCH_WARN("[D3D12] Only Slang shaders are supported. Falling back to stock.\n");
      return false;
   }

   d3d_pass_codes_init(&codes);
   d3d12->filter.shader_preset = (struct video_shader*)calloc(1, sizeof(*d3d12->filter.shader_preset));

   if (!video_shader_load_preset_beside(path, d3d12->filter.shader_preset, NULL,
            &include_cache)
         || !video_shader_check_hdr_output(d3d12->filter.shader_preset, d3d12_hdr_output_mode(d3d12)))
      goto error;

   source = &d3d12->filter.history[0];
   for (i = 0; i < d3d12->filter.shader_preset->passes; source = &d3d12->filter.pass[i++].rt)
   {
      unsigned j;
      /* clang-format off */
      semantics_map_t semantics_map = {
         {
            /* Original */
            { &d3d12->filter.history[0], 0,
               &d3d12->filter.history[0].size_data, 0},

            /* Source */
            { source, 0,
               &source->size_data, 0},

            /* OriginalHistory */
            { &d3d12->filter.history[0], sizeof(*d3d12->filter.history),
               &d3d12->filter.history[0].size_data, sizeof(*d3d12->filter.history)},

            /* PassOutput */
            { &d3d12->filter.pass[0].rt, sizeof(*d3d12->filter.pass),
               &d3d12->filter.pass[0].rt.size_data, sizeof(*d3d12->filter.pass)},

            /* PassFeedback */
            { &d3d12->filter.pass[0].feedback, sizeof(*d3d12->filter.pass),
               &d3d12->filter.pass[0].feedback.size_data, sizeof(*d3d12->filter.pass)},

            /* User */
            { &d3d12->filter.luts[0], sizeof(*d3d12->filter.luts),
               &d3d12->filter.luts[0].size_data, sizeof(*d3d12->filter.luts)},
         },
         {
            i == d3d12->filter.shader_preset->passes - 1 ? &d3d12->filter.mvp_last_pass : &d3d12->identity,                     /* MVP */
            &d3d12->filter.pass[i].rt.size_data,    /* OutputSize */
            &d3d12->filter.output_size,       /* FinalViewportSize */
            &d3d12->filter.pass[i].frame_count,     /* FrameCount */
            &d3d12->filter.pass[i].frame_direction, /* FrameDirection */
            &d3d12->filter.pass[i].frame_time_delta,/* FrameTimeDelta */
            &d3d12->filter.pass[i].original_fps,    /* OriginalFPS */
            &d3d12->filter.pass[i].rotation,        /* Rotation */
            &d3d12->filter.pass[i].core_aspect,     /* OriginalAspect */
            &d3d12->filter.pass[i].core_aspect_rot, /* OriginalAspectRotated */
            &d3d12->filter.pass[i].total_subframes, /* TotalSubFrames */
            &d3d12->filter.pass[i].current_subframe,/* CurrentSubFrame */
#ifdef HAVE_DXGI_HDR
            &d3d12->filter.pass[i].hdr_mode,       /* HDRMode */
            &d3d12->filter.pass[i].paper_white_nits,/* BrightnessNits */
            &d3d12->filter.pass[i].scanlines,       /* Scanlines */
            &d3d12->filter.pass[i].subpixel_layout, /* SubpixelLayout */
            &d3d12->filter.pass[i].expand_gamut,    /* ExpandGamut */
            &d3d12->filter.pass[i].inverse_tonemap, /* InverseTonemap */
            &d3d12->filter.pass[i].hdr10            /* HDR10 */
#endif /* HAVE_DXGI_HDR */ 
         }
      };
      /* clang-format on */

      semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_ALIAS] =
            semantics_map.uniforms[SLANG_SEMANTIC_PAPER_WHITE_NITS];
#ifdef HAVE_DXGI_HDR
      semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS] =
            &d3d12->filter.pass[i].peak_nits;
      semantics_map.uniforms[SLANG_SEMANTIC_MAX_NITS_ALIAS] =
            semantics_map.uniforms[SLANG_SEMANTIC_PEAK_NITS];
      semantics_map.uniforms[SLANG_SEMANTIC_ENABLE_HDR] =
            &d3d12->filter.pass[i].enable_hdr;
#endif
      semantics_map.uniforms[SLANG_SEMANTIC_SOURCE_HDR] =
            &d3d12->filter.pass[i].source_hdr;
      semantics_map.uniforms[SLANG_SEMANTIC_PASSTHROUGH] =
            &d3d12->filter.pass[i].passthrough;
      semantics_map.uniforms[SLANG_SEMANTIC_SWAP_COUNT] =
            &d3d12->filter.pass[i].swap_count;
      d3d12_frame_rect_semantics(&d3d12->filter, &semantics_map,
            (d3d12->flags & D3D12_ST_FLAG_HW_IFACE_ENABLE) != 0,
            d3d12->smooth);
      semantics_map.include_cache = include_cache;
      if (!slang_process(
               d3d12->filter.shader_preset, (unsigned)i, RARCH_SHADER_HLSL, 50, &semantics_map,
               &d3d12->filter.pass[i].semantics))
         goto error;

      {
         d3d12_pass_pipeline(d3d12->device, d3d12->desc.sl_rootSignature,
               &codes,
               d3d12->filter.shader_preset->pass[i].source.string.vertex,
               d3d12->filter.shader_preset->pass[i].source.string.fragment,
               d3d12->filter.shader_preset->pass[i].source.path,
               d3d12->filter.pass[i].semantics.format,
               &d3d12->filter.pass[i].pipe,
               i + 1 == d3d12->filter.shader_preset->passes
               ? &d3d12->filter.pass[i].alpha_pipe : NULL);

         free(d3d12->filter.shader_preset->pass[i].source.string.vertex);
         free(d3d12->filter.shader_preset->pass[i].source.string.fragment);

         d3d12->filter.shader_preset->pass[i].source.string.vertex   = NULL;
         d3d12->filter.shader_preset->pass[i].source.string.fragment = NULL;

         if (!d3d12->filter.pass[i].pipe)
            goto error;

#ifdef HAVE_DXGI_HDR
         d3d12->filter.pass[i].rt.rt_view.ptr =
            d3d12->desc.rtv_heap.cpu.ptr         +
            (countof(d3d12->chain.renderTargets) + 1 + (2 * i))
            * d3d12->desc.rtv_heap.stride;
#else
         d3d12->filter.pass[i].rt.rt_view.ptr =
            d3d12->desc.rtv_heap.cpu.ptr         +
            (countof(d3d12->chain.renderTargets) + (2 * i))
            * d3d12->desc.rtv_heap.stride;
#endif

         d3d12->filter.pass[i].feedback.rt_view.ptr = d3d12->filter.pass[i].rt.rt_view.ptr + d3d12->desc.rtv_heap.stride;

         /* The tables d3d12_init_descriptors() made the pass, which
          * d3d12_chain_free() forgot */
         d3d12->filter.pass[i].textures.ptr =
            d3d12->desc.srv_heap.gpu.ptr + i * SLANG_NUM_BINDINGS * d3d12->desc.srv_heap.stride;
         d3d12->filter.pass[i].textures_alt.ptr =
            d3d12->desc.pass_tables_alt.ptr
            ? d3d12->desc.pass_tables_alt.ptr - d3d12->desc.srv_heap.cpu.ptr
               + d3d12->desc.srv_heap.gpu.ptr
               + i * SLANG_NUM_BINDINGS * d3d12->desc.srv_heap.stride
            : 0;
      }

#if defined(HAVE_RSLC) && defined(HAVE_DXGI_HDR)
      if (     (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
            && d3d12->viewer_used
            && d3d12->filter.pass[i].semantics.reads_frame
            && d3d12_process_viewer(d3d12->filter.shader_preset, NULL, i,
                  &semantics_map, d3d12->filter.pass[i].viewer_colour_rows,
                  &d3d12->filter.pass[i].viewer_semantics))
      {
         d3d12_pass_pipeline(d3d12->device,
               d3d12->desc.sl_rootSignature, &codes,
               d3d12->filter.shader_preset->pass[i].source.string.vertex,
               d3d12->filter.shader_preset->pass[i].source.string.fragment,
               d3d12->filter.shader_preset->pass[i].source.path,
               d3d12->filter.pass[i].viewer_semantics.format,
               &d3d12->filter.pass[i].viewer_pipe, NULL);
         free(d3d12->filter.shader_preset->pass[i].source.string.vertex);
         free(d3d12->filter.shader_preset->pass[i].source.string.fragment);
         d3d12->filter.shader_preset->pass[i].source.string.vertex = NULL;
         d3d12->filter.shader_preset->pass[i].source.string.fragment = NULL;
      }
#endif
      for (j = 0; j < SLANG_CBUFFER_MAX; j++)
      {
         unsigned size = d3d12->filter.pass[i].semantics.cbuffers[j].size;
         if (!size) continue;
         d3d12_cb_create(d3d12->device, d3d12->cpu_write_heap,
               &d3d12->filter.pass[i].buffer_view[j], size,
               &d3d12->filter.pass[i].buffers[j]);
         if (!d3d12->filter.pass[i].buffers[j]) goto error;
      }
   }
   glslang_include_cache_free(include_cache);
   d3d_pass_codes_free(&codes);
   include_cache = NULL;

#ifdef HAVE_DXGI_HDR
   if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
      d3d12_hdr_apply_preset(d3d12);
#endif /* HAVE_DXGI_HDR */

   if (!d3d12_main_samplers(d3d12) || !d3d12_load_luts(d3d12))
      goto error;

#ifdef HAVE_DXGI_HDR
   d3d12->viewer_tried = d3d12->viewer_used
      && (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE);
   d3d12->viewer_used  = false;
#endif
   d3d12->flags |= D3D12_ST_FLAG_INIT_HISTORY | D3D12_ST_FLAG_RESIZE_RTS;
   d3d12_sensor_readers_sync(&d3d12->filter, &d3d12->sensor_readers);

   return true;

error:
   glslang_include_cache_free(include_cache);
   d3d_pass_codes_free(&codes);
   d3d12_free_shader_preset(d3d12);
#endif
   return false;
}

#ifdef HAVE_DXGI_HDR
/* (Re)create HDR pipeline state objects to match the given render target
 * format.  Called once during init and again whenever the swapchain format
 * changes (e.g. switching between HDR10 10-bit and scRGB 16-bit float). */
static bool d3d12_gfx_init_hdr_pipes(d3d12_video_t* d3d12, DXGI_FORMAT format)
{
   D3DBlob vs_code = NULL;
   D3DBlob ps_code = NULL;
   D3DBlob gs_code = NULL;
   D3DBlob ps_hdr  = NULL; /* PSMainHDR, kept for the FP16 set */
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = { d3d12->desc.rootSignature };

   desc.RTVFormats[0] = format;

   /* --- HDR stock shader pipes (VIDEO_SHADER_STOCK_HDR / NOBLEND) --- */
   {
      static const char shader[] =
"hdr"
         ;

      static const D3D12_INPUT_ELEMENT_DESC inputElementDesc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, position),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, texcoord),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d12_vertex_t, color),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      };

      if (!d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs_code))
         goto error;
      if (!d3d12_builtin_shader(d3d12, shader, "PSMain", "ps_5_0", &ps_code))
         goto error;

      desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      desc.InputLayout.pInputElementDescs = inputElementDesc;
      desc.InputLayout.NumElements        = countof(inputElementDesc);

      desc.BlendState.RenderTarget[0]     = d3d12_blend_enable_desc;
      Release(d3d12->pipes[VIDEO_SHADER_STOCK_HDR]);
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, NULL, &desc,
            &d3d12->pipes[VIDEO_SHADER_STOCK_HDR]);

      desc.BlendState.RenderTarget[0]     = d3d12_blend_disable_desc;
      Release(d3d12->pipes[VIDEO_SHADER_STOCK_NOBLEND_HDR]);
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, NULL, &desc,
            &d3d12->pipes[VIDEO_SHADER_STOCK_NOBLEND_HDR]);

      Release(vs_code);
      Release(ps_code);
      vs_code = NULL;
      ps_code = NULL;
   }

   /* --- Opaque blend pipe with HDR RTVFormat (VIDEO_SHADER_STOCK_BLEND_HDR) ---
    * Uses the simple passthrough shader (opaque_sm5) like VIDEO_SHADER_STOCK_BLEND
    * but with RTVFormats matching the HDR render target.  Used for menu draws
    * (multi-vertex triangle strips) that render SDR content into the HDR-format
    * back_buffer.  The actual HDR conversion happens in the later composite pass,
    * so we must NOT use the inverse-tonemap HDR shader here. */
   {
      static const char shader[] =
"opaque"
         ;

      static const D3D12_INPUT_ELEMENT_DESC inputElementDesc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, position),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, texcoord),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d12_vertex_t, color),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      };

      if (!d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs_code))
         goto error;
      if (!d3d12_builtin_shader(d3d12, shader, "PSMain", "ps_5_0", &ps_code))
         goto error;

      desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      desc.InputLayout.pInputElementDescs = inputElementDesc;
      desc.InputLayout.NumElements        = countof(inputElementDesc);

      desc.BlendState.RenderTarget[0]     = d3d12_blend_enable_desc;
      Release(d3d12->pipes[VIDEO_SHADER_STOCK_BLEND_HDR]);
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, NULL, &desc,
            &d3d12->pipes[VIDEO_SHADER_STOCK_BLEND_HDR]);

      /* The same for the FP16 UI layer, unless the swapchain is FP16 and
       * the pipe above is that already */
      Release(d3d12->sprites.pipe_stock_blend_f16);
      d3d12->sprites.pipe_stock_blend_f16 = NULL;
      if (format != DXGI_FORMAT_R16G16B16A16_FLOAT)
      {
         desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
         d3d12_init_pipeline(
               d3d12->device, vs_code, ps_code, NULL, &desc,
               &d3d12->sprites.pipe_stock_blend_f16);
         desc.RTVFormats[0] = format;
      }

      Release(vs_code);
      Release(ps_code);
      vs_code = NULL;
      ps_code = NULL;
   }

   /* --- Sprite HDR pipes (blend / noblend / font) --- */
   {
      static const char shader[] =
"sprite"
         ;

      D3D12_INPUT_ELEMENT_DESC inputElementDesc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d12_sprite_t, pos),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d12_sprite_t, coords),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[0]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[1]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[2]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 3, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[3]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "PARAMS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_sprite_t, params),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      };

      if (!d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs_code))
         goto error;
      if (!d3d12_builtin_shader(d3d12, shader, "PSMain", "ps_5_0", &ps_code))
         goto error;
      if (!d3d12_builtin_shader(d3d12, shader, "GSMain", "gs_5_0", &gs_code))
         goto error;

      /* HDR-aware pixel entry replaces PSMain for these pipes:
       * passthrough at sprite_hdr_mode 0, encodes for the
       * direct-to-swapchain UI case otherwise */
      Release(ps_code);
      ps_code = NULL;
      if (!d3d12_builtin_shader(d3d12, shader, "PSMainHDR", "ps_5_0", &ps_code))
         goto error;

      desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
      desc.InputLayout.pInputElementDescs = inputElementDesc;
      desc.InputLayout.NumElements        = countof(inputElementDesc);

      desc.BlendState.RenderTarget[0].BlendEnable = false;
      Release(d3d12->sprites.pipe_noblend_hdr);
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, gs_code, &desc, &d3d12->sprites.pipe_noblend_hdr);

      desc.BlendState.RenderTarget[0].BlendEnable = true;
      Release(d3d12->sprites.pipe_blend_hdr);
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, gs_code, &desc, &d3d12->sprites.pipe_blend_hdr);

      /* Font pipe uses PSMainA8 (alpha-only texture sampling); the
       * PSMainHDR blob is kept for the FP16 set below */
      ps_hdr  = ps_code;
      ps_code = NULL;

      if (!d3d12_builtin_shader(d3d12, shader, "PSMainA8HDR", "ps_5_0", &ps_code))
         goto error;

      Release(d3d12->sprites.pipe_font_hdr);
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, gs_code, &desc, &d3d12->sprites.pipe_font_hdr);

      /* RGBA16F textures are linear scRGB: PSMainLinearHDR draws them
       * through the inverse of the menu composite's encode, or encodes
       * them straight for the swapchain (see sprite_sm4.hlsl.h) */
      {
         D3DBlob ps_lin = NULL;
         if (!d3d12_builtin_shader(d3d12, shader,
                  "PSMainLinearHDR", "ps_5_0", &ps_lin))
            goto error;
         desc.BlendState.RenderTarget[0].BlendEnable = true;
         Release(d3d12->sprites.pipe_linear_hdr);
         d3d12_init_pipeline(d3d12->device, vs_code, ps_lin, gs_code,
               &desc, &d3d12->sprites.pipe_linear_hdr);

         /* The FP16 set: the UI layer the menu is drawn into under HDR
          * is R16G16B16A16_FLOAT whatever the swapchain is, and an
          * R10G10B10A2 pipe cannot draw into it. On an FP16 swapchain
          * the set above is the one, and this stays empty. */
         Release(d3d12->sprites.pipe_noblend_f16);
         Release(d3d12->sprites.pipe_blend_f16);
         Release(d3d12->sprites.pipe_font_f16);
         Release(d3d12->sprites.pipe_linear_f16);
         d3d12->sprites.pipe_noblend_f16 = NULL;
         d3d12->sprites.pipe_blend_f16   = NULL;
         d3d12->sprites.pipe_font_f16    = NULL;
         d3d12->sprites.pipe_linear_f16  = NULL;
         if (format != DXGI_FORMAT_R16G16B16A16_FLOAT)
         {
            desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.BlendState.RenderTarget[0].BlendEnable = false;
            d3d12_init_pipeline(d3d12->device, vs_code, ps_hdr, gs_code,
                  &desc, &d3d12->sprites.pipe_noblend_f16);
            desc.BlendState.RenderTarget[0].BlendEnable = true;
            d3d12_init_pipeline(d3d12->device, vs_code, ps_hdr, gs_code,
                  &desc, &d3d12->sprites.pipe_blend_f16);
            d3d12_init_pipeline(d3d12->device, vs_code, ps_code, gs_code,
                  &desc, &d3d12->sprites.pipe_font_f16);
            d3d12_init_pipeline(d3d12->device, vs_code, ps_lin, gs_code,
                  &desc, &d3d12->sprites.pipe_linear_f16);
            desc.RTVFormats[0] = format;
         }
         Release(ps_lin);
         ps_lin = NULL;
         if (!d3d12_builtin_shader(d3d12, shader,
                  "PSMainPQHDR", "ps_5_0", &ps_lin)) goto error;
         Release(d3d12->sprites.pipe_pq_hdr);
         d3d12_init_pipeline(d3d12->device, vs_code, ps_lin, gs_code,
               &desc, &d3d12->sprites.pipe_pq_hdr);
         Release(d3d12->sprites.pipe_pq_f16);
         d3d12->sprites.pipe_pq_f16 = NULL;
         if (format != DXGI_FORMAT_R16G16B16A16_FLOAT)
         {
            desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d3d12_init_pipeline(d3d12->device, vs_code, ps_lin, gs_code,
                  &desc, &d3d12->sprites.pipe_pq_f16);
            desc.RTVFormats[0] = format;
         }
         Release(ps_lin);
         Release(ps_hdr);
         ps_hdr = NULL;
      }

      Release(ps_code);
      ps_code = NULL;
      Release(d3d12->sprites.pipe_plastic_hdr);
      Release(d3d12->sprites.pipe_plastic_f16);
      d3d12->sprites.pipe_plastic_hdr = NULL;
      d3d12->sprites.pipe_plastic_f16 = NULL;
      if (d3d12_builtin_shader(d3d12, shader, "PSMainXMB", "ps_5_0", &ps_code))
      {
         d3d12_init_pipeline(d3d12->device, vs_code, ps_code, gs_code,
               &desc, &d3d12->sprites.pipe_plastic_hdr);
         if (format != DXGI_FORMAT_R16G16B16A16_FLOAT)
         {
            desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d3d12_init_pipeline(d3d12->device, vs_code, ps_code, gs_code,
                  &desc, &d3d12->sprites.pipe_plastic_f16);
            desc.RTVFormats[0] = format;
         }
      }

      Release(ps_code);
      ps_code = NULL;
      Release(d3d12->sprites.pipe_font_plastic_hdr);
      Release(d3d12->sprites.pipe_font_plastic_f16);
      d3d12->sprites.pipe_font_plastic_hdr = NULL;
      d3d12->sprites.pipe_font_plastic_f16 = NULL;
      if (d3d12_builtin_shader(d3d12, shader, "PSMainXMBFont", "ps_5_0", &ps_code))
      {
         d3d12_init_pipeline(d3d12->device, vs_code, ps_code, gs_code,
               &desc, &d3d12->sprites.pipe_font_plastic_hdr);
         if (format != DXGI_FORMAT_R16G16B16A16_FLOAT)
         {
            desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d3d12_init_pipeline(d3d12->device, vs_code, ps_code, gs_code,
                  &desc, &d3d12->sprites.pipe_font_plastic_f16);
            desc.RTVFormats[0] = format;
         }
      }

      Release(vs_code);
      Release(ps_code);
      Release(gs_code);
   }

   vs_code = NULL; ps_code = NULL; gs_code = NULL;
   d3d12->chain.hdr_pipe_format = format;
   {
      static const D3D12_INPUT_ELEMENT_DESC music_layout[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      };
      if (d3d12_builtin_shader(d3d12, "music_mesh", "VSMain", "vs_5_0", &vs_code)
            && d3d12_builtin_shader(d3d12, "music_mesh", "PSMainHDR", "ps_5_0", &ps_code))
      {
         desc.RTVFormats[0] = format;
         desc.BlendState.RenderTarget[0] = d3d12_blend_enable_desc;
         desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
         desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
         desc.InputLayout.pInputElementDescs = music_layout;
         desc.InputLayout.NumElements = countof(music_layout);
         Release(d3d12->music_pipe_hdr);
         Release(d3d12->music_pipe_f16);
         d3d12->music_pipe_hdr = d3d12->music_pipe_f16 = NULL;
         d3d12_init_pipeline(d3d12->device, vs_code, ps_code, NULL, &desc, &d3d12->music_pipe_hdr);
         if (format != DXGI_FORMAT_R16G16B16A16_FLOAT)
         {
            desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d3d12_init_pipeline(d3d12->device, vs_code, ps_code, NULL, &desc, &d3d12->music_pipe_f16);
         }
      }
      Release(vs_code); Release(ps_code);
      vs_code = NULL; ps_code = NULL;
   }

   return true;

error:
   Release(vs_code);
   Release(ps_code);
   Release(gs_code);
   Release(ps_hdr);
   return false;
}
#endif

static bool d3d12_gfx_init_pipelines(d3d12_video_t* d3d12)
{
   D3DBlob                            vs_code = NULL;
   D3DBlob                            ps_code = NULL;
   D3DBlob                            gs_code = NULL;
   D3DBlob                            cs_code = NULL;
   settings_t                  *     settings = config_get_ptr();
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc    = { d3d12->desc.rootSignature };

#ifdef HAVE_DXGI_HDR
   /* Create HDR pipes with initial 10-bit format — will be recreated if
    * the swapchain format changes (e.g. scRGB uses 16-bit float). */
   if (!d3d12_gfx_init_hdr_pipes(d3d12, DXGI_FORMAT_R10G10B10A2_UNORM))
      goto error;
#endif

   desc.BlendState.RenderTarget[0] = d3d12_blend_enable_desc;
   /* Alpha keeps coverage, which the views UI layer is composited by;
    * the swap chain's alpha is not shown. */
   desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
   /* The format these draw into, not an assumption about it. Every
    * pipeline below targets the swapchain, and the swapchain is not
    * always 8-bit: with HDR off and video_swapchain_bit_depth set to
    * 10, chain.bit_depth is DXGI_SWAPCHAIN_BIT_DEPTH_10 and the back
    * buffer is R10G10B10A2. Hardcoding R8G8B8A8 here made every stock
    * draw disagree with its render target, which D3D12 rejects - the
    * frame is dropped and the screen stays black while audio and input
    * carry on. The HDR pipes have always been built from the real
    * format a few lines down; these now are too. */
   desc.RTVFormats[0]              = d3d12->chain.formats[d3d12->chain.bit_depth];

   {
      static const char shader[] =
"opaque"
         ;

      static const D3D12_INPUT_ELEMENT_DESC inputElementDesc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, position),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_vertex_t, texcoord),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d12_vertex_t, color),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      };

      if (!d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs_code))
         goto error;
      if (!d3d12_builtin_shader(d3d12, shader, "PSMain", "ps_5_0", &ps_code))
         goto error;

      desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      desc.InputLayout.pInputElementDescs = inputElementDesc;
      desc.InputLayout.NumElements        = countof(inputElementDesc);

      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, NULL, &desc,
            &d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);

      desc.BlendState.RenderTarget[0].BlendEnable = false;
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, NULL, &desc,
            &d3d12->pipes[VIDEO_SHADER_STOCK_NOBLEND]);


      Release(vs_code);
      Release(ps_code);
      vs_code = NULL;
      ps_code = NULL;
   }
   /* gfx_display meshes, read as stored: three floats, then two 16-bit
    * and four 8-bit normalised integers. Without the pipeline or its
    * constant ring meshes are streamed through draw() instead. */
   {
      static const char shader[] =
"mesh"
         ;
      static const D3D12_INPUT_ELEMENT_DESC inputElementDesc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R16G16_UNORM, 0, 12,
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16,
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      };
      if (     d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs_code)
            && d3d12_builtin_shader(d3d12, shader, "PSMain", "ps_5_0", &ps_code))
      {
         desc.BlendState.RenderTarget[0]     = d3d12_blend_enable_desc;
         desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
         desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
         desc.InputLayout.pInputElementDescs = inputElementDesc;
         desc.InputLayout.NumElements        = countof(inputElementDesc);
         d3d12_init_pipeline(
               d3d12->device, vs_code, ps_code, NULL, &desc,
               &d3d12->mesh_pipe);
      }
      Release(vs_code);
      Release(ps_code);
      vs_code = NULL;
      ps_code = NULL;
      if (d3d12_builtin_shader(d3d12, "music_mesh", "VSMain", "vs_5_0", &vs_code)
            && d3d12_builtin_shader(d3d12, "music_mesh", "PSMain", "ps_5_0", &ps_code))
         d3d12_init_pipeline(d3d12->device, vs_code, ps_code, NULL, &desc, &d3d12->music_pipe);
      Release(vs_code); Release(ps_code); vs_code = NULL; ps_code = NULL;
      if (d3d12->mesh_pipe)
      {
         D3D12_RANGE read_range;
         void *mapped = NULL;
         d3d12->mesh_cb_va = d3d12_create_buffer(d3d12->device, d3d12->cpu_write_heap,
               D3D12_MESH_CB_SIZE * D3D12_MESH_CB_SLOTS, &d3d12->mesh_cb);
         read_range.Begin  = 0;
         read_range.End    = 0;
         if (     d3d12->mesh_cb
               && SUCCEEDED(D3D12Map(d3d12->mesh_cb, 0, &read_range, &mapped)))
            d3d12->mesh_cb_mapped = (uint8_t*)mapped;
      }
   }
   {
      static const char shader[] =
"sprite"
         ;

      D3D12_INPUT_ELEMENT_DESC inputElementDesc[] = {
         { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d12_sprite_t, pos),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "TEXCOORD", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(d3d12_sprite_t, coords),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[0]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[1]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 2, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[2]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "COLOR", 3, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(d3d12_sprite_t, colors[3]),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
         { "PARAMS", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(d3d12_sprite_t, params),
            D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      };

      if (!d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs_code))
         goto error;
      if (!d3d12_builtin_shader(d3d12, shader, "PSMain", "ps_5_0", &ps_code))
         goto error;
      if (!d3d12_builtin_shader(d3d12, shader, "GSMain", "gs_5_0", &gs_code))
         goto error;

      desc.BlendState.RenderTarget[0].BlendEnable = false;
      desc.PrimitiveTopologyType                  = D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
      desc.InputLayout.pInputElementDescs         = inputElementDesc;
      desc.InputLayout.NumElements                = countof(inputElementDesc);

      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, gs_code, &desc, &d3d12->sprites.pipe_noblend);

      desc.BlendState.RenderTarget[0].BlendEnable = true;
      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, gs_code, &desc, &d3d12->sprites.pipe_blend);

      Release(ps_code);
      ps_code = NULL;

      if (!d3d12_builtin_shader(d3d12, shader, "PSMainA8", "ps_5_0", &ps_code))
         goto error;

      d3d12_init_pipeline(
            d3d12->device, vs_code, ps_code, gs_code, &desc, &d3d12->sprites.pipe_font);

      Release(ps_code);
      ps_code = NULL;
      if (d3d12_builtin_shader(d3d12, shader, "PSMainXMB", "ps_5_0", &ps_code))
         d3d12_init_pipeline(d3d12->device, vs_code, ps_code, gs_code,
               &desc, &d3d12->sprites.pipe_plastic);

      Release(ps_code);
      ps_code = NULL;
      if (d3d12_builtin_shader(d3d12, shader, "PSMainXMBFont", "ps_5_0", &ps_code))
         d3d12_init_pipeline(d3d12->device, vs_code, ps_code, gs_code,
               &desc, &d3d12->sprites.pipe_font_plastic);

      /* Sprite HDR pipes are created by d3d12_gfx_init_hdr_pipes() above */

      Release(vs_code);
      Release(ps_code);
      Release(gs_code);
      vs_code = NULL;
      ps_code = NULL;
      gs_code = NULL;
   }

   /* The menu effects' pipes are made from this; see
    * d3d12_effect_pipe */
   d3d12->effect_desc       = desc;
   d3d12->effect_desc_valid = true;
   d3d12_effects_release_pipes(d3d12);

   {
      static const char shader[] =
"mipmapgen"
         ;
      D3D12_COMPUTE_PIPELINE_STATE_DESC desc = { d3d12->desc.cs_rootSignature };
      if (!d3d12_builtin_shader(d3d12, shader, "CSMain", "cs_5_0", &cs_code))
         goto error;

      desc.CS.pShaderBytecode = cs_code->lpVtbl->GetBufferPointer(cs_code);
      desc.CS.BytecodeLength  = cs_code->lpVtbl->GetBufferSize(cs_code);
      if (FAILED(d3d12->device->lpVtbl->CreateComputePipelineState(d3d12->device, &desc,
                  uuidof(ID3D12PipelineState), (void**)&d3d12->mipmapgen_pipe)))
         Release(cs_code);
      cs_code = NULL;
   }

   /* Planar textures are converted on the CPU without it */
   {
      D3D12_COMPUTE_PIPELINE_STATE_DESC desc = { d3d12->desc.cs_rootSignature };
      d3d12->planar_pipe = NULL;
      if (d3d12_builtin_shader(d3d12, d3d12_planar_cs_src, "main", "cs_5_0", &cs_code))
      {
         desc.CS.pShaderBytecode = cs_code->lpVtbl->GetBufferPointer(cs_code);
         desc.CS.BytecodeLength  = cs_code->lpVtbl->GetBufferSize(cs_code);
         if (FAILED(d3d12->device->lpVtbl->CreateComputePipelineState(
                     d3d12->device, &desc, uuidof(ID3D12PipelineState),
                     (void**)&d3d12->planar_pipe)))
            d3d12->planar_pipe = NULL;
         Release(cs_code);
         cs_code = NULL;
      }
   }
#ifdef D3D12_FRAME_IMPORT
   /* Imported frames stay on the CPU path without it */
   {
      D3D12_COMPUTE_PIPELINE_STATE_DESC desc = { d3d12->desc.cs_rootSignature };
      d3d12->nv12_pipe = NULL;
      if (d3d12_builtin_shader(d3d12, d3d12_nv12_cs_src, "main", "cs_5_0", &cs_code))
      {
         desc.CS.pShaderBytecode = cs_code->lpVtbl->GetBufferPointer(cs_code);
         desc.CS.BytecodeLength  = cs_code->lpVtbl->GetBufferSize(cs_code);
         if (FAILED(d3d12->device->lpVtbl->CreateComputePipelineState(
                     d3d12->device, &desc, uuidof(ID3D12PipelineState),
                     (void**)&d3d12->nv12_pipe)))
            d3d12->nv12_pipe = NULL;
         Release(cs_code);
         cs_code = NULL;
      }
   }
#endif

   return true;

error:
   Release(vs_code);
   Release(ps_code);
   Release(gs_code);
   Release(cs_code);
   return false;
}

static void d3d12_hw_ring_free(d3d12_video_t *d3d12);

static void d3d12_gfx_free(void* data)
{
   unsigned       i;
   bool window_kept     = false;
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (!d3d12)
      return;

   d3d12_queue_drain(d3d12);
#ifdef D3D12_WINDOWS
   /* Behind the drain: nothing reads their buffers now */
   d3d12_windows_free(d3d12);
#endif
#ifdef HAVE_TEMPORAL_UPSCALER
   if (d3d12->ngx)
   {
      video_upscaler_detach();
      d3d12_upscaler_free(d3d12->ngx);
      d3d12->ngx = NULL;
   }
#endif
   d3d12_bloom_free(d3d12);
   d3d12_views_release(d3d12);
   d3d12_views_own_free(d3d12);
#ifdef D3D12_FRAME_IMPORT
   d3d12_frame_import_deinit(d3d12);
#endif
#ifdef HAVE_OVERLAY
   /* Through the retired list, which goes next */
   d3d12_free_overlays(d3d12);
#endif
   for (i = 0; i < D3D12_FRAME_MEM_MAX; i++)
      d3d12_frame_mem_free(d3d12, (uintptr_t)i + 1);
   d3d12_retired_flush(d3d12, false);
   free(d3d12->retired);
   d3d12->retired     = NULL;
   d3d12->retired_cap = 0;

   if (d3d12->flags & D3D12_ST_FLAG_WAITABLE_SWAPCHAINS)
      CloseHandle(d3d12->chain.frameLatencyWaitableObject);
   Release(d3d12->chain.retained);
   d3d12->chain.retained = NULL;
   d3d12_hw_ring_free(d3d12);
   d3d12_record_teardown(d3d12);

   d3d12_free_shader_preset(d3d12);

   Release(d3d12->sprites.vbo);
   Release(d3d12->music_pipe);
#ifdef HAVE_DXGI_HDR
   Release(d3d12->music_pipe_hdr);
   Release(d3d12->music_pipe_f16);
#endif
   Release(d3d12->mesh_pipe);
   Release(d3d12->mesh_cb);
   {
      unsigned i;
      for (i = 0; i < ARRAY_SIZE(d3d12->mesh_stream); i++)
         Release(d3d12->mesh_stream[i].buffer);
   }
   d3d12->mesh_cb_mapped = NULL;
   {
      unsigned m;
      for (m = 0; m < ARRAY_SIZE(d3d12->meshes); m++)
      {
         Release(d3d12->meshes[m].vbo);
         d3d12->meshes[m].id = 0;
      }
      for (m = 0; m < d3d12->meshes_retired_count; m++)
         Release(d3d12->meshes_retired[m].vbo);
      d3d12->meshes_retired_count = 0;
   }

   /* The fence wait at the top of d3d12_gfx_free guarantees no copy
    * out of a lent buffer is still in flight. */
   d3d12_sw_fb_free(d3d12);

#ifdef HAVE_DXGI_HDR
   Release(d3d12->hdr.pso_readback);
#endif

   Release(d3d12->frame.vbo);
   Release(d3d12->filter.history[0].handle);
   Release(d3d12->filter.history[0].upload_buffer);
   Release(d3d12->menu.vbo);
   d3d12_release_texture(d3d12, &d3d12->menu.texture);
   d3d12_release_texture(d3d12, &d3d12->sprites.white);

#ifdef HAVE_DXGI_HDR
   d3d12_release_texture(d3d12, &d3d12->chain.back_buffer);
   d3d12->chain.back_buffer.handle = NULL;
   d3d12_release_texture(d3d12, &d3d12->chain.ui_buffer);
   d3d12->chain.ui_buffer.handle = NULL;
#endif
   free(d3d12->desc.sampler_heap.map);
   free(d3d12->desc.srv_heap.map);
   free(d3d12->desc.rtv_heap.map);
   Release(d3d12->desc.sampler_heap.handle);
   Release(d3d12->desc.srv_heap.handle);
   Release(d3d12->desc.rtv_heap.handle);

   Release(d3d12->desc.cs_rootSignature);
   Release(d3d12->desc.sl_rootSignature);
   Release(d3d12->desc.rootSignature);

   if (d3d12->ubo_mapped)
      D3D12Unmap(d3d12->ubo, 0, NULL);
   Release(d3d12->ubo);

   for (i = 0; i < GFX_MAX_SHADERS; i++)
      Release(d3d12->pipes[i]);
   for (i = 0; i < d3d12->effect_count; i++)
   {
      Release(d3d12->effects[i].pipe);
      Release(d3d12->effects[i].glow);
      Release(d3d12->effects[i].vs);
      Release(d3d12->effects[i].ps);
   }
   d3d12->effect_count = 0;

   Release(d3d12->mipmapgen_pipe);
   Release(d3d12->boxmip_pipe);
   Release(d3d12->planar_pipe);
#ifdef D3D12_FRAME_IMPORT
   Release(d3d12->nv12_pipe);
#endif
   Release(d3d12->sprites.pipe_blend);
   Release(d3d12->sprites.pipe_noblend);
   Release(d3d12->sprites.pipe_font);
   Release(d3d12->sprites.pipe_plastic);
   Release(d3d12->sprites.pipe_font_plastic);
#ifdef HAVE_DXGI_HDR
   Release(d3d12->sprites.pipe_blend_hdr);
   Release(d3d12->sprites.pipe_noblend_hdr);
   Release(d3d12->sprites.pipe_font_hdr);
   Release(d3d12->sprites.pipe_plastic_hdr);
   Release(d3d12->sprites.pipe_font_plastic_hdr);
   Release(d3d12->sprites.pipe_linear_hdr);
   Release(d3d12->sprites.pipe_pq_hdr);
   Release(d3d12->sprites.pipe_noblend_f16);
   Release(d3d12->sprites.pipe_blend_f16);
   Release(d3d12->sprites.pipe_font_f16);
   Release(d3d12->sprites.pipe_plastic_f16);
   Release(d3d12->sprites.pipe_font_plastic_f16);
   Release(d3d12->sprites.pipe_linear_f16);
   Release(d3d12->sprites.pipe_pq_f16);
   Release(d3d12->sprites.pipe_stock_blend_f16);
#endif

   /* Release swapchain render targets BEFORE destroying the command
    * queue.  The debug layer checks resource lifetimes against the
    * queue — releasing them after the queue triggers error #921
    * (OBJECT_DELETED_WHILE_STILL_IN_USE). */
   Release(d3d12->chain.renderTargets[0]);
   Release(d3d12->chain.renderTargets[1]);

#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   /* The swap chain goes here. For years it was not released at all:
    * the Release() that used to sit after the queue's was compiled
    * out under a note that it crashed eventually, and every driver
    * that was freed left its swap chain behind. It is released in the
    * order that has been seen to hold: the queue was drained at the
    * top of this function, the back buffers were let go of just
    * above, the swap chain is told it is windowed (it always is;
    * releasing one that is not is an error), and it is released while
    * the queue it was made on is still there.
    *
    * It has to go for the window to be kept: DXGI makes no second
    * flip-model swap chain on a window that still has one, and the
    * window is left up for the next D3D12 driver where it can be
    * (win32_window_keep()). */
   window_kept = win32_window_keep();
   if (d3d12->chain.handle)
   {
      d3d12->chain.handle->lpVtbl->SetFullscreenState(
            d3d12->chain.handle, FALSE, NULL);
      Release(d3d12->chain.handle);
      d3d12->chain.handle = NULL;
   }
#endif

   Release(d3d12->queue.fence);
   Release(d3d12->queue.cmd);
   for (i = 0; i < D3D12_FRAMES; i++)
      Release(d3d12->queue.allocator[i]);
   Release(d3d12->queue.handle);

   if (d3d12->queue.fenceEvent)
      CloseHandle(d3d12->queue.fenceEvent);

#if !(defined(HAVE_WINDOW) && defined(HAVE_MONITOR))
#if 0
   /* Releasing this will crash eventually (?!)
    * (On a build with a window it is released above, before the
    * queue; this is what is left for the builds without - UWP -
    * where that order has not been run.) */
   Release(d3d12->chain.handle);
#endif
#endif

   Release(d3d12->factory);
   d3d_driver_pacing_free(&d3d12->driver_pacing, d3d12->device);
   Release(d3d12->device);
   Release(d3d12->adapter);

#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
   Release(d3d12->debugController);
#endif

   for (i = 0; i < D3D12_MAX_GPU_COUNT; i++)
   {
      if (d3d12->adapters[i])
      {
         Release(d3d12->adapters[i]);
         d3d12->adapters[i] = NULL;
      }
   }

#ifdef HAVE_DXGI_HDR
   video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT | VIDEO_FLAG_HDR10_SUPPORT | VIDEO_FLAG_SCRGB_SUPPORT);
#endif

   if (!window_kept)
   {
#ifdef HAVE_MONITOR
      win32_monitor_from_window();
#endif
#ifdef HAVE_WINDOW
      win32_destroy_window();
#endif
   }

   if (video_driver_get_gpu_api_devices(GFX_CTX_DIRECT3D12_API) == d3d12->gpu_list)
      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D12_API, NULL);
   free(d3d12->gpu_list);
   free(d3d12);
}

/* The swap chain's buffers, and their RTVs and SRVs in their slots;
 * nothing may be using the old ones */
static void d3d12_chain_buffers(d3d12_video_t *d3d12)
{
   unsigned i;
   for (i = 0; i < countof(d3d12->chain.renderTargets); i++)
   {
      d3d12->chain.handle->lpVtbl->GetBuffer(d3d12->chain.handle, i,
            uuidof(ID3D12Resource), (void**)&d3d12->chain.renderTargets[i]);
      d3d12->device->lpVtbl->CreateRenderTargetView(d3d12->device,
            (ID3D12Resource*)d3d12->chain.renderTargets[i], NULL,
            d3d12->chain.desc_handles[i]);
      if (d3d12->chain.srv_cpu[i].ptr)
         d3d12->device->lpVtbl->CreateShaderResourceView(d3d12->device,
               (ID3D12Resource*)d3d12->chain.renderTargets[i], NULL,
               d3d12->chain.srv_cpu[i]);
   }
}

static bool d3d12_init_swapchain(d3d12_video_t* d3d12,
      int width, int height, void* corewindow)
{
   HRESULT hr;
   HWND hwnd                               = (HWND)corewindow;
#ifdef __WINRT__
   DXGI_SWAP_CHAIN_DESC1 desc              = {{0}};
#else
   DXGI_SWAP_CHAIN_DESC desc               = {{0}};
#endif
#ifdef HAVE_DXGI_HDR
   DXGI_COLOR_SPACE_TYPE color_space;
#endif

#ifdef HAVE_DXGI_HDR
   d3d12->chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_8]    = DXGI_FORMAT_R8G8B8A8_UNORM;
   d3d12->chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_10]   = DXGI_FORMAT_R10G10B10A2_UNORM;
   d3d12->chain.formats[DXGI_SWAPCHAIN_BIT_DEPTH_16]   = DXGI_FORMAT_R16G16B16A16_FLOAT;

   if (dxgi_check_display_hdr_support(d3d12->factory, hwnd))
      d3d12->flags          |=  D3D12_ST_FLAG_HDR_SUPPORT;
   else
      d3d12->flags          &= ~D3D12_ST_FLAG_HDR_SUPPORT;

   if (!(d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT))
      d3d12->flags          &= ~D3D12_ST_FLAG_HDR_ENABLE;

   if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
   {
      d3d12->chain.bit_depth   = (d3d12->hdr_mode_latched == 2)
         ? DXGI_SWAPCHAIN_BIT_DEPTH_16 : DXGI_SWAPCHAIN_BIT_DEPTH_10;
   }
   else
   {
      /* SDR.  A 10-bit swapchain here removes the final-pass
       * quantisation for chains that darken heavily (CRT beam
       * profiles, aperture grilles) without pulling in the HDR
       * pipeline.  Opt-in; G22/P709 is correct for both depths. */
      settings_t *settings     = config_get_ptr();
      d3d12->swapchain_bit_depth_latched = settings->uints.video_swapchain_bit_depth;
      d3d12->chain.bit_depth   = (settings->uints.video_swapchain_bit_depth == 2)
         ? DXGI_SWAPCHAIN_BIT_DEPTH_10 : DXGI_SWAPCHAIN_BIT_DEPTH_8;
   }
#endif

   desc.BufferCount          = countof(d3d12->chain.renderTargets);
   /* Shader input too: the backdrop blur reads the buffer in place */
   desc.BufferUsage          = DXGI_USAGE_RENDER_TARGET_OUTPUT
                             | DXGI_USAGE_SHADER_INPUT;
#ifdef __WINRT__
   desc.Width                = width;
   desc.Height               = height;
#else
   desc.BufferDesc.Width     = width;
   desc.BufferDesc.Height    = height;
   desc.BufferDesc.RefreshRate.Numerator   = 0;
   desc.BufferDesc.RefreshRate.Denominator = 1;
#endif

#ifdef HAVE_DXGI_HDR
#ifdef __WINRT__
   desc.Format               = d3d12->chain.formats[d3d12->chain.bit_depth];
#else
   desc.BufferDesc.Format    = d3d12->chain.formats[d3d12->chain.bit_depth];
#endif
#else
#ifdef __WINRT__
   desc.Format               = DXGI_FORMAT_R8G8B8A8_UNORM;
#else
   desc.BufferDesc.Format    = DXGI_FORMAT_R8G8B8A8_UNORM;
#endif
#endif

   desc.SampleDesc.Count     = 1;
   desc.SampleDesc.Quality   = 0;
#ifdef HAVE_WINDOW
   desc.OutputWindow         = hwnd;
   desc.Windowed             = TRUE;
#endif
   desc.SwapEffect           = DXGI_SWAP_EFFECT_FLIP_DISCARD;
   desc.Flags                = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
   if (d3d12->flags & D3D12_ST_FLAG_WAITABLE_SWAPCHAINS)
      desc.Flags            |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

#ifdef __WINRT__
   hr = DXGICreateSwapChainForCoreWindow(d3d12->factory, d3d12->queue.handle, corewindow, &desc, NULL, &d3d12->chain.handle);
#else
   hr = DXGICreateSwapChain(d3d12->factory, d3d12->queue.handle, &desc, &d3d12->chain.handle);
#endif
   if (FAILED(hr))
   {
      RARCH_ERR("[D3D12] Failed to create the swap chain (0x%08X).\n", hr);
      return false;
   }

   if (     (d3d12->flags & D3D12_ST_FLAG_WAITABLE_SWAPCHAINS)
         && (d3d12->flags & D3D12_ST_FLAG_VSYNC)
         && dxgi_swapchain_waitable(d3d12->chain.handle)
         && (d3d12->chain.frameLatencyWaitableObject = DXGIGetFrameLatencyWaitableObject(d3d12->chain.handle)))
   {
      settings_t* settings      = config_get_ptr();
      int8_t opt_latency        = settings->ints.video_max_frame_latency;
      UINT max_latency          = 0;
      UINT cur_latency          = 0;

      if (opt_latency < 1)
      {
         max_latency            = 1;
         d3d12->wait_for_vblank = (!opt_latency) ? 1 : -1;
      }
      else
      {
         max_latency            = opt_latency;
         d3d12->wait_for_vblank = 0;
      }

      DXGISetMaximumFrameLatency(d3d12->chain.handle, max_latency);
      DXGIGetMaximumFrameLatency(d3d12->chain.handle, &cur_latency);
#ifdef HAVE_TEMPORAL_UPSCALER
      if (config_get_ptr()->uints.video_temporal_upscaler)
         video_upscaler_log_probe((enum video_temporal_upscaler)
               config_get_ptr()->uints.video_temporal_upscaler);
#endif
      RARCH_LOG("[D3D12] Requesting %u maximum frame latency, using %u%s.\n",
            max_latency,
            cur_latency,
            ((d3d12->wait_for_vblank < 0) ? " with WaitForVBlank before Present" :
             (d3d12->wait_for_vblank > 0) ? " with WaitForVBlank after Present"  : ""));
   }

#ifdef HAVE_WINDOW
   DXGIMakeWindowAssociation(d3d12->factory, hwnd, DXGI_MWA_NO_ALT_ENTER);
#endif

#ifdef HAVE_DXGI_HDR
   /* Check display HDR support and
      initialize ST.2084 support to match
      the display's support. */
   if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
      color_space              =
         (d3d12->chain.bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16)
         ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
         : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
   else
      color_space              = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;

   dxgi_swapchain_color_space(d3d12->chain.handle,
         &d3d12->chain.color_space, color_space);
   dxgi_hdr_outcome_publish(
         (d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT) ? true : false,
         color_space, d3d12->chain.color_space, d3d12->hdr_mode_latched);
   dxgi_set_hdr_metadata(
         d3d12->chain.handle,
         (d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT) ? true : false,
         d3d12->chain.bit_depth,
         d3d12->chain.color_space,
         d3d12->hdr.max_output_nits,
         d3d12->hdr.min_output_nits,
         d3d12->hdr.max_cll,
         d3d12->hdr.max_fall,
         d3d12->hdr.display_peak);
#endif

   d3d12->chain.frame_index = DXGIGetCurrentBackBufferIndex(d3d12->chain.handle);
   d3d12->chain.latency_owed = 0;

   d3d12_chain_buffers(d3d12);

   d3d12->chain.viewport.Width                     = width;
   d3d12->chain.viewport.Height                    = height;

   d3d12->chain.scissorRect.left                   = VIDEO_POS_X(d3d12->vp.pos);
   d3d12->chain.scissorRect.top                    = VIDEO_POS_Y(d3d12->vp.pos);
   d3d12->chain.scissorRect.right                  = VIDEO_POS_X(d3d12->vp.pos) + width;
   d3d12->chain.scissorRect.bottom                 = VIDEO_POS_Y(d3d12->vp.pos) + height;

   return true;
}

static void d3d12_init_base(d3d12_video_t* d3d12)
{
   int i = 0;
   DXGIAdapter adapter = NULL;
#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
   if (SUCCEEDED(D3D12GetDebugInterface(uuidof(ID3D12Debug), (void**)&d3d12->debugController)))
      d3d12->debugController->lpVtbl->EnableDebugLayer(d3d12->debugController);
#endif

#ifdef __WINRT__
   DXGICreateFactory2(&d3d12->factory);
#else
   if (!d3d12->factory && FAILED(DXGICreateFactory1(&d3d12->factory)))
      return;
#endif
   {
      settings_t *settings = config_get_ptr();
      int gpu_index        = settings->ints.d3d12_gpu_index;

      if (d3d12->gpu_list)
         free(d3d12->gpu_list);

      d3d12->gpu_list = gfx_gpu_names_new();

      for (;;)
      {
         char str[128];

         DXGI_ADAPTER_DESC desc = {0};

         str[0] = '\0';

#ifdef __WINRT__
         if (FAILED(DXGIEnumAdapters2(d3d12->factory, i, &adapter)))
            break;
#else
         if (FAILED(DXGIEnumAdapters1(d3d12->factory, i, &adapter)))
            break;
#endif
         adapter->lpVtbl->GetDesc(adapter, &desc);

         utf16_to_char_string((const uint16_t*)desc.Description, str, sizeof(str));

         RARCH_LOG("[D3D12] Found GPU #%d: \"%s\".\n", i, str);

         gfx_gpu_names_append(&d3d12->gpu_list, str);

         if (i < D3D12_MAX_GPU_COUNT)
         {
            AddRef(adapter);
            d3d12->adapters[i] = adapter;
         }
         Release(adapter);
         adapter = NULL;

         i++;
         if (i >= D3D12_MAX_GPU_COUNT)
            break;
      }

      video_driver_set_gpu_api_devices(GFX_CTX_DIRECT3D12_API, d3d12->gpu_list);

      /* The device the index was chosen as, wherever the list now
       * puts it */
      gpu_index = video_driver_gpu_index_resolve(GFX_CTX_DIRECT3D12_API,
            gpu_index, d3d12->gpu_list);

      if (0 <= gpu_index && gpu_index < i && gpu_index < D3D12_MAX_GPU_COUNT)
      {
         RARCH_LOG("[D3D12] Using GPU #%d: \"%s\".\n", gpu_index, gfx_gpu_name_at(d3d12->gpu_list, gpu_index));
         d3d12->adapter = d3d12->adapters[gpu_index];
         AddRef(d3d12->adapter);
      }
      else
      {
         RARCH_WARN("[D3D12] Invalid GPU index %d, using first device found.\n", gpu_index);
         d3d12->adapter = d3d12->adapters[0];
         AddRef(d3d12->adapter);
      }

      if (!SUCCEEDED(D3D12CreateDevice(
                  (IUnknown*)d3d12->adapter,
                  D3D_FEATURE_LEVEL_11_0,
                  uuidof(ID3D12Device),
                  (void**)&d3d12->device)))
         return;
      if (d3d12->adapter)
      {
         D3D12_FEATURE_DATA_ARCHITECTURE caps = {0};
         DXGI_ADAPTER_DESC gpu;
         if (SUCCEEDED(d3d12->device->lpVtbl->CheckFeatureSupport(d3d12->device,
                     D3D12_FEATURE_ARCHITECTURE, &caps, sizeof(caps)))
               && !caps.UMA
               && SUCCEEDED(d3d12->adapter->lpVtbl->GetDesc(d3d12->adapter, &gpu)))
            video_state_get_ptr()->local_memory_mb = (unsigned)(gpu.DedicatedVideoMemory >> 20);
      }
   }

#ifdef DEVICE_DEBUG
#if defined(DEBUG) && !defined(__MINGW32__) && !defined(__MINGW64__)
   if (d3d12->device)
   {
      if (SUCCEEDED(d3d12->device->lpVtbl->QueryInterface(d3d12->device, uuidof(ID3D12DebugDevice), (void*)&d3d12->debug_device)))
         RARCH_WARN("[D3D12] Could not create D3D12 debug device.\n");

      if (SUCCEEDED(d3d12->device->lpVtbl->QueryInterface(d3d12->device, uuidof(ID3D12InfoQueue), (void*)&d3d12->info_queue)))
      {
         d3d12->info_queue->lpVtbl->SetBreakOnSeverity(d3d12->info_queue, D3D12_MESSAGE_SEVERITY_ERROR, TRUE);
      }
   }

   if (!SUCCEEDED(D3D12GetDebugInterface(uuidof(ID3D12DeviceRemovedExtendedDataSettings), (void*)&d3d12->device_removed_info)))
      RARCH_WARN("[D3D12] Could not create D3D12 device removed info.\n");

   /* Turn on AutoBreadcrumbs and Page Fault reporting */
   d3d12->device_removed_info->lpVtbl->SetAutoBreadcrumbsEnablement(d3d12->device_removed_info, D3D12_DRED_ENABLEMENT_FORCED_ON);
   d3d12->device_removed_info->lpVtbl->SetPageFaultEnablement(d3d12->device_removed_info, D3D12_DRED_ENABLEMENT_FORCED_ON);
   d3d12->device_removed_info->lpVtbl->SetWatsonDumpEnablement(d3d12->device_removed_info, D3D12_DRED_ENABLEMENT_FORCED_ON);
#endif /* DEBUG */
#endif /* DEVICE_DEBUG */
}

static void d3d12_init_descriptor_heap(D3D12Device device, d3d12_descriptor_heap_t* out)
{
   device->lpVtbl->CreateDescriptorHeap(device, &out->desc, uuidof(ID3D12DescriptorHeap), (void**)&out->handle);
   out->cpu    = D3D12GetCPUDescriptorHandleForHeapStart(out->handle);

   if (out->desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)
      out->gpu = D3D12GetGPUDescriptorHandleForHeapStart(out->handle);
   else
      out->gpu.ptr = 0;

   out->stride = device->lpVtbl->GetDescriptorHandleIncrementSize(device, out->desc.Type);
   out->map    = (bool*)calloc(out->desc.NumDescriptors, sizeof(bool));
}

static bool d3d12_create_root_signature(
      D3D12Device device, D3D12_ROOT_SIGNATURE_DESC* desc, D3D12RootSignature* out)
{
   D3DBlob sig = NULL;
   D3DBlob err = NULL;
   if (FAILED(D3D12SerializeRootSignature(desc, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err)))
   {
      if (err)
      {
         RARCH_ERR(
               "[D3D12] CreateRootSignature failed: \"%s\".\n", (const char*)err->lpVtbl->GetBufferPointer(err));
         Release(err);
      }
      return false;
   }

   device->lpVtbl->CreateRootSignature(
         device, 0,
         sig->lpVtbl->GetBufferPointer(sig),
         sig->lpVtbl->GetBufferSize(sig),
         uuidof(ID3D12RootSignature),
         (void**)out);
   Release(sig);

   return true;
}


static void d3d12_init_compute_sampler(D3D12_STATIC_SAMPLER_DESC *sampler)
{
   memset(sampler, 0, sizeof(*sampler));
   sampler->Filter   = D3D12_FILTER_MIN_MAG_MIP_POINT;
   sampler->AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   sampler->AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   sampler->AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   sampler->MaxLOD   = D3D12_FLOAT32_MAX;
}

static void d3d12_init_descriptors(d3d12_video_t* d3d12)
{
   size_t i;
   int j;
   D3D12_ROOT_SIGNATURE_DESC desc;
   D3D12_ROOT_PARAMETER      root_params[ROOT_ID_MAX];
   D3D12_ROOT_PARAMETER      cs_root_params[CS_ROOT_ID_MAX];
   D3D12_DESCRIPTOR_RANGE    srv_tbl[1]            = { { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1 } };
   D3D12_DESCRIPTOR_RANGE    uav_tbl[1]            = { { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1 } };
   D3D12_DESCRIPTOR_RANGE    sampler_tbl[1]        = { { D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1 } };
   D3D12_STATIC_SAMPLER_DESC static_sampler[2];

   root_params[ROOT_ID_TEXTURE_T].ParameterType    = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   root_params[ROOT_ID_TEXTURE_T].DescriptorTable.NumDescriptorRanges = countof(srv_tbl);
   root_params[ROOT_ID_TEXTURE_T].DescriptorTable.pDescriptorRanges   = srv_tbl;
   root_params[ROOT_ID_TEXTURE_T].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

   root_params[ROOT_ID_SAMPLER_T].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   root_params[ROOT_ID_SAMPLER_T].DescriptorTable.NumDescriptorRanges = countof(sampler_tbl);
   root_params[ROOT_ID_SAMPLER_T].DescriptorTable.pDescriptorRanges   = sampler_tbl;
   root_params[ROOT_ID_SAMPLER_T].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

   root_params[ROOT_ID_UBO].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
   root_params[ROOT_ID_UBO].Descriptor.RegisterSpace  = 0;
   root_params[ROOT_ID_UBO].Descriptor.ShaderRegister = 0;
   root_params[ROOT_ID_UBO].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

   root_params[ROOT_ID_PC].ParameterType              = D3D12_ROOT_PARAMETER_TYPE_CBV;
   root_params[ROOT_ID_PC].Descriptor.RegisterSpace   = 0;
   root_params[ROOT_ID_PC].Descriptor.ShaderRegister  = 1;
   root_params[ROOT_ID_PC].ShaderVisibility           = D3D12_SHADER_VISIBILITY_ALL;

   desc.NumParameters     = countof(root_params);
   desc.pParameters       = root_params;
   desc.NumStaticSamplers = 0;
   desc.pStaticSamplers   = NULL;
   desc.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

   d3d12_create_root_signature(d3d12->device, &desc, &d3d12->desc.rootSignature);

   srv_tbl[0].NumDescriptors     = SLANG_NUM_BINDINGS;
   sampler_tbl[0].NumDescriptors = SLANG_NUM_BINDINGS;
   d3d12_create_root_signature(d3d12->device, &desc, &d3d12->desc.sl_rootSignature);

   cs_root_params[CS_ROOT_ID_TEXTURE_T].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   cs_root_params[CS_ROOT_ID_TEXTURE_T].DescriptorTable.NumDescriptorRanges = countof(srv_tbl);
   cs_root_params[CS_ROOT_ID_TEXTURE_T].DescriptorTable.pDescriptorRanges   = srv_tbl;
   cs_root_params[CS_ROOT_ID_TEXTURE_T].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

   cs_root_params[CS_ROOT_ID_UAV_T].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   cs_root_params[CS_ROOT_ID_UAV_T].DescriptorTable.NumDescriptorRanges = countof(uav_tbl);
   cs_root_params[CS_ROOT_ID_UAV_T].DescriptorTable.pDescriptorRanges   = uav_tbl;
   cs_root_params[CS_ROOT_ID_UAV_T].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

   cs_root_params[CS_ROOT_ID_CONSTANTS].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   /* The mipmap generator and planar/import conversion share this root. */
   cs_root_params[CS_ROOT_ID_CONSTANTS].Constants.Num32BitValues = 20;
   cs_root_params[CS_ROOT_ID_CONSTANTS].Constants.RegisterSpace  = 0;
   cs_root_params[CS_ROOT_ID_CONSTANTS].Constants.ShaderRegister = 0;
   cs_root_params[CS_ROOT_ID_CONSTANTS].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;

   d3d12_init_compute_sampler(&static_sampler[0]);
   static_sampler[1]                = static_sampler[0];
   static_sampler[1].Filter         = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
   static_sampler[1].ShaderRegister = 1;

   desc.NumParameters     = countof(cs_root_params);
   desc.pParameters       = cs_root_params;
   desc.NumStaticSamplers = countof(static_sampler);
   desc.pStaticSamplers   = static_sampler;
   desc.Flags             =
      D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS
      | D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS
      | D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS
      | D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS
      | D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS;

   d3d12_create_root_signature(d3d12->device, &desc, &d3d12->desc.cs_rootSignature);

   d3d12->desc.rtv_heap.desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
   /* countof(renderTargets) swapchain RTs + 2 per shader pass (rt + feedback)
    * + 1 reserved at the end for the HDR readback tonemap target used by
    * d3d12_gfx_read_viewport().  The reserved slot is at fixed offset
    * (countof(renderTargets) + GFX_MAX_SHADERS * 2). */
   d3d12->desc.rtv_heap.desc.NumDescriptors = countof(d3d12->chain.renderTargets) + GFX_MAX_SHADERS * 2 + 1
      + 9; /* views canvas/UI, HDR UI, bloom and the backdrop blur */
   d3d12->desc.rtv_heap.desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
   d3d12_init_descriptor_heap(d3d12->device, &d3d12->desc.rtv_heap);

   d3d12->desc.srv_heap.desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
   d3d12->desc.srv_heap.desc.NumDescriptors = SLANG_NUM_BINDINGS * GFX_MAX_SHADERS + 2048
      /* the views' chains' tables (d3d12_chain_clone) */
      + 2 * SLANG_NUM_BINDINGS * GFX_MAX_SHADERS
      /* the second slot's tables of the chain and of the views' */
      + (D3D12_FRAMES - 1) * 3 * SLANG_NUM_BINDINGS * GFX_MAX_SHADERS
      /* screens' own chains': two a view, across a change of file, of
       * up to half the passes a preset may have */
      + 2 * RETRO_VIDEO_VIEWS_MAX * D3D12_FRAMES * SLANG_NUM_BINDINGS
      * (GFX_MAX_SHADERS / 2);
   d3d12->desc.srv_heap.desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   d3d12_init_descriptor_heap(d3d12->device, &d3d12->desc.srv_heap);

   d3d12->desc.sampler_heap.desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
   /* what a shader-visible sampler heap may hold */
   d3d12->desc.sampler_heap.desc.NumDescriptors = D3D12_SAMPLER_HEAP_SIZE;
   d3d12->desc.sampler_heap.desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   d3d12_init_descriptor_heap(d3d12->device, &d3d12->desc.sampler_heap);

   for (i = 0; i < countof(d3d12->chain.renderTargets); i++)
      d3d12->chain.desc_handles[i].ptr =
         d3d12->desc.rtv_heap.cpu.ptr + i * d3d12->desc.rtv_heap.stride;

   for (i = 0; i < GFX_MAX_SHADERS; i++)
   {
      d3d12->filter.pass[i].rt.rt_view.ptr       =
         d3d12->desc.rtv_heap.cpu.ptr +
         (countof(d3d12->chain.renderTargets) + (2 * i)) * d3d12->desc.rtv_heap.stride;
      d3d12->filter.pass[i].feedback.rt_view.ptr = d3d12->filter.pass[i].rt.rt_view.ptr + d3d12->desc.rtv_heap.stride;

      d3d12->filter.pass[i].textures.ptr         = d3d12_descriptor_heap_slot_alloc(&d3d12->desc.srv_heap).ptr -
         d3d12->desc.srv_heap.cpu.ptr + d3d12->desc.srv_heap.gpu.ptr;

      for (j = 1; j < SLANG_NUM_BINDINGS; j++)
         d3d12_descriptor_heap_slot_alloc(&d3d12->desc.srv_heap);
   }

   /* The passes' second texture tables, side by side after the first */
   d3d12->desc.pass_tables_alt = d3d12_descriptor_heap_range_alloc(
         &d3d12->desc.srv_heap, GFX_MAX_SHADERS * SLANG_NUM_BINDINGS);
   for (i = 0; i < GFX_MAX_SHADERS; i++)
      d3d12->filter.pass[i].textures_alt.ptr =
         d3d12->desc.pass_tables_alt.ptr
         ? d3d12->desc.pass_tables_alt.ptr - d3d12->desc.srv_heap.cpu.ptr
            + d3d12->desc.srv_heap.gpu.ptr
            + i * SLANG_NUM_BINDINGS * d3d12->desc.srv_heap.stride
         : 0;

   /* The swap chain's buffers' SRVs, after the passes' tables, which
    * sit at the start of the heap */
   for (i = 0; i < countof(d3d12->chain.renderTargets); i++)
   {
      d3d12->chain.srv_cpu[i] =
         d3d12_descriptor_heap_slot_alloc(&d3d12->desc.srv_heap);
      d3d12->chain.srv_gpu[i].ptr = d3d12->chain.srv_cpu[i].ptr
         ? d3d12->chain.srv_cpu[i].ptr - d3d12->desc.srv_heap.cpu.ptr
            + d3d12->desc.srv_heap.gpu.ptr
         : 0;
   }
}

   static INLINE D3D12_GPU_DESCRIPTOR_HANDLE
d3d12_create_sampler(D3D12Device device, D3D12_SAMPLER_DESC* desc, d3d12_descriptor_heap_t* heap)
{
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_handle;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle = d3d12_descriptor_heap_slot_alloc(heap);
   gpu_handle.ptr = cpu_handle.ptr - heap->cpu.ptr + heap->gpu.ptr;

   device->lpVtbl->CreateSampler(device, desc, cpu_handle);
   return gpu_handle;
}

static void d3d12_init_samplers(d3d12_video_t* d3d12)
{
   int i;
   D3D12_SAMPLER_DESC desc;

   desc.Filter             = D3D12_FILTER_MIN_MAG_MIP_POINT;
   desc.MipLODBias         = 0.0f;
   desc.MaxAnisotropy      = 1;
   desc.ComparisonFunc     = D3D12_COMPARISON_FUNC_NEVER;
   desc.BorderColor[0]     =
      desc.BorderColor[1]     =
      desc.BorderColor[2]     =
      desc.BorderColor[3]     = 0.0f;
   desc.MinLOD             = -D3D12_FLOAT32_MAX;
   desc.MaxLOD             = D3D12_FLOAT32_MAX;

   for (i = 0; i < RARCH_WRAP_MAX; i++)
   {
      switch (i)
      {
         default:
         case RARCH_WRAP_BORDER:
            desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
            break;

         case RARCH_WRAP_EDGE:
            desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
            break;

         case RARCH_WRAP_REPEAT:
            desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            break;

         case RARCH_WRAP_MIRRORED_REPEAT:
            desc.AddressU = D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
            break;
      }
      desc.AddressV = desc.AddressU;
      desc.AddressW = desc.AddressU;

      desc.Filter   = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
      d3d12->samplers[RARCH_FILTER_LINEAR][i] =
         d3d12_create_sampler(d3d12->device, &desc, &d3d12->desc.sampler_heap);

      desc.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
      d3d12->samplers[RARCH_FILTER_NEAREST][i] =
         d3d12_create_sampler(d3d12->device, &desc, &d3d12->desc.sampler_heap);
   }
}

static void d3d12_init_queue(d3d12_video_t* d3d12)
{
   static const D3D12_COMMAND_QUEUE_DESC desc = {
      D3D12_COMMAND_LIST_TYPE_DIRECT,
      D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
      D3D12_COMMAND_QUEUE_FLAG_NONE,
      0
   };

   d3d12->device->lpVtbl->CreateCommandQueue(
         d3d12->device,
         (D3D12_COMMAND_QUEUE_DESC*)&desc,
         uuidof(ID3D12CommandQueue),
         (void**)&d3d12->queue.handle);
   {
      unsigned i;
      for (i = 0; i < D3D12_FRAMES; i++)
         d3d12->device->lpVtbl->CreateCommandAllocator(
               d3d12->device,
               D3D12_COMMAND_LIST_TYPE_DIRECT,
               uuidof(ID3D12CommandAllocator),
               (void**)&d3d12->queue.allocator[i]);
   }

   d3d12->device->lpVtbl->CreateCommandList(
         d3d12->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, d3d12->queue.allocator[0],
         d3d12->pipes[VIDEO_SHADER_STOCK_BLEND],
         uuidof(ID3D12GraphicsCommandList),
         (void**)&d3d12->queue.cmd);

   d3d12->queue.cmd->lpVtbl->Close(d3d12->queue.cmd);
   d3d12->device->lpVtbl->CreateFence(d3d12->device, 0,
         D3D12_FENCE_FLAG_NONE, uuidof(ID3D12Fence), (void**)&d3d12->queue.fence);
   d3d12->queue.fenceValue = 0;
   d3d12->queue.fenceEvent = CreateEvent(NULL, FALSE, FALSE, NULL);
}

static void d3d12_create_fullscreen_quad_vbo(D3D12Device device,
      D3D12_HEAP_TYPE type, D3D12_VERTEX_BUFFER_VIEW* view, D3D12Resource* vbo)
{
   D3D12_RANGE read_range;
   void *vertex_data_begin                = NULL;
   static const d3d12_vertex_t vertices[] = {
      { { 0.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      { { 0.0f, 1.0f }, { 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      { { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      { { 1.0f, 1.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },

      { { -1.0f, -1.0f }, { 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      { { -1.0f,  1.0f }, { 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      { { 1.0f,  -1.0f }, { 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
      { { 1.0f,   1.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f, 1.0f } },
   };

   view->SizeInBytes    = sizeof(vertices);
   view->StrideInBytes  = sizeof(*vertices);
   view->BufferLocation = d3d12_create_buffer(device, type, view->SizeInBytes, vbo);

   read_range.Begin     = 0;
   read_range.End       = 0;

   D3D12Map(*vbo, 0, &read_range, &vertex_data_begin);
   memcpy(vertex_data_begin, vertices, sizeof(vertices));
   D3D12Unmap(*vbo, 0, NULL);
}

static void d3d12_set_hw_render_texture(void* data, ID3D12Resource* texture, DXGI_FORMAT format)
{
   d3d12_video_t* d3d12            = (d3d12_video_t*)data;
   d3d12->hw_render_texture        = texture;
   d3d12->hw_render_texture_format = format;
}

/* --- drawing a version 2 core's texture without copying it ------------ */

static void d3d12_hw_direct_slot_free(d3d12_video_t *d3d12,
      d3d12_frame_srv_t *entry)
{
   d3d12_descriptor_heap_t *heap = &d3d12->desc.srv_heap;
   if (entry->cpu.ptr)
   {
      unsigned slot   = (unsigned)((entry->cpu.ptr
               - heap->cpu.ptr) / heap->stride);
      heap->map[slot] = false;
      if (heap->start > (int)slot)
         heap->start  = (int)slot;
   }
   if (d3d12->hw_direct.current == entry->resource)
   {
      d3d12->hw_direct.current         = NULL;
      d3d12->hw_direct.current_gpu.ptr = 0;
   }
   Release(entry->resource);
   memset(entry, 0, sizeof(*entry));
}

/* The same of an entry a frame up to @read may have been recorded with:
 * its descriptor and its hold on the texture go once that is done */
static void d3d12_hw_direct_slot_retire(d3d12_video_t *d3d12,
      d3d12_frame_srv_t *entry, UINT64 read)
{
   d3d12_texture_t *old = NULL;
   if (     d3d12->queue.fence
         && d3d12->queue.fence->lpVtbl->GetCompletedValue(
               d3d12->queue.fence) < read
         && (old = (d3d12_texture_t*)calloc(1, sizeof(*old))))
   {
      AddRef(entry->resource);
      old->handle            = entry->resource;
      old->srv_heap          = &d3d12->desc.srv_heap;
      old->desc.MipLevels    = 1;
      old->cpu_descriptor[0] = entry->cpu;
      entry->cpu.ptr         = 0; /* the retired one's to give back */
      d3d12_retire(d3d12, old, NULL, read);
   }
   else if (d3d12->queue.fence)
      d3d12_fence_wait(d3d12, read);
   d3d12_hw_direct_slot_free(d3d12, entry);
}

/* ID3D12Resource::GetDesc is struct-by-value in the C vtable and
 * mingw cannot call it as declared; called as what it is. */
static void d3d12_resource_get_desc(D3D12Resource resource,
      D3D12_RESOURCE_DESC *desc)
{
   D3D12_RESOURCE_DESC *(STDMETHODCALLTYPE *get_desc)(ID3D12Resource*,
         D3D12_RESOURCE_DESC*) =
      (D3D12_RESOURCE_DESC *(STDMETHODCALLTYPE *)(ID3D12Resource*,
            D3D12_RESOURCE_DESC*))resource->lpVtbl->GetDesc;
   get_desc(resource, desc);
}

static bool d3d12_frame_srv_make(d3d12_video_t *d3d12,
      D3D12Resource resource, DXGI_FORMAT format, d3d12_frame_srv_t *entry)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC desc;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   d3d12_descriptor_heap_t *heap = &d3d12->desc.srv_heap;

   cpu = d3d12_descriptor_heap_slot_alloc(heap);
   if (!cpu.ptr)
      return false;

   desc.Format                        = format;
   desc.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   desc.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
   desc.Texture2D.MipLevels           = 1;
   desc.Texture2D.MostDetailedMip     = 0;
   desc.Texture2D.PlaneSlice          = 0;
   desc.Texture2D.ResourceMinLODClamp = 0.0f;
   d3d12->device->lpVtbl->CreateShaderResourceView(d3d12->device,
         resource, &desc, cpu);

   resource->lpVtbl->AddRef(resource);
   entry->resource = resource;
   entry->cpu      = cpu;
   entry->gpu.ptr  = cpu.ptr - heap->cpu.ptr + heap->gpu.ptr;
   return true;
}

#ifdef HAVE_TEMPORAL_UPSCALER
/* The upscaler owns the output. Each SRV keeps its texture alive through
 * the last submission that sampled it, including repeats. Never drain
 * the core's cache to make room for a different output. */
static bool d3d12_output_lookup(d3d12_video_t *d3d12,
      D3D12Resource resource, DXGI_FORMAT format,
      D3D12_GPU_DESCRIPTOR_HANDLE *gpu)
{
   unsigned i;
   unsigned slot = D3D12_FRAMES;
   for (i = 0; i < D3D12_FRAMES; i++)
   {
      d3d12_frame_srv_t *entry = &d3d12->hw_direct.output[i];
      if (entry->resource == resource)
      {
         *gpu = entry->gpu;
         return true;
      }
      if (!entry->resource)
         slot = i;
   }
   if (slot == D3D12_FRAMES && d3d12->queue.fence)
   {
      uint64_t done = d3d12->queue.fence->lpVtbl->GetCompletedValue(
            d3d12->queue.fence);
      for (i = 0; i < D3D12_FRAMES; i++)
         if (d3d12->hw_direct.last_read[i] <= done)
         {
            slot = i;
            d3d12_hw_direct_slot_free(d3d12, &d3d12->hw_direct.output[i]);
            break;
         }
   }
   if (slot == D3D12_FRAMES || !d3d12_frame_srv_make(d3d12, resource,
            format, &d3d12->hw_direct.output[slot]))
      return false;
   *gpu = d3d12->hw_direct.output[slot].gpu;
   return true;
}

#endif

/* The frame just given the GPU may read the current texture: its
 * descriptor stays until that has executed */
static void d3d12_hw_direct_submitted(d3d12_video_t *d3d12)
{
   unsigned i;
   if (!d3d12->hw_direct.current)
      return;
   for (i = 0; i < countof(d3d12->hw_direct.cache); i++)
      if (d3d12->hw_direct.cache[i].resource == d3d12->hw_direct.current)
         d3d12->hw_direct.cache_read[i] = d3d12->queue.frameSignal;
#ifdef HAVE_TEMPORAL_UPSCALER
   for (i = 0; i < D3D12_FRAMES; i++)
      if (d3d12->hw_direct.output[i].resource == d3d12->hw_direct.current)
         d3d12->hw_direct.last_read[i] = d3d12->queue.frameSignal;
#endif
}

/* The descriptor to draw the core's texture through, in the driver's
 * own heap. False if there is none to be had; the frame is copied then. */
static bool d3d12_hw_direct_lookup(d3d12_video_t *d3d12,
      D3D12Resource resource, DXGI_FORMAT format,
      D3D12_GPU_DESCRIPTOR_HANDLE *gpu)
{
   unsigned i, take = 0;

#ifdef HAVE_TEMPORAL_UPSCALER
   if (resource == d3d12->ngx_out.texture)
      return d3d12_output_lookup(d3d12, resource, format, gpu);
#endif
   for (i = 0; i < countof(d3d12->hw_direct.cache); i++)
   {
      if (d3d12->hw_direct.cache[i].resource == resource)
      {
         *gpu = d3d12->hw_direct.cache[i].gpu;
         return true;
      }
      /* The first free place, or the one unread longest */
      if (     d3d12->hw_direct.cache[take].resource
            && (!d3d12->hw_direct.cache[i].resource
               || d3d12->hw_direct.cache_read[i]
                  < d3d12->hw_direct.cache_read[take]))
         take = i;
   }

   i = take;
   if (d3d12->hw_direct.cache[i].resource)
   {
      /* All taken: a core's textures changed, which is a change of
       * resolution. The one unread longest makes room; a frame still on
       * the queue may have been recorded with it, and is not waited for. */
      d3d12_hw_direct_slot_retire(d3d12, &d3d12->hw_direct.cache[i],
            d3d12->hw_direct.cache_read[i]);
   }

   if (!d3d12_frame_srv_make(d3d12, resource, format,
            &d3d12->hw_direct.cache[i]))
      return false;
   d3d12->hw_direct.cache_read[i] = d3d12->queue.fenceValue + 1;
   *gpu = d3d12->hw_direct.cache[i].gpu;
   return true;
}

#ifdef HAVE_PYROWAVE
void video_d3d12_pyrowave_detach(void *data, void *codec)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   unsigned i;
   if (!d3d12 || d3d12->pyrowave_player != codec) return;
   for (i = 0; i < countof(d3d12->pyrowave_views); i++)
      if (d3d12->pyrowave_views[i].ptr)
      {
         unsigned k;
         for (k = 0; k < countof(d3d12->hw_direct.cache); k++)
            if (d3d12->hw_direct.cache[k].cpu.ptr == d3d12->pyrowave_views[i].ptr)
            {
               d3d12_hw_direct_slot_free(d3d12, &d3d12->hw_direct.cache[k]);
               break;
            }
         d3d12->pyrowave_views[i].ptr = 0;
      }
   if (d3d12->pyrowave_last_image && d3d12->hw_render_texture == d3d12->pyrowave_last_image)
   {
      d3d12->hw_render_texture = NULL;
      d3d12->flags &= ~D3D12_ST_FLAG_HW_IFACE_ENABLE;
   }
   d3d12->pyrowave_last_image = NULL;
   d3d12->hw_direct.current = NULL;
   d3d12->hw_direct.current_gpu.ptr = 0;
   Release(d3d12->pyrowave_spare_cmd);
   Release(d3d12->pyrowave_spare_allocator);
   Release(d3d12->pyrowave_marker);
   d3d12->pyrowave_spare_cmd = NULL;
   d3d12->pyrowave_spare_allocator = NULL;
   d3d12->pyrowave_marker = NULL;
   d3d12->pyrowave_quiescing = true;
   d3d12->pyrowave_marker_submitted = d3d12->pyrowave_retired = false;
   d3d12->pyrowave_player = NULL;
   d3d12->pyrowave_receiver = d3d12->pyrowave_sender = NULL;
}

void video_d3d12_pyrowave_resume(void *data)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   HRESULT removed;
   if (!d3d12 || !d3d12->device) return;
   removed = d3d12->device->lpVtbl->GetDeviceRemovedReason(d3d12->device);
   if (FAILED(removed)) d3d12_device_removed(d3d12, removed);
   d3d12->pyrowave_quiescing = (d3d12->flags & D3D12_ST_FLAG_DEVICE_REMOVED) != 0;
}

static bool d3d12_pyrowave_attach(void *data, void *codec, bool source)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   unsigned i;
   if (!d3d12 || !codec || d3d12->pyrowave_player) return false;
   d3d12->pyrowave_player = codec;
   i = countof(d3d12->pyrowave_views);
   if (!source)
   for (i = 0; i < countof(d3d12->pyrowave_views); i++)
   {
      ID3D12Resource *resource = record_pyrowave_d3d12_texture((const record_pyrowave_d3d12_t*)codec, i);
      D3D12_GPU_DESCRIPTOR_HANDLE gpu;
      unsigned k;
      if (!resource) break;
      /* Only vacant cache entries: cold registration never invokes the
       * HW-core lookup's eviction/drain fallback. */
      for (k = 0; k < countof(d3d12->hw_direct.cache); k++)
         if (!d3d12->hw_direct.cache[k].resource) break;
      if (k == countof(d3d12->hw_direct.cache)) break;
      if (!d3d12_hw_direct_lookup(d3d12, resource, DXGI_FORMAT_R32G32B32A32_FLOAT, &gpu)) break;
      d3d12->pyrowave_views[i] = d3d12->hw_direct.cache[k].cpu;
   }
   if (i == countof(d3d12->pyrowave_views)
         && SUCCEEDED(d3d12->device->lpVtbl->CreateFence(d3d12->device, 0,
            D3D12_FENCE_FLAG_NONE, uuidof(ID3D12Fence), (void**)&d3d12->pyrowave_marker))
         && SUCCEEDED(d3d12->device->lpVtbl->CreateCommandAllocator(d3d12->device,
            D3D12_COMMAND_LIST_TYPE_DIRECT, uuidof(ID3D12CommandAllocator),
            (void**)&d3d12->pyrowave_spare_allocator))
         && SUCCEEDED(d3d12->device->lpVtbl->CreateCommandList(d3d12->device, 0,
            D3D12_COMMAND_LIST_TYPE_DIRECT, d3d12->pyrowave_spare_allocator, NULL,
            uuidof(ID3D12GraphicsCommandList), (void**)&d3d12->pyrowave_spare_cmd))
         && SUCCEEDED(d3d12->pyrowave_spare_cmd->lpVtbl->Close(d3d12->pyrowave_spare_cmd)))
      return true;
   video_d3d12_pyrowave_detach(data, codec);
   video_d3d12_pyrowave_resume(data);
   return false;
}

bool video_d3d12_pyrowave_attach(void *data, void *codec)
{ return d3d12_pyrowave_attach(data, codec, false); }

bool video_d3d12_pyrowave_source_attach(void *data, void *codec, void *context)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12_pyrowave_attach(data, codec, true)) return false;
   d3d12->pyrowave_sender = context;
   return true;
}

int video_d3d12_pyrowave_quiesce(void *data, void *codec)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   UINT64 done;
   HRESULT result, removed;
   unsigned slot;
   if (!d3d12 || !codec || d3d12->pyrowave_player != codec || !d3d12->pyrowave_marker) return -1;
   if (d3d12->pyrowave_retired) return 1;
   d3d12->pyrowave_quiescing = true;
   removed = d3d12->device->lpVtbl->GetDeviceRemovedReason(d3d12->device);
   if (SUCCEEDED(removed))
   {
      if (!d3d12->pyrowave_marker_submitted)
      {
         result = d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle, d3d12->pyrowave_marker, 1);
         if (FAILED(result))
         {
            removed = d3d12->device->lpVtbl->GetDeviceRemovedReason(d3d12->device);
            if (SUCCEEDED(removed)) return result == E_OUTOFMEMORY ? 0 : -1;
         }
         else d3d12->pyrowave_marker_submitted = true;
      }
      if (SUCCEEDED(removed))
      {
         done = d3d12->pyrowave_marker->lpVtbl->GetCompletedValue(d3d12->pyrowave_marker);
         if (done == ~(UINT64)0)
         {
            removed = d3d12->device->lpVtbl->GetDeviceRemovedReason(d3d12->device);
            if (SUCCEEDED(removed)) return -1;
         }
         else if (done < 1) return 0;
      }
   }
   if (SUCCEEDED(removed))
   {
      /* Other renderer lends may already name the abandoned list's next
       * signal, even when Close failed before frameSignal was assigned.
       * The queue marker proves all work retired. Skip that label too so
       * its borrows retire, and future submissions cannot reuse its value. */
      if (d3d12->queue.fenceValue == ~(UINT64)0) return -1;
      result = d3d12->queue.fence->lpVtbl->Signal(d3d12->queue.fence,
            d3d12->queue.fenceValue + 1);
      if (FAILED(result)) return -1;
      d3d12->queue.frameSignal = ++d3d12->queue.fenceValue;
   }
   else d3d12_device_removed(d3d12, removed);
   if (!d3d12->pyrowave_spare_cmd || !d3d12->pyrowave_spare_allocator) return -1;
   slot = d3d12->queue.slot;
   Release(d3d12->queue.cmd);
   Release(d3d12->queue.allocator[slot]);
   d3d12->queue.cmd = d3d12->pyrowave_spare_cmd;
   d3d12->queue.allocator[slot] = d3d12->pyrowave_spare_allocator;
   d3d12->pyrowave_spare_cmd = NULL;
   d3d12->pyrowave_spare_allocator = NULL;
   d3d12->pyrowave_retired = true;
   return 1;
}

static bool d3d12_pyrowave_execute(d3d12_video_t *d3d12, void *receiver)
{
   HRESULT result = d3d12->queue.cmd->lpVtbl->Close(d3d12->queue.cmd);
   if (SUCCEEDED(result))
   {
      d3d12_execute_frame_lists(d3d12);
      d3d12->queue.frameSignal = ++d3d12->queue.fenceValue;
      d3d12->queue.slotSignal[d3d12->queue.slot] = d3d12->queue.frameSignal;
      result = d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
            d3d12->queue.fence, d3d12->queue.frameSignal);
   }
   if (SUCCEEDED(result)) return true;
   if (d3d12->pyrowave_player)
   {
      d3d12->pyrowave_quiescing = true;
      if (receiver) record_pyrowave_receiver_d3d12_failed(receiver);
      else record_pyrowave_failed(d3d12->pyrowave_sender);
   }
   return false;
}
#endif

/* Whether a preset's passes may read the frame where the core leaves
 * it, @desc's texture, as Original and as the first pass's Source: when
 * the preset keeps no history, which is copied out of filter.history[0],
 * and the frame is in a texture of one level - the whole of it, or its
 * corner when every pass reads the frame through the rectangle. */
static bool d3d12_preset_reads_in_place(d3d12_video_t *d3d12,
      const D3D12_RESOURCE_DESC *desc, unsigned width, unsigned height)
{
   unsigned i;
   if (d3d12->filter.shader_preset->history_size)
      return false;
   if (     desc->MipLevels != 1 || desc->DepthOrArraySize != 1
         || desc->Width < width  || desc->Height < height)
      return false;
   if (desc->Width == width && desc->Height == height)
      return true;
   for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
      if (!d3d12->filter.pass[i].semantics.frame_in_place)
         return false;
   return true;
}

static void d3d12_hw_direct_free(d3d12_video_t *d3d12)
{
   unsigned i;
   for (i = 0; i < countof(d3d12->hw_direct.cache); i++)
      d3d12_hw_direct_slot_free(d3d12, &d3d12->hw_direct.cache[i]);
#ifdef HAVE_TEMPORAL_UPSCALER
   for (i = 0; i < D3D12_FRAMES; i++)
      d3d12_hw_direct_slot_free(d3d12, &d3d12->hw_direct.output[i]);
#endif
   memset(&d3d12->hw_direct, 0, sizeof(d3d12->hw_direct));
}

/* --- libretro_d3d12.h version 2, without the threaded wrapper ---------
 *
 * The driver's frame is recorded inside video_refresh and reads the
 * core's texture on the GPU after it. An index a frame slot: the texture
 * is the core's again once the last frame that read it has executed,
 * and the core draws the next meanwhile. The driver's own wait
 * (d3d12_slot_begin) is what keeps the frames in flight to its depth. */

static unsigned d3d12_hw_v2_get_sync_index(void *data)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   return d3d12 ? d3d12->hw_v2.index : 0;
}

static unsigned d3d12_hw_v2_get_sync_index_mask(void *data)
{
   (void)data;
   return (1u << D3D12_FRAMES) - 1u;
}

static void d3d12_hw_v2_wait_sync_index(void *data)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   D3D12Fence fence;
   UINT64 value;
   if (     !d3d12 || !(fence = d3d12->hw_v2.done)
         || !(value = d3d12->hw_v2.slot_value[d3d12->hw_v2.index]))
      return;
   if (fence->lpVtbl->GetCompletedValue(fence) >= value)
      return;
   fence->lpVtbl->SetEventOnCompletion(fence, value,
         d3d12->hw_v2.done_event);
   d3d12_fence_event_wait(d3d12, fence, value, d3d12->hw_v2.done_event);
}

/* The wait for the core's work goes onto the queue here, ahead of the
 * frame's command list, which is submitted later in this same
 * video_refresh: a wait on the GPU's timeline, none on this thread. */
static void d3d12_hw_v2_set_texture_fenced(void *data, ID3D12Resource *texture,
      DXGI_FORMAT format, ID3D12Fence *fence, UINT64 value)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12)
      return;
   d3d12->hw_render_texture        = texture;
   d3d12->hw_render_texture_format = format;
   d3d12->hw_direct.eligible       = texture != NULL;
   d3d12->hw_v2.handed             = true;
   if (texture && fence)
      d3d12->queue.handle->lpVtbl->Wait(d3d12->queue.handle, fence, value);
}

#ifdef HAVE_TEMPORAL_UPSCALER
static bool d3d12_upscaler_optimal_cb(void *data, unsigned mode,
      unsigned out_dims, unsigned *render_dims,
      unsigned *min_dims, unsigned *max_dims)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   return d3d12_upscaler_optimal(d3d12->ngx, mode, out_dims, render_dims,
         min_dims, max_dims);
}

static video_upscaler_backend_t d3d12_upscaler_backend = {
   NULL, d3d12_upscaler_optimal_cb
};

/* The core's texture through the upscaler, when it brought the inputs
 * and the sizes fit: the output takes its place for the frame, in the
 * state set_texture hands textures over in. A repeated frame shows
 * the last output. */
static void d3d12_upscale_input(d3d12_video_t *d3d12,
      D3D12GraphicsCommandList cmd, const void *frame, unsigned *dims)
{
   d3d12_upscaler_image_t color;
   const struct retro_hw_upscaler_inputs *inputs = video_upscaler_take_inputs();
   unsigned out_dims = d3d12->vp.dims;
   video_upscaler_set_output(out_dims);
   if (frame != RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (VIDEO_SCALE_W(*dims) && VIDEO_SCALE_H(*dims))
      {
         d3d12->ngx_out.texture = NULL;
         video_upscaler_note_output(false);
         d3d12->ngx_in_dims     = 0;
      }
      return;
   }
   if (d3d12->hw_render_texture)
   {
      if (!VIDEO_SCALE_W(*dims) || !VIDEO_SCALE_H(*dims))
         return;
      color.texture = d3d12->hw_render_texture;
      color.format  = d3d12->hw_render_texture_format;
      color.state   = D3D12_RESOURCE_STATE_COPY_SOURCE;
      color.dims    = *dims;
      if (!inputs || !d3d12_upscaler_upscale(d3d12->ngx, cmd, &color, inputs,
               video_upscaler_mode(out_dims), out_dims, &d3d12->ngx_out))
      {
         d3d12->ngx_out.texture = NULL;
         video_upscaler_note_output(false);
         d3d12->ngx_in_dims     = 0;
         return;
      }
      video_upscaler_note_output(true);
      if (video_upscaler_show_original())
      {
         d3d12->ngx_in_dims = 0;
         return;
      }
      d3d12->ngx_in_dims = color.dims;
   }
   else if (!d3d12->ngx_out.texture)
      return;
   /* The direct path also lets a view copy just its rectangle out
    * of this output. A whole-frame history still takes its own copy. */
   d3d12->hw_render_texture        = d3d12->ngx_out.texture;
   d3d12->hw_render_texture_format = d3d12->ngx_out.format;
   d3d12->hw_direct.eligible       = true;
   *dims                           = d3d12->ngx_out.dims;
}
#endif

static void *d3d12_gfx_init(const video_info_t* video)
{
#ifdef HAVE_MONITOR
   MONITORINFOEX  current_mon;
   HMONITOR       hm_to_use;
   WNDCLASSEX     wndclass = { 0 };
#endif
   settings_t*    settings = config_get_ptr();
   d3d12_video_t* d3d12    = (d3d12_video_t*)calloc(1, sizeof(*d3d12));

#if defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(DEBUG)
   bool factory_started;
#endif
   if (!d3d12)
      return NULL;
#ifdef HAVE_DXGI_HDR
   d3d12->hdr_mode_latched = video_driver_hdr_main()->mode;
#endif

#if defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(DEBUG)
   /* Leave debug builds to enable the debug layer before creating DXGI. */
   factory_started = dxgi_factory_start();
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
   /* the window may be left up for the next D3D12 driver, and taken
    * from the last: d3d12_gfx_free() and the swap chain's creation
    * below do what that needs */
   win32_window_tag("d3d12");
   win32_window_init(&wndclass, true, NULL);
#endif

   win32_monitor_info(&current_mon, &hm_to_use, &d3d12->cur_mon_id);
#endif

   d3d12->vp.full_dims   = video->dims;

#ifdef HAVE_MONITOR
   if (!VIDEO_SCALE_W(d3d12->vp.full_dims))
      VIDEO_SCALE_PUT_W(d3d12->vp.full_dims, current_mon.rcMonitor.right - current_mon.rcMonitor.left);
   if (!VIDEO_SCALE_H(d3d12->vp.full_dims))
      VIDEO_SCALE_PUT_H(d3d12->vp.full_dims, current_mon.rcMonitor.bottom - current_mon.rcMonitor.top);
#endif

   if (!win32_set_video_mode(d3d12, d3d12->vp.full_dims, video->fullscreen))
   {
      RARCH_ERR("[D3D12] win32_set_video_mode failed.\n");
#if defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(DEBUG)
      if (factory_started)
         d3d12->factory = dxgi_factory_take();
#endif
      goto error;
   }

   /* the swap chain is made the size the window really is */
   d3d12->vp.full_dims = win32_window_client_dims(d3d12->vp.full_dims);

#ifdef HAVE_DXGI_HDR
   if (d3d12->hdr_mode_latched > 0)
      d3d12->flags                       |=  D3D12_ST_FLAG_HDR_ENABLE;
   else
      d3d12->flags                       &= ~D3D12_ST_FLAG_HDR_ENABLE;
   d3d12->hdr.max_output_nits             = 1000.0f;
   d3d12->hdr.min_output_nits             = 0.001f;
   d3d12->hdr.max_cll                     = 0.0f;
   d3d12->hdr.max_fall                    = 0.0f;
   d3d12->hdr.display_peak                = video_driver_hdr_metadata_peak(0.0f);
#endif

   if (settings->bools.video_waitable_swapchains)
      d3d12->flags |=  D3D12_ST_FLAG_WAITABLE_SWAPCHAINS;
   else
      d3d12->flags &= ~D3D12_ST_FLAG_WAITABLE_SWAPCHAINS;

   if (video->vsync)
      d3d12->flags |=  D3D12_ST_FLAG_VSYNC;
   else
      d3d12->flags &= ~D3D12_ST_FLAG_VSYNC;

   /* no input driver of this driver's own: the frontend starts the
    * one that goes with a Windows window */
   input_driver_video_window(INPUT_WINDOW_WINDOWS, NULL);

#if defined(HAVE_THREADS) && !defined(__WINRT__) && !defined(DEBUG)
   if (factory_started)
      d3d12->factory = dxgi_factory_take();
#endif
   d3d12_init_base(d3d12);

   if (!d3d12->device)
      goto error;

   d3d12->cpu_write_heap = d3d12_cpu_write_heap_type(d3d12->device);
   if (d3d12->cpu_write_heap != D3D12_HEAP_TYPE_UPLOAD)
      RARCH_LOG("[D3D12] Buffers the CPU writes go to video memory (GPU upload heap).\n");

   d3d12_init_descriptors(d3d12);
   d3d12_init_queue(d3d12);

#ifdef __WINRT__
   if (!d3d12_init_swapchain(d3d12, VIDEO_SCALE_W(d3d12->vp.full_dims), VIDEO_SCALE_H(d3d12->vp.full_dims), uwp_get_corewindow()))
      goto error;
#else
   if (!d3d12_init_swapchain(d3d12, VIDEO_SCALE_W(d3d12->vp.full_dims), VIDEO_SCALE_H(d3d12->vp.full_dims), main_window.hwnd))
   {
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
      /* On a window the last driver left up, DXGI may refuse a swap
       * chain - something of the old one is still alive on it. Then
       * the window is not worth having: a new one, and once more. */
      if (     !win32_window_was_taken()
            || !win32_window_remake(d3d12, d3d12->vp.full_dims,
                  video->fullscreen)
            || !d3d12_init_swapchain(d3d12,
                  VIDEO_SCALE_W(d3d12->vp.full_dims),
                  VIDEO_SCALE_H(d3d12->vp.full_dims),
                  main_window.hwnd))
#endif
         goto error;
   }
#endif

   /* After the swap chain: the pipes are made for its format. */
   if (!d3d12_gfx_init_pipelines(d3d12))
      goto error;

#ifdef HAVE_DXGI_HDR
   /* Now that the swapchain exists, recreate HDR pipes if the actual
    * swapchain format differs from the initial 10-bit assumption. */
   {
      DXGI_FORMAT sc_fmt = d3d12->chain.formats[d3d12->chain.bit_depth];
      if (d3d12->chain.hdr_pipe_format != sc_fmt)
         d3d12_gfx_init_hdr_pipes(d3d12, sc_fmt);
   }
#endif

   d3d12_init_samplers(d3d12);
   d3d12_set_filtering(d3d12, 0, video->smooth, video->ctx_scaling);

   {
      static const uint32_t white = 0xffffffff;
      d3d12->sprites.white.desc.Width  = 1;
      d3d12->sprites.white.desc.Height = 1;
      d3d12->sprites.white.desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
      d3d12->sprites.white.srv_heap    = &d3d12->desc.srv_heap;
      d3d12->sprites.white.sampler     =
         d3d12->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
      d3d12_init_texture(d3d12->device, &d3d12->sprites.white);
      if (d3d12->sprites.white.upload_buffer)
         d3d12_update_texture(1, 1, 0, DXGI_FORMAT_B8G8R8A8_UNORM,
               &white, &d3d12->sprites.white);
   }

   d3d12_create_fullscreen_quad_vbo(d3d12->device, d3d12->cpu_write_heap, &d3d12->frame.vbo_view, &d3d12->frame.vbo);
   d3d12_create_fullscreen_quad_vbo(d3d12->device, d3d12->cpu_write_heap, &d3d12->menu.vbo_view, &d3d12->menu.vbo);

   /* capacity sprites a slot */
   d3d12->sprites.capacity                = 16 * 1024;
   d3d12->sprites.vbo_view.SizeInBytes    = sizeof(d3d12_sprite_t)
      * d3d12->sprites.capacity * D3D12_FRAMES;
   d3d12->sprites.vbo_view.StrideInBytes  = sizeof(d3d12_sprite_t);
   /* In the upload heap whatever the device offers: the font lays a
    * right-aligned or centred line out in place and shifts it, which
    * reads the sprites back, and reads from video memory crawl. */
   d3d12->sprites.vbo_view.BufferLocation = d3d12_create_buffer(
         d3d12->device, D3D12_HEAP_TYPE_UPLOAD,
         d3d12->sprites.vbo_view.SizeInBytes, &d3d12->sprites.vbo);

   d3d12_cb_create(d3d12->device, d3d12->cpu_write_heap, &d3d12->ubo_view,
         D3D12_SLOT_BYTES, &d3d12->ubo);

   video_mvp_unit(d3d12->unit_mvp.data, 0);

   d3d12->effect_width  = d3d12->chain.viewport.Width;
   d3d12->effect_height = d3d12->chain.viewport.Height;

   {
      unsigned slot;
      D3D12_RANGE none = {0, 0};
      if (!d3d12->ubo || FAILED(D3D12Map(d3d12->ubo, 0, &none,
                  (void**)&d3d12->ubo_mapped)) || !d3d12->ubo_mapped)
         goto error;
      for (slot = 0; slot < D3D12_FRAMES; slot++)
      {
         d3d12_uniform_t *ubo = d3d12_effect_slot(d3d12, slot);
         ubo->mvp = d3d12->unit_mvp;
         memset(&ubo->params, 0, sizeof(ubo->params));
         memset(ubo->ribbon, 0, sizeof(ubo->ribbon));
      }
   }
   d3d12->ubo_stale = 0;

   if (video->source_hdr10)
      d3d12->flags             |=  D3D12_ST_FLAG_SOURCE_HDR10;
   else
      d3d12->flags             &= ~D3D12_ST_FLAG_SOURCE_HDR10;
   if (video->source_fp16)
      d3d12->flags             |=  D3D12_ST_FLAG_SOURCE_FP16;
   else
      d3d12->flags             &= ~D3D12_ST_FLAG_SOURCE_FP16;

#ifdef HAVE_DXGI_HDR
   d3d12->hdr.ubo_values.mvp                 = d3d12->unit_mvp;
   d3d12->hdr.menu_nits           = video_driver_hdr_main()->menu_nits;
   d3d12->hdr.ubo_values.paper_white_nits    = video_driver_hdr_main()->paper_white_nits;

   d3d12->hdr.ubo_values.source_size.width   = 0.0f;
   d3d12->hdr.ubo_values.source_size.height  = 0.0f;
   d3d12->hdr.ubo_values.output_size.width   = d3d12->filter.output_size.x;
   d3d12->hdr.ubo_values.output_size.height  = d3d12->filter.output_size.y;

   d3d12->hdr.ubo_values.subpixel_layout     = settings->uints.video_hdr_subpixel_layout;
   d3d12->hdr.ubo_values.scanlines           = settings->bools.video_hdr_scanlines;
   d3d12->hdr.ubo_values.expand_gamut        = settings->uints.video_hdr_expand_gamut;

   d3d12_hdr_content_ubo(d3d12, false, d3d12->hdr_mode_latched,
         &d3d12->hdr.ubo_values.inverse_tonemap,
         &d3d12->hdr.ubo_values.hdr10,
         &d3d12->hdr.ubo_values.hdr_mode);

   d3d12_hdr_init_slots(d3d12);
#endif

   {
      static const math_matrix_4x4 identity = VIDEO_MVP_IDENTITY;
      d3d12->identity = identity;
   }

   d3d12->frame.rotation = ~0u;
   d3d12_gfx_set_rotation(d3d12, 0);
   video_driver_set_output_dims(d3d12->vp.full_dims);
   d3d12->chain.viewport.Width  = VIDEO_SCALE_W(d3d12->vp.full_dims);
   d3d12->chain.viewport.Height = VIDEO_SCALE_H(d3d12->vp.full_dims);

   d3d12->flags                |=  D3D12_ST_FLAG_RESIZE_VIEWPORT;

   if (video->force_aspect)
      d3d12->flags             |=  D3D12_ST_FLAG_KEEP_ASPECT;
   else
      d3d12->flags             &= ~D3D12_ST_FLAG_KEEP_ASPECT;

   if (video->source_fp16
         && (!(d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
            || d3d12->chain.bit_depth != DXGI_SWAPCHAIN_BIT_DEPTH_16))
      goto error;

   d3d12->format                = video->source_fp16
      ? DXGI_FORMAT_R16G16B16A16_FLOAT : video->source_10bit
      ? DXGI_FORMAT_R10G10B10A2_UNORM
      : ((video->rgb32)
      ? DXGI_FORMAT_B8G8R8X8_UNORM : DXGI_FORMAT_B5G6R5_UNORM);

   d3d12->filter.history[0].desc.Format = d3d12->format;
   d3d12->filter.history[0].desc.Width  = 4;
   d3d12->filter.history[0].desc.Height = 4;
   d3d12->filter.history[0].srv_heap    = &d3d12->desc.srv_heap;
   d3d12_release_texture(d3d12, &d3d12->filter.history[0]);
   d3d12_init_texture(d3d12->device, &d3d12->filter.history[0]);


   if (video_driver_get_hw_context()->context_type  == RETRO_HW_CONTEXT_D3D12)
   {
      d3d12->flags                     |= D3D12_ST_FLAG_HW_IFACE_ENABLE;
      d3d12->hw_iface.interface_type    = RETRO_HW_RENDER_INTERFACE_D3D12;
      d3d12->hw_iface.interface_version = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION;
      d3d12->hw_iface.handle            = d3d12;
      d3d12->hw_iface.device            = d3d12->device;
      d3d12->hw_iface.queue             = d3d12->queue.handle;
      d3d12->hw_iface.required_state    = D3D12_RESOURCE_STATE_COPY_SOURCE;
      d3d12->hw_iface.set_texture       = d3d12_set_hw_render_texture;
      d3d12->hw_iface.D3DCompile        = D3DCompile;
#ifdef HAVE_TEMPORAL_UPSCALER
      if (config_get_ptr()->uints.video_temporal_upscaler && video_upscaler_wanted())
      {
         enum video_temporal_upscaler kind = (enum video_temporal_upscaler)
            config_get_ptr()->uints.video_temporal_upscaler;
         char dir[DIR_MAX_LENGTH];
         video_upscaler_dir(kind, dir, sizeof(dir));
         d3d12->ngx = d3d12_upscaler_init_async(kind, d3d12->device, dir);
         if (d3d12->ngx)
         {
            d3d12_upscaler_backend.data = d3d12;
            video_upscaler_attach(&d3d12_upscaler_backend);
            video_upscaler_set_output(d3d12->vp.dims);
         }
      }
#endif
      /* Version 2 only for a core that asked for it; every other core
       * compares interface_version against 1 and refuses anything else. */
      if (d3d12_hw_interface_negotiated_version()
            >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2)
      {
         if (     !d3d12->hw_v2.done
               && SUCCEEDED(d3d12->device->lpVtbl->CreateFence(d3d12->device, 0,
                     D3D12_FENCE_FLAG_NONE, uuidof(ID3D12Fence),
                     (void**)&d3d12->hw_v2.done)))
            d3d12->hw_v2.done_event = CreateEvent(NULL, FALSE, FALSE, NULL);
         if (d3d12->hw_v2.done && d3d12->hw_v2.done_event)
         {
            d3d12->hw_iface.interface_version   = RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
            d3d12->hw_iface.get_sync_index      = d3d12_hw_v2_get_sync_index;
            d3d12->hw_iface.get_sync_index_mask = d3d12_hw_v2_get_sync_index_mask;
            d3d12->hw_iface.wait_sync_index     = d3d12_hw_v2_wait_sync_index;
            d3d12->hw_iface.set_texture_fenced  = d3d12_hw_v2_set_texture_fenced;
            RARCH_LOG("[D3D12] Hardware render interface version 2.\n");
         }
      }
   }

#ifdef D3D12_FRAME_IMPORT
   d3d12_frame_import_init(d3d12);
#endif
   /* Read before the first frame */
   retro_atomic_store_release_int(&d3d12->views.fallback,
         d3d12_views_whole(d3d12, true,
               settings->uints.video_shader_subframes > 1
            && settings->bools.video_scan_subframes) ? 1 : 0);
   d3d12_views_publish(d3d12);
#ifdef D3D12_WINDOWS
   d3d12_windows_take(d3d12);
#endif
#ifdef HAVE_PYROWAVE
   retro_atomic_int_init(&d3d12->pyrowave_format, (int)d3d12->chain.formats[d3d12->chain.bit_depth]);
#endif
   return d3d12;

error:
   RARCH_ERR("[D3D12] Failed to init video driver.\n");
   d3d12_gfx_free(d3d12);
   return NULL;
}

/* A direct draw uses the front slot's size uniforms and format, but
 * its resource and SRV come from the lender. A later copy or software
 * upload needs storage even when the dimensions have not changed. */
static void d3d12_frame_storage(d3d12_video_t *d3d12,
      unsigned width, unsigned height, bool borrowed)
{
   d3d12_texture_t *front = &d3d12->filter.history[0];
   if (front->handle && (borrowed || front->desc.Width != width
            || front->desc.Height != height))
   {
      DXGI_FORMAT format = front->desc.Format;
      d3d12_release_texture(d3d12, front);
      /* Immediate release, unlike retirement, leaves the old pointers. */
      memset(front, 0, sizeof(*front));
      front->desc.Format = format;
      front->desc.MipLevels = 1;
   }
   if (front->handle)
      return;

   front->desc.Width  = width;
   front->desc.Height = height;
   front->srv_heap    = &d3d12->desc.srv_heap;
   d3d12->upload.held.held_src = NULL;
   if (borrowed)
   {
      front->size_data.x = (float)width;
      front->size_data.y = (float)height;
      front->size_data.z = 1.0f / width;
      front->size_data.w = 1.0f / height;
      return;
   }
   front->media_storage_only = true;
   GFX_INSTR_INC(GFX_INSTR_FRAME_TEX_CREATE);
   d3d12_init_texture(d3d12->device, front);
}

static void d3d12_chain_init_history(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c, unsigned width, unsigned height)
{
   size_t i;
   /* TODO/FIXME: should we init history to max_width/max_height instead ?
    * to prevent out of memory errors happening several frames later
    * and to reduce memory fragmentation */
   for (i = 0; i < (unsigned)d3d12_chain_history(c) + 1; i++)
   {
      DXGI_FORMAT format = c->history[0].desc.Format;
      UINT mapping       = c->history[0].srv_mapping;
      d3d12_release_texture(d3d12, &c->history[i]);
      memset(&c->history[i], 0, sizeof(c->history[i]));
      c->history[i].desc.Width         = width;
      c->history[i].desc.Height        = height;
      c->history[i].desc.Format        = format;
      c->history[i].desc.MipLevels     = 1;
      c->history[i].srv_mapping        = mapping;
      c->history[i].srv_heap           = &d3d12->desc.srv_heap;
      c->history[i].media_storage_only = true;
      d3d12_init_texture(d3d12->device, &c->history[i]);
      /* TODO/FIXME: clear texture ?  */
   }
   d3d12->flags              &= ~D3D12_ST_FLAG_INIT_HISTORY;
}

/* Whether pass @k of @c samples @rt through @sem: as Source, as
 * PassOutputN, or as whatever else names it */
static bool d3d12_semantics_read(const pass_semantics_t *sem,
      const d3d12_texture_t *rt)
{
   const texture_sem_t *t = sem->textures;
   if (!t)
      return false;
   for (; t->stage_mask; t++)
      if (t->texture_data == (const void*)rt)
         return true;
   return false;
}

/* Which render target each offscreen pass of @c draws into
 * (d3d12_chain_init_render_targets()).
 *
 * A pass's output is read by the passes after it up to the last one
 * that samples it (as Source, or as PassOutputN); after that its
 * texture holds nothing anyone reads again this frame. A later pass of
 * the same size, format and mip levels draws into that texture instead
 * of making one of its own, the way a long chain ping-pongs between a
 * few targets: it borrows the owner's d3d12_texture_t (rt_owner),
 * handle, views and size, while its own render target view slot waits
 * in rt_view_own. Every pass's barriers take a target from
 * PIXEL_SHADER_RESOURCE to RENDER_TARGET and back, so a borrowed one
 * is where its owner left it.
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
} d3d12_share_plan_t;

/* Who reads each offscreen pass's output, before any target is made */
static void d3d12_chain_plan_reads(const d3d12_filter_chain_t *c,
      d3d12_share_plan_t *plan)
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
      plan->pinned[i] = d3d12_chain_feedback(c, i);
   }
   for (k = 0; k < passes; k++)
   {
      for (i = 0; i < plan->num_offscreen; i++)
      {
         if (     !d3d12_semantics_read(&c->pass[k].semantics,
                     &c->pass[i].rt)
               && !d3d12_semantics_read(&c->pass[k].viewer_semantics,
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
static bool d3d12_chain_borrow_target(d3d12_filter_chain_t *c,
      unsigned i, d3d12_share_plan_t *plan)
{
   unsigned j;
   d3d12_pass_t *pass = &c->pass[i];
   if (i >= plan->num_offscreen)
      return false;
   plan->busy[i] = plan->last[i];
   if (plan->pinned[i])
      return false;
   for (j = 0; j < i; j++)
   {
      const d3d12_pass_t *owner = &c->pass[j];
      if (     !owner->rt_owner
            && !plan->pinned[j]
            && owner->rt.handle
            && plan->busy[j]          <  i
            && owner->rt.desc.Width     == pass->rt.desc.Width
            && owner->rt.desc.Height    == pass->rt.desc.Height
            && owner->rt.desc.Format    == pass->rt.desc.Format
            && owner->rt.desc.MipLevels == pass->rt.desc.MipLevels)
      {
         D3D12_CPU_DESCRIPTOR_HANDLE own = pass->rt.rt_view;
         plan->busy[j]     = plan->last[i];
         pass->rt          = owner->rt;
         pass->rt_view_own = own;
         pass->rt_owner    = j + 1;
         c->rt_shared      = true;
         return true;
      }
   }
   return false;
}

/* @c's render targets for a frame of width x height drawn over @vp, the
 * last pass's drawn there when it can be, and settled as the pass loop
 * expects them: shader resources, a feedback's cleared */
static void d3d12_chain_init_render_targets(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c, unsigned width, unsigned height,
      const struct video_viewport *vp)
{
   size_t i;
   unsigned k;
   bool media_target = false;
   static const float clear_color[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   unsigned orig_width  = width;  /* frame size before any pass rescales it */
   unsigned orig_height = height;
   /* The viewport as the last pass sees it, before its MVP turns it */
   unsigned turned_w    = (c->rot & 1u) ? VIDEO_SCALE_H(vp->dims) : VIDEO_SCALE_W(vp->dims);
   unsigned turned_h    = (c->rot & 1u) ? VIDEO_SCALE_W(vp->dims) : VIDEO_SCALE_H(vp->dims);
   d3d12_share_plan_t share_plan;
   c->mvp_last_pass     = d3d12->unit_mvp;
   c->rt_rot            = c->rot;

#ifdef HAVE_DXGI_HDR
   media_target = c == d3d12->media_shader_chain
      && (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE);
#endif
   if (!c->shader_preset)
      return;

   /* Each pass sized and made on its own first; which share is worked
    * out once all are, below. */
   for (i = 0; i < c->shader_preset->passes; i++)
      if (c->pass[i].rt_owner)
         d3d12_pass_release_rt(d3d12, &c->pass[i]);
   c->rt_shared = false;
   d3d12_chain_plan_reads(c, &share_plan);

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
            width = VIDEO_SCALE_W(vp->dims);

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
            height = VIDEO_SCALE_H(vp->dims);
      }
      else if (i == (c->shader_preset->passes - 1))
      {
         width  = turned_w;
         height = turned_h;
      }

      RARCH_DBG("[D3D12] Updating framebuffer size %ux%u.\n", width, height);

      {
         bool has_rt = (i != (c->shader_preset->passes - 1))
            || d3d12_chain_feedback(c, i)
            || media_target
            || width  != turned_w
            || height != turned_h;

         if (!has_rt)
         {
            c->pass[i].viewport.TopLeftX    = VIDEO_POS_X(vp->pos);
            c->pass[i].viewport.TopLeftY    = VIDEO_POS_Y(vp->pos);
            c->pass[i].viewport.Width       = VIDEO_SCALE_W(vp->dims);
            c->pass[i].viewport.Height      = VIDEO_SCALE_H(vp->dims);
            c->pass[i].viewport.MinDepth    = 0.0f;
            c->pass[i].viewport.MaxDepth    = 1.0f;
            c->pass[i].scissorRect.left     = VIDEO_POS_X(vp->pos);
            c->pass[i].scissorRect.top      = VIDEO_POS_Y(vp->pos);
            c->pass[i].scissorRect.right    = VIDEO_POS_X(vp->pos)
               + VIDEO_SCALE_W(vp->dims);
            c->pass[i].scissorRect.bottom   = VIDEO_POS_Y(vp->pos)
               + VIDEO_SCALE_H(vp->dims);
         }
         else
         {
            c->pass[i].viewport.TopLeftX    = 0.0f;
            c->pass[i].viewport.TopLeftY    = 0.0f;
            c->pass[i].viewport.Width       = width;
            c->pass[i].viewport.Height      = height;
            c->pass[i].viewport.MinDepth    = 0.0f;
            c->pass[i].viewport.MaxDepth    = 1.0f;
            c->pass[i].scissorRect.left     = 0;
            c->pass[i].scissorRect.top      = 0;
            c->pass[i].scissorRect.right    = width;
            c->pass[i].scissorRect.bottom   = height;
         }

         if (has_rt)
         {
            c->pass[i].rt.desc.Width      = width;
            c->pass[i].rt.desc.Height     = height;
            c->pass[i].rt.desc.Flags      = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            c->pass[i].rt.srv_heap        = &d3d12->desc.srv_heap;
            c->pass[i].rt.box_mips        = true;
            c->pass[i].rt.desc.Format = glslang_format_to_dxgi(c->pass[i].semantics.format);
            d3d12_release_texture(d3d12, &c->pass[i].rt);
            c->pass[i].rt.desc.MipLevels =
               i + 1 < c->shader_preset->passes
                  && c->shader_preset->pass[i + 1].mipmap
                  && !dxgi_format_is_integer(c->pass[i].rt.desc.Format)
               ? UINT16_MAX : 1;
            if (!d3d12_chain_borrow_target(c, (unsigned)i, &share_plan))
               d3d12_init_texture(d3d12->device, &c->pass[i].rt);

            if (d3d12_chain_feedback(c, i))
            {
               d3d12_release_texture(d3d12, &c->pass[i].feedback);
               c->pass[i].feedback.desc     = c->pass[i].rt.desc;
               c->pass[i].feedback.srv_heap = &d3d12->desc.srv_heap;
               c->pass[i].feedback.box_mips = true;
               d3d12_init_texture(d3d12->device, &c->pass[i].feedback);
            }
         }
         else
         {
            if (c->pass[i].rt.handle)
            {
               D3D12_CPU_DESCRIPTOR_HANDLE rt_view = c->pass[i].rt.rt_view;
               d3d12_release_texture(d3d12, &c->pass[i].rt);
               memset(&c->pass[i].rt, 0, sizeof(c->pass[i].rt));
               c->pass[i].rt.rt_view = rt_view;
            }
            c->mvp_last_pass = (c == &d3d12->filter)
               ? d3d12->mvp : *video_views_turn_mvp(&d3d12->unit_mvp, c->rot);

            c->pass[i].rt.size_data.x = width;
            c->pass[i].rt.size_data.y = height;
            c->pass[i].rt.size_data.z = 1.0f / width;
            c->pass[i].rt.size_data.w = 1.0f / height;
         }
      }
   }

   /* d3d12_init_texture creates render-target resources in
    * D3D12_RESOURCE_STATE_RENDER_TARGET.  The shader pass loop
    * expects them in PIXEL_SHADER_RESOURCE (their "resting"
    * state) and will transition to RT before each use.
    * Transition them now so the first frame is consistent.  A
    * borrowed one is its owner's, transitioned with it. */
   for (k = 0; k < c->shader_preset->passes; k++)
   {
      if (c->pass[k].rt.handle && !c->pass[k].rt_owner)
      {
         if (d3d12_chain_feedback(c, k))
         {
            cmd->lpVtbl->ClearRenderTargetView(cmd,
                  c->pass[k].rt.rt_view, clear_color, 0, NULL);
         }
         D3D12_RESOURCE_TRANSITION(
               cmd,
               c->pass[k].rt.handle,
               D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
         if (d3d12_chain_feedback(c, k))
            d3d12_generate_mipmaps(cmd, &c->pass[k].rt, d3d12);
      }
      if (c->pass[k].feedback.handle)
      {
         cmd->lpVtbl->ClearRenderTargetView(cmd,
               c->pass[k].feedback.rt_view, clear_color, 0, NULL);
         D3D12_RESOURCE_TRANSITION(
               cmd,
               c->pass[k].feedback.handle,
               D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
         d3d12_generate_mipmaps(cmd, &c->pass[k].feedback, d3d12);
      }
   }
}

static void dx12_inject_black_frame(d3d12_video_t* d3d12);

/* Records a copy of the backbuffer (in PRESENT) into the retained
 * texture, creating that texture to the swapchain's size and format
 * when it does not match. Left in COPY_SOURCE for present_last(). The
 * desc comes from the swapchain, not ID3D12Resource::GetDesc, which the
 * C vtable declares struct-by-value and mingw cannot call as declared. */
/* Releases the retired rings the GPU has finished with. Called every
 * frame; a no-op when nothing is retired. */
static void d3d12_record_reclaim(d3d12_video_t *d3d12)
{
   UINT64 done;
   unsigned n = 0, g;
   if (!d3d12->record.retired_count)
      return;
   done = d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence);
   for (g = 0; g < d3d12->record.retired_count; g++)
   {
      if (d3d12->record.retired[g].fence <= done)
      {
         unsigned i;
         for (i = 0; i < RECORD_RING_SLOTS; i++)
            Release(d3d12->record.retired[g].readback[i]);
      }
      else
         d3d12->record.retired[n++] = d3d12->record.retired[g];
   }
   d3d12->record.retired_count = n;
}

#ifdef D3D12_RECORD_LEND
/* Held by the ring's slot and by whoever has the frame in it, which may
 * be the encoder's thread when the driver is long gone: a lent buffer
 * has a reference to itself, and it to the device. */
struct d3d12_record_loan
{
   retro_atomic_int_t holds;
   D3D12Resource readback;
};

static void d3d12_record_loan_drop(struct d3d12_record_loan *loan)
{
   if (retro_atomic_fetch_sub_int(&loan->holds, 1) == 1)
      free(loan);
}

static void d3d12_record_loan_done(void *owner, unsigned slot)
{
   D3D12_RANGE none;
   struct d3d12_record_loan *loan = (struct d3d12_record_loan*)owner;
   D3D12Resource readback         = loan->readback;
   (void)slot;
   none.Begin = 0;
   none.End   = 0;
   readback->lpVtbl->Unmap(readback, 0, &none);
   /* The slot's next frame may be written once it is seen free */
   d3d12_record_loan_drop(loan);
   Release(readback);
}
#endif

/* Takes the ring out of use. Its buffers are not released here: the
 * copies into them were recorded into command lists the queue may not
 * have executed yet, and D3D12 requires a resource to outlive every
 * list that names it. They go onto the retired table behind the
 * highest fence a capture into this ring was signalled with, and
 * d3d12_record_reclaim() releases them once the GPU has passed it. A
 * ring no capture was ever signalled into has nothing in flight and is
 * released at once. */
static void d3d12_record_free(d3d12_video_t *d3d12)
{
   unsigned i;
   UINT64 last = 0;
   bool any    = false;

   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
      if (d3d12->record.readback[i])
         any = true;
      if (d3d12->record.fence[i] > last)
         last = d3d12->record.fence[i];
   }

   if (any && last)
   {
      if (d3d12->record.retired_count == D3D12_RECORD_RETIRED)
      {
         /* Table full: wait for the oldest generation, bounded as the
          * queue drain is, then release it to make room. */
         d3d12_fence_wait(d3d12, d3d12->record.retired[0].fence);
         for (i = 0; i < RECORD_RING_SLOTS; i++)
            Release(d3d12->record.retired[0].readback[i]);
         memmove(&d3d12->record.retired[0], &d3d12->record.retired[1],
               (D3D12_RECORD_RETIRED - 1) * sizeof(d3d12->record.retired[0]));
         d3d12->record.retired_count--;
      }
      for (i = 0; i < RECORD_RING_SLOTS; i++)
         d3d12->record.retired[d3d12->record.retired_count].readback[i]
            = d3d12->record.readback[i];
      d3d12->record.retired[d3d12->record.retired_count].fence = last;
      d3d12->record.retired_count++;
   }
   else
   {
      for (i = 0; i < RECORD_RING_SLOTS; i++)
         Release(d3d12->record.readback[i]);
   }

   for (i = 0; i < RECORD_RING_SLOTS; i++)
   {
#ifdef D3D12_RECORD_LEND
      if (d3d12->record.loan[i])
         d3d12_record_loan_drop(d3d12->record.loan[i]);
      d3d12->record.loan[i]     = NULL;
#endif
      d3d12->record.readback[i] = NULL;
      d3d12->record.fence[i]    = 0;
   }
   record_ring_reset(&d3d12->record.ring);
   d3d12->record.dims    = 0;
   d3d12->record.enable  = false;
   d3d12->record.pending = false;
}

/* Final teardown, after d3d12_queue_drain() has waited (bounded) for
 * the queue: nothing is in flight any more, so the ring and every
 * retired generation are released outright. */
static void d3d12_record_teardown(d3d12_video_t *d3d12)
{
   unsigned g, i;
   d3d12_record_free(d3d12);
   for (g = 0; g < d3d12->record.retired_count; g++)
      for (i = 0; i < RECORD_RING_SLOTS; i++)
         Release(d3d12->record.retired[g].readback[i]);
   d3d12->record.retired_count = 0;
}

/* A buffer for a copy of the back buffer */
static bool d3d12_record_buffer(d3d12_video_t *d3d12, D3D12Resource *buffer)
{
   D3D12_HEAP_PROPERTIES heap_props;
   D3D12_RESOURCE_DESC   buf_desc;

   heap_props.Type                 = D3D12_HEAP_TYPE_READBACK;
   heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
   heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
   heap_props.CreationNodeMask     = 1;
   heap_props.VisibleNodeMask      = 1;
   buf_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   buf_desc.Alignment          = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
   /* An encoder may read a little past the last row */
   buf_desc.Width              = d3d12->record.total_bytes + 64;
   buf_desc.Height             = 1;
   buf_desc.DepthOrArraySize   = 1;
   buf_desc.MipLevels          = 1;
   buf_desc.Format             = DXGI_FORMAT_UNKNOWN;
   buf_desc.SampleDesc.Count   = 1;
   buf_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   buf_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;
   buf_desc.SampleDesc.Quality = 0;
   if (SUCCEEDED(d3d12->device->lpVtbl->CreateCommittedResource(d3d12->device,
               &heap_props, D3D12_HEAP_FLAG_NONE,
               &buf_desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
               uuidof(ID3D12Resource), (void**)buffer)))
      return true;
   RARCH_ERR("[D3D12] Recording readback buffer failed.\n");
   *buffer = NULL;
   return false;
}

static void d3d12_record_copy(d3d12_video_t *d3d12,
      D3D12GraphicsCommandList cmd, D3D12Resource back_buffer,
      D3D12Resource buffer)
{
   D3D12_TEXTURE_COPY_LOCATION src_loc;
   D3D12_TEXTURE_COPY_LOCATION dst_loc;
   D3D12_BOX src_box;
   src_loc.pResource        = back_buffer;
   src_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   src_loc.SubresourceIndex = 0;
   dst_loc.pResource        = buffer;
   dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst_loc.PlacedFootprint  = d3d12->record.footprint;
   src_box.left   = 0;
   src_box.top    = 0;
   src_box.front  = 0;
   src_box.right  = VIDEO_SCALE_W(d3d12->record.dims);
   src_box.bottom = VIDEO_SCALE_H(d3d12->record.dims);
   src_box.back   = 1;
   cmd->lpVtbl->CopyTextureRegion(cmd, &dst_loc, 0, 0, 0, &src_loc, &src_box);
}

/* Records a copy of this frame's back buffer into the frame's own command
 * list, with the back buffer already transitioned to PRESENT: into the
 * ring with @ring, and for the screenshot that waits for one. Starts over
 * when the swapchain changes size or format. d3d12_record_signal() follows
 * once the list is executed. */
static bool d3d12_record_capture(d3d12_video_t *d3d12,
      D3D12GraphicsCommandList cmd, bool ring)
{
   DXGI_SWAP_CHAIN_DESC1 sc;
   D3D12Resource back_buffer = d3d12->chain.renderTargets[d3d12->chain.frame_index];
   unsigned i, dims;
   unsigned busy = 0;
   unsigned made = 0;
   int slot      = -1;
   bool shot     = d3d12->record.shot && !d3d12->record.shot_readback;

   d3d12->record.shot = false;
   if (!back_buffer)
      return false;
   if (FAILED(d3d12->chain.handle->lpVtbl->GetDesc1(d3d12->chain.handle, &sc)))
      return false;
   dims = VIDEO_SCALE_PACK(sc.Width, sc.Height);

   if (     !d3d12->record.enable
         || d3d12->record.dims   != dims
         || d3d12->record.format != sc.Format)
   {
      D3D12_RESOURCE_DESC   tex_desc;
      UINT   num_rows        = 0;
      UINT64 row_size_bytes  = 0;

      d3d12_record_free(d3d12);

      tex_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      tex_desc.Width              = sc.Width;
      tex_desc.Height             = sc.Height;
      tex_desc.DepthOrArraySize   = 1;
      tex_desc.MipLevels          = 1;
      tex_desc.Format             = sc.Format;
      tex_desc.SampleDesc.Count   = 1;
      tex_desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
      tex_desc.Flags              = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      tex_desc.Alignment          = 0;
      tex_desc.SampleDesc.Quality = 0;
      d3d12->device->lpVtbl->GetCopyableFootprints(d3d12->device,
            &tex_desc, 0, 1, 0, &d3d12->record.footprint, &num_rows,
            &row_size_bytes, &d3d12->record.total_bytes);

      d3d12->record.dims   = dims;
      d3d12->record.format = sc.Format;
   }

   if (ring)
   {
      /* The buffers are made as a recording comes to need them */
      for (i = 0; i < RECORD_RING_SLOTS; i++)
      {
#ifdef D3D12_RECORD_LEND
         if (     d3d12->record.loan[i]
               && retro_atomic_load_acquire_int(
                     &d3d12->record.loan[i]->holds) != 1)
            busy |= 1u << i;
#endif
         if (d3d12->record.readback[i])
            made |= 1u << i;
      }
      if (     (slot = record_ring_slot(&d3d12->record.ring, busy, made)) >= 0
            && !d3d12->record.readback[slot])
      {
         if (!d3d12_record_buffer(d3d12, &d3d12->record.readback[slot]))
            slot = -1;
#ifdef D3D12_RECORD_LEND
         /* Without one it is read the other way */
         else if ((d3d12->record.loan[slot] = (struct d3d12_record_loan*)
                  malloc(sizeof(struct d3d12_record_loan))))
         {
            retro_atomic_int_init(&d3d12->record.loan[slot]->holds, 1);
            d3d12->record.loan[slot]->readback = d3d12->record.readback[slot];
         }
#endif
      }
      if (slot >= 0)
         d3d12->record.enable = true;
   }
   if (shot)
      shot = d3d12_record_buffer(d3d12, &d3d12->record.shot_readback);
   if (slot < 0 && !shot)
      return false;

   D3D12_RESOURCE_TRANSITION(cmd, back_buffer,
         D3D12_RESOURCE_STATE_PRESENT,
         D3D12_RESOURCE_STATE_COPY_SOURCE);
   if (slot >= 0)
      d3d12_record_copy(d3d12, cmd, back_buffer,
            d3d12->record.readback[slot]);
   if (shot)
      d3d12_record_copy(d3d12, cmd, back_buffer,
            d3d12->record.shot_readback);
   D3D12_RESOURCE_TRANSITION(cmd, back_buffer,
         D3D12_RESOURCE_STATE_COPY_SOURCE,
         D3D12_RESOURCE_STATE_PRESENT);
   d3d12->record.slot    = slot;
   d3d12->record.pending = true;
   return slot >= 0 || !ring;
}

/* After the list carrying the capture is executed: a signal behind it
 * marks the copy readable once the queue reaches it. */
static void d3d12_record_signal(d3d12_video_t *d3d12)
{
   UINT64 fence;
   if (!d3d12->record.pending)
      return;
   d3d12->record.pending = false;
   fence                 = ++d3d12->queue.fenceValue;
   d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
         d3d12->queue.fence, fence);
   if (d3d12->record.shot_readback)
      d3d12->record.shot_fence = fence;
   if (d3d12->record.slot >= 0)
   {
      d3d12->record.fence[d3d12->record.slot] = fence;
      record_ring_shown(&d3d12->record.ring, d3d12->record.slot);
   }
}

static void d3d12_retain_backbuffer(d3d12_video_t *d3d12,
      D3D12GraphicsCommandList cmd)
{
   DXGI_SWAP_CHAIN_DESC1 sc;
   D3D12Resource backbuffer = d3d12->chain.renderTargets[d3d12->chain.frame_index];

   if (!backbuffer)
      return;
   if (FAILED(d3d12->chain.handle->lpVtbl->GetDesc1(d3d12->chain.handle, &sc)))
      return;

   if (     !d3d12->chain.retained
         || d3d12->chain.retained_dims != VIDEO_SCALE_PACK(sc.Width,
               sc.Height))
   {
      D3D12_HEAP_PROPERTIES heap_props;
      D3D12_RESOURCE_DESC   desc;

      Release(d3d12->chain.retained);
      d3d12->chain.retained = NULL;

      heap_props.Type                 = D3D12_HEAP_TYPE_DEFAULT;
      heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
      heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
      heap_props.CreationNodeMask     = 1;
      heap_props.VisibleNodeMask      = 1;

      desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      desc.Alignment          = 0;
      desc.Width              = sc.Width;
      desc.Height             = sc.Height;
      desc.DepthOrArraySize   = 1;
      desc.MipLevels          = 1;
      desc.Format             = sc.Format;
      desc.SampleDesc.Count   = 1;
      desc.SampleDesc.Quality = 0;
      desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
      desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

      /* Created in COPY_DEST: the transition below expects it there. */
      if (FAILED(d3d12->device->lpVtbl->CreateCommittedResource(
                  d3d12->device, &heap_props, D3D12_HEAP_FLAG_NONE, &desc,
                  D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                  uuidof(ID3D12Resource), (void**)&d3d12->chain.retained)))
      {
         d3d12->chain.retained = NULL;
         return;
      }
      d3d12->chain.retained_dims   = VIDEO_SCALE_PACK(sc.Width,
            sc.Height);
   }
   else
      D3D12_RESOURCE_TRANSITION(cmd, d3d12->chain.retained,
            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);

   D3D12_RESOURCE_TRANSITION(cmd, backbuffer,
         D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
   cmd->lpVtbl->CopyResource(cmd, d3d12->chain.retained, backbuffer);
   D3D12_RESOURCE_TRANSITION(cmd, backbuffer,
         D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
   D3D12_RESOURCE_TRANSITION(cmd, d3d12->chain.retained,
         D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
}

/* One swap of the retained image: the same list dx12_inject_black_frame()
 * records, with a copy where the clear is. */
static bool d3d12_present_retained_once(d3d12_video_t *d3d12)
{
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   D3D12Resource backbuffer;

   d3d12_latency_wait(d3d12, true);

   d3d12_cmd_begin(d3d12, d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);

   d3d12->chain.frame_index = DXGIGetCurrentBackBufferIndex(d3d12->chain.handle);
   backbuffer = d3d12->chain.renderTargets[d3d12->chain.frame_index];
   if (!backbuffer)
   {
      cmd->lpVtbl->Close(cmd);
      DXGI_LATENCY_UNUSED(d3d12->chain.latency_owed);
      return false;
   }

   D3D12_RESOURCE_TRANSITION(cmd, backbuffer,
         D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
   cmd->lpVtbl->CopyResource(cmd, backbuffer, d3d12->chain.retained);
   D3D12_RESOURCE_TRANSITION(cmd, backbuffer,
         D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);

   d3d12_cmd_execute(d3d12);
   d3d12_present(d3d12, d3d12->chain.swap_interval, 0);
   return true;
}

/* Replays the group the retaining frame made: its light presents, then
 * its dark ones, so BFI keeps its strobe pattern through a repeat. */
static unsigned d3d12_present_last(void *data)
{
   unsigned i;
   unsigned done        = 0;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   DXGI_SWAP_CHAIN_DESC1 sc;

   if (!d3d12 || !d3d12->chain.retained || !d3d12->chain.handle)
      return 0;
   if (FAILED(d3d12->chain.handle->lpVtbl->GetDesc1(d3d12->chain.handle, &sc)))
      return 0;
   if (d3d12->chain.retained_dims != VIDEO_SCALE_PACK(sc.Width, sc.Height))
      return 0;

   for (i = 0; i < d3d12->chain.retained_light; i++)
   {
      if (!d3d12_present_retained_once(d3d12))
         return done;
      done++;
   }
   for (i = 0; i < d3d12->chain.retained_dark; i++)
   {
      d3d12_latency_wait(d3d12, true);
      dx12_inject_black_frame(d3d12);
      done++;
   }
   return done;
}

/* The display timestamp of the most recent present, from DXGI's frame
 * statistics, on the QPC clock cpu_features_get_time_usec() keeps on
 * Windows. 0 when the swapchain cannot say. */
/* The vblank the most recent present went out on, for display pacing.
 * The swapchain's statistics say so only while they describe that
 * present: a present made with sync interval 0, tearing allowed, is on
 * no vblank, and leaves them at the last one that was - a time the
 * presenter would step forward by a rounded period, drifting off the
 * display's grid the longer it stays. Then, and whenever the statistics
 * cannot be had, the compositor's own last vblank, as the Vulkan
 * driver reads it on Windows. */
static unsigned d3d12_driver_pacing_set(void *data, unsigned mode)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12)
      return VIDEO_DRIVER_PACING_REASON_DRIVER;
   return d3d_driver_pacing_set(&d3d12->driver_pacing, d3d12->device, mode);
}

static bool d3d12_driver_pacing_wait(void *data, uint64_t frame_id,
      uint64_t next_id, unsigned max_wait_us)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12)
      return false;
   (void)next_id;
   return d3d_driver_pacing_wait(&d3d12->driver_pacing, d3d12->device,
         frame_id, max_wait_us);
}

static void d3d12_driver_pacing_mark(void *data, uint64_t frame_id,
      unsigned marker)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12)
      return;
   d3d_driver_pacing_mark(&d3d12->driver_pacing, d3d12->device,
         frame_id, marker);
}

static bool d3d12_present_immediate(void *data)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   /* as d3d12_gfx_frame() chooses DXGI_PRESENT_ALLOW_TEARING */
   if (!d3d12 || (d3d12->flags & D3D12_ST_FLAG_VSYNC))
      return false;
#if !defined(__WINRT__) && !defined(_XBOX)
   /* ...and it tears only past the compositor: of the output the
    * window is on now */
#ifdef HAVE_D3DKMT
   if (d3d12->flips_generation != win32_d3dkmt_generation())
   {
      d3d12->flips_generation = win32_d3dkmt_generation();
      d3d12->flags           &= ~D3D12_ST_FLAG_FLIPS_ASKED;
   }
#endif
   if (!(d3d12->flags & D3D12_ST_FLAG_FLIPS_ASKED))
   {
      d3d12->flags |=  D3D12_ST_FLAG_FLIPS_ASKED;
      if (dxgi_chain_flips_fullscreen(d3d12->chain.handle))
         d3d12->flags |=  D3D12_ST_FLAG_FLIPS_FULLSCREEN;
      else
         d3d12->flags &= ~D3D12_ST_FLAG_FLIPS_FULLSCREEN;
   }
   return (d3d12->flags & D3D12_ST_FLAG_FLIPS_FULLSCREEN) != 0;
#else
   return true;
#endif
}

static retro_time_t d3d12_get_last_present_time(void *data)
{
   DXGI_FRAME_STATISTICS stats;
   UINT last_present    = 0;
   static LARGE_INTEGER freq;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;

   if (!d3d12 || !d3d12->chain.handle)
      return 0;
   if (     SUCCEEDED(d3d12->chain.handle->lpVtbl->GetFrameStatistics(
               d3d12->chain.handle, &stats))
         && SUCCEEDED(d3d12->chain.handle->lpVtbl->GetLastPresentCount(
               d3d12->chain.handle, &last_present))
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

static void dx12_inject_black_frame(d3d12_video_t* d3d12)
{
   D3D12GraphicsCommandList cmd   = d3d12->queue.cmd;

   d3d12_cmd_begin(d3d12, d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);

   d3d12->chain.frame_index = DXGIGetCurrentBackBufferIndex(
         d3d12->chain.handle);

   D3D12_RESOURCE_TRANSITION(
         cmd,
         d3d12->chain.renderTargets[d3d12->chain.frame_index],
         D3D12_RESOURCE_STATE_PRESENT,
         D3D12_RESOURCE_STATE_RENDER_TARGET);

   cmd->lpVtbl->OMSetRenderTargets(
         cmd, 1, &d3d12->chain.desc_handles[d3d12->chain.frame_index],
         FALSE, NULL);
   cmd->lpVtbl->ClearRenderTargetView(
         cmd,
         d3d12->chain.desc_handles[d3d12->chain.frame_index],
         d3d12->chain.clearcolor,
         0, NULL);

   D3D12_RESOURCE_TRANSITION(
         cmd,
         d3d12->chain.renderTargets[d3d12->chain.frame_index],
         D3D12_RESOURCE_STATE_RENDER_TARGET,
         D3D12_RESOURCE_STATE_PRESENT);

   d3d12_cmd_execute(d3d12);
   d3d12_present(d3d12, d3d12->chain.swap_interval, 0);

}

static INLINE void d3d12_wait_for_vblank(d3d12_video_t* d3d12)
{
   IDXGIOutput *pOutput = NULL;
   if (SUCCEEDED(DXGIGetContainingOutput(d3d12->chain.handle, &pOutput))
         && pOutput)
   {
      DXGIWaitForVBlank(pOutput);
      Release(pOutput);
   }
}

static unsigned d3d12_frame_bpp(DXGI_FORMAT format)
{
   if (format == DXGI_FORMAT_R16G16B16A16_FLOAT)
      return 8;
   return format == DXGI_FORMAT_B5G6R5_UNORM ? 2 : 4;
}

/* Where a pushed frame lies in the lent framebuffers.
 *
 * True, with the buffer in *slot and the box to copy, when @frame at
 * @pitch with the size @width x @height is inside one of d3d12->sw_fb's
 * mappings, on its row pitch and whole: the whole loan pushed back, or
 * a window into it. The same test the Vulkan driver and the threaded
 * wrapper make. */
static bool d3d12_sw_fb_window(d3d12_video_t *d3d12,
      const void *frame, unsigned width, unsigned height,
      unsigned pitch, unsigned *slot, D3D12_BOX *box)
{
   uintptr_t base = 0, p;
   size_t off, row, bytes;
   unsigned bpp, x, y, i;
   unsigned row_pitch;

   p         = (uintptr_t)frame;
   bytes     = (size_t)(d3d12->sw_fb.total_bytes - d3d12->sw_fb.layout.Offset);
   row_pitch = d3d12->sw_fb.layout.Footprint.RowPitch;
   for (i = 0; i < D3D12_SW_FB_SLOTS; i++)
   {
      if (!d3d12->sw_fb.mapped[i])
         continue;
      base = (uintptr_t)d3d12->sw_fb.mapped[i] + d3d12->sw_fb.layout.Offset;
      if (p >= base && p - base < bytes)
         break;
   }
   if (i == D3D12_SW_FB_SLOTS || pitch != row_pitch)
      return false;
   *slot     = i;
   bpp       = d3d12_frame_bpp(d3d12->sw_fb.format);
   off       = (size_t)(p - base);
   row       = off % row_pitch;
   if (row % bpp)
      return false;
   y         = (unsigned)(off / row_pitch);
   x         = (unsigned)(row / bpp);
   if (     x + width  > d3d12->sw_fb.layout.Footprint.Width
         || y + height > d3d12->sw_fb.layout.Footprint.Height)
      return false;
   box->left   = x;
   box->top    = y;
   box->front  = 0;
   box->right  = x + width;
   box->bottom = y + height;
   box->back   = 1;
   return true;
}

/* The threaded wrapper's frame buffers. Each a buffer of its own in
 * the heap the lent framebuffers use, mapped for good; a frame pushed
 * from one is copied out on the GPU (d3d12_frame_mem_window). Rows
 * are read in place at a multiple of the copy pitch alignment, which
 * the wrapper pads a frame it copies in to. */
static void *d3d12_upload_mem_alloc(void *data, size_t size, uintptr_t *id,
      bool *cached, unsigned *pitch_align)
{
   unsigned i;
   D3D12_HEAP_PROPERTIES heap_props;
   D3D12_RESOURCE_DESC   buf_desc;
   D3D12_RANGE           read_range;
   d3d12_video_t        *d3d12 = (d3d12_video_t*)data;

   if (!d3d12 || !d3d12->device || !size)
      return NULL;
   for (i = 0; i < D3D12_FRAME_MEM_MAX; i++)
      if (!d3d12->frame_mem[i].buffer)
         break;
   if (i == D3D12_FRAME_MEM_MAX)
      return NULL;

   heap_props.Type                 = D3D12_HEAP_TYPE_CUSTOM;
   heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
   heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
   heap_props.CreationNodeMask     = 1;
   heap_props.VisibleNodeMask      = 1;
   buf_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   buf_desc.Alignment          = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
   buf_desc.Width              = size;
   buf_desc.Height             = 1;
   buf_desc.DepthOrArraySize   = 1;
   buf_desc.MipLevels          = 1;
   buf_desc.Format             = DXGI_FORMAT_UNKNOWN;
   buf_desc.SampleDesc.Count   = 1;
   buf_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   buf_desc.SampleDesc.Quality = 0;
   buf_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;
   read_range.Begin                = 0;
   read_range.End                  = (SIZE_T)size;
   if (     FAILED(d3d12->device->lpVtbl->CreateCommittedResource(
               d3d12->device, &heap_props, D3D12_HEAP_FLAG_NONE,
               &buf_desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
               uuidof(ID3D12Resource), (void**)&d3d12->frame_mem[i].buffer))
         || !d3d12->frame_mem[i].buffer)
   {
      d3d12->frame_mem[i].buffer = NULL;
      return NULL;
   }
   if (     FAILED(d3d12->frame_mem[i].buffer->lpVtbl->Map(
               d3d12->frame_mem[i].buffer, 0, &read_range,
               &d3d12->frame_mem[i].mapped))
         || !d3d12->frame_mem[i].mapped)
   {
      Release(d3d12->frame_mem[i].buffer);
      d3d12->frame_mem[i].buffer = NULL;
      d3d12->frame_mem[i].mapped = NULL;
      return NULL;
   }
   d3d12->frame_mem[i].size  = size;
   d3d12->frame_mem[i].fence = 0;
   *id                       = (uintptr_t)i + 1;
   *cached                   = true;
   *pitch_align              = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
   return d3d12->frame_mem[i].mapped;
}

static void *d3d12_frame_mem_alloc(void *data, size_t size, uintptr_t *id,
      bool *cached, unsigned *pitch_align)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12 || !d3d12->device || !size)
      return NULL;
   /* The CPU converts such frames: ordinary memory reads faster */
   if (d3d12_frame_format(d3d12, d3d12->format) != d3d12->format)
      return NULL;
   return d3d12_upload_mem_alloc(data, size, id, cached, pitch_align);
}

static void *d3d12_menu_mem_alloc(void *data, size_t size, uintptr_t *id)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   bool cached;
   unsigned pitch_align;
   void *mapped = d3d12_upload_mem_alloc(data, size, id, &cached, &pitch_align);
   if (mapped)
      d3d12->frame_mem[*id - 1].menu = true;
   return mapped;
}

/* Never waits: the frame that last copied out of @id has signalled */
static bool d3d12_frame_mem_ready(void *data, uintptr_t id)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12 || !id || id > D3D12_FRAME_MEM_MAX || !d3d12->queue.fence)
      return true;
   return !d3d12->frame_mem[id - 1].pending
      && d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence)
         >= d3d12->frame_mem[id - 1].fence;
}

/* Behind the fence of the frame that last copied out of it */
static void d3d12_frame_mem_free(void *data, uintptr_t id)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12 || !id || id > D3D12_FRAME_MEM_MAX
         || !d3d12->frame_mem[id - 1].buffer)
      return;
   if (d3d12->menu.upload == id)
   {
      d3d12->menu.upload = 0;
      d3d12->menu.texture.dirty = false;
   }
   if (     d3d12->frame_mem[id - 1].menu
         && (!d3d12->frame_mem[id - 1].fence
            || (d3d12->queue.fence && d3d12->queue.fence->lpVtbl->GetCompletedValue(
                  d3d12->queue.fence) >= d3d12->frame_mem[id - 1].fence)))
      Release(d3d12->frame_mem[id - 1].buffer);
   else
      d3d12_retire(d3d12, NULL, (IUnknown*)d3d12->frame_mem[id - 1].buffer,
            d3d12->frame_mem[id - 1].fence);
   memset(&d3d12->frame_mem[id - 1], 0, sizeof(d3d12->frame_mem[0]));
}

/* Where a pushed frame lies in the wrapper's frame buffers: true, with
 * the buffer in *slot, its footprint and the box to copy, when @frame
 * at @pitch is inside one, on a texel and at a pitch the copy takes */
static bool d3d12_frame_mem_window(d3d12_video_t *d3d12,
      const void *frame, unsigned width, unsigned height,
      unsigned pitch, unsigned *slot,
      D3D12_PLACED_SUBRESOURCE_FOOTPRINT *layout, D3D12_BOX *box)
{
   unsigned i;
   uintptr_t p   = (uintptr_t)frame;
   unsigned bpp  = d3d12_frame_bpp(d3d12->format);
   UINT64 rows;
   size_t off;

   if (!p || !pitch || pitch % D3D12_TEXTURE_DATA_PITCH_ALIGNMENT)
      return false;
   for (i = 0; i < D3D12_FRAME_MEM_MAX; i++)
   {
      uintptr_t base = (uintptr_t)d3d12->frame_mem[i].mapped;
      if (base && p >= base && p - base < d3d12->frame_mem[i].size)
         break;
   }
   if (i == D3D12_FRAME_MEM_MAX)
      return false;
   off  = (size_t)(p - (uintptr_t)d3d12->frame_mem[i].mapped);
   rows = d3d12->frame_mem[i].size / pitch;
   if (rows > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
      rows = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
   if (     (off % pitch) % bpp
         || pitch / bpp > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
      return false;
   box->left   = (UINT)((off % pitch) / bpp);
   box->top    = (UINT)(off / pitch);
   box->front  = 0;
   box->right  = box->left + width;
   box->bottom = box->top  + height;
   box->back   = 1;
   if (box->right > pitch / bpp || box->bottom > rows)
      return false;
   layout->Offset             = 0;
   layout->Footprint.Format   = d3d12->format;
   layout->Footprint.Width    = pitch / bpp;
   layout->Footprint.Height   = (UINT)rows;
   layout->Footprint.Depth    = 1;
   layout->Footprint.RowPitch = pitch;
   *slot                      = i;
   return true;
}

static unsigned d3d12_chain_passthrough(const d3d12_video_t *video,
      const d3d12_filter_chain_t *c)
{
   enum glslang_format format = SLANG_FORMAT_UNKNOWN;
   if (!d3d12_hdr_output_mode(video) || !c->shader_preset
         || !c->shader_preset->passes)
      return 0;
#ifdef D3D12_FRAME_IMPORT
   if (video->movie_texture)
      return 0;
#endif
   if (c->pass[c->shader_preset->passes - 1].semantics.explicit_format)
      format = c->pass[c->shader_preset->passes - 1].semantics.format;
   if (format == SLANG_FORMAT_UNKNOWN)
   {
      if (video->flags & D3D12_ST_FLAG_SOURCE_FP16)
         format = SLANG_FORMAT_R16G16B16A16_SFLOAT;
      else if (video->flags & D3D12_ST_FLAG_SOURCE_HDR10)
         format = SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
   }
   format = glslang_hdr_output_encoding(c->shader_preset, format);
   return format == SLANG_FORMAT_R16G16B16A16_SFLOAT
      || format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
}

/* Each pass's values for this frame: every pass of one frame sees the
 * same frame. @one_subframe: shader sub-frames are not drawn. */
static void d3d12_chain_frame(d3d12_video_t *d3d12, d3d12_filter_chain_t *c,
      const video_frame_info_t *video_info, uint64_t frame_count,
      bool one_subframe)
{
   unsigned i;
   unsigned passthrough = d3d12_chain_passthrough(d3d12, c);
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
   if (     rotation == VIDEO_ROTATION_90_DEG
         || rotation == VIDEO_ROTATION_270_DEG)
      core_aspect_rot = 1.0f / core_aspect_rot;
   c->sensor_frame = frame_count;

   for (i = 0; i < c->shader_preset->passes; i++)
   {
      d3d12_pass_t *pass = &c->pass[i];
      if (d3d12_chain_feedback(c, i))
      {
         d3d12_texture_t tmp = pass->feedback;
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
      if (!(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
      {
         pass->total_subframes  = one_subframe
            ? 1 : video_info->shader_subframes;
         pass->current_subframe = 1;
         pass->swap_count       = (uint32_t)video_info->swap_count;
      }
      pass->passthrough = passthrough;
      pass->source_hdr = (d3d12->flags & D3D12_ST_FLAG_SOURCE_HDR10) ? 1 : 0;
#ifdef D3D12_FRAME_IMPORT
      if (d3d12->movie_texture)
         pass->source_hdr = 0;
#endif
#ifdef HAVE_DXGI_HDR
      /* From the driver's latches - the HDR pokes store into
       * hdr.ubo_values and init seeds them - never live settings on
       * the video thread. */
      pass->hdr_mode = d3d12_hdr_output_mode(d3d12);
      pass->enable_hdr = pass->hdr_mode ? 1.0f : 0.0f;
      if (pass->hdr_mode)
      {
         pass->paper_white_nits = d3d12->hdr.ubo_values.paper_white_nits;
         pass->peak_nits        = video_info->hdr_max_nits;
         pass->scanlines        = d3d12->hdr.ubo_values.scanlines;
         pass->subpixel_layout  = d3d12->hdr.ubo_values.subpixel_layout;
         pass->expand_gamut     = d3d12->hdr.ubo_values.expand_gamut;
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

static const void *d3d12_chain_history_data(const d3d12_filter_chain_t *c,
      const void *data)
{
   return gfx_media_history_ring_data(c->history_shared ? &c->history_ring : NULL,
         c->history, sizeof(*c->history), data);
}

/* Pass @i's pipe, constants, textures and samplers, bound under the
 * preset root signature; with @frame_res, the frame read there in place
 * of history[0]. @draw: which of the frame's draws of a view's last
 * pass this is, as the GPU reads each one's constants later. */
static void d3d12_chain_bind_pass(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c, unsigned i, D3D12Resource frame_res,
      unsigned draw)
{
   unsigned j;
   unsigned cb_slot             = d3d12->queue.slot + draw * D3D12_FRAMES;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   d3d12_pass_t *pass           = &c->pass[i];
   const float *sensors         = pass->semantics.reads_sensors
      ? input_driver_sensor_snapshot_borrow(c->sensor_frame) : NULL;

   cmd->lpVtbl->SetPipelineState(cmd, pass->pipe);

   for (j = 0; j < SLANG_CBUFFER_MAX; j++)
   {
      cbuffer_sem_t* buffer_sem = &pass->semantics.cbuffers[j];

      if (buffer_sem->stage_mask && buffer_sem->uniforms)
      {
         HRESULT        hr;
         D3D12_RANGE    range;
         uint8_t*       mapped_data = NULL;
         uniform_sem_t* uniform     = buffer_sem->uniforms;

         range.Begin                = 0;
         range.End                  = 0;

         hr = D3D12Map(pass->buffers[j], 0, &range,
               (void**)&mapped_data);
         if (FAILED(hr) || !mapped_data)
         {
            /* The pass keeps last frame's constants */
            d3d12_device_removed(d3d12, hr);
            continue;
         }
         /* The frame's slot of the buffer, for this draw */
         mapped_data += (size_t)cb_slot
            * D3D12_CB_STRIDE(pass->buffer_view[j].SizeInBytes);
         while (uniform->size)
         {
            if (uniform->param)
            {
               float v = video_shader_param_get(uniform->param);
               memcpy(mapped_data + uniform->offset, &v, sizeof(v));
            }
            else if (uniform->sensor)
               memcpy(mapped_data + uniform->offset,
                     sensors + uniform->sensor - 1, uniform->size);
            else if (uniform->data)
               memcpy(mapped_data + uniform->offset,
                     d3d12_chain_history_data(c, uniform->data), uniform->size);
            uniform++;
         }
         D3D12Unmap(pass->buffers[j], 0, NULL);

         cmd->lpVtbl->SetGraphicsRootConstantBufferView(
               cmd, j == SLANG_CBUFFER_UBO
               ? ROOT_ID_UBO
               : ROOT_ID_PC,
               d3d12_cb_slot(&pass->buffer_view[j], cb_slot));
      }
   }
#if 0
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, NULL, FALSE, NULL);
#endif

   {
      texture_sem_t* texture_sem = pass->semantics.textures;
      /* The frame's slot's table, and what it holds */
      unsigned slot = (d3d12->queue.slot && pass->textures_alt.ptr)
         ? d3d12->queue.slot : 0;
      D3D12_GPU_DESCRIPTOR_HANDLE table = slot
         ? pass->textures_alt : pass->textures;
      struct d3d12_pass_desc_cache *cache = &pass->desc_cache[slot];
      /* A filter the preset leaves to the setting; a lent one's is
       * picked with the clone (d3d12_own_filter) */
      D3D12_GPU_DESCRIPTOR_HANDLE samplers = (c->lent || d3d12->smooth)
         ? pass->samplers : pass->samplers_nearest;
      while (texture_sem->stage_mask)
      {
         /* Reuse views with the same resource and interpretation. */
         {
            const d3d12_texture_t* tex = (const d3d12_texture_t*)
               d3d12_chain_history_data(c, texture_sem->texture_data);
            unsigned binding     = texture_sem->binding;
            D3D12Resource resource = tex->handle;
            DXGI_FORMAT   format   = tex->desc.Format;
            UINT          levels   = tex->desc.MipLevels;
            UINT          mapping  = tex->srv_mapping;

            /* The frame where it lies, in the format the main chain's
             * history[0] keeps for it */
            if (texture_sem->texture_data == c->history && frame_res)
            {
               resource = frame_res;
               format   = c == d3d12->media_shader_chain
                  ? d3d12->media_shader_texture->desc.Format
                  : d3d12->filter.history[0].desc.Format;
               levels   = 1;
               mapping  = c == d3d12->media_shader_chain
                  ? d3d12->media_shader_texture->srv_mapping
                  : d3d12->filter.history[0].srv_mapping;
            }
            if (!mapping)
               mapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

            if (   cache->srv_resource[binding]   != resource
                  || cache->srv_format[binding]     != format
                  || cache->srv_mip_levels[binding] != levels
                  || cache->srv_mapping[binding]    != mapping)
            {
               D3D12_CPU_DESCRIPTOR_HANDLE handle   = {
                  table.ptr
                     - d3d12->desc.srv_heap.gpu.ptr
                     + d3d12->desc.srv_heap.cpu.ptr
                     + binding * d3d12->desc.srv_heap.stride
               };
               D3D12_SHADER_RESOURCE_VIEW_DESC desc = { format };

               desc.Shader4ComponentMapping         = mapping;
               desc.ViewDimension                   =
                  D3D12_SRV_DIMENSION_TEXTURE2D;
               desc.Texture2D.MipLevels             = levels;

               d3d12->device->lpVtbl->CreateShaderResourceView(d3d12->device,
                     resource, &desc, handle);

               if (resource)
                  AddRef(resource);
               Release(cache->srv_resource[binding]);
               cache->srv_resource[binding]   = resource;
               cache->srv_format[binding]     = format;
               cache->srv_mip_levels[binding] = levels;
               cache->srv_mapping[binding]    = mapping;
            }
         }

         texture_sem++;
      }

      cmd->lpVtbl->SetGraphicsRootDescriptorTable(
            cmd, ROOT_ID_TEXTURE_T,
            table);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(
            cmd, ROOT_ID_SAMPLER_T,
            samplers);
   }
}

/* Draws @c's passes, each into its render target, and returns the last
 * one's; NULL when the last pass draws into the target bound after, the
 * main chain's left bound for that draw. @rolling: the frame's info, when a
 * rolling scanline cuts each pass to this sub-frame's rows. */
static d3d12_texture_t *d3d12_chain_render(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c, D3D12Resource frame_res,
      const video_frame_info_t *rolling)
{
   unsigned i;
   d3d12_texture_t *texture     = (d3d12_texture_t*)
      d3d12_chain_history_data(c, c->history);
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;

   c->draws = 0;
   for (i = 0; i < c->shader_preset->passes; i++)
   {
      d3d12_pass_t *pass = &c->pass[i];
      /* Each draw of a view's last pass binds it, at that draw's size */
      if (!pass->rt.handle && c != &d3d12->filter)
         return NULL;
      d3d12_chain_bind_pass(d3d12, c, i, frame_res, 0);
      if (pass->rt.handle)
      {
         UINT start_vertex_location = 4;

         /* Transition RT to RENDER_TARGET — it was left in
          * PIXEL_SHADER_RESOURCE at the end of the previous
          * frame (or initialized in that state). */
         D3D12_RESOURCE_TRANSITION(
               cmd,
               pass->rt.handle,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
               D3D12_RESOURCE_STATE_RENDER_TARGET);

         cmd->lpVtbl->OMSetRenderTargets(cmd, 1,
               &pass->rt.rt_view, FALSE, NULL);
   #if 0
         cmd->lpVtbl->ClearRenderTargetView(
               cmd, pass->rt.rt_view,
               d3d12->chain.clearcolor, 0, NULL);
   #endif
         cmd->lpVtbl->RSSetViewports(cmd, 1,
               &pass->viewport);

   #ifdef D3D12_ROLLING_SCANLINE_SIMULATION
         if (rolling)
         {
            D3D12_RECT scissor_rect;

            scissor_rect.left   = 0;
            scissor_rect.top    = (unsigned int)(((float)pass->viewport.Height / (float)rolling->shader_subframes)
                  * (float)rolling->current_subframe);
            scissor_rect.right  = pass->viewport.Width;
            scissor_rect.bottom = (unsigned int)(((float)pass->viewport.Height / (float)rolling->shader_subframes)
                  * (float)(rolling->current_subframe + 1));

            cmd->lpVtbl->RSSetScissorRects(cmd, 1, &scissor_rect);
         }
         else
   #endif /* D3D12_ROLLING_SCANLINE_SIMULATION  */
         {
            cmd->lpVtbl->RSSetScissorRects(cmd, 1,
                  &pass->scissorRect);
         }

         if (i == c->shader_preset->passes - 1)
            start_vertex_location = 0;

         cmd->lpVtbl->DrawInstanced(cmd, 4, 1, start_vertex_location, 0);

         /* Transition RT to shader resource so subsequent passes can
          * sample from it.  Do NOT transition back to RENDER_TARGET
          * here — that was a redundant no-op barrier pair.  The RT
          * will be transitioned back when it is next used as a render
          * target (either in d3d12_init_render_targets or next frame). */
         D3D12_RESOURCE_TRANSITION(
               cmd,
               pass->rt.handle,
               D3D12_RESOURCE_STATE_RENDER_TARGET,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

         d3d12_generate_mipmaps(cmd, &pass->rt, d3d12);
         texture = &pass->rt;
      }
      else
         return NULL;
   }
#ifndef D3D12_ROLLING_SCANLINE_SIMULATION
   (void)rolling;
#endif
   return texture;
}

/* View constants shared by the stock and layer pipelines. */
typedef struct
{
   math_matrix_4x4 mvp;
   float rect[4];
   float clamp[4];
} d3d12_views_ubo_t;
/* The main window's placements and blend, then the screen windows'
 * from the same frame's part, and their HDR passes', and the overlay's
 * values on the one window that shows it */
#define D3D12_VIEWS_CB_SLOTS (VIDEO_VIEWS_MAX_PLACEMENTS * 2 \
      + RETRO_VIDEO_VIEWS_MAX * 2 + 1)
/* One immutable slot after the frame rings replaces the blend and both
 * UI slots in every frame. */
#define D3D12_VIEWS_QUAD_OFFSET (D3D12_FRAMES * D3D12_VIEWS_CB_SLOTS * D3D12_MESH_CB_SIZE)

/* What a frame's placement draws read */
struct d3d12_views_draw
{
   const video_frame_info_t *video_info;
   const video_views_layout_t *layout;
   D3D12_CPU_DESCRIPTOR_HANDLE target;
   D3D12_GPU_DESCRIPTOR_HANDLE src;
   unsigned src_dims;
   unsigned base_rot;
};

static void d3d12_views_draw_direct(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest);
static void d3d12_views_draw_pass(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, d3d12_filter_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      unsigned turn);
static void d3d12_views_alpha(d3d12_video_t *d3d12, unsigned alpha);
static void d3d12_views_fill(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha);
static bool d3d12_views_make(d3d12_video_t *d3d12, d3d12_texture_t *t,
      unsigned dims);
static bool d3d12_views_retire(d3d12_video_t *d3d12, d3d12_texture_t *t);
static void d3d12_views_bind(d3d12_video_t *d3d12);
static d3d12_filter_chain_t *d3d12_chain_clone(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *src, bool viewer);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
static bool d3d12_own_retire(d3d12_video_t *d3d12, d3d12_filter_chain_t *c,
      unsigned slot, int gen);
static void d3d12_own_free(d3d12_video_t *d3d12, d3d12_filter_chain_t *c);
static void d3d12_own_held(d3d12_video_t *d3d12,
      video_views_own_tally_t *tally);
#endif

/* The views compositor, with these calls bound in. The stock chain's
 * views are drawn straight from the frame in their screen's filter, so
 * it stands for each. */
#define VV_FN(name)                     d3d12_vv_##name
#define VV_DRV                          d3d12_video_t
#define VV_CHAIN                        d3d12_filter_chain_t
#define VV_PER_SCREEN
#define VV_STOCK_FILTER_AT_DRAW
#define VV_CREATE_STOCK(drv, n)         ((void*)&(drv)->filter)
#define VV_SYNC_PARAMS(drv, c)          ((void)0)
#define VV_DRAW                         struct d3d12_views_draw
#define VV_DIRECT(p, d, v, r, c, n)     d3d12_views_draw_direct(p, d, v, r, c, n)
#define VV_PASS(p, d, f, r, c, a)       d3d12_views_draw_pass(p, d, f, r, c, \
      (d)->layout ? (((d)->base_rot + (d)->layout->turn) & 3u) : (d)->base_rot)
#define VV_ALPHA(p, d, a)               d3d12_views_alpha(p, a)
#define VV_FILL(p, d, c, a)             d3d12_views_fill(p, d, c, a)
#define VV_TARGET                       d3d12_texture_t
#define VV_TARGET_MAKE(drv, t, dims)    d3d12_views_make(drv, t, dims)
#define VV_TARGET_RETIRE(drv, t)        d3d12_views_retire(drv, t)
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
#define VV_OWN_RETIRE(p, c, s, g)       d3d12_own_retire(p, c, s, g)
#define VV_OWN_FREE(p, c)               d3d12_own_free(p, c)
#define VV_OWN_CLONE(p, t)              d3d12_chain_clone(p, t, false)
#define VV_OWN_HELD(p, t)               d3d12_own_held(p, t)
#ifdef D3D12_WINDOWS
#define VV_WINDOWS
#endif
#endif
#include "../video_views_draw.h"

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* The views of @video_info's map whose screens have a place this frame,
 * as views_placed (video_views_draw.h) has it */
static unsigned d3d12_views_placed(const video_frame_info_t *video_info)
{
#ifdef D3D12_WINDOWS
   return d3d12_vv_views_placed(&video_info->views,
         &video_info->views_layout,
         video_info->windows ? video_info->windows->window_screens : NULL);
#else
   return d3d12_vv_own_placed(&video_info->views_layout, false);
#endif
}

/* The views the screen windows' last picks wanted own chains for, as
 * windows_wanted (video_views_draw.h) has it */
static unsigned d3d12_views_windows_wanted(const d3d12_video_t *d3d12,
      const video_frame_info_t *video_info)
{
#ifdef D3D12_WINDOWS
   unsigned w;
   unsigned wanted[RETRO_VIDEO_VIEWS_MAX];
   if (!video_info->windows)
      return 0;
   for (w = 0; w < RETRO_VIDEO_VIEWS_MAX; w++)
      wanted[w] = d3d12->windows.win[w].picks.wanted;
   return d3d12_vv_windows_wanted(&video_info->views,
         video_info->windows->window_screens, wanted);
#else
   return 0;
#endif
}
#endif

/* The format views draw in: the swap chain's, or under HDR output the
 * back buffer's, which the HDR pass encodes into the swap chain */
static DXGI_FORMAT d3d12_views_format(const d3d12_video_t *d3d12)
{
#ifdef HAVE_DXGI_HDR
   if (     (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
         && d3d12->views.hdr_target_format != DXGI_FORMAT_UNKNOWN)
      return d3d12->views.hdr_target_format;
   return d3d12->chain.formats[d3d12->chain.bit_depth];
#else
   return DXGI_FORMAT_R8G8B8A8_UNORM;
#endif
}

/* Views: not without their pipes, nor from an HDR10 frame, which the
 * back buffer would take as SDR */
static bool d3d12_views_allowed(const d3d12_video_t *d3d12)
{
   return !d3d12->views.failed
      && !(d3d12->flags & D3D12_ST_FLAG_SOURCE_HDR10);
}

/* The UI drawn once per eye: not under HDR output, whose UI goes
 * through the HDR UI target whole */
static bool d3d12_views_ui_per_eye_ok(const d3d12_video_t *d3d12)
{
#ifdef HAVE_DXGI_HDR
   return !(d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE);
#else
   return true;
#endif
}

static void d3d12_views_publish(d3d12_video_t *d3d12)
{
   bool allowed = d3d12_views_allowed(d3d12);
#ifdef HAVE_DXGI_HDR
   retro_atomic_store_release_int(&d3d12->texture_hdr_enabled,
         (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) != 0);
#endif
   retro_atomic_store_release_int(&d3d12->views.allowed,
         allowed ? 1 : 0);
   video_driver_views_publish_caps(allowed ? VIDEO_VIEWS_CAP_ROTATION : 0);
}

/* Without a map, whether one would be drawn whole: views not allowed,
 * a @rolling scanline, or the chains its views would take could not be
 * made */
static bool d3d12_views_whole(const d3d12_video_t *d3d12,
      bool shader_active, bool rolling)
{
   bool stock = !shader_active || !d3d12->filter.shader_preset
      || !d3d12->filter.shader_preset->passes;
   return !d3d12_views_allowed(d3d12) || rolling
      || d3d12->views.chains.stock_failed
      || (   !stock && d3d12->views.chains.preset_failed
          && d3d12->views.chains.drew_preset);
}

static void d3d12_views_release_pipes(d3d12_video_t *d3d12)
{
   Release(d3d12->views.rect);
   Release(d3d12->views.rect_alpha);
   Release(d3d12->views.fill);
   Release(d3d12->views.layer);
   Release(d3d12->views.anaglyph);
   Release(d3d12->views.interlaced);
   d3d12->views.rect       = NULL;
   d3d12->views.rect_alpha = NULL;
   d3d12->views.fill       = NULL;
   d3d12->views.layer      = NULL;
   d3d12->views.anaglyph   = NULL;
   d3d12->views.interlaced = NULL;
   d3d12->views.format     = DXGI_FORMAT_UNKNOWN;
}

/* After a queue drain */
static void d3d12_views_release(d3d12_video_t *d3d12)
{
   d3d12_views_release_pipes(d3d12);
   Release(d3d12->views.cb);
   d3d12->views.cb        = NULL;
   d3d12->views.cb_mapped = NULL;
   d3d12_release_texture(d3d12, &d3d12->views.canvas);
   d3d12_release_texture(d3d12, &d3d12->views.ui);
}

/* The pipes views draw with, made for the swap chain's format on first
 * use and again when it changes, and the constants they read. False
 * when they can't be: views are then drawn whole. */
static bool d3d12_views_init(d3d12_video_t *d3d12)
{
   static const char shader[] =
"views"
      ;
   static const D3D12_INPUT_ELEMENT_DESC input[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d12_vertex_t, position),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d12_vertex_t, texcoord),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
         offsetof(d3d12_vertex_t, color),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
   };
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
   D3DBlob vs = NULL, ps_rect = NULL, ps_layer = NULL;
   D3DBlob ps_anaglyph = NULL, ps_interlaced = NULL;
   DXGI_FORMAT format = d3d12_views_format(d3d12);

   if (d3d12->views.failed)
      return false;
   if (d3d12->views.rect && d3d12->views.format == format)
      return true;
   d3d12_views_release_pipes(d3d12);

   if (!d3d12->views.cb)
   {
      D3D12_RANGE read_range;
      void *mapped      = NULL;
      read_range.Begin  = 0;
      read_range.End    = 0;
      d3d12->views.cb_va = d3d12_create_buffer(d3d12->device,
            d3d12->cpu_write_heap,
            D3D12_VIEWS_QUAD_OFFSET + D3D12_MESH_CB_SIZE,
            &d3d12->views.cb);
      if (     d3d12->views.cb
            && SUCCEEDED(D3D12Map(d3d12->views.cb, 0, &read_range, &mapped))
            && mapped)
      {
         static const float whole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
         d3d12_views_ubo_t *quad = (d3d12_views_ubo_t*)((uint8_t*)mapped
               + D3D12_VIEWS_QUAD_OFFSET);
         quad->mvp = d3d12->unit_mvp;
         memcpy(quad->rect, whole, sizeof(whole));
         memcpy(quad->clamp, whole, sizeof(whole));
         d3d12->views.cb_mapped = (uint8_t*)mapped;
      }
   }

   if (     d3d12->views.cb_mapped
         && d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs)
         && d3d12_builtin_shader(d3d12, shader, "PSRect", "ps_5_0",
            &ps_rect)
         && d3d12_builtin_shader(d3d12, shader, "PSLayer", "ps_5_0",
            &ps_layer)
         && d3d12_builtin_shader(d3d12, shader, "PSAnaglyph", "ps_5_0",
            &ps_anaglyph)
         && d3d12_builtin_shader(d3d12, shader, "PSInterlaced",
            "ps_5_0", &ps_interlaced))
   {
      memset(&desc, 0, sizeof(desc));
      desc.pRootSignature                 = d3d12->desc.rootSignature;
      desc.BlendState.RenderTarget[0]     = d3d12_blend_disable_desc;
      desc.RTVFormats[0]                  = format;
      desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      desc.InputLayout.pInputElementDescs = input;
      desc.InputLayout.NumElements        = countof(input);
      d3d12_init_pipeline(d3d12->device, vs, ps_rect, NULL, &desc,
            &d3d12->views.rect);
      d3d12_init_pipeline(d3d12->device, vs, ps_anaglyph, NULL, &desc,
            &d3d12->views.anaglyph);
      d3d12_init_pipeline(d3d12->device, vs, ps_interlaced, NULL, &desc,
            &d3d12->views.interlaced);
      /* The UI layer, premultiplied */
      desc.BlendState.RenderTarget[0]          = d3d12_blend_enable_desc;
      desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
      d3d12_init_pipeline(d3d12->device, vs, ps_layer, NULL, &desc,
            &d3d12->views.layer);
      /* An inset at its opacity, by the blend factor; black at it */
      desc.BlendState.RenderTarget[0]                = d3d12_blend_factor_desc;
      d3d12_init_pipeline(d3d12->device, vs, ps_rect, NULL, &desc,
            &d3d12->views.rect_alpha);
      desc.BlendState.RenderTarget[0].SrcBlend       = D3D12_BLEND_ZERO;
      desc.BlendState.RenderTarget[0].SrcBlendAlpha  = D3D12_BLEND_ZERO;
      d3d12_init_pipeline(d3d12->device, vs, ps_rect, NULL, &desc,
            &d3d12->views.fill);
   }
   Release(vs);
   Release(ps_rect);
   Release(ps_layer);
   Release(ps_anaglyph);
   Release(ps_interlaced);

   if (     d3d12->views.rect && d3d12->views.rect_alpha
         && d3d12->views.fill && d3d12->views.layer
         && d3d12->views.anaglyph && d3d12->views.interlaced)
   {
      d3d12->views.format = format;
      return true;
   }
   RARCH_WARN("[D3D12] Views can't be drawn: their pipes failed.\n");
   d3d12_views_release_pipes(d3d12);
   d3d12->views.failed = true;
   return false;
}

/* Let go behind this frame, which may still draw from it */
static bool d3d12_views_retire(d3d12_video_t *d3d12, d3d12_texture_t *t)
{
   d3d12_texture_t *copy = (d3d12_texture_t*)malloc(sizeof(*copy));
   if (!copy)
      return false;
   *copy = *t;
   d3d12_retire(d3d12, copy, NULL, d3d12->queue.fenceValue + 1);
   memset(t, 0, sizeof(*t));
   return true;
}

static const char d3d12_bloom_vs_program[] = "bloom_vs";
static const char d3d12_bloom_ps_program[] = "bloom_ps";

static void d3d12_bloom_free(d3d12_video_t *d3d12)
{
   unsigned i;
   for (i = 0; i < 2; i++)
      d3d12_release_texture(d3d12, &d3d12->bloom.tex[i]);
   for (i = 0; i < 6; i++)
      Release(d3d12->bloom.pipes[i / 2][i % 2]);
   Release(d3d12->bloom.add);
   for (i = 0; i < d3d12->effect_count; i++)
   {
      Release(d3d12->effects[i].glow);
      d3d12->effects[i].glow       = NULL;
      d3d12->effects[i].glow_tried = false;
   }
   Release(d3d12->bloom.cb);
   memset(&d3d12->bloom, 0, sizeof(d3d12->bloom));
   for (i = 0; i < 3; i++)
   {
      d3d12_release_texture(d3d12, &d3d12->blur.tex[i]);
      Release(d3d12->blur.mix[i]);
   }
   d3d12_release_texture(d3d12, &d3d12->blur.copy);
   memset(&d3d12->blur, 0, sizeof(d3d12->blur));
}

/* The glow's pipes for a target format: bloom.pipes[slot], by the
 * format's slot */
static unsigned d3d12_bloom_slot(DXGI_FORMAT format)
{
   return format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 2
      : (format == DXGI_FORMAT_R10G10B10A2_UNORM ? 1 : 0);
}

/* The glow's pipes for a target of @format, made the first time they
 * are asked for: a plain pass into a small image, the output pass
 * added onto the target, and a pass added onto a small image. The
 * backdrop blur's passes draw with the first. */
static bool d3d12_bloom_pipes(d3d12_video_t *d3d12, unsigned slot,
      DXGI_FORMAT format)
{
   if (!d3d12->bloom.pipes[slot][0])
   {
      D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = d3d12->effect_desc;
      D3DBlob vs = NULL, ps = NULL;
      bool ok = d3d12_builtin_shader(d3d12, d3d12_bloom_vs_program,
            "VSMain", "vs_5_0", &vs)
         && d3d12_builtin_shader(d3d12, d3d12_bloom_ps_program,
            "PSMain", "ps_5_0", &ps);
      if (ok)
      {
         desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
         desc.InputLayout.pInputElementDescs = NULL;
         desc.InputLayout.NumElements = 0;
         desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
         desc.BlendState.RenderTarget[0] = d3d12_blend_disable_desc;
         d3d12_init_pipeline(d3d12->device, vs, ps, NULL, &desc,
               &d3d12->bloom.pipes[slot][0]);
         desc.RTVFormats[0] = format;
         desc.BlendState.RenderTarget[0].BlendEnable = TRUE;
         desc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_ONE;
         desc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_ONE;
         desc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ZERO;
         desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
         d3d12_init_pipeline(d3d12->device, vs, ps, NULL, &desc,
               &d3d12->bloom.pipes[slot][1]);
         if (!d3d12->bloom.add)
         {
            desc.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d3d12_init_pipeline(d3d12->device, vs, ps, NULL, &desc,
                  &d3d12->bloom.add);
         }
      }
      Release(vs);
      Release(ps);
   }
   return d3d12->bloom.pipes[slot][0] && d3d12->bloom.pipes[slot][1]
      && d3d12->bloom.add;
}

/* The ring of constant slots the glow and the blur take theirs from,
 * D3D12_BLOOM_CB_SLOTS a frame, kept mapped */
static bool d3d12_bloom_cb(d3d12_video_t *d3d12)
{
   if (!d3d12->bloom.cb)
   {
      D3D12_RANGE range;
      void *mapped = NULL;
      range.Begin = range.End = 0;
      d3d12->bloom.cb_va = d3d12_create_buffer(d3d12->device,
            d3d12->cpu_write_heap,
            D3D12_FRAMES * D3D12_BLOOM_CB_SLOTS * D3D12_MESH_CB_SIZE,
            &d3d12->bloom.cb);
      if (!d3d12->bloom.cb || FAILED(D3D12Map(d3d12->bloom.cb, 0, &range,
                  &mapped)))
         return false;
      d3d12->bloom.mapped = (uint8_t*)mapped;
   }
   return true;
}

static unsigned gfx_display_d3d12_bloom_begin(void *data, unsigned dims,
      bool defer)
{
   static const float clear[4] = {0, 0, 0, 0};
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   unsigned i, slot, bloom_dims = menu_bloom_dims(dims);
   DXGI_FORMAT format;
   D3D12GraphicsCommandList cmd;
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   (void)defer;
   if (!d3d12 || !bloom_dims || d3d12->bloom.failed
         || !d3d12->effect_desc_valid || !d3d12->bloom.target.ptr)
      return 0;
   format = d3d12->chain.current_rt_format;
   slot   = d3d12_bloom_slot(format);
   if (!d3d12_bloom_pipes(d3d12, slot, format) || !d3d12_bloom_cb(d3d12))
      goto error;
   if (d3d12->bloom.next + MENU_BLOOM_PASSES > (d3d12->queue.slot + 1) * D3D12_BLOOM_CB_SLOTS)
      return 0;
   if (bloom_dims != d3d12->bloom.dims)
   {
      for (i = 0; i < 2; i++)
      {
         d3d12_texture_t *t = &d3d12->bloom.tex[i];
         if (t->handle && !d3d12_views_retire(d3d12, t))
            goto error;
         t->desc.Width = VIDEO_SCALE_W(bloom_dims);
         t->desc.Height = VIDEO_SCALE_H(bloom_dims);
         t->desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
         t->desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
         t->srv_heap = &d3d12->desc.srv_heap;
         t->rt_view.ptr = d3d12->desc.rtv_heap.cpu.ptr
            + (countof(d3d12->chain.renderTargets) + GFX_MAX_SHADERS * 2 + 4 + i)
               * d3d12->desc.rtv_heap.stride;
         d3d12_init_texture(d3d12->device, t);
         if (!t->handle || t->desc.Format != DXGI_FORMAT_R16G16B16A16_FLOAT)
            goto error;
      }
      d3d12->bloom.passes = menu_bloom_plan(d3d12->bloom.plan, bloom_dims,
            true);
      d3d12->bloom.dims   = bloom_dims;
   }
   d3d12->bloom.slot = slot;
   cmd = d3d12->queue.cmd;
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &d3d12->bloom.tex[0].rt_view, FALSE, NULL);
   cmd->lpVtbl->ClearRenderTargetView(cmd, d3d12->bloom.tex[0].rt_view, clear, 0, NULL);
   vp.TopLeftX = vp.TopLeftY = 0;
   vp.Width = VIDEO_SCALE_W(bloom_dims);
   vp.Height = VIDEO_SCALE_H(bloom_dims);
   vp.MinDepth = 0;
   vp.MaxDepth = 1;
   sc.left = sc.top = 0;
   sc.right = VIDEO_SCALE_W(bloom_dims);
   sc.bottom = VIDEO_SCALE_H(bloom_dims);
   cmd->lpVtbl->RSSetViewports(cmd, 1, &vp);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &sc);
   d3d12->bloom.active = true;
   return bloom_dims;
error:
   d3d12->bloom.failed = true;
   return 0;
}

static void gfx_display_d3d12_bloom_end(void *data, unsigned dims,
      bool defer)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   unsigned i;
   (void)dims;
   (void)defer;
   cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   for (i = 0; i < d3d12->bloom.passes; i++)
   {
      const menu_bloom_pass_t *pass  = &d3d12->bloom.plan[i];
      unsigned index                 = d3d12->bloom.next++;
      d3d12_texture_t *source        = &d3d12->bloom.tex[pass->src];
      D3D12_CPU_DESCRIPTOR_HANDLE target = pass->dst == MENU_BLOOM_OUTPUT
         ? d3d12->bloom.target : d3d12->bloom.tex[pass->dst].rt_view;
      memcpy(d3d12->bloom.mapped + index * D3D12_MESH_CB_SIZE, pass->params,
            sizeof(pass->params));
      D3D12_RESOURCE_TRANSITION(cmd, source->handle,
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &target, FALSE, NULL);
      cmd->lpVtbl->SetPipelineState(cmd, pass->dst == MENU_BLOOM_OUTPUT
            ? d3d12->bloom.pipes[d3d12->bloom.slot][1]
            : (pass->add ? d3d12->bloom.add
               : d3d12->bloom.pipes[d3d12->bloom.slot][0]));
      cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
            d3d12->bloom.cb_va + index * D3D12_MESH_CB_SIZE);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
            source->gpu_descriptor[0]);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
            d3d12->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
      if (pass->dst == MENU_BLOOM_OUTPUT)
      {
         cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
         cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
      }
      else
      {
         D3D12_VIEWPORT vp = {0};
         D3D12_RECT sc = {0};
         vp.Width = VIDEO_SCALE_W(d3d12->bloom.dims);
         vp.Height = VIDEO_SCALE_H(d3d12->bloom.dims);
         vp.MaxDepth = 1.0f;
         sc.right = VIDEO_SCALE_W(d3d12->bloom.dims);
         sc.bottom = VIDEO_SCALE_H(d3d12->bloom.dims);
         cmd->lpVtbl->RSSetViewports(cmd, 1, &vp);
         cmd->lpVtbl->RSSetScissorRects(cmd, 1, &sc);
      }
      cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);
      D3D12_RESOURCE_TRANSITION(cmd, source->handle,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
   }
   /* Back to what the sprites draw with. The effect's own draw sets
    * its state again, but an effect that has no pipe is not drawn,
    * and the sprites after would draw through the last glow pass:
    * its pipe, its constants and a strip for their points. */
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot));
   cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);
   cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
   d3d12->bloom.active = false;
}

/* A blur image of @dims and @format at rest as a render target, with
 * the RTV slot @rtv past the glow's */
static bool d3d12_blur_image(d3d12_video_t *d3d12, d3d12_texture_t *t,
      unsigned dims, DXGI_FORMAT format, unsigned rtv)
{
   if (t->handle && !d3d12_views_retire(d3d12, t))
      return false;
   memset(t, 0, sizeof(*t));
   t->desc.Width  = VIDEO_SCALE_W(dims);
   t->desc.Height = VIDEO_SCALE_H(dims);
   t->desc.Format = format;
   t->desc.Flags  = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   t->srv_heap    = &d3d12->desc.srv_heap;
   t->rt_view.ptr = d3d12->desc.rtv_heap.cpu.ptr
      + (countof(d3d12->chain.renderTargets) + GFX_MAX_SHADERS * 2 + 6 + rtv)
         * d3d12->desc.rtv_heap.stride;
   d3d12_init_texture(d3d12->device, t);
   return t->handle && t->desc.Format == format;
}

/* One pass of the glow's shader from @src, which is moved to be read
 * and back, into @rt over @dims at @x, @y */
static void d3d12_blur_draw(d3d12_video_t *d3d12,
      D3D12GraphicsCommandList cmd, D3D12_CPU_DESCRIPTOR_HANDLE rt,
      D3D12PipelineState pipe, d3d12_texture_t *src,
      const float *params, int x, int y, unsigned dims)
{
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   unsigned index = d3d12->bloom.next++;
   memcpy(d3d12->bloom.mapped + index * D3D12_MESH_CB_SIZE, params,
         4 * sizeof(float));
   vp.TopLeftX = (float)x;
   vp.TopLeftY = (float)y;
   vp.Width    = (float)VIDEO_SCALE_W(dims);
   vp.Height   = (float)VIDEO_SCALE_H(dims);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   sc.left     = x;
   sc.top      = y;
   sc.right    = x + (LONG)VIDEO_SCALE_W(dims);
   sc.bottom   = y + (LONG)VIDEO_SCALE_H(dims);
   D3D12_RESOURCE_TRANSITION(cmd, src->handle,
         D3D12_RESOURCE_STATE_RENDER_TARGET,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &rt, FALSE, NULL);
   cmd->lpVtbl->SetPipelineState(cmd, pipe);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
         d3d12->bloom.cb_va + index * D3D12_MESH_CB_SIZE);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
         src->gpu_descriptor[0]);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
         d3d12->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   cmd->lpVtbl->RSSetViewports(cmd, 1, &vp);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &sc);
   cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);
   D3D12_RESOURCE_TRANSITION(cmd, src->handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_RENDER_TARGET);
}

static bool gfx_display_d3d12_blur_rect(void *data, unsigned video_dims,
      int x, int y, unsigned dims, float alpha, float dim)
{
   static const float still[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   menu_bloom_pass_t plan[MENU_BLUR_PASSES];
   D3D12GraphicsCommandList cmd;
   D3D12Resource target_res;
   d3d12_texture_t *src;
   d3d12_texture_t buffer;
   DXGI_FORMAT format;
   unsigned i, slot, blur_size, rect, target_w, target_h;
   float params[4], factor[4];
   int x0, y0, x1, y1;
   if (     !d3d12 || d3d12->blur.failed || d3d12->bloom.active
         || !d3d12->effect_desc_valid || !d3d12->bloom.target.ptr)
      return false;
   if (d3d12->bloom.target_tex)
   {
      target_res = d3d12->bloom.target_tex->handle;
      format     = d3d12->bloom.target_tex->desc.Format;
      target_w   = (unsigned)d3d12->bloom.target_tex->desc.Width;
      target_h   = d3d12->bloom.target_tex->desc.Height;
   }
   else
   {
      target_res = d3d12->chain.renderTargets[d3d12->chain.frame_index];
      format     = d3d12->chain.formats[d3d12->chain.bit_depth];
      target_w   = VIDEO_SCALE_W(video_dims);
      target_h   = VIDEO_SCALE_H(video_dims);
   }
   if (!target_res)
      return false;
   /* Clipped to the output and the target; nothing left, nothing to
    * blur */
   x0 = x < 0 ? 0 : x;
   y0 = y < 0 ? 0 : y;
   x1 = x + (int)VIDEO_SCALE_W(dims);
   y1 = y + (int)VIDEO_SCALE_H(dims);
   if (x1 > (int)VIDEO_SCALE_W(video_dims)) x1 = (int)VIDEO_SCALE_W(video_dims);
   if (y1 > (int)VIDEO_SCALE_H(video_dims)) y1 = (int)VIDEO_SCALE_H(video_dims);
   if (x1 > (int)target_w)                  x1 = (int)target_w;
   if (y1 > (int)target_h)                  y1 = (int)target_h;
   if (x1 - x0 < 8 || y1 - y0 < 8)
      return false;
   /* Its constants this frame: the halving, the passes, the composite */
   if (     d3d12->bloom.cb && d3d12->bloom.next + MENU_BLUR_PASSES + 2
            > (d3d12->queue.slot + 1) * D3D12_BLOOM_CB_SLOTS)
      return false;
   rect  = VIDEO_SCALE_PACK(x1 - x0, y1 - y0);
   blur_size = menu_blur_dims(rect);
   slot  = d3d12_bloom_slot(format);
   if (     !d3d12_bloom_pipes(d3d12, slot, format)
         || !d3d12_bloom_cb(d3d12))
      goto error;
   if (!d3d12->blur.mix[slot])
   {
      D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = d3d12->effect_desc;
      D3DBlob vs = NULL, ps = NULL;
      if (     d3d12_builtin_shader(d3d12, d3d12_bloom_vs_program,
                  "VSMain", "vs_5_0", &vs)
            && d3d12_builtin_shader(d3d12, d3d12_bloom_ps_program,
                  "PSMain", "ps_5_0", &ps))
      {
         desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
         desc.InputLayout.pInputElementDescs = NULL;
         desc.InputLayout.NumElements        = 0;
         desc.RTVFormats[0]                  = format;
         desc.BlendState.RenderTarget[0]     = d3d12_blend_disable_desc;
         desc.BlendState.RenderTarget[0].BlendEnable    = TRUE;
         desc.BlendState.RenderTarget[0].SrcBlend       = D3D12_BLEND_ONE;
         desc.BlendState.RenderTarget[0].DestBlend      =
            D3D12_BLEND_INV_BLEND_FACTOR;
         desc.BlendState.RenderTarget[0].BlendOp        = D3D12_BLEND_OP_ADD;
         desc.BlendState.RenderTarget[0].SrcBlendAlpha  = D3D12_BLEND_ZERO;
         desc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_ONE;
         desc.BlendState.RenderTarget[0].BlendOpAlpha   = D3D12_BLEND_OP_ADD;
         d3d12_init_pipeline(d3d12->device, vs, ps, NULL, &desc,
               &d3d12->blur.mix[slot]);
      }
      Release(vs);
      Release(ps);
      if (!d3d12->blur.mix[slot])
         goto error;
   }
   if (blur_size != d3d12->blur.dims)
   {
      for (i = 0; i < 3; i++)
         if (!d3d12_blur_image(d3d12, &d3d12->blur.tex[i],
                  i == MENU_BLUR_COPY ? MENU_BLUR_COPY_DIMS(blur_size) : blur_size,
                  DXGI_FORMAT_R16G16B16A16_FLOAT, i))
            goto error;
      d3d12->blur.dims = blur_size;
   }
   cmd = d3d12->queue.cmd;

   /* The target read in place where it is drawn whole: an image of
    * the driver's, or the swap chain's buffer through its SRV; else the
    * rect copied out of it */
   if (     !x0 && !y0
         && (unsigned)x1 == target_w && (unsigned)y1 == target_h
         && (d3d12->bloom.target_tex
            || d3d12->chain.srv_cpu[d3d12->chain.frame_index].ptr))
   {
      if (d3d12->bloom.target_tex)
         src = d3d12->bloom.target_tex;
      else
      {
         memset(&buffer, 0, sizeof(buffer));
         buffer.handle            = target_res;
         buffer.gpu_descriptor[0] =
            d3d12->chain.srv_gpu[d3d12->chain.frame_index];
         src                      = &buffer;
      }
   }
   else
   {
      D3D12_TEXTURE_COPY_LOCATION dst_loc, src_loc;
      D3D12_BOX box;
      src = &d3d12->blur.copy;
      if (     !src->handle || src->desc.Format != format
            || src->desc.Width != (UINT64)(x1 - x0)
            || src->desc.Height != (UINT)(y1 - y0))
      {
         if (!d3d12_blur_image(d3d12, src, rect, format, 3))
            goto error;
      }
      D3D12_RESOURCE_TRANSITION(cmd, target_res,
            D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_RESOURCE_TRANSITION(cmd, src->handle,
            D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_COPY_DEST);
      src_loc.pResource        = target_res;
      src_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      src_loc.SubresourceIndex = 0;
      dst_loc.pResource        = src->handle;
      dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      dst_loc.SubresourceIndex = 0;
      box.left   = (UINT)x0;
      box.top    = (UINT)y0;
      box.front  = 0;
      box.right  = (UINT)x1;
      box.bottom = (UINT)y1;
      box.back   = 1;
      cmd->lpVtbl->CopyTextureRegion(cmd, &dst_loc, 0, 0, 0, &src_loc, &box);
      D3D12_RESOURCE_TRANSITION(cmd, src->handle,
            D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
      D3D12_RESOURCE_TRANSITION(cmd, target_res,
            D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
   }

   cmd->lpVtbl->IASetPrimitiveTopology(cmd,
         D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   /* Halved at the source's texel centres, a 2x2 average; then the
    * blur's passes */
   d3d12_blur_draw(d3d12, cmd, d3d12->blur.tex[MENU_BLUR_COPY].rt_view,
         d3d12->bloom.pipes[slot][0], src, still, 0, 0,
         MENU_BLUR_COPY_DIMS(blur_size));
   menu_blur_plan(plan, blur_size);
   for (i = 0; i < MENU_BLUR_PASSES; i++)
      d3d12_blur_draw(d3d12, cmd, d3d12->blur.tex[plan[i].dst].rt_view,
            d3d12->bloom.pipes[slot][0], &d3d12->blur.tex[plan[i].src],
            plan[i].params, 0, 0, blur_size);

   /* Back over the rect: the gain darkens the blurred image and fades
    * it in, the blend factor darkens what it is faded over -
    * blurred * (1 - dim) * alpha + drawn * (1 - alpha) * (1 - dim) */
   params[0] = params[1] = params[2] = 0.0f;
   params[3] = (1.0f - dim) * alpha;
   factor[0] = factor[1] = factor[2] = factor[3] =
      1.0f - (1.0f - alpha) * (1.0f - dim);
   cmd->lpVtbl->OMSetBlendFactor(cmd, factor);
   d3d12_blur_draw(d3d12, cmd, d3d12->bloom.target, d3d12->blur.mix[slot],
         &d3d12->blur.tex[0], params, x0, y0, rect);

   /* Back to what the sprites draw with, as after the glow */
   cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot));
   cmd->lpVtbl->SetPipelineState(cmd,
         (D3D12PipelineState)d3d12->sprites.pipe);
   cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_POINTLIST);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
   return true;
error:
   d3d12->blur.failed = true;
   return false;
}


/* A render target in the swap chain's format sized dims, at rest as
 * one, with an RTV slot of its own past the readback's */
static bool d3d12_views_make(d3d12_video_t *d3d12, d3d12_texture_t *t,
      unsigned dims)
{
   unsigned slot = countof(d3d12->chain.renderTargets)
      + GFX_MAX_SHADERS * 2 + 1 + (t == &d3d12->views.ui ? 1 : 0);
   d3d12_descriptor_heap_t *heap = &d3d12->desc.rtv_heap;
#ifdef D3D12_WINDOWS
   unsigned w;
   /* A screen window's canvas: after its buffers, in its own heap */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      if (t == &d3d12->windows.win[w].canvas)
      {
         heap = &d3d12->windows.win[w].rtv_heap;
         slot = D3D12_WINDOW_BUFFERS;
      }
#ifdef HAVE_DXGI_HDR
      /* Its HDR pass's source: after the canvas */
      else if (t == &d3d12->windows.win[w].hdr_source)
      {
         heap = &d3d12->windows.win[w].rtv_heap;
         slot = D3D12_WINDOW_BUFFERS + 1;
      }
#endif
   }
#endif
   memset(t, 0, sizeof(*t));
   t->desc.Width       = VIDEO_SCALE_W(dims);
   t->desc.Height      = VIDEO_SCALE_H(dims);
   t->desc.Format      = d3d12_views_format(d3d12);
   t->desc.Flags       = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   t->srv_heap         = &d3d12->desc.srv_heap;
   t->rt_view.ptr      = heap->cpu.ptr + slot * heap->stride;
   d3d12_init_texture(d3d12->device, t);
   if (t->handle && t->desc.Format == d3d12_views_format(d3d12))
      return true;
   RARCH_WARN("[D3D12] Views can't draw into a %ux%u image. "
         "Drawing without it.\n", VIDEO_SCALE_W(dims), VIDEO_SCALE_H(dims));
   d3d12_release_texture(d3d12, t);
   memset(t, 0, sizeof(*t));
   return false;
}

/* The next constants slot, written: @mvp, the part of the texture
 * drawn and where its filtering stops. 0 when the frame has used them
 * all, which its placements can't. */
static D3D12_GPU_VIRTUAL_ADDRESS d3d12_views_cb(d3d12_video_t *d3d12,
      const math_matrix_4x4 *mvp, const float *rect, const float *clamp)
{
   d3d12_views_ubo_t *ubo;
   unsigned slot = d3d12->views.cb_next;
   if (slot >= (d3d12->queue.slot + 1) * D3D12_VIEWS_CB_SLOTS)
      return 0;
   d3d12->views.cb_next = slot + 1;
   ubo = (d3d12_views_ubo_t*)(d3d12->views.cb_mapped
         + slot * D3D12_MESH_CB_SIZE);
   ubo->mvp = *mvp;
   memcpy(ubo->rect,  rect,  sizeof(ubo->rect));
   memcpy(ubo->clamp, clamp, sizeof(ubo->clamp));
   return d3d12->views.cb_va + slot * D3D12_MESH_CB_SIZE;
}

#if defined(D3D12_WINDOWS) && defined(HAVE_DXGI_HDR)
/* The next constants slot, for @size bytes written in place, with its
 * address in *@va; NULL when the frame has used them all */
static void *d3d12_views_cb_take(d3d12_video_t *d3d12, size_t size,
      D3D12_GPU_VIRTUAL_ADDRESS *va)
{
   unsigned slot = d3d12->views.cb_next;
   if (     size > D3D12_MESH_CB_SIZE
         || slot >= (d3d12->queue.slot + 1) * D3D12_VIEWS_CB_SLOTS)
      return NULL;
   d3d12->views.cb_next = slot + 1;
   *va = d3d12->views.cb_va + slot * D3D12_MESH_CB_SIZE;
   return d3d12->views.cb_mapped + slot * D3D12_MESH_CB_SIZE;
}
#endif

/* A top-left rectangle as a viewport and as a scissor */
static void d3d12_views_vp(const video_views_rect_t *r, D3D12_VIEWPORT *vp,
      D3D12_RECT *sc)
{
   vp->TopLeftX = (float)VIDEO_POS_X(r->pos);
   vp->TopLeftY = (float)VIDEO_POS_Y(r->pos);
   vp->Width    = (float)VIDEO_SCALE_W(r->dims);
   vp->Height   = (float)VIDEO_SCALE_H(r->dims);
   vp->MinDepth = 0.0f;
   vp->MaxDepth = 1.0f;
   sc->left     = VIDEO_POS_X(r->pos);
   sc->top      = VIDEO_POS_Y(r->pos);
   sc->right    = sc->left + (LONG)VIDEO_SCALE_W(r->dims);
   sc->bottom   = sc->top  + (LONG)VIDEO_SCALE_H(r->dims);
}

/* View @view of the frame over @dst, cut to @cut, as the stock chain
 * draws a copy of it: the same texels, sampled nearest when @nearest,
 * stopping at the view's edge as at a texture's. A preset view's last
 * pass may have bound its own stages before. */
static void d3d12_views_draw_direct(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, unsigned view,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      bool nearest)
{
   D3D12_VIEWPORT vp, vp_cut;
   D3D12_RECT sc_dst, sc;
   D3D12_GPU_VIRTUAL_ADDRESS cb;
   float rect[4], clamp[4];
   D3D12GraphicsCommandList cmd     = d3d12->queue.cmd;
   const video_views_map_t *map     = d3d12->views.map
      ? d3d12->views.map : &d->video_info->views;
   const struct retro_video_view *v = &map->views[view];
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
   if (!(cb = d3d12_views_cb(d3d12,
               video_views_turn_mvp(&d3d12->unit_mvp,
                  d->layout ? ((d->base_rot + d->layout->turn) & 3u) : d->base_rot),
               rect, clamp)))
      return;
   d3d12_views_vp(dst, &vp, &sc_dst);
   d3d12_views_vp(cut, &vp_cut, &sc);
   d3d12_views_bind(d3d12);
   cmd->lpVtbl->SetPipelineState(cmd, d3d12->views.blended
         ? d3d12->views.rect_alpha : d3d12->views.rect);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO, cb);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T, d->src);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
         d3d12->samplers[nearest ? RARCH_FILTER_NEAREST
         : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   cmd->lpVtbl->RSSetViewports(cmd, 1, &vp);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &sc);
   cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);
}

/* Draws @view over the whole of @r through @pipe, unrotated */
static void d3d12_views_quad(d3d12_video_t *d3d12, D3D12PipelineState pipe,
      D3D12_GPU_DESCRIPTOR_HANDLE view, D3D12_GPU_DESCRIPTOR_HANDLE sampler,
      const video_views_rect_t *r)
{
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   D3D12_GPU_VIRTUAL_ADDRESS cb = d3d12->views.cb_va + D3D12_VIEWS_QUAD_OFFSET;
   d3d12_views_vp(r, &vp, &sc);
   cmd->lpVtbl->SetPipelineState(cmd, pipe);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO, cb);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T, view);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
         sampler);
   cmd->lpVtbl->RSSetViewports(cmd, 1, &vp);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &sc);
   cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);
}

/* The root signature and quad every views draw uses */
static void d3d12_views_bind(d3d12_video_t *d3d12)
{
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   cmd->lpVtbl->SetGraphicsRootSignature(cmd, d3d12->desc.rootSignature);
   cmd->lpVtbl->IASetPrimitiveTopology(cmd,
         D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->frame.vbo_view);
}

/* The draws that follow at @alpha, by a constant blend the shaders' own
 * alpha takes no part in; at 255 not blended. */
static void d3d12_views_alpha(d3d12_video_t *d3d12, unsigned alpha)
{
   float factor[4];
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   d3d12->views.blended         = alpha < 255;
   if (!d3d12->views.blended)
      return;
   factor[0] = factor[1] = factor[2] = factor[3] = (float)alpha / 255.0f;
   cmd->lpVtbl->OMSetBlendFactor(cmd, factor);
}

/* @cut black at @alpha, for a blank inset: cleared, or darkened under a
 * quad whose colour the blend takes none of. The quad samples the
 * frame, not a pass's float target, whose NaN a zero factor would not
 * hide. */
static void d3d12_views_fill(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, const video_views_rect_t *cut,
      unsigned alpha)
{
   static const float clear[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   d3d12_views_vp(cut, &vp, &sc);
   if (alpha >= 255)
   {
      cmd->lpVtbl->ClearRenderTargetView(cmd, d->target, clear, 1, &sc);
      return;
   }
   d3d12_views_bind(d3d12);
   d3d12_views_quad(d3d12, d3d12->views.fill, d->src,
         d3d12->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE], cut);
}

/* A view's chain let go, with what d3d12_chain_clone gave it, once the
 * queue is past it. */
static void d3d12_views_chain_destroy(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c)
{
   d3d12_filter_chain_t *tpl = c->tpl;
   d3d12_chain_samplers_unref(d3d12, c);
   d3d12_chain_free(c, !c->whole);
   /* Retired behind its fence, or drained */
   d3d12_release_texture(NULL, &c->history[0]);
   d3d12_descriptor_heap_range_free(&d3d12->desc.srv_heap, c->tables,
         c->num_tables);
   Release(c->rtv_heap.handle);
   free(c->rtv_heap.map);
   free(c);
   d3d12_own_unref(d3d12, tpl);
}

/* A view's chain: @src's passes, referenced, and its lookup textures,
 * read where @src keeps them, with semantics that read this chain's own
 * values and textures - where @src's point into @src, these point at the
 * same place in the copy - and constant buffers, descriptor tables,
 * render targets and history of its own. The preset is @src's: its
 * parameters are the ones edited. An own chain's template is held, its
 * sampler tables read, and its passes reading sensors counted. NULL
 * when it can't be made. */
static d3d12_filter_chain_t *d3d12_chain_clone(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *src, bool viewer)
{
   unsigned i, j;
   const char *lo          = (const char*)src;
   const char *hi          = lo + sizeof(*src);
   unsigned passes         = src->shader_preset->passes;
   unsigned history = viewer && src->shader_preset->history_size
      ? src->shader_preset->history_size + 1 : 0;
   d3d12_filter_chain_t *c = (d3d12_filter_chain_t*)calloc(1,
         sizeof(*c) + history * 2 * sizeof(unsigned));
   if (!c)
      return NULL;
   gfx_media_history_ring_init(&c->history_ring, (unsigned*)(c + 1), history);
#define D3D12_REBASE(ptr) (((const char*)(ptr) >= lo && (const char*)(ptr) < hi) \
      ? (void*)((char*)c + ((const char*)(ptr) - lo)) : (void*)(ptr))

   c->shader_preset = src->shader_preset;
   c->lent          = src->lent;
   c->frame_rect    = src->frame_rect;
   c->output_size   = src->output_size;
   c->mvp_last_pass = src->mvp_last_pass;
   memcpy(c->luts, src->luts, sizeof(c->luts));

   c->rtv_heap.desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
   c->rtv_heap.desc.NumDescriptors = 2 * passes + 1;
   c->rtv_heap.desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
   d3d12_init_descriptor_heap(d3d12->device, &c->rtv_heap);
   /* A table a pass and a slot (D3D12_FRAMES) */
   c->tables     = d3d12_descriptor_heap_range_alloc(&d3d12->desc.srv_heap,
         D3D12_FRAMES * passes * SLANG_NUM_BINDINGS);
   c->num_tables = c->tables.ptr
      ? D3D12_FRAMES * passes * SLANG_NUM_BINDINGS : 0;
   if (!c->rtv_heap.handle || !c->rtv_heap.map || !c->tables.ptr)
      goto error;

   for (i = 0; i < passes; i++)
   {
      const d3d12_pass_t *sp = &src->pass[i];
      d3d12_pass_t *pass     = &c->pass[i];
      const pass_semantics_t *sem = viewer && sp->viewer_pipe
         ? &sp->viewer_semantics : &sp->semantics;
      pass->pipe             = viewer && sp->viewer_pipe ? sp->viewer_pipe : sp->pipe;
      pass->pipe->lpVtbl->AddRef(pass->pipe);
      /* None for the viewer's shaders: it draws no inset */
      if (sp->alpha_pipe && !(viewer && sp->viewer_pipe))
      {
         pass->alpha_pipe = sp->alpha_pipe;
         pass->alpha_pipe->lpVtbl->AddRef(pass->alpha_pipe);
      }
      pass->samplers         = sp->samplers;
      pass->samplers_nearest = sp->samplers_nearest;
      pass->textures.ptr     = c->tables.ptr - d3d12->desc.srv_heap.cpu.ptr
         + d3d12->desc.srv_heap.gpu.ptr
         + i * SLANG_NUM_BINDINGS * d3d12->desc.srv_heap.stride;
      pass->textures_alt.ptr = pass->textures.ptr
         + passes * SLANG_NUM_BINDINGS * d3d12->desc.srv_heap.stride;
      pass->rt.rt_view.ptr       = c->rtv_heap.cpu.ptr
         + 2 * i * c->rtv_heap.stride;
      pass->feedback.rt_view.ptr = pass->rt.rt_view.ptr + c->rtv_heap.stride;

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
               D3D12_REBASE(pass->semantics.textures[k].texture_data);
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
               u[k].data = viewer && u[k].data == (void*)&d3d12->mvp
                  ? (void*)&d3d12->unit_mvp : D3D12_REBASE(u[k].data);
            pass->semantics.cbuffers[j].uniforms = u;
         }
         if (sb->size)
         {
            /* The last pass's, with a slot for each draw */
            unsigned size = sb->size;
            d3d12_cb_create(d3d12->device, d3d12->cpu_write_heap,
                  &pass->buffer_view[j], (i == passes - 1)
                  ? D3D12_CHAIN_DRAWS * D3D12_CB_STRIDE(size) : size,
                  &pass->buffers[j]);
            if (!pass->buffers[j])
               goto error;
            pass->buffer_view[j].SizeInBytes = size;
         }
      }
   }
#undef D3D12_REBASE
   if (src->lent)
   {
      c->tpl = src;
      src->refs++;
      d3d12_sensor_readers_sync(c, &c->sensor_readers);
   }
   return c;

error:
   d3d12_views_chain_destroy(d3d12, c);
   return NULL;
}

/* Lets the views' chains from index @first on go behind the fence. One
 * that can't be remembered stays in its slot until the preset goes. */
static void d3d12_views_free_chains(d3d12_video_t *d3d12, unsigned first)
{
   unsigned i;
   for (i = first; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      struct d3d12_retired r;
      r.texture = NULL;
      r.object  = NULL;
      r.chain   = (d3d12_filter_chain_t*)d3d12->views.chains.preset[i];
      r.fence   = d3d12->queue.fenceValue + 1;
      r.slot    = 0;
      r.gen     = 0;
      if (!r.chain)
         continue;
      if (d3d12_retired_push(d3d12, &r))
         d3d12->views.chains.preset[i] = NULL;
      else if (!(d3d12->queue.handle && d3d12->queue.fence))
      {
         d3d12_views_chain_destroy(d3d12, r.chain);
         d3d12->views.chains.preset[i] = NULL;
      }
   }
}

/* A preset chain for each of views [0, count) that has none, copied
 * from the main chain: nothing is compiled or read again. */
static void d3d12_views_build_chains(d3d12_video_t *d3d12)
{
   unsigned i;
   for (i = 0; i < d3d12->views.chains.count; i++)
      if (     !d3d12->views.chains.preset[i]
            && !(d3d12->views.chains.preset[i] =
               d3d12_chain_clone(d3d12, &d3d12->filter, false)))
         break;
   d3d12->views.chains.preset_failed = i < d3d12->views.chains.count;
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* An own chain, of @slot's generation @gen, let go behind the fence;
 * false, kept, when it can't be remembered */
static bool d3d12_own_retire(d3d12_video_t *d3d12, d3d12_filter_chain_t *c,
      unsigned slot, int gen)
{
   struct d3d12_retired r;
   r.texture = NULL;
   r.object  = NULL;
   r.chain   = c;
   r.fence   = d3d12->queue.fenceValue + 1;
   r.slot    = slot;
   r.gen     = gen;
   if (d3d12_retired_push(d3d12, &r))
      return true;
   if (d3d12->queue.handle && d3d12->queue.fence)
      return false;
   d3d12_views_chain_destroy(d3d12, c);
   return true;
}

/* A clone never drawn, or a template, let go now */
static void d3d12_own_free(d3d12_video_t *d3d12, d3d12_filter_chain_t *c)
{
   if (c->tpl)
      d3d12_views_chain_destroy(d3d12, c);
   else
      d3d12_own_unref(d3d12, c);
}
#endif

/* Own chain @c's passes that set no filter sampled nearest with
 * @nearest: its template's second set of tables */
static void d3d12_own_filter(d3d12_video_t *d3d12, d3d12_filter_chain_t *c,
      bool nearest)
{
   unsigned k;
   c->nearest = nearest;
   for (k = 0; k < c->shader_preset->passes; k++)
      c->pass[k].samplers.ptr = d3d12_sampler_table_gpu(d3d12,
            c->tpl->samplers_held[nearest][k]);
}

/* Own chains, pending ones and the templates they come from */
static void d3d12_views_own_free(d3d12_video_t *d3d12)
{
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d12_vv_own_clear(d3d12, &d3d12->views.own, &d3d12->views.chains);
#endif
}

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
/* Whether @c's last pass writes HDR: a screen's file draws only where
 * the views are SDR */
static bool d3d12_own_writes_hdr(const d3d12_filter_chain_t *c)
{
   const pass_semantics_t *sem =
      &c->pass[c->shader_preset->passes - 1].semantics;
   enum glslang_format format  = glslang_hdr_output_encoding(
         c->shader_preset,
         sem->explicit_format ? sem->format : SLANG_FORMAT_UNKNOWN);
   return format == SLANG_FORMAT_R16G16B16A16_SFLOAT
      || format == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32;
}

/* The slots' templates' LUTs not yet uploaded, into this frame's list
 * ahead of the views' draws */
static void d3d12_own_luts_record(d3d12_video_t *d3d12)
{
   unsigned s, i;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
   {
      d3d12_filter_chain_t *c =
         (d3d12_filter_chain_t*)d3d12->views.own.tpl[s];
      for (i = 0; c && i < c->shader_preset->luts; i++)
         if (c->luts[i].dirty)
            d3d12_lut_record(d3d12, d3d12->queue.cmd, &c->luts[i]);
   }
}

/* Screen load @deferred's last step, on the video thread: its passes
 * into the template its slot's views are cloned from, the first clone
 * waiting for the view that wants it; or the generation failed */
static void d3d12_own_finalize(d3d12_video_t *d3d12,
      shader_load_deferred_t *deferred, d3d12_deferred_state_t *ds)
{
   d3d12_filter_chain_t *tpl = ds->tpl;
   ds->tpl                   = NULL;
   ds->shader_preset         = NULL;
   d3d12_deferred_install(ds, tpl, deferred->total_passes);
   d3d12_luts_install(d3d12, tpl, ds->luts);
   deferred->state           = d3d12_vv_own_finalize(d3d12,
         &d3d12->views.own, tpl, deferred->screen_slot, deferred->screen_gen,
         !d3d12_own_writes_hdr(tpl) && d3d12_chain_samplers(d3d12, tpl))
      ? SHADER_LOAD_DONE : SHADER_LOAD_FAILED;
}

/* The generations of own chains retired behind the fence, held */
static void d3d12_own_held(d3d12_video_t *d3d12,
      video_views_own_tally_t *tally)
{
   unsigned i;
   for (i = 0; i < d3d12->retired_count; i++)
      if (d3d12->retired[i].gen)
         d3d12_vv_own_hold(tally, d3d12->retired[i].slot,
               d3d12->retired[i].gen);
}
#endif

/* Where a software frame is, until the views say where it goes: a
 * buffer the GPU copies it out of, laid out as @layout with the frame at
 * @window, or with no buffer the frame in memory. */
struct d3d12_sw_src
{
   D3D12Resource                      buffer;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout;
   D3D12_BOX                          window;
   const void                        *frame;
   unsigned                           pitch;
};

static bool d3d12_texture_upload_buffer2(d3d12_video_t *d3d12,
      d3d12_texture_t *texture);

/* Before the CPU writes @texture's upload buffer again (a texture not
 * lent): true once the buffer is free of the copy last recorded from
 * it. With one frame in flight that copy is the last frame's, done at
 * a frame's top. With more, the texture's second buffer, made on first
 * use, takes the first's place while the first is still read; with
 * both still read, or no second, the copy is waited for when @wait,
 * else false and the write is to be dropped. */
static bool d3d12_texture_upload_turn(d3d12_video_t *d3d12,
      d3d12_texture_t *texture, bool wait)
{
   UINT64 done;
   if (     !d3d12 || !d3d12->queue.fence || texture->lent
         || texture->dirty || !texture->upload_fence)
      return true;
   done = d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence);
   if (done >= texture->upload_fence)
      return true;
   if (     d3d12->queue.depth > 1
         && d3d12_texture_upload_buffer2(d3d12, texture)
         && done >= texture->lend_fence[1])
   {
      /* lend_fence[k] is the last copy out of buffer k: the one in
       * flight goes second */
      D3D12Resource tmp       = texture->upload_buffer;
      texture->upload_buffer  = texture->upload_buffer2;
      texture->upload_buffer2 = tmp;
      texture->lend_fence[0]  = texture->lend_fence[1];
      texture->lend_fence[1]  = texture->upload_fence;
      return true;
   }
   if (!wait)
      return false;
   d3d12_fence_wait(d3d12, texture->upload_fence);
   return true;
}

/* The @w x @h texels of software frame @src at (x, y) into @texture,
 * which is their size */
static void d3d12_sw_upload(d3d12_video_t *d3d12, d3d12_texture_t *texture,
      const struct d3d12_sw_src *src, unsigned x, unsigned y, unsigned w,
      unsigned h)
{
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   if (src->buffer)
   {
      D3D12_BOX box  = src->window;
      box.left      += x;
      box.top       += y;
      box.right      = box.left + w;
      box.bottom     = box.top  + h;
      d3d12_upload_texture_from(cmd, texture, d3d12, src->buffer,
            &src->layout, &box);
      return;
   }
   /* GPU copies and lent framebuffers supply their own source. Only
    * a CPU push needs a staging buffer, once per destination slot. */
   if (!texture->upload_buffer)
   {
      d3d12_texture_upload_init(d3d12->device, texture);
      if (!texture->upload_buffer)
         return;
      /* An earlier external buffer's fence does not cover this one. */
      texture->upload_fence = 0;
   }
   if (d3d12_texture_upload_turn(d3d12, texture, true))
      d3d12_update_texture(w, h, src->pitch, d3d12->format,
            (const uint8_t*)src->frame + (size_t)y * src->pitch
            + (size_t)x * d3d12_frame_bpp(d3d12->format), texture);
   d3d12_upload_texture(cmd, texture, d3d12);
}

/* View @v's chain made ready: the view read where it lies in @src, or
 * for a @fresh frame its history made and turned, true when it is to be
 * copied out of @src, or written out of software frame @sw, into
 * history[0]. @vp_dims is the size its first placement is drawn at. */
static bool d3d12_views_chain_frame(d3d12_video_t *d3d12,
      d3d12_filter_chain_t *c, const struct retro_video_view *v,
      unsigned vp_dims, D3D12Resource src, unsigned src_dims,
      bool in_place, bool fresh)
{
   bool copy     = false;
   unsigned dims = VIDEO_SCALE_PACK(v->width, v->height);
   bool borrow = !in_place && c->media_owner
      && d3d12_media_pool_begin(c->media_owner);
   if (c->history_borrowed != borrow) c->history_made = false;
   c->history_borrowed = borrow;

   c->history_shared = !in_place && c->history_ring.count
         == (unsigned)d3d12_chain_history(c) + 1;
   if (in_place)
   {
      if (c->history_ring.count)
      {
         c->history_ring.valid = false;
         c->history_made = false;
      }
      c->frame_res = src;
#ifdef HAVE_SLANG
      slang_rect_values(c->frame_rect.values, dims,
            VIDEO_SCALE_PACK(v->x, v->y), src_dims);
#endif
   }
   else
   {
      c->frame_res = NULL;
      if (fresh)
      {
         unsigned k;
         unsigned n         = d3d12_chain_history(c) + 1;
         DXGI_FORMAT format = c == d3d12->media_shader_chain
            ? d3d12->media_shader_texture->desc.Format
            : d3d12->filter.history[0].desc.Format;
         if (     !c->history_made
               || !c->history[0].handle
               || c->history[0].desc.Width  != v->width
               || c->history[0].desc.Height != v->height
               || c->history[0].desc.Format != format)
         {
            for (k = 0; k < n; k++)
            {
               d3d12_release_texture(d3d12, &c->history[k]);
               memset(&c->history[k], 0, sizeof(c->history[k]));
               c->history[k].desc.Width  = v->width;
               c->history[k].desc.Height = v->height;
               c->history[k].desc.Format = format;
               c->history[k].srv_mapping = c == d3d12->media_shader_chain
                  ? d3d12->media_shader_texture->srv_mapping
                  : d3d12->filter.history[0].srv_mapping;
               c->history[k].srv_heap    = &d3d12->desc.srv_heap;
               c->history[k].media_storage_only = true;
               d3d12_init_texture(d3d12->device, &c->history[k]);
            }
            if (c->history_shared)
               gfx_media_history_ring_init(&c->history_ring,
                     c->history_ring.order, n);
            c->history_made = true;
            if (c->media_history) c->media_history->copies = 0;
         }
         else if (n > 1 && !c->history_shared)
         {
            d3d12_texture_t tmp = c->history[n - 1];
            for (k = n - 1; k > 0; k--)
               c->history[k] = c->history[k - 1];
            c->history[0] = tmp;
         }
         if (c != d3d12->media_shader_chain)
            d3d12_frame_remap(d3d12, &c->history[0],
               d3d12->filter.history[0].srv_mapping == D3D12_FRAME_MAPPING_2101010);
         if (c->history_shared)
         {
            bool repeated = c->history_ring.valid
                  && !gfx_media_history_needed(c->media_history, 1);
            unsigned mapping = d3d12->media_shader_texture->srv_mapping;
            unsigned previous = c->history[c->history_ring.latest].srv_mapping;
            if (repeated && (previous ? previous : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING)
                  != (mapping ? mapping : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING))
            {
               repeated = false;
               if (c->media_history) c->media_history->copies = 0;
            }
            c->history_slot = gfx_media_history_ring_target(&c->history_ring, repeated);
            if (c->history[c->history_slot].handle)
            {
               if (repeated)
                  gfx_media_history_ring_advance(&c->history_ring, c->history_slot);
               else
               {
                  if (borrow)
                  {
                     d3d12_texture_t *h = &c->history[c->history_slot];
                     d3d12_media_version_t *version = c->media_owner->media_version;
                     d3d12_release_texture(d3d12, h);
                     *h = version->texture;
                     h->media_version = version;
                     version->refs++;
                     gfx_media_history_written(c->media_history);
                     gfx_media_history_ring_advance(&c->history_ring, c->history_slot);
                  }
                  else
                  {
                     c->history[c->history_slot].srv_mapping = mapping;
                     copy = true;
                  }
               }
            }
            else
            {
               c->history_made = false;
               if (c->media_history) c->media_history->copies = 0;
            }
         }
         else
            copy = c->history[0].handle != NULL
               && gfx_media_history_needed(c->media_history, n);
      }
#ifdef HAVE_SLANG
      slang_rect_values(c->frame_rect.values, dims, 0, dims);
#endif
   }

   if (     c->rt_frame_dims != dims || c->rt_vp_dims != vp_dims
         || (c->rt_rot & 1u) != (c->rot & 1u))
   {
      struct video_viewport vp;
      vp.pos           = 0;
      vp.dims          = vp_dims;
      vp.full_dims     = 0;
      d3d12_chain_init_render_targets(d3d12, c, v->width, v->height, &vp);
      c->rt_frame_dims = dims;
      c->rt_vp_dims    = vp_dims;
      c->rt_rot        = c->rot;
   }
   c->output_size.x = VIDEO_SCALE_W(vp_dims);
   c->output_size.y = VIDEO_SCALE_H(vp_dims);
   c->output_size.z = 1.0f / VIDEO_SCALE_W(vp_dims);
   c->output_size.w = 1.0f / VIDEO_SCALE_H(vp_dims);
   return copy;
}

/* A placement through its view's chain: its last pass drawn into the
 * placement, or the render target it drew into placed there */
static void d3d12_views_draw_pass(d3d12_video_t *d3d12,
      const struct d3d12_views_draw *d, d3d12_filter_chain_t *c,
      const video_views_rect_t *dst, const video_views_rect_t *cut,
      unsigned turn)
{
   D3D12_RECT sc_dst, sc;
   D3D12_VIEWPORT vp, vp_cut;
   const math_matrix_4x4 *mvp = video_views_turn_mvp(&d3d12->unit_mvp, turn);
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;

   if (c->final)
   {
      static const float whole[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
      float clamp[4];
      D3D12_GPU_VIRTUAL_ADDRESS cb;
      float tw = (float)c->final->desc.Width;
      float th = (float)c->final->desc.Height;
      clamp[0] = 0.5f / tw;
      clamp[1] = 0.5f / th;
      clamp[2] = 1.0f - 0.5f / tw;
      clamp[3] = 1.0f - 0.5f / th;
      if (!(cb = d3d12_views_cb(d3d12, mvp, whole, clamp)))
         return;
      d3d12_views_bind(d3d12);
      cmd->lpVtbl->SetPipelineState(cmd, d3d12->views.blended
            ? d3d12->views.rect_alpha : d3d12->views.rect);
      cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO, cb);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
            c->final->gpu_descriptor[0]);
      /* an own chain's in its view's filter */
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
            d3d12->samplers[!c->lent ? RARCH_FILTER_UNSPEC
            : c->nearest ? RARCH_FILTER_NEAREST
            : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE]);
   }
   else
   {
      /* This placement's OutputSize and FinalViewportSize, for this
       * draw only: the passes ran sized for the first placement */
      d3d12_pass_t *last       = &c->pass[c->shader_preset->passes - 1];
      float4_t out_size        = last->rt.size_data;
      float4_t vp_size         = c->output_size;
      math_matrix_4x4 old_mvp  = c->mvp_last_pass;
      bool turned              = c != d3d12->media_shader_chain
            && (turn & 1u);
      if (c->draws >= D3D12_CHAIN_DRAWS)
         return;
      c->output_size.x         = (float)VIDEO_SCALE_W(dst->dims);
      c->output_size.y         = (float)VIDEO_SCALE_H(dst->dims);
      c->output_size.z         = 1.0f / c->output_size.x;
      c->output_size.w         = 1.0f / c->output_size.y;
      last->rt.size_data.x     = turned ? c->output_size.y : c->output_size.x;
      last->rt.size_data.y     = turned ? c->output_size.x : c->output_size.y;
      last->rt.size_data.z     = 1.0f / last->rt.size_data.x;
      last->rt.size_data.w     = 1.0f / last->rt.size_data.y;
      c->mvp_last_pass         = *mvp;
      d3d12_views_bind(d3d12);
      cmd->lpVtbl->SetGraphicsRootSignature(cmd,
            d3d12->desc.sl_rootSignature);
      d3d12_chain_bind_pass(d3d12, c, c->shader_preset->passes - 1,
            c->frame_res, c->draws++);
      c->mvp_last_pass         = old_mvp;
      last->rt.size_data       = out_size;
      c->output_size           = vp_size;
      if (d3d12->views.blended && last->alpha_pipe)
         cmd->lpVtbl->SetPipelineState(cmd, last->alpha_pipe);
   }
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &d->target, FALSE, NULL);
   d3d12_views_vp(dst, &vp, &sc_dst);
   d3d12_views_vp(cut, &vp_cut, &sc);
   cmd->lpVtbl->RSSetViewports(cmd, 1, &vp);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &sc);
   cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);
}

static bool d3d12_view_reads_in_place(const d3d12_filter_chain_t *c)
{
   unsigned k;
   if (d3d12_chain_history(c))
      return false;
   for (k = 0; k < c->shader_preset->passes; k++)
      if (!c->pass[k].semantics.frame_in_place)
         return false;
   return true;
}

/* Whether this frame draws its views, with each drawn view's chain
 * picked and the rectangle its first placement takes; in *blend whether
 * they draw into the canvas, in *direct the views, a bit a view, drawn
 * straight from the frame (the stock chain's), in *in_place whether the
 * other views' chains read each view where it lies in the frame, and in
 * *copies whether they take copies of theirs instead. @hdr: the views
 * are read in the HDR encoding of the main preset, which only its
 * chains write; a map with a screen drawn otherwise is drawn whole. */
static bool d3d12_views_setup(d3d12_video_t *d3d12,
      const video_frame_info_t *video_info, const void *frame, bool hdr,
      bool *blend, unsigned *direct, bool *in_place, bool *copies,
      d3d12_filter_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks)
{
   unsigned i;
   bool views;
   const video_views_map_t *map       = &video_info->views;
   unsigned chained                   = 0;
   const video_views_layout_t *layout = &video_info->views_layout;
   bool offscreen = video_info->views.num_views && layout->offscreen;
   bool stock     = !video_info->shader_active
      || !d3d12->filter.shader_preset || !d3d12->filter.shader_preset->passes;

   d3d12->views.map = NULL;
#ifdef HAVE_TEMPORAL_UPSCALER
   if (     video_info->views.num_views
         && d3d12->ngx_in_dims
         && d3d12->ngx_in_dims != d3d12->ngx_out.dims
         && d3d12->ngx_out.texture
         && d3d12->views.frame_dims == d3d12->ngx_out.dims)
   {
      video_views_snapshot(&video_info->views, d3d12->ngx_in_dims,
            d3d12->ngx_out.dims, &d3d12->views.scaled);
      d3d12->views.map = &d3d12->views.scaled;
      map              = d3d12->views.map;
   }
#endif

   /* The frame's slot's constants, from its first */
   d3d12->views.cb_next = d3d12->queue.slot * D3D12_VIEWS_CB_SLOTS;
   d3d12->bloom.next = d3d12->queue.slot * D3D12_BLOOM_CB_SLOTS;
   /* A target made for another format is made again. */
   if (     d3d12->views.format
         && d3d12->views.format != d3d12_views_format(d3d12))
   {
      d3d12_vv_target_drop(d3d12, &d3d12->views.canvas_target,
            &d3d12->views.canvas);
      d3d12_vv_target_drop(d3d12, &d3d12->views.ui_target,
            &d3d12->views.ui);
   }
   /* Without a preset every view is drawn from the frame alike */
   hdr = hdr && !stock;
   views = map->num_views
      && d3d12_views_allowed(d3d12)
      && !(hdr && ((video_info->views.unshaded | video_info->views.own)
            & ~(video_info->views.left_out | video_info->views.blank)))
      && d3d12_views_init(d3d12);
   /* Anaglyph and interlaced draw both eyes into the canvas, or without
    * one only the left eye's area into the window. */
   *blend = views && offscreen
      && d3d12_vv_target_ensure(d3d12, &d3d12->views.canvas_target,
            &d3d12->views.canvas, layout->canvas_dims);
   /* A real frame without the blend modes frees the canvas. */
   if (frame && !offscreen)
      d3d12_vv_target_drop(d3d12, &d3d12->views.canvas_target,
            &d3d12->views.canvas);
   /* A rolling scanline is drawn by the frame's own draw. */
   views = views
      && !(video_info->shader_subframes > 1 && video_info->scan_subframes)
      && video_views_fit_frame(map,
            d3d12->views.frame_dims);
   if (views && !stock)
      d3d12_views_build_chains(d3d12);
   views = views
      && d3d12_vv_pick_chains(d3d12, &d3d12->views.chains,
            map, layout, stock, *blend || !layout->offscreen,
            *blend ? layout->canvas_dims : video_info->dims, chains, rects,
            picks);
   *blend    = views && *blend;
   *direct   = views ? picks->stocked : 0;
   for (i = 0; views && i < video_info->views.num_views; i++)
      if (chains[i] && !(*direct & (1u << i)))
         chained |= 1u << i;
   /* Chains keeping no history whose passes all read the frame where it
    * lies read each view there too: no copy. */
   *in_place = chained != 0;
   for (i = 0; *in_place && i < video_info->views.num_views; i++)
      if (     (chained & (1u << i))
            && !d3d12_view_reads_in_place(chains[i]))
         *in_place = false;
   *copies = chained && !*in_place;
   if (*direct && !d3d12->views.direct_seen)
   {
      d3d12->views.direct_seen = true;
      RARCH_LOG("[D3D12] Views drawn straight from the frame.\n");
   }
   if (*in_place && !d3d12->views.in_place_seen)
   {
      d3d12->views.in_place_seen = true;
      RARCH_LOG("[D3D12] Views' presets read the frame where it lies.\n");
   }
   return views;
}

/* What each views draw of a frame reads: the frame in @res, readable,
 * through @view; and for chains, a @fresh frame's view written straight
 * out of software frame @sw or else a new copy of it, unless they read
 * it @in_place; whether the game's views take the stock chain (@stock) */
struct d3d12_views_src
{
   uint64_t frame_count;
   D3D12Resource res;
   D3D12_GPU_DESCRIPTOR_HANDLE view;
   const struct d3d12_sw_src *sw;
   unsigned direct;
   bool stock;
   bool in_place;
   bool fresh;
   bool one_subframe;
};

/* Draws @layout's views of @src into @rtv, sized @dims, or with @blend
 * into @canvas, whose halves one pass then blends into @rtv: those in
 * @src's direct, a bit a view, straight from the frame, the others each
 * through its chain in @chains, whose passes are drawn first. */
static void d3d12_views_render(d3d12_video_t *d3d12,
      const video_frame_info_t *video_info,
      const video_views_layout_t *layout, unsigned dims,
      const d3d12_texture_t *canvas, d3d12_filter_chain_t **chains,
      const video_views_picks_t *picks,
      const video_views_rect_t *rects, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
      bool blend, const struct d3d12_views_src *src)
{
   static const float clear[4]        = { 0.0f, 0.0f, 0.0f, 0.0f };
   unsigned i;
   unsigned base_rot                  = d3d12_base_rot(d3d12);
   struct d3d12_views_draw d;
   bool copies[RETRO_VIDEO_VIEWS_MAX];
   bool copy                          = false;
   bool bound                         = false;
   D3D12GraphicsCommandList cmd       = d3d12->queue.cmd;
   D3D12Resource src_res              = src->res;
   const struct d3d12_sw_src *sw      = src->sw;
   const video_views_map_t *map       = d3d12->views.map
      ? d3d12->views.map : &video_info->views;
   unsigned direct                    = src->direct;

   for (i = 0; i < map->num_views; i++)
   {
      if (!chains[i] || (direct & (1u << i)))
         copies[i] = false;
      else
      {
         chains[i]->rot = (uint8_t)((base_rot + layout->turn) & 3u);
         copies[i] = d3d12_views_chain_frame(d3d12, chains[i],
               &map->views[i], rects[i].dims, src_res,
               d3d12->views.src_dims,
               /* A borrowed frame remains readable even when another
                * view needs history. Check this window's actual chain. */
               d3d12->hw_direct.current
                  ? d3d12_view_reads_in_place(chains[i]) : src->in_place,
               src->fresh);
      }
      copy     |= copies[i];
   }
   /* Each view written straight in: the frame is not copied */
   if (copy && sw)
   {
      copy = false;
      for (i = 0; i < map->num_views; i++)
      {
         const struct retro_video_view *v = &map->views[i];
         if (copies[i])
            d3d12_sw_upload(d3d12, &chains[i]->history[0], sw, v->x, v->y,
                  v->width, v->height);
      }
   }
   /* Each view copied out of the frame, readable again after */
   if (copy)
   {
      D3D12_RESOURCE_TRANSITION(cmd, src_res,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
      for (i = 0; i < map->num_views; i++)
      {
         D3D12_BOX box;
         D3D12_TEXTURE_COPY_LOCATION from, to;
         const struct retro_video_view *v = &map->views[i];
         if (!copies[i])
            continue;
         box.left              = v->x;
         box.top               = v->y;
         box.front             = 0;
         box.right             = v->x + v->width;
         box.bottom            = v->y + v->height;
         box.back              = 1;
         from.pResource        = src_res;
         from.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
         from.SubresourceIndex = 0;
         to.pResource          = chains[i]->history[0].handle;
         to.Type               = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
         to.SubresourceIndex   = 0;
         D3D12_RESOURCE_TRANSITION(cmd, to.pResource,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
               D3D12_RESOURCE_STATE_COPY_DEST);
         cmd->lpVtbl->CopyTextureRegion(cmd, &to, 0, 0, 0, &from, &box);
         D3D12_RESOURCE_TRANSITION(cmd, to.pResource,
               D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      }
      D3D12_RESOURCE_TRANSITION(cmd, src_res,
            D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   }
   for (i = 0; i < video_info->views.num_views; i++)
   {
      d3d12_filter_chain_t *c = chains[i];
      if (!c || (direct & (1u << i)))
         continue;
      if (!bound)
      {
         d3d12_views_bind(d3d12);
         cmd->lpVtbl->SetGraphicsRootSignature(cmd,
               d3d12->desc.sl_rootSignature);
         bound = true;
      }
      if (c->lent)
         d3d12_own_filter(d3d12, c, (picks->nearest & (1u << i)) != 0);
      d3d12_chain_frame(d3d12, c, video_info, src->frame_count,
            src->one_subframe);
      c->final = d3d12_chain_render(d3d12, c, c->frame_res, NULL);
   }

   d.video_info = video_info;
   d.layout     = layout;
   d.target     = blend ? canvas->rt_view : rtv;
   d.src        = src->view;
   d.src_dims   = d3d12->views.src_dims;
   d.base_rot   = base_rot;
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &d.target, FALSE, NULL);
   if (blend)
      cmd->lpVtbl->ClearRenderTargetView(cmd, d.target, clear, 0, NULL);
   d3d12_vv_draw_placements(d3d12, &d, layout, chains,
         blend || !layout->offscreen,
         blend ? layout->canvas_dims : dims, picks, direct);

   if (blend)
   {
      video_views_rect_t whole;
      whole.pos  = 0;
      whole.dims = dims;
      D3D12_RESOURCE_TRANSITION(cmd, canvas->handle,
            D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &rtv, FALSE, NULL);
      d3d12_views_bind(d3d12);
      d3d12_views_quad(d3d12,
            (layout->stereo_mode == VIDEO_STEREO_MODE_INTERLACED)
            ? d3d12->views.interlaced : d3d12->views.anaglyph,
            canvas->gpu_descriptor[0],
            d3d12->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE], &whole);
      D3D12_RESOURCE_TRANSITION(cmd, canvas->handle,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_RENDER_TARGET);
   }
}

/* Moves UI drawing into the UI layer, laid out at one eye's size */
static void d3d12_views_ui_begin(d3d12_video_t *d3d12,
      video_frame_info_t *video_info)
{
   static const float clear[4]        = { 0.0f, 0.0f, 0.0f, 0.0f };
   D3D12GraphicsCommandList cmd       = d3d12->queue.cmd;
   const video_views_layout_t *layout = &video_info->views_layout;
   unsigned w                         = VIDEO_SCALE_W(layout->ui_dims);
   unsigned h                         = VIDEO_SCALE_H(layout->ui_dims);

   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &d3d12->views.ui.rt_view,
         FALSE, NULL);
   cmd->lpVtbl->ClearRenderTargetView(cmd, d3d12->views.ui.rt_view, clear,
         0, NULL);

   /* Menus and widgets size from video_info->dims, fonts from the
    * chain's viewport and vp.full_dims. */
   video_views_ui_enter(&d3d12->views.saved, &video_info->dims,
         &d3d12->vp.full_dims, layout->ui_dims);
   d3d12->views.saved_viewport       = d3d12->chain.viewport;
   d3d12->views.saved_scissor        = d3d12->chain.scissorRect;
   d3d12->chain.viewport.TopLeftX    = 0.0f;
   d3d12->chain.viewport.TopLeftY    = 0.0f;
   d3d12->chain.viewport.Width       = (float)w;
   d3d12->chain.viewport.Height      = (float)h;
   d3d12->chain.scissorRect.left     = 0;
   d3d12->chain.scissorRect.top      = 0;
   d3d12->chain.scissorRect.right    = (LONG)w;
   d3d12->chain.scissorRect.bottom   = (LONG)h;
   cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
}

/* Back onto @rtv, and the UI layer into each eye's area. It was drawn
 * over transparent black with the alpha the SDR pipes keep, so it is
 * premultiplied. */
static void d3d12_views_ui_end(d3d12_video_t *d3d12,
      video_frame_info_t *video_info, D3D12_CPU_DESCRIPTOR_HANDLE rtv)
{
   unsigned a;
   D3D12GraphicsCommandList cmd       = d3d12->queue.cmd;
   const video_views_layout_t *layout = &video_info->views_layout;
   /* Only full side by side places it unscaled. */
   D3D12_GPU_DESCRIPTOR_HANDLE sampler = d3d12->samplers[
      (layout->stereo_mode == VIDEO_STEREO_MODE_SBS_FULL)
      ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];

   d3d12->chain.viewport    = d3d12->views.saved_viewport;
   d3d12->chain.scissorRect = d3d12->views.saved_scissor;
   video_views_ui_leave(&d3d12->views.saved, &video_info->dims,
         &d3d12->vp.full_dims);

   D3D12_RESOURCE_TRANSITION(cmd, d3d12->views.ui.handle,
         D3D12_RESOURCE_STATE_RENDER_TARGET,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &rtv, FALSE, NULL);
   d3d12_views_bind(d3d12);
   for (a = 0; a < layout->num_areas; a++)
      d3d12_views_quad(d3d12, d3d12->views.layer,
            d3d12->views.ui.gpu_descriptor[0], sampler, &layout->areas[a]);
   D3D12_RESOURCE_TRANSITION(cmd, d3d12->views.ui.handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_RENDER_TARGET);
   cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
}

static void d3d12_set_view_count(void *data, unsigned count)
{
   unsigned i;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12)
      return;
   d3d12->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   for (i = d3d12->views.chains.count; i < RETRO_VIDEO_VIEWS_MAX; i++)
      d3d12->views.chains.stock[i] = NULL;
   d3d12_views_free_chains(d3d12, d3d12->views.chains.count);
}

/* The frame that first draws a view copies its chain: nothing to load */
static bool d3d12_grow_view_count(void *data, unsigned count)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12)
      return false;
   d3d12->views.chains.count = MIN(count, RETRO_VIDEO_VIEWS_MAX);
   return true;
}

static void d3d12_sprites_begin(d3d12_video_t *d3d12)
{
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   cmd->lpVtbl->SetGraphicsRootSignature(cmd, d3d12->desc.rootSignature);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot));
#ifdef HAVE_DXGI_HDR
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_PC,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot)
            + D3D12_HDR_SPRITE_OFFSET);
#endif
   cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
#ifdef HAVE_DXGI_HDR
   d3d12->sprites.pipe = d3d12_rt_pipe(d3d12, d3d12->sprites.pipe_noblend,
         d3d12->sprites.pipe_noblend_hdr, d3d12->sprites.pipe_noblend_f16);
#else
   d3d12->sprites.pipe = d3d12->sprites.pipe_noblend;
#endif
   cmd->lpVtbl->SetPipelineState(cmd, (D3D12PipelineState)d3d12->sprites.pipe);
   cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_POINTLIST);

   d3d12->flags |= D3D12_ST_FLAG_SPRITES_ENABLE;
}

#ifdef HAVE_MENU
static void d3d12_menu_texture_draw(d3d12_video_t *d3d12)
{
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   if (    (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE)
         && d3d12->menu.texture.handle)
   {
      if (d3d12->menu.texture.dirty)
         d3d12_menu_upload(cmd, d3d12);
#ifdef HAVE_DXGI_HDR
      if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
         cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
               d3d12->pipes[VIDEO_SHADER_STOCK_BLEND],
               d3d12->pipes[VIDEO_SHADER_STOCK_BLEND_HDR],
               d3d12->sprites.pipe_stock_blend_f16));
      else
#endif
         cmd->lpVtbl->SetPipelineState(cmd, d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);

      cmd->lpVtbl->SetGraphicsRootConstantBufferView(
            cmd, ROOT_ID_UBO, d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot));

      if (d3d12->flags & D3D12_ST_FLAG_MENU_FULLSCREEN)
      {
         cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
         cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
      }
      else if (d3d12->views.active)
      {
         /* d3d12->vp is the whole window while views draw, so fit the
          * menu to this pass's target here. */
         struct video_viewport vp;
         D3D12_VIEWPORT menu_vp;
         D3D12_RECT menu_sc;
         vp.full_dims     = VIDEO_SCALE_PACK(
               (unsigned)d3d12->chain.viewport.Width,
               (unsigned)d3d12->chain.viewport.Height);
         video_driver_update_viewport(&vp, false,
               (d3d12->flags & D3D12_ST_FLAG_KEEP_ASPECT) ? true : false,
               false);
         menu_vp.TopLeftX = (float)VIDEO_POS_X(vp.pos);
         menu_vp.TopLeftY = (float)VIDEO_POS_Y(vp.pos);
         menu_vp.Width    = (float)VIDEO_SCALE_W(vp.dims);
         menu_vp.Height   = (float)VIDEO_SCALE_H(vp.dims);
         menu_vp.MinDepth = 0.0f;
         menu_vp.MaxDepth = 1.0f;
         menu_sc.left     = VIDEO_POS_X(vp.pos);
         menu_sc.top      = VIDEO_POS_Y(vp.pos);
         menu_sc.right    = menu_sc.left + (LONG)VIDEO_SCALE_W(vp.dims);
         menu_sc.bottom   = menu_sc.top  + (LONG)VIDEO_SCALE_H(vp.dims);
         cmd->lpVtbl->RSSetViewports(cmd, 1, &menu_vp);
         cmd->lpVtbl->RSSetScissorRects(cmd, 1, &menu_sc);
      }
      else
      {
         cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->frame.viewport);
         cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->frame.scissorRect);
      }

      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
            d3d12->menu.texture.gpu_descriptor[0]);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
            d3d12->menu.texture.sampler);
      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->menu.vbo_view);
      cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
      cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);
      d3d12_sprites_begin(d3d12);
      cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
   }
}
#endif

static bool d3d12_gfx_frame_body(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info);

#ifdef HAVE_DXGI_HDR
/* Match the source encoding used by the main HDR pass. */
static unsigned d3d12_views_content(const d3d12_video_t *d3d12,
      bool shader_active)
{
   enum glslang_format fmt;
   bool linear_scrgb = false;
   if (!(d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE))
      return D3D12_VIEWS_CONTENT_SDR;
   fmt = d3d12_hdr_content_format(d3d12, shader_active, &linear_scrgb);
   if (fmt == SLANG_FORMAT_A2B10G10R10_UNORM_PACK32)
      return D3D12_VIEWS_CONTENT_PQ;
   if (fmt == SLANG_FORMAT_R16G16B16A16_SFLOAT)
      return (linear_scrgb
            || d3d12->chain.bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16)
         ? D3D12_VIEWS_CONTENT_LINEAR : D3D12_VIEWS_CONTENT_PQ;
   return D3D12_VIEWS_CONTENT_SDR;
}
#endif

#ifdef D3D12_WINDOWS
/* Events a frame takes from the windows */
#define D3D12_WINDOW_EVENTS 8

/* @win's buffers and swapchain let go of: behind the frame being
 * recorded, which may draw into them, with @retire; at once otherwise,
 * the queue drained */
static void d3d12_window_buffers_drop(d3d12_video_t *d3d12,
      struct d3d12_window *win, bool retire)
{
   unsigned i;
   for (i = 0; i < D3D12_WINDOW_BUFFERS; i++)
   {
      if (retire && win->buffers[i])
         d3d12_retire(d3d12, NULL, (IUnknown*)win->buffers[i],
               d3d12->queue.fenceValue + 1);
      else
         Release(win->buffers[i]);
      win->buffers[i] = NULL;
   }
}

/* Window @w let go: its canvas, buffers and swapchain behind the frame,
 * then the window, which @keep leaves up for the next driver, and input
 * stops mapping into it */
static void d3d12_window_retire(d3d12_video_t *d3d12, unsigned w,
      bool keep)
{
   struct d3d12_window *win = &d3d12->windows.win[w];
   d3d12_vv_target_drop(d3d12, &win->canvas_target, &win->canvas);
#ifdef HAVE_DXGI_HDR
   d3d12_vv_target_drop(d3d12, &win->hdr_source_target, &win->hdr_source);
   if (win->hdr_pipe)
      d3d12_retire(d3d12, NULL, (IUnknown*)win->hdr_pipe,
            d3d12->queue.fenceValue + 1);
   video_driver_set_hdr_window_outcome(w, 0);
#endif
   d3d12_window_buffers_drop(d3d12, win, true);
   if (win->swap_chain)
      d3d12_retire(d3d12, NULL, (IUnknown*)win->swap_chain,
            d3d12->queue.fenceValue + 1);
   /* Its descriptors were taken as each list was recorded */
   Release(win->rtv_heap.handle);
   free(win->rtv_heap.map);
   if (keep)
      win32_video_window_keep(d3d12, &win->native);
   else
      win32_video_window_destroy(d3d12, &win->native);
   video_driver_publish_window_layout(w, 0, 0, NULL, NULL, 0, 0);
   memset(win, 0, sizeof(*win));
   d3d12->windows.held.live &= ~(1u << w);
}

/* At teardown, the queue drained: each window kept as last drawn, and
 * any left over gone */
static void d3d12_windows_free(d3d12_video_t *d3d12)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (d3d12->windows.held.live & (1u << w))
         d3d12_window_retire(d3d12, w, true);
   win32_video_windows_free(d3d12, win32_video_window_destroy);
}

/* @win's swapchain format: its HDR mode's, else for an encoded window
 * 8-bit SDR, else the views' own, which they draw straight in */
static DXGI_FORMAT d3d12_window_format(const d3d12_video_t *d3d12,
      const struct d3d12_window *win)
{
#ifdef HAVE_DXGI_HDR
   if (win->hdr_made == 2)
      return DXGI_FORMAT_R16G16B16A16_FLOAT;
   if (win->hdr_made == 1)
      return DXGI_FORMAT_R10G10B10A2_UNORM;
   if (win->hdr_flags & D3D12_WINDOW_HDR_ENCODED)
      return DXGI_FORMAT_R8G8B8A8_UNORM;
#endif
   return d3d12_views_format(d3d12);
}

#ifdef HAVE_DXGI_HDR
/* Window @w's HDR mode for this frame, by its display's setting and
 * whether that display is in HDR (asked of its output once it is made,
 * moved or its settings change), and its outcome published where it
 * changed. */
static void d3d12_window_hdr_pick(d3d12_video_t *d3d12,
      const video_windows_frame_t *f, unsigned w, unsigned content)
{
   unsigned word, made;
   struct d3d12_window *win = &d3d12->windows.win[w];
   unsigned asked           = video_windows_held_hdr_values(f,
         &d3d12->windows.held, w)->mode;
   bool colour, output;
   /* Asked of its swapchain only here, not each frame */
   if (win->hdr_flags & D3D12_WINDOW_HDR_CHECK)
   {
      float peak = 0.0f;
      if (dxgi_swapchain_has_color_space(win->swap_chain))
         win->hdr_flags |=  D3D12_WINDOW_HDR_COLOUR;
      else
         win->hdr_flags &= ~D3D12_WINDOW_HDR_COLOUR;
      if (     (win->hdr_flags & D3D12_WINDOW_HDR_COLOUR)
            && dxgi_swapchain_output_hdr(win->swap_chain, &peak))
         win->hdr_flags |=  D3D12_WINDOW_HDR_OUTPUT;
      else
         win->hdr_flags &= ~D3D12_WINDOW_HDR_OUTPUT;
      win->hdr_peak_nits  = peak;
      win->hdr_flags     &= ~D3D12_WINDOW_HDR_CHECK;
      win->hdr_flags     |=  D3D12_WINDOW_HDR_SEND;
   }
   colour = (win->hdr_flags & D3D12_WINDOW_HDR_COLOUR) != 0;
   output = colour && (win->hdr_flags & D3D12_WINDOW_HDR_OUTPUT);
   if (asked > 2)
      asked = 0;
   made = 0;
   if (asked && output)
      made = asked;
   if (made != win->hdr_made)
   {
      win->hdr_made   = (uint8_t)made;
      win->hdr_flags |= D3D12_WINDOW_HDR_SEND;
   }
   /* Drawn through the HDR pass, but for content that pass would copy
    * as it is into a buffer of the views' own format: then the views
    * draw straight into the buffer, with no source and no pass */
   if (     (made == 1 && content == D3D12_VIEWS_CONTENT_PQ
               && d3d12_views_format(d3d12)
                  == DXGI_FORMAT_R10G10B10A2_UNORM)
         || (made == 2 && content == D3D12_VIEWS_CONTENT_LINEAR
               && d3d12_views_format(d3d12)
                  == DXGI_FORMAT_R16G16B16A16_FLOAT))
      win->hdr_flags &= ~D3D12_WINDOW_HDR_ENCODED;
   else if (made || (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE))
      win->hdr_flags |=  D3D12_WINDOW_HDR_ENCODED;
   else
      win->hdr_flags &= ~D3D12_WINDOW_HDR_ENCODED;
   word = video_hdr_outcome_on(video_hdr_outcome_table(made, asked,
            output ? 1 : 0,
            output ? 2 : 0,
              !colour ? VIDEO_HDR_REASON_NOT_SUPPORTED
            : !output ? VIDEO_HDR_REASON_DISPLAY_SDR
            : VIDEO_HDR_REASON_NONE),
         video_windows_held_ordinal(f, &d3d12->windows.held, w));
   if (word != win->hdr_outcome)
   {
      win->hdr_outcome = word;
      video_driver_set_hdr_window_outcome(w, word);
   }
}

/* @win's colour space and HDR10 metadata, once its buffers are in its
 * mode's format */
static void d3d12_window_hdr_send(d3d12_video_t *d3d12,
      const video_frame_info_t *video_info, struct d3d12_window *win)
{
   if (!(win->hdr_flags & D3D12_WINDOW_HDR_SEND))
      return;
   win->hdr_flags &= ~D3D12_WINDOW_HDR_SEND;
   dxgi_swapchain_color_space(win->swap_chain, &win->color_space,
           (win->hdr_made == 1) ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
         : (win->hdr_made == 2) ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
         : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
   dxgi_set_hdr_metadata(win->swap_chain, win->hdr_made != 0,
           (win->hdr_made == 1) ? DXGI_SWAPCHAIN_BIT_DEPTH_10
         : (win->hdr_made == 2) ? DXGI_SWAPCHAIN_BIT_DEPTH_16
         : DXGI_SWAPCHAIN_BIT_DEPTH_8,
         win->color_space, d3d12->hdr.max_output_nits,
         d3d12->hdr.min_output_nits, d3d12->hdr.max_cll,
         d3d12->hdr.max_fall,
         (video_info->hdr_use_display_peak && win->hdr_peak_nits > 0.0f)
         ? win->hdr_peak_nits : video_info->hdr_display_peak);
}

/* @win's HDR pass for its swapchain's format: PSMain, or with @to_sdr
 * PSMainToSDR; made again only as either changes, the old one let go
 * behind the frame */
static bool d3d12_window_hdr_pipe(d3d12_video_t *d3d12,
      struct d3d12_window *win, bool to_sdr)
{
   static const char shader[] =
"hdr"
      ;
   static const D3D12_INPUT_ELEMENT_DESC input[] = {
      { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d12_vertex_t, position),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0,
         offsetof(d3d12_vertex_t, texcoord),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
      { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,
         offsetof(d3d12_vertex_t, color),
         D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
   };
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
   D3DBlob vs = NULL, ps = NULL;
   if (     win->hdr_pipe
         && win->hdr_pipe_format == win->format
         && !(win->hdr_flags & D3D12_WINDOW_HDR_TO_SDR) == !to_sdr)
      return true;
   if (win->hdr_pipe)
      d3d12_retire(d3d12, NULL, (IUnknown*)win->hdr_pipe,
            d3d12->queue.fenceValue + 1);
   win->hdr_pipe = NULL;
   if (     d3d12_builtin_shader(d3d12, shader, "VSMain", "vs_5_0", &vs)
         && d3d12_builtin_shader(d3d12, shader,
            to_sdr ? "PSMainToSDR" : "PSMain", "ps_5_0", &ps))
   {
      memset(&desc, 0, sizeof(desc));
      desc.pRootSignature                 = d3d12->desc.rootSignature;
      desc.BlendState.RenderTarget[0]     = d3d12_blend_disable_desc;
      desc.RTVFormats[0]                  = win->format;
      desc.PrimitiveTopologyType          = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      desc.InputLayout.pInputElementDescs = input;
      desc.InputLayout.NumElements        = countof(input);
      d3d12_init_pipeline(d3d12->device, vs, ps, NULL, &desc,
            &win->hdr_pipe);
   }
   Release(vs);
   Release(ps);
   if (!win->hdr_pipe)
      return false;
   win->hdr_pipe_format = win->format;
   if (to_sdr)
      win->hdr_flags |=  D3D12_WINDOW_HDR_TO_SDR;
   else
      win->hdr_flags &= ~D3D12_WINDOW_HDR_TO_SDR;
   return true;
}

/* An encoded window's HDR pass: hdr_source, at rest as a render target,
 * into @rtv at @dims, from @content at its display's @values */
static void d3d12_window_hdr_encode(d3d12_video_t *d3d12,
      struct d3d12_window *win, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
      unsigned dims, unsigned content, const video_hdr_values_t *values)
{
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   D3D12_GPU_VIRTUAL_ADDRESS va;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   dxgi_hdr_uniform_t *ubo      = (dxgi_hdr_uniform_t*)
      d3d12_views_cb_take(d3d12, sizeof(*ubo), &va);
   unsigned made                = win->hdr_made;
   if (!ubo)
      return;
   ubo->mvp                     = d3d12->unit_mvp;
   ubo->source_size.width       = (float)VIDEO_SCALE_W(dims);
   ubo->source_size.height      = (float)VIDEO_SCALE_H(dims);
   ubo->output_size.width       = (float)VIDEO_SCALE_W(dims);
   ubo->output_size.height      = (float)VIDEO_SCALE_H(dims);
   ubo->paper_white_nits        = values->paper_white_nits;
   ubo->subpixel_layout         = d3d12->hdr.ubo_values.subpixel_layout;
   ubo->expand_gamut            = d3d12->hdr.ubo_values.expand_gamut;
   ubo->scanlines               = 0.0f;
   ubo->inverse_tonemap         = 0.0f;
   ubo->hdr10                   = 0.0f;
   ubo->hdr_mode                = 0;
   if (made == 1)
   {
      /* HDR10: SDR and linear encoded, PQ as it is */
      if (content == D3D12_VIEWS_CONTENT_SDR)
      {
         ubo->inverse_tonemap   = 1.0f;
         ubo->hdr10             = 1.0f;
      }
      else if (content == D3D12_VIEWS_CONTENT_LINEAR)
         ubo->hdr_mode          = 4;
   }
   else if (made == 2)
      /* scRGB: SDR and PQ converted, linear as it is */
      ubo->hdr_mode             =
           (content == D3D12_VIEWS_CONTENT_SDR) ? 2
         : (content == D3D12_VIEWS_CONTENT_PQ)  ? 3 : 0;
   else
      /* SDR: SDR as it is, HDR tonemapped down (PSMainToSDR) */
      ubo->hdr_mode             =
           (content == D3D12_VIEWS_CONTENT_PQ)     ? 1
         : (content == D3D12_VIEWS_CONTENT_LINEAR) ? 2 : 0;

   vp.TopLeftX = 0.0f;
   vp.TopLeftY = 0.0f;
   vp.Width    = (float)VIDEO_SCALE_W(dims);
   vp.Height   = (float)VIDEO_SCALE_H(dims);
   vp.MinDepth = 0.0f;
   vp.MaxDepth = 1.0f;
   sc.left     = 0;
   sc.top      = 0;
   sc.right    = (LONG)VIDEO_SCALE_W(dims);
   sc.bottom   = (LONG)VIDEO_SCALE_H(dims);
   D3D12_RESOURCE_TRANSITION(cmd, win->hdr_source.handle,
         D3D12_RESOURCE_STATE_RENDER_TARGET,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   cmd->lpVtbl->SetGraphicsRootSignature(cmd, d3d12->desc.rootSignature);
   cmd->lpVtbl->SetPipelineState(cmd, win->hdr_pipe);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_UBO, va);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
         win->hdr_source.gpu_descriptor[0]);
   cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
         d3d12->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->frame.vbo_view);
   cmd->lpVtbl->IASetPrimitiveTopology(cmd,
         D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &rtv, FALSE, NULL);
   cmd->lpVtbl->RSSetViewports(cmd, 1, &vp);
   cmd->lpVtbl->RSSetScissorRects(cmd, 1, &sc);
   cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);
   D3D12_RESOURCE_TRANSITION(cmd, win->hdr_source.handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_RENDER_TARGET);
}

#ifdef HAVE_OVERLAY
/* The overlay across an encoded window, over its HDR pass, into @rtv:
 * the sprite pipes made for its buffers' format, which encode for its
 * mode at its display's menu brightness, or draw SDR as they are. Not
 * drawn where no set is made for that format: HDR10 beside a main
 * window in scRGB. */
static void d3d12_window_hdr_overlay(d3d12_video_t *d3d12,
      struct d3d12_window *win, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
      unsigned dims, const video_hdr_values_t *values)
{
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   D3D12_GPU_VIRTUAL_ADDRESS va;
   float *sprite_values;
   D3D12GraphicsCommandList cmd = d3d12->queue.cmd;
   DXGI_FORMAT rt_format        = d3d12->chain.current_rt_format;
   if (     win->format == DXGI_FORMAT_R10G10B10A2_UNORM
         && d3d12->chain.hdr_pipe_format != DXGI_FORMAT_R10G10B10A2_UNORM)
      return;
   if (     win->format == DXGI_FORMAT_R16G16B16A16_FLOAT
         && !d3d12->sprites.pipe_blend_f16
         && d3d12->chain.hdr_pipe_format != DXGI_FORMAT_R16G16B16A16_FLOAT)
      return;
   if (!(sprite_values = (float*)d3d12_views_cb_take(d3d12,
               4 * sizeof(float), &va)))
      return;
   /* As the main window's sprites take them: encode (1 HDR10, 2
    * scRGB) or pass through, the nits, the gamut */
   sprite_values[0] = (float)win->hdr_made;
   sprite_values[1] = values->menu_nits;
   sprite_values[2] = (float)d3d12->hdr.ubo_values.expand_gamut;
   sprite_values[3] = 0.0f;
   vp.TopLeftX      = 0.0f;
   vp.TopLeftY      = 0.0f;
   vp.Width         = (float)VIDEO_SCALE_W(dims);
   vp.Height        = (float)VIDEO_SCALE_H(dims);
   vp.MinDepth      = 0.0f;
   vp.MaxDepth      = 1.0f;
   sc.left          = 0;
   sc.top           = 0;
   sc.right         = (LONG)VIDEO_SCALE_W(dims);
   sc.bottom        = (LONG)VIDEO_SCALE_H(dims);
   cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &rtv, FALSE, NULL);
   /* The sprite pipes are picked by the target's format */
   d3d12->chain.current_rt_format = win->format;
   d3d12_sprites_begin(d3d12);
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_PC, va);
   d3d12_render_overlay(d3d12, &vp, &sc);
   d3d12->flags &= ~D3D12_ST_FLAG_SPRITES_ENABLE;
   d3d12->chain.current_rt_format = rt_format;
}
#endif
#endif

/* @win's buffers, and their targets in its heap */
static bool d3d12_window_targets(d3d12_video_t *d3d12,
      struct d3d12_window *win)
{
   unsigned i;
   for (i = 0; i < D3D12_WINDOW_BUFFERS; i++)
   {
      D3D12_CPU_DESCRIPTOR_HANDLE rtv;
      if (FAILED(win->swap_chain->lpVtbl->GetBuffer(win->swap_chain, i,
                  uuidof(ID3D12Resource), (void**)&win->buffers[i])))
      {
         win->buffers[i] = NULL;
         return false;
      }
      rtv.ptr = win->rtv_heap.cpu.ptr + i * win->rtv_heap.stride;
      d3d12->device->lpVtbl->CreateRenderTargetView(d3d12->device,
            (ID3D12Resource*)win->buffers[i], NULL, rtv);
   }
   return true;
}

/* @win's swapchain on its window, at its size in the views' format,
 * flipped and torn as the main one: a window never waits for its
 * display */
static bool d3d12_window_chain(d3d12_video_t *d3d12,
      struct d3d12_window *win)
{
   DXGI_SWAP_CHAIN_DESC desc;

   win->rtv_heap.desc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
   /* Its buffers, the canvas, the HDR pass's source */
   win->rtv_heap.desc.NumDescriptors = D3D12_WINDOW_BUFFERS + 2;
   win->rtv_heap.desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
   win->rtv_heap.desc.NodeMask       = 0;
   d3d12_init_descriptor_heap(d3d12->device, &win->rtv_heap);
   if (!win->rtv_heap.handle || !win->rtv_heap.map)
      return false;

   desc.BufferDesc.Width                   = VIDEO_SCALE_W(win->native.dims);
   desc.BufferDesc.Height                  = VIDEO_SCALE_H(win->native.dims);
   desc.BufferDesc.RefreshRate.Numerator   = 0;
   desc.BufferDesc.RefreshRate.Denominator = 1;
   desc.BufferDesc.Format                  = d3d12_window_format(d3d12, win);
   desc.BufferDesc.ScanlineOrdering        =
      DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED;
   desc.BufferDesc.Scaling                 = DXGI_MODE_SCALING_UNSPECIFIED;
   desc.SampleDesc.Count                   = 1;
   desc.SampleDesc.Quality                 = 0;
   desc.BufferUsage                        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
   desc.BufferCount                        = D3D12_WINDOW_BUFFERS;
   desc.OutputWindow                       = (HWND)win->native.surface;
   desc.Windowed                           = TRUE;
   desc.SwapEffect                         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
   desc.Flags                              =
      DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
   if (FAILED(DXGICreateSwapChain(d3d12->factory, d3d12->queue.handle,
               &desc, &win->swap_chain)))
   {
      win->swap_chain = NULL;
      return false;
   }
   /* Alt+Enter is RetroArch's, as on the main window */
   DXGIMakeWindowAssociation(d3d12->factory, desc.OutputWindow,
         DXGI_MWA_NO_ALT_ENTER);
   win->dims   = win->native.dims;
   win->format = desc.BufferDesc.Format;
#ifdef HAVE_DXGI_HDR
   /* Its output is asked once there is a swapchain to ask */
   win->hdr_flags |= D3D12_WINDOW_HDR_CHECK | D3D12_WINDOW_HDR_SEND;
#endif
   return d3d12_window_targets(d3d12, win);
}

/* @win's buffers at its window's size and in the views' format, made or
 * resized as either changes. A resize waits for nothing: while the
 * last Present of the buffers is still in flight, the window keeps its
 * last image and is resized once the signal behind it is done. */
static enum d3d12_window_fit d3d12_window_fit(d3d12_video_t *d3d12,
      struct d3d12_window *win)
{
   DXGI_FORMAT format = d3d12_window_format(d3d12, win);
   if (!win->swap_chain)
      return d3d12_window_chain(d3d12, win)
         ? D3D12_WINDOW_FIT_READY : D3D12_WINDOW_FIT_FAILED;
   if (win->dims == win->native.dims && win->format == format)
      return win->buffers[0]
         ? D3D12_WINDOW_FIT_READY : D3D12_WINDOW_FIT_FAILED;
   if (     win->fence
         && d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence)
            < win->fence)
      return D3D12_WINDOW_FIT_LATER;
   d3d12_window_buffers_drop(d3d12, win, false);
   if (FAILED(DXGIResizeBuffers(win->swap_chain, D3D12_WINDOW_BUFFERS,
               VIDEO_SCALE_W(win->native.dims),
               VIDEO_SCALE_H(win->native.dims), format,
               DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)))
      return D3D12_WINDOW_FIT_FAILED;
   win->dims   = win->native.dims;
   win->format = format;
#ifdef HAVE_DXGI_HDR
   win->hdr_flags |= D3D12_WINDOW_HDR_SEND;
#endif
   return d3d12_window_targets(d3d12, win)
      ? D3D12_WINDOW_FIT_READY : D3D12_WINDOW_FIT_FAILED;
}

/* The windows the last driver left up, taken where the screens still
 * want them */
static void d3d12_windows_take(d3d12_video_t *d3d12)
{
   static const video_views_layout_t no_layout = {0};
   static const video_views_map_t no_map = {0};
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      struct d3d12_window *win = &d3d12->windows.win[w];
      unsigned display         = 0;
      /* Not one a GL context set a pixel format on */
      if (!win32_video_window_take(d3d12, w, &win->native, &display, 0))
         continue;
      d3d12->windows.held.live       |= 1u << w;
      d3d12->windows.held.display[w]  = display;
      video_driver_publish_window_layout(w, win->native.generation,
            display, &no_layout, &no_map, 0, win->native.dims);
   }
}

/* Window @w's screens back in the main window: closed by the @user
 * until the next restore or an edit of their rows, failed until the
 * next retry */
static void d3d12_window_attach(d3d12_video_t *d3d12,
      const video_windows_frame_t *f, unsigned w, bool user)
{
   if (user)
   {
      video_driver_close_windows(f, f->window_places[w]);
      d3d12->windows.held.closed_edit[w] = f->settings[w].edit;
      d3d12->windows.held.closed        |= 1u << w;
   }
   else
   {
      video_driver_attach_windows(f->window_places[w], f->retry);
      d3d12->windows.held.failed        |= 1u << w;
   }
   if (d3d12->windows.held.live & (1u << w))
      d3d12_window_retire(d3d12, w, false);
}

/* What @f asks of window @w, at the generation it has */
static void d3d12_window_request(d3d12_video_t *d3d12,
      const video_windows_frame_t *f, unsigned w,
      video_window_request_t *out)
{
   memset(out, 0, sizeof(*out));
   out->screen     = w;
   out->screens    = f->window_places[w] & ~f->core.over;
   out->generation = d3d12->windows.win[w].native.generation;
   out->settings   = f->settings[w];
   out->display    = f->display;
}

/* Window @w for @f's screens, shown once its swapchain is on it */
static bool d3d12_window_make(d3d12_video_t *d3d12,
      const video_windows_frame_t *f, unsigned w)
{
   video_views_names_t names;
   video_window_request_t request;
   struct d3d12_window *win = &d3d12->windows.win[w];

   memset(win, 0, sizeof(*win));
   d3d12_window_request(d3d12, f, w, &request);
   /* Read once: a rename shows when the window is made again */
   video_driver_get_screen_names(&names);
   strlcpy(request.name, names.name[video_window_title_screen(&request)],
         sizeof(request.name));
   request.generation = video_driver_window_generation();
   if (     !request.generation
         || !win32_video_window_create(d3d12, &request, &win->native))
      return false;
   d3d12->windows.held.live       |= 1u << w;
   d3d12->windows.held.display[w]  = f->display;
   if (!d3d12_window_chain(d3d12, win))
   {
      d3d12_window_retire(d3d12, w, false);
      return false;
   }
   win32_video_window_show(&win->native);
   return true;
}

/* Window @w recorded into the frame's list: its screens as the main
 * window's views were this frame, from the same frame texture, into
 * the buffer its swapchain gives next. A view whose preset chain the
 * main window ran this frame is drawn there only, as its history moves
 * once a frame. False where nothing was recorded, which leaves its
 * last image. */
static bool d3d12_window_record(d3d12_video_t *d3d12,
      const video_frame_info_t *video_info, unsigned w,
      d3d12_filter_chain_t *const *main_chains,
      const struct d3d12_views_src *src, unsigned content)
{
   static const float black[4]    = { 0.0f, 0.0f, 0.0f, 1.0f };
   unsigned i;
   enum d3d12_window_fit fit;
   D3D12_CPU_DESCRIPTOR_HANDLE rtv;
   d3d12_filter_chain_t *chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t rects[RETRO_VIDEO_VIEWS_MAX];
   struct d3d12_views_src wsrc;
   bool blend                     = false;
   D3D12GraphicsCommandList cmd   = d3d12->queue.cmd;
   const video_windows_frame_t *f = video_info->windows;
   struct d3d12_window *win       = &d3d12->windows.win[w];
   video_views_layout_t *layout;
   unsigned dims                  = win->native.dims;

   if (     !f->window_screens[w]
         || !win->native.configured || !win->native.presentable
         || !VIDEO_SCALE_W(dims) || !VIDEO_SCALE_H(dims))
      return false;
#ifdef HAVE_DXGI_HDR
   d3d12_window_hdr_pick(d3d12, f, w, content);
#endif
   fit = d3d12_window_fit(d3d12, win);
   if (fit == D3D12_WINDOW_FIT_LATER)
      return false;
   if (fit == D3D12_WINDOW_FIT_FAILED)
   {
      RARCH_WARN("[D3D12] A screen window can't be drawn. "
            "What it shows stays in the main window.\n");
      d3d12_window_attach(d3d12, f, w, false);
      return false;
   }
   /* Laid out in the slot it is published in: no copy of it, nor a
    * layout again while it is laid out from the same */
   if (!(layout = video_driver_window_layout_lent(f,
         &video_info->views_settings, w, f->window_screens[w], dims)))
      return false;
   win->layout = layout;
   blend = layout->offscreen
      && d3d12_vv_target_ensure(d3d12, &win->canvas_target, &win->canvas,
            layout->canvas_dims);
   if (!layout->offscreen)
      d3d12_vv_target_drop(d3d12, &win->canvas_target, &win->canvas);
   if (!d3d12_vv_pick_chains(d3d12, &d3d12->views.chains,
            d3d12->views.map ? d3d12->views.map : &video_info->views,
            layout, src->stock,
            blend || !layout->offscreen,
            blend ? layout->canvas_dims : dims, chains, rects, &win->picks))
      return false;
   win->picked = f->window_screens[w];
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (!(win->picks.stocked & (1u << i)) && main_chains[i] == chains[i])
         chains[i] = NULL;
   /* Its stock views straight from the frame, as the main window's */
   wsrc        = *src;
   wsrc.direct = win->picks.stocked;
#ifdef HAVE_DXGI_HDR
   if (win->hdr_flags & D3D12_WINDOW_HDR_ENCODED)
   {
      /* Its source in the views' format, remade when that changes */
      if (     win->hdr_source_target.made
            && win->hdr_source.desc.Format != d3d12_views_format(d3d12))
         d3d12_vv_target_drop(d3d12, &win->hdr_source_target,
               &win->hdr_source);
      if (     !d3d12_vv_target_ensure(d3d12, &win->hdr_source_target,
               &win->hdr_source, dims)
            || !d3d12_window_hdr_pipe(d3d12, win, win->hdr_made == 0
               && content != D3D12_VIEWS_CONTENT_SDR))
      {
         RARCH_WARN("[D3D12] A screen window's HDR pass can't be made. "
               "What it shows stays in the main window.\n");
         d3d12_window_attach(d3d12, f, w, false);
         return false;
      }
   }
   else
      d3d12_vv_target_drop(d3d12, &win->hdr_source_target,
            &win->hdr_source);
   d3d12_window_hdr_send(d3d12, video_info, win);
#endif
   win->index = DXGIGetCurrentBackBufferIndex(win->swap_chain);
   rtv.ptr    = win->rtv_heap.cpu.ptr + win->index * win->rtv_heap.stride;
   D3D12_RESOURCE_TRANSITION(cmd, win->buffers[win->index],
         D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET);
#ifdef HAVE_DXGI_HDR
   if (win->hdr_flags & D3D12_WINDOW_HDR_ENCODED)
   {
      /* The views into its source, then its HDR pass over the whole
       * buffer, which needs no clear */
      cmd->lpVtbl->ClearRenderTargetView(cmd, win->hdr_source.rt_view,
            black, 0, NULL);
      d3d12_views_render(d3d12, video_info, layout, dims, &win->canvas,
            chains, &win->picks, rects, win->hdr_source.rt_view, blend, &wsrc);
      d3d12_window_hdr_encode(d3d12, win, rtv, dims, content,
            video_windows_held_hdr_values(f, &d3d12->windows.held, w));
#ifdef HAVE_OVERLAY
      /* The overlay across the whole window, as its touches are read */
      if (     f->ui[VIDEO_WINDOW_UI_OVERLAY].window == w
            && (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE))
         d3d12_window_hdr_overlay(d3d12, win, rtv, dims,
               video_windows_held_hdr_values(f, &d3d12->windows.held, w));
#endif
      D3D12_RESOURCE_TRANSITION(cmd, win->buffers[win->index],
            D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PRESENT);
      win->drawn = true;
      return true;
   }
#endif
   /* A flipped buffer comes back undefined */
   cmd->lpVtbl->ClearRenderTargetView(cmd, rtv, black, 0, NULL);
   d3d12_views_render(d3d12, video_info, layout, dims, &win->canvas,
         chains, &win->picks, rects, rtv, blend, &wsrc);
#ifdef HAVE_OVERLAY
   /* The overlay across the whole window, as its touches are read;
    * encoded for an HDR window's own mode */
#ifdef HAVE_DXGI_HDR
   if (     f->ui[VIDEO_WINDOW_UI_OVERLAY].window == w
         && (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE)
         && win->hdr_made)
      d3d12_window_hdr_overlay(d3d12, win, rtv, dims,
            video_windows_held_hdr_values(f, &d3d12->windows.held, w));
   else
#endif
   if (     f->ui[VIDEO_WINDOW_UI_OVERLAY].window == w
         && (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE))
   {
      D3D12_VIEWPORT vp;
      D3D12_RECT scissor;
      vp.TopLeftX    = 0.0f;
      vp.TopLeftY    = 0.0f;
      vp.Width       = (float)VIDEO_SCALE_W(dims);
      vp.Height      = (float)VIDEO_SCALE_H(dims);
      vp.MinDepth    = 0.0f;
      vp.MaxDepth    = 1.0f;
      scissor.left   = 0;
      scissor.top    = 0;
      scissor.right  = (LONG)VIDEO_SCALE_W(dims);
      scissor.bottom = (LONG)VIDEO_SCALE_H(dims);
      cmd->lpVtbl->OMSetRenderTargets(cmd, 1, &rtv, FALSE, NULL);
      d3d12_sprites_begin(d3d12);
      d3d12_render_overlay(d3d12, &vp, &scissor);
      d3d12->flags &= ~D3D12_ST_FLAG_SPRITES_ENABLE;
   }
#endif
   D3D12_RESOURCE_TRANSITION(cmd, win->buffers[win->index],
         D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
   win->drawn = true;
   return true;
}

/* The screens' own windows for this frame: their events taken, made,
 * let go of, and those that show screens recorded into the frame's
 * list after the main window's buffer is done with; d3d12_windows_present
 * shows them once it executes. @views: the main window drew views of
 * @src through @main_chains; @src_copy: the frame's texture is a copy
 * source between frames, readable here only. */
static VIDEO_NOINLINE void d3d12_windows_record(d3d12_video_t *d3d12,
      const video_frame_info_t *video_info, bool views, bool src_copy,
      d3d12_filter_chain_t *const *main_chains,
      const struct d3d12_views_src *src)
{
   unsigned w, retire, create;
   unsigned closed                = 0;
   unsigned user_closed           = 0;
   bool readable                  = false;
   D3D12GraphicsCommandList cmd   = d3d12->queue.cmd;
   const video_windows_frame_t *f = video_info->windows;
#ifdef HAVE_DXGI_HDR
   unsigned content               = d3d12_views_content(d3d12,
         video_info->shader_active);
#else
   unsigned content               = 0;
#endif

   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      d3d12->windows.win[w].drawn = false;
   if (d3d12->windows.held.live)
   {
      unsigned i, count;
      video_window_event_t events[D3D12_WINDOW_EVENTS];
      count = win32_video_window_poll(d3d12, events, D3D12_WINDOW_EVENTS);
      for (i = 0; i < count; i++)
      {
         unsigned id = events[i].screen;
         if (     !id || id >= RETRO_VIDEO_VIEWS_MAX
               || !(d3d12->windows.held.live & (1u << id))
               || d3d12->windows.win[id].native.generation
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
                    && (d3d12->windows.held.made_known & (1u << id)))
         {
            video_driver_publish_window_bounds(id,
                  d3d12->windows.held.made_screens[id],
                  d3d12->windows.held.made[id].edit, events[i].save_pos,
                  events[i].save_dims, events[i].save_moved);
            video_windows_held_saved(&d3d12->windows.held, id,
                  events[i].save_pos, events[i].save_dims,
                  events[i].save_moved);
#ifdef HAVE_DXGI_HDR
            /* It may be on another display now */
            d3d12->windows.win[id].hdr_flags |= D3D12_WINDOW_HDR_CHECK;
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
      unsigned screens = video_windows_close_held(&d3d12->windows.held,
            user_closed, video_info->windows_suppressed, &retire);
      if (screens)
         video_driver_close_held_windows(&d3d12->windows.held, screens);
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (retire & (1u << w))
            d3d12_window_retire(d3d12, w, false);
      return;
   }
   video_windows_steps(&d3d12->windows.held, f, &retire, &create);
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (retire & (1u << w))
         d3d12_window_retire(d3d12, w, false);
   /* Marked after steps(), which clears the marks when this frame's
    * counts moved, so a closed window waits for the next one */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (     (closed & (1u << w))
            && (f->window_screens[w] || f->window_ui[w]))
         d3d12_window_attach(d3d12, f, w, (user_closed & (1u << w)) != 0);
   create &= ~closed;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      if (!(create & (1u << w)) || d3d12_window_make(d3d12, f, w))
         continue;
      RARCH_WARN("[D3D12] A screen window can't be made. "
            "What it shows stays in the main window.\n");
      d3d12_window_attach(d3d12, f, w, false);
   }
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (d3d12->windows.held.update & d3d12->windows.held.live & (1u << w))
      {
         video_window_request_t request;
         d3d12_window_request(d3d12, f, w, &request);
         win32_video_window_update(d3d12, &d3d12->windows.win[w].native,
               &request);
#ifdef HAVE_DXGI_HDR
         /* An edit can move it to another display */
         d3d12->windows.win[w].hdr_flags |= D3D12_WINDOW_HDR_CHECK;
#endif
      }
   /* Views the main window drew whole are not drawn here either; a
    * kept window keeps its last image */
   if (!views)
      return;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      if (     !(d3d12->windows.held.live & (1u << w))
            || (f->window_keep & (1u << w)))
         continue;
      if (src_copy && !readable)
      {
         D3D12_RESOURCE_TRANSITION(cmd, src->res,
               D3D12_RESOURCE_STATE_COPY_SOURCE,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
         readable = true;
      }
      d3d12_window_record(d3d12, video_info, w, main_chains, src,
            content);
   }
   if (readable)
      D3D12_RESOURCE_TRANSITION(cmd, src->res,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COPY_SOURCE);
}

/* Whether a screen window draws a view straight from the frame: one of
 * a screen drawn without a shader, or one its last picks drew stock */
static bool d3d12_windows_stocked(const d3d12_video_t *d3d12,
      const video_frame_info_t *video_info)
{
   unsigned w, screens;
   unsigned drawn                 = 0;
   const video_windows_frame_t *f = video_info->windows;
   if (!f)
      return false;
   /* A kept window keeps its last image; a screen its last picks were
    * not for (a window made or taken, an inset joining) has none yet */
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      const struct d3d12_window *win = &d3d12->windows.win[w];
      if (!f->window_screens[w] || (f->window_keep & (1u << w)))
         continue;
      if (     (f->window_screens[w] & ~win->picked)
            || win->picks.stocked)
         return true;
      drawn |= f->window_screens[w];
   }
   screens = video_views_with_insets(&video_info->views,
         f->plan.separate_mask & drawn);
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
         if (     d3d12_vv_own_of(&video_info->views, &d3d12->views.chains,
                     i, &slot, &gen, &nearest)
               && (   (d3d12->views.chains.own_failed & (1u << i))
                   || !d3d12_vv_own_built(&d3d12->views.chains, i, slot,
                         gen, nearest)))
            return true;
      }
   }
#endif
   return false;
}

/* The windows recorded into the list just executed, shown at interval
 * 0 without waiting: a full queue keeps the last image, a failure puts
 * the screens back in the main window */
static VIDEO_NOINLINE void d3d12_windows_present(d3d12_video_t *d3d12,
      const video_frame_info_t *video_info)
{
   unsigned w;
   unsigned presented             = 0;
   const video_windows_frame_t *f = video_info->windows;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      HRESULT hr;
      struct d3d12_window *win = &d3d12->windows.win[w];
      if (!win->drawn)
         continue;
      win->drawn = false;
      hr = DXGIPresent(win->swap_chain, 0,
            DXGI_PRESENT_DO_NOT_WAIT | DXGI_PRESENT_ALLOW_TEARING);
      if (FAILED(hr) && hr != DXGI_ERROR_WAS_STILL_DRAWING)
      {
         RARCH_WARN("[D3D12] A screen window can't be presented. "
               "What it shows stays in the main window.\n");
         d3d12_window_attach(d3d12, f, w, false);
         continue;
      }
      presented |= 1u << w;
      video_driver_publish_window_layout(w, win->native.generation,
            d3d12->windows.held.display[w], win->layout, &f->core,
            f->core_dims, win->native.dims);
   }
   /* Behind the Presents, not the list: the frame's own signal is
    * ahead of them, and a buffer a Present still holds can't be
    * resized (d3d12_window_fit) */
   if (presented)
   {
      d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
            d3d12->queue.fence, ++d3d12->queue.fenceValue);
      for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
         if (presented & (1u << w))
            d3d12->windows.win[w].fence = d3d12->queue.fenceValue;
   }
}
#endif

#ifdef HAVE_DXGI_HDR
/* As init picks it: the HDR depths only where the display can show
 * HDR. SDR honours the setting the creation path honours, or a 10-bit
 * SDR chain is torn straight back down. */
static enum dxgi_swapchain_bit_depth d3d12_chain_bit_depth(
      const d3d12_video_t *d3d12, unsigned hdr_mode)
{
   if (d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT)
   {
      if (hdr_mode == 2)
         return DXGI_SWAPCHAIN_BIT_DEPTH_16;
      if (hdr_mode == 1)
         return DXGI_SWAPCHAIN_BIT_DEPTH_10;
   }
   return (d3d12->swapchain_bit_depth_latched == 2)
      ? DXGI_SWAPCHAIN_BIT_DEPTH_10 : DXGI_SWAPCHAIN_BIT_DEPTH_8;
}
#endif

static bool d3d12_gfx_frame(void *data, const void *frame,
      unsigned dims, uint64_t count, unsigned pitch, const char *msg,
      video_frame_info_t *info)
{
#ifdef D3D12_FRAME_IMPORT
   frame = d3d12_movie_prepare((d3d12_video_t*)data, frame);
#endif
   ((d3d12_video_t*)data)->media_shader_info = info;
   ((d3d12_video_t*)data)->media_shader_frame = count;
   return d3d12_gfx_frame_body(data, frame, dims, count, pitch, msg, info);
}

static bool d3d12_gfx_frame_body(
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
   d3d12_texture_t* texture       = NULL;
   d3d12_video_t*   d3d12         = (d3d12_video_t*)data;
   bool vsync                     = (d3d12->flags & D3D12_ST_FLAG_VSYNC) ? true : false;
   unsigned present_flags         = (vsync) ? 0 : DXGI_PRESENT_ALLOW_TEARING;
   const char *stat_text          = video_info->stat_text;
   bool statistics_show           = video_info->statistics_show;
   unsigned video_width           = VIDEO_SCALE_W(video_info->dims);
   unsigned video_height          = VIDEO_SCALE_H(video_info->dims);
   struct font_params *osd_params = (struct font_params*)
      &video_info->osd_stat_params;
   bool menu_is_alive             = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
   bool overlay_behind_menu       = video_info->overlay_behind_menu;
   D3D12GraphicsCommandList cmd;
   d3d12_filter_chain_t *view_chains[RETRO_VIDEO_VIEWS_MAX];
   video_views_rect_t view_rects[RETRO_VIDEO_VIEWS_MAX];
   struct d3d12_views_src views_src;
   video_views_picks_t view_picks;
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   unsigned views_placed;
#endif
   bool views                     = false;
   bool views_blend               = false;
   unsigned views_direct          = 0;
   bool views_in_place            = false;
   bool views_copies              = false;
   /* A software frame put off until the views are known */
   struct d3d12_sw_src sw_src;
   bool sw_pending                = false;
   bool sw_kept                   = false;
   bool sw_upload                 = false;
   bool views_per_eye             = false;
#ifdef HAVE_OVERLAY
   /* Across a screen's own window (VIDEO_WINDOW_UI_OVERLAY), not here */
   bool overlay_away              = video_info->windows
      && video_info->windows->ui[VIDEO_WINDOW_UI_OVERLAY].window;
#endif
   bool views_ui                  = false;
   bool message_visible;
   bool draw_direct               = false;
#ifdef HAVE_PYROWAVE
   ID3D12Resource *pyrowave_image = NULL;
#endif
#ifdef HAVE_GFX_WIDGETS
   bool widgets_visible           = video_info->widgets_visible;
#endif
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
      ? video_shader_get_hdr_mode(d3d12->filter.shader_preset) : -1;
   bool video_hdr_enable          = video_info->hdr_mode > 0;
   bool hdr_borrowed              = false;
   DXGI_FORMAT back_buffer_format = d3d12_back_buffer_format(
         d3d12, video_info->shader_active);
   /* Only use a back buffer when the shader's final pass format has LOWER
    * precision than the swapchain. Higher precision (e.g. RGBA16F shader
    * writing to a 10-bit HDR10 swapchain) is just a precision downsize
    * that the hardware handles — no hidden HDR pass needed. */
   DXGI_FORMAT swapchain_format   = d3d12->chain.formats[d3d12->chain.bit_depth];
   bool use_back_buffer           = shader_hdr_mode == 0
      || (back_buffer_format != swapchain_format
         && !(back_buffer_format == DXGI_FORMAT_R16G16B16A16_FLOAT
            && swapchain_format == DXGI_FORMAT_R10G10B10A2_UNORM));

   /* Views under HDR output draw into the back buffer, in its format,
    * and reach the swapchain through the same HDR pass */
   if (     (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
         && video_info->views.num_views)
      use_back_buffer = true;
   d3d12->views.hdr_target_format = back_buffer_format;

   d3d12->chain.current_rt_format = back_buffer_format;
   /* A swapchain this frame rebuilds takes the display's peak from
    * the frame, not the settings */
   d3d12->hdr.display_peak        = video_info->hdr_display_peak;
#endif
#ifdef HAVE_PYROWAVE
   if (video_info->recording_pyrowave_receive)
      d3d12->pyrowave_receiver = video_info->recording_gpu;
   if ((d3d12->flags & D3D12_ST_FLAG_DEVICE_REMOVED) && d3d12->pyrowave_player
         && video_info->recording_pyrowave_receive)
   {
      record_pyrowave_receiver_d3d12_failed(video_info->recording_gpu);
      d3d12->pyrowave_quiescing = true;
   }
   if (d3d12->pyrowave_quiescing) return true;
#endif
   cmd                            = d3d12->queue.cmd;

   /* The released frame's simulation ends where its Direct3D work
    * begins */
   d3d_driver_pacing_frame_begin(&d3d12->driver_pacing, d3d12->device,
         video_info->driver_pacing_id, video_info->driver_pacing_interval_us);

   d3d12_latency_wait(d3d12, !nonblock_state);

   /* What the last frame read - its constants, its upload buffers - is
    * free once its own signal is reached; the queue is not drained, so
    * a hardware core's work queued since runs on. A frame Driver
    * Pacing released waits only for the frame before the last, whose
    * slot it takes: the driver's sleep keeps the queue short in the
    * wait's place, and the last frame runs on. So does a frame of a
    * fast-forward, which is after throughput and not latency: the core
    * makes the next while the GPU has the last. */
   d3d12->queue.depth = (nonblock_state
         || d3d_driver_pacing_paced(&d3d12->driver_pacing,
            video_info->driver_pacing_id)) ? D3D12_FRAMES : 1;
   d3d12_slot_begin(d3d12);
#ifdef HAVE_PYROWAVE
   /* Waiting for the previous slot can discover asynchronous removal. */
   if (d3d12->pyrowave_quiescing) return true;
#endif
   d3d12_retired_tick(d3d12);

#ifdef HAVE_DXGI_HDR
   /* HDR-aware sprite entries: when UI (widgets / OSD) draws
    * directly into the HDR swapchain -- no back-buffer composite
    * this frame -- the sprite shaders must encode SDR content
    * themselves; when the composite runs later, they pass through
    * (mode 0) and the composite encodes. The two cases never mix
    * within one frame. */
   {
      float *vals = (float*)((uint8_t*)d3d12_effect_slot(d3d12, d3d12->queue.slot)
            + D3D12_HDR_SPRITE_OFFSET);
      float mode = 0.0f;

      if (     (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
            && !(d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE)
            && !(d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE))
         mode = (back_buffer_format == DXGI_FORMAT_R16G16B16A16_FLOAT)
               ? 2.0f : 1.0f;
      vals[0] = mode;
      vals[1] = d3d12->hdr.menu_nits;
      vals[2] = (float)d3d12->hdr.ubo_values.expand_gamut;
      vals[3] = 0.0f;
   }

   {
      enum dxgi_swapchain_bit_depth desired_bit_depth =
         d3d12_chain_bit_depth(d3d12, video_info->hdr_mode);

      /* The mode asked, not HDR_ENABLE: the display check clears
       * that on a display that cannot show HDR */
      if (     (d3d12->flags & D3D12_ST_FLAG_RESIZE_CHAIN)
            || (d3d12->hdr_mode_latched != video_info->hdr_mode)
            || (d3d12->chain.bit_depth != desired_bit_depth))
#else
         if (d3d12->flags & D3D12_ST_FLAG_RESIZE_CHAIN)
#endif
         {
            UINT swapchain_flags        = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
            if (video_info->recording_gpu_pending
                  || (!video_info->recording_pyrowave
                     && !record_nvenc_gpu_reap(video_info->recording_gpu)))
               goto recording_resize_deferred;

            if (d3d12->flags & D3D12_ST_FLAG_WAITABLE_SWAPCHAINS)
               swapchain_flags         |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

#ifdef HAVE_DXGI_HDR
            /* The display first: the depth follows what it shows now, or
             * a move onto an HDR display rebuilds the chain twice */
#ifdef __WINRT__
            if (dxgi_check_display_hdr_support(d3d12->factory, uwp_get_corewindow()))
               d3d12->flags |=  D3D12_ST_FLAG_HDR_SUPPORT;
            else
               d3d12->flags &= ~D3D12_ST_FLAG_HDR_SUPPORT;
#else
            if (dxgi_check_display_hdr_support(d3d12->factory, main_window.hwnd))
               d3d12->flags |=  D3D12_ST_FLAG_HDR_SUPPORT;
            else
               d3d12->flags &= ~D3D12_ST_FLAG_HDR_SUPPORT;
#endif
            if (     video_hdr_enable
                  && (d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT))
               d3d12->flags |=  D3D12_ST_FLAG_HDR_ENABLE;
            else
               d3d12->flags &= ~D3D12_ST_FLAG_HDR_ENABLE;

            d3d12->chain.bit_depth     = d3d12_chain_bit_depth(d3d12,
                  video_info->hdr_mode);
            d3d12->hdr_mode_latched    = video_info->hdr_mode;
#endif

            /* frameSignal is behind the last list, not its Present,
             * which still holds a back buffer */
            d3d12_queue_drain(d3d12);

            for (i = 0; i < countof(d3d12->chain.renderTargets); i++)
               Release(d3d12->chain.renderTargets[i]);

#ifdef HAVE_DXGI_HDR
            DXGIResizeBuffers(d3d12->chain.handle,
                  countof(d3d12->chain.renderTargets),
                  video_width,
                  video_height,
                  d3d12->chain.formats[d3d12->chain.bit_depth],
                  swapchain_flags);

            /* Recreate HDR pipeline state objects if the swapchain format changed
             * (e.g. HDR10 10-bit ↔ scRGB 16-bit float). PSO RTVFormats must match
             * the render target at draw time. */
            {
               DXGI_FORMAT new_hdr_format = (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
                  ? d3d12->chain.formats[d3d12->chain.bit_depth]
                  : DXGI_FORMAT_R10G10B10A2_UNORM;
               if (d3d12->chain.hdr_pipe_format != new_hdr_format)
                  d3d12_gfx_init_hdr_pipes(d3d12, new_hdr_format);
            }
#else
            DXGIResizeBuffers(d3d12->chain.handle,
                  0,
                  0,
                  0,
                  DXGI_FORMAT_UNKNOWN,
                  swapchain_flags);
#endif

            d3d12_chain_buffers(d3d12);

            d3d12->chain.viewport.Width         = video_width;
            d3d12->chain.viewport.Height        = video_height;

            d3d12->chain.scissorRect.left       = 0;
            d3d12->chain.scissorRect.top        = 0;
            d3d12->chain.scissorRect.right      = VIDEO_SCALE_W(d3d12->vp.full_dims);
            d3d12->chain.scissorRect.bottom     = VIDEO_SCALE_H(d3d12->vp.full_dims);

            d3d12->effect_width  = d3d12->chain.viewport.Width;
            d3d12->effect_height = d3d12->chain.viewport.Height;

            d3d12->flags                       &= ~(D3D12_ST_FLAG_RESIZE_CHAIN
                  | D3D12_ST_FLAG_FLIPS_ASKED);
            d3d12->flags                       |=  D3D12_ST_FLAG_RESIZE_VIEWPORT;

            video_driver_set_output_dims(VIDEO_SCALE_PACK(video_width, video_height));

#ifdef HAVE_DXGI_HDR
            if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
            {
               DXGI_COLOR_SPACE_TYPE color_space =
                    (d3d12->chain.bit_depth == DXGI_SWAPCHAIN_BIT_DEPTH_16)
                  ? DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
                  : DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;

               dxgi_swapchain_color_space(d3d12->chain.handle,
                     &d3d12->chain.color_space, color_space);
               dxgi_hdr_outcome_publish(
                     (d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT) ? true : false,
                     color_space, d3d12->chain.color_space, d3d12->hdr_mode_latched);
            }
            else
            {
               dxgi_swapchain_color_space(d3d12->chain.handle,
                     &d3d12->chain.color_space,
                     DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
               dxgi_hdr_outcome_publish(
                     (d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT) ? true : false,
                     DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709,
                     d3d12->chain.color_space, d3d12->hdr_mode_latched);
            }

            dxgi_set_hdr_metadata(
                  d3d12->chain.handle,
                  (d3d12->flags & D3D12_ST_FLAG_HDR_SUPPORT) ? true : false,
                  d3d12->chain.bit_depth,
                  d3d12->chain.color_space,
                  d3d12->hdr.max_output_nits,
                  d3d12->hdr.min_output_nits,
                  d3d12->hdr.max_cll,
                  d3d12->hdr.max_fall,
                  d3d12->hdr.display_peak);
#endif
         }
#ifdef HAVE_DXGI_HDR
   } /* close desired_bit_depth scope */
#endif
recording_resize_deferred:;
#ifdef HAVE_DXGI_HDR
   if (     (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
         && (   !d3d12->chain.ui_buffer.handle
             || d3d12->chain.ui_buffer.desc.Width != video_width
             || d3d12->chain.ui_buffer.desc.Height != video_height))
   {
      d3d12_texture_t *ui = &d3d12->chain.ui_buffer;
      d3d12_release_texture(d3d12, ui);
      ui->desc.Width = video_width;
      ui->desc.Height = video_height;
      ui->desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      ui->desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
      ui->srv_heap = &d3d12->desc.srv_heap;
      ui->rt_view.ptr = d3d12->desc.rtv_heap.cpu.ptr
         + (countof(d3d12->chain.renderTargets) + GFX_MAX_SHADERS * 2 + 3)
         * d3d12->desc.rtv_heap.stride;
      d3d12_init_texture(d3d12->device, ui);
      if (!ui->handle)
         return false;
   }

#endif

   d3d12_cmd_begin(d3d12, d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);

#ifdef HAVE_PYROWAVE
   if (video_info->recording_pyrowave_receive)
   {
      unsigned dims = 0;
      pyrowave_image = (ID3D12Resource*)record_pyrowave_receiver_d3d12_frame(video_info->recording_gpu, cmd,
            d3d12->queue.fence, d3d12->queue.fenceValue + 1, &dims,
            video_info->recording_gpu_capture && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK), video_info);
      /* Each new decoder image uses the existing native-input path.
       * It samples in place, copying only where shader history needs its
       * own lasting frame. Replays retain the last input without rotating. */
      frame = NULL;
      if (pyrowave_image)
      {
         width = VIDEO_SCALE_W(dims); height = VIDEO_SCALE_H(dims);
         if (d3d12->pyrowave_last_image != pyrowave_image)
         {
            frame = RETRO_HW_FRAME_BUFFER_VALID;
            d3d12->hw_render_texture = pyrowave_image;
            d3d12->hw_render_texture_format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            d3d12->hw_direct.eligible = true;
            d3d12->pyrowave_last_image = pyrowave_image;
         }
         D3D12_RESOURCE_TRANSITION(cmd, pyrowave_image,
               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      }
      else
      {
         d3d12->hw_direct.current = NULL;
         d3d12->hw_direct.current_gpu.ptr = 0;
      }
   }
#endif

   {
      D3D12DescriptorHeap desc_heaps[] = { d3d12->desc.srv_heap.handle,
         d3d12->desc.sampler_heap.handle };
      cmd->lpVtbl->SetDescriptorHeaps(cmd,
            countof(desc_heaps), desc_heaps);
   }

#if 0
   /* Custom viewport doesn't call apply_state_changes, so we can't rely on this for now */
   if (d3d12->resize_viewport)
#endif
      d3d12_update_viewport(d3d12, d3d12->views.active);

   cmd->lpVtbl->IASetPrimitiveTopology(cmd,
         D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

#ifdef HAVE_TEMPORAL_UPSCALER
   if (d3d12->ngx && frame)
   {
      unsigned up_dims = VIDEO_SCALE_PACK(width, height);
      d3d12_upscale_input(d3d12, cmd, frame, &up_dims);
      width  = VIDEO_SCALE_W(up_dims);
      height = VIDEO_SCALE_H(up_dims);
   }
#endif

   if (frame && width && height)
   {
      DXGI_FORMAT source_format = frame == RETRO_HW_FRAME_BUFFER_VALID
         ? d3d12->hw_render_texture_format
         : d3d12_frame_format(d3d12, d3d12->format);
      d3d12_texture_t *front = &d3d12->filter.history[0];
      bool history = d3d12->filter.shader_preset
         && d3d12->filter.shader_preset->history_size;
      bool borrowed;

      /* The core's next frame goes by the next index, and this one's
       * texture is read until another is shown. */
      if (frame == RETRO_HW_FRAME_BUFFER_VALID && d3d12->hw_v2.handed)
      {
         d3d12->hw_v2.handed = false;
         d3d12->hw_v2.shown  = d3d12->hw_v2.index;
         d3d12->hw_v2.index  = (d3d12->hw_v2.index + 1) % D3D12_FRAMES;
      }

      /* A frame that arrives any other way is drawn from
       * filter.history[0] as always, which is its size. */
      d3d12->hw_direct.current         = NULL;
      d3d12->hw_direct.current_gpu.ptr = 0;
      {
         unsigned tex_dims = VIDEO_SCALE_PACK(width, height);
         if (     frame == RETRO_HW_FRAME_BUFFER_VALID
               && d3d12->hw_direct.eligible
               && d3d12->hw_render_texture)
         {
            D3D12_RESOURCE_DESC desc;
            d3d12_resource_get_desc(d3d12->hw_render_texture, &desc);
            if (     (     !(d3d12->filter.shader_preset && video_info->shader_active)
                        || d3d12_preset_reads_in_place(d3d12, &desc,
                           width, height))
                  && d3d12_hw_direct_lookup(d3d12, d3d12->hw_render_texture,
                     d3d12->hw_render_texture_format,
                     &d3d12->hw_direct.current_gpu))
            {
               d3d12->hw_direct.current = d3d12->hw_render_texture;
               tex_dims = VIDEO_SCALE_PACK(desc.Width, desc.Height);
               if (     d3d12->filter.shader_preset && video_info->shader_active
                     && (desc.Width != width || desc.Height != height)
                     && !d3d12->filter.frame_rect.seen)
               {
                  d3d12->filter.frame_rect.seen = true;
                  RARCH_LOG("[D3D12] Preset reads frames where the core "
                        "leaves them.\n");
               }
            }
         }
         d3d12->views.src_dims   = tex_dims;
         d3d12->views.frame_dims = VIDEO_SCALE_PACK(width, height);
#ifdef HAVE_SLANG
         slang_rect_values(d3d12->filter.frame_rect.values,
               VIDEO_SCALE_PACK(width, height), 0, tex_dims);
#else
         (void)tex_dims;
#endif
      }
      d3d12->hw_direct.eligible        = false;

      borrowed = false;
#ifdef HAVE_TEMPORAL_UPSCALER
      borrowed = !history && d3d12->hw_direct.current
         && d3d12->hw_direct.current == d3d12->ngx_out.texture;
#endif
      if (front->desc.Width != width || front->desc.Height != height)
         d3d12->flags |= D3D12_ST_FLAG_RESIZE_RTS;
      if (front->desc.Format != source_format)
      {
         front->desc.Format = source_format;
         d3d12->flags |= D3D12_ST_FLAG_INIT_HISTORY;
         d3d12->upload.held.held_src = NULL;
         /* History initialization allocates every slot, including the
          * front. Do not allocate it twice on a format change. */
         if (!history)
            front->desc.Width = 0;
      }

      if (d3d12->filter.shader_preset)
      {
         /* the loaded LUTs, an unread one has nothing to upload */
         for (i = 0; i < d3d12->filter.shader_preset->luts; i++)
            if (d3d12->filter.luts[i].dirty)
               d3d12_lut_record(d3d12, cmd, &d3d12->filter.luts[i]);

#ifdef D3D12_ROLLING_SCANLINE_SIMULATION
         /* Rolling scanline subframes draw each pass in bands over
          * what the earlier subframes left: every pass keeps its own
          * target while they are on (d3d12_chain_borrow_target()). */
         {
            bool banded = video_info->shader_subframes > 1
               && video_info->scan_subframes;
            if (banded != d3d12->filter.rt_banded)
            {
               d3d12->filter.rt_banded = banded;
               if (!banded || d3d12->filter.rt_shared)
                  d3d12->flags |= D3D12_ST_FLAG_RESIZE_RTS;
            }
         }
#endif

         if (d3d12->flags & D3D12_ST_FLAG_RESIZE_RTS)
         {
            /* Release all Render Targets (RT) first to avoid memory fragmentation */
            for (i = 0; i < d3d12->filter.shader_preset->passes; i++)
            {
               d3d12_pass_release_rt(d3d12, &d3d12->filter.pass[i]);
               d3d12->filter.pass[i].rt.handle = NULL;
               d3d12_release_texture(d3d12, &d3d12->filter.pass[i].feedback);
               d3d12->filter.pass[i].feedback.handle = NULL;
            }
         }

         if (d3d12->filter.shader_preset->history_size)
         {
            if (d3d12->flags & D3D12_ST_FLAG_INIT_HISTORY)
            {
               front->srv_mapping = frame != RETRO_HW_FRAME_BUFFER_VALID
                  && source_format == DXGI_FORMAT_R10G10B10A2_UNORM
                  ? D3D12_FRAME_MAPPING_2101010 : 0;
               d3d12_chain_init_history(d3d12, &d3d12->filter, width, height);
               d3d12->flags &= ~D3D12_ST_FLAG_INIT_HISTORY;
               d3d12->upload.held.held_src = NULL;
            }
            else
            {
               int k;
               /* TODO/FIXME: what about frame-duping ?
                * maybe clone d3d12_texture_t with AddRef */
               d3d12_texture_t tmp =
                  d3d12->filter.history[d3d12->filter.shader_preset->history_size];
               for (k = d3d12->filter.shader_preset->history_size; k > 0; k--)
                  d3d12->filter.history[k] = d3d12->filter.history[k - 1];
               d3d12->filter.history[0] = tmp;
               d3d12->upload.held.held_src = NULL;
            }

            /* History rotation moves texture[0] to a history slot,
             * but the SW framebuffer the core wrote into lives in
             * d3d12->sw_fb, not in any of the rotated d3d12_texture_t
             * slots, so the GPU upload below sources from the lent
             * buffer regardless of which physical texture is in the
             * front slot. */
         }
      }

      d3d12_frame_storage(d3d12, width, height, borrowed);
      d3d12_frame_remap(d3d12, front, frame != RETRO_HW_FRAME_BUFFER_VALID);

      d3d12->filter.rot = (uint8_t)d3d12_base_rot(d3d12);
      if (     (d3d12->flags & D3D12_ST_FLAG_RESIZE_RTS)
            || (   d3d12->filter.shader_preset
                && (d3d12->filter.rt_rot & 1u) != (d3d12->filter.rot & 1u)))
      {
         d3d12_chain_init_render_targets(d3d12, &d3d12->filter, width,
               height, &d3d12->vp);
         d3d12->flags &= ~D3D12_ST_FLAG_RESIZE_RTS;
      }

      if (frame == RETRO_HW_FRAME_BUFFER_VALID && d3d12->hw_direct.current)
      {
         /* Version 2, nothing between the core's texture and the screen
          * but the draw further down: no copy. The draw is what reads
          * the texture, so it is what the core waits for. */
         d3d12->hw_v2.frame_took_texture = true;
         d3d12->hw_render_texture        = NULL;
      }
      else if (frame == RETRO_HW_FRAME_BUFFER_VALID)
      {
         D3D12_BOX src_box;
         D3D12_TEXTURE_COPY_LOCATION src, dst;

         src_box.left   = 0;
         src_box.top    = 0;
         src_box.front  = 0;
         src_box.right  = width;
         src_box.bottom = height;
         src_box.back   = 1;

         src.pResource        = d3d12->hw_render_texture;
         src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
         src.SubresourceIndex = 0;

         dst.pResource        = d3d12->filter.history[0].handle;
         dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
         dst.SubresourceIndex = 0;

         D3D12_RESOURCE_TRANSITION(
               cmd,
               d3d12->filter.history[0].handle,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
               D3D12_RESOURCE_STATE_COPY_DEST);

         cmd->lpVtbl->CopyTextureRegion(
               cmd, &dst, 0, 0, 0, &src, &src_box);
         d3d12->hw_v2.frame_took_texture = true;

         D3D12_RESOURCE_TRANSITION(
               cmd,
               d3d12->filter.history[0].handle,
               D3D12_RESOURCE_STATE_COPY_DEST,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

         d3d12->hw_render_texture = NULL;
      }
      else
      {
         D3D12_BOX window;
         unsigned  slot;
         /* A frame the core rendered into a lent framebuffer
          * (d3d12->sw_fb) is read out of it by the GPU. Decided by
          * where the pushed pointer lies, not by whether the loan was
          * asked for: a core may ask and then push its own buffer, or
          * a dupe, and a core that crops overscan by offset pushes a
          * pointer partway into the loan with the window's size
          * (beetle-psx does) - the copy takes that window. */
         D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout;
         /* The GPU copies between like formats only: a frame whose
          * format the device cannot sample is converted instead. */
         bool gpu_copies = d3d12_frame_format(d3d12, d3d12->format)
            == d3d12->format;
         sw_src.buffer = NULL;
         sw_src.frame  = frame;
         sw_src.pitch  = pitch;
         /* The cached frame redrawn: already in history[0], drawn from
          * there again. Not while views take the frame. */
         if (     !video_info->views.num_views
               && d3d12->format == d3d12->upload.format
               && video_frame_held_is(&d3d12->upload.held, frame,
                  VIDEO_SCALE_PACK(width, height), pitch, video_info))
            sw_kept = true;
         else if (gpu_copies && d3d12_frame_mem_window(d3d12, frame,
                  width, height, pitch, &slot, &layout, &window))
         {
            /* In one of the threaded wrapper's frame buffers: copied
             * out where the push or the core put it */
            GFX_INSTR_INC(GFX_INSTR_FRAME_MEM);
            sw_src.buffer                = d3d12->frame_mem[slot].buffer;
            sw_src.layout                = layout;
            sw_src.window                = window;
            d3d12->frame_mem[slot].fence = d3d12->queue.fenceValue + 1;
         }
         else if (gpu_copies && d3d12_sw_fb_window(d3d12, frame,
                  width, height, pitch, &slot, &window))
         {
            GFX_INSTR_INC(GFX_INSTR_FRAME_LENT_WINDOW);
            sw_src.buffer            = d3d12->sw_fb.buffer[slot];
            sw_src.layout            = d3d12->sw_fb.layout;
            sw_src.window            = window;
            /* This frame's list copies out of it, and signals the
             * next fence value at its end. */
            d3d12->sw_fb.fence[slot] = d3d12->queue.fenceValue + 1;
            d3d12->sw_fb.last        = slot;
         }
         else
            GFX_INSTR_INC(GFX_INSTR_FRAME_COPY_HOST);
         /* Copied into history[0] once the views are known: through a
          * preset they may have each view written straight in */
         sw_pending = !sw_kept;
         if (!sw_kept)
            d3d12->upload.held.held_src = NULL;
      }
   }
   cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->frame.vbo_view);

#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   views_placed = d3d12_views_placed(video_info);
   d3d12_vv_own_take(d3d12, &d3d12->views.own, &d3d12->views.chains,
         &video_info->views, views_placed, 0);
#endif
   memset(&view_picks, 0, sizeof(view_picks));
   views = d3d12_views_setup(d3d12, video_info, frame,
#ifdef HAVE_DXGI_HDR
         d3d12_views_content(d3d12, video_info->shader_active)
            != D3D12_VIEWS_CONTENT_SDR, &views_blend,
#else
         false, &views_blend,
#endif
         &views_direct, &views_in_place, &views_copies, view_chains,
         view_rects, &view_picks);
#if defined(HAVE_SLANG) && (defined(HAVE_SPIRV_CROSS) || defined(HAVE_RSLC))
   d3d12_vv_own_settle_templates(d3d12, &d3d12->views.own,
         &d3d12->views.chains, &video_info->views,
         (views ? view_picks.wanted : 0)
         | d3d12_views_windows_wanted(d3d12, video_info), views_placed,
         0, 0);
   d3d12_own_luts_record(d3d12);
#endif
   /* Also uploaded as the stock path does for views drawn straight from
    * it beside them, here or in a screen window; the preset views copy
    * theirs out of it */
   sw_upload = sw_pending && (!views_copies || views_direct
#ifdef D3D12_WINDOWS
         || d3d12_windows_stocked(d3d12, video_info)
#endif
         );
   if (sw_pending && !sw_upload && !d3d12->views.written_seen)
   {
      d3d12->views.written_seen = true;
      RARCH_LOG("[D3D12] Views' presets have each view of a software "
            "frame written straight in.\n");
   }
   if (sw_upload)
   {
      d3d12_sw_upload(d3d12, &d3d12->filter.history[0], &sw_src, 0, 0,
            width, height);
      if (!(  d3d12->filter.shader_preset
            && d3d12->filter.shader_preset->history_size))
      {
         video_frame_held_set(&d3d12->upload.held, frame,
               VIDEO_SCALE_PACK(width, height), pitch, video_info);
         d3d12->upload.format = d3d12->format;
      }
   }
   sw_pending = sw_pending && !sw_upload;
   /* d3d12->vp is the whole window while views draw. */
   if (views != d3d12->views.active)
   {
      d3d12->views.active = views;
      d3d12_update_viewport(d3d12, views);
   }
   /* With no map: whether one would be drawn whole */
   if (!video_views_chains_behind(&d3d12->views.chains, &video_info->views))
      retro_atomic_store_release_int(&d3d12->views.fallback,
            (video_info->views.num_views ? !views
             : d3d12_views_whole(d3d12, video_info->shader_active,
                     video_info->shader_subframes > 1
                  && video_info->scan_subframes)) ? 1 : 0);
   d3d12_views_publish(d3d12);

   texture = d3d12->filter.history;

   if (d3d12->filter.shader_preset && video_info->shader_active && !views)
   {
      const video_frame_info_t *rolling = NULL;
      bool one_subframe = black_frame_insertion || nonblock_state
         || runloop_is_slowmotion || runloop_is_paused
         || (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE);
#ifdef D3D12_ROLLING_SCANLINE_SIMULATION
      if (     !one_subframe && video_info->shader_subframes > 1
            && video_info->scan_subframes)
         rolling = video_info;
#endif
      cmd->lpVtbl->SetGraphicsRootSignature(cmd,
            d3d12->desc.sl_rootSignature);

      /* The passes read the core's texture in place of history[0],
       * repeats included; it is readable for them and put back after,
       * and the core waits for them as for the stock draw. */
      if (d3d12->hw_direct.current)
      {
         D3D12_RESOURCE_TRANSITION(
               cmd,
               d3d12->hw_direct.current,
               D3D12_RESOURCE_STATE_COPY_SOURCE,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
         d3d12->hw_v2.frame_took_texture = true;
      }

      d3d12->filter.rot = (uint8_t)d3d12_base_rot(d3d12);
      if ((d3d12->filter.rt_rot & 1u) != (d3d12->filter.rot & 1u))
      {
         unsigned fw = d3d12->filter.history[0].desc.Width
            ? d3d12->filter.history[0].desc.Width
            : VIDEO_SCALE_W(d3d12->views.frame_dims);
         unsigned fh = d3d12->filter.history[0].desc.Height
            ? d3d12->filter.history[0].desc.Height
            : VIDEO_SCALE_H(d3d12->views.frame_dims);
         if (fw && fh)
            d3d12_chain_init_render_targets(d3d12, &d3d12->filter, fw, fh,
                  &d3d12->vp);
      }
      d3d12_chain_frame(d3d12, &d3d12->filter, video_info, frame_count,
            one_subframe);
      texture = d3d12_chain_render(d3d12, &d3d12->filter,
            d3d12->hw_direct.current, rolling);
#ifdef HAVE_DXGI_HDR
      if (use_back_buffer && d3d12_hdr_borrow_final(d3d12, texture, video_info))
      {
         hdr_borrowed = true;
         use_back_buffer = false;
      }
#endif

      if (d3d12->hw_direct.current)
         D3D12_RESOURCE_TRANSITION(
               cmd,
               d3d12->hw_direct.current,
               D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
               D3D12_RESOURCE_STATE_COPY_SOURCE);
   }

#ifdef HAVE_DXGI_HDR
   if ((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) && use_back_buffer)
      d3d12_hdr_content_target(d3d12, video_width, video_height,
            back_buffer_format);
#endif

   if (texture && !views)
   {
      cmd->lpVtbl->SetGraphicsRootSignature(cmd,
            d3d12->desc.rootSignature);

#ifdef HAVE_DXGI_HDR
      if((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
            && !use_back_buffer)
      {
         cmd->lpVtbl->SetPipelineState(cmd, d3d12->pipes[VIDEO_SHADER_STOCK_NOBLEND_HDR]);

         {
            d3d12->hdr.ubo_values.source_size.width   = hdr_borrowed ? texture->desc.Width : width;
            d3d12->hdr.ubo_values.source_size.height  = hdr_borrowed ? texture->desc.Height : height;

            d3d12->hdr.ubo_values.output_size.width   = d3d12->filter.output_size.x;
            d3d12->hdr.ubo_values.output_size.height  = d3d12->filter.output_size.y;

            /* Already in ubo_values via the poke or the menu
             * suppression around this frame; the settings re-read
             * was redundant and a live read. */

            d3d12_hdr_content_ubo(d3d12, video_info->shader_active,
                  d3d12_hdr_output_mode(d3d12),
                  &d3d12->hdr.ubo_values.inverse_tonemap,
                  &d3d12->hdr.ubo_values.hdr10,
                  &d3d12->hdr.ubo_values.hdr_mode);

            d3d12_hdr_write(d3d12, D3D12_HDR_GAME_OFFSET);

            cmd->lpVtbl->SetGraphicsRootConstantBufferView(
                  cmd, ROOT_ID_UBO,
                  d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot)
                     + D3D12_HDR_GAME_OFFSET);
         }     
      }
      else
#endif
      {
         cmd->lpVtbl->SetPipelineState(cmd,
               d3d12->pipes[VIDEO_SHADER_STOCK_NOBLEND]);

         cmd->lpVtbl->SetGraphicsRootConstantBufferView(
               cmd, ROOT_ID_UBO,
               d3d12_frame_mvp(d3d12));
      }

      /* The core's own texture when the frame was handed over that way
       * and no shader pass has put another in its place; SDR and HDR
       * draw the frame through this one binding alike. */
      draw_direct = d3d12->hw_direct.current
         && texture == d3d12->filter.history;
      /* A dupe (video_refresh(NULL)) draws the core's texture again
       * without going through the handoff above, which is where the
       * flag is otherwise set. wait_sync_index promises the core that
       * the frontend is done with every use of the texture, so the
       * done fence must be signalled behind this list too, or the core
       * writes the texture while this draw still reads it. */
      if (draw_direct)
         d3d12->hw_v2.frame_took_texture = true;
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd,
            ROOT_ID_TEXTURE_T,
            draw_direct
            ? d3d12->hw_direct.current_gpu
            : texture->gpu_descriptor[0]);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd,
            ROOT_ID_SAMPLER_T,
            d3d12->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);
   }

   d3d12->chain.frame_index = DXGIGetCurrentBackBufferIndex(
         d3d12->chain.handle);

#ifdef HAVE_DXGI_HDR
   /* Copy over back buffer to swap chain render targets */
   if ((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) && use_back_buffer)
   {
      d3d12->chain.current_rt_format = d3d12->chain.back_buffer.desc.Format;

      cmd->lpVtbl->OMSetRenderTargets(
            cmd, 1,
            &d3d12->chain.back_buffer.rt_view,
            FALSE, NULL);
      cmd->lpVtbl->ClearRenderTargetView(
            cmd,
            d3d12->chain.back_buffer.rt_view,
            d3d12->chain.clearcolor,
            0, NULL);
   }
   else
#endif
   {
      d3d12->chain.current_rt_format = d3d12->chain.formats[d3d12->chain.bit_depth];

      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->chain.renderTargets[d3d12->chain.frame_index],
            D3D12_RESOURCE_STATE_PRESENT,
            D3D12_RESOURCE_STATE_RENDER_TARGET);

      cmd->lpVtbl->OMSetRenderTargets(
            cmd, 1,
            &d3d12->chain.desc_handles[d3d12->chain.frame_index],
            FALSE, NULL);
      cmd->lpVtbl->ClearRenderTargetView(
            cmd,
            d3d12->chain.desc_handles[d3d12->chain.frame_index],
            d3d12->chain.clearcolor,
            0, NULL);
   }

   cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->frame.viewport);

#ifdef D3D12_ROLLING_SCANLINE_SIMULATION
   if (      (video_info->shader_subframes > 1)
         &&  (video_info->scan_subframes)
         &&  !black_frame_insertion
         &&  !nonblock_state
         &&  !runloop_is_slowmotion
         &&  !runloop_is_paused
         &&  (!(d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE)))
   {
      D3D12_RECT scissor_rect;

      scissor_rect.left   = 0;
      scissor_rect.top    = (unsigned int)(((float)video_height / (float)video_info->shader_subframes)
            * (float)video_info->current_subframe);
      scissor_rect.right  = video_width ;
      scissor_rect.bottom = (unsigned int)(((float)video_height / (float)video_info->shader_subframes)
            * (float)(video_info->current_subframe + 1));

      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &scissor_rect);
   }
   else
#endif /* D3D12_ROLLING_SCANLINE_SIMULATION  */
   {
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->frame.scissorRect);
   }

   /* The core leaves its texture in required_state, which is
    * COPY_SOURCE, and expects to find it there. It is made readable for
    * this one draw and put back, on every frame that draws from it,
    * repeats included. */
   /* Views read the core's texture as the stock draw does. */
   if (views && d3d12->hw_direct.current)
   {
      draw_direct                     = true;
      d3d12->hw_v2.frame_took_texture = true;
   }

   if (draw_direct)
      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->hw_direct.current,
            D3D12_RESOURCE_STATE_COPY_SOURCE,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

   if (views)
   {
      views_src.frame_count  = frame_count;
      views_src.res          = draw_direct ? d3d12->hw_direct.current
         : d3d12->filter.history[0].handle;
      views_src.view         = draw_direct ? d3d12->hw_direct.current_gpu
         : d3d12->filter.history[0].gpu_descriptor[0];
      views_src.sw           = sw_pending ? &sw_src : NULL;
      views_src.direct       = views_direct;
      views_src.stock        = !video_info->shader_active
         || !d3d12->filter.shader_preset
         || !d3d12->filter.shader_preset->passes;
      views_src.in_place     = views_in_place;
      views_src.fresh        = frame != NULL;
      views_src.one_subframe = black_frame_insertion || nonblock_state
         || runloop_is_slowmotion || runloop_is_paused
         || (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE);
      d3d12_views_render(d3d12, video_info, &video_info->views_layout,
            video_info->dims, &d3d12->views.canvas, view_chains, &view_picks,
            view_rects,
#ifdef HAVE_DXGI_HDR
            ((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) && use_back_buffer)
            ? d3d12->chain.back_buffer.rt_view :
#endif
            d3d12->chain.desc_handles[d3d12->chain.frame_index], views_blend,
            &views_src);
   }
   else
      cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);

   if (draw_direct)
      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->hw_direct.current,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_COPY_SOURCE);

#ifdef HAVE_DXGI_HDR
   /* Copy over back buffer to swap chain render targets */
   if ((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) && use_back_buffer)
   {
      /* Opaque. This is the core's frame going onto a swapchain image
       * that was cleared a few lines down; there is nothing under it to
       * blend with, and the alpha it carries is whatever the core left
       * in its texture. STOCK_HDR blends with source alpha, and the HDR
       * shader passes the sampled alpha through, so a hardware core
       * whose render target holds the guest's alpha was composited
       * at that alpha over the clear colour: a black picture with HDR
       * on, with the widgets and overlay drawn over it as usual. A
       * software frame is XRGB and reads as opaque, which is why only
       * hardware cores showed it, and only once something (a menu, an
       * overlay) had put the frame through the back buffer. The SDR
       * path has always drawn the frame with blending off. */
      cmd->lpVtbl->SetPipelineState(cmd, d3d12->pipes[VIDEO_SHADER_STOCK_NOBLEND_HDR]);

      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->chain.renderTargets[d3d12->chain.frame_index],
            D3D12_RESOURCE_STATE_PRESENT,
            D3D12_RESOURCE_STATE_RENDER_TARGET);

      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->chain.back_buffer.handle,
            D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

      d3d12->chain.current_rt_format = back_buffer_format;

      cmd->lpVtbl->OMSetRenderTargets(
            cmd, 1, &d3d12->chain.desc_handles[d3d12->chain.frame_index],
            FALSE, NULL);
      cmd->lpVtbl->ClearRenderTargetView(
            cmd, d3d12->chain.desc_handles[d3d12->chain.frame_index],
            d3d12->chain.clearcolor, 0, NULL);

      cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);

      cmd->lpVtbl->SetGraphicsRootSignature(cmd, d3d12->desc.rootSignature);
#ifdef HAVE_DXGI_HDR
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_PC,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot)
            + D3D12_HDR_SPRITE_OFFSET);
#endif
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
            d3d12->chain.back_buffer.gpu_descriptor[0]);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
            d3d12->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);

      {
         const float    prev_iscanlines            = d3d12->hdr.ubo_values.scanlines;
         const float    prev_inverse_tonemap       = d3d12->hdr.ubo_values.inverse_tonemap;
         const float    prev_hdr10                 = d3d12->hdr.ubo_values.hdr10;
         const unsigned prev_hdr_mode              = d3d12->hdr.ubo_values.hdr_mode;

         d3d12->hdr.ubo_values.source_size.width   = d3d12->filter.output_size.x;
         d3d12->hdr.ubo_values.source_size.height  = d3d12->filter.output_size.y;

         d3d12->hdr.ubo_values.output_size.width   = d3d12->filter.output_size.x;
         d3d12->hdr.ubo_values.output_size.height  = d3d12->filter.output_size.y;

         d3d12->hdr.ubo_values.scanlines           = 0.0f;

         d3d12_hdr_content_ubo(d3d12, video_info->shader_active,
               d3d12_hdr_output_mode(d3d12),
               &d3d12->hdr.ubo_values.inverse_tonemap,
               &d3d12->hdr.ubo_values.hdr10,
               &d3d12->hdr.ubo_values.hdr_mode);

         /* The game draw did not use the HDR UBO on this path. The UI
          * composite must leave this queued draw intact. */
         d3d12_hdr_write(d3d12, D3D12_HDR_GAME_OFFSET);

         cmd->lpVtbl->SetGraphicsRootConstantBufferView(
               cmd, ROOT_ID_UBO,
               d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot)
                  + D3D12_HDR_GAME_OFFSET);

         d3d12->hdr.ubo_values.scanlines           = prev_iscanlines;
         d3d12->hdr.ubo_values.inverse_tonemap     = prev_inverse_tonemap;
         d3d12->hdr.ubo_values.hdr10               = prev_hdr10;
         d3d12->hdr.ubo_values.hdr_mode            = prev_hdr_mode;
      }

      cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);

      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->chain.back_buffer.handle,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_RENDER_TARGET);

      cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->frame.viewport);
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->frame.scissorRect);       
   }
#endif

   /* As the main thread laid the UI out, also in a frame drawn whole:
    * it lays out later frames whole once it reads the fallback. */
   /* Under HDR output the UI is drawn whole, into the HDR UI target */
   views_per_eye = video_views_ui_per_eye(&video_info->views,
         &video_info->views_layout,
         d3d12_views_allowed(d3d12) && d3d12_views_ui_per_eye_ok(d3d12));
   /* A real frame without it frees the UI layer. */
   if (frame && !views_per_eye)
      d3d12_vv_target_drop(d3d12, &d3d12->views.ui_target,
            &d3d12->views.ui);
   /* Drawn and composited only when there is UI; overlays are hidden. */
   views_ui = VIDEO_VIEWS_UI_WANTED(views_per_eye,
         (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE), msg, statistics_show,
         video_info->widgets_visible)
      && d3d12->views.rect
      && d3d12_vv_target_ensure(d3d12, &d3d12->views.ui_target,
            &d3d12->views.ui, video_info->views_layout.ui_dims);
   if (views_ui)
      d3d12_views_ui_begin(d3d12, video_info);

#ifdef HAVE_DXGI_HDR
   /* Menu pipelines match the FP16 UI target. */
   if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
   {
      d3d12->chain.current_rt_format = DXGI_FORMAT_R16G16B16A16_FLOAT;
      cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
            d3d12->pipes[VIDEO_SHADER_STOCK_BLEND],
            d3d12->pipes[VIDEO_SHADER_STOCK_BLEND_HDR],
            d3d12->sprites.pipe_stock_blend_f16));
   }
   else
#endif
      cmd->lpVtbl->SetPipelineState(cmd, d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);
   cmd->lpVtbl->SetGraphicsRootSignature(cmd, d3d12->desc.rootSignature);
#ifdef HAVE_DXGI_HDR
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_PC,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot)
            + D3D12_HDR_SPRITE_OFFSET);
#endif

   message_visible                    = ((statistics_show) && (osd_params)) || (msg && *msg);

#ifdef HAVE_DXGI_HDR
   if ((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) &&
         (    (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE) 
              || (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE) 
              || message_visible
#ifdef HAVE_GFX_WIDGETS       
              || widgets_visible
#endif
         ))
   {
      d3d12->chain.current_rt_format = d3d12->chain.ui_buffer.desc.Format;

      cmd->lpVtbl->OMSetRenderTargets(
            cmd, 1,
            &d3d12->chain.ui_buffer.rt_view,
            FALSE, NULL);
      /* TODO/FIXME - fix this warning that shows up with Debug logging
       * EXECUTIONWARNING #820: CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE
       * We need to set clear value during resource creation to NULL for
       * D3D12_RESOURCE_DIMENSION_BUFFER, yet we get spammed with this
       * warning
       */

      {
         float clear_colour[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
         cmd->lpVtbl->ClearRenderTargetView(
               cmd,
               d3d12->chain.ui_buffer.rt_view,
               clear_colour,
               0, NULL);
      }
   }
#endif



   d3d12->bloom.target = views_ui ? d3d12->views.ui.rt_view
      : d3d12->chain.desc_handles[d3d12->chain.frame_index];
   d3d12->bloom.target_tex = views_ui ? &d3d12->views.ui : NULL;
#ifdef HAVE_DXGI_HDR
   if (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
   {
      d3d12->bloom.target     = d3d12->chain.ui_buffer.rt_view;
      d3d12->bloom.target_tex = &d3d12->chain.ui_buffer;
   }
#endif
   d3d12_sprites_begin(d3d12);

#ifdef HAVE_OVERLAY
   /* Touch overlays would straddle both eyes. */
   if (     (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE) && overlay_behind_menu
         && !views_per_eye && !overlay_away)
      d3d12_render_overlay(d3d12,
            (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_FULLSCREEN)
            ? &d3d12->chain.viewport : &d3d12->frame.viewport,
            (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_FULLSCREEN)
            ? &d3d12->chain.scissorRect : &d3d12->frame.scissorRect);
#endif

#ifdef HAVE_MENU
#ifndef HAVE_GFX_WIDGETS
   if (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE)
#endif
   {
      cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
   }
#endif

#ifdef HAVE_MENU
   if (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE)
   {
      bool post_menu = menu_driver_frame_before_texture(menu_is_alive, video_info);
      d3d12_menu_texture_draw(d3d12);
      if (post_menu)
         menu_driver_frame_after_texture(video_info);
   }
   else
#endif
      if (statistics_show)
      {
         if (osd_params)
         {
#ifdef HAVE_DXGI_HDR
            cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
                  d3d12->sprites.pipe_blend, d3d12->sprites.pipe_blend_hdr, d3d12->sprites.pipe_blend_f16));
#else
            cmd->lpVtbl->SetPipelineState(cmd, d3d12->sprites.pipe_blend);
#endif
            cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
            cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
            cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
            font_driver_render_msg(d3d12, stat_text, video_info->stat_text_len,
                  (const struct font_params*)osd_params, NULL);
         }
      }
#ifdef HAVE_OVERLAY
   if (     (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE) && !overlay_behind_menu
         && !views_per_eye && !overlay_away)
      d3d12_render_overlay(d3d12,
            (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_FULLSCREEN)
            ? &d3d12->chain.viewport : &d3d12->frame.viewport,
            (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_FULLSCREEN)
            ? &d3d12->chain.scissorRect : &d3d12->frame.scissorRect);
#endif

#ifdef HAVE_GFX_WIDGETS
   if (widgets_active)
   {
      /* d3d12_render_overlay binds d3d12->overlays.vbo_view as
       * the input vertex buffer and may set frame.viewport /
       * frame.scissorRect (when the overlay isn't fullscreen).
       * Restore the same sprite-pipeline state the OSD-msg
       * block below uses, so widget draws land against the
       * sprite vbo with a screen-space viewport.  Without this
       * the widget state machine still runs and writes to
       * sprites.vbo, but the GPU draws read from
       * overlays.vbo_view → silent no-op on screen, which is
       * the symptom users see when an overlay is active.
       *
       * The PSO has to be reset too even though
       * d3d12_render_overlay also uses sprites.pipe_blend,
       * because in HDR mode the OSD block selects
       * pipe_blend_hdr and we want to match. */
#ifdef HAVE_DXGI_HDR
      cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
            d3d12->sprites.pipe_blend, d3d12->sprites.pipe_blend_hdr, d3d12->sprites.pipe_blend_f16));
#else
      cmd->lpVtbl->SetPipelineState(cmd, d3d12->sprites.pipe_blend);
#endif
      cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
      gfx_widgets_frame(video_info);
   }
#endif

   if (msg && *msg)
   {
#ifdef HAVE_DXGI_HDR
      cmd->lpVtbl->SetPipelineState(cmd, d3d12_rt_pipe(d3d12,
            d3d12->sprites.pipe_blend, d3d12->sprites.pipe_blend_hdr, d3d12->sprites.pipe_blend_f16));
#else
      cmd->lpVtbl->SetPipelineState(cmd, d3d12->sprites.pipe_blend);
#endif
      cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);
      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->sprites.vbo_view);
      font_driver_render_msg(d3d12, msg, strlen(msg), NULL, NULL);
   }
   d3d12->flags &= ~D3D12_ST_FLAG_SPRITES_ENABLE;

   if (views_ui)
      d3d12_views_ui_end(d3d12, video_info,
            d3d12->chain.desc_handles[d3d12->chain.frame_index]);

#if defined(_WIN32) && !defined(__WINRT__)
   video_driver_update_title(NULL);
#endif

#ifdef HAVE_DXGI_HDR
   /* Copy over back buffer to swap chain render targets */
   if ((d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE) && 
         (    (d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE) 
              || (d3d12->flags & D3D12_ST_FLAG_OVERLAYS_ENABLE) 
              || message_visible
#ifdef HAVE_GFX_WIDGETS       
              || widgets_visible
#endif
         ))
   {
      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->chain.ui_buffer.handle,
            D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      cmd->lpVtbl->SetPipelineState(cmd, d3d12->pipes[VIDEO_SHADER_STOCK_HDR]);

      d3d12->chain.current_rt_format = back_buffer_format;

      cmd->lpVtbl->OMSetRenderTargets(
            cmd, 1, &d3d12->chain.desc_handles[d3d12->chain.frame_index],
            FALSE, NULL);

      cmd->lpVtbl->SetGraphicsRootSignature(cmd, d3d12->desc.rootSignature);
#ifdef HAVE_DXGI_HDR
   cmd->lpVtbl->SetGraphicsRootConstantBufferView(cmd, ROOT_ID_PC,
         d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot)
            + D3D12_HDR_SPRITE_OFFSET);
#endif
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_TEXTURE_T,
            d3d12->chain.ui_buffer.gpu_descriptor[0]);
      cmd->lpVtbl->SetGraphicsRootDescriptorTable(cmd, ROOT_ID_SAMPLER_T,
            d3d12->samplers[RARCH_FILTER_UNSPEC][RARCH_WRAP_DEFAULT]);

      {
         const float    prev_iscanlines            = d3d12->hdr.ubo_values.scanlines;
         const float    prev_inverse_tonemap       = d3d12->hdr.ubo_values.inverse_tonemap;
         const float    prev_hdr10                 = d3d12->hdr.ubo_values.hdr10;
         const unsigned prev_hdr_mode              = d3d12->hdr.ubo_values.hdr_mode;
         const float    prev_paper_white_nits      = d3d12->hdr.ubo_values.paper_white_nits;

         d3d12->hdr.ubo_values.scanlines           = 0.0f;

         /* Menu/overlay composite: use menu_nits for SDR menu brightness */
         d3d12->hdr.ubo_values.paper_white_nits    = d3d12->hdr.menu_nits;

         if (d3d12_hdr_output_mode(d3d12) == 2) /* scRGB: menu source is SDR */
         {
            d3d12->hdr.ubo_values.inverse_tonemap  = 0.0f;
            d3d12->hdr.ubo_values.hdr10            = 0.0f;
            d3d12->hdr.ubo_values.hdr_mode         = 2;
         }
         else /* HDR10: the back buffer was cleared to transparent black
               * before the UI drew into it, so by this pass it holds only
               * the SDR UI -- the game reached the swapchain through the
               * back-buffer pass above and this pass alpha-blends the UI
               * over it.  Encode the UI at menu_nits, exactly as the d3d11
               * driver does.  Passing it through instead lands SDR code
               * values raw in the PQ swapchain, where code 1.0 means
               * 10000 nits: menu brightness pinned at maximum and the
               * (HDR) Menu Brightness setting inert. */
         {
            d3d12->hdr.ubo_values.inverse_tonemap  = 1.0f;
            d3d12->hdr.ubo_values.hdr10            = 1.0f;
            d3d12->hdr.ubo_values.hdr_mode         = 0;
         }

         d3d12_hdr_write(d3d12, D3D12_HDR_POST_OFFSET);

         cmd->lpVtbl->SetGraphicsRootConstantBufferView(
               cmd, ROOT_ID_UBO,
               d3d12_cb_slot(&d3d12->ubo_view, d3d12->queue.slot)
                  + D3D12_HDR_POST_OFFSET);

         d3d12->hdr.ubo_values.scanlines           = prev_iscanlines;
         d3d12->hdr.ubo_values.inverse_tonemap     = prev_inverse_tonemap;
         d3d12->hdr.ubo_values.hdr10               = prev_hdr10;
         d3d12->hdr.ubo_values.hdr_mode            = prev_hdr_mode;
         d3d12->hdr.ubo_values.paper_white_nits    = prev_paper_white_nits;
      }

      cmd->lpVtbl->IASetVertexBuffers(cmd, 0, 1, &d3d12->frame.vbo_view);

      cmd->lpVtbl->IASetPrimitiveTopology(cmd, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

      cmd->lpVtbl->RSSetViewports(cmd, 1, &d3d12->chain.viewport);
      cmd->lpVtbl->RSSetScissorRects(cmd, 1, &d3d12->chain.scissorRect);

      cmd->lpVtbl->DrawInstanced(cmd, 4, 1, 0, 0);

      D3D12_RESOURCE_TRANSITION(
            cmd,
            d3d12->chain.ui_buffer.handle,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            D3D12_RESOURCE_STATE_RENDER_TARGET
            );
   }
#endif

   D3D12_RESOURCE_TRANSITION(
         cmd,
         d3d12->chain.renderTargets[d3d12->chain.frame_index],
         D3D12_RESOURCE_STATE_RENDER_TARGET,
         D3D12_RESOURCE_STATE_PRESENT);

#ifdef D3D12_WINDOWS
   /* Into this frame's list, presented once it executes. Not from the
    * BFI light dupes. */
   if (     (video_info->windows || d3d12->windows.held.live
            || d3d12->windows.held.failed || d3d12->windows.held.closed
            || (d3d12->windows.held.closed_screens
               && !video_info->windows_suppressed))
         && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
      d3d12_windows_record(d3d12, video_info, views, draw_direct,
            view_chains, &views_src);
#endif

   /* Recorded into this frame's list, so it executes with it. Not
    * from the BFI light dupes, which recurse in here with the dupe
    * lock held and would only copy the same image again. */
   if (     video_info->retain_output
         && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
   {
      d3d12_retain_backbuffer(d3d12, cmd);
      d3d12->chain.retained_light = 1;
      d3d12->chain.retained_dark  = 0;
   }

   /* The recorder's copy of this frame, in this frame's list; the
    * fence behind the list tells read_viewport when it can be read.
    * Torn down when recording stops. */
   d3d12_record_reclaim(d3d12);
   d3d12->record.streaming = video_info->gpu_recording;
   if (     (video_info->gpu_recording || d3d12->record.shot)
         && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
      d3d12_record_capture(d3d12, cmd, d3d12->record.streaming);
   else if (!video_info->gpu_recording && d3d12->record.enable)
      d3d12_record_free(d3d12);

#ifdef HAVE_PYROWAVE
   retro_atomic_store_release_int(&d3d12->pyrowave_format, (int)d3d12->chain.formats[d3d12->chain.bit_depth]);
   if (video_info->recording_pyrowave && !video_info->recording_pyrowave_receive)
      record_pyrowave_d3d12_frame(video_info->recording_gpu, cmd,
            d3d12->queue.fence, d3d12->queue.fenceValue + 1,
            d3d12->chain.renderTargets[d3d12->chain.frame_index],
            d3d12->chain.formats[d3d12->chain.bit_depth], d3d12->vp.full_dims,
            d3d12->vp.pos, d3d12->vp.dims, d3d12_hdr_output_mode(d3d12),
            video_info->recording_gpu_timestamp, video_info->recording_pyrowave_duration,
            video_info->recording_gpu_capture && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK));
   if (pyrowave_image)
      D3D12_RESOURCE_TRANSITION(cmd, pyrowave_image,
            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
#endif
#ifdef HAVE_PYROWAVE
   if (video_info->recording_pyrowave)
   {
      if (!d3d12_pyrowave_execute(d3d12, video_info->recording_pyrowave_receive
               ? video_info->recording_gpu : NULL))
      {
         DXGI_LATENCY_UNUSED(d3d12->chain.latency_owed);
         return true;
      }
   }
   else
#endif
      d3d12_cmd_execute(d3d12);
   d3d12_hw_direct_submitted(d3d12);
#ifdef HAVE_TEMPORAL_UPSCALER
   if (d3d12->ngx)
      d3d12_upscaler_frame_done(d3d12->ngx);
#endif
   if (!video_info->recording_pyrowave && video_info->recording_gpu_capture
         && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
      record_nvenc_gpu_capture(video_info->recording_gpu,
            d3d12->chain.renderTargets[d3d12->chain.frame_index],
            D3D12_RESOURCE_STATE_PRESENT, d3d12->vp.pos, d3d12->vp.dims,
            video_info->recording_gpu_timestamp, d3d12_hdr_output_mode(d3d12));
   d3d12_record_signal(d3d12);
#ifdef D3D12_WINDOWS
   if (d3d12->windows.held.live)
      d3d12_windows_present(d3d12, video_info);
#endif

   /* Version 2: the core's texture is the core's again once this list,
    * which copied from it, has executed. Signalled on the queue, behind
    * the list; wait_sync_index is what waits. */
   if (d3d12->hw_v2.frame_took_texture)
   {
      d3d12->hw_v2.frame_took_texture = false;
      if (d3d12->hw_v2.done)
      {
         d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
               d3d12->hw_v2.done, ++d3d12->hw_v2.done_value);
         d3d12->hw_v2.slot_value[d3d12->hw_v2.shown] = d3d12->hw_v2.done_value;
      }
   }

   if (vsync && d3d12->wait_for_vblank < 0)
   {
      d3d12_wait_for_vblank(d3d12);
      d3d12_present(d3d12, 0, (present_flags | DXGI_PRESENT_ALLOW_TEARING));
   }
   else
      d3d12_present(d3d12, d3d12->chain.swap_interval, present_flags);

   if (vsync && d3d12->wait_for_vblank > 0)
      d3d12_wait_for_vblank(d3d12);

   if (
         black_frame_insertion
         && !(d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE)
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
      if (bfi_light_frames > 0 && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
      {
         d3d12->flags |= D3D12_ST_FLAG_FRAME_DUPE_LOCK;
         while (bfi_light_frames > 0)
         {
            if (!(d3d12_gfx_frame(d3d12, NULL, 0, frame_count, 0, msg, video_info)))
            {
               d3d12->flags &= ~D3D12_ST_FLAG_FRAME_DUPE_LOCK;
               return false;
            }
            --bfi_light_frames;
         }
         d3d12->flags &= ~D3D12_ST_FLAG_FRAME_DUPE_LOCK;
      }

      for (n = 0; n < video_info->bfi_dark_frames; ++n)
      {
         if (!(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
         {
            d3d12_latency_wait(d3d12, true);
            dx12_inject_black_frame(d3d12);
         }
      }

      /* The group this frame made, for present_last() to replay. */
      if (     video_info->retain_output
            && !(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK))
      {
         d3d12->chain.retained_light = 1 + (video_info->black_frame_insertion
               - video_info->bfi_dark_frames);
         d3d12->chain.retained_dark  = video_info->bfi_dark_frames;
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
         &&  (!(d3d12->flags & D3D12_ST_FLAG_MENU_ENABLE))
         &&  (!(d3d12->flags & D3D12_ST_FLAG_FRAME_DUPE_LOCK)))
   {
      d3d12->flags |= D3D12_ST_FLAG_FRAME_DUPE_LOCK;
      for (k = 1; k < video_info->shader_subframes; k++)
      {
#ifdef D3D12_ROLLING_SCANLINE_SIMULATION
         video_info->current_subframe = k;
#endif /* D3D12_ROLLING_SCANLINE_SIMULATION */

         if (d3d12->filter.shader_preset)
            for (m = 0; m < d3d12->filter.shader_preset->passes; m++)
            {
               d3d12->filter.pass[m].total_subframes = video_info->shader_subframes;
               d3d12->filter.pass[m].current_subframe = k+1;
               d3d12->filter.pass[m].swap_count       = (uint32_t)(video_info->swap_count + k);
            }
         if (!d3d12_gfx_frame(d3d12, NULL, 0, frame_count, 0, msg,
                  video_info))
         {
            d3d12->flags &= ~D3D12_ST_FLAG_FRAME_DUPE_LOCK;
            return false;
         }
      }
      d3d12->flags &= ~D3D12_ST_FLAG_FRAME_DUPE_LOCK;
   }

   return true;
}

static void d3d12_gfx_set_nonblock_state(void* data,
      bool toggle,
      bool adaptive_vsync_enabled,
      unsigned swap_interval)
{
   d3d12_video_t* d3d12       = (d3d12_video_t*)data;

   if (!d3d12)
      return;

   if (toggle || !swap_interval)
      d3d12->flags           &= ~D3D12_ST_FLAG_VSYNC;
   else
      d3d12->flags           |=  D3D12_ST_FLAG_VSYNC;

   d3d12->chain.swap_interval = (!toggle) ? swap_interval : 0;
}

static bool d3d12_gfx_alive(void* data)
{
   bool quit;
   bool resize_chain    = false;
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   win32_check_window(NULL, &quit, &resize_chain, &d3d12->vp.full_dims);

   /* Set until the frame that resizes the chain clears it: this may be
    * asked again before that frame, and no resize then is not news. */
   if (resize_chain)
      d3d12->flags |=  D3D12_ST_FLAG_RESIZE_CHAIN;

   if (     (d3d12->flags & D3D12_ST_FLAG_RESIZE_CHAIN)
         && (VIDEO_SCALE_W(d3d12->vp.full_dims)  != 0)
         && (VIDEO_SCALE_H(d3d12->vp.full_dims) != 0))
      video_driver_set_output_dims(d3d12->vp.full_dims);

   return !quit;
}

static bool d3d12_gfx_suppress_screensaver(void* data, bool enable) { return false; }
static bool d3d12_gfx_has_windowed(void* data) { return true; }

static struct video_shader* d3d12_gfx_get_current_shader(void* data)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (!d3d12)
      return NULL;

   return d3d12->filter.shader_preset;
}

#ifdef HAVE_DXGI_HDR
/* Native HDR screenshot read-back: copies the presented HDR backbuffer
 * raw (no tone-map) and converts to 48-bit RGB, bottom-up, mirroring
 * vulkan_read_viewport_hdr:
 *
 *   - HDR10 (R10G10B10A2_UNORM, PQ Rec.2020): unpack, 10->16 bit by bit
 *     replication. Tagged PQ / BT.2100.
 *   - scRGB (R16G16B16A16_FLOAT, linear Rec.709): decode halves, scale
 *     to nits, PQ-encode to 16 bit. Tagged PQ / BT.709. Extended range
 *     clamps to [0,10000] nits, unavoidable for a UNORM PNG.
 *
 * The fence-wait / footprint / copy machinery intentionally mirrors
 * d3d12_gfx_read_viewport below rather than sharing code with it, so
 * the proven SDR path is not restructured. NB: structural validation
 * only in the build environment; the unpack/encode helpers match the
 * unit-tested vulkan ports. On-hardware pixel verification is the
 * hand-off. */
static bool d3d12_gfx_read_viewport_hdr(void *data, uint16_t *buffer,
      bool is_idle, struct rpng_hdr_metadata *out_meta)
{
   d3d12_video_t*            d3d12       = (d3d12_video_t*)data;
   D3D12GraphicsCommandList  cmd;
   D3D12Resource             back_buffer = NULL;
   D3D12Resource             readback    = NULL;
   D3D12_RESOURCE_DESC       tex_desc;
   D3D12_HEAP_PROPERTIES     heap_props;
   D3D12_RESOURCE_DESC       buf_desc;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
   D3D12_TEXTURE_COPY_LOCATION src_loc;
   D3D12_TEXTURE_COPY_LOCATION dst_loc;
   D3D12_BOX                 src_box;
   D3D12_RANGE               read_range;
   UINT64                    total_bytes    = 0;
   UINT                      num_rows       = 0;
   UINT64                    row_size_bytes = 0;
   const uint8_t*            src_pixels     = NULL;
   uint8_t*                  mapped         = NULL;
   unsigned                  vp_x, vp_y, vp_w, vp_h;
   bool                      is_scrgb;
   DXGI_FORMAT               fmt;
   float                     max_cll      = 0.0f;
   float                     max_fall_avg = 0.0f;

   if (!d3d12)
      return false;

   /* Need an active HDR swapchain; SDR is not handled here (the caller
    * falls back to the ordinary read_viewport). */
   if (!(d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE))
      return false;

   fmt      = d3d12->chain.formats[d3d12->chain.bit_depth];
   is_scrgb = (fmt == DXGI_FORMAT_R16G16B16A16_FLOAT);
   if (!is_scrgb && (fmt != DXGI_FORMAT_R10G10B10A2_UNORM))
      return false;
   if (!buffer)
      return true;

   if (!is_idle)
   {
      /* The destination was sized before the cached redraw. */
      unsigned dims = d3d12->vp.dims;
      video_driver_cached_frame();
      if (d3d12->vp.dims != dims)
         return false;
   }

   /* Ensure the cached_frame submission has finished before reusing the
    * command allocator. */
   {
      d3d12_queue_drain(d3d12);
   }

   back_buffer = d3d12->chain.renderTargets[d3d12->chain.frame_index];
   if (!back_buffer)
      return false;

   tex_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   tex_desc.Alignment          = 0;
   tex_desc.Width              = (UINT64)d3d12->chain.viewport.Width;
   tex_desc.Height             = (UINT)  d3d12->chain.viewport.Height;
   tex_desc.DepthOrArraySize   = 1;
   tex_desc.MipLevels          = 1;
   tex_desc.Format             = fmt;
   tex_desc.SampleDesc.Count   = 1;
   tex_desc.SampleDesc.Quality = 0;
   tex_desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
   tex_desc.Flags              = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

   d3d12->device->lpVtbl->GetCopyableFootprints(d3d12->device,
         &tex_desc, 0, 1, 0, &footprint, &num_rows,
         &row_size_bytes, &total_bytes);

   heap_props.Type                 = D3D12_HEAP_TYPE_READBACK;
   heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
   heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
   heap_props.CreationNodeMask     = 1;
   heap_props.VisibleNodeMask      = 1;

   buf_desc.Dimension              = D3D12_RESOURCE_DIMENSION_BUFFER;
   buf_desc.Alignment              = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
   buf_desc.Width                  = total_bytes;
   buf_desc.Height                 = 1;
   buf_desc.DepthOrArraySize       = 1;
   buf_desc.MipLevels              = 1;
   buf_desc.Format                 = DXGI_FORMAT_UNKNOWN;
   buf_desc.SampleDesc.Count       = 1;
   buf_desc.SampleDesc.Quality     = 0;
   buf_desc.Layout                 = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   buf_desc.Flags                  = D3D12_RESOURCE_FLAG_NONE;

   if (FAILED(d3d12->device->lpVtbl->CreateCommittedResource(d3d12->device,
               &heap_props, D3D12_HEAP_FLAG_NONE,
               &buf_desc, D3D12_RESOURCE_STATE_COPY_DEST, NULL,
               uuidof(ID3D12Resource), (void**)&readback)))
   {
      RARCH_ERR("[D3D12] Failed to create HDR readback buffer.\n");
      return false;
   }

   /* Drained: the slot's allocator is free */
   d3d12->queue.allocator[d3d12->queue.slot]->lpVtbl->Reset(
         d3d12->queue.allocator[d3d12->queue.slot]);
   cmd = d3d12->queue.cmd;
   cmd->lpVtbl->Reset(cmd, d3d12->queue.allocator[d3d12->queue.slot],
         d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);

   D3D12_RESOURCE_TRANSITION(cmd, back_buffer,
         D3D12_RESOURCE_STATE_PRESENT,
         D3D12_RESOURCE_STATE_COPY_SOURCE);

   src_loc.pResource        = back_buffer;
   src_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   src_loc.SubresourceIndex = 0;

   dst_loc.pResource        = readback;
   dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   dst_loc.PlacedFootprint  = footprint;

   src_box.left   = 0;
   src_box.top    = 0;
   src_box.front  = 0;
   src_box.right  = (UINT)tex_desc.Width;
   src_box.bottom = tex_desc.Height;
   src_box.back   = 1;

   cmd->lpVtbl->CopyTextureRegion(cmd, &dst_loc, 0, 0, 0, &src_loc, &src_box);

   D3D12_RESOURCE_TRANSITION(cmd, back_buffer,
         D3D12_RESOURCE_STATE_COPY_SOURCE,
         D3D12_RESOURCE_STATE_PRESENT);

   cmd->lpVtbl->Close(cmd);
   d3d12->queue.handle->lpVtbl->ExecuteCommandLists(
         d3d12->queue.handle, 1, (ID3D12CommandList* const*)&cmd);

   {
      d3d12_queue_drain(d3d12);
   }

   read_range.Begin = 0;
   read_range.End   = (SIZE_T)total_bytes;
   if (FAILED(readback->lpVtbl->Map(readback, 0, &read_range,
               (void**)&mapped)))
   {
      Release(readback);
      RARCH_ERR("[D3D12] Failed to map HDR readback buffer.\n");
      return false;
   }

   src_pixels = mapped + footprint.Offset;

   vp_x = (VIDEO_POS_X(d3d12->vp.pos) > 0) ? VIDEO_POS_X(d3d12->vp.pos) : 0;
   vp_y = (VIDEO_POS_Y(d3d12->vp.pos) > 0) ? VIDEO_POS_Y(d3d12->vp.pos) : 0;
   vp_w = (VIDEO_SCALE_W(d3d12->vp.dims)  > VIDEO_SCALE_W(d3d12->vp.full_dims))
         ? VIDEO_SCALE_W(d3d12->vp.full_dims)  : VIDEO_SCALE_W(d3d12->vp.dims);
   vp_h = (VIDEO_SCALE_H(d3d12->vp.dims) > VIDEO_SCALE_H(d3d12->vp.full_dims))
         ? VIDEO_SCALE_H(d3d12->vp.full_dims) : VIDEO_SCALE_H(d3d12->vp.dims);
   dxgi_readback_clamp_window(
         (unsigned)tex_desc.Width, (unsigned)tex_desc.Height,
         &vp_x, &vp_y, &vp_w, &vp_h);

   if (!dxgi_hdr_readback_to_rgb16(fmt, src_pixels,
            footprint.Footprint.RowPitch, vp_x, vp_y, vp_w, vp_h,
            buffer, &max_cll, &max_fall_avg))
   {
      readback->lpVtbl->Unmap(readback, 0, NULL);
      Release(readback);
      return false;
   }

   readback->lpVtbl->Unmap(readback, 0, NULL);
   Release(readback);

   d3d12->hdr.max_cll  = max_cll;
   d3d12->hdr.max_fall = max_fall_avg;

   if (out_meta)
      dxgi_hdr_meta_fill(out_meta, is_scrgb,
            d3d12->hdr.max_cll, d3d12->hdr.max_fall,
            d3d12->hdr.max_output_nits, d3d12->hdr.min_output_nits);

   return true;
}
#endif /* HAVE_DXGI_HDR */

static bool d3d12_record_there(d3d12_video_t *d3d12, int slot)
{
   return d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence)
      >= d3d12->record.fence[slot];
}

/* The copy in @slot, that the GPU is through with */
static bool d3d12_record_fetch(d3d12_video_t *d3d12, int slot,
      uint8_t *buffer, bool bgrx)
{
   bool ret;
   D3D12_RANGE range;
   uint8_t *mapped        = NULL;
   D3D12Resource readback = d3d12->record.readback[slot];
   const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *footprint
                          = &d3d12->record.footprint;
   float paper_white      = 0.0f;

   range.Begin            = 0;
   range.End              = (SIZE_T)d3d12->record.total_bytes;
   if (     !d3d12_record_there(d3d12, slot)
         || FAILED(readback->lpVtbl->Map(readback, 0, &range,
               (void**)&mapped)))
   {
      RARCH_ERR("[D3D12] Failed to map readback buffer.\n");
      return false;
   }
#ifdef HAVE_DXGI_HDR
   paper_white = d3d12->hdr.ubo_values.paper_white_nits;
#endif
   ret = dxgi_readback_pixels(buffer, mapped + footprint->Offset,
         footprint->Footprint.RowPitch, d3d12->record.format,
         VIDEO_SCALE_W(d3d12->record.dims), VIDEO_SCALE_H(d3d12->record.dims),
         &d3d12->vp, bgrx, paper_white);
   range.End = 0;
   readback->lpVtbl->Unmap(readback, 0, &range);
   return ret;
}

static bool d3d12_read_viewport(void* data, uint8_t* buffer, bool is_idle,
      bool bgrx)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   D3D12GraphicsCommandList cmd;
   unsigned dims;
   bool ret;

   if (!d3d12)
      return false;

   if (d3d12->record.enable && d3d12->record.streaming)
   {
      /* The next frame in turn. The recorder treats false as "not this
       * frame" and tries again; the GPU is waited for only where the
       * recording would get too far behind. */
      record_ring_t *ring = &d3d12->record.ring;
      int slot            = record_ring_next(ring);
      if (slot < 0)
         return false;
      if (!d3d12_record_there(d3d12, slot))
      {
         if (ring->behind < RECORD_RING_FULL)
            return false;
         d3d12_fence_wait(d3d12, d3d12->record.fence[slot]);
      }
      ret = d3d12_record_fetch(d3d12, slot, buffer, bgrx);
      record_ring_read(ring, slot);
      return ret;
   }

   /* A screenshot: the frame drawn again (idle, as it stands), then
    * the buffer it was presented from copied with a list of its
    * own, and that copy waited for. */
   cmd  = d3d12->queue.cmd;
   dims = d3d12->vp.dims;
   if (!is_idle)
      video_driver_cached_frame();
   if (dims != d3d12->vp.dims)
      return false;
   d3d12_queue_drain(d3d12);
   d3d12->queue.allocator[d3d12->queue.slot]->lpVtbl->Reset(
         d3d12->queue.allocator[d3d12->queue.slot]);
   cmd->lpVtbl->Reset(cmd, d3d12->queue.allocator[d3d12->queue.slot],
         d3d12->pipes[VIDEO_SHADER_STOCK_BLEND]);
   ret = d3d12_record_capture(d3d12, cmd, true);
   cmd->lpVtbl->Close(cmd);
   d3d12->queue.handle->lpVtbl->ExecuteCommandLists(d3d12->queue.handle,
         1, (ID3D12CommandList* const*)&d3d12->queue.cmd);
   d3d12_record_signal(d3d12);
   d3d12_queue_drain(d3d12);
   return ret && d3d12_record_fetch(d3d12, d3d12->record.ring.newest,
         buffer, bgrx);
}

static bool d3d12_gfx_read_viewport(void* data, uint8_t* buffer, bool is_idle)
{
   return d3d12_read_viewport(data, buffer, is_idle, false);
}

static bool d3d12_gfx_read_viewport_bgrx(void *data, uint8_t *buffer,
      bool is_idle, bool *bottom_up)
{
   *bottom_up = false;
   return d3d12_read_viewport(data, buffer, is_idle, true);
}

/* A screenshot under way (read_viewport_begin): the buffer its
 * frame was copied into, and the queue's fence at that frame. Both are
 * held here, and with them the device: it outlives the driver. */
typedef struct
{
   D3D12Resource readback;
   D3D12Fence fence;
   UINT64 value;
   uint8_t *rows;
   uint8_t *converted;           /* of a format no PNG is made from */
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint;
   SIZE_T size;
   DXGI_FORMAT format;
   unsigned pos, dims;           /* the visible part, in the buffer */
   float paper_white, max_nits, min_nits;
} d3d12_screenshot_t;

/* Nobody else waits on this event: the driver's own is its thread's */
static bool d3d12_screenshot_reached(d3d12_screenshot_t *shot)
{
   D3D12Fence fence = shot->fence;
   if (fence->lpVtbl->GetCompletedValue(fence) < shot->value)
   {
      HANDLE event = CreateEvent(NULL, FALSE, FALSE, NULL);
      if (event)
      {
         if (SUCCEEDED(fence->lpVtbl->SetEventOnCompletion(fence,
                     shot->value, event)))
            WaitForSingleObject(event, D3D12_FENCE_WAIT_MS);
         CloseHandle(event);
      }
   }
   return fence->lpVtbl->GetCompletedValue(fence) >= shot->value;
}

/* The visible part's rows as the GPU wrote them */
static uint8_t *d3d12_screenshot_map(d3d12_screenshot_t *shot)
{
   unsigned bpp = shot->format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 : 4;
   if (!shot->rows)
   {
      D3D12_RANGE range;
      void *mapped = NULL;
      range.Begin  = 0;
      range.End    = shot->size;
      if (     !d3d12_screenshot_reached(shot)
            /* a removed device's fence is at the top of its range */
            || shot->fence->lpVtbl->GetCompletedValue(shot->fence)
               == ~(UINT64)0
            || FAILED(shot->readback->lpVtbl->Map(shot->readback, 0,
                  &range, &mapped)))
         return NULL;
      shot->rows   = (uint8_t*)mapped + shot->footprint.Offset
         + (size_t)VIDEO_POS_Y(shot->pos) * shot->footprint.Footprint.RowPitch
         + (size_t)VIDEO_POS_X(shot->pos) * bpp;
   }
   return shot->rows;
}

static const void *d3d12_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   d3d12_screenshot_t *shot = (d3d12_screenshot_t*)handle;
   uint8_t *rows            = d3d12_screenshot_map(shot);
   *pitch                   = (ptrdiff_t)shot->footprint.Footprint.RowPitch;
   return rows ? dxgi_screenshot_rows(rows, pitch, &shot->format, shot->dims,
         shot->paper_white, &shot->converted) : NULL;
}

#ifdef HAVE_DXGI_HDR
static bool d3d12_screenshot_wait_hdr(void *handle, uint16_t *rgb,
      struct rpng_hdr_metadata *meta)
{
   d3d12_screenshot_t *shot = (d3d12_screenshot_t*)handle;
   const uint8_t *rows      = d3d12_screenshot_map(shot);
   if (rows)
      dxgi_screenshot_rows_hdr(rgb, rows, shot->footprint.Footprint.RowPitch,
            shot->format, shot->dims, shot->max_nits, shot->min_nits, meta);
   return rows != NULL;
}
#endif

static void d3d12_screenshot_release(void *handle)
{
   d3d12_screenshot_t *shot = (d3d12_screenshot_t*)handle;
   /* The list that writes the buffer has to be done with it. One that
    * never is leaves it behind: the device is lost. */
   if (d3d12_screenshot_reached(shot))
   {
      if (shot->rows)
      {
         D3D12_RANGE none = { 0, 0 };
         shot->readback->lpVtbl->Unmap(shot->readback, 0, &none);
      }
      Release(shot->readback);
   }
   Release(shot->fence);
   free(shot->converted);
   free(shot);
}

static bool d3d12_gfx_read_viewport_begin(void *data, video_readback_t *rb,
      bool hdr)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   d3d12_screenshot_t *shot;
   bool drawn;
   int left, top, right, bottom;

   if (!d3d12 || !(shot = (d3d12_screenshot_t*)calloc(1, sizeof(*shot))))
      return false;

   d3d12->record.shot = true;
   video_driver_cached_frame();
   d3d12->record.shot = false;
   if (!d3d12->record.shot_readback)
   {
      free(shot);
      return false;
   }
   /* A list never executed left its signal out */
   drawn                       = !d3d12->record.pending;
   d3d12_record_signal(d3d12);
   shot->readback              = d3d12->record.shot_readback;
   shot->value                 = d3d12->record.shot_fence;
   shot->fence                 = d3d12->queue.fence;
   AddRef(shot->fence);
   d3d12->record.shot_readback = NULL;

   /* What of the viewport it shows */
   left   = MAX(VIDEO_POS_X(d3d12->vp.pos), 0);
   top    = MAX(VIDEO_POS_Y(d3d12->vp.pos), 0);
   right  = MIN(VIDEO_POS_X(d3d12->vp.pos) + (int)VIDEO_SCALE_W(d3d12->vp.dims),
         (int)VIDEO_SCALE_W(d3d12->record.dims));
   bottom = MIN(VIDEO_POS_Y(d3d12->vp.pos) + (int)VIDEO_SCALE_H(d3d12->vp.dims),
         (int)VIDEO_SCALE_H(d3d12->record.dims));
   if (!drawn || right <= left || bottom <= top)
   {
      d3d12_screenshot_release(shot);
      return false;
   }

   shot->footprint            = d3d12->record.footprint;
   shot->size                 = (SIZE_T)d3d12->record.total_bytes;
   shot->format               = d3d12->record.format;
   shot->pos                  = VIDEO_POS_PACK(left, top);
   shot->dims                 = VIDEO_SCALE_PACK(right - left, bottom - top);

   rb->handle   = shot;
   rb->release  = d3d12_screenshot_release;
   rb->dims     = shot->dims;
   rb->wait     = d3d12_screenshot_wait;
   rb->wait_hdr = NULL;
#ifdef HAVE_DXGI_HDR
   shot->paper_white = d3d12->hdr.ubo_values.paper_white_nits;
   shot->max_nits    = d3d12->hdr.max_output_nits;
   shot->min_nits    = d3d12->hdr.min_output_nits;
   if (     hdr
         && (d3d12->flags & D3D12_ST_FLAG_HDR_ENABLE)
         && dxgi_screenshot_is_hdr(shot->format))
   {
      rb->wait     = NULL;
      rb->wait_hdr = d3d12_screenshot_wait_hdr;
   }
#else
   (void)hdr;
#endif
   return true;
}

static void d3d12_gfx_viewport_info(void* data, struct video_viewport* vp)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   *vp = d3d12->vp;
}

static void d3d12_menu_mapping(D3D12Device device,
      d3d12_texture_t *texture, bool rgb32)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC desc = { DXGI_FORMAT_UNKNOWN };

   if (rgb32 || !texture->handle
         || texture->desc.Format != DXGI_FORMAT_B4G4R4A4_UNORM)
      return;
   /* Interpret RGUI BGRA4444 without rewriting the upload. */
   texture->srv_mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(1, 0, 3, 2);
   desc.Format = texture->desc.Format;
   desc.Shader4ComponentMapping = texture->srv_mapping;
   desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
   desc.Texture2D.MipLevels = texture->desc.MipLevels;
   device->lpVtbl->CreateShaderResourceView(device, texture->handle,
         &desc, texture->cpu_descriptor[0]);
}

static void d3d12_set_menu_texture_frame(
      void* data, const void* frame, bool rgb32,
      unsigned dims, float alpha)
{
   unsigned slot;
   unsigned upload = 0;
   bool loan = false;
   bool update_quad;
   unsigned width = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   d3d12_video_t* d3d12    = (d3d12_video_t*)data;
   settings_t*    settings = config_get_ptr();
   int            pitch    = width *
      (rgb32 ? sizeof(uint32_t) : sizeof(uint16_t));
   DXGI_FORMAT native_format = rgb32 ? DXGI_FORMAT_B8G8R8A8_UNORM
      : DXGI_FORMAT_B4G4R4A4_UNORM;
   DXGI_FORMAT    format   = rgb32 ? DXGI_FORMAT_B8G8R8A8_UNORM
      : (DXGI_FORMAT)DXGI_FORMAT_EX_A4R4G4B4_UNORM;

   for (slot = 0; slot < 2; slot++)
      if (     (d3d12->menu.texture.lent & (1u << slot))
            && frame == d3d12->menu.texture.lend_mapped[slot])
      {
         if (     d3d12->menu.texture.desc.Width != width
               || d3d12->menu.texture.desc.Height != height
               || d3d12->menu.source_format != format)
            return;
         loan = true;
         pitch = d3d12->menu.texture.layout.Footprint.RowPitch;
         break;
      }

   for (upload = 0; upload < D3D12_FRAME_MEM_MAX; upload++)
      if (     d3d12->frame_mem[upload].menu
            && frame == d3d12->frame_mem[upload].mapped)
      {
         pitch = (pitch + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1)
            & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
         if (!width || !height || (UINT64)pitch > d3d12->frame_mem[upload].size / height)
            return;
         break;
      }
   upload = upload == D3D12_FRAME_MEM_MAX ? 0 : upload + 1;
   if (frame && d3d12->menu.upload)
   {
      d3d12->frame_mem[d3d12->menu.upload - 1].pending = false;
      d3d12->menu.upload = 0;
      d3d12->menu.texture.dirty = false;
   }
   update_quad = d3d12->menu.alpha != alpha
      || !(loan || (upload
            && d3d12->menu.texture.desc.Width == width
            && d3d12->menu.texture.desc.Height == height
            && d3d12->menu.source_format == format
            && d3d12->menu.texture.desc.Format == native_format));
   /* Retired loans need no wait unless the shared quad changes. */
   if (update_quad)
      d3d12_fence_wait(d3d12, d3d12->queue.frameSignal);

   if (
         d3d12->menu.texture.desc.Width  != width ||
         d3d12->menu.texture.desc.Height != height ||
         d3d12->menu.source_format != format)
   {
      d3d12->menu.texture.desc.Width  = width;
      d3d12->menu.texture.desc.Height = height;
      d3d12->menu.texture.desc.Format = format;
      d3d12->menu.texture.srv_heap    = &d3d12->desc.srv_heap;
      d3d12_release_texture(d3d12, &d3d12->menu.texture);
      d3d12->menu.texture.srv_mapping = 0;
      d3d12_init_texture(d3d12->device, &d3d12->menu.texture);
      d3d12_menu_mapping(d3d12->device, &d3d12->menu.texture, rgb32);
      d3d12->menu.source_format = format;
   }

   if (!rgb32 && d3d12->menu.texture.desc.Format == native_format)
      format = native_format;

   if (     upload && d3d12->menu.texture.handle
         && d3d12->menu.texture.desc.Format == native_format)
   {
      d3d12->menu.upload = upload;
      d3d12->frame_mem[upload - 1].pending = true;
      d3d12->menu.texture.dirty = true;
   }
   else if (loan)
   {
      d3d12->menu.texture.pending = (uint8_t)slot;
      d3d12->menu.texture.dirty   = true;
   }
   else if (frame && d3d12->menu.texture.upload_buffer)
   {
      d3d12->menu.texture.pending = 0;
      if (d3d12->menu.texture.lent & 1u)
      {
         dxgi_copy(width, height, format, pitch, frame,
               d3d12->menu.texture.desc.Format,
               d3d12->menu.texture.layout.Footprint.RowPitch,
               d3d12->menu.texture.lend_mapped[0]);
         d3d12->menu.texture.dirty = true;
      }
      else
         d3d12_update_texture(width, height, pitch,
               format, frame, &d3d12->menu.texture);
   }

   d3d12->menu.alpha = alpha;

   if (update_quad)
   {
      D3D12_RANGE read_range;
      d3d12_vertex_t* v          = NULL;

      read_range.Begin           = 0;
      read_range.End             = 0;
      /* (a removed device maps nothing) */
      if (     SUCCEEDED(D3D12Map(d3d12->menu.vbo, 0, &read_range, (void**)&v))
            && v)
      {
         v[0].color[3]           = alpha;
         v[1].color[3]           = alpha;
         v[2].color[3]           = alpha;
         v[3].color[3]           = alpha;
         D3D12Unmap(d3d12->menu.vbo, 0, NULL);
      }
   }

   d3d12->menu.texture.sampler = settings->bools.menu_linear_filter
      ? d3d12->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_DEFAULT]
      : d3d12->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_DEFAULT];
}

static void d3d12_set_menu_texture_enable(void* data,
      bool state, bool fullscreen)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (!d3d12)
      return;

   if (state)
      d3d12->flags |=  D3D12_ST_FLAG_MENU_ENABLE;
   else
      d3d12->flags &= ~D3D12_ST_FLAG_MENU_ENABLE;
   if (fullscreen)
      d3d12->flags |=  D3D12_ST_FLAG_MENU_FULLSCREEN;
   else
      d3d12->flags &= ~D3D12_ST_FLAG_MENU_FULLSCREEN;
}

static void d3d12_gfx_set_aspect_ratio(
      void* data, unsigned aspect_ratio_idx)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (d3d12)
      d3d12->flags |= D3D12_ST_FLAG_KEEP_ASPECT | D3D12_ST_FLAG_RESIZE_VIEWPORT;
}

static void d3d12_gfx_apply_state_changes(void* data)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;
   if (d3d12)
   {
      settings_t *settings = config_get_ptr();
      /* Blocking command: main is parked, so this settings read
       * cannot race, and the frame's resize path reads the latch. */
      d3d12->swapchain_bit_depth_latched =
            settings->uints.video_swapchain_bit_depth;
      d3d12->flags |= D3D12_ST_FLAG_RESIZE_VIEWPORT;
   }
}

static void d3d12_gfx_set_osd_msg(
      void* data, const char *msg, size_t msg_len,
      const struct font_params *params,
      void* font)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;
   if (d3d12 && (d3d12->flags & D3D12_ST_FLAG_SPRITES_ENABLE))
      font_driver_render_msg(d3d12, msg, msg_len, params, font);
}

#ifdef HAVE_THREADS
typedef struct
{
   d3d12_video_t                   *d3d12;
   struct texture_image            *image;
   const struct texture_compressed *tc;
   enum texture_filter_type         filter_type;
   uintptr_t                        handle; /* in for unload, out for load */
} d3d12_texture_cmd_t;
#endif

/* The planes of @image into @texture's upload buffer: luma rows, then
 * under them the chroma - Cb and Cr a half of the row each, or the
 * interleaved plane as it is - and the constants that say where the
 * conversion finds them. The draw that next samples the texture records
 * the conversion (d3d12_planar_record). False when they cannot be
 * written. */
static bool d3d12_planar_write(d3d12_texture_t *texture,
      const struct texture_image *image)
{
   const struct texture_planar *tp = image->planar;
   d3d12_planar_t *p               = texture->planar;
   unsigned w     = image->width;
   unsigned h     = image->height;
   unsigned cw    = (w + 1) / 2;
   unsigned ch    = (h + 1) / 2;
   UINT     pitch = p->pitch;
   const uint8_t *c;
   unsigned c_stride, y;
   uint8_t *dst;
   D3D12_RANGE read_range;
   float k[6];
   UINT32 cb_x, cr_x, step;

   if (     !tp || !tp->planes[0] || !tp->planes[1] || !tp->planes[2]
         || texture->desc.Width != w || texture->desc.Height != h)
      return false;
   /* One interleaved plane copies as it is, in either order */
   if (tp->chroma_step == 2 && tp->planes[2] == tp->planes[1] + 1)
   {
      c        = tp->planes[1];
      c_stride = tp->strides[1];
      cb_x     = 0;
      cr_x     = 1;
      step     = 2;
   }
   else if (tp->chroma_step == 2 && tp->planes[1] == tp->planes[2] + 1)
   {
      c        = tp->planes[2];
      c_stride = tp->strides[2];
      cb_x     = 1;
      cr_x     = 0;
      step     = 2;
   }
   else if (tp->chroma_step == 1)
   {
      c        = NULL;
      c_stride = 0;
      cb_x     = 0;
      cr_x     = pitch / 2;
      step     = 1;
   }
   else
      return false;

   read_range.Begin = 0;
   read_range.End   = 0;
   if (     FAILED(texture->upload_buffer->lpVtbl->Map(texture->upload_buffer,
               0, &read_range, (void**)&dst))
         || !dst)
      return false;
   for (y = 0; y < h; y++)
      memcpy(dst + (size_t)y * pitch,
            tp->planes[0] + (size_t)y * tp->strides[0], w);
   for (y = 0; y < ch; y++)
   {
      uint8_t *row = dst + (size_t)(h + y) * pitch;
      if (c)
         memcpy(row, c + (size_t)y * c_stride, (size_t)cw * 2);
      else
      {
         memcpy(row, tp->planes[1] + (size_t)y * tp->strides[1], cw);
         memcpy(row + cr_x, tp->planes[2] + (size_t)y * tp->strides[2], cw);
      }
   }
   texture->upload_buffer->lpVtbl->Unmap(texture->upload_buffer, 0, NULL);

   image_yuv_coefficients(tp->yuv, k);
   p->constants[0] = w;
   p->constants[1] = h;
   p->constants[2] = step;
   p->constants[3] = pitch;
   p->constants[4] = cb_x;
   p->constants[5] = cr_x;
   p->constants[6] = 0;
   p->constants[7] = 0;
   memcpy(&p->constants[8], k, sizeof(k));
   p->constants[14] = 0;
   p->constants[15] = 0;
   texture->dirty   = true;
   return true;
}

/* In the frame's command list, where the texture is about to be drawn:
 * the planes converted into it from the upload buffer they are in,
 * which its heap keeps readable by a shader */
static void d3d12_planar_record(D3D12GraphicsCommandList cmd,
      d3d12_texture_t *texture, d3d12_video_t *d3d12)
{
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_src;
   d3d12_descriptor_heap_t *heap = texture->srv_heap;
   d3d12_planar_t *p = texture->planar;
   /* The buffers trade places (d3d12_texture_upload_turn), and the
    * second is made when it is first needed: each keeps the view it was
    * first given, which a frame in flight may be reading */
   unsigned k        = (!p->src[0] || p->src[0] == texture->upload_buffer)
         ? 0 : 1;

   if (p->src[k] != texture->upload_buffer)
   {
      D3D12_SHADER_RESOURCE_VIEW_DESC srv;
      srv.Format                     = DXGI_FORMAT_R32_TYPELESS;
      srv.ViewDimension              = D3D12_SRV_DIMENSION_BUFFER;
      srv.Shader4ComponentMapping    = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Buffer.FirstElement        = 0;
      srv.Buffer.NumElements         = (UINT)(texture->total_bytes / 4);
      srv.Buffer.StructureByteStride = 0;
      srv.Buffer.Flags               = D3D12_BUFFER_SRV_FLAG_RAW;
      d3d12->device->lpVtbl->CreateShaderResourceView(d3d12->device,
            texture->upload_buffer, &srv, p->cpu_src[k]);
      p->src[k] = texture->upload_buffer;
   }
   gpu_src.ptr = p->cpu_src[k].ptr - heap->cpu.ptr + heap->gpu.ptr;

   texture->upload_fence = d3d12->queue.fenceValue + 1;
   D3D12_RESOURCE_TRANSITION(cmd, texture->handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
   cmd->lpVtbl->SetComputeRootSignature(cmd, d3d12->desc.cs_rootSignature);
   cmd->lpVtbl->SetPipelineState(cmd, d3d12->planar_pipe);
   cmd->lpVtbl->SetComputeRootDescriptorTable(cmd, CS_ROOT_ID_TEXTURE_T,
         gpu_src);
   cmd->lpVtbl->SetComputeRootDescriptorTable(cmd, CS_ROOT_ID_UAV_T,
         texture->media_version
            ? texture->media_version->texture.gpu_descriptor[1] : p->gpu_uav);
   cmd->lpVtbl->SetComputeRoot32BitConstants(cmd, CS_ROOT_ID_CONSTANTS,
         16, p->constants, 0);
   /* A thread makes four pixels of two rows, a group 32x16 */
   cmd->lpVtbl->Dispatch(cmd, (UINT)((texture->desc.Width + 31) / 32),
         (texture->desc.Height + 15) / 16, 1);
   D3D12_RESOURCE_TRANSITION(cmd, texture->handle,
         D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   texture->lend_fence[0] = texture->upload_fence;
   texture->dirty         = false;
}

/* A texture for planar frames: RGBA8 a compute shader writes, out of an
 * upload buffer laid out for the planes, luma above chroma; and the
 * first frame written there */
static uintptr_t d3d12_planar_load(d3d12_video_t *d3d12,
      const struct texture_image *image, enum texture_filter_type filter)
{
   D3D12Device device = d3d12->device;
   d3d12_descriptor_heap_t *heap;
   d3d12_texture_t *texture;
   d3d12_planar_t  *p;
   unsigned cw = (image->width  + 1) / 2;
   unsigned ch = (image->height + 1) / 2;

   if (     !d3d12->planar_pipe || !image->width || !image->height
         || !(texture = (d3d12_texture_t*)calloc(1, sizeof(*texture))))
      return 0;
   if (!(p = (d3d12_planar_t*)calloc(1, sizeof(*p))))
   {
      free(texture);
      return 0;
   }
   texture->planar  = p;
   texture->sampler = d3d12->samplers[
         (filter == TEXTURE_FILTER_NEAREST
          || filter == TEXTURE_FILTER_MIPMAP_NEAREST)
         ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
   texture->desc.Width     = image->width;
   texture->desc.Height    = image->height;
   texture->desc.Format    = DXGI_FORMAT_R8G8B8A8_UNORM;
   texture->desc.MipLevels = 1;
   texture->desc.Flags     = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
   texture->srv_heap       = heap = &d3d12->desc.srv_heap;
   d3d12_init_texture(device, texture);
   if (     !texture->handle
         || texture->desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)
      goto error;

   {
      D3D12_HEAP_PROPERTIES heap_props;
      D3D12_RESOURCE_DESC   desc;
      heap_props.Type                 = D3D12_HEAP_TYPE_UPLOAD;
      heap_props.CreationNodeMask     = 1;
      heap_props.VisibleNodeMask      = 1;
      heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
      heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
      /* words apart, either half of a chroma row too */
      p->pitch = (MAX(image->width, cw * 2) + 255) & ~255u;

      /* The upload buffer the texture was made with is laid out for
       * RGBA: one for the planes instead, and a second to match */
      texture->total_bytes   = (UINT64)p->pitch * (image->height + ch);
      Release(texture->upload_buffer);
      texture->upload_buffer = NULL;
      desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
      desc.Width              = texture->total_bytes;
      desc.Height             = 1;
      desc.DepthOrArraySize   = 1;
      desc.MipLevels          = 1;
      desc.SampleDesc.Count   = 1;
      desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      desc.Alignment          = 0;
      desc.Format             = DXGI_FORMAT_UNKNOWN;
      desc.SampleDesc.Quality = 0;
      desc.Flags              = D3D12_RESOURCE_FLAG_NONE;
      if (FAILED(device->lpVtbl->CreateCommittedResource(device,
               &heap_props, D3D12_HEAP_FLAG_NONE, &desc,
               D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
               uuidof(ID3D12Resource), (void**)&texture->upload_buffer)))
      {
         texture->upload_buffer = NULL;
         goto error;
      }
   }

   {
      D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
      p->cpu_uav = d3d12_descriptor_heap_slot_alloc(heap);
      p->cpu_src[0] = d3d12_descriptor_heap_slot_alloc(heap);
      p->cpu_src[1] = d3d12_descriptor_heap_slot_alloc(heap);
      if (!p->cpu_uav.ptr || !p->cpu_src[0].ptr || !p->cpu_src[1].ptr)
         goto error;
      uav.Format               = DXGI_FORMAT_R8G8B8A8_UNORM;
      uav.ViewDimension        = D3D12_UAV_DIMENSION_TEXTURE2D;
      uav.Texture2D.MipSlice   = 0;
      uav.Texture2D.PlaneSlice = 0;
      device->lpVtbl->CreateUnorderedAccessView(device, texture->handle,
            NULL, &uav, p->cpu_uav);
      p->gpu_uav.ptr = p->cpu_uav.ptr - heap->cpu.ptr + heap->gpu.ptr;
   }
   if (d3d12_planar_write(texture, image))
   {
      texture->media_history.managed = true;
      texture->media_borrowable = true;
      return (uintptr_t)texture;
   }
error:
   d3d12_release_texture(d3d12, texture);
   free(texture);
   return 0;
}

#ifdef D3D12_FRAME_IMPORT
/* An RGBA texture imported frames convert into, with its UAV and a
 * pair of plane views for each texture it reads */
static d3d12_texture_t *d3d12_import_new(d3d12_video_t *d3d12, unsigned w,
      unsigned h, enum texture_filter_type filter, DXGI_FORMAT output_format)
{
   D3D12Device device = d3d12->device;
   d3d12_descriptor_heap_t *heap = &d3d12->desc.srv_heap;
   D3D12_UNORDERED_ACCESS_VIEW_DESC uav;
   d3d12_texture_t *texture;
   d3d12_import_t  *imp;
   unsigned i;

   if (!(texture = (d3d12_texture_t*)calloc(1, sizeof(*texture))))
      return NULL;
   if (!(imp = (d3d12_import_t*)calloc(1, sizeof(*imp))))
   {
      free(texture);
      return NULL;
   }
   texture->sampler = d3d12->samplers[
         (filter == TEXTURE_FILTER_NEAREST
          || filter == TEXTURE_FILTER_MIPMAP_NEAREST)
         ? RARCH_FILTER_NEAREST : RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
   texture->desc.Width     = w;
   texture->desc.Height    = h;
   texture->desc.Format    = output_format;
   texture->desc.MipLevels = 1;
   texture->desc.Flags     = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
   texture->srv_heap       = heap;
   d3d12_init_texture(device, texture);
   texture->import         = imp;
   if (     !texture->handle
         || texture->desc.Format != output_format)
      goto error;
   /* written on the GPU only: no upload buffer */
   Release(texture->upload_buffer);
   texture->upload_buffer = NULL;
   texture->dirty         = false;

   if (!(imp->cpu_uav = d3d12_descriptor_heap_range_alloc(heap, 1)).ptr)
      goto error;
   for (i = 0; i < D3D12_IMPORT_TEXTURES; i++)
   {
      if (!(imp->cpu_planes[i] = d3d12_descriptor_heap_range_alloc(heap,
            2)).ptr)
         goto error;
      imp->gpu_planes[i].ptr = imp->cpu_planes[i].ptr - heap->cpu.ptr
         + heap->gpu.ptr;
   }
   uav.Format               = output_format;
   uav.ViewDimension        = D3D12_UAV_DIMENSION_TEXTURE2D;
   uav.Texture2D.MipSlice   = 0;
   uav.Texture2D.PlaneSlice = 0;
   device->lpVtbl->CreateUnorderedAccessView(device, texture->handle,
         NULL, &uav, imp->cpu_uav);
   imp->gpu_uav.ptr = imp->cpu_uav.ptr - heap->cpu.ptr + heap->gpu.ptr;
   imp->output_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   return texture;

error:
   d3d12_release_texture(d3d12, texture);
   free(texture->import);
   free(texture);
   return NULL;
}

/* What was opened under another producer's handles goes behind the
 * lists that read it: the queue's next signal follows them */
static void d3d12_import_forget(d3d12_video_t *d3d12, d3d12_import_t *imp)
{
   unsigned i;
   for (i = 0; i < D3D12_IMPORT_TEXTURES; i++)
      if (imp->tex[i])
      {
         d3d12_retire(d3d12, NULL, (IUnknown*)imp->tex[i],
               d3d12->queue.fenceValue + 1);
         imp->tex[i]        = NULL;
         imp->tex_handle[i] = 0;
      }
   for (i = 0; i < imp->num_fences; i++)
      d3d12_retire(d3d12, NULL, (IUnknown*)imp->fence[i],
            d3d12->queue.fenceValue + 1);
   imp->num_fences = 0;
}

/* The NV12/P010 texture behind @handle and its plane views, opened once;
 * -1 when it cannot be read as a @w x @h frame, -2 while every pair of
 * views is still read */
static int d3d12_import_tex(d3d12_video_t *d3d12, d3d12_import_t *imp,
      uint64_t handle, unsigned w, unsigned h, unsigned pixfmt,
      unsigned slice, unsigned x, unsigned y, UINT64 completed)
{
   D3D12_SHADER_RESOURCE_VIEW_DESC vd;
   D3D12_RESOURCE_DESC desc;
   D3D12_CPU_DESCRIPTOR_HANDLE c;
   ID3D12Resource *tex = NULL;
   int i, free_i = -1;
   bool packed = pixfmt == IMAGE_PIXFMT_YUV8_FP16 || pixfmt == IMAGE_PIXFMT_YUV10_FP16;

   for (i = 0; i < D3D12_IMPORT_TEXTURES; i++)
   {
      if (imp->tex[i] && imp->tex_handle[i] == handle && imp->tex_slice[i] == slice)
      {
         d3d12_resource_get_desc(imp->tex[i], &desc);
         return x <= desc.Width && w <= desc.Width - x
            && y <= desc.Height && h <= desc.Height - y
            && slice < desc.DepthOrArraySize && desc.MipLevels == 1
            && !((x | y) & 1)
            && desc.Format == (packed ? DXGI_FORMAT_R16G16B16A16_FLOAT : pixfmt == IMAGE_PIXFMT_P010
                  ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12) ? i : -1;
      }
      if (free_i < 0 && imp->tex_fence[i] <= completed)
         free_i = i;
   }
   if (free_i < 0)
      return -2;
   if (FAILED(d3d12->device->lpVtbl->OpenSharedHandle(d3d12->device,
               (HANDLE)(uintptr_t)handle, uuidof(ID3D12Resource),
               (void**)&tex)))
      return -1;
   d3d12_resource_get_desc(tex, &desc);
   if (     desc.Format != (packed ? DXGI_FORMAT_R16G16B16A16_FLOAT : pixfmt == IMAGE_PIXFMT_P010
               ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12)
         || desc.MipLevels != 1 || slice >= desc.DepthOrArraySize
         || x > desc.Width || w > desc.Width - x
         || y > desc.Height || h > desc.Height - y || ((x | y) & 1))
   {
      Release(tex);
      return -1;
   }
   if (imp->tex[free_i])
      d3d12_retire(d3d12, NULL, (IUnknown*)imp->tex[free_i],
            d3d12->queue.fenceValue + 1);
   vd.ViewDimension                      = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
   vd.Shader4ComponentMapping            = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
   vd.Texture2DArray.MipLevels           = 1;
   vd.Texture2DArray.MostDetailedMip     = 0;
   vd.Texture2DArray.FirstArraySlice     = slice;
   vd.Texture2DArray.ArraySize           = 1;
   vd.Texture2DArray.PlaneSlice          = 0;
   vd.Texture2DArray.ResourceMinLODClamp = 0.0f;
   vd.Format                  = packed ? DXGI_FORMAT_R16G16B16A16_FLOAT : pixfmt == IMAGE_PIXFMT_P010
      ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM;
   c                          = imp->cpu_planes[free_i];
   d3d12->device->lpVtbl->CreateShaderResourceView(d3d12->device, tex, &vd,
         c);
   vd.Format                  = packed ? DXGI_FORMAT_R16G16B16A16_FLOAT : pixfmt == IMAGE_PIXFMT_P010
      ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM;
   vd.Texture2DArray.PlaneSlice = packed ? 0 : 1;
   c.ptr                     += d3d12->desc.srv_heap.stride;
   d3d12->device->lpVtbl->CreateShaderResourceView(d3d12->device, tex, &vd,
         c);
   imp->tex[free_i]        = tex;
   imp->tex_handle[free_i] = handle;
   imp->tex_slice[free_i] = slice;
   return free_i;
}

/* The fence behind @handle, opened once; NULL when it cannot be */
static ID3D12Fence *d3d12_import_fence(d3d12_video_t *d3d12,
      d3d12_import_t *imp, uint64_t handle)
{
   ID3D12Fence *f = NULL;
   unsigned i;
   for (i = 0; i < imp->num_fences; i++)
      if (imp->fence_handle[i] == handle)
         return imp->fence[i];
   if (     imp->num_fences >= D3D12_IMPORT_FENCES
         || FAILED(d3d12->device->lpVtbl->OpenSharedHandle(d3d12->device,
               (HANDLE)(uintptr_t)handle, uuidof(ID3D12Fence), (void**)&f))
         || !f)
      return NULL;
   imp->fence[imp->num_fences]        = f;
   imp->fence_handle[imp->num_fences] = handle;
   imp->num_fences++;
   return f;
}

/* Import list @k and its allocator, made closed */
static bool d3d12_import_list(d3d12_video_t *d3d12, unsigned k)
{
   if (     FAILED(d3d12->device->lpVtbl->CreateCommandAllocator(
               d3d12->device, D3D12_COMMAND_LIST_TYPE_DIRECT,
               uuidof(ID3D12CommandAllocator),
               (void**)&d3d12->import_alloc[k]))
         || FAILED(d3d12->device->lpVtbl->CreateCommandList(
               d3d12->device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
               d3d12->import_alloc[k], NULL,
               uuidof(ID3D12GraphicsCommandList),
               (void**)&d3d12->import_cmd[k])))
   {
      Release(d3d12->import_alloc[k]);
      d3d12->import_alloc[k] = NULL;
      d3d12->import_cmd[k]   = NULL;
      return false;
   }
   d3d12->import_cmd[k]->lpVtbl->Close(d3d12->import_cmd[k]);
   return true;
}

static void d3d12_import_transition(D3D12GraphicsCommandList cmd,
      ID3D12Resource *tex, unsigned slice, D3D12_RESOURCE_STATES before,
      D3D12_RESOURCE_STATES after)
{
   D3D12_RESOURCE_DESC desc;
   D3D12_RESOURCE_BARRIER barriers[2];
   unsigned i, planes;
   d3d12_resource_get_desc(tex, &desc);
   planes = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 1 : 2;
   for (i = 0; i < planes; i++)
   {
      barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barriers[i].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
      barriers[i].Transition.pResource = tex;
      barriers[i].Transition.StateBefore = before;
      barriers[i].Transition.StateAfter = after;
      barriers[i].Transition.Subresource = slice + i * desc.DepthOrArraySize;
   }
   cmd->lpVtbl->ResourceBarrier(cmd, planes, barriers);
}

/* Viewer outputs always return to shader-resource state on this queue.
 * A movie output instead returns to COPY_SOURCE and never joins this pool. */
static bool d3d12_import_writable(d3d12_video_t *video,
      d3d12_texture_t *texture, D3D12_GPU_DESCRIPTOR_HANDLE *uav)
{
   *uav = texture->import->gpu_uav;
   if (!texture->media_versions) return true;
   if (video->movie_importing
         || texture->import->output_state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
         || !d3d12_media_writable(video, texture))
      return false;
   *uav = texture->media_version->texture.gpu_descriptor[1];
   return true;
}

/* Converts @f into texture *@id in a list of its own, executed at once
 * behind the producer's fence and signalling the reader's: the frame
 * never reaches the CPU and nothing here waits */
static enum video_texture_update d3d12_import_texture(void *data,
      uintptr_t *id, const video_frame_import_t *f,
      enum texture_filter_type filter)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   D3D12_GPU_DESCRIPTOR_HANDLE output_uav;
   D3D12GraphicsCommandList cmd;
   d3d12_texture_t *texture;
   d3d12_import_t  *imp;
   ID3D12Fence *wait = NULL, *done = NULL;
   UINT32 constants[20];
   UINT64 completed;
   unsigned w, h, k;
   float kf[6], hdr[4];
   unsigned yuv;
   DXGI_FORMAT output_format;
   int t;

   if (     !d3d12 || !id || !f || !d3d12->video_decode
         || (f->pixfmt != IMAGE_PIXFMT_NV12 && f->pixfmt != IMAGE_PIXFMT_YUV8_FP16
            && f->pixfmt != IMAGE_PIXFMT_YUV10_FP16 && f->pixfmt != IMAGE_PIXFMT_P010)
         || !(d3d12->import_formats & f->pixfmt) || !f->image)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (f->output_pixfmt && f->output_pixfmt != IMAGE_PIXFMT_8888
         && f->output_pixfmt != IMAGE_PIXFMT_FP16)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   output_format = f->output_pixfmt == IMAGE_PIXFMT_FP16
      ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;

   yuv = f->yuv;
   if (!video_import_color(&yuv, &f->color, kf, hdr))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   w = VIDEO_SCALE_W(f->dims);
   h = VIDEO_SCALE_H(f->dims);
   if (!w || !h)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   completed = d3d12->import_done->lpVtbl->GetCompletedValue(
         d3d12->import_done);
   /* the list due next, once the queue is past its last use */
   k = d3d12->import_next % D3D12_IMPORT_LISTS;
   if (d3d12->import_fence[k] > completed)
      return *id ? VIDEO_TEXTURE_UPDATE_DROPPED : VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!d3d12->import_cmd[k] && !d3d12_import_list(d3d12, k))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   if (*id)
   {
      texture = (d3d12_texture_t*)*id;
      if (     !texture->import
            || texture->desc.Width != w || texture->desc.Height != h
            || texture->desc.Format != output_format)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   else if (!(texture = d3d12_import_new(d3d12, w, h, filter, output_format)))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

   /* another producer's handles: what was opened names other things */
   imp = texture->import;
   if (imp->owner != f->owner || imp->gen != f->layout)
   {
      d3d12_import_forget(d3d12, imp);
      imp->owner = f->owner;
      imp->gen   = f->layout;
   }
   if (     (t = d3d12_import_tex(d3d12, imp, f->image, w, h,
                  f->pixfmt, f->array_slice, f->crop_x, f->crop_y, completed)) < 0
         || (f->wait && !(wait = d3d12_import_fence(d3d12, imp, f->wait)))
         || (f->done && !(done = d3d12_import_fence(d3d12, imp, f->done))))
   {
      if (*id)
         return t == -2 ? VIDEO_TEXTURE_UPDATE_DROPPED
            : VIDEO_TEXTURE_UPDATE_REFUSED;
      d3d12_release_texture(d3d12, texture);
      free(texture);
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   }

   if (!d3d12_import_writable(d3d12, texture, &output_uav))
      return VIDEO_TEXTURE_UPDATE_DROPPED;

   memset(constants, 0, sizeof(constants));
   constants[0] = w;
   constants[1] = h;
   constants[2] = f->pixfmt == IMAGE_PIXFMT_YUV8_FP16 ? 2
      : f->pixfmt == IMAGE_PIXFMT_YUV10_FP16 ? 3 : f->pixfmt == IMAGE_PIXFMT_P010 ? 1 : 0;
   constants[3] = (yuv & IMAGE_YUV_FLAG_FULL_RANGE) ? 1 : 0;
   constants[4] = f->crop_x; constants[5] = f->crop_y;
   memcpy(&constants[8], kf, sizeof(kf));
   if (texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT)
      hdr[3] = -1.0f;
   memcpy(&constants[16], hdr, sizeof(hdr));

   cmd = d3d12->import_cmd[k];
   d3d12->import_alloc[k]->lpVtbl->Reset(d3d12->import_alloc[k]);
   cmd->lpVtbl->Reset(cmd, d3d12->import_alloc[k], d3d12->nv12_pipe);
   cmd->lpVtbl->SetDescriptorHeaps(cmd, 1, &d3d12->desc.srv_heap.handle);
   /* shared with another device: common on either side of the read */
   d3d12_import_transition(cmd, imp->tex[t], f->array_slice,
         D3D12_RESOURCE_STATE_COMMON,
         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
   D3D12_RESOURCE_TRANSITION(cmd, texture->handle,
         imp->output_state,
         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
   cmd->lpVtbl->SetComputeRootSignature(cmd, d3d12->desc.cs_rootSignature);
   cmd->lpVtbl->SetComputeRootDescriptorTable(cmd, CS_ROOT_ID_TEXTURE_T,
         imp->gpu_planes[t]);
   cmd->lpVtbl->SetComputeRootDescriptorTable(cmd, CS_ROOT_ID_UAV_T,
         output_uav);
   cmd->lpVtbl->SetComputeRoot32BitConstants(cmd, CS_ROOT_ID_CONSTANTS,
         20, constants, 0);
   cmd->lpVtbl->Dispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
   D3D12_RESOURCE_TRANSITION(cmd, texture->handle,
         D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
         d3d12->movie_importing ? D3D12_RESOURCE_STATE_COPY_SOURCE
            : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   d3d12_import_transition(cmd, imp->tex[t], f->array_slice,
         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
         D3D12_RESOURCE_STATE_COMMON);
   cmd->lpVtbl->Close(cmd);

   if (wait)
      d3d12->queue.handle->lpVtbl->Wait(d3d12->queue.handle, wait,
            f->wait_value);
   d3d12->queue.handle->lpVtbl->ExecuteCommandLists(d3d12->queue.handle, 1,
         (ID3D12CommandList* const*)&cmd);
   if (done)
      d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle, done,
            f->done_value);
   d3d12->import_fence[k] = ++d3d12->import_value;
   d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
         d3d12->import_done, d3d12->import_fence[k]);
   imp->output_state = d3d12->movie_importing ? D3D12_RESOURCE_STATE_COPY_SOURCE
      : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   imp->tex_fence[t]      = d3d12->import_fence[k];
   d3d12->import_next++;
   texture->media_history.copies = 0;
   texture->media_history.managed = true;
   texture->media_borrowable = !d3d12->movie_importing;
   if (!*id)
      *id = (uintptr_t)texture;
   return VIDEO_TEXTURE_UPDATE_DONE;
}

/* Frames from D3D11 video, where they can be read: NV12/P010
 * sampled in a shader, and the conversion's pipeline made */
static uintptr_t d3d12_gfx_load_texture_internal(
      d3d12_video_t* d3d12, struct texture_image* image,
      enum texture_filter_type filter_type);
static enum video_texture_update d3d12_gfx_update_texture_internal(
      d3d12_video_t *d3d12, uintptr_t handle,
      const struct texture_image *image);
static bool d3d12_gfx_supports_texture_format(void* data,
      enum texture_gpu_format fmt);

/* A movie frame in memory: its planes through the planar upload, which
 * copies them, into a texture of their own; released once copied. */
static enum video_texture_update d3d12_import_movie_planes(d3d12_video_t *v,
      const video_frame_import_t *f)
{
   struct texture_image img;
   enum video_texture_update result = VIDEO_TEXTURE_UPDATE_DONE;
   if (!d3d12_gfx_supports_texture_format(v, TEXTURE_GPU_FORMAT_YUV420))
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   memset(&img, 0, sizeof(img));
   img.width  = VIDEO_SCALE_W(f->dims);
   img.height = VIDEO_SCALE_H(f->dims);
   img.planar = &f->planar;
   if (v->movie_texture && (!v->movie_cpu
            || ((d3d12_texture_t*)v->movie_texture)->desc.Width  != img.width
            || ((d3d12_texture_t*)v->movie_texture)->desc.Height != img.height))
      d3d12_import_movie_frame(v, NULL);
   if (v->movie_texture)
      result = d3d12_gfx_update_texture_internal(v, v->movie_texture, &img);
   else if (!(v->movie_texture = d3d12_gfx_load_texture_internal(v, &img, TEXTURE_FILTER_LINEAR)))
      result = VIDEO_TEXTURE_UPDATE_REFUSED;
   if (result != VIDEO_TEXTURE_UPDATE_DONE)
      return result;
   v->movie_cpu     = true;
   v->movie_pending = true;
   if (f->abandon)
      f->abandon(f->owner, f->done, f->done_value);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

static enum video_texture_update d3d12_import_movie_frame(void *data,
      const video_frame_import_t *f)
{
   d3d12_video_t *v = (d3d12_video_t*)data;
   enum video_texture_update result;
   if (!v) return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (!f)
   {
      if (v->movie_texture)
      {
         v->filter.history[0].desc.Format = v->format;
         v->filter.history[0].desc.Width = 0;
         v->flags |= D3D12_ST_FLAG_INIT_HISTORY | D3D12_ST_FLAG_RESIZE_RTS;
      }
      d3d12_gfx_unload_texture_internal(v, v->movie_texture);
      v->movie_texture = 0;
      v->movie_pending = false;
      v->movie_cpu     = false;
      v->hw_direct.current = NULL;
      v->hw_direct.current_gpu.ptr = 0;
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
   if (VIDEO_FRAME_IMPORT_IS_CPU(f))
      return d3d12_import_movie_planes(v, f);
   /* a decoder's frame imports into a texture made for it */
   if (v->movie_texture && v->movie_cpu)
      d3d12_import_movie_frame(v, NULL);
   v->movie_importing = true;
   result = d3d12_import_texture(v, &v->movie_texture, f, TEXTURE_FILTER_LINEAR);
   v->movie_importing = false;
   if (result == VIDEO_TEXTURE_UPDATE_DONE)
      v->movie_pending = true;
   return result;
}

static const void *d3d12_movie_prepare(d3d12_video_t *v, const void *frame)
{
   d3d12_texture_t *texture;
   if (!v) return frame;
   if (frame && frame != RETRO_HW_FRAME_BUFFER_VALID)
   {
      if (v->movie_texture) d3d12_import_movie_frame(v, NULL);
      return frame;
   }
   if (!v->movie_texture || (!v->movie_pending && frame != RETRO_HW_FRAME_BUFFER_VALID))
      return frame;
   texture = (d3d12_texture_t*)v->movie_texture;
   v->movie_pending = false;
   v->hw_render_texture = texture->handle;
   v->hw_render_texture_format = texture->desc.Format;
   v->hw_direct.eligible = true;
   return RETRO_HW_FRAME_BUFFER_VALID;
}

static void d3d12_frame_import_init(d3d12_video_t *d3d12)
{
   D3D12_FEATURE_DATA_FORMAT_SUPPORT fs;
   fs.Format   = DXGI_FORMAT_NV12;
   fs.Support1 = D3D12_FORMAT_SUPPORT1_NONE;
   fs.Support2 = D3D12_FORMAT_SUPPORT2_NONE;
   if (     !d3d12->nv12_pipe || !d3d12->adapter
         || FAILED(d3d12->device->lpVtbl->CheckFeatureSupport(d3d12->device,
               D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof(fs)))
         || !(fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD)
         || FAILED(d3d12->device->lpVtbl->CreateFence(d3d12->device, 0,
               D3D12_FENCE_FLAG_NONE, uuidof(ID3D12Fence),
               (void**)&d3d12->import_done)))
   {
      d3d12->import_done = NULL;
      Release(d3d12->nv12_pipe);
      d3d12->nv12_pipe = NULL;
      RARCH_LOG("[D3D12] Video previews decode on the CPU.\n");
      return;
   }
   d3d12->import_formats = IMAGE_PIXFMT_NV12;
   fs.Format   = DXGI_FORMAT_P010;
   fs.Support1 = D3D12_FORMAT_SUPPORT1_NONE;
   fs.Support2 = D3D12_FORMAT_SUPPORT2_NONE;
   if (SUCCEEDED(d3d12->device->lpVtbl->CheckFeatureSupport(d3d12->device,
            D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof(fs)))
         && (fs.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_LOAD))
      d3d12->import_formats |= IMAGE_PIXFMT_P010;
   d3d12->video_decode = d3d11_video_decode_init_adapter_formats(d3d12->adapter,
         d3d12->import_formats | D3D11_VIDEO_DECODE_SHARED_DPB);
   {
      const settings_t *decode_settings = config_get_ptr();
      d3d12->nvdec_decode = d3d12->video_decode && d3d11_video_decode_nvdec_available(d3d12->adapter);
      if (d3d12->nvdec_decode)
         d3d12->import_formats |= IMAGE_PIXFMT_YUV8_FP16 | IMAGE_PIXFMT_YUV10_FP16;
      if (decode_settings && decode_settings->uints.video_hw_decode == VIDEO_HW_DECODE_NVDEC)
      {
         if (!d3d12->nvdec_decode || !d3d11_video_decode_select_nvdec())
            d3d11_video_decode_disable();
      }
      else if (decode_settings && decode_settings->uints.video_hw_decode != VIDEO_HW_DECODE_AUTO
            && decode_settings->uints.video_hw_decode != VIDEO_HW_DECODE_OFF
            && decode_settings->uints.video_hw_decode != VIDEO_HW_DECODE_D3D11VA)
         d3d11_video_decode_disable();
   }
   RARCH_LOG("[D3D12] Video previews %s.\n", d3d12->video_decode
         ? "decode on the GPU where it can" : "decode on the CPU");
}

/* After the queue is drained */
static void d3d12_frame_import_deinit(d3d12_video_t *d3d12)
{
   unsigned i;
   d3d12_import_movie_frame(d3d12, NULL);
   if (d3d12->video_decode)
      d3d11_video_decode_deinit();
   d3d12->video_decode = false;
   d3d12->import_formats = 0;
   for (i = 0; i < D3D12_IMPORT_LISTS; i++)
   {
      Release(d3d12->import_cmd[i]);
      Release(d3d12->import_alloc[i]);
      d3d12->import_cmd[i]   = NULL;
      d3d12->import_alloc[i] = NULL;
      d3d12->import_fence[i] = 0;
   }
   Release(d3d12->import_done);
   d3d12->import_done  = NULL;
   d3d12->import_value = 0;
}
#endif

static bool d3d12_get_device(void *data, video_device_info_t *info)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
#ifdef HAVE_PYROWAVE
   unsigned format;
#endif
   if (!d3d12 || !d3d12->device || !info)
      return false;
   info->api            = VIDEO_DEVICE_D3D12;
   info->device         = (void*)d3d12->device;
   info->queue          = (void*)d3d12->queue.handle;
#ifdef HAVE_PYROWAVE
   format = (unsigned)retro_atomic_load_acquire_int(&d3d12->pyrowave_format);
   info->output_format = format;
   info->output_bit_depth = format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 16
      : format == DXGI_FORMAT_R10G10B10A2_UNORM ? 10 : 8;
#endif
#ifdef D3D12_FRAME_IMPORT
   if (d3d12->video_decode)
      info->decode_backends = 1u << VIDEO_HW_DECODE_D3D11VA;
   if (d3d12->nvdec_decode) info->decode_backends |= 1u << VIDEO_HW_DECODE_NVDEC;
   info->import_formats = d3d12->video_decode ? d3d12->import_formats : 0;
   /* movie frames in memory, through the planar upload */
   if (d3d12_gfx_supports_texture_format(d3d12, TEXTURE_GPU_FORMAT_YUV420))
      info->import_formats |= IMAGE_PIXFMT_I420;
#endif
   return true;
}

/* Inner load function -- performs all GPU-touching work.
 * Must run on the same thread that owns the D3D12 command
 * queue (the video thread when threaded video is active,
 * otherwise the main thread). */
static uintptr_t d3d12_gfx_load_texture_internal(
      d3d12_video_t* d3d12, struct texture_image* image,
      enum texture_filter_type filter_type)
{
   d3d12_texture_t* texture = NULL;

   if (!d3d12)
      return 0;
   if (image->planar)
      return d3d12_planar_load(d3d12, image, filter_type);

   texture = (d3d12_texture_t*)calloc(1, sizeof(*texture));

   if (!texture)
      return 0;

   switch (filter_type)
   {
      case TEXTURE_FILTER_MIPMAP_LINEAR:
         texture->desc.MipLevels = UINT16_MAX;
         /* falls through */
      case TEXTURE_FILTER_LINEAR:
         texture->sampler = d3d12->samplers[
            RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
         break;
      case TEXTURE_FILTER_MIPMAP_NEAREST:
         texture->desc.MipLevels = UINT16_MAX;
         /* falls through */
      case TEXTURE_FILTER_NEAREST:
         texture->sampler = d3d12->samplers[
            RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
         break;
   }

   texture->desc.Width  = image->width;
   texture->desc.Height = image->height;
   texture->desc.Format = image->fp16
         ? DXGI_FORMAT_R16G16B16A16_FLOAT
         : image->pix10
         ? DXGI_FORMAT_R10G10B10A2_UNORM
         : DXGI_FORMAT_B8G8R8A8_UNORM;
   texture->srv_heap    = &d3d12->desc.srv_heap;

   d3d12_release_texture(d3d12, texture);
   d3d12_init_texture(d3d12->device, texture);

   if (texture->upload_buffer)
      d3d12_update_texture(
            image->width, image->height, 0,
            image->fp16  ? DXGI_FORMAT_R16G16B16A16_FLOAT
          : image->pix10 ? DXGI_FORMAT_R10G10B10A2_UNORM
                         : DXGI_FORMAT_B8G8R8A8_UNORM,
            image->pixels, texture);

   texture->media_history.managed = true;
   texture->media_borrowable = true;
   return (uintptr_t)texture;
}

/* The texture goes once the frame that may still name it is done:
 * the next signal after this. Must run on the thread that owns the
 * command queue. */
static void d3d12_gfx_unload_texture_internal(
      d3d12_video_t* d3d12, uintptr_t handle)
{
   d3d12_texture_t* texture = (d3d12_texture_t*)handle;

   if (!texture)
      return;
   if (!d3d12)
   {
      d3d12_release_texture(d3d12, texture);
      free(texture);
      return;
   }
   d3d12_retire(d3d12, texture, NULL, d3d12->queue.fenceValue + 1);
}

#ifdef HAVE_THREADS
/* Wrapped entry points for video_thread_texture_handle.
 * These are invoked on the video thread via CMD_CUSTOM_COMMAND.
 * Return value is written to cmd->handle (not via the int
 * return channel) because uintptr_t may be 64-bit while the
 * command's return_value is int -- truncation would corrupt
 * pointer-valued handles on 64-bit Windows. */
static uintptr_t d3d12_texture_load_wrap(void *data)
{
   d3d12_texture_cmd_t *cmd = (d3d12_texture_cmd_t*)data;
   cmd->handle = d3d12_gfx_load_texture_internal(
         cmd->d3d12, cmd->image, cmd->filter_type);
   return 0;
}

static uintptr_t d3d12_texture_unload_wrap(void *data)
{
   d3d12_texture_cmd_t *cmd = (d3d12_texture_cmd_t*)data;
   d3d12_gfx_unload_texture_internal(cmd->d3d12, cmd->handle);
   return 0;
}
#endif

static uintptr_t d3d12_gfx_load_texture(
      void* video_data, void* data, bool threaded,
      enum texture_filter_type filter_type)
{
   d3d12_video_t*        d3d12 = (d3d12_video_t*)video_data;
   struct texture_image* image = (struct texture_image*)data;

#ifdef HAVE_THREADS
   /* When threaded video is active, dispatch to the video
    * thread so that texture creation, upload-buffer writes,
    * and command-queue signalling all happen on the same
    * thread that owns the D3D12 command queue.  This
    * prevents races on texture->dirty, descriptor heap
    * allocation, and upload buffer visibility. */
   if (threaded)
   {
      d3d12_texture_cmd_t cmd;
      cmd.d3d12       = d3d12;
      cmd.image       = image;
      cmd.filter_type = filter_type;
      cmd.handle      = 0;
      video_thread_texture_handle(&cmd, d3d12_texture_load_wrap);
      return cmd.handle;
   }
#endif

   return d3d12_gfx_load_texture_internal(d3d12, image, filter_type);
}

/* Same-size contents into a texture d3d12_gfx_load_texture made: the
 * upload buffer it kept is rewritten and the texture marked dirty,
 * so the next draw that samples it records the copy - the same path
 * the menu texture streams through. A frame still copying out of the
 * buffer is told by its fence, and the update is dropped meanwhile. */
/* The second upload buffer lending uses, the layout of the first,
 * made once. False when it cannot be had. */
static bool d3d12_texture_upload_buffer2(d3d12_video_t *d3d12,
      d3d12_texture_t *texture)
{
   D3D12_HEAP_PROPERTIES heap_props;
   D3D12_RESOURCE_DESC   buffer_desc;
   if (texture->upload_buffer2)
      return true;
   heap_props.Type                 = D3D12_HEAP_TYPE_UPLOAD;
   heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
   heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
   heap_props.CreationNodeMask     = 1;
   heap_props.VisibleNodeMask      = 1;
   buffer_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   buffer_desc.Alignment          = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
   buffer_desc.Width              = texture->total_bytes;
   buffer_desc.Height             = 1;
   buffer_desc.DepthOrArraySize   = 1;
   buffer_desc.MipLevels          = 1;
   buffer_desc.Format             = DXGI_FORMAT_UNKNOWN;
   buffer_desc.SampleDesc.Count   = 1;
   buffer_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   buffer_desc.SampleDesc.Quality = 0;
   buffer_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;
   if (FAILED(d3d12->device->lpVtbl->CreateCommittedResource(
               d3d12->device, &heap_props, D3D12_HEAP_FLAG_NONE,
               &buffer_desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
               uuidof(ID3D12Resource), (void**)&texture->upload_buffer2)))
   {
      texture->upload_buffer2 = NULL;
      return false;
   }
   return true;
}

static enum video_texture_update d3d12_gfx_update_texture_internal(
      d3d12_video_t *d3d12, uintptr_t handle,
      const struct texture_image *image)
{
   d3d12_texture_t *texture = (d3d12_texture_t*)handle;
   UINT64 done;
   unsigned k;
   if (     !texture || !texture->upload_buffer
         || texture->desc.Width  != image->width
         || texture->desc.Height != image->height
         || texture->desc.MipLevels > 1)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   if (texture->planar || image->planar)
   {
      if (!texture->planar || !image->planar)
         return VIDEO_TEXTURE_UPDATE_REFUSED;
      /* as below: the copy reads the last frame's planes until then */
      if (!d3d12_texture_upload_turn(d3d12, texture, false))
         return VIDEO_TEXTURE_UPDATE_DROPPED;
      return d3d12_planar_write(texture, image)
         ? VIDEO_TEXTURE_UPDATE_DONE : VIDEO_TEXTURE_UPDATE_REFUSED;
   }
   if (!texture->lent)
   {
      /* A copy from the upload buffer recorded by a frame that has not
       * finished is still the GPU's to read: this frame is dropped and
       * the texture keeps what it shows. A texture still marked dirty
       * has had no copy recorded since its last write, so its buffer is
       * free to write again. */
      if (!d3d12_texture_upload_turn(d3d12, texture, false))
         return VIDEO_TEXTURE_UPDATE_DROPPED;
      d3d12_update_texture(image->width, image->height, 0,
            image->fp16 ? DXGI_FORMAT_R16G16B16A16_FLOAT
            : image->pix10 ? DXGI_FORMAT_R10G10B10A2_UNORM
            : DXGI_FORMAT_B8G8R8A8_UNORM, image->pixels, texture);
      return VIDEO_TEXTURE_UPDATE_DONE;
   }
   if (!d3d12)
      return VIDEO_TEXTURE_UPDATE_REFUSED;
   done = d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence);
   /* A lent slot holding the frame already: the producer wrote it where
    * the draw-time copy reads from, once the slot was ready. */
   for (k = 0; k < 2; k++)
      if (     (texture->lent & (1u << k))
            && (const uint8_t*)image->pixels == texture->lend_mapped[k])
      {
         if (done < texture->lend_fence[k])
            /* written early: keep the last frame */
            return VIDEO_TEXTURE_UPDATE_DROPPED;
         texture->pending = (uint8_t)k;
         texture->dirty   = true;
         return VIDEO_TEXTURE_UPDATE_DONE;
      }
   /* Otherwise copied into the buffer nobody else writes, made on
    * first use. */
   k = (texture->lent & 1u) ? 1 : 0;
   if (texture->lent & (1u << k))
      /* every buffer lent: keep the last frame */
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   if (k == 1 && !d3d12_texture_upload_buffer2(d3d12, texture))
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   if (     done < texture->lend_fence[k]
         && !(texture->dirty && texture->pending == k))
      return VIDEO_TEXTURE_UPDATE_DROPPED;
   d3d12_update_texture_into(image->width, image->height, 0,
         texture->desc.Format, image->pixels, texture,
         (ID3D12Resource*)(k ? texture->upload_buffer2
                             : texture->upload_buffer));
   texture->pending = (uint8_t)k;
   return VIDEO_TEXTURE_UPDATE_DONE;
}

#ifdef HAVE_THREADS
static uintptr_t d3d12_texture_update_wrap(void *data)
{
   d3d12_texture_cmd_t *cmd = (d3d12_texture_cmd_t*)data;
   return (uintptr_t)d3d12_gfx_update_texture_internal(cmd->d3d12,
         cmd->handle, cmd->image);
}
#endif

static enum video_texture_update d3d12_gfx_update_texture(
      void *video_data, uintptr_t id, const struct texture_image *ti,
      bool threaded)
{
   if (!id || !ti || (!ti->pixels && !ti->planar))
      return VIDEO_TEXTURE_UPDATE_REFUSED;

#ifdef HAVE_THREADS
   if (threaded)
   {
      d3d12_texture_cmd_t cmd;
      cmd.d3d12       = (d3d12_video_t*)video_data;
      cmd.image       = (struct texture_image*)ti;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      cmd.handle      = id;
      return (enum video_texture_update)video_thread_texture_handle(
            &cmd, d3d12_texture_update_wrap);
   }
#endif

   return d3d12_gfx_update_texture_internal((d3d12_video_t*)video_data,
         id, ti);
}

static void d3d12_gfx_unload_texture(void* data,
      bool threaded, uintptr_t handle)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;

   if (!handle)
      return;

#ifdef HAVE_THREADS
   /* Same reasoning as load: dispatch Release to the video
    * thread so it is serialized with command-list recording. */
   if (threaded)
   {
      d3d12_texture_cmd_t cmd;
      cmd.d3d12       = d3d12;
      cmd.image       = NULL;
      cmd.filter_type = TEXTURE_FILTER_LINEAR;
      cmd.handle      = handle;
      video_thread_texture_handle(&cmd, d3d12_texture_unload_wrap);
      return;
   }
#endif

   d3d12_gfx_unload_texture_internal(d3d12, handle);
}

/* --- the threaded wrapper's hardware ring ------------------------------ */

typedef struct
{
   D3D12Fence fence;
   HANDLE     event;
   UINT64     value;
} d3d12_ring_fence_t;

static bool d3d12_hw_ring_fence_new(void *data, void **out)
{
   d3d12_video_t *d3d12   = (d3d12_video_t*)data;
   d3d12_ring_fence_t *f;
   if (!d3d12 || !d3d12->device || !out)
      return false;
   if (!(f = (d3d12_ring_fence_t*)calloc(1, sizeof(*f))))
      return false;
   if (FAILED(d3d12->device->lpVtbl->CreateFence(d3d12->device, 0,
               D3D12_FENCE_FLAG_NONE, uuidof(ID3D12Fence), (void**)&f->fence)))
   {
      free(f);
      return false;
   }
   f->event = CreateEvent(NULL, FALSE, FALSE, NULL);
   *out     = f;
   return true;
}

static void d3d12_hw_ring_fence_free(void *data, void *fence)
{
   d3d12_ring_fence_t *f = (d3d12_ring_fence_t*)fence;
   (void)data;
   if (!f)
      return;
   Release(f->fence);
   if (f->event)
      CloseHandle(f->event);
   free(f);
}

/* Queue-side signal: completes after every submission before it. */
static void d3d12_hw_ring_fence_signal(void *data, void *fence)
{
   d3d12_video_t *d3d12  = (d3d12_video_t*)data;
   d3d12_ring_fence_t *f = (d3d12_ring_fence_t*)fence;
   if (!d3d12 || !f)
      return;
   d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle, f->fence, ++f->value);
}

static bool d3d12_hw_ring_fence_wait(void *data, void *fence, unsigned timeout_us)
{
   d3d12_ring_fence_t *f = (d3d12_ring_fence_t*)fence;
   (void)data;
   if (!f || !f->value)
      return true;
   if (f->fence->lpVtbl->GetCompletedValue(f->fence) < f->value)
   {
      f->fence->lpVtbl->SetEventOnCompletion(f->fence, f->value, f->event);
      if (WaitForSingleObject(f->event, timeout_us == HW_RING_WAIT_FOREVER
               ? INFINITE : (timeout_us + 999) / 1000) != WAIT_OBJECT_0)
         return false;
   }
   return true;
}

static bool d3d12_hw_ring_prepare(d3d12_video_t *d3d12)
{
   if (d3d12->hw_ring.cmd)
      return true;
   if (FAILED(d3d12->device->lpVtbl->CreateCommandAllocator(d3d12->device,
               D3D12_COMMAND_LIST_TYPE_DIRECT, uuidof(ID3D12CommandAllocator),
               (void**)&d3d12->hw_ring.allocator)))
      return false;
   if (FAILED(d3d12->device->lpVtbl->CreateCommandList(d3d12->device, 0,
               D3D12_COMMAND_LIST_TYPE_DIRECT, d3d12->hw_ring.allocator, NULL,
               uuidof(ID3D12GraphicsCommandList), (void**)&d3d12->hw_ring.cmd)))
      return false;
   d3d12->hw_ring.cmd->lpVtbl->Close(d3d12->hw_ring.cmd);
   if (FAILED(d3d12->device->lpVtbl->CreateFence(d3d12->device, 0,
               D3D12_FENCE_FLAG_NONE, uuidof(ID3D12Fence),
               (void**)&d3d12->hw_ring.capture_fence)))
      return false;
   d3d12->hw_ring.capture_event = CreateEvent(NULL, FALSE, FALSE, NULL);
   return true;
}

/* Main thread. Copies the core's texture - left in required_state, which
 * is COPY_SOURCE - into the slot's own texture and submits the copy, so
 * it is queued before the core's next frame touches its texture. The
 * capture list is one; its previous use must have executed before the
 * allocator is reset, and a copy is short. */
static bool d3d12_hw_ring_capture(void *data, unsigned slot,
      const void *texture, unsigned format)
{
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   D3D12_RESOURCE_DESC        desc;
   D3D12GraphicsCommandList   cmd;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   D3D12Resource  core  = (D3D12Resource)texture;
   unsigned width, height;

   if (!d3d12 || !core || slot >= 3 || !d3d12_hw_ring_prepare(d3d12))
      return false;

   d3d12_resource_get_desc(core, &desc);
   width  = (unsigned)desc.Width;
   height = desc.Height;

   if (     !d3d12->hw_ring.texture[slot]
         || d3d12->hw_ring.width[slot]  != width
         || d3d12->hw_ring.height[slot] != height
         || d3d12->hw_ring.format[slot] != (DXGI_FORMAT)format)
   {
      D3D12_HEAP_PROPERTIES heap_props;
      D3D12_RESOURCE_DESC   tdesc;
      Release(d3d12->hw_ring.texture[slot]);
      d3d12->hw_ring.texture[slot] = NULL;
      heap_props.Type                 = D3D12_HEAP_TYPE_DEFAULT;
      heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
      heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
      heap_props.CreationNodeMask     = 1;
      heap_props.VisibleNodeMask      = 1;
      tdesc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
      tdesc.Alignment          = 0;
      tdesc.Width              = width;
      tdesc.Height             = height;
      tdesc.DepthOrArraySize   = 1;
      tdesc.MipLevels          = 1;
      tdesc.Format             = (DXGI_FORMAT)format;
      tdesc.SampleDesc.Count   = 1;
      tdesc.SampleDesc.Quality = 0;
      tdesc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
      tdesc.Flags              = D3D12_RESOURCE_FLAG_NONE;
      /* Created in COPY_SOURCE: the driver's frame reads the slot in
       * required_state as it would the core's own texture; the capture
       * below transitions in and out. */
      if (FAILED(d3d12->device->lpVtbl->CreateCommittedResource(d3d12->device,
                  &heap_props, D3D12_HEAP_FLAG_NONE, &tdesc,
                  D3D12_RESOURCE_STATE_COPY_SOURCE, NULL,
                  uuidof(ID3D12Resource), (void**)&d3d12->hw_ring.texture[slot])))
      {
         d3d12->hw_ring.texture[slot] = NULL;
         return false;
      }
      d3d12->hw_ring.width[slot]  = width;
      d3d12->hw_ring.height[slot] = height;
      d3d12->hw_ring.format[slot] = (DXGI_FORMAT)format;
   }

   /* The previous capture must be done with the allocator. */
   if (d3d12->hw_ring.capture_value
         && d3d12->hw_ring.capture_fence->lpVtbl->GetCompletedValue(
            d3d12->hw_ring.capture_fence) < d3d12->hw_ring.capture_value)
   {
      d3d12->hw_ring.capture_fence->lpVtbl->SetEventOnCompletion(
            d3d12->hw_ring.capture_fence, d3d12->hw_ring.capture_value,
            d3d12->hw_ring.capture_event);
      d3d12_fence_event_wait(d3d12, d3d12->hw_ring.capture_fence,
            d3d12->hw_ring.capture_value, d3d12->hw_ring.capture_event);
   }

   cmd = d3d12->hw_ring.cmd;
   d3d12->hw_ring.allocator->lpVtbl->Reset(d3d12->hw_ring.allocator);
   cmd->lpVtbl->Reset(cmd, d3d12->hw_ring.allocator, NULL);

   src.pResource        = core;
   src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   src.SubresourceIndex = 0;
   dst.pResource        = d3d12->hw_ring.texture[slot];
   dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   dst.SubresourceIndex = 0;

   D3D12_RESOURCE_TRANSITION(cmd, d3d12->hw_ring.texture[slot],
         D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
   cmd->lpVtbl->CopyTextureRegion(cmd, &dst, 0, 0, 0, &src, NULL);
   D3D12_RESOURCE_TRANSITION(cmd, d3d12->hw_ring.texture[slot],
         D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
   cmd->lpVtbl->Close(cmd);
   d3d12->queue.handle->lpVtbl->ExecuteCommandLists(d3d12->queue.handle, 1,
         (ID3D12CommandList* const*)&d3d12->hw_ring.cmd);
   d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
         d3d12->hw_ring.capture_fence, ++d3d12->hw_ring.capture_value);
   return true;
}

/* Video thread: the frame reads the slot's copy exactly as it would the
 * core's texture. */
static bool d3d12_hw_ring_present_slot(void *data, unsigned slot)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12 || slot >= 3 || !d3d12->hw_ring.texture[slot])
      return false;
   d3d12->hw_render_texture        = d3d12->hw_ring.texture[slot];
   d3d12->hw_render_texture_format = d3d12->hw_ring.format[slot];
   return true;
}

/* Video thread, version 2: the frame reads the core's own texture. The
 * wait for the core's work is queued here, ahead of the frame's list;
 * the wrapper signals the slot's fence behind that list, and that is
 * what the core waits before it draws into this texture again. Nothing
 * was copied on the core's thread to get here, which is the point. */
static bool d3d12_hw_ring_install(void *data, const void *image,
      const void *semaphores, unsigned num_semaphores,
      unsigned src_queue_family, const void *cmd, unsigned num_cmd)
{
   d3d12_video_t *d3d12               = (d3d12_video_t*)data;
   const d3d12_hw_ring_frame_t *frame = (const d3d12_hw_ring_frame_t*)image;
   (void)semaphores; (void)num_semaphores; (void)src_queue_family;
   (void)cmd; (void)num_cmd;
   if (!d3d12 || !frame || !frame->texture)
      return false;
   d3d12->hw_render_texture        = frame->texture;
   d3d12->hw_render_texture_format = frame->format;
   d3d12->hw_direct.eligible       = true;
   if (frame->fence)
      d3d12->queue.handle->lpVtbl->Wait(d3d12->queue.handle,
            frame->fence, frame->value);
   return true;
}

static void d3d12_hw_ring_free(d3d12_video_t *d3d12)
{
   unsigned i;
   if (d3d12->hw_ring.capture_value && d3d12->hw_ring.capture_fence
         && d3d12->hw_ring.capture_fence->lpVtbl->GetCompletedValue(
            d3d12->hw_ring.capture_fence) < d3d12->hw_ring.capture_value)
   {
      d3d12->hw_ring.capture_fence->lpVtbl->SetEventOnCompletion(
            d3d12->hw_ring.capture_fence, d3d12->hw_ring.capture_value,
            d3d12->hw_ring.capture_event);
      d3d12_fence_event_wait(d3d12, d3d12->hw_ring.capture_fence,
            d3d12->hw_ring.capture_value, d3d12->hw_ring.capture_event);
   }
   for (i = 0; i < 3; i++)
   {
      Release(d3d12->hw_ring.texture[i]);
      d3d12->hw_ring.texture[i] = NULL;
   }
   Release(d3d12->hw_ring.cmd);
   Release(d3d12->hw_ring.allocator);
   Release(d3d12->hw_ring.capture_fence);
   if (d3d12->hw_ring.capture_event)
      CloseHandle(d3d12->hw_ring.capture_event);
   memset(&d3d12->hw_ring, 0, sizeof(d3d12->hw_ring));

   d3d12_hw_direct_free(d3d12);

   /* Version 2's done-fence goes with the rest of the hardware handoff.
    * The caller has drained the queue, so nothing is left to signal it. */
   Release(d3d12->hw_v2.done);
   if (d3d12->hw_v2.done_event)
      CloseHandle(d3d12->hw_v2.done_event);
   memset(&d3d12->hw_v2, 0, sizeof(d3d12->hw_v2));
}

static bool d3d12_get_hw_render_interface(
      void* data, const struct retro_hw_render_interface** iface)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;
   *iface               = (const struct retro_hw_render_interface*)
      &d3d12->hw_iface;
   return ((d3d12->flags & D3D12_ST_FLAG_HW_IFACE_ENABLE) > 0);
}

/* Unmaps and releases the lent buffers. The GPU must be done with
 * them; the cached frame, which may point into one, is retired first,
 * so no off-thread reader (task_screenshot, task_translation) is
 * mid-read on the pages. */
static void d3d12_sw_fb_free(d3d12_video_t *d3d12)
{
   unsigned i;
   if (!d3d12->sw_fb.buffer[0] && !d3d12->sw_fb.buffer[1])
      return;
   video_driver_cached_frame_retire();
   for (i = 0; i < D3D12_SW_FB_SLOTS; i++)
   {
      if (d3d12->sw_fb.mapped[i])
         d3d12->sw_fb.buffer[i]->lpVtbl->Unmap(d3d12->sw_fb.buffer[i],
               0, NULL);
      Release(d3d12->sw_fb.buffer[i]);
      d3d12->sw_fb.buffer[i] = NULL;
      d3d12->sw_fb.mapped[i] = NULL;
      d3d12->sw_fb.fence[i]  = 0;
   }
   d3d12->sw_fb.dims = 0;
}

/* Allocate (or reallocate) the lent SW framebuffer upload buffers for
 * the given dimensions / format.  Returns false on failure.
 *
 * They live in a CUSTOM heap with CPU page property WRITE_BACK and
 * memory pool L0 (system memory).  Unlike the standard
 * D3D12_HEAP_TYPE_UPLOAD heap, which is write-combined and gives
 * catastrophic CPU read performance (~100x slower than cached RAM),
 * WRITE_BACK memory is fully cached on the CPU side -- the core can
 * both write into and read back from a buffer at normal memory
 * speeds.  GPU access goes through the same PCIe / fabric path as a
 * regular UPLOAD heap, so per-frame upload bandwidth to texture[0] is
 * unchanged.
 *
 * Each buffer is persistently mapped: the mapped pointer is valid for
 * the resource's lifetime, so we don't pay Map/Unmap overhead each
 * frame. */
static bool d3d12_sw_fb_ensure(d3d12_video_t* d3d12,
      UINT width, UINT height, DXGI_FORMAT format)
{
   D3D12_RESOURCE_DESC                tex_desc;
   D3D12_RESOURCE_DESC                buf_desc;
   D3D12_HEAP_PROPERTIES              heap_props;
   D3D12_RANGE                        read_range;
   UINT                               num_rows;
   UINT64                             row_size_in_bytes;
   UINT64                             total_bytes;
   unsigned                           i;

   if (     d3d12->sw_fb.buffer[0]
         && d3d12->sw_fb.dims   == VIDEO_SCALE_PACK(width, height)
         && d3d12->sw_fb.format == format)
      return true;

   /* A size or format change: the old buffers go behind the frames
    * that still copy out of them rather than after a drain, and the
    * cached frame, which may point into one, goes first. */
   if (d3d12->sw_fb.buffer[0])
   {
      video_driver_cached_frame_retire();
      for (i = 0; i < D3D12_SW_FB_SLOTS; i++)
      {
         if (d3d12->sw_fb.buffer[i])
            d3d12_retire(d3d12, NULL, (IUnknown*)d3d12->sw_fb.buffer[i],
                  d3d12->sw_fb.fence[i]);
         d3d12->sw_fb.buffer[i] = NULL;
         d3d12->sw_fb.mapped[i] = NULL;
         d3d12->sw_fb.fence[i]  = 0;
      }
      d3d12->sw_fb.dims = 0;
   }

   /* Compute the placed-subresource layout the buffers need to
    * impersonate texture[0] as a CopyTextureRegion source.  Same
    * width / height / format produces an identical layout. */
   tex_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   tex_desc.Alignment          = 0;
   tex_desc.Width              = width;
   tex_desc.Height             = height;
   tex_desc.DepthOrArraySize   = 1;
   tex_desc.MipLevels          = 1;
   tex_desc.Format             = format;
   tex_desc.SampleDesc.Count   = 1;
   tex_desc.SampleDesc.Quality = 0;
   tex_desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
   tex_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

   d3d12->device->lpVtbl->GetCopyableFootprints(
         d3d12->device, &tex_desc, 0, 1, 0,
         &d3d12->sw_fb.layout, &num_rows,
         &row_size_in_bytes, &total_bytes);

   heap_props.Type                 = D3D12_HEAP_TYPE_CUSTOM;
   heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
   heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
   heap_props.CreationNodeMask     = 1;
   heap_props.VisibleNodeMask      = 1;

   buf_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   buf_desc.Alignment          = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
   buf_desc.Width              = total_bytes;
   buf_desc.Height             = 1;
   buf_desc.DepthOrArraySize   = 1;
   buf_desc.MipLevels          = 1;
   buf_desc.Format             = DXGI_FORMAT_UNKNOWN;
   buf_desc.SampleDesc.Count   = 1;
   buf_desc.SampleDesc.Quality = 0;
   buf_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   buf_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;

   /* Persistent maps: full-range read so each pointer covers its whole
    * buffer for the core's lifetime use. */
   read_range.Begin = 0;
   read_range.End   = (SIZE_T)total_bytes;

   for (i = 0; i < D3D12_SW_FB_SLOTS; i++)
   {
      if (     FAILED(d3d12->device->lpVtbl->CreateCommittedResource(
                  d3d12->device, &heap_props, D3D12_HEAP_FLAG_NONE,
                  &buf_desc, D3D12_RESOURCE_STATE_GENERIC_READ, NULL,
                  uuidof(ID3D12Resource), (void**)&d3d12->sw_fb.buffer[i]))
            || !d3d12->sw_fb.buffer[i]
            || FAILED(d3d12->sw_fb.buffer[i]->lpVtbl->Map(
                  d3d12->sw_fb.buffer[i], 0, &read_range,
                  &d3d12->sw_fb.mapped[i])))
      {
         d3d12_sw_fb_free(d3d12);
         return false;
      }
      /* The first frame, before any core write, shows deterministic
       * black rather than uninitialised memory, which would otherwise
       * leak into a wipe / readback on the first transition. */
      memset(d3d12->sw_fb.mapped[i], 0, (size_t)total_bytes);
   }

   d3d12->sw_fb.total_bytes = total_bytes;
   d3d12->sw_fb.dims        = VIDEO_SCALE_PACK(width, height);
   d3d12->sw_fb.format      = format;
   d3d12->sw_fb.last        = 0;
   return true;
}

static bool d3d12_get_current_software_framebuffer(
      void* data, struct retro_framebuffer* fb)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)data;
   D3D12Fence     fence;
   UINT64         done;
   unsigned       slot, k;

   if (!d3d12 || !fb)
      return false;

   /* Nothing the GPU could copy out of the loan */
   if (d3d12_frame_format(d3d12, d3d12->format) != d3d12->format)
      return false;

   /* Ensure the lent buffers exist and are sized for the requested
    * dimensions / format. */
   if (!d3d12_sw_fb_ensure(d3d12, fb->width, fb->height, d3d12->format))
      return false;

   /* The SW framebuffer optimisation only works when the core's
    * natural pitch (width * bytes-per-pixel) equals the upload
    * buffer's RowPitch.  D3D12 aligns RowPitch to 256 bytes, so
    * for many resolutions there is padding at the end of each
    * row.  Most cores render with width*bpp stride regardless of
    * what fb.pitch reports, which silently corrupts the layout.
    * When the pitches don't match, return false so the core falls
    * back to its own buffer and d3d12_update_texture handles the
    * pitch conversion efficiently via dxgi_copy. */
   {
      int bpp         = d3d12_frame_bpp(d3d12->format);
      int tight_pitch = (int)fb->width * bpp;
      if (tight_pitch != (int)d3d12->sw_fb.layout.Footprint.RowPitch)
         return false;
   }

   /* A buffer the last pushed frame is not in - the cached frame stays
    * put - and that no copy still in flight reads from. None is never
    * waited for: the core renders into its own buffer this once, and
    * the frame is copied as any other. */
   fence = d3d12->queue.fence;
   done  = fence ? fence->lpVtbl->GetCompletedValue(fence) : 0;
   for (k = 1; k < D3D12_SW_FB_SLOTS; k++)
   {
      slot = (d3d12->sw_fb.last + k) % D3D12_SW_FB_SLOTS;
      if (!fence || done >= d3d12->sw_fb.fence[slot])
         break;
   }
   if (k == D3D12_SW_FB_SLOTS)
      return false;

   fb->data         = (uint8_t *)d3d12->sw_fb.mapped[slot]
                    + d3d12->sw_fb.layout.Offset;
   fb->pitch        = d3d12->sw_fb.layout.Footprint.RowPitch;
   fb->format       = (d3d12->format == DXGI_FORMAT_R16G16B16A16_FLOAT)
      ? RETRO_PIXEL_FORMAT_SCRGB_RGBA16F
      : d3d12->format == DXGI_FORMAT_R10G10B10A2_UNORM
      ? (d3d12->flags & D3D12_ST_FLAG_SOURCE_HDR10
         ? RETRO_PIXEL_FORMAT_HDR10_2101010 : RETRO_PIXEL_FORMAT_XRGB2101010)
      : (d3d12->format == DXGI_FORMAT_B8G8R8X8_UNORM
      ? RETRO_PIXEL_FORMAT_XRGB8888 : RETRO_PIXEL_FORMAT_RGB565);
   /* The buffers are host-cached (WRITE_BACK).  Report this to the
    * core so it can use them for read-modify-write patterns without
    * falling back to its own staging buffer. */
   fb->memory_flags = RETRO_MEMORY_TYPE_CACHED;

   /* d3d12_gfx_frame() recognises a frame pushed from a lent buffer by
    * its pointer (d3d12_sw_fb_window) and has the GPU read it from
    * there; nothing is flagged, so a core that asks and then pushes
    * its own buffer, or a dupe, is served as it pushed. */

   return true;
}

/* --- GPU-native BCn compressed-texture upload (PoC) --- */
static DXGI_FORMAT d3d12_dxgi_from_gpu_format(enum texture_gpu_format fmt)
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

static bool d3d12_gfx_supports_texture_format(void* data,
      enum texture_gpu_format fmt)
{
   d3d12_video_t*                    d3d12 = (d3d12_video_t*)data;
   D3D12_FEATURE_DATA_FORMAT_SUPPORT fs;
   DXGI_FORMAT                       dxgi  = d3d12_dxgi_from_gpu_format(fmt);
   /* R10G10B10A2_UNORM is what load and update make of a pix10 image,
    * and every feature level samples it. */
   if (fmt == TEXTURE_GPU_FORMAT_RGB10A2)
      return d3d12 && d3d12->device;
   /* A typed store to R8G8B8A8 every device has */
   if (fmt == TEXTURE_GPU_FORMAT_YUV420
         || fmt == TEXTURE_GPU_FORMAT_YUV420_STRIDED)
      return d3d12 && d3d12->device && d3d12->planar_pipe;
   /* R16G16B16A16_FLOAT is sampled and filtered at every feature
    * level; load and update copy its rows as they are. */
   if (fmt == TEXTURE_GPU_FORMAT_RGBA16F)
      return d3d12 && d3d12->device;
#ifdef HAVE_DXGI_HDR
   /* The linear pipes show such a texture as linear scRGB while the
    * output is HDR; in SDR there is no linear light to show it in. */
   if (fmt == TEXTURE_GPU_FORMAT_SCRGB)
      return d3d12 && d3d12->device
         && retro_atomic_load_acquire_int(&d3d12->texture_hdr_enabled);
#endif
   if (!d3d12 || !d3d12->device || dxgi == DXGI_FORMAT_UNKNOWN)
      return false;
   fs.Format   = dxgi;
   fs.Support1 = D3D12_FORMAT_SUPPORT1_NONE;
   fs.Support2 = D3D12_FORMAT_SUPPORT2_NONE;
   if (FAILED(d3d12->device->lpVtbl->CheckFeatureSupport(d3d12->device,
         D3D12_FEATURE_FORMAT_SUPPORT, &fs, sizeof(fs))))
      return false;
   return (fs.Support1 & D3D12_FORMAT_SUPPORT1_TEXTURE2D) != 0;
}

/* The copy goes through the driver's queue and the SRV comes out of its
 * descriptor heap, so this runs on the thread that owns them. */
static uintptr_t d3d12_gfx_load_texture_compressed_internal(
      d3d12_video_t* d3d12, const struct texture_compressed* tc,
      enum texture_filter_type filter_type)
{
   d3d12_texture_t*      texture     = NULL;
   D3D12Device           device;
   DXGI_FORMAT           dxgi;
   D3D12_HEAP_PROPERTIES heap_props;
   D3D12_RESOURCE_DESC   tex_desc;
   D3D12_RESOURCE_DESC   buf_desc;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT layouts[IMAGE_MAX_MIPS];
   UINT                  num_rows[IMAGE_MAX_MIPS];
   UINT64                row_sizes[IMAGE_MAX_MIPS];
   UINT64                total_bytes = 0;
   D3D12CommandAllocator alloc       = NULL;
   D3D12GraphicsCommandList cmd       = NULL;
   uint8_t*              mapped      = NULL;
   D3D12_RANGE           norange;
   unsigned              i;
   unsigned              block_bytes = 16;
   HRESULT               hr;

   if (!d3d12 || !d3d12->device || !tc || tc->num_mips == 0)
      return 0;
   dxgi = d3d12_dxgi_from_gpu_format(tc->format);
   if (dxgi == DXGI_FORMAT_UNKNOWN)
      return 0;
   if (     tc->format == TEXTURE_GPU_FORMAT_BC1
         || tc->format == TEXTURE_GPU_FORMAT_BC4)
      block_bytes = 8;
   device = d3d12->device;

   if (!(texture = (d3d12_texture_t*)calloc(1, sizeof(*texture))))
      return 0;

   if (     filter_type == TEXTURE_FILTER_NEAREST
         || filter_type == TEXTURE_FILTER_MIPMAP_NEAREST)
      texture->sampler = d3d12->samplers[RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
   else
      texture->sampler = d3d12->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
   texture->srv_heap = &d3d12->desc.srv_heap;

   /* Default-heap texture with the file's pre-baked mip count.  No UAV
    * flags: the driver's compute mip generation cannot write BC blocks. */
   tex_desc.Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   tex_desc.Width              = tc->mips[0].width;
   tex_desc.Height             = tc->mips[0].height;
   tex_desc.DepthOrArraySize   = 1;
   tex_desc.MipLevels          = (UINT16)tc->num_mips;
   tex_desc.Format             = dxgi;
   tex_desc.SampleDesc.Count   = 1;
   tex_desc.Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN;
   tex_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;
   tex_desc.Alignment          = 0;
   tex_desc.SampleDesc.Quality = 0;
   texture->desc             = tex_desc;

   heap_props.Type                 = D3D12_HEAP_TYPE_DEFAULT;
   heap_props.CreationNodeMask     = 1;
   heap_props.VisibleNodeMask      = 1;
   heap_props.CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
   heap_props.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
   hr = device->lpVtbl->CreateCommittedResource(device, &heap_props,
         D3D12_HEAP_FLAG_NONE, &tex_desc, D3D12_RESOURCE_STATE_COPY_DEST,
         NULL, uuidof(ID3D12Resource), (void**)&texture->handle);
   if (FAILED(hr) || !texture->handle)
   {
      free(texture);
      return 0;
   }

   device->lpVtbl->GetCopyableFootprints(device, &tex_desc, 0, tc->num_mips,
         0, layouts, num_rows, row_sizes, &total_bytes);

   buf_desc.Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER;
   buf_desc.Width              = total_bytes;
   buf_desc.Height             = 1;
   buf_desc.DepthOrArraySize   = 1;
   buf_desc.MipLevels          = 1;
   buf_desc.Format             = DXGI_FORMAT_UNKNOWN;
   buf_desc.SampleDesc.Count   = 1;
   buf_desc.Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   buf_desc.Alignment          = 0;
   buf_desc.SampleDesc.Quality = 0;
   buf_desc.Flags              = D3D12_RESOURCE_FLAG_NONE;
   heap_props.Type           = D3D12_HEAP_TYPE_UPLOAD;
   hr = device->lpVtbl->CreateCommittedResource(device, &heap_props,
         D3D12_HEAP_FLAG_NONE, &buf_desc, D3D12_RESOURCE_STATE_GENERIC_READ,
         NULL, uuidof(ID3D12Resource), (void**)&texture->upload_buffer);
   if (FAILED(hr) || !texture->upload_buffer)
   {
      d3d12_release_texture(d3d12, texture);
      free(texture);
      return 0;
   }

   norange.Begin = 0;
   norange.End   = 0;
   if (FAILED(texture->upload_buffer->lpVtbl->Map(texture->upload_buffer, 0,
         &norange, (void**)&mapped)) || !mapped)
   {
      d3d12_release_texture(d3d12, texture);
      free(texture);
      return 0;
   }
   for (i = 0; i < tc->num_mips; i++)
   {
      unsigned       blocks_w  = (tc->mips[i].width + 3u) >> 2;
      unsigned       src_pitch = blocks_w * block_bytes;
      const uint8_t* src       = (const uint8_t*)tc->mips[i].data;
      uint8_t*       dst       = mapped + layouts[i].Offset;
      UINT           r;
      for (r = 0; r < num_rows[i]; r++)
         memcpy(dst + (size_t)r * layouts[i].Footprint.RowPitch,
                src + (size_t)r * src_pitch, (size_t)row_sizes[i]);
   }
   texture->upload_buffer->lpVtbl->Unmap(texture->upload_buffer, 0, NULL);

   /* One-shot copy on a temporary DIRECT command list, executed on the
    * driver's queue ahead of the frame that first samples the texture;
    * the list and its upload go once the signal behind it has passed. */
   device->lpVtbl->CreateCommandAllocator(device,
         D3D12_COMMAND_LIST_TYPE_DIRECT, uuidof(ID3D12CommandAllocator),
         (void**)&alloc);
   device->lpVtbl->CreateCommandList(device, 0, D3D12_COMMAND_LIST_TYPE_DIRECT,
         alloc, NULL, uuidof(ID3D12GraphicsCommandList), (void**)&cmd);
   for (i = 0; i < tc->num_mips; i++)
   {
      D3D12_TEXTURE_COPY_LOCATION src_loc;
      D3D12_TEXTURE_COPY_LOCATION dst_loc;
      src_loc.pResource        = texture->upload_buffer;
      src_loc.Type             = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      src_loc.PlacedFootprint  = layouts[i];
      dst_loc.pResource        = texture->handle;
      dst_loc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      dst_loc.SubresourceIndex = i;
      cmd->lpVtbl->CopyTextureRegion(cmd, &dst_loc, 0, 0, 0, &src_loc, NULL);
   }
   D3D12_RESOURCE_TRANSITION(cmd, texture->handle,
         D3D12_RESOURCE_STATE_COPY_DEST,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   cmd->lpVtbl->Close(cmd);
   {
      D3D12CommandList lists[1];
      lists[0] = (D3D12CommandList)cmd;
      d3d12->queue.handle->lpVtbl->ExecuteCommandLists(d3d12->queue.handle, 1, lists);
   }
   {
      UINT64 fence = ++d3d12->queue.fenceValue;
      d3d12->queue.handle->lpVtbl->Signal(d3d12->queue.handle,
            d3d12->queue.fence, fence);
      d3d12_retire(d3d12, NULL, (IUnknown*)cmd, fence);
      d3d12_retire(d3d12, NULL, (IUnknown*)alloc, fence);
      d3d12_retire(d3d12, NULL, (IUnknown*)texture->upload_buffer, fence);
   }
   texture->upload_buffer = NULL;

   {
      D3D12_SHADER_RESOURCE_VIEW_DESC srv;
      srv.Format                        = dxgi;
      srv.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
      srv.Texture2D.MipLevels           = tc->num_mips;
      srv.Texture2D.MostDetailedMip     = 0;
      srv.Texture2D.PlaneSlice          = 0;
      srv.Texture2D.ResourceMinLODClamp = 0.0f;
      texture->cpu_descriptor[0]  = d3d12_descriptor_heap_slot_alloc(texture->srv_heap);
      device->lpVtbl->CreateShaderResourceView(device, texture->handle,
            &srv, texture->cpu_descriptor[0]);
      texture->gpu_descriptor[0].ptr = texture->cpu_descriptor[0].ptr
            - texture->srv_heap->cpu.ptr + texture->srv_heap->gpu.ptr;
   }

   texture->size_data.x = (float)tc->mips[0].width;
   texture->size_data.y = (float)tc->mips[0].height;
   texture->size_data.z = 1.0f / (float)tc->mips[0].width;
   texture->size_data.w = 1.0f / (float)tc->mips[0].height;
   texture->dirty       = false;
   texture->media_history.managed = true;
   return (uintptr_t)texture;
}

#ifdef HAVE_THREADS
static uintptr_t d3d12_texture_load_compressed_wrap(void *data)
{
   d3d12_texture_cmd_t *cmd = (d3d12_texture_cmd_t*)data;
   cmd->handle = d3d12_gfx_load_texture_compressed_internal(
         cmd->d3d12, cmd->tc, cmd->filter_type);
   return 0;
}
#endif

static uintptr_t d3d12_gfx_load_texture_compressed(void* video_data,
      const struct texture_compressed* tc, bool threaded,
      enum texture_filter_type filter_type)
{
   d3d12_video_t* d3d12 = (d3d12_video_t*)video_data;

#ifdef HAVE_THREADS
   /* Same reasoning as d3d12_gfx_load_texture() */
   if (threaded)
   {
      d3d12_texture_cmd_t cmd;
      cmd.d3d12       = d3d12;
      cmd.image       = NULL;
      cmd.tc          = tc;
      cmd.filter_type = filter_type;
      cmd.handle      = 0;
      video_thread_texture_handle(&cmd, d3d12_texture_load_compressed_wrap);
      return cmd.handle;
   }
#endif

   return d3d12_gfx_load_texture_compressed_internal(d3d12, tc, filter_type);
}

/* DXGI carries the present interval as the SyncInterval argument of
 * Present, whose largest value is four, so this driver holds a frame
 * for at most four display intervals. */
static unsigned d3d12_get_swap_interval_cap(void *data)
{
   (void)data;
   return 4;
}

/* Restyle the existing window and let check_window report its size.
 * A failed display-mode change falls back to driver reinitialization. */
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
static void d3d12_set_video_mode(void *data, unsigned dims, bool fullscreen)
{
   (void)data;
   if (!win32_window_set_fullscreen_exclusive(dims, fullscreen))
      video_driver_modify_disp_flags(VIDEO_FLAG_DRIVER_REINIT, 0);
}
#endif

/* On the driver's own thread (see texture_lend in video_driver.h): the
 * queue fence and the draw-time copy are both the caller's thread's. */
static void *d3d12_texture_lend(void *data, uintptr_t id, unsigned slot,
      size_t pitch, size_t *out_pitch)
{
   d3d12_video_t   *d3d12   = (d3d12_video_t*)data;
   d3d12_texture_t *texture = (d3d12_texture_t*)id;
   D3D12Resource   *buf;
   D3D12_RANGE      none;
   void            *mapped  = NULL;

   if (     !d3d12 || !texture || slot > 1 || !texture->upload_buffer
         || texture->desc.MipLevels > 1
         || (size_t)texture->layout.Footprint.RowPitch < pitch
         || (!out_pitch && (size_t)texture->layout.Footprint.RowPitch != pitch))
      return NULL;
   if (out_pitch)
      *out_pitch = (size_t)texture->layout.Footprint.RowPitch;
   if (texture->lent & (1u << slot))
      return texture->lend_mapped[slot];
   buf = slot ? &texture->upload_buffer2 : &texture->upload_buffer;
   if (slot && !d3d12_texture_upload_buffer2(d3d12, texture))
      return NULL;
   none.Begin = 0;
   none.End   = 0;
   if (     FAILED((*buf)->lpVtbl->Map(*buf, 0, &none, &mapped))
         || !mapped)
      return NULL;
   texture->lend_mapped[slot] = (uint8_t*)mapped + texture->layout.Offset;
   texture->lent             |= 1u << slot;
   return texture->lend_mapped[slot];
}

/* A lent slot is the GPU's while a frame that copied from it runs, and
 * while a copy from it is still to be recorded. */
static bool d3d12_texture_lend_ready(void *data, uintptr_t id,
      unsigned slot)
{
   d3d12_video_t   *d3d12   = (d3d12_video_t*)data;
   d3d12_texture_t *texture = (d3d12_texture_t*)id;
   if (!d3d12 || !texture || slot > 1 || !(texture->lent & (1u << slot)))
      return true;
   if (texture->dirty && texture->pending == slot)
      return false;
   return d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence)
      >= texture->lend_fence[slot];
}

static void *d3d12_get_menu_framebuffer(void *data, bool rgb32,
      unsigned dims, size_t *pitch)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   d3d12_texture_t *texture;
   UINT64 done;
   unsigned slot;
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   DXGI_FORMAT source_format = rgb32 ? DXGI_FORMAT_B8G8R8A8_UNORM
      : (DXGI_FORMAT)DXGI_FORMAT_EX_A4R4G4B4_UNORM;
   DXGI_FORMAT native_format = rgb32 ? DXGI_FORMAT_B8G8R8A8_UNORM
      : DXGI_FORMAT_B4G4R4A4_UNORM;

   if (!d3d12 || !pitch || !width || !height || !d3d12->queue.fence)
      return NULL;
   texture = &d3d12->menu.texture;
   if (     !texture->upload_buffer || !texture->handle
         || texture->desc.Width != width || texture->desc.Height != height
         || d3d12->menu.source_format != source_format
         || texture->desc.Format != native_format)
      return NULL;
   done = d3d12->queue.fence->lpVtbl->GetCompletedValue(d3d12->queue.fence);
   for (slot = 0; slot < 2; slot++)
   {
      void *mapped;
      size_t upload_pitch;
      if (     (texture->dirty && texture->pending == slot)
            || done < texture->lend_fence[slot])
         continue;
      mapped = d3d12_texture_lend(data, (uintptr_t)texture, slot,
            (size_t)width * (rgb32 ? 4 : 2), &upload_pitch);
      if (mapped)
      {
         *pitch = upload_pitch;
         return mapped;
      }
   }
   return NULL;
}

/* The frame texture follows each frame's size already; the new format
 * goes into its description and the next frame makes it again, as a
 * new size would, with the history textures after it. */
static bool d3d12_set_frame_format(void *data, bool rgb32,
      unsigned input_scale)
{
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;

   (void)input_scale;
   if (     !d3d12
         || (d3d12->flags & D3D12_ST_FLAG_HW_IFACE_ENABLE)
         || d3d12->format == DXGI_FORMAT_R10G10B10A2_UNORM
         || d3d12->format == DXGI_FORMAT_R16G16B16A16_FLOAT)
      return false;
   d3d12->format = rgb32
      ? DXGI_FORMAT_B8G8R8X8_UNORM : DXGI_FORMAT_B5G6R5_UNORM;
   if (d3d12->filter.history[0].desc.Format != d3d12->format)
   {
      d3d12->filter.history[0].desc.Format = d3d12->format;
      d3d12->filter.history[0].desc.Width  = 0;
      d3d12->flags                       |= D3D12_ST_FLAG_INIT_HISTORY;
   }
   return true;
}

/* On the wrapper's thread: the newest of the frames it has drawn that is
 * there, or -1. What it does not take in time is as good as never shown. */
static int d3d12_record_latest(d3d12_video_t *d3d12)
{
   int slot;
   unsigned not_there  = 0;
   record_ring_t *ring = &d3d12->record.ring;
   ring->shown         = false;
   while (     (slot = record_ring_newest(ring, not_there)) >= 0
            && !d3d12_record_there(d3d12, slot))
      not_there       |= 1u << slot;
   return slot;
}

#ifdef D3D12_RECORD_LEND
/* That frame where it lies. Not one the viewport reaches out of, whose
 * margins are to be black, nor one in HDR. */
static bool d3d12_record_acquire(void *data, unsigned dims, bool in_turn,
      struct record_video_data *vid, struct record_video_lease *lease)
{
   int slot;
   D3D12_RANGE range;
   D3D12Resource readback;
   uint8_t *mapped      = NULL;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *footprint
                        = &d3d12->record.footprint;
   int x                = VIDEO_POS_X(d3d12->vp.pos);
   int y                = VIDEO_POS_Y(d3d12->vp.pos);

   vid->data            = NULL;
   if (!d3d12->record.enable || !d3d12->record.streaming)
      return !in_turn;
   if (     d3d12->vp.dims != dims || x < 0 || y < 0
         || x + VIDEO_SCALE_W(dims) > VIDEO_SCALE_W(d3d12->record.dims)
         || y + VIDEO_SCALE_H(dims) > VIDEO_SCALE_H(d3d12->record.dims)
         || (     d3d12->record.format != DXGI_FORMAT_R8G8B8A8_UNORM
               && d3d12->record.format != DXGI_FORMAT_B8G8R8A8_UNORM))
      return false;
   if (in_turn)
   {
      unsigned i;
      unsigned lent = 0;
      for (i = 0; i < RECORD_RING_SLOTS; i++)
         if (     d3d12->record.loan[i]
               && retro_atomic_load_acquire_int(
                     &d3d12->record.loan[i]->holds) != 1)
            lent++;
      if (lent >= RECORD_RING_LENT)
         return false;
      if ((slot = record_ring_next(&d3d12->record.ring)) < 0)
         return true;
      if (!d3d12_record_there(d3d12, slot))
      {
         if (d3d12->record.ring.behind < RECORD_RING_FULL)
            return true;
         d3d12_fence_wait(d3d12, d3d12->record.fence[slot]);
         if (!d3d12_record_there(d3d12, slot))
            return false;
      }
   }
   else if ((slot = d3d12_record_latest(d3d12)) < 0)
      return true;
   if (!d3d12->record.loan[slot])
      return false;
   readback             = d3d12->record.readback[slot];
   range.Begin          = 0;
   range.End            = (SIZE_T)d3d12->record.total_bytes;
   if (FAILED(readback->lpVtbl->Map(readback, 0, &range, (void**)&mapped)))
      return false;
   if (in_turn)
      record_ring_read(&d3d12->record.ring, slot);
   else
      record_ring_skip(&d3d12->record.ring, slot);
   AddRef(readback);
   retro_atomic_fetch_add_int(&d3d12->record.loan[slot]->holds, 1);
   lease->done          = d3d12_record_loan_done;
   lease->owner         = d3d12->record.loan[slot];
   lease->slot          = 0;
   vid->pitch           = (int)footprint->Footprint.RowPitch;
   vid->rgba            = d3d12->record.format == DXGI_FORMAT_R8G8B8A8_UNORM;
   vid->data            = mapped + (size_t)footprint->Offset
      + (size_t)y * footprint->Footprint.RowPitch + (size_t)x * 4;
   GFX_INSTR_INC(GFX_INSTR_RECORD_HOST_LEND);
   return true;
}
#endif

static bool d3d12_record_read(void *data, uint8_t *buffer, bool bgrx,
      bool *bottom_up)
{
   int slot;
   d3d12_video_t *d3d12 = (d3d12_video_t*)data;
   if (!d3d12 || !d3d12->record.enable || !d3d12->record.streaming)
      return false;
   *bottom_up           = !bgrx;
   if ((slot = d3d12_record_latest(d3d12)) < 0)
      return false;
   record_ring_skip(&d3d12->record.ring, slot);
   return d3d12_record_fetch(d3d12, slot, buffer, bgrx);
}

/* Keep independent resources and one upload allocation. Each sprite
 * records its own copy lazily, so keep a reference until it retires.
 * The compute mip filter writes black RGB at zero coverage. A white
 * view swizzle would change edge samples, so only unmipped masks use R8. */
static bool d3d12_load_menu_masks(void *data, const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8)
{
   d3d12_video_t *video = (d3d12_video_t*)data;
   d3d12_texture_t *first;
   d3d12_mask_batch_t batch = {0};
   D3D12_RANGE read_range = {0, 0};
   uint8_t *dst = NULL;
   unsigned i, size, pitch;
   bool linear = filter == TEXTURE_FILTER_LINEAR || filter == TEXTURE_FILTER_MIPMAP_LINEAR;
   bool mip = filter == TEXTURE_FILTER_MIPMAP_LINEAR || filter == TEXTURE_FILTER_MIPMAP_NEAREST;
   if (!video || !video->device || (!linear && !mip && filter != TEXTURE_FILTER_NEAREST)
         || !images || !count || (images[0].width & 1))
      return false;
   if ((r8 && mip) || !(size = gfx_menu_mask_size(images, count)))
      return false;
   batch.format = video->mask_format[mip ? 1 : 0];
   batch.count = count;

   memset(ids, 0, count * sizeof(*ids));
   for (i = 0; i < count; i++)
   {
      d3d12_texture_t *t = (d3d12_texture_t*)calloc(1, sizeof(*t));
      if (!t)
         goto fail;
      ids[i] = (uintptr_t)t;
      t->desc.Width  = size;
      t->desc.Height = size;
      t->desc.Format = mip ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8_UNORM;
      t->desc.MipLevels = mip ? UINT16_MAX : 1;
      t->sampler = video->samplers[linear ? RARCH_FILTER_LINEAR
            : RARCH_FILTER_NEAREST][RARCH_WRAP_EDGE];
      t->srv_heap = &video->desc.srv_heap;
      if (!mip)
         t->srv_mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(5, 5, 5, 0);
      t->media_storage_only = true;
      batch.index = i;
      d3d12_init_texture_ex(video->device, t, &batch);
      if (!t->handle || (!mip && t->desc.Format != DXGI_FORMAT_R8_UNORM)
            || !t->cpu_descriptor[t->desc.MipLevels - 1].ptr)
         goto fail;
   }

   first = (d3d12_texture_t*)ids[0];
   d3d12_texture_upload_init_set(video->device, first, count);
   if (!first->upload_buffer || FAILED(first->upload_buffer->lpVtbl->Map(
               first->upload_buffer, 0, &read_range, (void**)&dst)))
      goto fail;
   /* Even height and the 256-byte pitch give each copy a 512-byte
    * aligned offset. */
   pitch = first->layout.Footprint.RowPitch;
   if (!mip && !gfx_menu_mask_write(images, count, size, dst, pitch, r8))
   {
      first->upload_buffer->lpVtbl->Unmap(first->upload_buffer, 0, NULL);
      goto fail;
   }
   for (i = 0; i < count; i++)
   {
      d3d12_texture_t *t = (d3d12_texture_t*)ids[i];
      uint8_t *base = dst + i * size * pitch;
      if (i)
      {
         t->upload_buffer = first->upload_buffer;
         t->upload_buffer->lpVtbl->AddRef(t->upload_buffer);
         t->layout = first->layout;
         t->layout.Offset = (UINT64)i * size * pitch;
         t->num_rows = first->num_rows;
         t->row_size_in_bytes = first->row_size_in_bytes;
         t->total_bytes = first->total_bytes;
      }
      if (mip)
         dxgi_copy(size, size, DXGI_FORMAT_B8G8R8A8_UNORM, size * 4,
               images[i].pixels, t->desc.Format, pitch, base);
      t->dirty = true;
   }
   first->upload_buffer->lpVtbl->Unmap(first->upload_buffer, 0, NULL);
   video->mask_format[mip ? 1 : 0] = batch.format;
   Release(batch.heap);
   return true;

fail:
   /* No commands have referenced this set yet. */
   Release(batch.heap);
   for (i = 0; i < count; i++)
      if (ids[i])
      {
         d3d12_release_texture(NULL, (d3d12_texture_t*)ids[i]);
         free((void*)ids[i]);
      }
   return false;
}

static const video_poke_interface_t d3d12_poke_interface = {
   d3d12_get_flags,
   d3d12_gfx_load_texture,
   d3d12_gfx_unload_texture,
#if defined(HAVE_WINDOW) && defined(HAVE_MONITOR)
   d3d12_set_video_mode,
#else
   NULL, /* set_video_mode */
#endif
#ifdef __WINRT__
   /* UWP does not expose this information easily */
   NULL,
#else
   NULL, /* refresh_rate - handled by display server */
#endif
   d3d12_set_filtering,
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
   d3d12_gfx_set_aspect_ratio,
   d3d12_gfx_apply_state_changes,
   d3d12_set_menu_texture_frame,
   d3d12_set_menu_texture_enable,
   d3d12_gfx_set_osd_msg,
   win32_show_cursor,
   NULL, /* grab_mouse_toggle */
   d3d12_gfx_get_current_shader,
   d3d12_get_current_software_framebuffer,
   d3d12_get_hw_render_interface,
#ifdef HAVE_DXGI_HDR
   d3d12_set_hdr_menu_nits,
   d3d12_set_hdr_paper_white_nits,
   d3d12_set_hdr_expand_gamut,
   d3d12_set_hdr_scanlines,
   d3d12_set_hdr_subpixel_layout,
#else
      NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL, /* set_hdr_subpixel_layout */
#endif
   d3d12_gfx_supports_texture_format,
   d3d12_gfx_load_texture_compressed,
   d3d12_present_last,
   d3d12_get_last_present_time,
   d3d12_hw_ring_install, /* version 2 frames; see d3d12_hw_ring_frame_t */
   d3d12_hw_ring_fence_new,
   d3d12_hw_ring_fence_free,
   d3d12_hw_ring_fence_signal,
   d3d12_hw_ring_fence_wait,
   d3d12_hw_ring_capture,
   d3d12_hw_ring_present_slot,
   NULL, /* hw_ring_context_new */
   NULL, /* hw_ring_context_free */
   NULL, /* hw_ring_framebuffer */
   d3d12_gfx_update_texture,
   d3d12_get_swap_interval_cap,
   d3d12_texture_lend,
   d3d12_texture_lend_ready,
   NULL, /* get_last_present_wait */
   d3d12_set_view_count,
   NULL, /* hw_context_destroying */
   NULL, /* get_headset_refresh */
   d3d12_set_frame_format,
   d3d12_frame_mem_alloc,
   d3d12_frame_mem_ready,
   d3d12_frame_mem_free,
   d3d12_get_device,
#ifdef D3D12_FRAME_IMPORT
   d3d12_import_texture,
#else
   NULL, /* import_texture */
#endif
   NULL, /* get_last_present_sync */
   d3d12_record_read,
#ifdef D3D12_FRAME_IMPORT
   d3d12_import_movie_frame,
#else
   NULL, /* import_movie_frame */
#endif
   d3d12_get_menu_framebuffer,
   d3d12_menu_mem_alloc,
   D3D12_TEXTURE_DATA_PITCH_ALIGNMENT,
   false, /* texture_lend_per_write */
   d3d12_driver_pacing_set,
   d3d12_driver_pacing_wait,
   d3d12_driver_pacing_mark,
   NULL, /* prepare_import_texture */
   NULL, /* frame_mem_map */
   d3d12_present_immediate,
   NULL, /* hw_context_destroyed */
   NULL, /* get_last_present_frame */
   d3d12_gfx_read_viewport_begin,
   d3d12_load_menu_masks,
#ifdef D3D12_RECORD_LEND
   d3d12_record_acquire,
#else
   NULL, /* record_acquire */
#endif
   d3d12_grow_view_count,
   true  /* shader_off_posts */
};

static void d3d12_gfx_get_poke_interface(void* data, const video_poke_interface_t** iface)
{
   *iface = &d3d12_poke_interface;
}

#ifdef HAVE_GFX_WIDGETS
static bool d3d12_gfx_widgets_enabled(void *data) { return true; }
#endif

static font_renderer_t d3d12_font = {
   d3d12_font_init,
   d3d12_font_free,
   d3d12_font_render_msg,
   "d3d12",
   d3d12_font_get_glyph,
   d3d12_font_bind_block,
   d3d12_font_flush_block,
   d3d12_font_get_message_width,
   d3d12_font_get_line_metrics
};

video_driver_t video_d3d12 = {
   d3d12_gfx_init,
   d3d12_gfx_frame,
   d3d12_gfx_set_nonblock_state,
   d3d12_gfx_alive,
   win32_has_focus,
   d3d12_gfx_suppress_screensaver,
   d3d12_gfx_has_windowed,
   d3d12_gfx_set_shader,
   d3d12_gfx_free,
   "d3d12",
   NULL, /* set_viewport */
   d3d12_gfx_set_rotation,
   d3d12_gfx_viewport_info,
   d3d12_gfx_read_viewport,
#ifdef HAVE_OVERLAY
   d3d12_get_overlay_interface,
#endif
   d3d12_gfx_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   d3d12_shader_load_begin,
   d3d12_shader_load_step,
#ifdef HAVE_GFX_WIDGETS
   d3d12_gfx_widgets_enabled,
#endif
   NULL, /* invalidate_hw_render_cache */
#ifdef HAVE_DXGI_HDR
   d3d12_gfx_read_viewport_hdr,
#else
   NULL, /* read_viewport_hdr */
#endif
   &d3d12_font,
#ifdef HAVE_OPENXR
   NULL, /* set_vr_content_info */
#endif
   d3d12_gfx_read_viewport_bgrx,
   true, /* max_geometry_in_place */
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

#ifdef HAVE_SLANG
#include "../common/hdr_viewer_colour.h"

/* Record reads in the frame list's next submission. Immediate import
 * lists must not reuse these versions until that list has been queued. */
static void d3d12_media_read_history(d3d12_video_t *video,
      d3d12_filter_chain_t *chain, d3d12_texture_t *texture)
{
   int i;
   d3d12_media_read_texture(video, texture);
   if (chain->history_borrowed)
      for (i = 0; i <= chain->shader_preset->history_size; i++)
         if (chain->history[i].media_version)
            d3d12_media_read_texture(video, &chain->history[i]);
}

#ifdef HAVE_DXGI_HDR
/* Whether each pass that reads the frame has its viewer's pipeline; one
 * that does not draws with its own */
static bool d3d12_viewer_built(const d3d12_filter_chain_t *c)
{
   unsigned i;
   for (i = 0; i < c->shader_preset->passes; i++)
      if (!c->pass[i].viewer_pipe && c->pass[i].semantics.reads_frame)
         return false;
   return true;
}

/* Whether HDR pictures are drawn with the preset: not while a load builds
 * the variants of its passes that do, nor if one can't be had */
static bool d3d12_viewer_ready(d3d12_video_t *d3d12)
{
#ifdef HAVE_RSLC
   shader_load_deferred_t *d;
   d3d12->viewer_used = true;
   if (d3d12_viewer_built(&d3d12->filter))
      return true;
   if (d3d12->viewer_tried)
      return false;
   d3d12->viewer_wanted = true;
   if (video_driver_views_load_want())
      return false;
   if ((d = (shader_load_deferred_t*)calloc(1, sizeof(*d))))
   {
      d->type  = RARCH_SHADER_SLANG;
      d->views = true;
      d->state = SHADER_LOAD_COMPILING;
      if (d3d12_shader_load_begin(d3d12, d))
      {
         ((d3d12_deferred_state_t*)d->driver_data)->viewer_now = true;
         while (d3d12_shader_load_step(d3d12, d)) { }
      }
      free(d);
   }
   d3d12->viewer_tried = true;
   return d3d12_viewer_built(&d3d12->filter);
#else
   /* nothing else converts them */
   (void)d3d12;
   return false;
#endif
}
#endif

static bool gfx_display_d3d12_media_shader_draw(void *data, uintptr_t image,
      unsigned source_dims, unsigned video_dims, unsigned pos, unsigned dims)
{
   d3d12_video_t *video = (d3d12_video_t*)data;
   d3d12_texture_t *texture = (d3d12_texture_t*)image;
   d3d12_filter_chain_t *chain;
   struct retro_video_view view;
   gfx_display_ctx_draw_t draw;
   struct video_coords coords;
   static const float white[16] = {1, 1, 1, 1, 1, 1, 1, 1,
                                    1, 1, 1, 1, 1, 1, 1, 1};
   d3d12_texture_t *output;
   unsigned pass_index, output_mode;
   bool copy;
   bool hdr = false;
   if (!video || !texture || !video->media_shader_info
         || !video->media_shader_info->shader_active
         || !video->filter.shader_preset || !video->bloom.target.ptr)
      return false;
#ifdef HAVE_DXGI_HDR
   hdr = (video->flags & D3D12_ST_FLAG_HDR_ENABLE) != 0;
   if (hdr && texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT
         && !d3d12_viewer_ready(video)) return false;
#endif
   if (!hdr && !d3d12_views_init(video)) return false;
   if (texture->dirty) d3d12_upload_texture(video->queue.cmd, texture, video);
   video->media_shader_texture = texture;
   if (!video->media_shader_chain && !video->media_shader_attempted)
   {
      video->media_shader_attempted = true;
      video->media_shader_chain = d3d12_chain_clone(video, &video->filter, true);
   }
   if (!(chain = video->media_shader_chain))
      return false;
   output_mode = d3d12_viewer_output_mode(chain);
   memset(&view, 0, sizeof(view));
   view.width = VIDEO_SCALE_W(source_dims);
   view.height = VIDEO_SCALE_H(source_dims);
   gfx_media_history_begin(&texture->media_history, (uintptr_t)chain,
         chain->media_source == image, chain->history_made);
   chain->media_source = image;
   chain->media_history = &texture->media_history;
   chain->media_owner = texture;
   if (!chain->shader_preset->history_size)
      chain->history[0].size_data = texture->size_data;
   copy = d3d12_views_chain_frame(video, chain, &view, dims, texture->handle,
         source_dims, chain->shader_preset->history_size == 0, true);
   if (copy)
   {
      D3D12GraphicsCommandList cmd = video->queue.cmd;
      D3D12_TEXTURE_COPY_LOCATION from, to;
      from.pResource = texture->handle;
      from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      from.SubresourceIndex = 0;
      to.pResource = chain->history[chain->history_shared ? chain->history_slot : 0].handle;
      to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      to.SubresourceIndex = 0;
      D3D12_RESOURCE_TRANSITION(cmd, from.pResource,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
      D3D12_RESOURCE_TRANSITION(cmd, to.pResource,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
      cmd->lpVtbl->CopyTextureRegion(cmd, &to, 0, 0, 0, &from, NULL);
      gfx_media_history_written(chain->media_history);
      if (chain->history_shared)
         gfx_media_history_ring_advance(&chain->history_ring, chain->history_slot);
      D3D12_RESOURCE_TRANSITION(cmd, from.pResource,
            D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      D3D12_RESOURCE_TRANSITION(cmd, to.pResource,
            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   }
   d3d12_media_read_history(video, chain, texture);
   chain->media_history = NULL;
   chain->media_owner = NULL;
   d3d12_views_bind(video);
   video->queue.cmd->lpVtbl->SetGraphicsRootSignature(video->queue.cmd,
         video->desc.sl_rootSignature);
   chain->rot = 0;
   d3d12_chain_frame(video, chain, video->media_shader_info,
         video->media_shader_frame, true);
   for (pass_index = 0; pass_index < chain->shader_preset->passes; pass_index++)
   {
      chain->pass[pass_index].rotation = 0;
      chain->pass[pass_index].frame_direction = 1;
      chain->pass[pass_index].source_hdr = 0;
      chain->pass[pass_index].passthrough = output_mode != 0;
#ifdef HAVE_DXGI_HDR
      hdr_viewer_colour_rows(chain->pass[pass_index].viewer_colour_rows,
            hdr && texture->desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT,
            output_mode ? video->hdr.ubo_values.paper_white_nits : video->hdr.menu_nits,
            video->hdr.ubo_values.expand_gamut);
#endif
      chain->pass[pass_index].core_aspect = (float)view.width / view.height;
      chain->pass[pass_index].core_aspect_rot = chain->pass[pass_index].core_aspect;
   }
   chain->final = d3d12_chain_render(video, chain, chain->frame_res, NULL);
   output = chain->final;
   if (!output && !hdr)
   {
      struct d3d12_views_draw view_draw;
      video_views_rect_t rect;
      memset(&view_draw, 0, sizeof(view_draw));
      view_draw.video_info = video->media_shader_info;
      view_draw.target = video->bloom.target;
      view_draw.src_dims = source_dims;
      rect.pos = VIDEO_POS_PACK(VIDEO_POS_X(pos), (int)VIDEO_SCALE_H(video_dims)
            - VIDEO_POS_Y(pos) - (int)VIDEO_SCALE_H(dims));
      rect.dims = dims;
      d3d12_views_draw_pass(video, &view_draw, chain, &rect, &rect, 0);
      d3d12_sprites_begin(video);
      video->effect_desc_valid = false;
      return true;
   }
   video->queue.cmd->lpVtbl->OMSetRenderTargets(video->queue.cmd,
         1, &video->bloom.target, FALSE, NULL);
   d3d12_sprites_begin(video);
   if (!output) return false;
   memset(&draw, 0, sizeof(draw));
   memset(&coords, 0, sizeof(coords));
   coords.color = white;
   draw.coords = &coords;
   output->sampler = video->samplers[RARCH_FILTER_LINEAR][RARCH_WRAP_EDGE];
   draw.texture = (uintptr_t)output;
   draw.pos = pos;
   draw.dims = dims;
   gfx_display_d3d12_draw(&draw, video, video_dims);
   video->effect_desc_valid = false;
   return true;
}
#endif

/* One borrowed spectrum row goes into the existing fenced upload arena. */
static enum video_texture_update gfx_display_d3d12_music_upload(void *data,
      uintptr_t handle, unsigned row, const void *pixels)
{
   d3d12_video_t *video = (d3d12_video_t*)data;
   d3d12_texture_t *texture = (d3d12_texture_t*)handle;
   D3D12_TEXTURE_COPY_LOCATION src, dst;
   UINT64 done;
   unsigned slot, i;
   if (!video || !texture || !pixels || !d3d12_music_pipeline(video) || !video->mesh_cb_mapped
         || texture->desc.Width != 484 || texture->desc.Height != 256 || row >= 256
         || (texture->desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM
            && texture->desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM)) return VIDEO_TEXTURE_UPDATE_REFUSED;
   slot = (video->mesh_cb_next + 1u) & ~1u;
   if (slot + 8 > D3D12_MESH_CB_SLOTS) slot = 0;
   done = video->queue.fence->lpVtbl->GetCompletedValue(video->queue.fence);
   for (i = 0; i < 8; i++)
      if (video->mesh_cb_fence[slot + i] > done) return VIDEO_TEXTURE_UPDATE_DROPPED;
   if (texture->dirty) d3d12_upload_texture(video->queue.cmd, texture, video);
   memcpy(video->mesh_cb_mapped + (size_t)slot * D3D12_MESH_CB_SIZE, pixels, 484 * 4);
   for (i = 0; i < 8; i++) video->mesh_cb_fence[slot + i] = video->queue.fenceValue + 1;
   video->mesh_cb_next = slot + 8 == D3D12_MESH_CB_SLOTS ? 0 : slot + 8;
   memset(&src, 0, sizeof(src)); memset(&dst, 0, sizeof(dst));
   src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.pResource = video->mesh_cb;
   src.PlacedFootprint.Offset = (UINT64)slot * D3D12_MESH_CB_SIZE;
   src.PlacedFootprint.Footprint.Format = texture->desc.Format;
   src.PlacedFootprint.Footprint.Width = 484; src.PlacedFootprint.Footprint.Height = 1;
   src.PlacedFootprint.Footprint.Depth = 1; src.PlacedFootprint.Footprint.RowPitch = 2048;
   dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; dst.pResource = texture->handle;
   D3D12_RESOURCE_TRANSITION(video->queue.cmd, texture->handle,
         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
   video->queue.cmd->lpVtbl->CopyTextureRegion(video->queue.cmd, &dst, 0, row, 0, &src, NULL);
   D3D12_RESOURCE_TRANSITION(video->queue.cmd, texture->handle,
         D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   return VIDEO_TEXTURE_UPDATE_DONE;
}

gfx_display_ctx_driver_t gfx_display_ctx_d3d12 = {
   gfx_display_d3d12_draw,
   gfx_display_d3d12_draw_pipeline,
   gfx_display_d3d12_blend_begin,
   gfx_display_d3d12_blend_end,
   NULL,                                     /* get_default_mvp        */
   NULL,                                     /* get_default_vertices   */
   NULL,                                     /* get_default_tex_coords */
   &d3d12_font,
   GFX_VIDEO_DRIVER_DIRECT3D12,
   "d3d12",
   true,
   true,
   gfx_display_d3d12_scissor_begin,
   gfx_display_d3d12_scissor_end,
   gfx_display_d3d12_mesh_draw,
   gfx_display_d3d12_bloom_begin,
   gfx_display_d3d12_bloom_end,
   NULL,                                     /* bloom_composite */
   gfx_display_d3d12_effect_install,
#ifdef HAVE_SLANG
   gfx_display_d3d12_media_shader_draw,
#else
   NULL,
#endif
   gfx_display_d3d12_blur_rect,
   gfx_display_d3d12_music_upload,
};
