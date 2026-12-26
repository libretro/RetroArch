/*  RetroArch - A frontend for libretro.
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

#define CINTERFACE

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

/* For Xbox we will just link statically
 * to Direct3D libraries instead. */

#if !defined(_XBOX) && defined(HAVE_DYLIB)
#define HAVE_DYNAMIC_D3D
#endif

#ifdef HAVE_DYNAMIC_D3D
#include <dynamic/dylib.h>
#endif
#include <stdlib.h>

#include <string/stdstring.h>

#include "../../verbosity.h"

#include "d3d9_common.h"

#ifdef _XBOX
#include <xgraphics.h>

#include "../../configuration.h"
#endif

#include "win32_common.h"

#define FS_PRESENTINTERVAL(pp) ((pp)->PresentationInterval)

/* TODO/FIXME - static globals */
#ifdef HAVE_DYNAMIC_D3D
static dylib_t g_d3d9_dll;
static bool d3d9_dylib_initialized = false;
#endif

typedef IDirect3D9 *(__stdcall *D3D9Create_t)(UINT);
static D3D9Create_t D3D9Create;
#ifdef HAVE_DYNAMIC_D3D
/* Direct3D9Ex, from Vista on: resolved where there is one, and the
 * devices made without it otherwise */
typedef HRESULT (__stdcall *D3D9CreateEx_t)(UINT, IDirect3D9**);
static D3D9CreateEx_t D3D9CreateEx;
#endif
/* Whether the object d3d9_create last made is Direct3D9Ex's */
static bool d3d9_object_ex;

void *d3d9_create(void)
{
#ifdef _XBOX
   UINT ver = 0;
#else
   UINT ver = 31;
#endif
#ifdef HAVE_DYNAMIC_D3D
   /* RETROARCH_D3D9EX=0 keeps the devices of a system without it, so
    * that path stays tested where Ex is there */
   const char *want = getenv("RETROARCH_D3D9EX");
   if (D3D9CreateEx && !(want && want[0] == '0'))
   {
      IDirect3D9 *obj = NULL;
      if (SUCCEEDED(D3D9CreateEx(32, &obj)) && obj)
      {
         d3d9_object_ex = true;
         return obj;
      }
   }
#endif
   d3d9_object_ex = false;
   return D3D9Create(ver);
}

bool d3d9_initialize_symbols(enum gfx_ctx_api api)
{
#ifdef HAVE_DYNAMIC_D3D
   if (d3d9_dylib_initialized)
      return true;
#if defined(DEBUG) || defined(_DEBUG)
   if (!(g_d3d9_dll  = dylib_load("d3d9d.dll")))
#endif
   if (!(g_d3d9_dll  = dylib_load("d3d9.dll")))
   {
      /* On a system where the D3D9 user-mode runtime is missing, the
       * caller would otherwise see only the generic "Cannot open video
       * driver" message. Surface the real cause here. */
      RARCH_ERR("[D3D9] Failed to load d3d9.dll: %s\n",
            dylib_error() ? dylib_error() : "(no error reported)");
      RARCH_ERR("[D3D9] The DirectX 9 runtime is not present on this "
            "system. Install it or pick a different video driver.\n");
      return false;
   }
   if (!(D3D9Create = (D3D9Create_t)dylib_proc(g_d3d9_dll, "Direct3DCreate9")))
      RARCH_ERR("[D3D9] d3d9.dll does not export Direct3DCreate9: %s\n",
            dylib_error() ? dylib_error() : "(no error reported)");
   D3D9CreateEx = (D3D9CreateEx_t)dylib_proc(g_d3d9_dll, "Direct3DCreate9Ex");
#else
   D3D9Create                 = Direct3DCreate9;
#endif

   if (!D3D9Create)
   {
      d3d9_deinitialize_symbols();
      return false;
   }

#ifdef HAVE_DYNAMIC_D3D
   d3d9_dylib_initialized = true;
#endif

   return true;
}

void d3d9_deinitialize_symbols(void)
{
#ifdef HAVE_DYNAMIC_D3D
   if (g_d3d9_dll)
      dylib_close(g_d3d9_dll);
   g_d3d9_dll         = NULL;
   D3D9CreateEx       = NULL;

   d3d9_dylib_initialized = false;
#endif
}

static bool d3d9_create_device_internal(
      void *data,
      D3DPRESENT_PARAMETERS *d3dpp,
      void *_d3d,
      HWND focus_window,
      unsigned cur_mon_id,
      DWORD behavior_flags)
{
   LPDIRECT3D9       d3d = (LPDIRECT3D9)_d3d;
   LPDIRECT3DDEVICE9 dev = (LPDIRECT3DDEVICE9)data;
#ifdef HAVE_DYNAMIC_D3D
   if (dev && d3d9_object_ex)
   {
      /* A full screen of its own is given its mode; a window none */
      d3d9_display_mode_ex_t mode;
      mode.Size             = sizeof(mode);
      mode.Width            = d3dpp->BackBufferWidth;
      mode.Height           = d3dpp->BackBufferHeight;
      mode.RefreshRate      = d3dpp->FullScreen_RefreshRateInHz;
      mode.Format           = d3dpp->BackBufferFormat;
      mode.ScanLineOrdering = 1; /* D3DSCANLINEORDERING_PROGRESSIVE */
      if (SUCCEEDED(((d3d9_ex_vtbl_t*)d3d->lpVtbl)->CreateDeviceEx(d3d,
                  cur_mon_id, D3DDEVTYPE_HAL, focus_window,
                  behavior_flags | (d3dpp->SwapEffect == D3D9_SWAPEFFECT_FLIPEX
                     ? D3D9_CREATE_ENABLE_PRESENTSTATS : 0), d3dpp,
                  d3dpp->Windowed ? NULL : &mode,
                  (IDirect3DDevice9**)dev)))
         return true;
      /* The flip model is not a reason to go without a device: the
       * swap effect of before, then */
      if (d3dpp->SwapEffect == D3D9_SWAPEFFECT_FLIPEX)
      {
         RARCH_WARN("[D3D9] No device presenting in the flip model, "
               "presenting with the discard swap effect.\n");
         d3dpp->SwapEffect = D3DSWAPEFFECT_DISCARD;
         if (SUCCEEDED(((d3d9_ex_vtbl_t*)d3d->lpVtbl)->CreateDeviceEx(d3d,
                     cur_mon_id, D3DDEVTYPE_HAL, focus_window,
                     behavior_flags, d3dpp,
                     d3dpp->Windowed ? NULL : &mode,
                     (IDirect3DDevice9**)dev)))
            return true;
      }
      /* and the device of a system without Ex if that will not do */
   }
#endif
   return (dev &&
         SUCCEEDED(IDirect3D9_CreateDevice(d3d,
               cur_mon_id,
               D3DDEVTYPE_HAL,
               focus_window,
               behavior_flags,
               d3dpp,
               (IDirect3DDevice9**)dev)));
}

bool d3d9_create_device(void *dev,
      void *d3dpp,
      void *d3d,
      HWND focus_window,
      unsigned cur_mon_id)
{
   /* Tried once each way, not retried on a clock: what fails here
    * (no HAL device, parameters the adapter refuses, a remote session)
    * fails the same way again, and the one passing state, a device
    * lost behind the secure desktop, is not one an Ex device has.
    * Failing now lets the frontend fall back to another driver. */
   if (     d3d9_create_device_internal(dev,
               (D3DPRESENT_PARAMETERS*)d3dpp, d3d, focus_window,
               cur_mon_id, D3DCREATE_HARDWARE_VERTEXPROCESSING)
         || d3d9_create_device_internal(dev,
               (D3DPRESENT_PARAMETERS*)d3dpp, d3d, focus_window,
               cur_mon_id, D3DCREATE_SOFTWARE_VERTEXPROCESSING))
   {
      RARCH_LOG("[D3D9] %s device.\n",
            d3d9_dev_is_ex(*(LPDIRECT3DDEVICE9*)dev)
            ? "Direct3D9Ex" : "Direct3D 9");
      return true;
   }
   RARCH_ERR("[D3D9] Could not create device.\n");
   return false;
}

bool d3d9_reset(void *data, void *d3dpp)
{
   LPDIRECT3DDEVICE9 dev = (LPDIRECT3DDEVICE9)data;
   if (dev)
   {
      const char *err = NULL;
      if (IDirect3DDevice9_Reset(dev, (D3DPRESENT_PARAMETERS*)d3dpp) == D3D_OK)
         return true;
#ifndef _XBOX
      RARCH_WARN("[D3D] Attempting to recover from dead state...\n");
      /* Try to recreate the device completely. */
      switch (IDirect3DDevice9_TestCooperativeLevel(dev))
      {
         case D3DERR_DEVICELOST:
            err = "DEVICELOST";
            break;

         case D3DERR_DEVICENOTRESET:
            err = "DEVICENOTRESET";
            break;

         case D3DERR_DRIVERINTERNALERROR:
            err = "DRIVERINTERNALERROR";
            break;

         default:
            err = "Unknown";
      }
      RARCH_WARN("[D3D] Recovering from dead state: (%s).\n", err);
#endif
   }
   return false;
}

#ifdef _XBOX
static bool d3d9_is_windowed_enable(bool info_fullscreen)
{
   return false;
}

static D3DFORMAT d3d9_get_color_format_backbuffer(bool rgb32)
{
   if (rgb32)
      return D3DFMT_X8R8G8B8;
   return D3D9_RGB565_FORMAT;
}

static void d3d9_get_video_size(d3d9_video_t *d3d,
      unsigned *dims)
{
   XVIDEO_MODE video_mode;

   XGetVideoMode(&video_mode);

   *dims = VIDEO_SCALE_PACK(video_mode.dwDisplayWidth,
         video_mode.dwDisplayHeight);

   if (video_mode.fIsHiDef)
      *dims = VIDEO_SCALE_PACK(1280, 720);
   else
      *dims = VIDEO_SCALE_PACK(640, 480);

   d3d->widescreen_mode         = video_mode.fIsWideScreen;
}

static D3DFORMAT d3d9_get_color_format_front_buffer(void)
{
   return D3DFMT_LE_X8R8G8B8;
}
#else
static bool d3d9_is_windowed_enable(bool info_fullscreen)
{
   settings_t *settings = config_get_ptr();
   if (!info_fullscreen)
      return true;
   if (settings)
      return settings->bools.video_windowed_fullscreen;
   return false;
}

static D3DFORMAT d3d9_get_color_format_backbuffer(
      LPDIRECT3D9 d3d9, bool rgb32, bool windowed)
{
   if (windowed)
   {
      D3DDISPLAYMODE display_mode;
      if (IDirect3D9_GetAdapterDisplayMode(d3d9, 0, &display_mode))
         return display_mode.Format;
   }
   return D3DFMT_X8R8G8B8;
}
#endif

void d3d9_make_d3dpp(d3d9_video_t *d3d,
      const video_info_t *info, void *_d3dpp)
{
   D3DPRESENT_PARAMETERS *d3dpp   = (D3DPRESENT_PARAMETERS*)_d3dpp;
#ifdef _XBOX
   settings_t *settings           = config_get_ptr();
   int gamma_enable               = settings->uints.video_gamma;
#endif
   bool windowed_enable           = d3d9_is_windowed_enable(info->fullscreen);

   memset(d3dpp, 0, sizeof(*d3dpp));

   d3dpp->Windowed                = windowed_enable;
   FS_PRESENTINTERVAL(d3dpp)      = D3DPRESENT_INTERVAL_IMMEDIATE;

   if (info->vsync)
   {
      settings_t *settings         = config_get_ptr();
      unsigned video_swap_interval = runloop_get_video_swap_interval(
            settings->uints.video_swap_interval);

      /* Four is the largest interval the presentation parameter can
       * carry, so anything above it presents at four. */
      switch (video_swap_interval)
      {
         case 1:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_ONE;
            break;
         case 2:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_TWO;
            break;
         case 3:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_THREE;
            break;
         default:
         case 4:
            FS_PRESENTINTERVAL(d3dpp) = D3DPRESENT_INTERVAL_FOUR;
            break;
      }
   }

   d3dpp->SwapEffect              = D3DSWAPEFFECT_DISCARD;
   d3dpp->BackBufferCount         = 2;
#ifndef _XBOX
   /* A window of a Direct3D9Ex device presents through the flip model
    * when asked to: the compositor takes its buffers as they are,
    * instead of a copy of each. Only a window, and only Ex, has it. */
   if (windowed_enable && d3d9_object_ex)
   {
      settings_t *settings        = config_get_ptr();
      if (settings && settings->bools.video_d3d9ex_present)
         d3dpp->SwapEffect        = D3D9_SWAPEFFECT_FLIPEX;
   }
#endif

#ifdef _XBOX
   d3dpp->BackBufferFormat        = d3d9_get_color_format_backbuffer(
         info->rgb32);
   d3dpp->FrontBufferFormat       = d3d9_get_color_format_front_buffer();

   if (gamma_enable)
   {
      d3dpp->BackBufferFormat     = (D3DFORMAT)MAKESRGBFMT(
            d3dpp->BackBufferFormat);
      d3dpp->FrontBufferFormat    = (D3DFORMAT)MAKESRGBFMT(
            d3dpp->FrontBufferFormat);
   }
#else
   d3dpp->BackBufferFormat        = d3d9_get_color_format_backbuffer(
         d3d->d3d9, info->rgb32, windowed_enable);
   d3dpp->hDeviceWindow           = win32_get_window();
#endif

   if (!windowed_enable)
   {
#ifdef _XBOX
      /* Xbox: query the actual display size, publish it to video_st
       * and track it in d3d->vp.full_dims so subsequent read sites
       * can pull from the local field instead of locking video_st. */
      unsigned dims = 0;
      d3d9_get_video_size(d3d, &dims);
      video_driver_set_output_dims(dims);
      d3d->vp.full_dims       = dims;
      d3dpp->BackBufferWidth  = VIDEO_SCALE_W(dims);
      d3dpp->BackBufferHeight = VIDEO_SCALE_H(dims);
#else
      /* Non-Xbox: by the time make_d3dpp runs, d3d9_*_init_internal
       * has already published the size and written d3d->vp.full_dims;
       * read from there. */
      d3dpp->BackBufferWidth  = VIDEO_SCALE_W(d3d->vp.full_dims);
      d3dpp->BackBufferHeight = VIDEO_SCALE_H(d3d->vp.full_dims);
#endif
   }

#ifdef _XBOX
   d3dpp->MultiSampleType         = D3DMULTISAMPLE_NONE;
   d3dpp->EnableAutoDepthStencil  = FALSE;
   if (!d3d->widescreen_mode)
      d3dpp->Flags |= D3DPRESENTFLAG_NO_LETTERBOX;
   d3dpp->MultiSampleQuality      = 0;
#endif
}

void d3d9_present_init(d3d9_video_t *d3d, bool vsync)
{
#ifndef _XBOX
   D3DPRESENT_PARAMETERS pp;
   const d3d9_dev_ex_vtbl_t *vt = NULL;
   IDirect3DSwapChain9 *chain   = NULL;
   settings_t *settings         = config_get_ptr();
   void *ex                     = NULL;
   bool flip                    = false;
   int opt_latency              = 0;
   UINT max_latency             = 1;
   UINT cur_latency             = 0;

   d3d->dev_ex                  = NULL;
   d3d->chain_ex                = NULL;
   d3d->present_wait            = 0;
   d3d->wait_for_vblank         = 0;
   d3d->present_shown           = false;

   if (     !settings
         || !settings->bools.video_d3d9ex_present
         || !d3d->dev
         || FAILED(IDirect3DDevice9_QueryInterface(d3d->dev,
               &d3d9_iid_device_ex, &ex))
         || !ex)
      return;
   /* The device holds its own interface for as long as it lives */
   ((IUnknown*)ex)->lpVtbl->Release((IUnknown*)ex);
   d3d->dev_ex = (LPDIRECT3DDEVICE9)ex;
   vt          = (const d3d9_dev_ex_vtbl_t*)d3d->dev_ex->lpVtbl;

   if (SUCCEEDED(IDirect3DDevice9_GetSwapChain(d3d->dev, 0, &chain))
         && chain)
   {
      void *chain_ex = NULL;
      if (SUCCEEDED(IDirect3DSwapChain9_GetPresentParameters(chain, &pp)))
         flip = (pp.SwapEffect == D3D9_SWAPEFFECT_FLIPEX);
      /* Its present statistics, for d3d9_last_present_time; the
       * device holds its swap chain as it holds itself */
      if (SUCCEEDED(IDirect3DSwapChain9_QueryInterface(chain,
                  &d3d9_iid_swap_chain_ex, &chain_ex)) && chain_ex)
      {
         ((IUnknown*)chain_ex)->lpVtbl->Release((IUnknown*)chain_ex);
         d3d->chain_ex = (LPDIRECT3DSWAPCHAIN9)chain_ex;
      }
      IDirect3DSwapChain9_Release(chain);
   }
   RARCH_LOG("[D3D9] Presenting %s.\n", flip
         ? "through the flip model" : "with the discard swap effect");

   /* The frame latency, as Direct3D 11 takes it */
   if (!vsync || !settings->bools.video_waitable_swapchains)
      return;
   opt_latency = settings->ints.video_max_frame_latency;
   if (opt_latency < 1)
      d3d->wait_for_vblank = (!opt_latency) ? 1 : -1;
   else
      max_latency          = (UINT)opt_latency;
   /* Waiting before Present wants a Present that does not wait
    * itself, which only the flip model makes */
   if (d3d->wait_for_vblank < 0 && !flip)
      d3d->wait_for_vblank = 1;

   vt->SetMaximumFrameLatency(d3d->dev_ex, max_latency);
   vt->GetMaximumFrameLatency(d3d->dev_ex, &cur_latency);
   if (d3d->wait_for_vblank && FAILED(vt->WaitForVBlank(d3d->dev_ex, 0)))
   {
      RARCH_WARN("[D3D9] The device cannot wait for the display; "
            "frames do not wait beside Present.\n");
      d3d->wait_for_vblank = 0;
   }
   RARCH_LOG("[D3D9] Requesting %u maximum frame latency, using %u%s.\n",
         max_latency, cur_latency,
         (d3d->wait_for_vblank < 0) ? " with WaitForVBlank before Present"
         : (d3d->wait_for_vblank > 0) ? " with WaitForVBlank after Present"
         : "");
#else
   (void)vsync;
   d3d->dev_ex          = NULL;
   d3d->chain_ex        = NULL;
   d3d->present_wait    = 0;
   d3d->wait_for_vblank = 0;
   d3d->present_shown   = false;
#endif
}

retro_time_t d3d9_last_present_time(d3d9_video_t *d3d)
{
#ifndef _XBOX
   static LARGE_INTEGER freq;
   d3d9_present_stats_t stats;
   UINT last = 0;
   if (d3d)
   {
      /* Only while the statistics describe that present: one made at
       * once, on no vblank, leaves them at the last that was */
      if (d3d->chain_ex)
      {
         const d3d9_chain_ex_vtbl_t *vt =
            (const d3d9_chain_ex_vtbl_t*)d3d->chain_ex->lpVtbl;
         stats.PresentCount         = 0;
         stats.PresentRefreshCount  = 0;
         stats.SyncRefreshCount     = 0;
         stats.SyncQPCTime.QuadPart = 0;
         stats.SyncGPUTime.QuadPart = 0;
         if (     SUCCEEDED(vt->GetPresentStats(d3d->chain_ex, &stats))
               && SUCCEEDED(vt->GetLastPresentCount(d3d->chain_ex, &last))
               && stats.PresentCount == last
               && stats.SyncQPCTime.QuadPart
               && (freq.QuadPart || QueryPerformanceFrequency(&freq)))
            return (retro_time_t)(
                  stats.SyncQPCTime.QuadPart / freq.QuadPart * 1000000
                  + stats.SyncQPCTime.QuadPart % freq.QuadPart * 1000000
                  / freq.QuadPart);
      }
#ifndef __WINRT__
      return win32_dwm_last_vblank_time();
#endif
   }
#endif
   return 0;
}

/* --- GPU-native BCn compressed-texture upload (shared by d3d9cg/d3d9hlsl) --- */
/* Direct3D 9 samples DXT1/DXT3/DXT5 == BC1/BC2/BC3; nothing above BC3
 * exists in D3D9 (BC7 is a D3D11 format). */
static D3DFORMAT d3d9_bc_to_d3dfmt(enum texture_gpu_format fmt)
{
   switch (fmt)
   {
      case TEXTURE_GPU_FORMAT_BC1: return D3DFMT_DXT1;
      case TEXTURE_GPU_FORMAT_BC2: return D3DFMT_DXT3;
      case TEXTURE_GPU_FORMAT_BC3: return D3DFMT_DXT5;
      default:                     break;
   }
   return D3DFMT_UNKNOWN;
}

bool d3d9_supports_texture_format(void *data, enum texture_gpu_format fmt)
{
   d3d9_video_t *d3d = (d3d9_video_t*)data;
   D3DFORMAT      f  = d3d9_bc_to_d3dfmt(fmt);
   if (!d3d || !d3d->d3d9 || f == D3DFMT_UNKNOWN)
      return false;
   return SUCCEEDED(IDirect3D9_CheckDeviceFormat(d3d->d3d9,
         D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
         0, D3DRTYPE_TEXTURE, f));
}

uintptr_t d3d9_load_texture_compressed(void *data,
      const struct texture_compressed *tc, bool threaded,
      enum texture_filter_type filter_type)
{
   d3d9_video_t      *d3d   = (d3d9_video_t*)data;
   LPDIRECT3DTEXTURE9 tex   = NULL;
   void              *_tbuf = NULL;
   D3DFORMAT          f;
   unsigned           i;
   unsigned           block_bytes;

   /* Regular texture loads on this driver marshal to the video thread;
    * the compressed path does not yet, so under threading decline here
    * and let the CPU-decode fallback go through the marshalled path. */
   if (threaded)
      return 0;
   (void)filter_type; /* sampler filtering is a render state in D3D9 */

   if (!d3d || !d3d->dev || !tc || tc->num_mips == 0)
      return 0;
   if ((f = d3d9_bc_to_d3dfmt(tc->format)) == D3DFMT_UNKNOWN)
      return 0;
   block_bytes = (tc->format == TEXTURE_GPU_FORMAT_BC1) ? 8 : 16;

   if (FAILED(d3d9_tex_create(d3d->dev,
               tc->mips[0].width, tc->mips[0].height, tc->num_mips,
               0, f, (LPDIRECT3DTEXTURE9*)&_tbuf)))
      return 0;
   tex = (LPDIRECT3DTEXTURE9)_tbuf;

   for (i = 0; i < tc->num_mips; i++)
   {
      D3DLOCKED_RECT lr;
      if (SUCCEEDED(d3d9_tex_lock(tex, i, &lr, NULL, 0)))
      {
         unsigned       blocks_w  = (tc->mips[i].width  + 3) >> 2;
         unsigned       blocks_h  = (tc->mips[i].height + 3) >> 2;
         unsigned       row_bytes = blocks_w * block_bytes;
         const uint8_t *src       = (const uint8_t*)tc->mips[i].data;
         uint8_t       *dst       = (uint8_t*)lr.pBits;
         unsigned       r;
         /* lr.Pitch is the byte size of one row of 4x4 blocks and may be
          * padded, so copy row by row rather than in one shot. */
         for (r = 0; r < blocks_h; r++)
            memcpy(dst + r * lr.Pitch, src + r * row_bytes, row_bytes);
         d3d9_tex_unlock(tex, i, true);
      }
   }

   return (uintptr_t)tex;
}

#ifndef _XBOX
/* A frame on its way back from the GPU. GetRenderTargetData may wait for
 * the GPU to be done with its source, and the lock after it for the
 * transfer, so the frame's visible part is copied aside on the GPU first,
 * and an event says when each of the two is through. */
enum d3d9_copy_stage
{
   D3D9_COPY_NONE = 0,
   D3D9_COPY_ASIDE,    /* on its way into target */
   D3D9_COPY_FETCHED   /* on its way into rows, or there */
};

typedef struct
{
   LPDIRECT3DSURFACE9 target;   /* default pool */
   LPDIRECT3DQUERY9 query;
   LPDIRECT3DSURFACE9 rows;     /* system memory */
   D3DFORMAT format;
   unsigned dims;               /* what is visible of the viewport */
   enum d3d9_copy_stage stage;
} d3d9_copy_t;

static void d3d9_copy_drop_target(d3d9_copy_t *copy)
{
   if (copy->query)
      IDirect3DQuery9_Release(copy->query);
   if (copy->target)
      IDirect3DSurface9_Release(copy->target);
   copy->query  = NULL;
   copy->target = NULL;
}

static void d3d9_copy_free(d3d9_copy_t *copy)
{
   d3d9_copy_drop_target(copy);
   if (copy->rows)
      IDirect3DSurface9_Release(copy->rows);
   copy->rows  = NULL;
   copy->stage = D3D9_COPY_NONE;
}

/* The visible part of the back buffer, before Present */
static bool d3d9_copy_put(d3d9_video_t *d3d, d3d9_copy_t *copy)
{
   D3DSURFACE_DESC desc;
   RECT rect;
   unsigned width, height;
   LPDIRECT3DSURFACE9 back = NULL;
   LPDIRECT3DDEVICE9 dev   = d3d->dev;

   copy->stage             = D3D9_COPY_NONE;
   if (     FAILED(IDirect3DDevice9_GetBackBuffer(dev, 0, 0,
               D3DBACKBUFFER_TYPE_MONO, &back))
         || !back)
      return false;
   if (     FAILED(IDirect3DSurface9_GetDesc(back, &desc))
         || (  desc.Format != D3DFMT_X8R8G8B8
            && desc.Format != D3DFMT_A8R8G8B8))
      goto end;
   rect.left   = (LONG)MIN(d3d->out_vp.X, desc.Width);
   rect.top    = (LONG)MIN(d3d->out_vp.Y, desc.Height);
   rect.right  = (LONG)MIN(d3d->out_vp.X + d3d->out_vp.Width, desc.Width);
   rect.bottom = (LONG)MIN(d3d->out_vp.Y + d3d->out_vp.Height, desc.Height);
   width       = (unsigned)(rect.right - rect.left);
   height      = (unsigned)(rect.bottom - rect.top);
   if (!width || !height)
      goto end;
   if (     copy->dims != VIDEO_SCALE_PACK(width, height)
         || copy->format != desc.Format)
      d3d9_copy_free(copy);
   copy->dims   = VIDEO_SCALE_PACK(width, height);
   copy->format = desc.Format;
   if (     (  copy->rows
            || SUCCEEDED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev,
                  width, height, desc.Format, D3DPOOL_SYSTEMMEM,
                  &copy->rows, NULL)))
         && (  copy->target
            || SUCCEEDED(IDirect3DDevice9_CreateRenderTarget(dev,
                  width, height, desc.Format, D3DMULTISAMPLE_NONE, 0,
                  FALSE, &copy->target, NULL)))
         && (  copy->query
            || SUCCEEDED(IDirect3DDevice9_CreateQuery(dev,
                  D3DQUERYTYPE_EVENT, &copy->query)))
         && SUCCEEDED(IDirect3DDevice9_StretchRect(dev, back, &rect,
               copy->target, NULL, D3DTEXF_NONE))
         && SUCCEEDED(IDirect3DQuery9_Issue(copy->query, D3DISSUE_END)))
      copy->stage = D3D9_COPY_ASIDE;
end:
   IDirect3DSurface9_Release(back);
   return copy->stage != D3D9_COPY_NONE;
}

static bool d3d9_copy_passed(d3d9_copy_t *copy)
{
   return !copy->query || IDirect3DQuery9_GetData(copy->query, NULL, 0,
         D3DGETDATA_FLUSH) != S_FALSE;
}

static void d3d9_copy_fetch(LPDIRECT3DDEVICE9 dev, d3d9_copy_t *copy)
{
   if (FAILED(IDirect3DDevice9_GetRenderTargetData(dev, copy->target,
               copy->rows)))
   {
      RARCH_ERR("[D3D9] Frame could not be read back.\n");
      copy->stage = D3D9_COPY_NONE;
      return;
   }
   IDirect3DQuery9_Issue(copy->query, D3DISSUE_END);
   copy->stage = D3D9_COPY_FETCHED;
}

/* As far as it goes without waiting, or with @block to its end: whether
 * the rows are there. The stage is NONE once it failed. */
static bool d3d9_copy_step(LPDIRECT3DDEVICE9 dev, d3d9_copy_t *copy,
      bool block)
{
   if (copy->stage == D3D9_COPY_ASIDE && (block || d3d9_copy_passed(copy)))
      d3d9_copy_fetch(dev, copy);
   return copy->stage == D3D9_COPY_FETCHED
      && (block || d3d9_copy_passed(copy));
}

/* Before a reset: only the rows outlive it */
static void d3d9_copy_settle(LPDIRECT3DDEVICE9 dev, d3d9_copy_t *copy)
{
   if (copy->stage == D3D9_COPY_ASIDE)
      d3d9_copy_fetch(dev, copy);
   d3d9_copy_drop_target(copy);
}

/* A GPU recording's frames: one copied aside with each frame shown, and
 * each read gives the next of them, none left out. A read with no frame
 * shown since the last gives the last one again. */
#define D3D9_RECORD_SLOTS 6

typedef struct d3d9_record
{
   struct
   {
      d3d9_copy_t copy;
      unsigned vp_dims;
      unsigned serial;
      unsigned reads;           /* yet to be made of it */
   } slot[D3D9_RECORD_SLOTS];
   unsigned serial;
   unsigned behind;             /* the reads of all of them */
   int newest;                  /* -1 before the first */
   bool shown;                  /* a frame, since the last read */
   bool refused;                /* the device does not do this */
} d3d9_record_t;

void d3d9_record_free(d3d9_video_t *d3d)
{
   unsigned i;
   if (!d3d->read_record)
      return;
   for (i = 0; i < D3D9_RECORD_SLOTS; i++)
      d3d9_copy_free(&d3d->read_record->slot[i].copy);
   free(d3d->read_record);
   d3d->read_record = NULL;
}

static void d3d9_record_step(d3d9_video_t *d3d, d3d9_record_t *rec)
{
   unsigned i;
   for (i = 0; i < D3D9_RECORD_SLOTS; i++)
      if (rec->slot[i].copy.stage == D3D9_COPY_ASIDE)
         d3d9_copy_step(d3d->dev, &rec->slot[i].copy, false);
}

void d3d9_record_take(d3d9_video_t *d3d)
{
   int i;
   int slot           = -1;
   d3d9_record_t *rec = d3d->read_record;
   if (!rec)
   {
      if (!(rec = (d3d9_record_t*)calloc(1, sizeof(*rec))))
         return;
      rec->newest      = -1;
      d3d->read_record = rec;
   }
   if (rec->refused)
      return;
   d3d9_record_step(d3d, rec);
   /* Not read yet: this one is shown in its place */
   if (rec->shown)
      slot = rec->newest;
   else
      for (i = 0; i < D3D9_RECORD_SLOTS; i++)
      {
         if (rec->slot[i].reads || i == rec->newest)
            continue;
         /* One that has its surfaces before one that has not */
         if (slot < 0 || (rec->slot[i].copy.rows && !rec->slot[slot].copy.rows))
            slot = i;
      }
   if (slot < 0)
      return;
   if (!d3d9_copy_put(d3d, &rec->slot[slot].copy))
   {
      rec->refused = true;
      return;
   }
   rec->slot[slot].vp_dims = VIDEO_SCALE_PACK(d3d->out_vp.Width,
         d3d->out_vp.Height);
   if (!rec->shown)
   {
      rec->slot[slot].serial = rec->serial++;
      rec->slot[slot].reads  = 1;
      rec->behind++;
      rec->newest            = slot;
      rec->shown             = true;
   }
}

bool d3d9_record_read(d3d9_video_t *d3d, uint8_t *buffer, bool bgrx,
      bool *ret)
{
   D3DLOCKED_RECT lock;
   HRESULT hr;
   int i;
   int slot           = -1;
   bool block;
   d3d9_copy_t *copy;
   d3d9_record_t *rec = d3d->read_record;
   unsigned width     = d3d->out_vp.Width;
   unsigned height    = d3d->out_vp.Height;

   if (!rec || rec->refused)
      return false;
   *ret               = false;
   if (rec->newest < 0)
      return true;
   if (!rec->shown)
   {
      rec->slot[rec->newest].reads++;
      rec->behind++;
   }
   rec->shown         = false;
   d3d9_record_step(d3d, rec);
   for (i = 0; i < D3D9_RECORD_SLOTS; i++)
      if (     rec->slot[i].reads
            && (  slot < 0
               || (int)(rec->slot[i].serial - rec->slot[slot].serial) < 0))
         slot = i;
   copy               = &rec->slot[slot].copy;
   /* The GPU is this far behind: waited for, so that none is lost */
   block              = rec->behind >= D3D9_RECORD_SLOTS;
   if (!d3d9_copy_step(d3d->dev, copy, block))
   {
      if (copy->stage != D3D9_COPY_NONE)
         return true;
   }
   else
   {
      hr = IDirect3DSurface9_LockRect(copy->rows, &lock, NULL,
            D3DLOCK_READONLY | (block ? 0 : D3DLOCK_DONOTWAIT));
      if (hr == D3DERR_WASSTILLDRAWING)
         return true;
      if (SUCCEEDED(hr))
      {
         if (rec->slot[slot].vp_dims == VIDEO_SCALE_PACK(width, height))
            *ret = d3d_read_locked_pixels(buffer, lock.pBits, lock.Pitch,
                  VIDEO_SCALE_W(copy->dims), VIDEO_SCALE_H(copy->dims),
                  0, 0, width, height, true, bgrx);
         IDirect3DSurface9_UnlockRect(copy->rows);
      }
   }
   rec->slot[slot].reads--;
   rec->behind--;
   return true;
}

/* A screenshot under way */
typedef struct d3d9_screenshot
{
   struct d3d9_screenshot *next;
   d3d9_video_t *driver;
   d3d9_copy_t copy;
   D3DLOCKED_RECT lock;
   bool failed;
} d3d9_screenshot_t;

void d3d9_screenshot_take(d3d9_video_t *d3d)
{
   d3d9_copy_put(d3d, &d3d->read_shot->copy);
   d3d->read_shot = NULL;
}

void d3d9_reads_settle(d3d9_video_t *d3d)
{
   unsigned i;
   d3d9_screenshot_t *shot;
   for (shot = d3d->read_shots; shot; shot = shot->next)
      d3d9_copy_settle(d3d->dev, &shot->copy);
   if (d3d->read_record)
      for (i = 0; i < D3D9_RECORD_SLOTS; i++)
         d3d9_copy_settle(d3d->dev, &d3d->read_record->slot[i].copy);
}

bool d3d9_screenshot_poll(void *handle, bool block)
{
   HRESULT hr;
   d3d9_screenshot_t *shot = (d3d9_screenshot_t*)handle;
   if (shot->lock.pBits || shot->failed)
      return true;
   if (!d3d9_copy_step(shot->driver->dev, &shot->copy, block))
      return (shot->failed = shot->copy.stage == D3D9_COPY_NONE);
   hr = IDirect3DSurface9_LockRect(shot->copy.rows, &shot->lock, NULL,
         D3DLOCK_READONLY | (block ? 0 : D3DLOCK_DONOTWAIT));
   if (SUCCEEDED(hr))
      return true;
   shot->lock.pBits = NULL;
   if (hr == D3DERR_WASSTILLDRAWING)
      return false;
   shot->failed     = true;
   return true;
}

static const void *d3d9_screenshot_wait(void *handle, ptrdiff_t *pitch)
{
   d3d9_screenshot_t *shot = (d3d9_screenshot_t*)handle;
   *pitch                  = (ptrdiff_t)shot->lock.Pitch;
   return shot->lock.pBits;
}

d3d9_video_t *d3d9_screenshot_driver(void *handle)
{
   return ((d3d9_screenshot_t*)handle)->driver;
}

void d3d9_screenshot_release(void *handle)
{
   d3d9_screenshot_t *shot  = (d3d9_screenshot_t*)handle;
   d3d9_screenshot_t **link = &shot->driver->read_shots;
   while (*link != shot)
      link = &(*link)->next;
   *link = shot->next;
   if (shot->lock.pBits)
      IDirect3DSurface9_UnlockRect(shot->copy.rows);
   d3d9_copy_free(&shot->copy);
   free(shot);
}

bool d3d9_screenshot_begin(d3d9_video_t *d3d, video_readback_t *rb)
{
   d3d9_screenshot_t *shot;
   if (     !d3d || !d3d->dev
         || !(shot = (d3d9_screenshot_t*)calloc(1, sizeof(*shot))))
      return false;
   shot->driver     = d3d;
   shot->next       = d3d->read_shots;
   d3d->read_shots  = shot;
   d3d->read_shot   = shot;
   video_driver_cached_frame();
   d3d->read_shot   = NULL;
   if (shot->copy.stage == D3D9_COPY_NONE)
   {
      d3d9_screenshot_release(shot);
      return false;
   }
   rb->handle       = shot;
   rb->poll         = d3d9_screenshot_poll;
   rb->wait         = d3d9_screenshot_wait;
   rb->wait_hdr     = NULL;
   rb->release      = d3d9_screenshot_release;
   rb->dims         = shot->copy.dims;
   rb->holds_driver = true;
   return true;
}
#endif
