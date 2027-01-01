/* The D3D12 driver's screen windows, its shipping code against
 * stand-ins for DXGI, the device, the frame's command list and the
 * native windows: a window's swapchain goes on the frame queue, flipped
 * and torn, two buffers in the views' format; a window is recorded
 * into the frame's list - its buffer made a target and back, cleared,
 * the frame's texture readable around it - and presented only after,
 * at interval 0 without waiting; a full queue keeps the last image and
 * a failed present puts the screens back in the main window; a resize
 * or a format change waits for the queue before its buffers go; what
 * a window let go of goes behind the frame; its canvas takes a target
 * of its own heap; a view whose preset chain the main window ran is
 * not run again; the layout drawn is the slot it is published from;
 * and a window is titled with its screen's name and asks for no inset
 * over it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <boolean.h>
#include <libretro.h>
#include <gfx/video_defines.h>
#include "gfx/video_windows.h"

typedef unsigned int UINT;
typedef unsigned long ULONG;
typedef unsigned long long UINT64;
/* 32 bits, as Windows' own: its failures are negative */
typedef int32_t HRESULT;
typedef long LONG;
typedef int BOOL;
typedef void *HWND;
#define TRUE 1
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005U)
#define DXGI_ERROR_WAS_STILL_DRAWING ((HRESULT)0x887A000AU)
#define DXGI_ERROR_DEVICE_REMOVED ((HRESULT)0x887A0005U)
#define FAILED(hr) ((HRESULT)(hr) < 0)
#define SUCCEEDED(hr) ((HRESULT)(hr) >= 0)
#define DXGI_PRESENT_DO_NOT_WAIT 0x00000008U
#define DXGI_PRESENT_ALLOW_TEARING 0x00000200U
#define DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING 2048U
#define DXGI_USAGE_RENDER_TARGET_OUTPUT 0x20U
#define DXGI_MWA_NO_ALT_ENTER 2U
typedef enum
{
   DXGI_FORMAT_UNKNOWN,
   DXGI_FORMAT_R10G10B10A2_UNORM = 24,
   DXGI_FORMAT_R8G8B8A8_UNORM = 28
} DXGI_FORMAT;
enum { DXGI_SWAP_EFFECT_DISCARD = 0, DXGI_SWAP_EFFECT_FLIP_DISCARD = 4 };
enum { DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED = 0 };
enum { DXGI_MODE_SCALING_UNSPECIFIED = 0 };
enum { D3D12_DESCRIPTOR_HEAP_TYPE_RTV = 2 };
enum { D3D12_DESCRIPTOR_HEAP_FLAG_NONE = 0 };
enum { D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET = 1 };
enum
{
   D3D12_RESOURCE_STATE_PRESENT = 0,
   D3D12_RESOURCE_STATE_RENDER_TARGET = 4,
   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE = 0x80,
   D3D12_RESOURCE_STATE_COPY_SOURCE = 0x800
};
#define uuidof(x) ((const void*)0)
#define countof(a) (sizeof(a) / sizeof((a)[0]))
#define VIDEO_NOINLINE
#define GFX_MAX_SHADERS 64
#define D3D12_WINDOWS
#define HAVE_OVERLAY
#define D3D12_ST_FLAG_OVERLAYS_ENABLE (1 << 5)
#define D3D12_ST_FLAG_SPRITES_ENABLE  (1 << 7)
#define FALSE 0

typedef struct
{
   struct { UINT Numerator, Denominator; } RefreshRate;
   UINT Width, Height, ScanlineOrdering, Scaling;
   DXGI_FORMAT Format;
} DXGI_MODE_DESC;
typedef struct
{
   DXGI_MODE_DESC BufferDesc;
   struct { UINT Count, Quality; } SampleDesc;
   UINT BufferUsage, BufferCount;
   HWND OutputWindow;
   BOOL Windowed;
   UINT SwapEffect, Flags;
} DXGI_SWAP_CHAIN_DESC;
typedef struct { size_t ptr; } D3D12_CPU_DESCRIPTOR_HANDLE;
typedef struct
{
   float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth;
} D3D12_VIEWPORT;
typedef struct { LONG left, top, right, bottom; } D3D12_RECT;
typedef struct { UINT64 ptr; } D3D12_GPU_DESCRIPTOR_HANDLE;
typedef struct { UINT Type, NumDescriptors, Flags, NodeMask; }
   D3D12_DESCRIPTOR_HEAP_DESC;

/* Every COM object here: one kind of record, whose calls are the ones
 * the windows make */
typedef struct fake_obj fake_obj;
typedef fake_obj IUnknown;
typedef fake_obj ID3D12Resource;
struct fake_vtbl
{
   HRESULT (*GetBuffer)(fake_obj*, UINT, const void*, void**);
   void (*CreateRenderTargetView)(fake_obj*, fake_obj*, const void*,
         D3D12_CPU_DESCRIPTOR_HANDLE);
   void (*ClearRenderTargetView)(fake_obj*, D3D12_CPU_DESCRIPTOR_HANDLE,
         const float*, UINT, const void*);
   void (*OMSetRenderTargets)(fake_obj*, UINT,
         const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL, const void*);
   UINT64 (*GetCompletedValue)(fake_obj*);
   HRESULT (*Signal)(fake_obj*, fake_obj*, UINT64);
};
struct fake_obj
{
   const struct fake_vtbl *lpVtbl;
   int refs;
   DXGI_SWAP_CHAIN_DESC desc;
   /* A swapchain's buffer the next frame draws into */
   UINT index;
};
typedef fake_obj *DXGIFactory1;
typedef fake_obj *DXGISwapChain;
typedef fake_obj *D3D12Device;
typedef fake_obj *D3D12Resource;
typedef fake_obj *D3D12CommandQueue;
typedef fake_obj *D3D12GraphicsCommandList;
typedef fake_obj *D3D12DescriptorHeap;

typedef struct
{
   D3D12DescriptorHeap         handle;
   D3D12_DESCRIPTOR_HEAP_DESC  desc;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
   UINT                        stride;
   bool*                       map;
   int                         start;
} d3d12_descriptor_heap_t;

typedef struct
{
   struct { UINT Width, Height, Flags; DXGI_FORMAT Format; } desc;
   D3D12Resource handle;
   D3D12_CPU_DESCRIPTOR_HANDLE rt_view;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu_descriptor[1];
   d3d12_descriptor_heap_t *srv_heap;
} d3d12_texture_t;
typedef struct d3d12_filter_chain { int id; } d3d12_filter_chain_t;
struct d3d12_sw_src { int unused; };

typedef struct
{
   const video_windows_frame_t *windows;
   video_views_map_t views;
   video_views_layout_settings_t views_settings;
   bool windows_suppressed;
} video_frame_info_t;

static int live_objects;
static int warnings;
#define RARCH_WARN(...) (warnings++)

static ULONG Release(void *object)
{
   fake_obj *o = (fake_obj*)object;
   if (!o)
      return 0;
   if (--o->refs)
      return (ULONG)o->refs;
   live_objects--;
   free(o);
   return 0;
}

static const struct fake_vtbl vtbl;
static fake_obj *fake_new(void)
{
   fake_obj *o = (fake_obj*)calloc(1, sizeof(*o));
   o->lpVtbl   = &vtbl;
   o->refs     = 1;
   live_objects++;
   return o;
}

#include "windows_types.inc"

typedef struct
{
   unsigned flags;
   D3D12Device device;
   DXGIFactory1 factory;
   struct
   {
      D3D12CommandQueue handle;
      D3D12GraphicsCommandList cmd;
      fake_obj *fence;
      UINT64 fenceValue;
   } queue;
   struct
   {
      D3D12Resource renderTargets[2];
   } chain;
   struct
   {
      d3d12_descriptor_heap_t rtv_heap;
      d3d12_descriptor_heap_t srv_heap;
   } desc;
   struct
   {
      const video_views_map_t *map;
      video_views_chains_t chains;
      d3d12_texture_t canvas;
      d3d12_texture_t ui;
   } views;
   struct
   {
      struct d3d12_window  win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t held;
   } windows;
} d3d12_video_t;

/* What the stand-ins were asked, and what they answer */
static struct
{
   DXGI_SWAP_CHAIN_DESC made;
   void *made_on;
   DXGI_FORMAT format;
   HRESULT create_hr;
   HRESULT resize_hr;
   HRESULT present_hr;
   UINT present_interval;
   UINT present_flags;
   UINT resize_flags;
   DXGI_FORMAT resize_format;
   unsigned resizes;
   unsigned presents;
   unsigned associations;
   unsigned retired;
   unsigned textures_made;
   bool init_texture_ok;
   UINT64 retired_fence;
   /* Calls in the order made, one letter each: barrier into a target
    * (t) and out (p), the frame's texture readable (r) and back (b),
    * clear (k), render (v), buffers gone (x), resize (z),
    * present (s), swapchain (c) */
   char order[128];
   unsigned order_len;
} dx;

static void mark(char c)
{
   if (dx.order_len + 1 < sizeof(dx.order))
      dx.order[dx.order_len++] = c;
}
static void order_reset(void)
{
   memset(dx.order, 0, sizeof(dx.order));
   dx.order_len = 0;
}

static HRESULT fake_get_buffer(fake_obj *o, UINT index, const void *iid,
      void **out)
{
   *out = fake_new();
   return S_OK;
}
static void fake_rtv(fake_obj *o, fake_obj *res, const void *desc,
      D3D12_CPU_DESCRIPTOR_HANDLE h) { }
static void fake_clear(fake_obj *o, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
      const float *colour, UINT n, const void *rects)
{
   if (colour[3] == 1.0f && !colour[0] && !colour[1] && !colour[2])
      mark('k');
}
static size_t overlay_target;
static void fake_om(fake_obj *o, UINT n,
      const D3D12_CPU_DESCRIPTOR_HANDLE *rtvs, BOOL single, const void *dsv)
{
   overlay_target = n ? rtvs[0].ptr : 0;
}
/* The GPU's progress: by default done with every list executed */
static UINT64 gpu_behind;
static d3d12_video_t d3d12;
static UINT64 fake_completed(fake_obj *o)
{
   return d3d12.queue.fenceValue - gpu_behind;
}
static HRESULT fake_signal(fake_obj *o, fake_obj *fence, UINT64 value)
{
   mark('g');
   return S_OK;
}
static const struct fake_vtbl vtbl = {
   fake_get_buffer, fake_rtv, fake_clear, fake_om, fake_completed,
   fake_signal
};

static fake_obj *frame_texture;

static void transition(fake_obj *res, unsigned before, unsigned after)
{
   unsigned w;
   if (res == frame_texture)
   {
      if (     before == D3D12_RESOURCE_STATE_COPY_SOURCE
            && after  == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
         mark('r');
      else if (before == D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
            && after  == D3D12_RESOURCE_STATE_COPY_SOURCE)
         mark('b');
      else
         mark('?');
      return;
   }
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
   {
      struct d3d12_window *win = &d3d12.windows.win[w];
      if (!win->swap_chain || res != win->buffers[win->swap_chain->index])
         continue;
      if (     before == D3D12_RESOURCE_STATE_PRESENT
            && after  == D3D12_RESOURCE_STATE_RENDER_TARGET)
         mark('t');
      else if (before == D3D12_RESOURCE_STATE_RENDER_TARGET
            && after  == D3D12_RESOURCE_STATE_PRESENT)
         mark('p');
      else
         mark('?');
      return;
   }
   mark('?');
}
#define D3D12_RESOURCE_TRANSITION(cmd, res, before, after) \
   ((void)(cmd), transition(res, before, after))

static HRESULT DXGICreateSwapChain(DXGIFactory1 factory, void *queue,
      DXGI_SWAP_CHAIN_DESC *desc, DXGISwapChain *out)
{
   dx.made    = *desc;
   dx.made_on = queue;
   mark('c');
   if (FAILED(dx.create_hr))
      return dx.create_hr;
   *out         = fake_new();
   (*out)->desc = *desc;
   return S_OK;
}
static HRESULT fake_present(DXGISwapChain chain, UINT interval, UINT flags)
{
   dx.presents++;
   dx.present_interval = interval;
   dx.present_flags    = flags;
   mark('s');
   if (SUCCEEDED(dx.present_hr))
      chain->index = (chain->index + 1) % D3D12_WINDOW_BUFFERS;
   return dx.present_hr;
}
static HRESULT fake_resize(DXGISwapChain chain, UINT count, UINT w, UINT h,
      DXGI_FORMAT format, UINT flags)
{
   dx.resizes++;
   dx.resize_flags  = flags;
   dx.resize_format = format;
   mark('z');
   if (FAILED(dx.resize_hr))
      return dx.resize_hr;
   chain->desc.BufferDesc.Width  = w;
   chain->desc.BufferDesc.Height = h;
   chain->index                  = 0;
   return S_OK;
}
#define DXGIPresent(c, i, f) fake_present(c, i, f)
#define DXGIResizeBuffers(c, n, w, h, fmt, f) fake_resize(c, n, w, h, fmt, f)
#define DXGIGetCurrentBackBufferIndex(c) ((c)->index)
#define DXGIMakeWindowAssociation(f, h, flags) (dx.associations++)

static DXGI_FORMAT d3d12_views_format(const d3d12_video_t *d)
{
   return dx.format;
}
static void d3d12_init_descriptor_heap(D3D12Device device,
      d3d12_descriptor_heap_t *out)
{
   out->handle  = fake_new();
   out->cpu.ptr = (size_t)out->handle;
   out->stride  = 32;
   out->map     = (bool*)calloc(out->desc.NumDescriptors, sizeof(bool));
}
static void d3d12_init_texture(D3D12Device device, d3d12_texture_t *t)
{
   dx.textures_made++;
   if (dx.init_texture_ok)
      t->handle = fake_new();
}
static void d3d12_release_texture(d3d12_video_t *d, d3d12_texture_t *t)
{
   Release(t->handle);
   t->handle = NULL;
}
static void d3d12_retire(d3d12_video_t *d, d3d12_texture_t *t,
      IUnknown *object, UINT64 fence)
{
   dx.retired++;
   dx.retired_fence = fence;
   Release(object);
}
/* The windows' own releases, for the order */
static ULONG release_buffer(void *object)
{
   if (object)
      mark('x');
   return Release(object);
}

/* Each buffer let go of, then the resize: no drain before it */
static bool undrained_resize(const char *order)
{
   if (*order != 'x')
      return false;
   while (*order == 'x')
      order++;
   return *order == 'z';
}

/* The frontend's and the native layer's side */
static struct
{
   video_views_layout_t slot[RETRO_VIDEO_VIEWS_MAX];
   const video_views_layout_t *published[RETRO_VIDEO_VIEWS_MAX];
   unsigned publishes[RETRO_VIDEO_VIEWS_MAX];
   unsigned attached;
   unsigned closed;
   unsigned close_restore;
   unsigned close_edit[RETRO_VIDEO_VIEWS_MAX];
   unsigned created, shown, kept, destroyed, swept;
   video_window_request_t request;
   video_window_event_t events[4];
   unsigned event_count;
   bool create_ok;
   d3d12_filter_chain_t *pick[RETRO_VIDEO_VIEWS_MAX];
   d3d12_filter_chain_t *rendered[RETRO_VIDEO_VIEWS_MAX];
   D3D12_CPU_DESCRIPTOR_HANDLE rendered_rtv;
   const video_views_layout_t *rendered_layout;
   unsigned renders;
   unsigned generation;
   bool offscreen;
} fe;

video_views_layout_t *video_driver_lend_window_layout(unsigned w)
{
   return &fe.slot[w];
}
void video_driver_publish_window_layout(unsigned w, unsigned generation,
      unsigned display, const video_views_layout_t *layout,
      const video_views_map_t *core, unsigned core_dims, unsigned dims)
{
   fe.published[w] = layout;
   fe.publishes[w]++;
}
void video_driver_window_layout_screens(const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings, unsigned screens,
      unsigned dims, video_views_layout_t *out)
{
   memset(out, 0, sizeof(*out));
   out->canvas_dims = dims;
   out->offscreen   = fe.offscreen;
}
void video_driver_attach_windows(unsigned screens, unsigned retry)
{
   fe.attached |= screens;
}
video_views_layout_t *video_driver_window_layout_lent(
      const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings, unsigned w,
      unsigned screens, unsigned dims)
{
   video_views_layout_t *out = video_driver_lend_window_layout(w);
   video_driver_window_layout_screens(f, settings, screens, dims, out);
   return out;
}
video_views_layout_t *video_driver_window_layout_blank(unsigned w,
      unsigned dims)
{
   video_views_layout_t *out = video_driver_lend_window_layout(w);
   memset(out, 0, sizeof(*out));
   out->canvas_dims = dims;
   return out;
}
static void fe_post_close(unsigned restore, const unsigned *edit,
      unsigned screens)
{
   unsigned i;
   if (restore != fe.close_restore)
      return;
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if ((screens & (1u << i)) && edit[i] == fe.close_edit[i])
         fe.closed |= 1u << i;
}
void video_driver_close_windows(const video_windows_frame_t *f,
      unsigned screens)
{
   unsigned i;
   unsigned edit[RETRO_VIDEO_VIEWS_MAX];
   for (i = 0; i < RETRO_VIDEO_VIEWS_MAX; i++)
      edit[i] = f->settings[i].edit;
   fe_post_close(f->restore, edit, screens);
}
void video_driver_close_held_windows(const video_windows_held_t *held,
      unsigned screens)
{
   fe_post_close(held->restore, held->closed_screen_edit, screens);
}
unsigned video_driver_window_generation(void)
{
   return ++fe.generation;
}
void video_driver_publish_window_bounds(unsigned w, unsigned s,
      unsigned e, unsigned p, unsigned d, bool m) { }
void video_driver_publish_window_focus(unsigned w, unsigned g, bool f) { }

static bool win32_video_window_create(void *owner,
      const video_window_request_t *request, video_window_native_t *window)
{
   fe.created++;
   fe.request = *request;
   if (!fe.create_ok)
      return false;
   window->state      = &fe;
   window->surface    = (void*)(uintptr_t)0x1234;
   window->generation = request->generation;
   window->dims       = VIDEO_SCALE_PACK(320, 240);
   window->configured = true;
   return true;
}
static void win32_video_window_show(video_window_native_t *window)
{
   fe.shown++;
   window->presentable = true;
}
static void win32_video_window_keep(void *owner,
      video_window_native_t *window)
{
   fe.kept++;
}
static void win32_video_window_destroy(void *owner,
      video_window_native_t *window)
{
   fe.destroyed++;
}
static unsigned win32_video_window_poll(void *owner,
      video_window_event_t *events, unsigned capacity)
{
   unsigned n = fe.event_count;
   if (n > capacity)
      n = capacity;
   if (n)
   {
      memcpy(events, fe.events, n * sizeof(*events));
      fe.event_count = 0;
   }
   return n;
}
static void win32_video_window_update(void *owner,
      video_window_native_t *window, const video_window_request_t *r) { }
static bool win32_video_window_take(void *owner, unsigned screen,
      video_window_native_t *window, unsigned *display, int format)
{
   return false;
}
static void win32_video_windows_free(void *owner,
      void (*destroy)(void *owner, video_window_native_t *window))
{
   fe.swept++;
}

static bool d3d12_views_make(d3d12_video_t *d3d12, d3d12_texture_t *t,
      unsigned dims);

/* The overlay, after the views, over the window's whole size */
static unsigned overlays_drawn;
static D3D12_VIEWPORT overlay_vp;
static D3D12_RECT overlay_scissor;
static void d3d12_sprites_begin(d3d12_video_t *d)
{
   d->flags |= D3D12_ST_FLAG_SPRITES_ENABLE;
}
static void d3d12_render_overlay(d3d12_video_t *d, const D3D12_VIEWPORT *vp,
      const D3D12_RECT *scissor)
{
   overlays_drawn++;
   overlay_vp      = *vp;
   overlay_scissor = *scissor;
   mark('o');
}

/* The compositor, as video_views_draw.h binds it */
static bool d3d12_vv_target_ensure(d3d12_video_t *d,
      video_views_target_t *t, d3d12_texture_t *target, unsigned dims)
{
   if (t->dims == dims)
      return t->made;
   t->dims = dims;
   t->made = d3d12_views_make(d, target, dims);
   return t->made;
}
static void d3d12_vv_target_drop(d3d12_video_t *d,
      video_views_target_t *t, d3d12_texture_t *target)
{
   if (t->made)
      d3d12_release_texture(d, target);
   t->dims = 0;
   t->made = false;
}
static bool d3d12_vv_pick_chains(d3d12_video_t *d,
      video_views_chains_t *set, const video_views_map_t *map,
      const video_views_layout_t *layout, bool stock, bool all_areas,
      unsigned dims, d3d12_filter_chain_t **chains,
      video_views_rect_t *rects, video_views_picks_t *picks)
{
   unsigned i;
   memcpy(chains, fe.pick, sizeof(fe.pick));
   picks->stocked = 0;
   picks->nearest = 0;
   for (i = 0; stock && i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (chains[i])
         picks->stocked |= 1u << i;
   return true;
}
static void d3d12_views_render(d3d12_video_t *d,
      const video_frame_info_t *video_info,
      const video_views_layout_t *layout, unsigned dims,
      const d3d12_texture_t *canvas, d3d12_filter_chain_t **chains,
      const video_views_picks_t *picks,
      const video_views_rect_t *rects, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
      bool blend, const struct d3d12_views_src *src)
{
   fe.renders++;
   fe.rendered_rtv    = rtv;
   fe.rendered_layout = layout;
   memcpy(fe.rendered, chains, sizeof(fe.rendered));
   mark('v');
}

/* The core's names, and the screen a title names as video_windows.c
 * picks it */
int video_driver_get_screen_names(video_views_names_t *out)
{
   memset(out, 0, sizeof(*out));
   strcpy(out->name[0], "Top");
   strcpy(out->name[1], "Bottom");
   return 1;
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

#define Release(o) release_buffer(o)
#include "windows.inc"
#undef Release

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
   fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static video_windows_frame_t frame;
static video_frame_info_t info;

static void reset(void)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (d3d12.windows.held.live & (1u << w))
         d3d12_window_retire(&d3d12, w, false);
   Release(d3d12.device);
   Release(d3d12.queue.handle);
   Release(d3d12.queue.cmd);
   Release(d3d12.queue.fence);
   Release(frame_texture);
   Release(d3d12.desc.rtv_heap.handle);
   free(d3d12.desc.rtv_heap.map);
   memset(&d3d12, 0, sizeof(d3d12));
   gpu_behind                   = 0;
   memset(&dx, 0, sizeof(dx));
   memset(&fe, 0, sizeof(fe));
   memset(&frame, 0, sizeof(frame));
   warnings                     = 0;
   dx.format                    = DXGI_FORMAT_R8G8B8A8_UNORM;
   dx.init_texture_ok           = true;
   d3d12.device                 = fake_new();
   d3d12.queue.handle           = fake_new();
   d3d12.queue.cmd              = fake_new();
   d3d12.queue.fence            = fake_new();
   d3d12.queue.fenceValue       = 41;
   d3d12.desc.rtv_heap.desc.NumDescriptors = 1;
   d3d12_init_descriptor_heap(d3d12.device, &d3d12.desc.rtv_heap);
   frame_texture                = fake_new();
   fe.create_ok                 = true;
   frame.window_screens[1]      = 1u << 1;
   frame.window_places[1]       = frame.window_screens[1];
   info.windows                 = &frame;
}

/* A frame: window 1 wanted, recorded, the list "executed", presented */
static void run_frame(bool views, d3d12_filter_chain_t *const *main_chains,
      bool direct, bool src_copy)
{
   struct d3d12_views_src src;
   memset(&src, 0, sizeof(src));
   src.direct = direct ? ~0u : 0;
   src.stock  = direct;
   src.res    = frame_texture;
   d3d12_windows_record(&d3d12, &info, views, src_copy, main_chains, &src);
   /* Executed, signalled behind */
   d3d12.queue.fenceValue++;
   mark('|');
   if (d3d12.windows.held.live)
      d3d12_windows_present(&d3d12, &info);
}

int main(void)
{
   static d3d12_filter_chain_t a = { 1 }, b = { 2 };
   d3d12_filter_chain_t *main_chains[RETRO_VIDEO_VIEWS_MAX];
   struct d3d12_window *win = &d3d12.windows.win[1];
   int base;

   memset(main_chains, 0, sizeof(main_chains));
   reset();
   base = live_objects;

   /* None left up to take: nothing live */
   d3d12_windows_take(&d3d12);
   CHECK(!d3d12.windows.held.live && !fe.publishes[1]);

   /* On the frame queue: flipped, torn, two buffers in the views'
    * format, the window's own heap for targets, canvas and HDR source */
   run_frame(true, main_chains, true, false);
   CHECK(d3d12.windows.held.live == (1u << 1) && fe.shown == 1);
   CHECK(dx.made_on == d3d12.queue.handle);
   CHECK(dx.made.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
   CHECK(dx.made.BufferCount == D3D12_WINDOW_BUFFERS);
   CHECK(dx.made.Flags == DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
   CHECK(dx.made.BufferDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM);
   CHECK(dx.made.BufferDesc.Width == 320 && dx.made.Windowed == TRUE);
   CHECK(dx.made.OutputWindow == (HWND)(uintptr_t)0x1234);
   CHECK(dx.associations == 1);
   CHECK(win->rtv_heap.desc.NumDescriptors == D3D12_WINDOW_BUFFERS + 2);
   /* A target and back around its draw, cleared first; shown only once
    * the list has executed, at interval 0 without waiting */
   CHECK(!strcmp(dx.order, "ctkvp|sg"));
   CHECK(dx.present_interval == 0);
   CHECK(dx.present_flags
         == (DXGI_PRESENT_DO_NOT_WAIT | DXGI_PRESENT_ALLOW_TEARING));
   CHECK(fe.rendered_rtv.ptr == win->rtv_heap.cpu.ptr);
   /* The layout drawn is the lent slot, published as it is */
   CHECK(fe.rendered_layout == &fe.slot[1]);
   CHECK(fe.published[1] == &fe.slot[1]);
   CHECK(!fe.attached && !warnings);

   /* The next frame draws into the other buffer */
   order_reset();
   run_frame(true, main_chains, true, false);
   CHECK(fe.rendered_rtv.ptr == win->rtv_heap.cpu.ptr + win->rtv_heap.stride);
   CHECK(!strcmp(dx.order, "tkvp|sg"));

   /* The core's texture, a copy source between frames, readable for the
    * windows and put back */
   order_reset();
   run_frame(true, main_chains, true, true);
   CHECK(!strcmp(dx.order, "rtkvpb|sg"));
   /* The fence a resize tests is signalled behind the Present */
   CHECK(win->fence == d3d12.queue.fenceValue);

   /* A resize while the frame that last drew into it is still on the
    * GPU: nothing waits, nothing is drawn, its last image stays */
   win->native.dims = VIDEO_SCALE_PACK(640, 480);
   gpu_behind       = 1;
   order_reset();
   run_frame(true, main_chains, true, false);
   CHECK(!strcmp(dx.order, "|") && !dx.resizes);
   CHECK(!fe.attached && !warnings && d3d12.windows.held.live);
   /* That frame done: the buffers gone, then resized with the flags
    * they were made with; the queue is never drained here, there being
    * no stand-in for it */
   gpu_behind       = 0;
   order_reset();
   run_frame(true, main_chains, true, false);
   CHECK(undrained_resize(dx.order) && dx.resizes == 1);
   CHECK(dx.resize_flags == DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
   CHECK(win->swap_chain->desc.BufferDesc.Width == 640);
   CHECK(win->buffers[0] && win->buffers[1] && dx.presents == 4);

   /* The main swapchain went 10-bit: the views' pipes with it, and the
    * window's buffers */
   dx.format = DXGI_FORMAT_R10G10B10A2_UNORM;
   order_reset();
   run_frame(true, main_chains, true, false);
   CHECK(undrained_resize(dx.order) && dx.resizes == 2);
   CHECK(dx.resize_format == DXGI_FORMAT_R10G10B10A2_UNORM);
   CHECK(win->format == DXGI_FORMAT_R10G10B10A2_UNORM);

   /* Anaglyph: the canvas takes the target after the buffers', in the
    * window's heap, not the main canvas's */
   fe.offscreen = true;
   run_frame(true, main_chains, true, false);
   CHECK(win->canvas.handle);
   CHECK(win->canvas.rt_view.ptr
         == win->rtv_heap.cpu.ptr + D3D12_WINDOW_BUFFERS * win->rtv_heap.stride);
   fe.offscreen = false;

   /* A full queue is no failure: the window keeps its last image */
   dx.present_hr = DXGI_ERROR_WAS_STILL_DRAWING;
   run_frame(true, main_chains, true, false);
   CHECK(d3d12.windows.held.live == (1u << 1) && !fe.attached && !warnings);

   /* Let go behind the list that drew into it, not at once */
   dx.present_hr = DXGI_ERROR_DEVICE_REMOVED;
   dx.retired    = 0;
   run_frame(true, main_chains, true, false);
   CHECK(fe.attached == (1u << 1) && !d3d12.windows.held.live);
   CHECK(d3d12.windows.held.failed == (1u << 1) && warnings);
   CHECK(dx.retired == D3D12_WINDOW_BUFFERS + 1);
   CHECK(dx.retired_fence == d3d12.queue.fenceValue + 1);
   CHECK(fe.published[1] == NULL && live_objects == base);

   /* No swapchain on it: the window goes, its screens stay put */
   reset();
   dx.create_hr = E_FAIL;
   run_frame(true, main_chains, true, false);
   CHECK(!d3d12.windows.held.live && fe.attached == (1u << 1));
   CHECK(!fe.shown && fe.destroyed == 1 && live_objects == base);

   /* Swapped, screen 1's window shows screen 0: its title, a failure
    * and a close are still screen 1's */
   reset();
   frame.window_screens[1] = 1u << 0;
   dx.create_hr            = E_FAIL;
   run_frame(true, main_chains, true, false);
   CHECK(!strcmp(fe.request.name, "Bottom"));
   CHECK(fe.attached == (1u << 1));
   d3d12_window_attach(&d3d12, &frame, 1, true);
   CHECK(fe.closed == (1u << 1));

   /* A resize that fails puts the screens back */
   reset();
   run_frame(true, main_chains, true, false);
   win->native.dims = VIDEO_SCALE_PACK(800, 600);
   dx.resize_hr     = E_FAIL;
   run_frame(true, main_chains, true, false);
   CHECK(fe.attached == (1u << 1) && !d3d12.windows.held.live);
   CHECK(live_objects == base);

   /* A view whose preset chain the main window ran is not run again;
    * another view's is, and the stock draw is never left out */
   reset();
   main_chains[0] = &a;
   fe.pick[0]     = &a;
   fe.pick[1]     = &b;
   run_frame(true, main_chains, false, false);
   CHECK(fe.rendered[0] == NULL && fe.rendered[1] == &b);
   run_frame(true, main_chains, true, false);
   CHECK(fe.rendered[0] == &a && fe.rendered[1] == &b);
   main_chains[0] = NULL;

   /* Titled with its screen's name; an inset over that screen goes with
    * the window, but neither names it nor is asked for */
   reset();
   frame.window_screens[1] = (1u << 0) | (1u << 1);
   frame.window_places[1]  = frame.window_screens[1];
   frame.core.over         = 1u << 0;
   run_frame(true, main_chains, true, false);
   CHECK(!strcmp(fe.request.name, "Bottom"));
   CHECK(fe.request.screens == (1u << 1));

   /* Without views in the main window it is made but not drawn */
   reset();
   run_frame(false, main_chains, true, true);
   CHECK(d3d12.windows.held.live == (1u << 1));
   CHECK(!fe.renders && !dx.presents && !strcmp(dx.order, "c|"));

   /* A kept window keeps its last image */
   frame.window_keep = 1u << 1;
   run_frame(true, main_chains, true, false);
   CHECK(!fe.renders && !dx.presents);
   frame.window_keep = 0;

   /* At teardown, behind the drain: kept as last drawn */
   run_frame(true, main_chains, true, false);
   CHECK(fe.renders == 1);
   d3d12_windows_free(&d3d12);
   CHECK(fe.kept == 1 && !fe.destroyed && fe.swept == 1);
   CHECK(!d3d12.windows.held.live && live_objects == base);

   /* The overlay routed to it: across the whole window on its buffer,
    * after its screens and before it goes back to present, the sprites
    * put back after */
   reset();
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   d3d12.flags   |= D3D12_ST_FLAG_OVERLAYS_ENABLE;
   overlays_drawn = 0;
   run_frame(true, main_chains, true, false);
   CHECK(!strcmp(dx.order, "ctkvop|sg"));
   CHECK(overlays_drawn == 1 && overlay_vp.Width == 320.0f
         && overlay_vp.Height == 240.0f && overlay_scissor.right == 320
         && overlay_scissor.bottom == 240);
   CHECK(overlay_target == d3d12.windows.win[1].rtv_heap.cpu.ptr);
   CHECK(!(d3d12.flags & D3D12_ST_FLAG_SPRITES_ENABLE));
   /* Routed elsewhere, or with the overlay off: not here */
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 2;
   run_frame(true, main_chains, true, false);
   CHECK(overlays_drawn == 1);
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   d3d12.flags &= ~D3D12_ST_FLAG_OVERLAYS_ENABLE;
   run_frame(true, main_chains, true, false);
   CHECK(overlays_drawn == 1);
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 0;

   /* User close during f == NULL mapping-transition redraw */
   reset();
   frame.restore           = 5;
   frame.settings[1].edit  = 3;
   fe.close_restore        = 5;
   fe.close_edit[1]        = 3;
   run_frame(true, main_chains, true, false);
   CHECK(d3d12.windows.held.live == (1u << 1) && fe.created == 1);
   /* Stale native window generation during f == NULL is ignored */
   info.windows            = NULL;
   fe.events[0].screen     = 1;
   fe.events[0].generation = d3d12.windows.win[1].native.generation + 1;
   fe.events[0].kind       = VIDEO_WINDOW_EVENT_CLOSE;
   fe.events[0].user       = true;
   fe.event_count          = 1;
   dx.presents             = 0;
   fe.renders              = 0;
   run_frame(true, main_chains, true, false);
   CHECK(!d3d12.windows.held.live && !fe.closed && !dx.presents && !fe.renders);
   info.windows            = &frame;
   run_frame(true, main_chains, true, false);
   CHECK(d3d12.windows.held.live == (1u << 1) && fe.created == 2);
   /* Generation-valid user close during f == NULL latches and blocks reopen */
   info.windows            = NULL;
   info.windows_suppressed = true;
   fe.events[0].screen     = 1;
   fe.events[0].generation = d3d12.windows.win[1].native.generation;
   fe.events[0].kind       = VIDEO_WINDOW_EVENT_CLOSE;
   fe.events[0].user       = true;
   fe.event_count          = 1;
   dx.presents             = 0;
   fe.renders              = 0;
   run_frame(true, main_chains, true, false);
   CHECK(!d3d12.windows.held.live && !dx.presents && !fe.renders);
   CHECK(fe.closed == (1u << 1));
   /* Consecutive suppressed f == NULL pass preserves latched close */
   run_frame(true, main_chains, true, false);
   info.windows_suppressed = false;
   info.windows            = &frame;
   dx.presents             = 0;
   run_frame(true, main_chains, true, false);
   CHECK(!d3d12.windows.held.live && fe.created == 2 && !dx.presents);
   /* Applicable screen edit reopens */
   fe.closed               = 0;
   fe.close_edit[1]        = 4;
   frame.settings[1].edit  = 4;
   run_frame(true, main_chains, true, false);
   CHECK(d3d12.windows.held.live == (1u << 1) && fe.created == 3);
   /* Single f == NULL close followed by edit while temporarily absent */
   info.windows            = NULL;
   info.windows_suppressed = true;
   fe.events[0].screen     = 1;
   fe.events[0].generation = d3d12.windows.win[1].native.generation;
   fe.events[0].kind       = VIDEO_WINDOW_EVENT_CLOSE;
   fe.events[0].user       = true;
   fe.event_count          = 1;
   run_frame(true, main_chains, true, false);
   CHECK(!d3d12.windows.held.live && fe.closed == (1u << 1));
   info.windows_suppressed = false;
   fe.closed               = 0;
   fe.close_edit[1]        = 5;
   frame.settings[1].edit  = 5;
   frame.window_places[1]  = 0;
   frame.window_screens[1] = 0;
   frame.window_ui[1]      = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   info.windows            = &frame;
   run_frame(true, main_chains, true, false);
   CHECK(d3d12.windows.held.live == (1u << 1) && fe.created == 4);
   frame.window_ui[1]      = 0;
   frame.window_places[1]  = 1u << 1;
   frame.window_screens[1] = 1u << 1;
   run_frame(true, main_chains, true, false);
   CHECK(d3d12.windows.held.live == (1u << 1));

   reset();
   Release(d3d12.device);
   Release(d3d12.queue.handle);
   Release(d3d12.queue.cmd);
   Release(d3d12.queue.fence);
   Release(frame_texture);
   Release(d3d12.desc.rtv_heap.handle);
   free(d3d12.desc.rtv_heap.map);
   CHECK(live_objects == 0);
   if (failures)
   {
      fprintf(stderr, "windows_d3d12: %d failed\n", failures);
      return 1;
   }
   printf("windows_d3d12: ok\n");
   return 0;
}
