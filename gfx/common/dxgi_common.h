#ifndef _DXGI_COMMON_H
#define _DXGI_COMMON_H

#include <retro_inline.h>
#include <retro_common_api.h>

#ifndef HAVE_DXGI_HDR
#define HAVE_DXGI_HDR
#endif

#ifdef HAVE_DXGI_HDR
#ifndef ALIGN
#ifdef _MSC_VER
#define ALIGN(x) __declspec(align(x))
#else
#define ALIGN(x) __attribute__((aligned(x)))
#endif
#endif

#include <gfx/math/matrix_types.h>

RETRO_BEGIN_DECLS

typedef struct ALIGN(16)
{
   math_matrix_4x4   mvp;
   struct
   {
      float width;
      float height;
   } source_size;
   struct
   {
      float width;
      float height;
   } output_size;
   float             paper_white_nits;    /* 200.0f  */
   unsigned          subpixel_layout;     /* 0       */
   float             scanlines;           /* 1.0f    */
   unsigned          expand_gamut;        /* 0       */
   float             inverse_tonemap;     /* 1.0f    */
   float             hdr10;               /* 1.0f    */
   unsigned          hdr_mode;            /* 0 = off, 1 = HDR10, 2 = scRGB, 3 = PQ->scRGB, 4 = scRGB->PQ */
} dxgi_hdr_uniform_t;

enum dxgi_swapchain_bit_depth
{
   DXGI_SWAPCHAIN_BIT_DEPTH_8 = 0,
   DXGI_SWAPCHAIN_BIT_DEPTH_10,
   DXGI_SWAPCHAIN_BIT_DEPTH_16,
   DXGI_SWAPCHAIN_BIT_DEPTH_COUNT
};
#endif

#ifdef __MINGW32__
#define __REQUIRED_RPCNDR_H_VERSION__ 475
/* Pointer parameters */
#define _In_
#define _Out_
#define _Inout_
#define _In_z_
#define _Inout_z_
#define _In_reads_(s)
#define _In_reads_bytes_(s)
#define _In_reads_z_(s)
#define _In_reads_or_z_(s)
#define _Out_writes_(s)
#define _Out_writes_bytes_(s)
#define _Out_writes_z_(s)
#define _Inout_updates_(s)
#define _Inout_updates_bytes_(s)
#define _Inout_updates_z_(s)
#define _Out_writes_to_(s,c)
#define _Out_writes_bytes_to_(s, c)
#define _Out_writes_all_(s)
#define _Out_writes_bytes_all_(s)
#define _Inout_updates_to_(s, c)
#define _Inout_updates_bytes_to_(s, c)
#define _Inout_updates_all_(s)
#define _Inout_updates_bytes_all_(s)
#define _In_reads_to_ptr_(p)
#define _In_reads_to_ptr_z_(p)
#define _Out_writes_to_ptr_(p)
#define _Out_writes_to_ptr_z(p)

/* Optional pointer parameters */
#define __in_opt
#define __out_opt
#define __inout_opt
#define _In_opt_
#define _Out_opt_
#define _Inout_opt_
#define _In_opt_z_
#define _Inout_opt_z_
#define _In_reads_opt_(s)
#define _In_reads_bytes_opt_(s)
#define _In_reads_opt_z_(s)

#define _Out_writes_opt_(s)
#define _Out_writes_opt_z_(s)
#define _Inout_updates_opt_(s)
#define _Inout_updates_bytes_opt_(s)
#define _Inout_updates_opt_z_(s)
#define _Out_writes_to_opt_(s, c)
#define _Out_writes_bytes_to_opt_(s, c)
#define _Out_writes_all_opt_(s)
#define _Out_writes_bytes_all_opt_(s)

#define _Inout_updates_to_opt_(s, c)
#define _Inout_updates_bytes_to_opt_(s, c)
#define _Inout_updates_all_opt_(s)
#define _Inout_updates_bytes_all_opt_(s)
#define _In_reads_to_ptr_opt_(p)
#define _In_reads_to_ptr_opt_z_(p)
#define _Out_writes_to_ptr_opt_(p)
#define _Out_writes_to_ptr_opt_z_(p)

/* Output pointer parameters */
#define _Outptr_
#define _Outptr_opt_
#define _Outptr_result_maybenull_
#define _Outptr_opt_result_maybenull_
#define _Outptr_result_z_
#define _Outptr_opt_result_z_
#define _Outptr_result_maybenull_z_
#define _Outptr_opt_result_maybenull_z_
#define _COM_Outptr_
#define _COM_Outptr_opt_
#define _COM_Outptr_result_maybenull_
#define _COM_Outptr_opt_result_maybenull_
#define _Outptr_result_buffer_(s)
#define _Outptr_result_bytebuffer_(s)
#define _Outptr_opt_result_buffer_(s)
#define _Outptr_opt_result_bytebuffer_(s)
#define _Outptr_result_buffer_to_(s, c)
#define _Outptr_result_bytebuffer_to_(s, c)
#define _Outptr_result_bytebuffer_maybenull_(s)
#define _Outptr_opt_result_buffer_to_(s, c)
#define _Outptr_opt_result_bytebuffer_to_(s, c)
#define _Result_nullonfailure_
#define _Result_zeroonfailure_
#define _Outptr_result_nullonfailure_
#define _Outptr_opt_result_nullonfailure_
#define _Outref_result_nullonfailure_

/* Output reference parameters */
#define _Outref_
#define _Outref_result_maybenull_
#define _Outref_result_buffer_(s)
#define _Outref_result_bytebuffer_(s)
#define _Outref_result_buffer_to_(s, c)
#define _Outref_result_bytebuffer_to_(s, c)
#define _Outref_result_buffer_all_(s)
#define _Outref_result_bytebuffer_all_(s)
#define _Outref_result_buffer_maybenull_(s)
#define _Outref_result_bytebuffer_maybenull_(s)
#define _Outref_result_buffer_to_maybenull_(s, c)
#define _Outref_result_bytebuffer_to_maybenull_(s, c)
#define _Outref_result_buffer_all_maybenull_(s)
#define _Outref_result_bytebuffer_all_maybenull_(s)

/* Return values */
#define _Ret_z_
#define _Ret_writes_(s)
#define _Ret_writes_bytes_(s)
#define _Ret_writes_z_(s)
#define _Ret_writes_bytes_to_(s, c)
#define _Ret_writes_maybenull_(s)
#define _Ret_writes_to_maybenull_(s, c)
#define _Ret_writes_maybenull_z_(s)
#define _Ret_maybenull_
#define _Ret_maybenull_z_
#define _Ret_null_
#define _Ret_notnull_
#define _Ret_writes_bytes_to_(s, c)
#define _Ret_writes_bytes_maybenull_(s)
#define _Ret_writes_bytes_to_maybenull_(s, c)

/* Other common annotations */
#define _In_range_(low, hi)
#define _Out_range_(low, hi)
#define _Ret_range_(low, hi)
#define _Deref_in_range_(low, hi)
#define _Deref_out_range_(low, hi)
#define _Deref_inout_range_(low, hi)
#define _Pre_equal_to_(expr)
#define _Post_equal_to_(expr)
#define _Struct_size_bytes_(size)

/* Function annotations */
#define _Called_from_function_class_(name)
#define _Check_return_ __checkReturn
#define _Function_class_(name)
#define _Raises_SEH_exception_
#define _Maybe_raises_SEH_exception_
#define _Must_inspect_result_
#define _Use_decl_annotations_

/* Success/failure annotations */
#define _Always_(anno_list)
#define _On_failure_(anno_list)
#define _Return_type_success_(expr)
#define _Success_(expr)

#define _Reserved_
#define _Const_

/* Buffer properties */
#define _Readable_bytes_(s)
#define _Readable_elements_(s)
#define _Writable_bytes_(s)
#define _Writable_elements_(s)
#define _Null_terminated_
#define _NullNull_terminated_
#define _Pre_readable_size_(s)
#define _Pre_writable_size_(s)
#define _Pre_readable_byte_size_(s)
#define _Pre_writable_byte_size_(s)
#define _Post_readable_size_(s)
#define _Post_writable_size_(s)
#define _Post_readable_byte_size_(s)
#define _Post_writable_byte_size_(s)

/* Field properties */
#define _Field_size_(s)
#define _Field_size_full_(s)
#define _Field_size_full_opt_(s)
#define _Field_size_opt_(s)
#define _Field_size_part_(s, c)
#define _Field_size_part_opt_(s, c)
#define _Field_size_bytes_(size)
#define _Field_size_bytes_full_(size)
#define _Field_size_bytes_full_opt_(s)
#define _Field_size_bytes_opt_(s)
#define _Field_size_bytes_part_(s, c)
#define _Field_size_bytes_part_opt_(s, c)
#define _Field_z_
#define _Field_range_(min, max)

/* Structural annotations */
#define _At_(e, a)
#define _At_buffer_(e, i, c, a)
#define _Group_(a)
#define _When_(e, a)

/* printf/scanf annotations */
#define _Printf_format_string_
#define _Scanf_format_string_
#define _Scanf_s_format_string_
#define _Format_string_impl_(kind,where)
#define _Printf_format_string_params_(x)
#define _Scanf_format_string_params_(x)
#define _Scanf_s_format_string_params_(x)

/* Analysis */
#define _Analysis_assume_(expr)
#define _Analysis_assume_nullterminated_(expr)

#ifndef RARCH_INTERNAL
#define __in
#define __out
#endif

#define __in_bcount(size)
#define __in_ecount(size)
#define __out_bcount(size)
#define __out_bcount_part(size, length)
#define __out_ecount(size)
#define __inout
#define __deref_out_ecount(size)
#define __in_ecount_opt(s)

#define _In_
#define _In_opt_
#define _Null_

#define _Out_writes_bytes_opt_(s)
#define _Out_writes_bytes_(s)
#define _In_reads_bytes_(s)
#define _Inout_opt_bytecount_(s)

#ifndef __cplusplus
#define static_assert _Static_assert
#endif
#endif

#include <assert.h>
#include "../include/dxsdk/dxgi1_6.h"

#ifndef countof
#define countof(a) (sizeof(a) / sizeof(*a))
#endif

#ifndef uuidof
#if defined(__cplusplus)
#define uuidof(type) IID_##type
#else
#define uuidof(type) &IID_##type
#endif
#endif

#if !defined(__cplusplus) || defined(CINTERFACE)
#ifndef COM_RELEASE_DECLARED
#define COM_RELEASE_DECLARED
static INLINE ULONG Release(void* object)
{
   if (object)
      return ((IUnknown*)object)->lpVtbl->Release((IUnknown*)object);

   return 0;
}
#endif
#endif

/* Keep a screenshot read window inside the source surface.
 *
 * read_viewport copies a (w x h) window starting at (x, y) out of a
 * mapped copy of the backbuffer.  The viewport comes from user settings
 * (custom aspect ratio) and can hang off the right or bottom edge, in
 * which case the copy loops would read past the end of each row and,
 * on the last rows, past the end of the mapping.
 *
 * w / h are also the stride and row count of the caller's output
 * buffer, so they must not shrink here any further than the caller
 * already expects (it clamps to the output size the same way).  The
 * window is slid back inside the surface instead. */
static INLINE void dxgi_readback_clamp_window(
      unsigned src_w, unsigned src_h,
      unsigned *x, unsigned *y, unsigned *w, unsigned *h)
{
   if (*w > src_w)
      *w = src_w;
   if (*h > src_h)
      *h = src_h;
   if (*x > src_w - *w)
      *x = src_w - *w;
   if (*y > src_h - *h)
      *y = src_h - *h;
}

#if !defined(__cplusplus) || defined(CINTERFACE)
#ifndef COM_ADDREF_DECLARED
#define COM_ADDREF_DECLARED
static INLINE ULONG AddRef(void* object)
{
   if (object)
      return ((IUnknown*)object)->lpVtbl->AddRef((IUnknown*)object);

   return 0;
}
#endif
#endif

/* auto-generated */

typedef IDXGIObject*            DXGIObject;
typedef IDXGIDeviceSubObject*   DXGIDeviceSubObject;
typedef IDXGIResource*          DXGIResource;
typedef IDXGIKeyedMutex*        DXGIKeyedMutex;
typedef IDXGISurface1*          DXGISurface;
typedef IDXGIOutput*            DXGIOutput;
typedef IDXGIOutput6*           DXGIOutput6;
typedef IDXGIDevice*            DXGIDevice;
typedef IDXGIFactory1*          DXGIFactory1;
#ifdef __WINRT__
typedef IDXGIFactory2*          DXGIFactory2;
#endif
typedef IDXGIAdapter1*          DXGIAdapter;
typedef IDXGIDisplayControl*    DXGIDisplayControl;
typedef IDXGIOutputDuplication* DXGIOutputDuplication;
typedef IDXGIDecodeSwapChain*   DXGIDecodeSwapChain;
typedef IDXGIFactoryMedia*      DXGIFactoryMedia;
typedef IDXGISwapChainMedia*    DXGISwapChainMedia;
typedef IDXGISwapChain4*        DXGISwapChain;

#if !defined(__cplusplus) || defined(CINTERFACE)
static INLINE HRESULT DXGIWaitForVBlank(DXGIOutput output)
{
   return output->lpVtbl->WaitForVBlank(output);
}

static INLINE HRESULT DXGIMakeWindowAssociation(DXGIFactory1 factory, HWND window_handle, UINT flags)
{
   return factory->lpVtbl->MakeWindowAssociation(factory, window_handle, flags);
}

static const GUID libretro_IID_IDXGIFactory2 = { 0x50c83a1c,0xe072,0x4c48, { 0x87,0xb0,0x36,0x30,0xfa,0x36,0xa6,0xd0 } };

/* Flip model: allows setting scaling to DXGI_SCALING_NONE, preventing the frame stretching
 * that the legacy CreateSwapChain() causes when switching screen modes. */
static INLINE HRESULT DXGICreateSwapChain(
      DXGIFactory1 factory, void* device, DXGI_SWAP_CHAIN_DESC* desc, DXGISwapChain* swap_chain)
{
   IDXGIFactory2 *factory2 = NULL;
#ifdef __cplusplus
   REFIID factory2_iid = libretro_IID_IDXGIFactory2;
#else
   REFIID factory2_iid = &libretro_IID_IDXGIFactory2;
#endif
   if (     desc->SwapEffect >= DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL
         && SUCCEEDED(factory->lpVtbl->QueryInterface(factory,
               factory2_iid, (void**)&factory2)))
   {
      HRESULT hr;
      DXGI_SWAP_CHAIN_DESC1 desc1 = {0};
      desc1.Width       = desc->BufferDesc.Width;
      desc1.Height      = desc->BufferDesc.Height;
      desc1.Format      = desc->BufferDesc.Format;
      desc1.SampleDesc  = desc->SampleDesc;
      desc1.BufferUsage = desc->BufferUsage;
      desc1.BufferCount = desc->BufferCount;
      desc1.Scaling     = DXGI_SCALING_NONE;
      desc1.SwapEffect  = desc->SwapEffect;
      desc1.Flags       = desc->Flags;
      hr = factory2->lpVtbl->CreateSwapChainForHwnd(factory2,
            (IUnknown*)device, desc->OutputWindow, &desc1, NULL, NULL,
            (IDXGISwapChain1**)swap_chain);
      factory2->lpVtbl->Release(factory2);
      if (SUCCEEDED(hr))
         return hr;
   }
   return factory->lpVtbl->CreateSwapChain(
         factory, (IUnknown*)device, desc, (IDXGISwapChain**)swap_chain);
}

#ifdef __WINRT__
static INLINE HRESULT DXGICreateSwapChainForCoreWindow(
      DXGIFactory2 factory, void* device, void* corewindow, DXGI_SWAP_CHAIN_DESC1* desc, DXGIOutput restrict_to, DXGISwapChain* swap_chain)
{
   return factory->lpVtbl->CreateSwapChainForCoreWindow(
         factory, (IUnknown*)device, (IUnknown*)corewindow, desc, restrict_to, (IDXGISwapChain1**)swap_chain);
}
#endif

static INLINE HRESULT DXGIEnumAdapters1(DXGIFactory1 factory, UINT id, DXGIAdapter* adapter)
{
   return factory->lpVtbl->EnumAdapters1(factory, id, adapter);
}

#ifdef __WINRT__
static INLINE HRESULT DXGIEnumAdapters2(DXGIFactory2 factory, UINT id, DXGIAdapter* adapter)
{
   return factory->lpVtbl->EnumAdapters1(factory, id, adapter);
}
#endif

#define DXGIPresent(swap_chain, sync_interval, flags) ((swap_chain)->lpVtbl->Present((swap_chain), (UINT)(sync_interval), flags))

#define DXGIResizeBuffers(swap_chain, buffer_count, width, height, new_format, swap_chain_flags) ((swap_chain)->lpVtbl->ResizeBuffers((swap_chain), buffer_count, width, height, new_format, swap_chain_flags))

static INLINE HRESULT DXGIGetContainingOutput(DXGISwapChain swap_chain, DXGIOutput* output)
{
   return swap_chain->lpVtbl->GetContainingOutput(swap_chain, output);
}

static INLINE HRESULT DXGISetMaximumFrameLatency(DXGISwapChain swap_chain, UINT max_latency)
{
   return swap_chain->lpVtbl->SetMaximumFrameLatency(swap_chain, max_latency);
}
static INLINE HRESULT DXGIGetMaximumFrameLatency(DXGISwapChain swap_chain, UINT* max_latency)
{
   return swap_chain->lpVtbl->GetMaximumFrameLatency(swap_chain, max_latency);
}
static INLINE HANDLE DXGIGetFrameLatencyWaitableObject(DXGISwapChain swap_chain)
{
   return swap_chain->lpVtbl->GetFrameLatencyWaitableObject(swap_chain);
}
static INLINE UINT DXGIGetCurrentBackBufferIndex(DXGISwapChain swap_chain)
{
   return swap_chain->lpVtbl->GetCurrentBackBufferIndex(swap_chain);
}
#endif
/* end of auto-generated */

static INLINE HRESULT DXGICreateFactory1(DXGIFactory1* factory)
{
   return CreateDXGIFactory1(uuidof(IDXGIFactory1), (void**)factory);
}
#ifdef __WINRT__
static INLINE HRESULT DXGICreateFactory2(DXGIFactory2* factory)
{
   return CreateDXGIFactory1(uuidof(IDXGIFactory2), (void**)factory);
}
#endif

/* internal */

#include "../drivers_shader/glslang_util.h"

#define DXGI_COLOR_RGBA(r, g, b, a) (((UINT32)(a) << 24) | ((UINT32)(b) << 16) | ((UINT32)(g) << 8) | ((UINT32)(r) << 0))

typedef enum
{
   DXGI_FORMAT_EX_A4R4G4B4_UNORM = 1000
} DXGI_FORMAT_EX;

typedef struct
{
   float x;
   float y;
   float z;
   float w;
} float4_t;

RETRO_BEGIN_DECLS

DXGI_FORMAT* dxgi_get_format_fallback_list(DXGI_FORMAT format);

#if defined(HAVE_THREADS) && !defined(__WINRT__)
/* Pair each successful start with one take, even on window failure.
 * A NULL result means the caller must create its own factory. */
bool dxgi_factory_start(void);
DXGIFactory1 dxgi_factory_take(void);
#endif

/* Whether a shader reads @format as int or uint. Those can be loaded
 * but not filtered, so they have no SHADER_SAMPLE support and no mips. */
bool dxgi_format_is_integer(DXGI_FORMAT format);

struct video_viewport;
bool dxgi_readback_pixels(uint8_t *dst, const void *data, unsigned pitch,
      DXGI_FORMAT format, unsigned tex_w, unsigned tex_h,
      const struct video_viewport *vp, bool bgrx, float paper_white);

/* A screenshot's rows as B,G,R,X, of its own back buffer copy @rows in
 * *@format, @dims large: those rows, R,G,B,A swapped in place there (and
 * *@format with them), or *@converted, allocated for a format that no PNG
 * is made from and the caller's to free. *@pitch is theirs. NULL without
 * memory for it. */
const uint8_t *dxgi_screenshot_rows(uint8_t *rows, ptrdiff_t *pitch,
      DXGI_FORMAT *format, unsigned dims, float paper_white,
      uint8_t **converted);

void dxgi_copy(
      int         width,
      int         height,
      DXGI_FORMAT src_format,
      int         src_pitch,
      const void* src_data,
      DXGI_FORMAT dst_format,
      int         dst_pitch,
      void*       dst_data);

/* Whether @chain has a frame latency waitable object to ask for: an
 * IDXGISwapChain2, which Windows 7's and Wine's are not */
bool dxgi_swapchain_waitable(DXGISwapChain chain);

/* A frame's turn on the swap chain's latency object @turn, which each
 * present that leaves the queue gives one of: one before every present,
 * or the count grows until nothing is waited for. No more than @spare
 * turns stay owed - 0 waits for the last frame to be off the queue, a
 * fast-forward goes on ahead of it and owes the turn - and what is owed
 * is taken as soon as it is there, or the queue, and the latency, would
 * stay that much longer for good. */
void dxgi_latency_wait(HANDLE turn, int *owed, int spare);

/* The turn just taken was not presented on: the next frame's */
#define DXGI_LATENCY_UNUSED(owed) ((owed)--)
/* the most DXGI has a chain queue: past it are presents the window did
 * not take, which give no turn back */
#define DXGI_LATENCY_OWED_MAX 16

/* Whether the output @swap_chain is on can flip a fullscreen window
 * straight to the scanout. Where it cannot, DWM composes a borderless
 * one, and its presents wait for a vblank whatever their flags. */
bool dxgi_chain_flips_fullscreen(DXGISwapChain swap_chain);

#ifdef HAVE_DXGI_HDR
#ifdef __WINRT__
bool dxgi_check_display_hdr_support(DXGIFactory2 factory, HWND hwnd);

/* Self-contained probe: creates and releases its own factory, so the
 * caller's TU needs no COM headers. See dxgi_common.c for details. */
bool dxgi_display_hdr_active(HWND hwnd);
#else
bool dxgi_check_display_hdr_support(DXGIFactory1 factory, HWND hwnd);

#ifndef __cplusplus
/* Before there is a window: a VIDEO_HDR_DISPLAY_* state. HDR where any
 * display is in HDR mode, SDR where every one says it is not, UNKNOWN
 * where one cannot say. Touches no state of the driver's. */
unsigned dxgi_any_display_hdr(void);
#endif
#endif
void dxgi_swapchain_color_space(DXGISwapChain handle, DXGI_COLOR_SPACE_TYPE
*chain_color_space, DXGI_COLOR_SPACE_TYPE color_space);
/* Whether the output @handle presents to is in HDR, its peak in
 * *@peak_nits; reads and changes nothing else */
bool dxgi_swapchain_output_hdr(DXGISwapChain handle, float *peak_nits);
/* Whether @handle takes a colour space (IDXGISwapChain3) */
bool dxgi_swapchain_has_color_space(DXGISwapChain handle);
/* Publishes the main window's HDR outcome: @made, the colour space the
 * chain took for @wanted in HDR mode @asked; @hdr_on, Windows HDR on
 * for the window's display */
void dxgi_hdr_outcome_publish(bool hdr_on, DXGI_COLOR_SPACE_TYPE wanted,
      DXGI_COLOR_SPACE_TYPE made, unsigned asked);
void dxgi_set_hdr_metadata(
      DXGISwapChain                 handle,
      bool                          hdr_supported,
      enum dxgi_swapchain_bit_depth chain_bit_depth,
      DXGI_COLOR_SPACE_TYPE         chain_color_space,
      float                         max_output_nits,
      float                         min_output_nits,
      float                         max_cll,
      float                         max_fall,
      float                         display_peak
);

struct rpng_hdr_metadata;

/* Native (no tone-map) HDR read-back decode for HDR screenshots:
 * converts the raw swapchain pixels to three uint16_t per pixel
 * (R,G,B host order), PQ-coded and bottom-up, matching the
 * read_viewport_hdr contract and the vulkan driver's output:
 *   - R10G10B10A2_UNORM : channels widened 10->16 by bit replication
 *   - R16G16B16A16_FLOAT: halves decoded, scaled to nits, PQ-encoded
 *     (extended range clamps to [0,10000] nits)
 * MaxCLL / MaxFALL (nits, from the brightest channel per pixel) are
 * returned for the PNG cLLI chunk.  Returns false on formats it does
 * not handle. */
bool dxgi_hdr_readback_to_rgb16(
      DXGI_FORMAT  src_format,
      const void*  src_data,
      unsigned     src_pitch,
      unsigned     src_x,
      unsigned     src_y,
      unsigned     width,
      unsigned     height,
      uint16_t*    dst_rgb48,
      float*       out_max_cll,
      float*       out_max_fall);

/* The same rows of an HDR back buffer as RGB of 16 bits a channel from the
 * top, and what a PNG says of them */
void dxgi_screenshot_rows_hdr(uint16_t *rgb, const uint8_t *rows,
      size_t pitch, DXGI_FORMAT format, unsigned dims, float max_nits,
      float min_nits, struct rpng_hdr_metadata *meta);
/* Whether that takes @format. The caller's thread makes what the rows
 * need, so that a task does not make it beside another. */
bool dxgi_screenshot_is_hdr(DXGI_FORMAT format);

/* Fills PNG HDR metadata the same way the vulkan driver does: PQ
 * transfer, BT.2100 primaries for HDR10 sources or BT.709 for scRGB,
 * D65 white point, cLLI from the measured light levels and mDCV from
 * the configured output luminance range. */
void dxgi_hdr_meta_fill(
      struct rpng_hdr_metadata *meta,
      bool         is_scrgb,
      float        max_cll,
      float        max_fall,
      float        max_luminance,
      float        min_luminance);
#endif

/* Bytes a pixel of @format takes, for the formats a frame or a texture
 * update arrives in; 0 for any other */
unsigned dxgi_format_bytes(DXGI_FORMAT format);

/* @data as UpdateSubresource() can take it for a texture of @dst: as it
 * is, or converted into @buf, grown to need, where @src is another
 * format. @pitch may be 0 for packed rows and is the row pitch after.
 * NULL where it can't be. */
const void *dxgi_upload_rows(unsigned width, unsigned height,
      unsigned *pitch, DXGI_FORMAT src, const void *data,
      DXGI_FORMAT dst, void **buf, size_t *buf_size);

DXGI_FORMAT glslang_format_to_dxgi(glslang_format fmt);

RETRO_END_DECLS

#endif
