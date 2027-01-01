/* The D3D9 drivers' textures and frame memory on a real device of each
 * kind: one Direct3D9Ex makes (no managed pool; textures with a
 * system-memory twin, frames read by the GPU where they lie) and one
 * plain Direct3D 9 makes (managed textures, as before Ex). What reached
 * the GPU is read back and checked byte for byte. Then Direct3D 9Ex
 * Presentation: a device in the flip model, its frame latency set
 * through the Ex table d3d9_tex.h lays out, and d3d9_present in each
 * of its ways. Needs a display: run it under Wine on Xvfb, or on
 * Windows. */

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/common/d3d9_common.h"
#include "../../../gfx/common/d3d9_common.c"
#include "../../../gfx/drivers/d3d9hlsl.c"
#include "../../../gfx/video_thread_hw.c"

void RARCH_LOG(const char *fmt, ...) { (void)fmt; }
void RARCH_WARN(const char *fmt, ...) { (void)fmt; }
void RARCH_ERR(const char *fmt, ...) { (void)fmt; }

void video_context_driver_release_current(void)
{
   fprintf(stderr, "[FAIL] unexpected core-context release\n");
   ExitProcess(1);
}

void video_thread_call_on_waiter(void (*fn)(void *data), void *data)
{
   (void)fn;
   (void)data;
   fprintf(stderr, "[FAIL] unexpected core-context dispatch\n");
   ExitProcess(1);
}

static int fails;
static unsigned retires;
static struct retro_hw_render_callback hw_callbacks;
static d3d9_video_t *callback_video;
static LPDIRECT3DTEXTURE9 core_texture;
static unsigned destroys, resets;

struct retro_hw_render_callback *video_driver_get_hw_context(void)
{
   return &hw_callbacks;
}

void video_driver_cached_frame_retire(void)     { retires++; }

static uint32_t disp_flags;
void video_driver_modify_disp_flags(uint32_t set, uint32_t clear)
{
   disp_flags = (disp_flags | set) & ~clear;
}

static HWND the_window;
HWND win32_get_window(void) { return the_window; }

static settings_t the_settings;
settings_t *config_get_ptr(void) { return &the_settings; }

/* The window's own part of a fullscreen toggle, done or refused */
static bool window_restyles;
static unsigned window_restyled;
bool win32_window_set_fullscreen(unsigned dims, bool fullscreen)
{
   (void)dims;
   (void)fullscreen;
   if (window_restyles)
      window_restyled++;
   return window_restyles;
}

/* d3d9_present times itself on the perf counter, told in microseconds
 * at its rate: QPC here, as the real one is where there is no rdtsc */
retro_time_t cpu_features_get_time_usec(void)
{
   LARGE_INTEGER c, f;
   QueryPerformanceCounter(&c);
   QueryPerformanceFrequency(&f);
   return (retro_time_t)(c.QuadPart / f.QuadPart * 1000000
         + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
}
retro_perf_tick_t cpu_features_get_perf_counter(void)
{
   LARGE_INTEGER c;
   QueryPerformanceCounter(&c);
   return (retro_perf_tick_t)c.QuadPart;
}
retro_time_t cpu_features_perf_to_usec(retro_perf_tick_t ticks)
{
   LARGE_INTEGER f;
   QueryPerformanceFrequency(&f);
   return (retro_time_t)(ticks / (retro_perf_tick_t)f.QuadPart * 1000000
         + ticks % (retro_perf_tick_t)f.QuadPart * 1000000
         / (retro_perf_tick_t)f.QuadPart);
}
void video_driver_cached_frame_invalidate(void) { }

#define CHECK(cond, what) do { \
   if (cond) printf("  [ok]   %s\n", what); \
   else { printf("  [FAIL] %s\n", what); fails++; } \
} while (0)

#define TEX_W 256
#define TEX_H 128

typedef HRESULT (WINAPI *create_ex_t)(UINT, IDirect3D9**);
typedef IDirect3D9 *(WINAPI *create_t)(UINT);

static LPDIRECT3DDEVICE9 make_device(HWND w, bool ex, D3DSWAPEFFECT swap)
{
   HMODULE           dll = LoadLibraryA("d3d9.dll");
   IDirect3D9       *d3d = NULL;
   LPDIRECT3DDEVICE9 dev = NULL;
   D3DPRESENT_PARAMETERS pp;
   D3DDEVICE_CREATION_PARAMETERS cp;

   if (!dll)
      return NULL;
   memset(&pp, 0, sizeof(pp));
   pp.Windowed         = TRUE;
   pp.SwapEffect       = swap;
   pp.BackBufferCount  = 2;
   pp.hDeviceWindow    = w;
   pp.BackBufferFormat = D3DFMT_X8R8G8B8;
   if (ex)
   {
      create_ex_t cex = (create_ex_t)(void*)GetProcAddress(dll,
            "Direct3DCreate9Ex");
      if (!cex || FAILED(cex(D3D_SDK_VERSION, &d3d)) || !d3d)
         return NULL;
   }
   else
   {
      create_t c = (create_t)(void*)GetProcAddress(dll, "Direct3DCreate9");
      if (!c || !(d3d = c(D3D_SDK_VERSION)))
         return NULL;
   }
   d3d9_object_ex = ex;
   if (!d3d9_create_device_internal(&dev, &pp, d3d, w, 0,
            D3DCREATE_HARDWARE_VERTEXPROCESSING))
      dev = NULL;
   IDirect3D9_Release(d3d);
   if (dev)
      CHECK(SUCCEEDED(IDirect3DDevice9_GetCreationParameters(dev, &cp))
            && !!(cp.BehaviorFlags & D3D9_CREATE_ENABLE_PRESENTSTATS)
               == (ex && pp.SwapEffect == D3D9_SWAPEFFECT_FLIPEX),
            "only flip-model Ex devices enable presentation statistics");
   return dev;
}

/* What the GPU holds in @tex's top level, into @out (TEX_W x TEX_H) */
static bool read_back(LPDIRECT3DDEVICE9 dev, LPDIRECT3DTEXTURE9 tex,
      uint32_t *out)
{
   D3DLOCKED_RECT lr;
   unsigned y;
   if (!d3d9_dev_is_ex(dev))
   {
      /* A managed texture: the runtime's copy is what it uploads */
      if (FAILED(IDirect3DTexture9_LockRect(tex, 0, &lr, NULL,
                  D3DLOCK_READONLY)))
         return false;
      for (y = 0; y < TEX_H; y++)
         memcpy(out + y * TEX_W, (uint8_t*)lr.pBits + y * lr.Pitch,
               TEX_W * 4);
      IDirect3DTexture9_UnlockRect(tex, 0);
      return true;
   }
   {
      LPDIRECT3DTEXTURE9 rt = NULL, sys = NULL;
      LPDIRECT3DSURFACE9 s_tex = NULL, s_rt = NULL, s_sys = NULL;
      bool ok = false;
      if (     SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, TEX_W, TEX_H, 1,
                  D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                  &rt, NULL))
            && SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, TEX_W, TEX_H, 1,
                  0, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL)))
      {
         IDirect3DTexture9_GetSurfaceLevel(tex, 0, &s_tex);
         IDirect3DTexture9_GetSurfaceLevel(rt, 0, &s_rt);
         IDirect3DTexture9_GetSurfaceLevel(sys, 0, &s_sys);
         if (     SUCCEEDED(IDirect3DDevice9_StretchRect(dev, s_tex, NULL,
                     s_rt, NULL, D3DTEXF_NONE))
               && SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, s_rt,
                     s_sys))
               && SUCCEEDED(IDirect3DTexture9_LockRect(sys, 0, &lr, NULL,
                     D3DLOCK_READONLY)))
         {
            for (y = 0; y < TEX_H; y++)
               memcpy(out + y * TEX_W, (uint8_t*)lr.pBits + y * lr.Pitch,
                     TEX_W * 4);
            IDirect3DTexture9_UnlockRect(sys, 0);
            ok = true;
         }
         IDirect3DSurface9_Release(s_tex);
         IDirect3DSurface9_Release(s_rt);
         IDirect3DSurface9_Release(s_sys);
      }
      if (rt)
         IDirect3DTexture9_Release(rt);
      if (sys)
         IDirect3DTexture9_Release(sys);
      return ok;
   }
}

static uint32_t px(unsigned n, unsigned x, unsigned y)
{
   return (n * 0x010203u + x * 0x0101u + y * 0x010000u) & 0xffffff;
}

static void write_frame(uint8_t *base, size_t pitch, unsigned n,
      unsigned w, unsigned h)
{
   unsigned x, y;
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
         ((uint32_t*)(base + y * pitch))[x] = 0xff000000u | px(n, x, y);
}

/* The GPU's copy holds frame @n's @w x @h window from (@ox, @oy) at its
 * corner; with @zeros, nothing past it */
static bool holds(LPDIRECT3DDEVICE9 dev, LPDIRECT3DTEXTURE9 tex,
      unsigned n, unsigned ox, unsigned oy, unsigned w, unsigned h,
      bool zeros)
{
   static uint32_t buf[TEX_W * TEX_H];
   unsigned x, y;
   if (!read_back(dev, tex, buf))
      return false;
   for (y = 0; y < TEX_H; y++)
      for (x = 0; x < TEX_W; x++)
      {
         uint32_t v = buf[y * TEX_W + x] & 0xffffff;
         if (x < w && y < h)
         {
            if (v != px(n, ox + x, oy + y))
               return false;
         }
         else if (zeros && v)
            return false;
      }
   return true;
}

static void run(HWND w, bool ex)
{
   static uint8_t own[TEX_W * 4 * TEX_H];
   LPDIRECT3DDEVICE9 dev = make_device(w, ex, D3DSWAPEFFECT_DISCARD);
   LPDIRECT3DTEXTURE9 tex = NULL, mip = NULL;
   LPDIRECT3DVERTEXBUFFER9 vb = NULL;
   d3d9_sw_fb_t fb;
   unsigned dims = VIDEO_SCALE_PACK(TEX_W, TEX_H);

   printf("%s device:\n", ex ? "Direct3D9Ex" : "Direct3D 9");
   if (!dev)
   {
      printf("  [FAIL] the device is made\n");
      fails++;
      return;
   }
   memset(&fb, 0, sizeof(fb));
   CHECK(d3d9_dev_is_ex(dev) == ex, "it is told for what it is");

   CHECK(SUCCEEDED(d3d9_tex_create(dev, TEX_W, TEX_H, 1, 0,
               D3DFMT_X8R8G8B8, &tex)) && tex,
         "a texture the CPU writes is made");
   CHECK(!d3d9_tex_twin(tex) == !ex,
         ex ? "in the default pool, a system-memory twin with it"
            : "in the managed pool, no twin");

   write_frame(own, TEX_W * 4, 1, 200, 100);
   d3d9_frame_upload(tex, dims, 0, own, TEX_W * 4, 200, 100, 4);
   CHECK(holds(dev, tex, 1, 0, 0, 200, 100, true),
         "a frame at a new size reaches the GPU, past it cleared");
   write_frame(own, TEX_W * 4, 2, 200, 100);
   d3d9_frame_upload(tex, dims, VIDEO_SCALE_PACK(200, 100), own,
         TEX_W * 4, 200, 100, 4);
   CHECK(holds(dev, tex, 2, 0, 0, 200, 100, true),
         "and the next at the same size, its rectangle alone sent");

   {
      struct retro_framebuffer out;
      memset(&out, 0, sizeof(out));
      out.width  = 160;
      out.height = 90;
      CHECK(d3d9_sw_fb_lend(&fb, tex, dims, 4, &out) && out.data,
            "the texture is lent");
      if (out.data)
      {
         write_frame((uint8_t*)out.data, out.pitch, 3, 160, 90);
         d3d9_sw_fb_settle(&fb, out.data, 160, 90, (unsigned)out.pitch, 4,
               VIDEO_SCALE_PACK(200, 100));
         CHECK(holds(dev, tex, 3, 0, 0, 160, 90, true),
               "a frame written into the loan reaches the GPU");
      }
   }

   {
      /* A lookup texture, filled from where it was decoded */
      d3d9_tex_lend_t lend;
      LPDIRECT3DTEXTURE9 over;
      write_frame(own, TEX_W * 4, 6, TEX_W, TEX_H);
      over = d3d9_tex_create_over(dev, TEX_W, TEX_H, D3DFMT_X8R8G8B8, own,
            &lend);
      if (!ex)
         CHECK(!over && !lend.over && !lend.sent,
               "a texture over pixels is left to the copy");
      else
      {
         unsigned polls = 0;
         CHECK(over && lend.over && lend.sent && !d3d9_tex_twin(over),
               "a texture is made over pixels, with no twin");
         while (!d3d9_tex_lend_done(&lend) && polls < 10000000)
            polls++;
         CHECK(!lend.over && !lend.sent,
               "the pixels are let go once the GPU has them");
         memset(own, 0, sizeof(own));
         if (over)
         {
            CHECK(holds(dev, over, 6, 0, 0, TEX_W, TEX_H, true),
                  "and the texture keeps what they were");
            d3d9_tex_release(over);
         }
      }
   }

   CHECK(SUCCEEDED(d3d9_tex_create(dev, 64, 64, 0, D3DUSAGE_AUTOGENMIPMAP,
               D3DFMT_A8R8G8B8, &mip)) && mip,
         "a texture making its own mipmaps is made");
   if (mip)
   {
      D3DLOCKED_RECT lr;
      CHECK(SUCCEEDED(d3d9_tex_lock(mip, 0, &lr, NULL, 0)),
            "and its top level written");
      d3d9_tex_unlock(mip, 0, true);
      IDirect3DTexture9_Release(mip);
   }

   CHECK(SUCCEEDED(d3d9_vbuf_create(dev, 4 * sizeof(Vertex),
               D3DUSAGE_WRITEONLY, &vb)) && vb
         && (d3d9_vbuf_rewrite_flags(vb) == (ex ? D3DLOCK_DISCARD : 0)),
         ex ? "an overlay's quad buffer is dynamic, rewritten with DISCARD"
            : "an overlay's quad buffer is managed");
   if (vb)
      IDirect3DVertexBuffer9_Release(vb);

   {
      uintptr_t id = 0;
      bool cached  = false;
      unsigned align = 0;
      uint8_t *mem = (uint8_t*)d3d9_frame_mem_alloc(&fb, dev,
            TEX_W * 4 * TEX_H, &id, &cached, &align);
      if (!ex)
         CHECK(!mem, "frame memory is not offered");
      else
      {
         unsigned polls = 0;
         CHECK(mem && id && cached && align,
               "frame memory is offered, at a pitch it reads in place");
         if (mem)
         {
            write_frame(mem, TEX_W * 4, 4, TEX_W, TEX_H);
            CHECK(d3d9_frame_mem_upload(&fb, dev, tex, dims,
                     VIDEO_SCALE_PACK(160, 90), mem + 8 * TEX_W * 4 + 16 * 4,
                     TEX_W * 4, 120, 64, 4),
                  "a window inside it goes up without a copy");
            CHECK(holds(dev, tex, 4, 16, 8, 120, 64, true),
                  "and reaches the GPU as it lies, past it cleared");
            while (!d3d9_frame_mem_ready(&fb, id) && polls < 10000000)
               polls++;
            CHECK(d3d9_frame_mem_ready(&fb, id),
                  "the block is the core's again once the GPU is done");
            write_frame(mem, TEX_W * 4, 5, TEX_W, TEX_H);
            d3d9_frame_put(&fb, dev, tex, dims, VIDEO_SCALE_PACK(120, 64),
                  mem + 8 * TEX_W * 4 + 16 * 4, TEX_W * 4, 120, 64, 4);
            CHECK(holds(dev, tex, 5, 16, 8, 120, 64, true),
                  "the next frame from the same place goes the same way");
            CHECK(!d3d9_frame_mem_upload(&fb, dev, tex, dims,
                     VIDEO_SCALE_PACK(120, 64), own, TEX_W * 4, 120, 64, 4),
                  "a frame from elsewhere is left to the copy");
            d3d9_frame_mem_free(&fb, id);
            d3d9_frame_mem_collect(&fb);
            {
               unsigned i;
               for (i = 0; i < D3D9_FRAME_MEM_MAX; i++)
                  d3d9_frame_mem_blk_release(&fb.mem[i], true);
            }
         }
      }
   }

   IDirect3DTexture9_Release(tex);
   d3d9_sw_fb_collect(&fb);
   IDirect3DDevice9_Release(dev);
}

/* The Ex tables and statistics d3d9_tex.h lays out by hand, against
 * the SDK's own where it has them */
static void layout_run(void)
{
   printf("Ex layouts against the SDK's:\n");
#ifndef D3D_DISABLE_9EX
   CHECK(D3D9_CREATE_ENABLE_PRESENTSTATS == D3DCREATE_ENABLE_PRESENTSTATS,
         "the presentation statistics creation flag");
   CHECK(     offsetof(d3d9_dev_ex_vtbl_t, PresentEx)
           == offsetof(IDirect3DDevice9ExVtbl, PresentEx)
         &&   offsetof(d3d9_dev_ex_vtbl_t, WaitForVBlank)
           == offsetof(IDirect3DDevice9ExVtbl, WaitForVBlank)
         &&   offsetof(d3d9_dev_ex_vtbl_t, SetMaximumFrameLatency)
           == offsetof(IDirect3DDevice9ExVtbl, SetMaximumFrameLatency)
         &&   offsetof(d3d9_dev_ex_vtbl_t, GetMaximumFrameLatency)
           == offsetof(IDirect3DDevice9ExVtbl, GetMaximumFrameLatency),
         "the device's Ex table");
   CHECK(     offsetof(d3d9_ex_vtbl_t, CreateDeviceEx)
           == offsetof(IDirect3D9ExVtbl, CreateDeviceEx),
         "the object's Ex table");
   CHECK(     offsetof(d3d9_chain_ex_vtbl_t, GetLastPresentCount)
           == offsetof(IDirect3DSwapChain9ExVtbl, GetLastPresentCount)
         &&   offsetof(d3d9_chain_ex_vtbl_t, GetPresentStats)
           == offsetof(IDirect3DSwapChain9ExVtbl, GetPresentStats),
         "the swap chain's Ex table");
#endif
   /* As Microsoft's d3d9types.h lays them out (gfx/include/d3d9 has
    * it): packed to 4 bytes on 32-bit x86, which mingw-w64's copy
    * leaves out, natural elsewhere */
#if defined(_X86_) || defined(_M_IX86) || defined(__i386__)
   CHECK(     sizeof(d3d9_present_stats_t) == 28
         &&   offsetof(d3d9_present_stats_t, SyncQPCTime) == 12
         &&   offsetof(d3d9_present_stats_t, SyncGPUTime) == 20,
         "the present statistics");
#else
   CHECK(     sizeof(d3d9_present_stats_t) == 32
         &&   offsetof(d3d9_present_stats_t, SyncQPCTime) == 16
         &&   offsetof(d3d9_present_stats_t, SyncGPUTime) == 24,
         "the present statistics");
#endif
}

/* Direct3D 9Ex Presentation (d3d9_present_init, d3d9_present): a
 * window in the flip model, the frame latency through the device's Ex
 * table, and a frame presented in each way it can wait for the display */
static void present_run(HWND w)
{
   static const int waits[3] = { 0, 1, -1 };
   static const char *names[3] = {
      "a frame is presented without waiting for the display",
      "a frame is presented, then waits for the display",
      "a frame waits for the display, then is presented at once" };
   d3d9_video_t d3d;
   D3DPRESENT_PARAMETERS pp;
   LPDIRECT3DDEVICE9 dev      = make_device(w, true, D3D9_SWAPEFFECT_FLIPEX);
   IDirect3DSwapChain9 *chain = NULL;
   const d3d9_dev_ex_vtbl_t *vt;
   void *ex                   = NULL;
   void *chain_ex             = NULL;
   UINT lat                   = 0;
   unsigned i;

   printf("Direct3D9Ex device in the flip model:\n");
   if (!dev)
   {
      printf("  [FAIL] the device is made\n");
      fails++;
      return;
   }
   memset(&pp, 0, sizeof(pp));
   CHECK(SUCCEEDED(IDirect3DDevice9_GetSwapChain(dev, 0, &chain)) && chain
         && SUCCEEDED(IDirect3DSwapChain9_GetPresentParameters(chain, &pp))
         && pp.SwapEffect == D3D9_SWAPEFFECT_FLIPEX,
         "its swap chain says it presents through the flip model");
   if (chain)
      IDirect3DSwapChain9_Release(chain);
   if (FAILED(IDirect3DDevice9_QueryInterface(dev, &d3d9_iid_device_ex,
               &ex)) || !ex)
   {
      printf("  [FAIL] it has its Ex interface\n");
      fails++;
      IDirect3DDevice9_Release(dev);
      return;
   }
   ((IUnknown*)ex)->lpVtbl->Release((IUnknown*)ex);
   vt = (const d3d9_dev_ex_vtbl_t*)((LPDIRECT3DDEVICE9)ex)->lpVtbl;
   CHECK(SUCCEEDED(vt->SetMaximumFrameLatency((LPDIRECT3DDEVICE9)ex, 3))
         && SUCCEEDED(vt->GetMaximumFrameLatency((LPDIRECT3DDEVICE9)ex,
               &lat)) && lat == 3,
         "a frame latency of 3 is set and read back through its table");
   CHECK(SUCCEEDED(vt->SetMaximumFrameLatency((LPDIRECT3DDEVICE9)ex, 1))
         && SUCCEEDED(vt->GetMaximumFrameLatency((LPDIRECT3DDEVICE9)ex,
               &lat)) && lat == 1,
         "and one of 1");

   memset(&d3d, 0, sizeof(d3d));
   d3d.dev              = dev;
   d3d.dev_ex           = (LPDIRECT3DDEVICE9)ex;
   d3d.video_info.vsync = true;
   for (i = 0; i < 3; i++)
   {
      d3d.wait_for_vblank = waits[i];
      d3d.present_wait    = -1;
      IDirect3DDevice9_Clear(dev, 0, NULL, D3DCLEAR_TARGET,
            0xff000000 | (i * 0x40), 1.0f, 0);
      CHECK(SUCCEEDED(d3d9_present(&d3d)), names[i]);
      CHECK(d3d.present_wait >= 0
            && d3d.present_shown == (waits[i] > 0),
            "  and is timed, out as it returns only after the wait");
   }
   d3d.wait_for_vblank  = 0;
   d3d.video_info.vsync = false;
   d3d9_present(&d3d);
   CHECK(d3d.present_wait == 0 && !d3d.present_shown,
         "without V-Sync a present waits for nothing");

   /* The present statistics, through the swap chain's Ex table */
   chain = NULL;
   if (     SUCCEEDED(IDirect3DDevice9_GetSwapChain(dev, 0, &chain))
         && chain
         && SUCCEEDED(IDirect3DSwapChain9_QueryInterface(chain,
               &d3d9_iid_swap_chain_ex, &chain_ex))
         && chain_ex)
   {
      const d3d9_chain_ex_vtbl_t *cvt = (const d3d9_chain_ex_vtbl_t*)
            ((LPDIRECT3DSWAPCHAIN9)chain_ex)->lpVtbl;
      d3d9_present_stats_t stats;
      UINT count = 0;
      HRESULT shr;
      /* What they hold is the runtime's to fill (Wine leaves them
       * zero, and d3d9_last_present_time goes to the compositor) */
      CHECK(SUCCEEDED(cvt->GetLastPresentCount(
                  (LPDIRECT3DSWAPCHAIN9)chain_ex, &count)),
            "its swap chain's present count is read through its table");
      memset(&stats, 0, sizeof(stats));
      shr = cvt->GetPresentStats((LPDIRECT3DSWAPCHAIN9)chain_ex, &stats);
      printf("  (present statistics: %08lx, count %u of %u, "
            "qpc %08lx%08lx)\n", (unsigned long)shr, stats.PresentCount,
            count, (unsigned long)stats.SyncQPCTime.HighPart,
            (unsigned long)stats.SyncQPCTime.LowPart);
      ((IUnknown*)chain_ex)->lpVtbl->Release((IUnknown*)chain_ex);
   }
   else
   {
      printf("  [FAIL] its swap chain has its Ex interface\n");
      fails++;
   }
   if (chain)
      IDirect3DSwapChain9_Release(chain);
   IDirect3DDevice9_Release(dev);
}

static void test_context_destroy(void)
{
   destroys++;
   CHECK(!callback_video->hw.tex && callback_video->hw.lost,
         "frontend releases its texture before context_destroy");
   if (core_texture)
      IDirect3DTexture9_Release(core_texture);
   core_texture = NULL;
}

static void test_context_reset(void)
{
   resets++;
   CHECK(!callback_video->hw.lost
         && callback_video->hw.iface.device == callback_video->dev,
         "context_reset sees the current device");
}

static void lifetime_run(HWND w, bool ex)
{
   static d3d9_video_t d3d;
   D3DPRESENT_PARAMETERS pp;
   LPDIRECT3DSWAPCHAIN9 chain = NULL;
   LPDIRECT3DTEXTURE9 replacement = NULL;
   D3DSURFACE_DESC desc;
   unsigned i, before = fails;

   memset(&d3d, 0, sizeof(d3d));
   d3d.dev = make_device(w, ex, D3DSWAPEFFECT_DISCARD);
   CHECK(d3d.dev != NULL, "lifetime device created");
   if (!d3d.dev)
      return;
   if (FAILED(IDirect3DDevice9_GetSwapChain(d3d.dev, 0, &chain))
         || FAILED(IDirect3DSwapChain9_GetPresentParameters(chain, &pp)))
   {
      CHECK(false, "reset parameters available");
      if (chain)
         IDirect3DSwapChain9_Release(chain);
      IDirect3DDevice9_Release(d3d.dev);
      return;
   }
   IDirect3DSwapChain9_Release(chain);
   d3d.hw.enable = true;
   callback_video = &d3d;
   hw_callbacks.context_destroy = test_context_destroy;
   hw_callbacks.context_reset = test_context_reset;
   destroys = resets = 0;

   for (i = 0; i < 24; i++)
   {
      CHECK(SUCCEEDED(IDirect3DDevice9_CreateTexture(d3d.dev, 64, 32, 1,
                  D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                  &core_texture, NULL)), "core default-pool texture created");
      if (!core_texture)
         break;
      d3d9_hw_set_texture(&d3d, core_texture);
      d3d9_hw_set_texture(&d3d, core_texture);
      CHECK(d3d.hw.tex_dims == VIDEO_SCALE_PACK(64, 32),
            "repeated texture handoff retains dimensions");
      CHECK(SUCCEEDED(IDirect3DDevice9_CreateTexture(d3d.dev, 32, 16, 1,
                  D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                  &replacement, NULL)), "replacement texture created");
      if (!replacement)
         break;
      d3d9_hw_set_texture(&d3d, replacement);
      IDirect3DTexture9_Release(replacement);
      replacement = NULL;
      CHECK(d3d.hw.tex_dims == VIDEO_SCALE_PACK(32, 16)
            && SUCCEEDED(IDirect3DTexture9_GetLevelDesc(d3d.hw.tex, 0, &desc))
            && desc.Width == 32 && desc.Height == 16,
            "frontend owns replacement after core releases it");
      if (d3d9_hw_reset_costs(&d3d))
      {
         d3d9_hw_context_destroy(&d3d);
         d3d9_hw_context_destroy(&d3d);
         CHECK(destroys == i + 1 && !d3d.hw.tex && !core_texture,
               "plain D3D9 reset releases both owners once");
      }
      CHECK(d3d9_reset(d3d.dev, &pp), "device resets after resource retirement");
      if (ex)
      {
         CHECK(!destroys && !resets && core_texture
               && SUCCEEDED(IDirect3DTexture9_GetLevelDesc(d3d.hw.tex, 0, &desc)),
               "Ex reset preserves core and frontend resources");
         d3d9_hw_set_texture(&d3d, NULL);
         IDirect3DTexture9_Release(core_texture);
         core_texture = NULL;
      }
      else
      {
         d3d9_hw_context_reset(&d3d);
         CHECK(resets == i + 1, "plain D3D9 reset restores context once");
      }
   }
   d3d9_hw_set_texture(&d3d, NULL);
   if (core_texture)
      IDirect3DTexture9_Release(core_texture);
   core_texture = NULL;
   CHECK(!d3d.hw.tex_dims, "teardown clears retained texture dimensions");
   IDirect3DDevice9_Release(d3d.dev);
   callback_video = NULL;
   memset(&hw_callbacks, 0, sizeof(hw_callbacks));
   printf("%s lifetime: %u reset cycles, %u failures\n",
         ex ? "D3D9Ex" : "D3D9", i, fails - before);
}

/* A driver that goes with a texture still bound takes its device with
 * it: the texture let go, nothing the device holds may hold it back;
 * nor once a draw read it, whose state the runtime may keep until the
 * next. */
static void unbind_run(HWND w, bool ex, bool drawn)
{
   d3d9_video_t *d3d       = (d3d9_video_t*)calloc(1, sizeof(*d3d));
   LPDIRECT3DTEXTURE9 tex  = NULL;
   ULONG left              = 1;

   if (d3d && (d3d->dev = make_device(w, ex, D3DSWAPEFFECT_DISCARD)))
   {
      if (SUCCEEDED(d3d9_tex_create(d3d->dev, 16, 16, 1, 0,
                  D3DFMT_A8R8G8B8, &tex)))
      {
         IDirect3DDevice9_SetTexture(d3d->dev, 0,
               (IDirect3DBaseTexture9*)tex);
         if (drawn)
         {
            static const float tri[3][6] = {
               { 0, 0, 0, 1, 0, 0 }, { 9, 0, 0, 1, 1, 0 }, { 0, 9, 0, 1, 0, 1 }
            };
            IDirect3DDevice9_SetFVF(d3d->dev, D3DFVF_XYZRHW | D3DFVF_TEX1);
            IDirect3DDevice9_BeginScene(d3d->dev);
            IDirect3DDevice9_DrawPrimitiveUP(d3d->dev, D3DPT_TRIANGLELIST,
                  1, tri, sizeof(tri[0]));
            IDirect3DDevice9_EndScene(d3d->dev);
         }
         /* Two holders, as of a preset's image: the twin stays for one */
         IDirect3DTexture9_AddRef(tex);
         d3d9_tex_release(tex);
         CHECK(!!d3d9_tex_twin(tex) == ex, "a shared texture keeps its twin");
         d3d9_tex_release(tex);
      }
      d3d9_hlsl_deinitialize(d3d);
      left = IDirect3DDevice9_Release(d3d->dev);
   }
   if (!tex || left)
      fails++;
   printf("[%s] D3D9%s: a bound texture%s does not keep the device (%lu left)\n",
         (!tex || left) ? "FAIL" : "pass", ex ? "Ex" : "",
         drawn ? " drawn with" : "", (unsigned long)left);
   free(d3d);
}

/* A device that will not reset, here for a target in the default pool
 * that something still holds: the frontend is asked for a new driver, and
 * the device is still the driver's to give back, not one left behind. */
static void dead_run(HWND w)
{
   D3DPRESENT_PARAMETERS pp;
   d3d9_video_t *d3d       = (d3d9_video_t*)calloc(1, sizeof(*d3d));
   LPDIRECT3DDEVICE9 dev   = NULL;
   LPDIRECT3DTEXTURE9 held = NULL;
   ULONG left              = 1;
   bool refused = false, reset = false;

   memset(&pp, 0, sizeof(pp));
   pp.Windowed             = TRUE;
   pp.SwapEffect           = D3DSWAPEFFECT_DISCARD;
   pp.BackBufferFormat     = D3DFMT_X8R8G8B8;
   pp.BackBufferWidth      = pp.BackBufferHeight = 64;
   pp.hDeviceWindow        = w;
   pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;

   disp_flags = 0;
   if (d3d && (dev = d3d->dev = make_device(w, false, D3DSWAPEFFECT_DISCARD))
         && SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, 16, 16, 1,
               D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT,
               &held, NULL)))
   {
      refused = !d3d9_hlsl_reset(d3d, &pp) && d3d->dev == dev
         && (disp_flags & VIDEO_FLAG_GPU_DEVICE_LOST);
      IDirect3DTexture9_Release(held);
      disp_flags = 0;
      reset   = d3d9_hlsl_reset(d3d, &pp) && !disp_flags
         && d3d->present_interval == D3DPRESENT_INTERVAL_IMMEDIATE;
      d3d9_hlsl_deinitialize(d3d);
      left    = IDirect3DDevice9_Release(d3d->dev);
   }
   CHECK(refused, "a device that will not reset asks for a new driver");
   CHECK(reset, "and resets once nothing holds it back");
   CHECK(!left, "and is given back");
   free(d3d);
}

/* A window that changed size: its back buffer is told to be the wrong
 * size until a reset makes it the window's own, and a fullscreen toggle
 * keeps the device, unless a core would lose what it holds on it. */
static void size_run(bool ex)
{
   static const unsigned sizes[][2] = {
      { 200, 120 }, { 320, 240 }, { 90, 300 }, { 64, 64 }
   };
   D3DPRESENT_PARAMETERS pp;
   RECT r;
   unsigned i, dims, restyled;
   HWND top          = CreateWindowA("STATIC", "size", WS_POPUP | WS_VISIBLE,
         0, 0, 64, 64, NULL, NULL, NULL, NULL);
   d3d9_video_t *d3d = (d3d9_video_t*)calloc(1, sizeof(*d3d));
   bool told = true, kept = true;

   the_window = top;
   memset(&pp, 0, sizeof(pp));
   pp.Windowed             = TRUE;
   pp.SwapEffect           = D3DSWAPEFFECT_DISCARD;
   pp.BackBufferCount      = 2;
   pp.BackBufferFormat     = D3DFMT_X8R8G8B8;
   pp.hDeviceWindow        = top;
   if (     !top || !d3d
         || !(d3d->dev = make_device(top, ex, D3DSWAPEFFECT_DISCARD)))
   {
      CHECK(false, "a device on a window of its own");
      free(d3d);
      return;
   }
   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
   {
      SetWindowPos(top, NULL, 0, 0, sizes[i][0], sizes[i][1],
            SWP_NOZORDER | SWP_NOACTIVATE);
      GetClientRect(top, &r);
      dims  = VIDEO_SCALE_PACK(r.right, r.bottom);
      told &= d3d9_backbuffer_outgrown(d3d, dims);
      pp.BackBufferWidth  = 0;
      pp.BackBufferHeight = 0;
      kept &= d3d9_hlsl_reset(d3d, &pp)
            && !d3d9_backbuffer_outgrown(d3d, dims);
   }
   CHECK(told, "a resized window has outgrown its back buffer");
   CHECK(kept, "a reset makes it the window's size again");
   CHECK(!d3d9_backbuffer_outgrown(d3d, 0), "no size asks for no reset");
   d3d->video_info.fullscreen = true;
   CHECK(!d3d9_backbuffer_outgrown(d3d, VIDEO_SCALE_PACK(9, 9)),
         "nor does exclusive fullscreen");
   d3d->video_info.fullscreen = false;

   disp_flags      = 0;
   window_restyled = 0;
   window_restyles = true;
   d3d9_hlsl_set_video_mode(d3d, 0, true);
   CHECK(window_restyled == 1 && !disp_flags && d3d->video_info.fullscreen,
         "a fullscreen toggle keeps the driver");
   window_restyles = false;
   d3d9_hlsl_set_video_mode(d3d, 0, false);
   CHECK((disp_flags & VIDEO_FLAG_DRIVER_REINIT)
         && d3d->video_info.fullscreen, "one the window refuses restarts it");
   disp_flags      = 0;
   window_restyles = true;
   restyled        = window_restyled;
   d3d->hw.enable  = true;
   d3d->hw.shared  = true;
   d3d9_hlsl_set_video_mode(d3d, 0, false);
   CHECK(ex ? (window_restyled == restyled + 1 && !disp_flags)
         : (window_restyled == restyled
            && (disp_flags & VIDEO_FLAG_DRIVER_REINIT)),
         "a core's objects are kept, or it is told");
   disp_flags      = 0;
   IDirect3DDevice9_Release(d3d->dev);
   the_window      = NULL;
   DestroyWindow(top);
   free(d3d);
}

static void recursive_run(void)
{
   static d3d9_video_t d3d;
   memset(&d3d, 0, sizeof(d3d));
   d3d.hw.enable = true;
   d3d.hw.shared = true;
   d3d.hw.frontend_used = true;
   if (!retro_eventcount_init(&d3d.hw.turn_ec))
   {
      CHECK(false, "shared device eventcount created");
      return;
   }
   CHECK(d3d9_hw_lock_context(&d3d), "first core turn notices frontend");
   CHECK(!d3d9_hw_lock_context(&d3d) && d3d.hw.core_depth == 2,
         "recursive core turn preserves ownership");
   d3d9_hw_unlock_context(&d3d);
   CHECK(retro_atomic_load_acquire_int(&d3d.hw.turn) == D3D9_HW_TURN_CORE,
         "inner unlock keeps core turn");
   d3d9_hw_unlock_context(&d3d);
   CHECK(!retro_atomic_load_acquire_int(&d3d.hw.turn)
         && !retro_atomic_load_relaxed_int(&d3d.hw.core_tid),
         "outer unlock clears core turn and thread identity");
   d3d9_hw_enter(&d3d);
   d3d9_hw_enter(&d3d);
   d3d9_hw_leave(&d3d);
   CHECK(retro_atomic_load_acquire_int(&d3d.hw.turn) == D3D9_HW_TURN_FRONTEND,
         "inner frontend leave keeps its turn");
   d3d9_hw_leave(&d3d);
   CHECK(d3d9_hw_lock_context(&d3d), "frontend turn invalidates core state");
   d3d9_hw_unlock_context(&d3d);
   CHECK(!d3d9_hw_lock_context(&d3d), "uncontended core turn preserves state");
   d3d9_hw_unlock_context(&d3d);
   retro_eventcount_free(&d3d.hw.turn_ec);
}

typedef struct turn_test
{
   d3d9_video_t *video;
   HANDLE acquired, release;
   retro_atomic_int_t core_acquired;
   HRESULT frontend_result, core_result;
   DWORD core_state;
   bool core_used;
} turn_test_t;

static void test_wait(HANDLE event)
{
   if (WaitForSingleObject(event, 5000) != WAIT_OBJECT_0)
   {
      fprintf(stderr, "[FAIL] device-turn watchdog\n");
      ExitProcess(1);
   }
}

static void test_wait_registered(d3d9_video_t *d3d)
{
   DWORD start = GetTickCount();
   while (!retro_atomic_load_acquire_int(&d3d->hw.turn_ec.waiters))
   {
      if (GetTickCount() - start >= 5000)
      {
         fprintf(stderr, "[FAIL] device-turn waiter never registered\n");
         ExitProcess(1);
      }
      Sleep(1);
   }
}

static DWORD WINAPI frontend_turn(void *data)
{
   turn_test_t *t = (turn_test_t*)data;
   d3d9_hw_enter(t->video);
   t->frontend_result = IDirect3DDevice9_SetRenderState(t->video->dev,
         D3DRS_CULLMODE, D3DCULL_NONE);
   SetEvent(t->acquired);
   test_wait(t->release);
   d3d9_hw_leave(t->video);
   return 0;
}

static DWORD WINAPI core_turn(void *data)
{
   turn_test_t *t = (turn_test_t*)data;
   t->core_used = d3d9_hw_lock_context(t->video);
   retro_atomic_store_release_int(&t->core_acquired, 1);
   t->core_result = IDirect3DDevice9_GetRenderState(t->video->dev,
         D3DRS_CULLMODE, &t->core_state);
   d3d9_hw_unlock_context(t->video);
   return 0;
}

/* A font of one glyph's worth of atlas, for d3d9_font_init */
static uint8_t           test_atlas_pixels[16 * 16];
static struct font_atlas test_atlas;

static struct font_atlas *test_font_atlas(void *data)
{
   (void)data;
   return &test_atlas;
}

static void test_font_free(void *data) { (void)data; }

static font_renderer_driver_t test_font_driver;

int font_renderer_create_with_preload(const font_renderer_driver_t **drv,
      void **handle, const char *font_path, unsigned font_size,
      enum font_atlas_format format, bool preload_ascii)
{
   CHECK(!preload_ascii, "font requests glyphs on demand");
   (void)font_path; (void)font_size; (void)format;
   memset(&test_atlas, 0, sizeof(test_atlas));
   test_atlas.buffer        = test_atlas_pixels;
   test_atlas.width         = 16;
   test_atlas.height        = 16;
   test_font_driver.get_atlas = test_font_atlas;
   test_font_driver.free    = test_font_free;
   *drv                     = &test_font_driver;
   *handle                  = &test_atlas;
   return true;
}

/* What the video thread does with the device between two frames: the
 * notifications' fonts and icons, and the menu's picture */
enum outside_use
{
   OUTSIDE_FONT_INIT = 0,
   OUTSIDE_FONT_FREE,
   OUTSIDE_LOAD,
   OUTSIDE_UPDATE,
   OUTSIDE_UNLOAD,
   OUTSIDE_LOAD_WRAP,
   OUTSIDE_UPDATE_WRAP,
   OUTSIDE_UNLOAD_WRAP,
   OUTSIDE_COMPRESSED,
   OUTSIDE_MENU,
   OUTSIDE_COUNT
};

static const char *const outside_names[OUTSIDE_COUNT] = {
   "a font made", "a font dropped", "a texture made", "a texture filled",
   "a texture dropped", "a texture made for the main thread",
   "a texture filled for the main thread",
   "a texture dropped for the main thread", "a compressed texture made",
   "the menu's picture"
};

typedef struct outside_test
{
   d3d9_video_t *video;
   void *font;
   uintptr_t texture;
   enum outside_use use;
   bool worked;
} outside_test_t;

static DWORD WINAPI outside_use_thread(void *data)
{
   static uint32_t pixels[8 * 8];
   outside_test_t *t = (outside_test_t*)data;
   struct texture_image img;
   struct d3d9_texture_info info;
   struct d3d9_hlsl_update_cmd update;
   struct d3d9_hlsl_unload_cmd unload;
   struct texture_compressed tc;
   memset(&img, 0, sizeof(img));
   img.pixels    = pixels;
   img.width     = img.height = 8;
   info.userdata = t->video;
   info.data     = &img;
   info.type     = TEXTURE_FILTER_LINEAR;
   update.d3d    = unload.d3d = t->video;
   update.ti     = &img;
   update.id     = unload.id = t->texture;
   switch (t->use)
   {
      case OUTSIDE_FONT_INIT:
         t->font    = d3d9_font_init(t->video, NULL, 12.0f, false);
         t->worked  = t->font && !((d3d9_font_t*)t->font)->texture;
         break;
      case OUTSIDE_FONT_FREE:
         d3d9_font_free(t->font, false);
         t->font    = NULL;
         t->worked  = true;
         break;
      case OUTSIDE_LOAD:
         t->texture = d3d9_hlsl_load_texture(t->video, &img, false,
               TEXTURE_FILTER_LINEAR);
         t->worked  = t->texture != 0;
         break;
      case OUTSIDE_UPDATE:
         t->worked  = d3d9_hlsl_update_texture(t->video, t->texture, &img,
               false) == VIDEO_TEXTURE_UPDATE_DONE;
         break;
      case OUTSIDE_UNLOAD:
         d3d9_hlsl_unload_texture(t->video, false, t->texture);
         t->worked  = true;
         break;
      case OUTSIDE_LOAD_WRAP:
         t->texture = d3d9_hlsl_video_texture_load_wrap_d3d(&info);
         t->worked  = t->texture != 0;
         break;
      case OUTSIDE_UPDATE_WRAP:
         t->worked  = d3d9_hlsl_update_texture_wrap(&update) != 0;
         break;
      case OUTSIDE_UNLOAD_WRAP:
         d3d9_hlsl_video_texture_unload_wrap_d3d(&unload);
         t->worked  = true;
         break;
      case OUTSIDE_COMPRESSED:
         /* No image: refused, but not before its turn */
         memset(&tc, 0, sizeof(tc));
         t->worked  = !d3d9_device_load_texture_compressed(t->video, &tc,
               false, TEXTURE_FILTER_LINEAR);
         break;
      case OUTSIDE_MENU:
         d3d9_hlsl_set_menu_texture_frame(t->video, pixels, false,
               VIDEO_SCALE_PACK(8, 8), 1.0f);
         t->worked  = t->video->menu->tex != NULL;
         break;
      default:
         break;
   }
   return 0;
}

/* CPU-side font creation can finish while the core owns the device.
 * Actual device calls must still wait their turn. Concurrent texture
 * creation by the core and frontend has hung the display driver. */
static void outside_frame_run(HWND w, bool ex)
{
   static d3d9_video_t d3d;
   static overlay_t menu;
   unsigned i, before = fails;
   outside_test_t t;
   memset(&d3d, 0, sizeof(d3d));
   memset(&menu, 0, sizeof(menu));
   memset(&t, 0, sizeof(t));
   d3d.dev  = make_device(w, ex, D3DSWAPEFFECT_DISCARD);
   d3d.menu = &menu;
   CHECK(d3d.dev != NULL, "device for the uses outside a frame");
   if (!d3d.dev)
      return;
   d3d.max_texture_dims = d3d9_texture_limits(d3d.dev);
   CHECK(d3d.max_texture_dims != 0, "device reports its texture limits");
   d3d.hw.enable = d3d.hw.shared = true;
   if (!retro_eventcount_init(&d3d.hw.turn_ec))
      ExitProcess(1);
   t.video = &d3d;
   for (i = 0; i < OUTSIDE_COUNT; i++)
   {
      HANDLE thread;
      DWORD start = GetTickCount();
      bool early  = false;
      t.use       = (enum outside_use)i;
      t.worked    = false;
      d3d9_hw_lock_context(&d3d);
      if (!(thread = CreateThread(NULL, 0, outside_use_thread, &t, 0, NULL)))
         ExitProcess(1);
      while (!retro_atomic_load_acquire_int(&d3d.hw.turn_ec.waiters))
      {
         if (WaitForSingleObject(thread, 1) == WAIT_OBJECT_0)
         {
            early = true;
            break;
         }
         if (GetTickCount() - start >= 5000)
            ExitProcess(1);
      }
      if (i == OUTSIDE_FONT_INIT)
         CHECK(early, "font creation completes while the core owns the device");
      else if (early)
      {
         fails++;
         printf("[FAIL] D3D9%s: %s while the core had the device\n",
               ex ? "Ex" : "", outside_names[i]);
      }
      d3d9_hw_unlock_context(&d3d);
      test_wait(thread);
      CloseHandle(thread);
      CHECK(t.worked, outside_names[i]);
      CHECK(!d3d.hw.fe_depth
            && !retro_atomic_load_acquire_int(&d3d.hw.turn),
            "the device is given back after it");
      CHECK(d3d9_hw_lock_context(&d3d) == (i != OUTSIDE_FONT_INIT),
            "only device work signals a state change to the core");
      d3d9_hw_unlock_context(&d3d);
      if (i == OUTSIDE_FONT_INIT && t.font)
      {
         d3d9_font_t *font = (d3d9_font_t*)t.font;
         CHECK(font->atlas->max_dims == d3d.max_texture_dims,
               "font uses the cached texture limits");
         /* Layout supplies a glyph before the first bind. Give the
          * free test a real texture to release on its device turn. */
         test_atlas_pixels[0] = 255;
         test_atlas.dirty     = true;
         d3d9_device_begin(&d3d);
         CHECK(d3d9_font_bind_atlas(&d3d, font) && font->texture
               && !test_atlas.dirty, "first bind uploads the font");
         IDirect3DDevice9_SetTexture(d3d.dev, 0, NULL);
         d3d9_device_end(&d3d);
      }
   }
   if (menu.tex)
      d3d9_tex_release((LPDIRECT3DTEXTURE9)menu.tex);
   retro_eventcount_free(&d3d.hw.turn_ec);
   IDirect3DDevice9_Release(d3d.dev);
   printf("%s outside a frame: %u uses, %u failures\n",
         ex ? "D3D9Ex" : "D3D9", i, fails - before);
}

static void contention_run(HWND w, bool ex)
{
   static d3d9_video_t d3d;
   unsigned i, before = fails;
   memset(&d3d, 0, sizeof(d3d));
   d3d.dev = make_device(w, ex, D3DSWAPEFFECT_DISCARD);
   CHECK(d3d.dev != NULL, "contended device created");
   if (!d3d.dev)
      return;
   d3d.hw.enable = d3d.hw.shared = true;
   if (!retro_eventcount_init(&d3d.hw.turn_ec))
   {
      CHECK(false, "contended device eventcount created");
      IDirect3DDevice9_Release(d3d.dev);
      return;
   }
   for (i = 0; i < 32; i++)
   {
      turn_test_t t;
      HANDLE frontend, core;
      memset(&t, 0, sizeof(t));
      t.video = &d3d;
      t.acquired = CreateEvent(NULL, FALSE, FALSE, NULL);
      t.release = CreateEvent(NULL, FALSE, FALSE, NULL);
      if (!t.acquired || !t.release)
         ExitProcess(1);
      d3d9_hw_lock_context(&d3d);
      d3d9_hw_lock_context(&d3d);
      CHECK(SUCCEEDED(IDirect3DDevice9_SetRenderState(d3d.dev,
                  D3DRS_CULLMODE, D3DCULL_CW)), "core sets its device state");
      frontend = CreateThread(NULL, 0, frontend_turn, &t, 0, NULL);
      if (!frontend)
         ExitProcess(1);
      test_wait_registered(&d3d);
      CHECK((retro_atomic_load_acquire_int(&d3d.hw.turn)
               & D3D9_HW_TURN_WAITING) != 0,
            "frontend registers priority behind core");
      d3d9_hw_unlock_context(&d3d);
      CHECK((retro_atomic_load_acquire_int(&d3d.hw.turn)
               & D3D9_HW_TURN_CORE) != 0,
            "recursive unlock keeps waiting frontend excluded");
      d3d9_hw_unlock_context(&d3d);
      core = CreateThread(NULL, 0, core_turn, &t, 0, NULL);
      if (!core)
         ExitProcess(1);
      test_wait(t.acquired);
      test_wait_registered(&d3d);
      CHECK(!retro_atomic_load_acquire_int(&t.core_acquired),
            "core waits while frontend owns the device");
      SetEvent(t.release);
      test_wait(frontend);
      test_wait(core);
      CHECK(SUCCEEDED(t.frontend_result) && SUCCEEDED(t.core_result)
            && t.core_state == D3DCULL_NONE && t.core_used,
            "waiting core sees frontend state and invalidation");
      CHECK(!retro_atomic_load_acquire_int(&d3d.hw.turn)
            && !retro_atomic_load_acquire_int(&d3d.hw.turn_ec.waiters)
            && !d3d.hw.core_depth && !d3d.hw.fe_depth,
            "contended round retires all owners and waiters");
      CloseHandle(frontend);
      CloseHandle(core);
      CloseHandle(t.acquired);
      CloseHandle(t.release);
   }
   retro_eventcount_free(&d3d.hw.turn_ec);
   IDirect3DDevice9_Release(d3d.dev);
   printf("%s contention: %u rounds, %u failures\n",
         ex ? "D3D9Ex" : "D3D9", i, fails - before);
}

typedef struct ring_test
{
   thread_video_t *video;
   int published;
   unsigned taken_back;
} ring_test_t;

static DWORD WINAPI publish_ring(void *data)
{
   ring_test_t *t = (ring_test_t*)data;
   t->published = video_thread_hw_publish(t->video, &t->taken_back);
   return 0;
}

static void ring_run(HWND w, bool ex, bool dupe)
{
   static thread_video_t thr;
   static d3d9_video_t d3d;
   video_poke_interface_t poke;
   LPDIRECT3DTEXTURE9 textures[VIDEO_THREAD_HW_RING];
   hw_ring_t *ring;
   ring_test_t t;
   HANDLE producer;
   unsigned i;
   DWORD start;

   memset(&thr, 0, sizeof(thr));
   memset(&d3d, 0, sizeof(d3d));
   memset(&poke, 0, sizeof(poke));
   d3d.dev = make_device(w, ex, D3DSWAPEFFECT_DISCARD);
   CHECK(d3d.dev != NULL, "ring device created");
   if (!d3d.dev)
      return;
   d3d.hw.enable = true;
   poke.hw_ring_install = d3d9_hw_ring_install;
   poke.hw_ring_fence_new = hw_fence_issued_new;
   poke.hw_ring_fence_free = hw_fence_issued_free;
   poke.hw_ring_fence_signal = hw_fence_issued_signal;
   poke.hw_ring_fence_wait = hw_fence_issued_wait;
   thr.poke = &poke;
   thr.driver_data = &d3d;
   if (!retro_eventcount_init(&thr.frame.ring) || !hw_ring_setup(&thr, &ring))
      ExitProcess(1);
   ring->api = HW_API_D3D9;
   for (i = 0; i < VIDEO_THREAD_HW_RING; i++)
   {
      textures[i] = NULL;
      if (FAILED(IDirect3DDevice9_CreateTexture(d3d.dev, 32 + i * 8, 16, 1,
                  D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                  &textures[i], NULL)))
         ExitProcess(1);
      ring->index = i;
      hw_d3d9_set_texture(&thr, textures[i]);
   }
   thr.frame.slot[0].hw_slot = dupe ? -1 : 0;
   thr.frame.slot[0].dupe = dupe;
   thr.frame.slot[1].hw_slot = 1;
   if (dupe)
   {
      video_thread_hw_note_claim(&thr, 0);
      video_thread_hw_after_frame(&thr, 0);
   }
   retro_atomic_store_release_int(&thr.frame.state, VIDEO_THREAD_RING_MAKE(0, 2, false));
   memset(&t, 0, sizeof(t));
   t.video = &thr;
   producer = CreateThread(NULL, 0, publish_ring, &t, 0, NULL);
   if (!producer)
      ExitProcess(1);
   start = GetTickCount();
   while (!retro_atomic_load_acquire_int(&thr.frame.ring.waiters))
   {
      if (GetTickCount() - start >= 5000)
         ExitProcess(1);
      Sleep(1);
   }
   CHECK(WaitForSingleObject(producer, 0) == WAIT_TIMEOUT,
         "full frame ring prevents hardware slot reuse");
   video_thread_hw_note_claim(&thr, 0);
   video_thread_hw_before_frame(&thr, 0, false);
   CHECK(d3d.hw.ring_tex == textures[0], "claimed frame installs its own texture");
   d3d9_hw_take_texture(&d3d, d3d.hw.ring_tex);
   video_thread_hw_after_frame(&thr, 0);
   retro_atomic_store_release_int(&thr.frame.state, VIDEO_THREAD_RING_MAKE(1, 1, true));
   retro_eventcount_notify(&thr.frame.ring);
   CHECK(WaitForSingleObject(producer, dupe ? 60 : 20) == WAIT_TIMEOUT,
         "claimed frame still prevents reuse despite a signalled fence");
   retro_atomic_store_release_int(&thr.frame.state, VIDEO_THREAD_RING_MAKE(1, 1, false));
   retro_eventcount_notify(&thr.frame.ring);
   test_wait(producer);
   CloseHandle(producer);
   CHECK(t.published == VIDEO_THREAD_HW_RING - 1 && !t.taken_back
         && hw_d3d9_get_sync_index(&thr) == 0,
         "producer resumes on the retired slot without dropping a frame");

   /* The resumed producer fills the freed frame-queue entry. */
   thr.frame.slot[0].hw_slot = t.published;
   thr.frame.slot[0].dupe = false;
   retro_atomic_store_release_int(&thr.frame.state, VIDEO_THREAD_RING_MAKE(1, 2, false));
   CHECK(video_thread_hw_holds_frame(&thr), "queued teardown retains frame identity");
   for (i = 1; i < VIDEO_THREAD_HW_RING; i++)
   {
      video_thread_hw_note_claim(&thr, i);
      video_thread_hw_before_frame(&thr, i, false);
      CHECK(d3d.hw.ring_tex == textures[i], "drain installs each queued texture");
      d3d9_hw_take_texture(&d3d, d3d.hw.ring_tex);
      video_thread_hw_after_frame(&thr, i);
   }
   retro_atomic_store_release_int(&thr.frame.state, VIDEO_THREAD_RING_MAKE(1, 0, false));
   d3d9_invalidate_hw_render_cache(&d3d);
   video_thread_hw_forget(&thr);
   CHECK(!video_thread_hw_holds_frame(&thr) && !d3d.hw.tex && !d3d.hw.ring_tex,
         "drained teardown clears cached and borrowed textures");
   video_thread_hw_free(&thr);
   CHECK(!thr.frame.hw_ring, "teardown releases the hardware ring and fences");
   for (i = 0; i < VIDEO_THREAD_HW_RING; i++)
      CHECK(IDirect3DTexture9_Release(textures[i]) == 0,
            "core texture has no outstanding frontend reference");
   retro_eventcount_free(&thr.frame.ring);
   IDirect3DDevice9_Release(d3d.dev);
}

/* A render target's top level, TEX_W x TEX_H, into @out */
static bool read_target(LPDIRECT3DDEVICE9 dev, LPDIRECT3DTEXTURE9 rt,
      uint32_t *out)
{
   D3DLOCKED_RECT lr;
   unsigned y;
   bool ok                  = false;
   LPDIRECT3DTEXTURE9 sys   = NULL;
   LPDIRECT3DSURFACE9 s_rt  = NULL, s_sys = NULL;
   if (FAILED(IDirect3DDevice9_CreateTexture(dev, TEX_W, TEX_H, 1, 0,
               D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL)))
      return false;
   IDirect3DTexture9_GetSurfaceLevel(rt, 0, &s_rt);
   IDirect3DTexture9_GetSurfaceLevel(sys, 0, &s_sys);
   if (     SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(dev, s_rt, s_sys))
         && SUCCEEDED(IDirect3DTexture9_LockRect(sys, 0, &lr, NULL,
               D3DLOCK_READONLY)))
   {
      for (y = 0; y < TEX_H; y++)
         memcpy(out + y * TEX_W, (uint8_t*)lr.pBits + y * lr.Pitch,
               TEX_W * 4);
      IDirect3DTexture9_UnlockRect(sys, 0);
      ok = true;
   }
   IDirect3DSurface9_Release(s_rt);
   IDirect3DSurface9_Release(s_sys);
   IDirect3DTexture9_Release(sys);
   return ok;
}

/* @rt holds frame 1's @v at its corner and black past it */
static bool target_holds(LPDIRECT3DDEVICE9 dev, LPDIRECT3DTEXTURE9 rt,
      const struct retro_video_view *v)
{
   static uint32_t buf[TEX_W * TEX_H];
   unsigned x, y;
   if (!read_target(dev, rt, buf))
      return false;
   for (y = 0; y < TEX_H; y++)
      for (x = 0; x < TEX_W; x++)
      {
         uint32_t got = buf[y * TEX_W + x] & 0xffffff;
         if (x < v->width && y < v->height
               ? got != px(1, v->x + x, v->y + y) : got != 0)
            return false;
      }
   return true;
}

/* A hardware frame's view copied out of the core's render target into
 * a preset chain's, d3d9_hlsl_views_hw_copy: its texels as they are at
 * the corner, black past them, however large the view the slot held */
static void views_hw_copy_run(HWND w, bool ex)
{
   static uint8_t frame[TEX_W * 4 * TEX_H];
   struct retro_video_view big, small;
   LPDIRECT3DDEVICE9 dev   = make_device(w, ex, D3DSWAPEFFECT_DISCARD);
   LPDIRECT3DTEXTURE9 core = NULL, slot = NULL, sys = NULL;
   LPDIRECT3DSURFACE9 s_sys = NULL, s_core = NULL;
   hlsl_renderchain_t *c   = (hlsl_renderchain_t*)calloc(1, sizeof(*c));
   D3DLOCKED_RECT lr;
   unsigned y;

   printf("%s: a hardware frame's views into a preset's chain\n",
         ex ? "D3D9Ex" : "D3D9");
   if (!dev || !c)
   {
      CHECK(false, "views copy device created");
      free(c);
      return;
   }
   write_frame(frame, TEX_W * 4, 1, TEX_W, TEX_H);
   CHECK(     SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, TEX_W, TEX_H, 1,
                  D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                  &core, NULL))
         && SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, TEX_W, TEX_H, 1,
                  D3DUSAGE_RENDERTARGET, D3DFMT_X8R8G8B8, D3DPOOL_DEFAULT,
                  &slot, NULL))
         && SUCCEEDED(IDirect3DDevice9_CreateTexture(dev, TEX_W, TEX_H, 1,
                  0, D3DFMT_X8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, NULL)),
         "the core's and the chain's render targets");
   if (core && slot && sys
         && SUCCEEDED(IDirect3DTexture9_LockRect(sys, 0, &lr, NULL, 0)))
   {
      for (y = 0; y < TEX_H; y++)
         memcpy((uint8_t*)lr.pBits + y * lr.Pitch, frame + y * TEX_W * 4,
               TEX_W * 4);
      IDirect3DTexture9_UnlockRect(sys, 0);
      IDirect3DTexture9_GetSurfaceLevel(sys, 0, &s_sys);
      IDirect3DTexture9_GetSurfaceLevel(core, 0, &s_core);
      IDirect3DDevice9_UpdateSurface(dev, s_sys, NULL, s_core, NULL);
      IDirect3DSurface9_Release(s_sys);
      IDirect3DSurface9_Release(s_core);

      c->chain.dev         = dev;
      c->chain.prev.tex[0] = slot;
      memset(&big, 0, sizeof(big));
      big.x       = 40;
      big.y       = 24;
      big.width   = 100;
      big.height  = 60;
      small       = big;
      small.x     = 8;
      small.y     = 4;
      small.width = 50;
      small.height = 30;
      c->chain.prev.last_dims[0] = 0;
      CHECK(d3d9_hlsl_views_hw_copy(c, core, &big)
            && target_holds(dev, slot, &big),
            "a view copied texel for texel, black past it");
      /* The first pass makes the slot's vertices for the view's size
       * when it differs from last_dims: a copy setting it would leave
       * them unmade */
      CHECK(c->chain.prev.last_dims[0] == 0,
            "the slot's size is left to the first pass");
      CHECK(d3d9_hlsl_views_hw_copy(c, core, &small)
            && target_holds(dev, slot, &small),
            "a smaller view after it leaves black past it");
      CHECK(d3d9_hlsl_views_hw_copy(c, core, &small)
            && target_holds(dev, slot, &small),
            "and again the same");
      c->chain.prev.tex[0] = NULL;
   }
   if (sys)
      IDirect3DTexture9_Release(sys);
   if (slot)
      IDirect3DTexture9_Release(slot);
   if (core)
      IDirect3DTexture9_Release(core);
   free(c);
   IDirect3DDevice9_Release(dev);
}

int main(void)
{
   HWND w = CreateWindowA("STATIC", "d3d9_ex_test", WS_OVERLAPPEDWINDOW,
         0, 0, 64, 64, NULL, NULL, NULL, NULL);
   if (!w)
   {
      printf("[FAIL] no window\n");
      return 1;
   }
   run(w, false);
   run(w, true);
   present_run(w);
   layout_run();
   recursive_run();
   unbind_run(w, false, false);
   unbind_run(w, true, false);
   unbind_run(w, false, true);
   unbind_run(w, true, true);
   dead_run(w);
   size_run(false);
   size_run(true);
   lifetime_run(w, false);
   lifetime_run(w, true);
   contention_run(w, false);
   contention_run(w, true);
   outside_frame_run(w, false);
   outside_frame_run(w, true);
   ring_run(w, false, false);
   ring_run(w, true, false);
   ring_run(w, false, true);
   ring_run(w, true, true);
   views_hw_copy_run(w, false);
   views_hw_copy_run(w, true);
   DestroyWindow(w);
   return fails ? 1 : 0;
}
