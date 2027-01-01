/* The D3D11 driver's screen windows, its shipping code against
 * stand-ins for DXGI, the device and the native windows: a window's
 * swapchain is flipped and torn as the main one where it can be and is
 * presented at interval 0 without waiting, a full queue keeps its last
 * image while a failed present puts the screens back in the main
 * window, a resize unbinds and remakes its target, a window whose
 * swapchain can't be made goes again, a view whose preset chain the
 * main window ran is not run again, nor an image screen's chain, and
 * the layout drawn is the slot it is published from; a window is titled
 * with its screen's name and asks for no inset over it. */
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
   DXGI_FORMAT_R8G8B8A8_UNORM = 28
} DXGI_FORMAT;
enum { DXGI_SWAP_EFFECT_DISCARD = 0, DXGI_SWAP_EFFECT_FLIP_DISCARD = 4 };
enum { DXGI_MODE_SCANLINE_ORDER_UNSPECIFIED = 0 };
enum { DXGI_MODE_SCALING_UNSPECIFIED = 0 };
#define uuidof(x) ((const void*)0)
#define VIDEO_NOINLINE
#define HAVE_OVERLAY
#define D3D11_ST_FLAG_SPRITES_ENABLE      (1 << 12)
#define D3D11_ST_FLAG_OVERLAYS_ENABLE     (1 << 13)
#define D3D11_ST_FLAG_HAS_FLIP_MODEL      (1 << 7)
#define D3D11_ST_FLAG_HAS_ALLOW_TEARING   (1 << 8)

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

/* Every COM object here: one kind of record, whose calls are the ones
 * the windows make */
typedef struct fake_obj fake_obj;
struct fake_vtbl
{
   HRESULT (*QueryInterface)(fake_obj*, const void*, void**);
   HRESULT (*GetAdapter)(fake_obj*, fake_obj**);
   HRESULT (*GetParent)(fake_obj*, const void*, void**);
   HRESULT (*MakeWindowAssociation)(fake_obj*, HWND, UINT);
   HRESULT (*CreateRenderTargetView)(fake_obj*, fake_obj*, const void*,
         fake_obj**);
   HRESULT (*GetBuffer)(fake_obj*, UINT, const void*, void**);
   void (*OMSetRenderTargets)(fake_obj*, UINT, fake_obj *const*, void*);
   void (*ClearRenderTargetView)(fake_obj*, fake_obj*, const float*);
};
struct fake_obj
{
   const struct fake_vtbl *lpVtbl;
   int refs;
   /* A swapchain's buffer size and what it was made with */
   DXGI_SWAP_CHAIN_DESC desc;
};
typedef fake_obj IDXGIDevice;
typedef fake_obj IDXGIAdapter;
typedef fake_obj *DXGIFactory1;
typedef fake_obj *DXGISwapChain;
typedef fake_obj *D3D11Device;
typedef fake_obj *D3D11DeviceContext;
typedef fake_obj *D3D11RenderTargetView;
typedef fake_obj *D3D11ShaderResourceView;
typedef fake_obj *D3D11Texture2D;
typedef fake_obj *D3D11Resource;

static int live_objects;
static int warnings;
#define RARCH_WARN(...) (warnings++)

/* A frame through d3d11_windows_draw: window 1 wanted; @main_imaged,
 * the image screens the main window ran */
static unsigned main_imaged;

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

/* What the stand-ins were asked, and what they answer */
static struct
{
   DXGI_SWAP_CHAIN_DESC made;
   HRESULT create_hr;
   HRESULT resize_hr;
   HRESULT present_hr;
   UINT present_interval;
   UINT present_flags;
   UINT resize_flags;
   unsigned resizes;
   unsigned presents;
   unsigned unbinds;
   unsigned associations;
   UINT association_flags;
   /* Calls in the order made, one letter each */
   char order[64];
   unsigned order_len;
} dx;

static void mark(char c)
{
   if (dx.order_len + 1 < sizeof(dx.order))
      dx.order[dx.order_len++] = c;
}

static HRESULT fake_query(fake_obj *o, const void *iid, void **out)
{
   *out = fake_new();
   return S_OK;
}
static HRESULT fake_adapter(fake_obj *o, fake_obj **out)
{
   *out = fake_new();
   return S_OK;
}
static HRESULT fake_parent(fake_obj *o, const void *iid, void **out)
{
   *out = fake_new();
   return S_OK;
}
static HRESULT fake_associate(fake_obj *o, HWND hwnd, UINT flags)
{
   dx.associations++;
   dx.association_flags = flags;
   return S_OK;
}
static HRESULT fake_rtv(fake_obj *o, fake_obj *res, const void *desc,
      fake_obj **out)
{
   *out = fake_new();
   return S_OK;
}
static HRESULT fake_get_buffer(fake_obj *o, UINT index, const void *iid,
      void **out)
{
   *out = fake_new();
   return S_OK;
}
static void fake_om(fake_obj *o, UINT count, fake_obj *const *rtvs,
      void *dsv)
{
   if (!count || !rtvs || !rtvs[0])
   {
      dx.unbinds++;
      mark('u');
   }
}
static void fake_clear(fake_obj *o, fake_obj *rtv, const float *colour)
{
   if (rtv && colour[3] == 1.0f && !colour[0] && !colour[1] && !colour[2])
      mark('k');
}
static const struct fake_vtbl vtbl = {
   fake_query, fake_adapter, fake_parent, fake_associate, fake_rtv,
   fake_get_buffer, fake_om, fake_clear
};

static HRESULT DXGICreateSwapChain(DXGIFactory1 factory, void *device,
      DXGI_SWAP_CHAIN_DESC *desc, DXGISwapChain *out)
{
   dx.made = *desc;
   mark('s');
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
   return dx.present_hr;
}
static HRESULT fake_resize(DXGISwapChain chain, UINT count, UINT w, UINT h,
      DXGI_FORMAT format, UINT flags)
{
   dx.resizes++;
   dx.resize_flags = flags;
   mark('r');
   if (FAILED(dx.resize_hr))
      return dx.resize_hr;
   chain->desc.BufferDesc.Width  = w;
   chain->desc.BufferDesc.Height = h;
   return S_OK;
}
#define DXGIPresent(c, i, f) fake_present(c, i, f)
#define DXGIResizeBuffers(c, n, w, h, fmt, f) fake_resize(c, n, w, h, fmt, f)

typedef struct
{
   D3D11RenderTargetView rt_view;
   D3D11ShaderResourceView view;
} d3d11_texture_t;
typedef struct
{
   float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth;
} D3D11_VIEWPORT;
typedef struct d3d11_chain { int id; } d3d11_chain_t;

typedef struct
{
   const video_windows_frame_t *windows;
   video_views_map_t views;
   video_views_layout_settings_t views_settings;
   bool windows_suppressed;
} video_frame_info_t;

#include "windows_types.inc"

typedef struct
{
   unsigned flags;
   D3D11Device device;
   D3D11DeviceContext context;
   struct
   {
      video_views_chains_t chains;
      unsigned compose_used;
      unsigned compose_used_cur;
   } views;
   struct
   {
      struct d3d11_window win[RETRO_VIDEO_VIEWS_MAX];
      video_windows_held_t held;
   } windows;
} d3d11_video_t;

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
   /* What the pick gives each view, and what the render was handed */
   d3d11_chain_t *pick[RETRO_VIDEO_VIEWS_MAX];
   d3d11_chain_t *rendered[RETRO_VIDEO_VIEWS_MAX];
   D3D11RenderTargetView rendered_rtv;
   const video_views_layout_t *rendered_layout;
   unsigned rendered_imaged;
   bool rendered_compose;
   unsigned renders;
   unsigned generation;
   unsigned layout_caps[4];
   unsigned layout_calls;
   bool can_compose;
   bool prepare_fail_once;
   bool prepare_failed;
   uint8_t prepare_used;
} fe;

video_views_layout_t *video_driver_lend_window_layout(unsigned w)
{
   return &fe.slot[w];
}
void video_driver_publish_window_layout(unsigned w,
      unsigned generation, unsigned display,
      const video_views_layout_t *layout, const video_views_map_t *core,
      unsigned core_dims, unsigned dims)
{
   fe.published[w] = layout;
   fe.publishes[w]++;
}
void video_driver_window_layout_screens(
      const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings, unsigned screens,
      unsigned dims, video_views_layout_t *out)
{
   memset(out, 0, sizeof(*out));
   out->canvas_dims = dims;
}
void video_driver_attach_windows(unsigned screens, unsigned retry)
{
   fe.attached |= screens;
}
video_views_layout_t *video_driver_window_layout_lent_caps(
      const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings, unsigned w,
      unsigned screens, unsigned dims, unsigned caps)
{
   video_views_layout_t *out = video_driver_lend_window_layout(w);
   if (fe.layout_calls < 4)
      fe.layout_caps[fe.layout_calls] = caps;
   fe.layout_calls++;
   video_driver_window_layout_screens(f, settings, screens, dims, out);
   return out;
}
video_views_layout_t *video_driver_window_layout_lent(
      const video_windows_frame_t *f,
      const video_views_layout_settings_t *settings, unsigned w,
      unsigned screens, unsigned dims)
{
   return video_driver_window_layout_lent_caps(f, settings, w, screens,
         dims, f->core.stack.caps);
}
unsigned video_views_stack_members(const video_views_map_t *map,
      unsigned roots)
{
   unsigned s;
   unsigned out = roots;
   if (!map || !map->stack.count)
      return out;
   for (s = 0; s < RETRO_VIDEO_SCREENS_MAX; s++)
      if (     (map->layer & (1u << s))
            && (roots & (1u << map->stack.layers[s].root)))
         out |= 1u << s;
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
void video_driver_publish_window_focus(unsigned w, unsigned g,
      bool f) { }

static bool win32_video_window_create(void *owner,
      const video_window_request_t *request, video_window_native_t *window)
{
   fe.created++;
   fe.request = *request;
   mark('c');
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
   mark('w');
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
   mark('d');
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

static bool d3d11_vv_target_ensure(d3d11_video_t *d3d11,
      video_views_target_t *t, d3d11_texture_t *target, unsigned dims)
{
   return false;
}
static void d3d11_vv_target_drop(d3d11_video_t *d3d11,
      video_views_target_t *t, d3d11_texture_t *target) { }
static bool d3d11_vv_pick_chains(d3d11_video_t *d3d11,
      video_views_chains_t *set, const video_views_map_t *map,
      const video_views_layout_t *layout, bool stock, bool all_areas,
      unsigned dims, d3d11_chain_t **chains, video_views_rect_t *rects,
      video_views_picks_t *picks)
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
/* The overlay: drawn after the views, over the window's whole size */
static unsigned overlays_drawn;
static float overlay_w, overlay_h;
static void d3d11_sprites_begin(d3d11_video_t *d3d11)
{
   d3d11->flags |= D3D11_ST_FLAG_SPRITES_ENABLE;
}
static void d3d11_render_overlay(d3d11_video_t *d3d11,
      const D3D11_VIEWPORT *vp)
{
   overlays_drawn++;
   overlay_w = vp->Width;
   overlay_h = vp->Height;
   mark('o');
}

static bool d3d11_window_can_compose(const d3d11_video_t *d3d11,
      const video_frame_info_t *video_info,
      const struct d3d11_views_src *src)
{
   (void)d3d11;
   (void)video_info;
   (void)src;
   return fe.can_compose;
}

static bool d3d11_window_prepare_compose(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info, struct d3d11_window *win,
      const video_views_layout_t *layout, d3d11_chain_t **chains,
      const video_views_picks_t *picks, unsigned direct, bool all_areas,
      unsigned target_dims, bool blend, unsigned content,
      bool can_compose, bool *win_stack, bool *win_unorm, bool *in_place)
{
   (void)video_info;
   (void)layout;
   (void)chains;
   (void)picks;
   (void)direct;
   (void)all_areas;
   (void)target_dims;
   (void)blend;
   (void)content;
   (void)in_place;
   *win_unorm = false;
   if (can_compose && fe.prepare_fail_once && !fe.prepare_failed)
   {
      fe.prepare_failed = true;
      win->compose_used = 0;
      return false;
   }
   *win_stack = can_compose;
   win->compose_used = can_compose ? fe.prepare_used : 0;
   d3d11->views.compose_used |= win->compose_used;
   return true;
}

static unsigned d3d11_views_render(d3d11_video_t *d3d11,
      const video_frame_info_t *video_info,
      const video_views_layout_t *layout, unsigned dims,
      const d3d11_texture_t *canvas, d3d11_chain_t **chains,
      const video_views_picks_t *picks,
      const video_views_rect_t *rects, D3D11RenderTargetView rtv,
      bool blend, const struct d3d11_views_src *src)
{
   fe.renders++;
   fe.rendered_rtv     = rtv;
   fe.rendered_layout  = layout;
   fe.rendered_imaged  = src->imaged;
   fe.rendered_compose = src->compose;
   memcpy(fe.rendered, chains, sizeof(fe.rendered));
   return 0;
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

#include "windows.inc"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
   fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static d3d11_video_t d3d11;
static video_windows_frame_t frame;
static video_frame_info_t info;

static void reset(unsigned flags)
{
   unsigned w;
   for (w = 1; w < RETRO_VIDEO_VIEWS_MAX; w++)
      if (d3d11.windows.held.live & (1u << w))
         d3d11_window_retire(&d3d11, w, false);
   Release(d3d11.device);
   Release(d3d11.context);
   memset(&d3d11, 0, sizeof(d3d11));
   memset(&dx, 0, sizeof(dx));
   memset(&fe, 0, sizeof(fe));
   memset(&frame, 0, sizeof(frame));
   warnings               = 0;
   d3d11.flags            = flags;
   d3d11.device           = fake_new();
   d3d11.context          = fake_new();
   fe.create_ok           = true;
   frame.window_screens[1] = 1u << 1;
   frame.window_places[1] = frame.window_screens[1];
   info.windows           = &frame;
}

static void run_frame(bool views, d3d11_chain_t *const *main_chains,
      bool direct)
{
   struct d3d11_views_src src;
   memset(&src, 0, sizeof(src));
   src.direct = direct ? ~0u : 0;
   src.stock  = direct;
   src.imaged = main_imaged;
   d3d11_windows_draw(&d3d11, &info, views, main_chains, &src, 0);
}

int main(void)
{
   static d3d11_chain_t a = { 1 }, b = { 2 };
   d3d11_chain_t *main_chains[RETRO_VIDEO_VIEWS_MAX];
   int base;

   memset(main_chains, 0, sizeof(main_chains));
   reset(0);
   base = live_objects;

   /* None left up to take: nothing live */
   d3d11_windows_take(&d3d11);
   CHECK(!d3d11.windows.held.live && !fe.publishes[1]);

   /* Flip model with tearing: two buffers, torn, presented at 0 */
   reset(D3D11_ST_FLAG_HAS_FLIP_MODEL | D3D11_ST_FLAG_HAS_ALLOW_TEARING);
   run_frame(true, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1));
   CHECK(dx.made.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD);
   CHECK(dx.made.BufferCount == 2);
   CHECK(dx.made.Flags == DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
   CHECK(dx.made.Windowed == TRUE);
   CHECK(dx.made.BufferDesc.Width == 320 && dx.made.BufferDesc.Height == 240);
   CHECK(dx.made.OutputWindow == (HWND)(uintptr_t)0x1234);
   CHECK(dx.associations == 1
         && dx.association_flags == DXGI_MWA_NO_ALT_ENTER);
   /* Made hidden, its swapchain on it, then shown */
   /* Each drawn image starts from black: a flipped buffer comes back
    * undefined */
   CHECK(!strncmp(dx.order, "cswk", 4));
   CHECK(dx.presents == 1 && dx.present_interval == 0);
   CHECK(dx.present_flags
         == (DXGI_PRESENT_DO_NOT_WAIT | DXGI_PRESENT_ALLOW_TEARING));
   /* The layout drawn is the lent slot, published as it is */
   CHECK(fe.rendered_layout == &fe.slot[1]);
   CHECK(fe.published[1] == &fe.slot[1]);
   CHECK(fe.rendered_rtv && fe.rendered_rtv == d3d11.windows.win[1].rtv);
   CHECK(!fe.attached && !warnings);
   /* The device, adapter and factory it went through are let go of:
    * the swapchain and its target are what is left */
   CHECK(live_objects == base + 2);

   /* Without flip model: one buffer, never torn, still not waited for */
   reset(0);
   run_frame(true, main_chains, true);
   CHECK(dx.made.SwapEffect == DXGI_SWAP_EFFECT_DISCARD);
   CHECK(dx.made.BufferCount == 1 && dx.made.Flags == 0);
   CHECK(dx.present_flags == DXGI_PRESENT_DO_NOT_WAIT);

   /* Flip model without tearing presents without the tearing flag */
   reset(D3D11_ST_FLAG_HAS_FLIP_MODEL);
   run_frame(true, main_chains, true);
   CHECK(dx.made.Flags == 0 && dx.present_flags == DXGI_PRESENT_DO_NOT_WAIT);

   /* A resize: the target unbound and let go of, the buffers resized
    * with the flags they were made with, a new target */
   reset(D3D11_ST_FLAG_HAS_FLIP_MODEL | D3D11_ST_FLAG_HAS_ALLOW_TEARING);
   run_frame(true, main_chains, true);
   run_frame(true, main_chains, true);
   CHECK(dx.resizes == 0 && dx.presents == 2);
   d3d11.windows.win[1].native.dims = VIDEO_SCALE_PACK(640, 480);
   dx.order_len = 0;
   memset(dx.order, 0, sizeof(dx.order));
   run_frame(true, main_chains, true);
   /* Nothing bound to its buffer as it resizes */
   CHECK(dx.resizes == 1 && !strncmp(dx.order, "urk", 3));
   CHECK(dx.resize_flags == DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
   CHECK(d3d11.windows.win[1].swap_chain->desc.BufferDesc.Width == 640);
   CHECK(d3d11.windows.win[1].dims == VIDEO_SCALE_PACK(640, 480));
   CHECK(d3d11.windows.win[1].rtv && dx.presents == 3);
   CHECK(live_objects == base + 2);

   /* A resize that fails: the screens back in the main window */
   d3d11.windows.win[1].native.dims = VIDEO_SCALE_PACK(800, 600);
   dx.resize_hr = E_FAIL;
   run_frame(true, main_chains, true);
   CHECK(fe.attached == (1u << 1) && !d3d11.windows.held.live);
   CHECK(d3d11.windows.held.failed == (1u << 1));
   CHECK(fe.destroyed == 1 && live_objects == base);

   /* A full queue is no failure: the window keeps its last image */
   reset(D3D11_ST_FLAG_HAS_FLIP_MODEL);
   dx.present_hr = DXGI_ERROR_WAS_STILL_DRAWING;
   run_frame(true, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1) && !fe.attached && !warnings);
   CHECK(fe.publishes[1] == 1);

   /* A present that fails does put them back */
   dx.present_hr = DXGI_ERROR_DEVICE_REMOVED;
   run_frame(true, main_chains, true);
   CHECK(fe.attached == (1u << 1) && !d3d11.windows.held.live);
   CHECK(fe.published[1] == NULL && live_objects == base);

   /* No swapchain on it: the window goes, its screens stay put */
   reset(0);
   dx.create_hr = E_FAIL;
   run_frame(true, main_chains, true);
   CHECK(!strcmp(dx.order, "csd"));
   CHECK(!d3d11.windows.held.live && fe.attached == (1u << 1));
   CHECK(!fe.shown && live_objects == base);

   /* A view whose preset chain the main window ran is not run again;
    * another view's is, and the stock draw is never left out */
   reset(0);
   main_chains[0] = &a;
   fe.pick[0]     = &a;
   fe.pick[1]     = &b;
   run_frame(true, main_chains, false);
   CHECK(fe.renders == 1);
   CHECK(fe.rendered[0] == NULL && fe.rendered[1] == &b);
   run_frame(true, main_chains, true);
   CHECK(fe.rendered[0] == &a && fe.rendered[1] == &b);
   main_chains[0] = NULL;
   /* An image screen's chain the main window ran is drawn from what it
    * drew */
   main_imaged = 1u << 2;
   run_frame(true, main_chains, true);
   CHECK(fe.rendered_imaged == (1u << 2));
   main_imaged = 0;

   /* Titled with its screen's name; an inset over that screen goes with
    * the window, but neither names it nor is asked for */
   reset(0);
   frame.window_screens[1] = (1u << 0) | (1u << 1);
   frame.window_places[1]  = frame.window_screens[1];
   frame.core.over         = 1u << 0;
   run_frame(true, main_chains, true);
   CHECK(!strcmp(fe.request.name, "Bottom"));
   CHECK(fe.request.screens == (1u << 1));

   /* Without views in the main window it is made but not drawn */
   reset(0);
   run_frame(false, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1));
   CHECK(!fe.renders && !dx.presents && !fe.publishes[1]);

   /* Not presentable: nothing drawn, nothing presented */
   d3d11.windows.win[1].native.presentable = false;
   run_frame(true, main_chains, true);
   CHECK(!fe.renders && !dx.presents);

   /* A kept window keeps its last image */
   d3d11.windows.win[1].native.presentable = true;
   frame.window_keep = 1u << 1;
   run_frame(true, main_chains, true);
   CHECK(!fe.renders && !dx.presents);
   frame.window_keep = 0;

   /* At teardown: kept as last drawn, its swapchain let go of first */
   run_frame(true, main_chains, true);
   CHECK(fe.renders == 1);
   d3d11_windows_free(&d3d11);
   CHECK(fe.kept == 1 && !fe.destroyed && fe.swept == 1);
   CHECK(!d3d11.windows.held.live && live_objects == base);

   /* The overlay routed to it: drawn across the whole window after its
    * screens, before the present, the sprites put back after */
   reset(0);
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   d3d11.flags |= D3D11_ST_FLAG_OVERLAYS_ENABLE;
   overlays_drawn = 0;
   run_frame(true, main_chains, true);
   CHECK(overlays_drawn == 1 && overlay_w == 320.0f && overlay_h == 240.0f);
   CHECK(!strncmp(dx.order, "cswko", 5));
   CHECK(!(d3d11.flags & D3D11_ST_FLAG_SPRITES_ENABLE));
   /* Routed elsewhere, or with the overlay off: not here */
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 2;
   run_frame(true, main_chains, true);
   CHECK(overlays_drawn == 1);
   frame.ui[VIDEO_WINDOW_UI_OVERLAY].window = 1;
   d3d11.flags &= ~D3D11_ST_FLAG_OVERLAYS_ENABLE;
   run_frame(true, main_chains, true);
   CHECK(overlays_drawn == 1);

   /* Made only where creation can */
   reset(0);
   fe.create_ok = false;
   run_frame(true, main_chains, true);
   CHECK(!d3d11.windows.held.live && fe.attached == (1u << 1) && warnings);

   /* Swapped, screen 1's window shows screen 0: its title, a failure
    * and a close are still screen 1's */
   reset(0);
   frame.window_screens[1] = 1u << 0;
   fe.create_ok            = false;
   run_frame(true, main_chains, true);
   CHECK(!strcmp(fe.request.name, "Bottom"));
   CHECK(fe.attached == (1u << 1));
   d3d11_window_attach(&d3d11, &frame, 1, true);
   CHECK(fe.closed == (1u << 1));

   /* Stack window: passes stack caps when composable, strips blends on
    * compose target failure, preserves compose_used while kept */
   reset(0);
   frame.core.stack.caps            = VIDEO_VIEWS_CAP_UPRIGHT | VIDEO_VIEWS_CAP_BLENDS;
   frame.core.stack.count           = 1;
   frame.core.layer                 = 1u << 2;
   frame.core.stack.layers[2].root  = 1;
   info.views                       = frame.core;
   fe.can_compose                   = true;
   fe.prepare_used                  = 0x2;
   run_frame(true, main_chains, true);
   CHECK(fe.layout_calls == 1
         && fe.layout_caps[0] == (VIDEO_VIEWS_CAP_UPRIGHT | VIDEO_VIEWS_CAP_BLENDS));
   CHECK(fe.rendered_compose);
   CHECK(d3d11.windows.win[1].picked == ((1u << 1) | (1u << 2)));
   CHECK(d3d11.windows.win[1].compose_used == 0x2);
   /* Kept frame preserves the window's compose_used bits */
   d3d11.views.compose_used = 0;
   frame.window_keep        = 1u << 1;
   run_frame(true, main_chains, true);
   CHECK(d3d11.views.compose_used == 0x2);
   frame.window_keep        = 0;
   /* Compose target failure retries once without blends and draws root-only */
   fe.layout_calls      = 0;
   fe.prepare_fail_once = true;
   fe.prepare_failed    = false;
   run_frame(true, main_chains, true);
   CHECK(fe.layout_calls == 2);
   CHECK(fe.layout_caps[0] == (VIDEO_VIEWS_CAP_UPRIGHT | VIDEO_VIEWS_CAP_BLENDS));
   CHECK(fe.layout_caps[1] == VIDEO_VIEWS_CAP_UPRIGHT);
   CHECK(!fe.rendered_compose && fe.published[1] == &fe.slot[1]);

   /* User close during f == NULL mapping-transition redraw */
   reset(0);
   frame.restore           = 5;
   frame.settings[1].edit  = 3;
   fe.close_restore        = 5;
   fe.close_edit[1]        = 3;
   run_frame(true, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1) && fe.created == 1);
   /* Stale native window generation during f == NULL is ignored */
   info.windows            = NULL;
   fe.events[0].screen     = 1;
   fe.events[0].generation = d3d11.windows.win[1].native.generation + 1;
   fe.events[0].kind       = VIDEO_WINDOW_EVENT_CLOSE;
   fe.events[0].user       = true;
   fe.event_count          = 1;
   dx.presents             = 0;
   fe.renders              = 0;
   run_frame(true, main_chains, true);
   CHECK(!d3d11.windows.held.live && !fe.closed && !dx.presents && !fe.renders);
   info.windows            = &frame;
   run_frame(true, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1) && fe.created == 2);
   /* Generation-valid user close during f == NULL latches and blocks reopen */
   info.windows            = NULL;
   info.windows_suppressed = true;
   fe.events[0].screen     = 1;
   fe.events[0].generation = d3d11.windows.win[1].native.generation;
   fe.events[0].kind       = VIDEO_WINDOW_EVENT_CLOSE;
   fe.events[0].user       = true;
   fe.event_count          = 1;
   dx.presents             = 0;
   fe.renders              = 0;
   run_frame(true, main_chains, true);
   CHECK(!d3d11.windows.held.live && !dx.presents && !fe.renders);
   CHECK(fe.closed == (1u << 1));
   /* Consecutive suppressed f == NULL pass preserves latched close */
   run_frame(true, main_chains, true);
   info.windows_suppressed = false;
   info.windows            = &frame;
   dx.presents             = 0;
   run_frame(true, main_chains, true);
   CHECK(!d3d11.windows.held.live && fe.created == 2 && !dx.presents);
   /* Applicable screen edit reopens */
   fe.closed               = 0;
   fe.close_edit[1]        = 4;
   frame.settings[1].edit  = 4;
   run_frame(true, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1) && fe.created == 3);
   /* Single f == NULL close followed by edit while temporarily absent */
   info.windows            = NULL;
   info.windows_suppressed = true;
   fe.events[0].screen     = 1;
   fe.events[0].generation = d3d11.windows.win[1].native.generation;
   fe.events[0].kind       = VIDEO_WINDOW_EVENT_CLOSE;
   fe.events[0].user       = true;
   fe.event_count          = 1;
   run_frame(true, main_chains, true);
   CHECK(!d3d11.windows.held.live && fe.closed == (1u << 1));
   info.windows_suppressed = false;
   fe.closed               = 0;
   fe.close_edit[1]        = 5;
   frame.settings[1].edit  = 5;
   frame.window_places[1]  = 0;
   frame.window_screens[1] = 0;
   frame.window_ui[1]      = VIDEO_WINDOW_UI_BIT(VIDEO_WINDOW_UI_MENU);
   info.windows            = &frame;
   run_frame(true, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1) && fe.created == 4);
   frame.window_ui[1]      = 0;
   frame.window_places[1]  = 1u << 1;
   frame.window_screens[1] = 1u << 1;
   run_frame(true, main_chains, true);
   CHECK(d3d11.windows.held.live == (1u << 1));

   reset(0);
   Release(d3d11.device);
   Release(d3d11.context);
   CHECK(live_objects == 0);
   if (failures)
   {
      fprintf(stderr, "windows_d3d11: %d failed\n", failures);
      return 1;
   }
   printf("windows_d3d11: ok\n");
   return 0;
}
