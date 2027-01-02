/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2014-2018 - Ali Bouhlel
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

#include <stdlib.h>
#include <limits.h>

#include <compat/strl.h>
#include <retro_environment.h>
#include <gfx/scaler/pixconv.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "win32_common.h"
#include "dxgi_common.h"
#include "hdr_readback.h"
#include "../../configuration.h"
#include "../../verbosity.h"
#include "../../ui/ui_companion_driver.h"
#include "../../retroarch.h"
#include "../frontend/frontend_driver.h"

#ifdef __cplusplus
extern const GUID DECLSPEC_SELECTANY libretro_IID_IDXGIOutput6 = { 0x068346e8,0xaaec,
0x4b84, {0xad,0xd7,0x13,0x7f,0x51,0x3f,0x77,0xa1 } };
extern const GUID DECLSPEC_SELECTANY libretro_IID_IDXGISwapChain2 = { 0xa8be2ac4,0x199f,
0x4946, {0xb3,0x31,0x79,0x59,0x9f,0xb9,0x8d,0xe7 } };
extern const GUID DECLSPEC_SELECTANY libretro_IID_IDXGISwapChain3 = { 0x94d99bdb,0xf1f8,
0x4ab0, {0xb2,0x36,0x7d,0xa0,0x17,0x0e,0xda,0xb1 } };
extern const GUID DECLSPEC_SELECTANY libretro_IID_IDXGISwapChain4 = { 0x3d585d5a,0xbd4a,
0x489e, {0xb1,0xf4,0x3d,0xbc,0xb6,0x45,0x2f,0xfb } };
#else
const GUID DECLSPEC_SELECTANY libretro_IID_IDXGISwapChain2 = { 0xa8be2ac4,0x199f,
0x4946, {0xb3,0x31,0x79,0x59,0x9f,0xb9,0x8d,0xe7 } };
const GUID DECLSPEC_SELECTANY libretro_IID_IDXGIOutput6 = { 0x068346e8,0xaaec,
0x4b84, {0xad,0xd7,0x13,0x7f,0x51,0x3f,0x77,0xa1 } };
const GUID DECLSPEC_SELECTANY libretro_IID_IDXGISwapChain3 = { 0x94d99bdb,0xf1f8,
0x4ab0, {0xb2,0x36,0x7d,0xa0,0x17,0x0e,0xda,0xb1 } };
const GUID DECLSPEC_SELECTANY libretro_IID_IDXGISwapChain4 = { 0x3d585d5a,0xbd4a,
0x489e, {0xb1,0xf4,0x3d,0xbc,0xb6,0x45,0x2f,0xfb } };
#endif

/* The drivers create an IDXGISwapChain and hold it as an
 * IDXGISwapChain4: on the DXGI runtime of Windows 10 and later every
 * swapchain is one. On DXGI 1.1 or 1.2 - Windows 7 and 8, and Wine -
 * the object ends at IDXGISwapChain or IDXGISwapChain1, and a call
 * through a later slot reads past its vtable. So before a call that
 * IDXGISwapChain3 or 4 introduced, ask the object whether it is one;
 * the reference the query hands back is dropped at once, the caller
 * keeps using the pointer it has. */
static bool dxgi_swapchain_implements(DXGISwapChain chain, const GUID *iid)
{
   void *probe = NULL;
#ifdef __cplusplus
   if (FAILED(chain->QueryInterface(*iid, &probe)) || !probe)
      return false;
   ((IUnknown*)probe)->Release();
#else
   if (FAILED(chain->lpVtbl->QueryInterface(chain, iid, &probe)) || !probe)
      return false;
   ((IUnknown*)probe)->lpVtbl->Release((IUnknown*)probe);
#endif
   return true;
}

bool dxgi_swapchain_waitable(DXGISwapChain chain)
{
   return dxgi_swapchain_implements(chain, &libretro_IID_IDXGISwapChain2);
}

void dxgi_latency_wait(HANDLE turn, int *owed, int spare)
{
   if (!turn)
      return;
   if (*owed < DXGI_LATENCY_OWED_MAX)
      (*owed)++;
   while (*owed > 0)
   {
      DWORD wait = (*owed > spare) ? 1000 : 0;
      switch (WaitForSingleObjectEx(turn, wait, wait != 0))
      {
         case WAIT_OBJECT_0:
            (*owed)--;
            break;
         case WAIT_IO_COMPLETION:
            break;
         default:
            /* presents that will never give theirs */
            if (wait)
               *owed = 0;
            return;
      }
   }
}

#ifdef HAVE_DXGI_HDR
typedef enum hdr_root_constants
{
   HDR_ROOT_CONSTANTS_REFERENCE_WHITE_NITS = 0,
   HDR_ROOT_CONSTANTS_DISPLAY_CURVE,
   HDR_ROOT_CONSTANTS_COUNT
} hdr_root_constants_t;
#endif

#if defined(HAVE_DYLIB) && !defined(__WINRT__)
#include <dynamic/dylib.h>

static HRESULT (WINAPI *dxgi_factory_proc)(REFIID, void**);

static HRESULT dxgi_resolve_factory(void)
{
   static dylib_t dxgi_dll;
   if (!dxgi_dll)
      if (!(dxgi_dll = dylib_load("dxgi.dll")))
         return TYPE_E_CANTLOADLIBRARY;
   if (!dxgi_factory_proc)
      if (!(dxgi_factory_proc = (HRESULT(WINAPI*)(REFIID, void**))dylib_proc(
                  dxgi_dll, "CreateDXGIFactory1")))
         return TYPE_E_DLLFUNCTIONNOTFOUND;
   return S_OK;
}

HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** ppFactory)
{
   HRESULT hr = dxgi_resolve_factory();
   if (FAILED(hr))
      return hr;
   return dxgi_factory_proc(riid, ppFactory);
}
#endif

#if defined(HAVE_THREADS) && !defined(__WINRT__)
/* The first DXGI factory can enumerate adapters while the window opens.
 * The caller takes the result once, never waiting for the worker. */
static void *volatile dxgi_first_factory;
static LONG volatile dxgi_factory_started;

static DWORD WINAPI dxgi_factory_worker(void *unused)
{
   DXGIFactory1 factory = NULL;
   (void)unused;
   if (SUCCEEDED(DXGICreateFactory1(&factory)) && factory
         && InterlockedCompareExchangePointer(&dxgi_first_factory, factory, NULL))
   {
#ifdef __cplusplus
      factory->Release();
#else
      factory->lpVtbl->Release(factory);
#endif
   }
   return 0;
}

bool dxgi_factory_start(void)
{
   if (InterlockedCompareExchange(&dxgi_factory_started, 1, 0))
      return false;
#ifdef HAVE_DYLIB
   /* Resolve the lazy entry point before the two threads can call it. */
   if (FAILED(dxgi_resolve_factory()))
      return false;
#endif
   return QueueUserWorkItem(dxgi_factory_worker, NULL, WT_EXECUTEDEFAULT) != 0;
}

DXGIFactory1 dxgi_factory_take(void)
{
   /* A late worker sees the sentinel and releases its own reference. */
   return (DXGIFactory1)InterlockedExchangePointer(&dxgi_first_factory,
         (void*)&dxgi_factory_started);
}
#endif

bool dxgi_format_is_integer(DXGI_FORMAT format)
{
   switch ((unsigned)format)
   {
      case DXGI_FORMAT_R8_UINT:
      case DXGI_FORMAT_R8_SINT:
      case DXGI_FORMAT_R8G8_UINT:
      case DXGI_FORMAT_R8G8_SINT:
      case DXGI_FORMAT_R8G8B8A8_UINT:
      case DXGI_FORMAT_R8G8B8A8_SINT:
      case DXGI_FORMAT_R10G10B10A2_UINT:
      case DXGI_FORMAT_R16_UINT:
      case DXGI_FORMAT_R16_SINT:
      case DXGI_FORMAT_R16G16_UINT:
      case DXGI_FORMAT_R16G16_SINT:
      case DXGI_FORMAT_R16G16B16A16_UINT:
      case DXGI_FORMAT_R16G16B16A16_SINT:
      case DXGI_FORMAT_R32_UINT:
      case DXGI_FORMAT_R32_SINT:
      case DXGI_FORMAT_R32G32_UINT:
      case DXGI_FORMAT_R32G32_SINT:
      case DXGI_FORMAT_R32G32B32A32_UINT:
      case DXGI_FORMAT_R32G32B32A32_SINT:
         return true;
      default:
         break;
   }
   return false;
}

DXGI_FORMAT* dxgi_get_format_fallback_list(DXGI_FORMAT format)
{
   switch ((unsigned)format)
   {
      case DXGI_FORMAT_R32G32B32A32_FLOAT:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_R32G32B32A32_FLOAT,
                                          DXGI_FORMAT_R16G16B16A16_FLOAT,
                                          DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT,
                                          DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_R16G16B16A16_FLOAT,
                                          DXGI_FORMAT_R32G32B32A32_FLOAT,
                                          DXGI_FORMAT_R32G32B32_FLOAT, DXGI_FORMAT_R11G11B10_FLOAT,
                                          DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                                          DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                                          DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                                          DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
                                          DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_B8G8R8X8_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_B8G8R8X8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                                          DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_B5G6R5_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_B5G6R5_UNORM, DXGI_FORMAT_B8G8R8X8_UNORM,
                                          DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM,
                                          DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_R10G10B10A2_UNORM,
                                          DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
      case DXGI_FORMAT_B4G4R4A4_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_B4G4R4A4_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM,
                                          DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_A8_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_A8_UNORM,       DXGI_FORMAT_R8_UNORM,
                                          DXGI_FORMAT_R8G8_UNORM,     DXGI_FORMAT_R8G8B8A8_UNORM,
                                          DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      case DXGI_FORMAT_R8_UNORM:
      {
         static DXGI_FORMAT formats[] = { DXGI_FORMAT_R8_UNORM,       DXGI_FORMAT_A8_UNORM,
                                          DXGI_FORMAT_R8G8_UNORM,     DXGI_FORMAT_R8G8B8A8_UNORM,
                                          DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_UNKNOWN };
         return formats;
      }
      default:
         break;
   }
   return NULL;
}


#ifdef _MSC_VER
#pragma warning(disable : 4293)
#endif
void dxgi_copy(
      int         width,
      int         height,
      DXGI_FORMAT src_format,
      int         src_pitch,
      const void* src_data,
      DXGI_FORMAT dst_format,
      int         dst_pitch,
      void*       dst_data)
{
   int i, j;

   switch ((unsigned)src_format)
   {
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT32));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT32));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT32));
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        g = (src_val >> 8) & 255;
                        b = (src_val >> 16) & 255;
                        *dst_ptr++ = (r << 16) | (g << 8) | (b << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT32 src_val = *src_ptr++;
                        a = (src_val >> 24) & 255;
                        *dst_ptr++ = (a << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        *dst_ptr++ = (r << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 3;
                        g = (src_val >> 8) & 255;
                        g = g >> 2;
                        b = (src_val >> 16) & 255;
                        b = b >> 3;
                        *dst_ptr++ = (r << 11) | (g << 5) | (b << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 3;
                        g = (src_val >> 8) & 255;
                        g = g >> 3;
                        b = (src_val >> 16) & 255;
                        b = b >> 3;
                        a = (src_val >> 24) & 255;
                        a = a >> 7;
                        *dst_ptr++ = (r << 10) | (g << 5) | (b << 0) | (a << 15);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 4;
                        g = (src_val >> 8) & 255;
                        g = g >> 4;
                        b = (src_val >> 16) & 255;
                        b = b >> 4;
                        a = (src_val >> 24) & 255;
                        a = a >> 4;
                        *dst_ptr++ = (r << 8) | (g << 4) | (b << 0) | (a << 12);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        g = (src_val >> 8) & 255;
                        b = (src_val >> 16) & 255;
                        a = (src_val >> 24) & 255;
                        *dst_ptr++ = (r << 16) | (g << 8) | (b << 0) | (a << 24);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 4;
                        g = (src_val >> 8) & 255;
                        g = g >> 4;
                        b = (src_val >> 16) & 255;
                        b = b >> 4;
                        a = (src_val >> 24) & 255;
                        a = a >> 4;
                        *dst_ptr++ = (r << 4) | (g << 8) | (b << 12) | (a << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_B8G8R8X8_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        g = (src_val >> 8) & 255;
                        b = (src_val >> 0) & 255;
                        *dst_ptr++ = (r << 0) | (g << 8) | (b << 16) | (255 << 24);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT32));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT32));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT32));
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        src_ptr++;
                        *dst_ptr++ = (255 << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        *dst_ptr++ = (r << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 3;
                        g = (src_val >> 8) & 255;
                        g = g >> 2;
                        b = (src_val >> 0) & 255;
                        b = b >> 3;
                        *dst_ptr++ = (r << 11) | (g << 5) | (b << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 3;
                        g = (src_val >> 8) & 255;
                        g = g >> 3;
                        b = (src_val >> 0) & 255;
                        b = b >> 3;
                        *dst_ptr++ = (r << 10) | (g << 5) | (b << 0) | (1 << 15);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 4;
                        g = (src_val >> 8) & 255;
                        g = g >> 4;
                        b = (src_val >> 0) & 255;
                        b = b >> 4;
                        *dst_ptr++ = (r << 8) | (g << 4) | (b << 0) | (15 << 12);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        g = (src_val >> 8) & 255;
                        b = (src_val >> 0) & 255;
                        *dst_ptr++ = (r << 16) | (g << 8) | (b << 0) | (255 << 24);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 4;
                        g = (src_val >> 8) & 255;
                        g = g >> 4;
                        b = (src_val >> 0) & 255;
                        b = b >> 4;
                        *dst_ptr++ = (r << 4) | (g << 8) | (b << 12) | (15 << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_A8_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT8 src_val = *src_ptr++;
                        a = (src_val >> 0) & 255;
                        *dst_ptr++ = (0 << 0) | (0 << 8) | (0 << 16) | (a << 24);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        src_ptr++;
                        *dst_ptr++ = (0 << 16) | (0 << 8) | (0 << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT8));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT8));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT8));
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        src_ptr++;
                        *dst_ptr++ = (0 << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        src_ptr++;
                        *dst_ptr++ = (0 << 11) | (0 << 5) | (0 << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT8 src_val = *src_ptr++;
                        a = (src_val >> 0) & 255;
                        a = a >> 7;
                        *dst_ptr++ = (0 << 10) | (0 << 5) | (0 << 0) | (a << 15);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT8 src_val = *src_ptr++;
                        a = (src_val >> 0) & 255;
                        a = a >> 4;
                        *dst_ptr++ = (0 << 8) | (0 << 4) | (0 << 0) | (a << 12);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT8 src_val = *src_ptr++;
                        a = (src_val >> 0) & 255;
                        *dst_ptr++ = (0 << 16) | (0 << 8) | (0 << 0) | (a << 24);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT8 src_val = *src_ptr++;
                        a = (src_val >> 0) & 255;
                        a = a >> 4;
                        *dst_ptr++ = (0 << 4) | (0 << 8) | (0 << 12) | (a << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_R8_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT8 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        *dst_ptr++ = (r << 0) | (0 << 8) | (0 << 16) | (255 << 24);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT8 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        *dst_ptr++ = (r << 16) | (0 << 8) | (0 << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        src_ptr++;
                        *dst_ptr++ = (255 << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT8));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT8));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT8));
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT8 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 3;
                        *dst_ptr++ = (r << 11) | (0 << 5) | (0 << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT8 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 3;
                        *dst_ptr++ = (r << 10) | (0 << 5) | (0 << 0) | (1 << 15);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT8 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 4;
                        *dst_ptr++ = (r << 8) | (0 << 4) | (0 << 0) | (15 << 12);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT8 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        *dst_ptr++ = (r << 16) | (0 << 8) | (0 << 0) | (255 << 24);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT8* src_ptr = (const UINT8*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT8 src_val = *src_ptr++;
                        r = (src_val >> 0) & 255;
                        r = r >> 4;
                        *dst_ptr++ = (r << 4) | (0 << 8) | (0 << 12) | (15 << 0);
                     }
                     src_ptr = (UINT8*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_B5G6R5_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               /* RGB565 -> R8G8B8A8 (byte order [r g b a]) is exactly
                * conv_rgb565_abgr8888 in pixconv (uint32 LE
                * (a << 24) | (b << 16) | (g << 8) | r). */
               int sp = src_pitch ? src_pitch : (int)(width * sizeof(UINT16));
               int dp = dst_pitch ? dst_pitch : (int)(width * sizeof(UINT32));
               conv_rgb565_abgr8888(dst_data, src_data,
                     width, height, dp, sp);
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                        *dst_ptr++ = pixconv_rgb565_to_xrgb8888(*src_ptr++);
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        src_ptr++;
                        *dst_ptr++ = (255 << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 11) & 31;
                        r = (r << 3) | (r >> 2);
                        *dst_ptr++ = (r << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT16));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT16));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT16));
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 11) & 31;
                        g = (src_val >> 5) & 63;
                        g = g >> 1;
                        b = (src_val >> 0) & 31;
                        *dst_ptr++ = (r << 10) | (g << 5) | (b << 0) | (1 << 15);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 11) & 31;
                        r = r >> 1;
                        g = (src_val >> 5) & 63;
                        g = g >> 2;
                        b = (src_val >> 0) & 31;
                        b = b >> 1;
                        *dst_ptr++ = (r << 8) | (g << 4) | (b << 0) | (15 << 12);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               /* RGB565 -> B8G8R8A8 (byte order [b g r a]) is exactly
                * conv_rgb565_argb8888 in pixconv (uint32 LE
                * (a << 24) | (r << 16) | (g << 8) | b). */
               int sp = src_pitch ? src_pitch : (int)(width * sizeof(UINT16));
               int dp = dst_pitch ? dst_pitch : (int)(width * sizeof(UINT32));
               conv_rgb565_argb8888(dst_data, src_data,
                     width, height, dp, sp);
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 11) & 31;
                        r = r >> 1;
                        g = (src_val >> 5) & 63;
                        g = g >> 2;
                        b = (src_val >> 0) & 31;
                        b = b >> 1;
                        *dst_ptr++ = (r << 4) | (g << 8) | (b << 12) | (15 << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_B5G5R5A1_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        UINT32 src_val = *src_ptr++;
                        *dst_ptr++ = pixconv_0rgb1555_to_xbgr8888(src_val)
                              | ((0u - (src_val >> 15)) & 0xff000000u);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                        *dst_ptr++ = pixconv_0rgb1555_to_xrgb8888(*src_ptr++);
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT16 src_val = *src_ptr++;
                        a = ((src_val >> 15) & 1) * 255;
                        *dst_ptr++ = (a << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 10) & 31;
                        r = (r << 3) | (r >> 2);
                        *dst_ptr++ = (r << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 10) & 31;
                        g = (src_val >> 5) & 31;
                        g = (g << 1) | (g >> 4);
                        b = (src_val >> 0) & 31;
                        *dst_ptr++ = (r << 11) | (g << 5) | (b << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT16));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT16));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT16));
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 10) & 31;
                        r = r >> 1;
                        g = (src_val >> 5) & 31;
                        g = g >> 1;
                        b = (src_val >> 0) & 31;
                        b = b >> 1;
                        a = ((src_val >> 15) & 1) * 15;
                        *dst_ptr++ = (r << 8) | (g << 4) | (b << 0) | (a << 12);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        UINT32 src_val = *src_ptr++;
                        *dst_ptr++ = pixconv_0rgb1555_to_xrgb8888(src_val)
                              | ((0u - (src_val >> 15)) & 0xff000000u);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 10) & 31;
                        r = r >> 1;
                        g = (src_val >> 5) & 31;
                        g = g >> 1;
                        b = (src_val >> 0) & 31;
                        b = b >> 1;
                        a = ((src_val >> 15) & 1) * 15;
                        *dst_ptr++ = (r << 4) | (g << 8) | (b << 12) | (a << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_B4G4R4A4_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                        *dst_ptr++ = pixconv_argb4444_to_abgr8888(*src_ptr++);
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                        *dst_ptr++ = pixconv_argb4444_to_argb8888(*src_ptr++ & 0x0fff);
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT16 src_val = *src_ptr++;
                        a = (src_val >> 12) & 15;
                        a = (a << 4) | (a >> 0);
                        *dst_ptr++ = (a << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 8) & 15;
                        r = (r << 4) | (r >> 0);
                        *dst_ptr++ = (r << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 8) & 15;
                        r = (r << 1) | (r >> 3);
                        g = (src_val >> 4) & 15;
                        g = (g << 2) | (g >> 2);
                        b = (src_val >> 0) & 15;
                        b = (b << 1) | (b >> 3);
                        *dst_ptr++ = (r << 11) | (g << 5) | (b << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 8) & 15;
                        r = (r << 1) | (r >> 3);
                        g = (src_val >> 4) & 15;
                        g = (g << 1) | (g >> 3);
                        b = (src_val >> 0) & 15;
                        b = (b << 1) | (b >> 3);
                        a = (src_val >> 12) & 15;
                        a = a >> 3;
                        *dst_ptr++ = (r << 10) | (g << 5) | (b << 0) | (a << 15);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT16));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT16));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT16));
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                        *dst_ptr++ = pixconv_argb4444_to_argb8888(*src_ptr++);
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 8) & 15;
                        g = (src_val >> 4) & 15;
                        b = (src_val >> 0) & 15;
                        a = (src_val >> 12) & 15;
                        *dst_ptr++ = (r << 4) | (g << 8) | (b << 12) | (a << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        g = (src_val >> 8) & 255;
                        b = (src_val >> 0) & 255;
                        a = (src_val >> 24) & 255;
                        *dst_ptr++ = (r << 0) | (g << 8) | (b << 16) | (a << 24);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT32));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT32));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT32));
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT32 src_val = *src_ptr++;
                        a = (src_val >> 24) & 255;
                        *dst_ptr++ = (a << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        *dst_ptr++ = (r << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 3;
                        g = (src_val >> 8) & 255;
                        g = g >> 2;
                        b = (src_val >> 0) & 255;
                        b = b >> 3;
                        *dst_ptr++ = (r << 11) | (g << 5) | (b << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 3;
                        g = (src_val >> 8) & 255;
                        g = g >> 3;
                        b = (src_val >> 0) & 255;
                        b = b >> 3;
                        a = (src_val >> 24) & 255;
                        a = a >> 7;
                        *dst_ptr++ = (r << 10) | (g << 5) | (b << 0) | (a << 15);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 4;
                        g = (src_val >> 8) & 255;
                        g = g >> 4;
                        b = (src_val >> 0) & 255;
                        b = b >> 4;
                        a = (src_val >> 24) & 255;
                        a = a >> 4;
                        *dst_ptr++ = (r << 8) | (g << 4) | (b << 0) | (a << 12);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT32));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT32));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT32));
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT32* src_ptr = (const UINT32*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT32 src_val = *src_ptr++;
                        r = (src_val >> 16) & 255;
                        r = r >> 4;
                        g = (src_val >> 8) & 255;
                        g = g >> 4;
                        b = (src_val >> 0) & 255;
                        b = b >> 4;
                        a = (src_val >> 24) & 255;
                        a = a >> 4;
                        *dst_ptr++ = (r << 4) | (g << 8) | (b << 12) | (a << 0);
                     }
                     src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }
      case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
      {
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R8G8B8A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 4) & 15;
                        r = (r << 4) | (r >> 0);
                        g = (src_val >> 8) & 15;
                        g = (g << 4) | (g >> 0);
                        b = (src_val >> 12) & 15;
                        b = (b << 4) | (b >> 0);
                        a = (src_val >> 0) & 15;
                        a = (a << 4) | (a >> 0);
                        *dst_ptr++ = (r << 0) | (g << 8) | (b << 16) | (a << 24);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8X8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 4) & 15;
                        r = (r << 4) | (r >> 0);
                        g = (src_val >> 8) & 15;
                        g = (g << 4) | (g >> 0);
                        b = (src_val >> 12) & 15;
                        b = (b << 4) | (b >> 0);
                        *dst_ptr++ = (r << 16) | (g << 8) | (b << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned a = 0;
                        UINT16 src_val = *src_ptr++;
                        a = (src_val >> 0) & 15;
                        a = (a << 4) | (a >> 0);
                        *dst_ptr++ = (a << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_R8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT8*       dst_ptr = (UINT8*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 4) & 15;
                        r = (r << 4) | (r >> 0);
                        *dst_ptr++ = (r << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT8*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G6R5_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 4) & 15;
                        r = (r << 1) | (r >> 3);
                        g = (src_val >> 8) & 15;
                        g = (g << 2) | (g >> 2);
                        b = (src_val >> 12) & 15;
                        b = (b << 1) | (b >> 3);
                        *dst_ptr++ = (r << 11) | (g << 5) | (b << 0);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B5G5R5A1_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 4) & 15;
                        r = (r << 1) | (r >> 3);
                        g = (src_val >> 8) & 15;
                        g = (g << 1) | (g >> 3);
                        b = (src_val >> 12) & 15;
                        b = (b << 1) | (b >> 3);
                        a = (src_val >> 0) & 15;
                        a = a >> 3;
                        *dst_ptr++ = (r << 10) | (g << 5) | (b << 0) | (a << 15);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B4G4R4A4_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT16*       dst_ptr = (UINT16*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 4) & 15;
                        g = (src_val >> 8) & 15;
                        b = (src_val >> 12) & 15;
                        a = (src_val >> 0) & 15;
                        *dst_ptr++ = (r << 8) | (g << 4) | (b << 0) | (a << 12);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT16*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_B8G8R8A8_UNORM:
            {
               {
                  const UINT16* src_ptr = (const UINT16*)src_data;
                  UINT32*       dst_ptr = (UINT32*)dst_data;
                  int sp = src_pitch;
                  int dp = dst_pitch;
                  if (sp)
                     sp -= width * sizeof(*src_ptr);
                  if (dp)
                     dp -= width * sizeof(*dst_ptr);
                  for (i = 0; i < height; i++)
                  {
                     for (j = 0; j < width; j++)
                     {
                        unsigned r = 0, g = 0, b = 0, a = 0;
                        UINT16 src_val = *src_ptr++;
                        r = (src_val >> 4) & 15;
                        r = (r << 4) | (r >> 0);
                        g = (src_val >> 8) & 15;
                        g = (g << 4) | (g >> 0);
                        b = (src_val >> 12) & 15;
                        b = (b << 4) | (b >> 0);
                        a = (src_val >> 0) & 15;
                        a = (a << 4) | (a >> 0);
                        *dst_ptr++ = (r << 16) | (g << 8) | (b << 0) | (a << 24);
                     }
                     src_ptr = (UINT16*)((UINT8*)src_ptr + sp);
                     dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
                  }
               }
               break;
            }
            case DXGI_FORMAT_EX_A4R4G4B4_UNORM:
            {
               {
                  const UINT8* in  = (const UINT8*)src_data;
                  UINT8*       out = (UINT8*)dst_data;
                  for (i = 0; i < height; i++)
                  {
                     memcpy(out, in, width * sizeof(UINT16));
                     in  += src_pitch ? (int)src_pitch  : (int)(width * sizeof(UINT16));
                     out += dst_pitch ? (int)dst_pitch  : (int)(width * sizeof(UINT16));
                  }
               }
               break;
            }
            default:
               break;
         }
         break;
      }

      case DXGI_FORMAT_R16G16B16A16_FLOAT:
         /* RGBA half floats, which only ever go to the same format. */
         if ((unsigned)dst_format == DXGI_FORMAT_R16G16B16A16_FLOAT)
         {
            const UINT8* in  = (const UINT8*)src_data;
            UINT8*       out = (UINT8*)dst_data;
            for (i = 0; i < height; i++)
            {
               memcpy(out, in, (size_t)width * 8);
               in  += src_pitch ? src_pitch : width * 8;
               out += dst_pitch ? dst_pitch : width * 8;
            }
         }
         break;

      case DXGI_FORMAT_R10G10B10A2_UNORM:
      {
         /* Native 10-bit source. The ABI's XRGB2101010 packs R in bits
          * [29:20], G in [19:10], B in [9:0]; DXGI_FORMAT_R10G10B10A2_UNORM
          * expects R in the LOW 10 bits and B in the high 10 bits, so R and B
          * must be swapped during the copy (there is no B-first 10-bit DXGI
          * format). Alpha is forced opaque (3 = max for a 2-bit channel). */
         switch ((unsigned)dst_format)
         {
            case DXGI_FORMAT_R10G10B10A2_UNORM:
            {
               const UINT32* src_ptr = (const UINT32*)src_data;
               UINT32*       dst_ptr = (UINT32*)dst_data;
               int sp = src_pitch;
               int dp = dst_pitch;
               if (sp)
                  sp -= width * sizeof(*src_ptr);
               if (dp)
                  dp -= width * sizeof(*dst_ptr);
               for (i = 0; i < height; i++)
               {
                  for (j = 0; j < width; j++)
                  {
                     UINT32 src_val = *src_ptr++;
                     unsigned r = (src_val >> 20) & 0x3ff;
                     unsigned g = (src_val >> 10) & 0x3ff;
                     unsigned b =  src_val        & 0x3ff;
                     *dst_ptr++ = r | (g << 10) | (b << 20) | (0x3u << 30);
                  }
                  src_ptr = (UINT32*)((UINT8*)src_ptr + sp);
                  dst_ptr = (UINT32*)((UINT8*)dst_ptr + dp);
               }
               break;
            }
            default:
               break;
         }
         break;
      }

      default:
         break;
   }
}

#ifdef _MSC_VER
#pragma warning(default : 4293)
#endif

unsigned dxgi_format_bytes(DXGI_FORMAT format)
{
   switch (format)
   {
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8X8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R10G10B10A2_UNORM:
         return 4;
      case DXGI_FORMAT_B5G6R5_UNORM:
      case DXGI_FORMAT_B4G4R4A4_UNORM:
      case DXGI_FORMAT_B5G5R5A1_UNORM:
         return 2;
      case DXGI_FORMAT_A8_UNORM:
      case DXGI_FORMAT_R8_UNORM:
         return 1;
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
         return 8;
      default:
         break;
   }
   return 0;
}

const void *dxgi_upload_rows(unsigned width, unsigned height,
      unsigned *pitch, DXGI_FORMAT src, const void *data,
      DXGI_FORMAT dst, void **buf, size_t *buf_size)
{
   size_t size;
   unsigned row;
   unsigned bytes = dxgi_format_bytes(dst);

   if (     !bytes || !width || !height
         || width > INT_MAX / bytes || height > INT_MAX
         || *pitch > INT_MAX)
      return NULL;
   row = width * bytes;
   /* R10G10B10A2 has its channels the other way round in a frame */
   if (src == dst && src != DXGI_FORMAT_R10G10B10A2_UNORM)
   {
      if (!*pitch)
         *pitch = row;
      return data;
   }
   if (height > (size_t)-1 / row)
      return NULL;
   size = (size_t)row * height;
   if (size > *buf_size)
   {
      void *grown = realloc(*buf, size);
      if (!grown)
         return NULL;
      *buf      = grown;
      *buf_size = size;
   }
   dxgi_copy(width, height, src, *pitch, data, dst, row, *buf);
   *pitch = row;
   return *buf;
}

DXGI_FORMAT glslang_format_to_dxgi(glslang_format fmt)
{
   switch (fmt)
   {
      case SLANG_FORMAT_R8_UNORM:
         return DXGI_FORMAT_R8_UNORM;
      case SLANG_FORMAT_R8_SINT:
         return DXGI_FORMAT_R8_SINT;
      case SLANG_FORMAT_R8_UINT:
         return DXGI_FORMAT_R8_UINT;
      case SLANG_FORMAT_R8G8_UNORM:
         return DXGI_FORMAT_R8G8_UNORM;
      case SLANG_FORMAT_R8G8_SINT:
         return DXGI_FORMAT_R8G8_SINT;
      case SLANG_FORMAT_R8G8_UINT:
         return DXGI_FORMAT_R8G8_UINT;
      case SLANG_FORMAT_R8G8B8A8_UNORM:
         return DXGI_FORMAT_R8G8B8A8_UNORM;
      case SLANG_FORMAT_R8G8B8A8_SINT:
         return DXGI_FORMAT_R8G8B8A8_SINT;
      case SLANG_FORMAT_R8G8B8A8_UINT:
         return DXGI_FORMAT_R8G8B8A8_UINT;
      case SLANG_FORMAT_R8G8B8A8_SRGB:
         return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
      case SLANG_FORMAT_A2B10G10R10_UNORM_PACK32:
         return DXGI_FORMAT_R10G10B10A2_UNORM;
      case SLANG_FORMAT_A2B10G10R10_UINT_PACK32:
         return DXGI_FORMAT_R10G10B10A2_UINT;
      case SLANG_FORMAT_R16_UINT:
         return DXGI_FORMAT_R16_UINT;
      case SLANG_FORMAT_R16_SINT:
         return DXGI_FORMAT_R16_SINT;
      case SLANG_FORMAT_R16_SFLOAT:
         return DXGI_FORMAT_R16_FLOAT;
      case SLANG_FORMAT_R16G16_UINT:
         return DXGI_FORMAT_R16G16_UINT;
      case SLANG_FORMAT_R16G16_SINT:
         return DXGI_FORMAT_R16G16_SINT;
      case SLANG_FORMAT_R16G16_SFLOAT:
         return DXGI_FORMAT_R16G16_FLOAT;
      case SLANG_FORMAT_R16G16B16A16_UINT:
         return DXGI_FORMAT_R16G16B16A16_UINT;
      case SLANG_FORMAT_R16G16B16A16_SINT:
         return DXGI_FORMAT_R16G16B16A16_SINT;
      case SLANG_FORMAT_R16G16B16A16_SFLOAT:
         return DXGI_FORMAT_R16G16B16A16_FLOAT;
      case SLANG_FORMAT_R32_UINT:
         return DXGI_FORMAT_R32_UINT;
      case SLANG_FORMAT_R32_SINT:
         return DXGI_FORMAT_R32_SINT;
      case SLANG_FORMAT_R32_SFLOAT:
         return DXGI_FORMAT_R32_FLOAT;
      case SLANG_FORMAT_R32G32_UINT:
         return DXGI_FORMAT_R32G32_UINT;
      case SLANG_FORMAT_R32G32_SINT:
         return DXGI_FORMAT_R32G32_SINT;
      case SLANG_FORMAT_R32G32_SFLOAT:
         return DXGI_FORMAT_R32G32_FLOAT;
      case SLANG_FORMAT_R32G32B32A32_UINT:
         return DXGI_FORMAT_R32G32B32A32_UINT;
      case SLANG_FORMAT_R32G32B32A32_SINT:
         return DXGI_FORMAT_R32G32B32A32_SINT;
      case SLANG_FORMAT_R32G32B32A32_SFLOAT:
         return DXGI_FORMAT_R32G32B32A32_FLOAT;
      case SLANG_FORMAT_UNKNOWN:
      default:
         break;
   }

   return DXGI_FORMAT_UNKNOWN;
}

bool dxgi_chain_flips_fullscreen(DXGISwapChain swap_chain)
{
   UINT support        = 0;
   DXGIOutput output   = NULL;
   DXGIOutput6 output6 = NULL;
   if (     !swap_chain
#ifdef __cplusplus
         || FAILED(swap_chain->GetContainingOutput(&output))
#else
         || FAILED(DXGIGetContainingOutput(swap_chain, &output))
#endif
         || !output)
      return false;
#ifdef __cplusplus
   if (SUCCEEDED(output->QueryInterface(
               libretro_IID_IDXGIOutput6, (void**)&output6)))
   {
      if (FAILED(output6->CheckHardwareCompositionSupport(&support)))
         support = 0;
      output6->Release();
   }
   output->Release();
#else
   if (SUCCEEDED(output->lpVtbl->QueryInterface(output,
               &libretro_IID_IDXGIOutput6, (void**)&output6)))
   {
      if (FAILED(output6->lpVtbl->CheckHardwareCompositionSupport(
                  output6, &support)))
         support = 0;
      Release(output6);
   }
   Release(output);
#endif
   return (support & DXGI_HARDWARE_COMPOSITION_SUPPORT_FLAG_FULLSCREEN) != 0;
}

#ifdef HAVE_DXGI_HDR
typedef struct display_chromaticities
{
   float red_x;
   float red_y;
   float green_x;
   float green_y;
   float blue_x;
   float blue_y;
   float white_x;
   float white_y;
} display_chromaticities_t;

static INLINE int dxgi_compute_intersection_area(
      int ax1, int ay1, int ax2, int ay2,
      int bx1, int by1, int bx2, int by2)
{
    return   MAX(0, MIN(ax2, bx2) -
             MAX(ax1, bx1))
           * MAX(0, MIN(ay2, by2) - MAX(ay1, by1));
}

/* Self-contained display-in-HDR-mode probe for callers that must not
 * pull COM/DXGI headers into their own translation unit (win32_common
 * compiles without the CINTERFACE / COBJMACROS arrangement the d3d
 * driver TUs set up before including any Windows header, which breaks
 * MSVC against the real SDK headers -- MinGW's are lenient and masked
 * it). Creates a factory via the dynamically-loaded entry point, runs
 * the support check (which also performs the display-flag bookkeeping)
 * and releases it. */
#if !defined(__WINRT__) && !defined(__cplusplus)
unsigned dxgi_any_display_hdr(void)
{
   DXGIFactory1 factory = NULL;
   DXGIAdapter adapter  = NULL;
   DXGIOutput output    = NULL;
   unsigned known       = 0;
   bool unsure          = false;
   bool hdr             = false;
   UINT i, j;
   const char *want     = getenv("RETROARCH_DXGI_HDR");

   if (want && want[0] == '1')
      return VIDEO_HDR_DISPLAY_HDR;
   if (FAILED(DXGICreateFactory1(&factory)) || !factory)
      return VIDEO_HDR_DISPLAY_UNKNOWN;

   for (i = 0; !hdr && SUCCEEDED(factory->lpVtbl->EnumAdapters1(
               factory, i, &adapter)) && adapter; i++)
   {
      for (j = 0; !hdr && SUCCEEDED(adapter->lpVtbl->EnumOutputs(
                  adapter, j, &output)) && output; j++)
      {
         DXGI_OUTPUT_DESC1 desc1;
         DXGIOutput6 output6 = NULL;
         if (     SUCCEEDED(output->lpVtbl->QueryInterface(output,
                     &libretro_IID_IDXGIOutput6, (void**)&output6))
               && output6)
         {
            if (SUCCEEDED(output6->lpVtbl->GetDesc1(output6, &desc1)))
            {
               known++;
               hdr = desc1.ColorSpace
                  == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
            }
            else
               unsure = true;
            Release(output6);
         }
         else
            unsure = true;
         Release(output);
         output = NULL;
      }
      Release(adapter);
      adapter = NULL;
   }
   Release(factory);

   if (hdr)
      return VIDEO_HDR_DISPLAY_HDR;
   return (known && !unsure) ? VIDEO_HDR_DISPLAY_SDR
      : VIDEO_HDR_DISPLAY_UNKNOWN;
}
#endif

bool dxgi_display_hdr_active(HWND hwnd)
{
#ifdef __WINRT__
   DXGIFactory2 factory = NULL;
   bool         ret     = false;
   if (FAILED(DXGICreateFactory2(&factory)) || !factory)
      return false;
#else
   DXGIFactory1 factory = NULL;
   bool         ret     = false;
   if (FAILED(DXGICreateFactory1(&factory)) || !factory)
      return false;
#endif
   ret = dxgi_check_display_hdr_support(factory, hwnd);
#ifdef __cplusplus
   factory->Release();
#else
   Release(factory);
#endif
   return ret;
}

#ifdef __WINRT__
bool dxgi_check_display_hdr_support(DXGIFactory2 factory, HWND hwnd)
#else
bool dxgi_check_display_hdr_support(DXGIFactory1 factory, HWND hwnd)
#endif
{
   DXGIOutput6 output6       = NULL;
   DXGIOutput best_output    = NULL;
   DXGIOutput current_output = NULL;
   DXGIAdapter dxgi_adapter  = NULL;
   UINT adapter_idx          = 0;
   bool supported            = false;
   float best_intersect_area = -1;

#ifndef __WINRT__
   /* RETROARCH_DXGI_HDR=1 takes the display as HDR-capable, so the HDR
    * path can be drawn and checked where no output reports it (Wine) */
   {
      const char *want = getenv("RETROARCH_DXGI_HDR");
      if (want && want[0] == '1')
         return true;
   }
#endif

#ifdef __WINRT__
#ifdef __cplusplus
   if (!factory->IsCurrent())
#else
   if (!factory->lpVtbl->IsCurrent(factory))
#endif
   {
      if (FAILED(DXGICreateFactory2(&factory)))
      {
         RARCH_ERR("[DXGI] Failed to create DXGI factory.\n");
         return false;
      }
   }
#else
#ifdef __cplusplus
   if (!factory->IsCurrent())
#else
   if (!factory->lpVtbl->IsCurrent(factory))
#endif
   {
      if (FAILED(DXGICreateFactory1(&factory)))
      {
         RARCH_ERR("[DXGI] Failed to create DXGI factory.\n");
         return false;
      }
   }
#endif

   /* Enumerate ALL adapters to find the output the window is on.
    * On multi-GPU systems (e.g. Nvidia Optimus) the display may be
    * connected to an adapter other than index 0. */
#ifdef __cplusplus
   while (SUCCEEDED(factory->EnumAdapters1(adapter_idx, &dxgi_adapter)))
#else
   while (SUCCEEDED(factory->lpVtbl->EnumAdapters1(factory, adapter_idx, &dxgi_adapter)))
#endif
   {
      UINT i = 0;
      for (;;)
      {
         HRESULT hr;
         RECT r, rect;
         DXGI_OUTPUT_DESC desc;
         int intersect_area;
         int bx1, by1, bx2, by2;
         int ax1               = 0;
         int ay1               = 0;
         int ax2               = 0;
         int ay2               = 0;

#ifdef __cplusplus
         hr                     = dxgi_adapter->EnumOutputs(i, &current_output);
#else
         hr                     = dxgi_adapter->lpVtbl->EnumOutputs(
               dxgi_adapter, i, &current_output);
#endif
         /* Stop at the end of the output list (DXGI_ERROR_NOT_FOUND) or on
          * any other failure. Some drivers can return a failure HRESULT
          * other than DXGI_ERROR_NOT_FOUND together with a NULL output,
          * which must never be dereferenced. */
         if (FAILED(hr) || !current_output)
            break;

         i++;

         if (win32_get_client_rect(&rect))
         {
            ax1                = rect.left;
            ay1                = rect.top;
            ax2                = rect.right;
            ay2                = rect.bottom;
         }

         /* Get the rectangle bounds of current output */
#ifdef __cplusplus
         if (FAILED(current_output->GetDesc(&desc)))
#else
         if (FAILED(current_output->lpVtbl->GetDesc(current_output, &desc)))
#endif
         {
            RARCH_ERR("[DXGI] Failed to get DXGI output description.\n");
#ifdef __cplusplus
            current_output->Release();
#else
            Release(current_output);
#endif
            current_output      = NULL;
            continue;
         }

         /* TODO/FIXME - DesktopCoordinates won't work for WinRT */
         r                      = desc.DesktopCoordinates;
         bx1                    = r.left;
         by1                    = r.top;
         bx2                    = r.right;
         by2                    = r.bottom;

         /* Compute the intersection */
         intersect_area         = dxgi_compute_intersection_area(
               ax1, ay1, ax2, ay2, bx1, by1, bx2, by2);

         if (intersect_area > best_intersect_area)
         {
            if (best_output)
            {
#ifdef __cplusplus
               best_output->Release();
#else
               Release(best_output);
#endif
            }
            best_output         = current_output;
#ifdef __cplusplus
            best_output->AddRef();
#else
            AddRef(best_output);
#endif
            best_intersect_area = (float)intersect_area;
         }

         /* Release this iteration's reference; best_output holds its own. */
#ifdef __cplusplus
         current_output->Release();
#else
         Release(current_output);
#endif
         current_output         = NULL;
      }

      if (current_output)
      {
#ifdef __cplusplus
         current_output->Release();
#else
         Release(current_output);
#endif
         current_output = NULL;
      }
#ifdef __cplusplus
      dxgi_adapter->Release();
#else
      Release(dxgi_adapter);
#endif
      dxgi_adapter = NULL;
      adapter_idx++;
   }

   if (!best_output)
   {
      RARCH_ERR("[DXGI] No output found for HDR check.\n");
      return false;
   }

#ifdef __cplusplus
   if (SUCCEEDED(best_output->QueryInterface(
               libretro_IID_IDXGIOutput6, (void**)&output6)))
#else
   if (SUCCEEDED(best_output->lpVtbl->QueryInterface(
               best_output,
               &libretro_IID_IDXGIOutput6, (void**)&output6)))
#endif
   {
      DXGI_OUTPUT_DESC1 desc1;
#ifdef __cplusplus
      if (SUCCEEDED(output6->GetDesc1(&desc1)))
#else
      if (SUCCEEDED(output6->lpVtbl->GetDesc1(output6, &desc1)))
#endif
      {
         supported = (desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);

         /* The panel's peak as Windows reports it; this check runs on
          * frame paths, so it is told only when it changes */
         if (supported && desc1.MaxLuminance > 0.0f)
         {
            static unsigned dxgi_last_peak = 0;
            unsigned peak = (unsigned)(desc1.MaxLuminance + 0.5f);
            if (peak != dxgi_last_peak)
            {
               dxgi_last_peak = peak;
               video_driver_set_display_peak_nits(desc1.MaxLuminance);
               RARCH_LOG("[DXGI] Display peak luminance: %u nits (from Windows).\n", peak);
            }
         }

	 /* When Windows reports HDR support (PQ/ST.2084),
	  * scRGB (R16G16B16A16_FLOAT + G10_NONE_P709) is
	  * always available — the Windows HDR compositor
	  * guarantees both paths. */
         if (supported)
         {
            video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_HDR);
            video_driver_modify_disp_flags(
                  VIDEO_FLAG_HDR_SUPPORT
                | VIDEO_FLAG_HDR10_SUPPORT
                | VIDEO_FLAG_SCRGB_SUPPORT, 0);
         }
         else
         {
            video_driver_set_hdr_display(VIDEO_HDR_DISPLAY_SDR);
            video_driver_modify_disp_flags(0, VIDEO_FLAG_HDR_SUPPORT | VIDEO_FLAG_HDR10_SUPPORT | VIDEO_FLAG_SCRGB_SUPPORT);
         }
      }
      else
      {
         RARCH_ERR("[DXGI] Failed to get DXGI Output 6 description.\n");
      }
#ifdef __cplusplus
      output6->Release();
#else
      Release(output6);
#endif
   }
   else
   {
      RARCH_ERR("[DXGI] Failed to get DXGI Output 6 from best output.\n");
   }

#ifdef __cplusplus
   best_output->Release();
#else
   Release(best_output);
#endif

   return supported;
}

/* Whether the output @chain_handle presents to is in HDR, with its
 * peak in *@peak_nits (0 where it reports none). Nothing else is read or
 * changed: a screen window asks this of its own swapchain. */
bool dxgi_swapchain_output_hdr(DXGISwapChain chain_handle, float *peak_nits)
{
   DXGIOutput output   = NULL;
   DXGIOutput6 output6 = NULL;
   bool hdr            = false;
   *peak_nits          = 0.0f;
#ifndef __WINRT__
   /* As dxgi_check_display_hdr_support() takes it */
   {
      const char *want = getenv("RETROARCH_DXGI_HDR");
      if (want && want[0] == '1')
         return true;
   }
#endif
   if (!chain_handle)
      return false;
#ifdef __cplusplus
   if (FAILED(chain_handle->GetContainingOutput(&output)) || !output)
      return false;
   if (SUCCEEDED(output->QueryInterface(libretro_IID_IDXGIOutput6,
               (void**)&output6)))
   {
      DXGI_OUTPUT_DESC1 desc1;
      if (SUCCEEDED(output6->GetDesc1(&desc1)))
      {
         hdr        = desc1.ColorSpace
            == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
         *peak_nits = hdr ? desc1.MaxLuminance : 0.0f;
      }
      output6->Release();
   }
   output->Release();
#else
   if (     FAILED(chain_handle->lpVtbl->GetContainingOutput(chain_handle,
               &output))
         || !output)
      return false;
   if (SUCCEEDED(output->lpVtbl->QueryInterface(output,
               &libretro_IID_IDXGIOutput6, (void**)&output6)))
   {
      DXGI_OUTPUT_DESC1 desc1;
      if (SUCCEEDED(output6->lpVtbl->GetDesc1(output6, &desc1)))
      {
         hdr        = desc1.ColorSpace
            == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
         *peak_nits = hdr ? desc1.MaxLuminance : 0.0f;
      }
      Release(output6);
   }
   Release(output);
#endif
   return hdr;
}

/* Whether @chain_handle can be given a colour space (IDXGISwapChain3) */
bool dxgi_swapchain_has_color_space(DXGISwapChain chain_handle)
{
   return chain_handle
      && dxgi_swapchain_implements(chain_handle,
            &libretro_IID_IDXGISwapChain3);
}

void dxgi_swapchain_color_space(
      DXGISwapChain chain_handle,
      DXGI_COLOR_SPACE_TYPE *chain_color_space,
      DXGI_COLOR_SPACE_TYPE color_space)
{
   /* CheckColorSpaceSupport and SetColorSpace1 are IDXGISwapChain3's.
    * A swapchain without them is on a runtime with no colour space
    * to select: it presents what it always did. */
   if (!chain_handle
         || !dxgi_swapchain_implements(chain_handle, &libretro_IID_IDXGISwapChain3))
      return;
   if (*chain_color_space != color_space)
   {
      UINT color_space_support = 0;
#ifdef __cplusplus
      if (SUCCEEDED(chain_handle->CheckColorSpaceSupport(
                  color_space, &color_space_support))
            && ((color_space_support &
                  DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)
               == DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
#else
      if (SUCCEEDED(chain_handle->lpVtbl->CheckColorSpaceSupport(
                  chain_handle, color_space, &color_space_support))
            && ((color_space_support &
                  DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT)
               == DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
#endif
      {
#ifdef __cplusplus
         if (FAILED(chain_handle->SetColorSpace1(color_space)))
#else
         if (FAILED(chain_handle->lpVtbl->SetColorSpace1(chain_handle, color_space)))
#endif
         {
            RARCH_ERR("[DXGI] Failed to set DXGI swapchain colour space.\n");
            /* TODO/FIXME/CLARIFICATION: Was this fall-through intentional?
             * Should chain color space still be set even when this fails?
             * Going to assume this was wrong and early return instead
             */
            return;
         }

         *chain_color_space = color_space;
      }
   }
   video_driver_set_hdr_output_mode(
         *chain_color_space == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
         ? 1 : (*chain_color_space == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709
         ? 2 : 0));
}

void dxgi_hdr_outcome_publish(bool hdr_on, DXGI_COLOR_SPACE_TYPE wanted,
      DXGI_COLOR_SPACE_TYPE made, unsigned asked)
{
   unsigned made_mode =
        (made == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) ? 1
      : (made == DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)    ? 2 : 0;
   video_driver_set_hdr_main_outcome(video_hdr_outcome_table(made_mode,
         asked, 1, 2, video_hdr_outcome_why(hdr_on && made == wanted,
            video_driver_hdr_display())));
}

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
)
{
   /* Rec2020 */
   static const display_chromaticities_t chroma     =
      { 0.70800f, 0.29200f, 0.17000f, 0.79700f, 0.13100f, 0.04600f, 0.31270f, 0.32900f };
   DXGI_HDR_METADATA_HDR10 hdr10_meta_data          = {0};
   /* The driver's fixed values unless Use Display Peak supplies the
    * display's (@display_peak, 0 when it does not) */
   if (display_peak > 0.0f)
   {
      max_output_nits = display_peak;
      max_cll         = display_peak;
      if (max_fall > display_peak)
         max_fall     = display_peak;
   }

   if (!handle)
      return;
   /* SetHDRMetaData is IDXGISwapChain4's; a swapchain without it has
    * no HDR metadata to set or to clear. */
   if (!dxgi_swapchain_implements(handle, &libretro_IID_IDXGISwapChain4))
      return;

   /* Only HDR10 takes metadata. Otherwise what an HDR10 chain was given
    * is cleared: a refusal costs nothing, as no other colour space
    * reads it, and some runtimes refuse where there is no HDR. */
   if (     !hdr_supported
         || chain_bit_depth   != DXGI_SWAPCHAIN_BIT_DEPTH_10
         || chain_color_space != DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)
   {
#ifdef __cplusplus
      handle->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_NONE, 0, NULL);
#else
      handle->lpVtbl->SetHDRMetaData(handle,
            DXGI_HDR_METADATA_TYPE_NONE, 0, NULL);
#endif
      return;
   }

   /* Set the HDR meta data */
   hdr10_meta_data.RedPrimary[0]                =
      (UINT16)(chroma.red_x * 50000.0f);
   hdr10_meta_data.RedPrimary[1]                =
      (UINT16)(chroma.red_y * 50000.0f);
   hdr10_meta_data.GreenPrimary[0]              =
      (UINT16)(chroma.green_x * 50000.0f);
   hdr10_meta_data.GreenPrimary[1]              =
      (UINT16)(chroma.green_y * 50000.0f);
   hdr10_meta_data.BluePrimary[0]               =
      (UINT16)(chroma.blue_x * 50000.0f);
   hdr10_meta_data.BluePrimary[1]               =
      (UINT16)(chroma.blue_y * 50000.0f);
   hdr10_meta_data.WhitePoint[0]                =
      (UINT16)(chroma.white_x * 50000.0f);
   hdr10_meta_data.WhitePoint[1]                =
      (UINT16)(chroma.white_y * 50000.0f);
   hdr10_meta_data.MaxMasteringLuminance        =
      (UINT)(max_output_nits);              /* Units: 1 nit */
   hdr10_meta_data.MinMasteringLuminance        =
      (UINT)(min_output_nits * 10000.0f);   /* Units: 0.0001 nits */
   hdr10_meta_data.MaxContentLightLevel         =
      (UINT16)(max_cll);
   hdr10_meta_data.MaxFrameAverageLightLevel    =
      (UINT16)(max_fall);

#ifdef __cplusplus
   if (FAILED(handle->SetHDRMetaData(
               DXGI_HDR_METADATA_TYPE_HDR10, sizeof(DXGI_HDR_METADATA_HDR10), &hdr10_meta_data)))
#else
   if (FAILED(handle->lpVtbl->SetHDRMetaData(handle,
               DXGI_HDR_METADATA_TYPE_HDR10, sizeof(DXGI_HDR_METADATA_HDR10), &hdr10_meta_data)))
#endif
   {
      RARCH_ERR("[DXGI] Failed to set HDR meta data for HDR10.\n");
      return;
   }
}

/* ------------------------------------------------------------------ *
 *  HDR readback: CPU-side HDR -> SDR decoder
 *
 *  Called from video driver read_viewport implementations when the
 *  swapchain is in an HDR format.  Mirrors the forward HDR path in
 *  hdr_sm5.hlsl.h but runs inverse, on the CPU, producing SDR BGR24 or BGRX.
 *
 *  The CPU path keeps the driver-side code simple (no extra PSO,
 *  intermediate render target, descriptor heap slot, or resize
 *  handling).  A future revision can move this to a GPU tonemap pass
 *  behind the same signature without caller changes.
 * ------------------------------------------------------------------ */

#include <math.h>
#include <stdint.h>
#include <formats/rpng.h>
#include <math/float16.h>

/* ST.2084 (PQ) EOTF.  Input is the non-linear PQ code value in [0,1];
 * output is linear light normalized so 1.0 == 10000 nits. */
static INLINE float dxgi_st2084_to_linear(float pq)
{
   static const float m1_inv = 1.0f / 0.1593017578f;
   static const float m2_inv = 1.0f / 78.84375f;
   static const float c1     = 0.8359375f;
   static const float c2     = 18.8515625f;
   static const float c3     = 18.6875f;
   float Np, num, den;

   if (pq <= 0.0f)
      return 0.0f;
   Np  = powf(pq, m2_inv);
   num = Np - c1;
   if (num < 0.0f)
      num = 0.0f;
   den = c2 - c3 * Np;
   if (den <= 0.0f)
      return 0.0f;
   return powf(num / den, m1_inv);
}

/* Linear [0,1] -> sRGB encoded [0,1].  Standard sRGB OETF. */
static INLINE float dxgi_linear_to_srgb(float l)
{
   if (l <= 0.0f)
      return 0.0f;
   if (l >= 1.0f)
      return 1.0f;
   if (l <= 0.0031308f)
      return l * 12.92f;
   return 1.055f * powf(l, 1.0f / 2.4f) - 0.055f;
}

/* HDR10 has only 1024 codes. Keep the table local to the capture so
 * simultaneous readbacks need no shared mutable state. For small
 * rectangles evaluate only the requested codes. */
static const float *dxgi_pq_table(float *table, unsigned width,
      unsigned height, float scale)
{
   unsigned i;
   if ((size_t)width * height < 1024)
      return NULL;
   for (i = 0; i < 1024; i++)
      table[i] = dxgi_st2084_to_linear((float)i * (1.0f / 1023.0f)) * scale;
   return table;
}

static INLINE float dxgi_pq_value(const float *table, unsigned code, float scale)
{
   return table ? table[code]
         : dxgi_st2084_to_linear((float)code * (1.0f / 1023.0f)) * scale;
}

/* BT.2020 -> BT.709 colour-primary rotation.  Matches k2020to709 in
 * the forward HLSL/GLSL shaders. */
static INLINE void dxgi_rec2020_to_rec709(float *r, float *g, float *b)
{
   float R = *r, G = *g, B = *b;
   *r =  1.6604910f * R + -0.5876411f * G + -0.0728499f * B;
   *g = -0.1245505f * R +  1.1328999f * G + -0.0083494f * B;
   *b = -0.0181508f * R + -0.1005789f * G +  1.1187297f * B;
}

static INLINE uint8_t dxgi_float_to_unorm8(float x)
{
   int v;
   if (x <= 0.0f) return 0;
   if (x >= 1.0f) return 255;
   v = (int)(x * 255.0f + 0.5f);
   if (v < 0)   v = 0;
   if (v > 255) v = 255;
   return (uint8_t)v;
}

/* Reserve whole rows at the end of traversal for one entry per
 * binary16 bit pattern. Convert those rows directly after the last
 * lookup. Small rectangles cannot amortize building the table. */
static unsigned dxgi_half_lookup_rows(unsigned width, unsigned height)
{
   if ((size_t)width * height < 65536)
      return 0;
   /* Each pixel provides at least three table entries. */
   return height - (1 + (65535 / 3) / width);
}

/* Negative values and NaNs contribute black. Positive binary16 codes
 * through infinity sort in brightness order. */
static INLINE uint16_t dxgi_half_positive(uint16_t code)
{
   return code <= 0x7c00 ? code : 0;
}

static INLINE float dxgi_half_peak(const uint16_t *src)
{
   uint16_t peak = dxgi_half_positive(src[0]);
   uint16_t g    = dxgi_half_positive(src[1]);
   uint16_t b    = dxgi_half_positive(src[2]);
   float lvl;
   if (g > peak) peak = g;
   if (b > peak) peak = b;
   lvl = retro_half_to_float(peak) * 80.0f;
   return lvl > 10000.0f ? 10000.0f : lvl;
}

static bool dxgi_hdr_readback(
      DXGI_FORMAT  src_format,
      const void*  src_data,
      unsigned     src_pitch,
      unsigned     src_x,
      unsigned     width,
      unsigned     height,
      float        paper_white_nits,
      uint8_t*     output, int stride, bool bgrx)
{
   unsigned y, x;
   unsigned step = bgrx ? 4 : 3;

   if (!src_data || !output || !width || !height)
      return false;
   if (paper_white_nits < 1.0f)
      paper_white_nits = 200.0f;   /* sane fallback if UBO not populated */

   if (src_format == DXGI_FORMAT_R10G10B10A2_UNORM)
   {
      /* HDR10 PQ.  Pixel layout per D3D: 10R | 10G | 10B | 2A (LSB to
       * MSB inside the uint32), so:
       *   R =  bits 0..9     (code & 0x3FF)
       *   G =  bits 10..19  ((code >> 10) & 0x3FF)
       *   B =  bits 20..29  ((code >> 20) & 0x3FF) */
      const uint8_t* src_row = (const uint8_t*)src_data;

      const float scale = 10000.0f / paper_white_nits;
      float values[1024];
      const float *pq = dxgi_pq_table(values, width, height, scale);
      for (y = 0; y < height; y++, src_row += src_pitch)
      {
         uint8_t* dst = output + (ptrdiff_t)y * stride;
         const uint32_t* src = (const uint32_t*)src_row + src_x;
         for (x = 0; x < width; x++)
         {
            uint32_t px = src[x];
            float r = dxgi_pq_value(pq, px & 0x3FFu, scale);
            float g = dxgi_pq_value(pq, (px >> 10) & 0x3FFu, scale);
            float b = dxgi_pq_value(pq, (px >> 20) & 0x3FFu, scale);
            /* BT.2020 -> BT.709 so the final sRGB encode is meaningful. */
            dxgi_rec2020_to_rec709(&r, &g, &b);
            /* Peak and paper white are equal, so the inverse tone
             * map is the identity. The sRGB conversion clamps to [0,1]. */
            dst[step * x + 0] = dxgi_float_to_unorm8(dxgi_linear_to_srgb(b));
            dst[step * x + 1] = dxgi_float_to_unorm8(dxgi_linear_to_srgb(g));
            dst[step * x + 2] = dxgi_float_to_unorm8(dxgi_linear_to_srgb(r));
            if (bgrx)
               dst[step * x + 3] = 255;
         }
      }
      return true;
   }

   if (src_format == DXGI_FORMAT_R16G16B16A16_FLOAT)
   {
      /* scRGB: linear BT.709, FP16, 1.0 == 80 nits.
       * Undo the forward scale of (paper_white / 80) so SDR 1.0 == 1.0. */
      const uint8_t* src_row = (const uint8_t*)src_data;
      const float inv_scale  = 80.0f / paper_white_nits;
      unsigned rows = dxgi_half_lookup_rows(width, height);

      /* Clipped recordings may have padding that belongs to the caller. */
      if (rows && (stride == (int)(step * width)
               || stride == -(int)(step * width)))
      {
         uint8_t *table = output + (ptrdiff_t)(stride < 0
               ? height - 1 : rows) * stride;
         memset(table + 0x7c01, 0, 65536 - 0x7c01);
         for (x = 0; x <= 0x7c00; x++)
            table[x] = dxgi_float_to_unorm8(dxgi_linear_to_srgb(
                     retro_half_to_float((uint16_t)x) * inv_scale));
         for (y = 0; y < rows; y++, src_row += src_pitch)
         {
            uint8_t *dst = output + (ptrdiff_t)y * stride;
            const uint16_t *src = (const uint16_t*)src_row + src_x * 4;
            for (x = 0; x < width; x++, src += 4, dst += step)
            {
               dst[0] = table[src[2]];
               dst[1] = table[src[1]];
               dst[2] = table[src[0]];
               if (bgrx)
                  dst[3] = 255;
            }
         }
         output += (ptrdiff_t)rows * stride;
         height -= rows;
      }

      for (y = 0; y < height; y++, src_row += src_pitch)
      {
         uint8_t* dst = output + (ptrdiff_t)y * stride;
         const uint16_t* src = (const uint16_t*)src_row + src_x * 4;
         for (x = 0; x < width; x++)
         {
            float r = retro_half_to_float(dxgi_half_positive(src[4 * x + 0])) * inv_scale;
            float g = retro_half_to_float(dxgi_half_positive(src[4 * x + 1])) * inv_scale;
            float b = retro_half_to_float(dxgi_half_positive(src[4 * x + 2])) * inv_scale;
            /* scRGB carries legal negative values for out-of-gamut
             * colours; clamping in LinearToSRGB handles them. */
            dst[step * x + 0] = dxgi_float_to_unorm8(dxgi_linear_to_srgb(b));
            dst[step * x + 1] = dxgi_float_to_unorm8(dxgi_linear_to_srgb(g));
            dst[step * x + 2] = dxgi_float_to_unorm8(dxgi_linear_to_srgb(r));
            if (bgrx)
               dst[step * x + 3] = 255;
         }
      }
      return true;
   }

   return false;
}

/* ST.2084 (PQ) inverse-EOTF: normalised linear [0,1] -> PQ code [0,1].
 * Constants match dxgi_st2084_to_linear above and the forward HDR
 * shader pipeline. */
static INLINE float dxgi_st2084_encode(float v)
{
   const float m1 = 0.1593017578125f;
   const float m2 = 78.84375f;
   const float c1 = 0.8359375f;
   const float c2 = 18.8515625f;
   const float c3 = 18.6875f;
   float yp;
   if (v < 0.0f) v = 0.0f;
   else if (v > 1.0f) v = 1.0f;
   yp = powf(v, m1);
   return powf((c1 + c2 * yp) / (1.0f + c3 * yp), m2);
}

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
      float*       out_max_fall)
{
   unsigned y, x;
   float    max_cll  = 0.0f;
   double   sum_fall = 0.0;
   unsigned full_height = height;

   if (!src_data || !dst_rgb48 || !width || !height)
      return false;

   if (src_format == DXGI_FORMAT_R10G10B10A2_UNORM)
   {
      float values[1024];
      const float *pq = dxgi_pq_table(values, width, height, 10000.0f);
      const uint8_t* src_row = (const uint8_t*)src_data
            + (size_t)src_pitch * src_y;

      for (y = 0; y < height; y++, src_row += src_pitch)
      {
         uint16_t* dst = dst_rgb48 + 3 * (size_t)(height - y - 1) * width;
         const uint32_t* src = (const uint32_t*)src_row + src_x;
         for (x = 0; x < width; x++)
         {
            /* R10G10B10A2_UNORM: R[9:0] G[19:10] B[29:20] A[31:30] --
             * same channel placement as Vulkan's A2B10G10R10. */
            uint32_t px = src[x];
            uint32_t r  = (px      ) & 0x3FFu;
            uint32_t g  = (px >> 10) & 0x3FFu;
            uint32_t b  = (px >> 20) & 0x3FFu;
            uint32_t mx;
            float    lvl;
            /* 10->16 bit, replicating high bits so 0x3FF -> 0xFFFF. */
            dst[3 * x + 0] = (uint16_t)((r << 6) | (r >> 4));
            dst[3 * x + 1] = (uint16_t)((g << 6) | (g >> 4));
            dst[3 * x + 2] = (uint16_t)((b << 6) | (b >> 4));
            /* Light level = brightest channel decoded from PQ to nits. */
            mx  = r; if (g > mx) mx = g; if (b > mx) mx = b;
            lvl = dxgi_pq_value(pq, mx, 10000.0f);
            if (lvl > max_cll) max_cll = lvl;
            sum_fall += lvl;
         }
      }
   }
   else if (src_format == DXGI_FORMAT_R16G16B16A16_FLOAT)
   {
      const uint8_t* src_row = (const uint8_t*)src_data
            + (size_t)src_pitch * src_y;
      unsigned rows = dxgi_half_lookup_rows(width, height);
      if (rows)
      {
         /* RGB48 is bottom-up. Its low addresses are written last. */
         uint16_t *table = dst_rgb48;
         memset(table + 0x7c01, 0, (65536 - 0x7c01) * sizeof(*table));
         for (x = 0; x <= 0x7c00; x++)
            table[x] = (uint16_t)(dxgi_st2084_encode(
                     retro_half_to_float((uint16_t)x) * (80.0f / 10000.0f))
                  * 65535.0f + 0.5f);
         for (y = 0; y < rows; y++, src_row += src_pitch)
         {
            uint16_t *dst = dst_rgb48 + 3 * (size_t)(height - y - 1) * width;
            const uint16_t *src = (const uint16_t*)src_row + (size_t)src_x * 4;
            for (x = 0; x < width; x++, src += 4, dst += 3)
            {
               float lvl = dxgi_half_peak(src);
               if (lvl > max_cll) max_cll = lvl;
               sum_fall += lvl;
               dst[0] = table[src[0]];
               dst[1] = table[src[1]];
               dst[2] = table[src[2]];
            }
         }
         height -= rows;
      }

      for (y = 0; y < height; y++, src_row += src_pitch)
      {
         uint16_t* dst = dst_rgb48 + 3 * (size_t)(height - y - 1) * width;
         const uint16_t* src = (const uint16_t*)src_row + (size_t)src_x * 4;
         for (x = 0; x < width; x++)
         {
            /* scRGB: linear Rec.709, 1.0 = 80 nits.  Decode the halves,
             * scale to absolute nits, PQ-encode into 16 bit.  Extended
             * range (negatives, >10000 nits) clamps -- unavoidable for
             * a UNORM PNG. */
            float r = retro_half_to_float(dxgi_half_positive(src[x * 4 + 0]));
            float g = retro_half_to_float(dxgi_half_positive(src[x * 4 + 1]));
            float b = retro_half_to_float(dxgi_half_positive(src[x * 4 + 2]));
            float lvl;
            float nr = r * (80.0f / 10000.0f);
            float ng = g * (80.0f / 10000.0f);
            float nb = b * (80.0f / 10000.0f);
            dst[3 * x + 0] = (uint16_t)(dxgi_st2084_encode(nr) * 65535.0f + 0.5f);
            dst[3 * x + 1] = (uint16_t)(dxgi_st2084_encode(ng) * 65535.0f + 0.5f);
            dst[3 * x + 2] = (uint16_t)(dxgi_st2084_encode(nb) * 65535.0f + 0.5f);
            lvl = r;
            if (g > lvl) lvl = g;
            if (b > lvl) lvl = b;
            lvl *= 80.0f;
            if (lvl > 10000.0f) lvl = 10000.0f;
            if (lvl > max_cll) max_cll = lvl;
            sum_fall += lvl;
         }
      }
   }
   else
      return false;

   if (out_max_cll)
      *out_max_cll  = max_cll;
   if (out_max_fall)
      *out_max_fall = (float)(sum_fall / ((double)width * (double)full_height));
   return true;
}

void dxgi_hdr_meta_fill(
      struct rpng_hdr_metadata *meta,
      bool         is_scrgb,
      float        max_cll,
      float        max_fall,
      float        max_luminance,
      float        min_luminance)
{
   if (!meta)
      return;

   memset(meta, 0, sizeof(*meta));
   meta->colour_primaries      = is_scrgb ? 1 : 9;
   meta->transfer_function     = 16; /* SMPTE ST 2084 (PQ) */
   meta->matrix_coefficients   = 0;  /* RGB (must be 0 for PNG) */
   meta->video_full_range_flag = 1;

   meta->max_cll               = max_cll;
   meta->max_fall              = max_fall;

   meta->write_mdcv            = 1;
   if (is_scrgb)
   {
      /* Rec.709 primaries. */
      meta->primary_chromaticity[0][0] = 0.640f; meta->primary_chromaticity[0][1] = 0.330f;
      meta->primary_chromaticity[1][0] = 0.300f; meta->primary_chromaticity[1][1] = 0.600f;
      meta->primary_chromaticity[2][0] = 0.150f; meta->primary_chromaticity[2][1] = 0.060f;
   }
   else
   {
      /* Rec.2020 primaries. */
      meta->primary_chromaticity[0][0] = 0.708f; meta->primary_chromaticity[0][1] = 0.292f;
      meta->primary_chromaticity[1][0] = 0.170f; meta->primary_chromaticity[1][1] = 0.797f;
      meta->primary_chromaticity[2][0] = 0.131f; meta->primary_chromaticity[2][1] = 0.046f;
   }
   meta->white_point[0] = 0.3127f; meta->white_point[1] = 0.3290f; /* D65 */
   meta->max_luminance  = max_luminance;
   meta->min_luminance  = min_luminance;
}
#endif

bool dxgi_readback_pixels(uint8_t *dst, const void *data, unsigned pitch,
      DXGI_FORMAT format, unsigned tex_w, unsigned tex_h,
      const struct video_viewport *vp, bool bgrx, float paper_white)
{
   const uint8_t *src = (const uint8_t*)data;
   unsigned w = VIDEO_SCALE_W(vp->dims);
   unsigned h = VIDEO_SCALE_H(vp->dims);
   int ox = VIDEO_POS_X(vp->pos);
   int oy = VIDEO_POS_Y(vp->pos);
   unsigned x = ox > 0 ? ox : 0;
   unsigned y = oy > 0 ? oy : 0;
   int stride;

   if (!src || !dst || !w || !h)
      return false;
   if (bgrx)
   {
      /* Record the entire viewport. Keep clipped margins black and
       * preserve the recorder's row pitch even for partial rows. */
      unsigned left = ox < 0 ? -ox : 0;
      unsigned top  = oy < 0 ? -oy : 0;
      stride = (int)w * 4;
      if (left || top || x + w > tex_w || y + h > tex_h)
      {
         memset(dst, 0, (size_t)stride * h);
         if (left >= w || top >= h || x >= tex_w || y >= tex_h)
            return true;
         dst += (size_t)top * stride + left * 4;
         w -= left;
         h -= top;
         if (w > tex_w - x)
            w = tex_w - x;
         if (h > tex_h - y)
            h = tex_h - y;
      }
   }
   else
   {
      /* Screenshots use the clamped size and bottom-up BGR24. */
      if (w > VIDEO_SCALE_W(vp->full_dims))
         w = VIDEO_SCALE_W(vp->full_dims);
      if (h > VIDEO_SCALE_H(vp->full_dims))
         h = VIDEO_SCALE_H(vp->full_dims);
      dxgi_readback_clamp_window(tex_w, tex_h, &x, &y, &w, &h);
      if (!w || !h)
         return false;
      dst += (size_t)(h - 1) * w * 3;
      stride = -(int)w * 3;
   }

#ifndef HAVE_DXGI_HDR
   (void)paper_white;
#endif
   src += (size_t)y * pitch;
   switch (format)
   {
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
         if (bgrx)
            conv_copy_32(dst, src + x * 4, w, h, stride, pitch);
         else
            conv_argb8888_bgr24(dst, src + x * 4, w, h, stride, pitch);
         break;
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
         if (bgrx)
            conv_argb8888_abgr8888(dst, src + x * 4, w, h, stride, pitch);
         else
            conv_abgr8888_bgr24(dst, src + x * 4, w, h, stride, pitch);
         break;
#ifdef HAVE_DXGI_HDR
      case DXGI_FORMAT_R10G10B10A2_UNORM:
      case DXGI_FORMAT_R16G16B16A16_FLOAT:
         return dxgi_hdr_readback(format, src, pitch, x, w, h,
               paper_white, dst, stride, bgrx);
#endif
      default:
         RARCH_ERR("[DXGI] Unexpected readback format %u.\n", (unsigned)format);
         return false;
   }
   return true;
}

const uint8_t *dxgi_screenshot_rows(uint8_t *rows, ptrdiff_t *pitch,
      DXGI_FORMAT *format, unsigned dims, float paper_white,
      uint8_t **converted)
{
   struct video_viewport vp;
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);

   switch (*format)
   {
      case DXGI_FORMAT_B8G8R8A8_UNORM:
      case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
         return rows;
      case DXGI_FORMAT_R8G8B8A8_UNORM:
      case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
         conv_argb8888_abgr8888(rows, rows, (int)width, (int)height,
               (int)*pitch, (int)*pitch);
         *format = DXGI_FORMAT_B8G8R8A8_UNORM;
         return rows;
      default:
         break;
   }
   if (!*converted)
   {
      memset(&vp, 0, sizeof(vp));
      vp.pos       = VIDEO_POS_PACK(0, 0);
      vp.dims      = dims;
      vp.full_dims = dims;
      if (!(*converted = (uint8_t*)malloc((size_t)width * height * 4)))
         return NULL;
      if (!dxgi_readback_pixels(*converted, rows, (unsigned)*pitch, *format,
               width, height, &vp, true, paper_white))
      {
         free(*converted);
         *converted = NULL;
         return NULL;
      }
   }
   *pitch = (ptrdiff_t)width * 4;
   return *converted;
}

#ifdef HAVE_DXGI_HDR
bool dxgi_screenshot_is_hdr(DXGI_FORMAT format)
{
   if (format == DXGI_FORMAT_R10G10B10A2_UNORM)
   {
      hdr_readback_light_t light = {0};
      hdr_readback_row_pq10(NULL, NULL, 0, false, &light);
      return true;
   }
   return format == DXGI_FORMAT_R16G16B16A16_FLOAT;
}

void dxgi_screenshot_rows_hdr(uint16_t *rgb, const uint8_t *rows,
      size_t pitch, DXGI_FORMAT format, unsigned dims, float max_nits,
      float min_nits, struct rpng_hdr_metadata *meta)
{
   hdr_readback_light_t light = {0};
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   bool scrgb      = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
   unsigned y;

   if (scrgb)
      hdr_readback_half_rect(rgb, rows, pitch, width, height, false, &light);
   else
      for (y = 0; y < height; y++)
         hdr_readback_row_pq10(rgb + (size_t)y * width * 3,
               (const uint32_t*)(rows + y * pitch), width, false, &light);
   dxgi_hdr_meta_fill(meta, scrgb, light.max,
         hdr_readback_average(&light, width, height), max_nits, min_nits);
}
#endif
