/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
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

#define WIN32_LEAN_AND_MEAN

/* Must be defined BEFORE any Windows headers are pulled in, otherwise
 * the SDK locks in the toolchain default (which on older mingw-w64
 * runtimes is below 0x0601), and the QueryDisplayConfig code path in
 * win32_display_server_get_refresh_rate() gets compiled out, returning
 * a hardcoded 0.0f. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601 /* Windows 7 */
#endif
#ifndef _WIN32_WINDOWS
#define _WIN32_WINDOWS 0x0601
#endif

/* QueryDisplayConfig and friends are Windows 7+. The SDK shipped
 * with VS2005 (and some older mingw-w64 versions) does not declare
 * QDC_DATABASE_CURRENT, even though the runtime symbols are loaded
 * via GetProcAddress when HAVE_DYLIB is set. Provide a fallback so
 * the code compiles on those toolchains; on a modern SDK this is a
 * no-op since the symbol is already defined in wingdi.h. */
#ifndef QDC_ONLY_ACTIVE_PATHS
#define QDC_ONLY_ACTIVE_PATHS 0x00000002
#endif
#define DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE_CUSTOM 1
#ifndef QDC_DATABASE_CURRENT
#define QDC_DATABASE_CURRENT 0x00000004
#endif

/* VC6 needs objbase included before initguid, but nothing else does */
#include <objbase.h>
#include <initguid.h>
#include <windows.h>
#include <ntverp.h>

/* objbase.h declares this as an enumerator where it has it at all;
 * the oldest SDKs this builds against do not, so it is defined only
 * after that header has been seen. */
#ifndef COINIT_DISABLE_OLE1DDE
#define COINIT_DISABLE_OLE1DDE 0x4
#endif

/* not in the Windows SDK MSVC 2005 ships */
#ifndef DM_INTERLACED
#define DM_INTERLACED 0x00000002
#endif

#ifndef COBJMACROS
#define COBJMACROS
#define COBJMACROS_DEFINED
#endif
/* We really just want shobjidl.h, but there's no way to detect its existence at compile time (especially with mingw). however shlobj happens to include it for us when it's supported, which is easier. */
#include <shlobj.h>
#ifdef COBJMACROS_DEFINED
#undef COBJMACROS
#endif

#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <string/stdstring.h>
#ifdef HAVE_VIDEO_WINDOWS
#include <encodings/utf.h>
#endif

#include "../video_display_server.h"
#include "../gfx_media_display.h"
#include "../common/win32_common.h"
#ifdef HAVE_MODELINE
#include "win32_modeline.h"
#include "../../verbosity.h"
#endif

#ifdef __ITaskbarList3_INTERFACE_DEFINED__
#define HAS_TASKBAR_EXT

/* MSVC really doesn't want CINTERFACE to be used
 * with shobjidl for some reason, but since we use C++ mode,
 * we need a workaround... so use the names of the
 * COBJMACROS functions instead. */
#if defined(__cplusplus) && !defined(CINTERFACE)
#define ITaskbarList3_HrInit(x) (x)->HrInit()
#define ITaskbarList3_Release(x) (x)->Release()
#define ITaskbarList3_SetProgressState(a, b, c) (a)->SetProgressState(b, c)
#define ITaskbarList3_SetProgressValue(a, b, c, d) (a)->SetProgressValue(b, c, d)
#endif

/*
   NOTE: When an application displays a window,
   its taskbar button is created by the system.
   When the button is in place, the taskbar sends a
   TaskbarButtonCreated message to the window.
   Its value is computed by calling RegisterWindowMessage(
   L("TaskbarButtonCreated")).
   That message must be received by your application before
   it calls any ITaskbarList3 method.
 */
#endif

enum dispserv_win32_flags
{
   DISPSERV_WIN32_FLAG_DECORATIONS = (1 << 0)
};

#ifdef HAVE_MODELINE
/* Modeline application state: the bound display device, the vendor
 * timing path picked at open, and the desktop DEVMODE to restore. */
typedef struct
{
   win32_modeline_backend_t backend;
   DEVMODEA devmode;
   bool opened;
   bool has_backend;
   bool keep_changes;
   bool lock_unsupported_modes;
   char device_name[32];
   char device_id[128];
   char device_key[128];
} win32_modeline_t;
#endif

typedef struct win32_display_mode
{
   struct win32_display_mode *next;
   DEVMODE original;
   DEVMODE applied;
   TCHAR device[CCHDEVICENAME];
} win32_display_mode_t;

typedef struct
{
#ifdef HAS_TASKBAR_EXT
   ITaskbarList3 *taskbar_list;
   /* This server's own reference on the apartment the taskbar
    * interface lives in, so the interface outlives whatever else
    * initialised COM (see the init below). */
   bool com_inited;
#endif
#ifdef HAVE_MODELINE
   win32_modeline_t ml;
#endif
   win32_display_mode_t *modes;
   int crt_center;
   uint8_t flags;
} dispserv_win32_t;

static void win32_display_server_restore_modes(dispserv_win32_t *serv);

#ifdef HAVE_MODELINE
static void win32_display_server_modeline_close(void *data);
#endif

/* Display configuration structs for QueryDisplayConfig */
typedef struct DISPLAYCONFIG_RATIONAL_CUSTOM
{
   UINT32 Numerator;
   UINT32 Denominator;
} DISPLAYCONFIG_RATIONAL_CUSTOM;

typedef struct DISPLAYCONFIG_2DREGION_CUSTOM
{
   UINT32 cx;
   UINT32 cy;
} DISPLAYCONFIG_2DREGION_CUSTOM;

typedef struct DISPLAYCONFIG_VIDEO_SIGNAL_INFO_CUSTOM
{
   UINT64 pixelRate;
   DISPLAYCONFIG_RATIONAL_CUSTOM hSyncFreq;
   DISPLAYCONFIG_RATIONAL_CUSTOM vSyncFreq;
   DISPLAYCONFIG_2DREGION_CUSTOM activeSize;
   DISPLAYCONFIG_2DREGION_CUSTOM totalSize;
   union
   {
      struct
      {
         UINT32 videoStandard      :16;
         UINT32 vSyncFreqDivider   :6;
         UINT32 reserved           :10;
      } AdditionalSignalInfo;
      UINT32 videoStandard;
   } dummyunionname;
   UINT32 scanLineOrdering;
} DISPLAYCONFIG_VIDEO_SIGNAL_INFO_CUSTOM;

typedef struct DISPLAYCONFIG_TARGET_MODE_CUSTOM
{
   DISPLAYCONFIG_VIDEO_SIGNAL_INFO_CUSTOM targetVideoSignalInfo;
} DISPLAYCONFIG_TARGET_MODE_CUSTOM;

typedef struct DISPLAYCONFIG_PATH_SOURCE_INFO_CUSTOM
{
   LUID adapterId;
   UINT32 id;
   union
   {
      UINT32 modeInfoIdx;
      struct
      {
         UINT32 cloneGroupId       :16;
         UINT32 sourceModeInfoIdx  :16;
      } dummystructname;
   } dummyunionname;
   UINT32 statusFlags;
} DISPLAYCONFIG_PATH_SOURCE_INFO_CUSTOM;

typedef struct DISPLAYCONFIG_DESKTOP_IMAGE_INFO_CUSTOM
{
   POINTL PathSourceSize;
   RECTL DesktopImageRegion;
   RECTL DesktopImageClip;
} DISPLAYCONFIG_DESKTOP_IMAGE_INFO_CUSTOM;

typedef struct DISPLAYCONFIG_SOURCE_MODE_CUSTOM
{
   UINT32 width;
   UINT32 height;
   UINT32 pixelFormat;
   POINTL position;
} DISPLAYCONFIG_SOURCE_MODE_CUSTOM;

typedef struct DISPLAYCONFIG_MODE_INFO_CUSTOM
{
   UINT32 infoType;
   UINT32 id;
   LUID adapterId;
   union
   {
      DISPLAYCONFIG_TARGET_MODE_CUSTOM targetMode;
      DISPLAYCONFIG_SOURCE_MODE_CUSTOM sourceMode;
      DISPLAYCONFIG_DESKTOP_IMAGE_INFO_CUSTOM desktopImageInfo;
   } dummyunionname;
} DISPLAYCONFIG_MODE_INFO_CUSTOM;

typedef struct DISPLAYCONFIG_PATH_TARGET_INFO_CUSTOM
{
   LUID adapterId;
   UINT32 id;
   union
   {
      UINT32 modeInfoIdx;
      struct
      {
         UINT32 desktopModeInfoIdx :16;
         UINT32 targetModeInfoIdx  :16;
      } dummystructname;
   } dummyunionname;
   UINT32 outputTechnology;
   UINT32 rotation;
   UINT32 scaling;
   DISPLAYCONFIG_RATIONAL_CUSTOM refreshRate;
   UINT32 scanLineOrdering;
   BOOL targetAvailable;
   UINT32 statusFlags;
} DISPLAYCONFIG_PATH_TARGET_INFO_CUSTOM;

typedef struct DISPLAYCONFIG_PATH_INFO_CUSTOM
{
   DISPLAYCONFIG_PATH_SOURCE_INFO_CUSTOM sourceInfo;
   DISPLAYCONFIG_PATH_TARGET_INFO_CUSTOM targetInfo;
   UINT32 flags;
} DISPLAYCONFIG_PATH_INFO_CUSTOM;

typedef LONG (WINAPI *QUERYDISPLAYCONFIG)(UINT32, UINT32*, DISPLAYCONFIG_PATH_INFO_CUSTOM*, UINT32*, DISPLAYCONFIG_MODE_INFO_CUSTOM*, UINT32*);
typedef LONG (WINAPI *GETDISPLAYCONFIGBUFFERSIZES)(UINT32, UINT32*, UINT32*);
typedef UINT (WINAPI *GETDPIFORWINDOW)(HWND);
typedef HRESULT (WINAPI *GETSCALEFACTOR)(HMONITOR, int*);

#ifdef HAVE_VIDEO_WINDOWS
/* For DisplayConfigGetDeviceInfo, at the sizes Windows checks */
typedef struct DISPLAYCONFIG_DEVICE_INFO_HEADER_CUSTOM
{
   UINT32 type;
   UINT32 size;
   LUID adapterId;
   UINT32 id;
} DISPLAYCONFIG_DEVICE_INFO_HEADER_CUSTOM;

typedef struct DISPLAYCONFIG_SOURCE_DEVICE_NAME_CUSTOM
{
   DISPLAYCONFIG_DEVICE_INFO_HEADER_CUSTOM header;
   WCHAR viewGdiDeviceName[32];
} DISPLAYCONFIG_SOURCE_DEVICE_NAME_CUSTOM;

typedef struct DISPLAYCONFIG_TARGET_DEVICE_NAME_CUSTOM
{
   DISPLAYCONFIG_DEVICE_INFO_HEADER_CUSTOM header;
   UINT32 flags;
   UINT32 outputTechnology;
   UINT16 edidManufactureId;
   UINT16 edidProductCodeId;
   UINT32 connectorInstance;
   WCHAR monitorFriendlyDeviceName[64];
   WCHAR monitorDevicePath[128];
} DISPLAYCONFIG_TARGET_DEVICE_NAME_CUSTOM;

typedef struct DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_CUSTOM
{
   DISPLAYCONFIG_DEVICE_INFO_HEADER_CUSTOM header;
   UINT32 value;
   UINT32 colorEncoding;
   UINT32 bitsPerColorChannel;
} DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_CUSTOM;

#define DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME_CUSTOM 1
#define DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME_CUSTOM 2
#define DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_CUSTOM 9

typedef LONG (WINAPI *DISPLAYCONFIGGETDEVICEINFO)(DISPLAYCONFIG_DEVICE_INFO_HEADER_CUSTOM*);
#endif

static void *win32_display_server_init(void)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)calloc(1, sizeof(*dispserv));

   if (!dispserv)
      return NULL;

#ifdef HAS_TASKBAR_EXT
   /* A COM interface may only be released while the apartment it was
    * created in is still initialised, and the frontend's own
    * CoInitialize is undone before the drivers are torn down: the
    * taskbar interface was then released through a vtable in a module
    * that had already unloaded, which is a segfault on the way out
    * (call *0x10(%rax) - Release - with rax in a gone module). This
    * reference of our own keeps the apartment alive for exactly as
    * long as the interface, and is given back after the release
    * below. CoInitializeEx returns S_FALSE when the apartment is
    * already initialised, which still takes a reference. */
   dispserv->com_inited = SUCCEEDED(CoInitializeEx(NULL,
            COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
#ifdef __cplusplus
   /* When compiling in C++ mode, GUIDs
      are references instead of pointers */
   if (FAILED(CoCreateInstance(CLSID_TaskbarList, NULL,
               CLSCTX_INPROC_SERVER, IID_ITaskbarList3,
               (void**)&dispserv->taskbar_list)))
#else
   /* Mingw GUIDs are pointers
      instead of references since we're in C mode */
   if (FAILED(CoCreateInstance(&CLSID_TaskbarList, NULL,
               CLSCTX_INPROC_SERVER, &IID_ITaskbarList3,
               (void**)&dispserv->taskbar_list)))
#endif
   {
      dispserv->taskbar_list = NULL;
   }
   else
   {
      if (FAILED(ITaskbarList3_HrInit(dispserv->taskbar_list)))
         dispserv->taskbar_list = NULL;
   }
#endif

   return dispserv;
}

static void win32_display_server_destroy(void *data)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;

   if (!dispserv)
      return;

#ifdef HAVE_MODELINE
   win32_display_server_modeline_close(dispserv);
#endif

   win32_display_server_restore_modes(dispserv);

#ifdef HAS_TASKBAR_EXT
   if (dispserv->taskbar_list)
   {
      ITaskbarList3_Release(dispserv->taskbar_list);
      dispserv->taskbar_list = NULL;
   }
   if (dispserv->com_inited)
   {
      CoUninitialize();
      dispserv->com_inited = false;
   }
#endif

   free(dispserv);
}

static bool win32_display_server_set_window_opacity(
      void *data, unsigned opacity)
{
#ifdef HAVE_WINDOW_TRANSP
   settings_t *settings = config_get_ptr();
   return win32_window_set_opacity(win32_get_window(), opacity,
         settings->bools.video_fullscreen,
         settings->bools.video_windowed_vrr_workaround);
#else
   return false;
#endif
}

static bool win32_display_server_set_window_progress(
      void *data, int progress, bool finished)
{
   dispserv_win32_t *serv  = (dispserv_win32_t*)data;

   if (!serv)
      return false;

#ifdef HAS_TASKBAR_EXT
   {
      uint8_t win32_flags  = win32_get_flags();
      HWND hwnd            = win32_get_window();

      if (!serv->taskbar_list || !(win32_flags & WIN32_CMN_FLAG_TASKBAR_CREATED))
         return false;

      if (progress == -1)
      {
         if (ITaskbarList3_SetProgressState(
                  serv->taskbar_list, hwnd, TBPF_INDETERMINATE) != S_OK)
            return false;
      }
      else if (finished)
      {
         if (ITaskbarList3_SetProgressState(
                  serv->taskbar_list, hwnd, TBPF_NOPROGRESS) != S_OK)
            return false;
      }
      else if (progress >= 0)
      {
         if (ITaskbarList3_SetProgressState(
                  serv->taskbar_list, hwnd, TBPF_NORMAL) != S_OK)
            return false;

         if (ITaskbarList3_SetProgressValue(
                  serv->taskbar_list, hwnd, progress, 100) != S_OK)
            return false;
      }
   }
#endif

   return true;
}

static bool win32_display_server_set_window_decorations(void *data, bool on)
{
   dispserv_win32_t *serv = (dispserv_win32_t*)data;

   if (!serv)
      return false;

   serv->flags |= DISPSERV_WIN32_FLAG_DECORATIONS;

   /* menu_setting performs a reinit instead to properly
      * apply decoration changes */
   return true;
}

static bool win32_get_named_video_output(DEVMODE *dm, int mode,
      const TCHAR *device)
{
   memset(dm, 0, sizeof(DEVMODE));
   dm->dmSize = sizeof(DEVMODE);
   if (!device || !*device)
      return false;
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0500 /* Windows 2K and up */
   return EnumDisplaySettingsEx(device,
         (mode == -1) ? ENUM_CURRENT_SETTINGS : (DWORD)mode,
         dm, EDS_ROTATEDMODE) != 0;
#else
   return EnumDisplaySettings(device,
         (mode == -1) ? ENUM_CURRENT_SETTINGS : (DWORD)mode, dm) != 0;
#endif
}

static bool win32_display_mode_matches(const DEVMODE *a, const DEVMODE *b)
{
   if (a->dmPelsWidth != b->dmPelsWidth || a->dmPelsHeight != b->dmPelsHeight
         || a->dmBitsPerPel != b->dmBitsPerPel
         || a->dmDisplayFrequency != b->dmDisplayFrequency
         || a->dmDisplayFlags != b->dmDisplayFlags)
      return false;
#if _WIN32_WINNT >= 0x0500
   if (a->dmDisplayOrientation != b->dmDisplayOrientation
         || a->dmDisplayFixedOutput != b->dmDisplayFixedOutput
         || a->dmPosition.x != b->dmPosition.x
         || a->dmPosition.y != b->dmPosition.y)
      return false;
#endif
   return true;
}

static void win32_display_mode_restore(win32_display_mode_t *mode)
{
   DEVMODE current;
   if (win32_get_named_video_output(&current, -1, mode->device)
         && win32_display_mode_matches(&current, &mode->applied)
         && win32_change_display_settings((const char *)mode->device,
            &mode->original, CDS_TEST) == DISP_CHANGE_SUCCESSFUL)
      win32_change_display_settings((const char *)mode->device,
            &mode->original, 0);
}

static void win32_display_server_restore_modes(dispserv_win32_t *serv)
{
   win32_display_mode_t *mode = serv->modes;
   serv->modes = NULL;
   while (mode)
   {
      win32_display_mode_t *next = mode->next;
      /* Restore only the named output and only while our applied mode
       * remains current. A user or compositor change ends our ownership. */
      win32_display_mode_restore(mode);
      free(mode);
      mode = next;
   }
}

static bool win32_get_video_output_info(DEVMODE *dm, int mode,
      char *name, size_t len)
{
   MONITORINFOEX current_mon;
   HMONITOR hm_to_use = NULL;
   unsigned mon_id    = 0;
   bool found;

   memset(&current_mon, 0, sizeof(current_mon));
   win32_monitor_info(&current_mon, &hm_to_use, &mon_id);
   found = win32_get_named_video_output(dm, mode, current_mon.szDevice);
   if (found && name && len)
   {
#ifdef UNICODE
      char utf8[sizeof(current_mon.szDevice) * 3];
      if (!WideCharToMultiByte(CP_UTF8, 0, current_mon.szDevice, -1,
               utf8, sizeof(utf8), NULL, NULL))
         name[0] = '\0';
      else
         strlcpy(name, utf8, len);
#else
      strlcpy(name, current_mon.szDevice, len);
#endif
   }
   return found;
}

static bool win32_get_video_output(DEVMODE *dm, int mode)
{
   return win32_get_video_output_info(dm, mode, NULL, 0);
}

static bool win32_display_server_set_resolution(void *data,
      unsigned dims, int int_hz, float hz, int center, int monitor_index, int xoffset, int padjust)
{
   MONITORINFOEX current_mon;
   HMONITOR hm_to_use         = NULL;
   unsigned mon_id            = 0;
   DEVMODE dm                 = {0};
   DEVMODE original;
   win32_display_mode_t *saved = NULL;
   LONG res                   = 0;
   unsigned i                 = 0;
   unsigned curr_bpp          = 0;
#if _WIN32_WINNT >= 0x0500
   unsigned curr_orientation  = 0;
#endif
   dispserv_win32_t *serv     = (dispserv_win32_t*)data;

   if (!serv)
      return false;

   memset(&current_mon, 0, sizeof(current_mon));
   win32_monitor_info(&current_mon, &hm_to_use, &mon_id);
   if (!win32_get_named_video_output(&dm, -1, current_mon.szDevice))
      return false;

   original = dm;
   for (saved = serv->modes; saved; saved = saved->next)
      if (!memcmp(saved->device, current_mon.szDevice, sizeof(saved->device)))
         break;

   /* Used to stop super resolution bug */
   if (VIDEO_SCALE_W(dims) == dm.dmPelsWidth)
      VIDEO_SCALE_PUT_W(dims, 0);

   if (VIDEO_SCALE_W(dims) == 0)
      VIDEO_SCALE_PUT_W(dims, dm.dmPelsWidth);
   if (VIDEO_SCALE_H(dims) == 0)
      VIDEO_SCALE_PUT_H(dims, dm.dmPelsHeight);
   if (curr_bpp == 0)
      curr_bpp = dm.dmBitsPerPel;
   if (int_hz == 0)
      int_hz = dm.dmDisplayFrequency;
#if _WIN32_WINNT >= 0x0500
   if (curr_orientation == 0)
      curr_orientation = dm.dmDisplayOrientation;
#endif

   for (i = 0; win32_get_named_video_output(&dm, i, current_mon.szDevice); i++)
   {
      if (dm.dmPelsWidth        != VIDEO_SCALE_W(dims))
         continue;
      if (dm.dmPelsHeight       != VIDEO_SCALE_H(dims))
         continue;
      if (dm.dmBitsPerPel       != curr_bpp)
         continue;
      if (dm.dmDisplayFrequency != (DWORD)int_hz)
         continue;
#if _WIN32_WINNT >= 0x0500
      if (dm.dmDisplayOrientation != curr_orientation)
         continue;
      if (dm.dmDisplayFixedOutput != DMDFO_DEFAULT)
         continue;
#endif

      dm.dmFields |= DM_PELSWIDTH | DM_PELSHEIGHT
         | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
#if _WIN32_WINNT >= 0x0500
      dm.dmFields |= DM_DISPLAYORIENTATION;
#endif

      res = win32_change_display_settings((const char*)&current_mon.szDevice, &dm, CDS_TEST);

      switch (res)
      {
         case DISP_CHANGE_SUCCESSFUL:
         {
            win32_display_mode_t *owned = saved;
            if (!owned)
            {
               owned = (win32_display_mode_t *)calloc(1, sizeof(*owned));
               if (!owned)
                  return false;
               owned->original = original;
               memcpy(owned->device, current_mon.szDevice, sizeof(owned->device));
            }
            res = win32_change_display_settings((const char*)&current_mon.szDevice, &dm, 0);
            switch (res)
            {
               case DISP_CHANGE_SUCCESSFUL:
                  if (saved && !win32_display_mode_matches(&original, &saved->applied))
                     owned->original = original;
                  owned->applied = dm;
                  if (!saved)
                  {
                     owned->next = serv->modes;
                     serv->modes = owned;
                  }
                  return true;
               default:
                  break;
            }
            if (!saved)
               free(owned);
            break;
         }
         case DISP_CHANGE_RESTART:
            break;
         default:
            break;
      }
   }

   return false;
}

/* A playback lease is separate from serv->modes: it restores the mode
 * active just before playback, including a core's current fullscreen mode. */
static void *win32_display_server_begin_media_refresh(void *data,
      unsigned num, unsigned den)
{
   MONITORINFOEX mon;
   HMONITOR monitor = NULL;
   unsigned id = 0, i;
   DEVMODE original, candidate, best;
   video_display_config_t choices[2];
   win32_display_mode_t *lease;
   float selected, previous = 0.0f;
   unsigned dims;
   (void)data;

   if (!data || !num || !den)
      return NULL;
   memset(&mon, 0, sizeof(mon));
   win32_monitor_info(&mon, &monitor, &id);
   if (!win32_get_named_video_output(&original, -1, mon.szDevice))
      return NULL;
   dims = VIDEO_SCALE_PACK(original.dmPelsWidth, original.dmPelsHeight);
   memset(&best, 0, sizeof(best));
   memset(choices, 0, sizeof(choices));
   for (i = 0; win32_get_named_video_output(&candidate, i, mon.szDevice); i++)
   {
      if (candidate.dmPelsWidth != original.dmPelsWidth
            || candidate.dmPelsHeight != original.dmPelsHeight
            || candidate.dmBitsPerPel != original.dmBitsPerPel
            || (candidate.dmDisplayFlags & DM_INTERLACED))
         continue;
#if _WIN32_WINNT >= 0x0500
      if (candidate.dmDisplayOrientation != original.dmDisplayOrientation
            || candidate.dmDisplayFixedOutput != original.dmDisplayFixedOutput)
         continue;
#endif
      choices[0].dims = dims;
      choices[0].bpp = original.dmBitsPerPel;
      choices[0].refreshrate_float = previous;
      choices[1] = choices[0];
      choices[1].refreshrate_float = (float)candidate.dmDisplayFrequency;
      selected = gfx_media_display_rate(choices, 2, dims,
            original.dmBitsPerPel, num, den, (float)original.dmDisplayFrequency);
      if (selected > 0.0f && selected != previous)
      {
         best = candidate;
         previous = selected;
      }
   }
#if _WIN32_WINNT >= 0x0500
   best.dmPosition = original.dmPosition;
#endif
   if (!previous || win32_display_mode_matches(&best, &original))
      return NULL;
   lease = (win32_display_mode_t *)calloc(1, sizeof(*lease));
   if (!lease)
      return NULL;
   lease->original = original;
   lease->applied = best;
   memcpy(lease->device, mon.szDevice, sizeof(lease->device));
   if (win32_change_display_settings((const char *)lease->device,
            &lease->applied, CDS_TEST) != DISP_CHANGE_SUCCESSFUL
         || win32_change_display_settings((const char *)lease->device,
            &lease->applied, 0) != DISP_CHANGE_SUCCESSFUL)
   {
      free(lease);
      return NULL;
   }
   return lease;
}

static void win32_display_server_end_media_refresh(void *data, void *handle)
{
   win32_display_mode_t *lease = (win32_display_mode_t *)handle;
   (void)data;
   if (!lease)
      return;
   win32_display_mode_restore(lease);
   free(lease);
}

static bool win32_display_server_media_refresh_current(void *data, void *handle,
      unsigned num, unsigned den)
{
   win32_display_mode_t *lease = (win32_display_mode_t *)handle;
   MONITORINFOEX mon;
   HMONITOR monitor = NULL;
   unsigned id = 0;
   DEVMODE current;
   video_display_config_t mode;
   (void)data;
   if (!lease)
      return false;
   memset(&mode, 0, sizeof(mode));
   mode.dims = VIDEO_SCALE_PACK(lease->applied.dmPelsWidth, lease->applied.dmPelsHeight);
   mode.bpp = lease->applied.dmBitsPerPel;
   mode.refreshrate = lease->applied.dmDisplayFrequency;
   if (!gfx_media_display_rate(&mode, 1, mode.dims, mode.bpp, num, den,
            (float)mode.refreshrate))
      return false;
   memset(&mon, 0, sizeof(mon));
   win32_monitor_info(&mon, &monitor, &id);
   return !memcmp(mon.szDevice, lease->device, sizeof(lease->device))
      && win32_get_named_video_output(&current, -1, lease->device)
      && win32_display_mode_matches(&current, &lease->applied);
}

/* Display resolution list qsort helper function */
static int resolution_list_qsort_func(
      const video_display_config_t *a, const video_display_config_t *b)
{
   char str_a[64];
   char str_b[64];

   if (!a || !b)
      return 0;

   str_a[0] = str_b[0] = '\0';

   snprintf(str_a, sizeof(str_a), "%04dx%04d (%d Hz)",
         VIDEO_SCALE_W(a->dims),
         VIDEO_SCALE_H(a->dims),
         a->refreshrate);

   snprintf(str_b, sizeof(str_b), "%04dx%04d (%d Hz)",
         VIDEO_SCALE_W(b->dims),
         VIDEO_SCALE_H(b->dims),
         b->refreshrate);

   return strcasecmp(str_a, str_b);
}

static void *win32_display_server_get_resolution_list(
      void *data, unsigned *len)
{
   DEVMODE dm                 = {0};
   unsigned i                 = 0;
   unsigned count             = 0;
   unsigned capacity          = 64;
   unsigned curr_dims         = 0;
   unsigned curr_bpp          = 0;
   unsigned curr_refreshrate  = 0;
#if _WIN32_WINNT >= 0x0500
   unsigned curr_orientation  = 0;
#endif
   bool curr_interlaced       = false;
   struct video_display_config *conf = NULL;

   if (win32_get_video_output(&dm, -1))
   {
      curr_dims       = VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight);
      curr_bpp          = dm.dmBitsPerPel;
      curr_refreshrate  = dm.dmDisplayFrequency;
#if _WIN32_WINNT >= 0x0500
      curr_orientation  = dm.dmDisplayOrientation;
      curr_interlaced   = (dm.dmDisplayFlags & DM_INTERLACED) ? true : false;
#endif
   }

   /* Each win32_get_video_output() call is an EnumDisplaySettingsEx()
    * round-trip into the display driver, and modern GPU/monitor
    * combinations expose hundreds of modes; enumerate the mode list
    * once and grow the result array as needed instead of walking the
    * list twice (count pass + fill pass). */
   if (!(conf = (struct video_display_config*)
         calloc(capacity, sizeof(*conf))))
   {
      *len = 0;
      return NULL;
   }

   for (i = 0; win32_get_video_output(&dm, i); i++)
   {
      if (dm.dmBitsPerPel != curr_bpp)
         continue;
#if _WIN32_WINNT >= 0x0500
      if (dm.dmDisplayOrientation != curr_orientation)
         continue;
      if (dm.dmDisplayFixedOutput != DMDFO_DEFAULT)
         continue;
#endif

      if (count == capacity)
      {
         struct video_display_config *tmp = NULL;
         capacity *= 2;
         if (!(tmp = (struct video_display_config*)realloc(
               conf, capacity * sizeof(*conf))))
         {
            free(conf);
            *len = 0;
            return NULL;
         }
         conf = tmp;
      }

      conf[count].dims = VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight);
      conf[count].bpp              = dm.dmBitsPerPel;
      conf[count].refreshrate      = dm.dmDisplayFrequency;
      /* It may be possible to get exact refresh rate via different API - for now, it is integer only */
      conf[count].refreshrate_float = 0.0f;
      conf[count].idx              = count;
      conf[count].current          = false;
#if _WIN32_WINNT >= 0x0500
      conf[count].interlaced       = (dm.dmDisplayFlags & DM_INTERLACED) ? true : false;
#else
      conf[count].interlaced       = false;
#endif
      conf[count].dblscan          = false; /* no flag for doublescan on this platform */

      if (   (conf[count].dims == curr_dims)
          && (conf[count].bpp         == curr_bpp)
          && (conf[count].refreshrate == curr_refreshrate)
          && (conf[count].interlaced  == curr_interlaced)
         )
         conf[count].current       = true;

      count++;
   }

   *len = count;

   qsort(
         conf, count,
         sizeof(video_display_config_t),
         (int (*)(const void *, const void *))
         resolution_list_qsort_func);

   return conf;
}

#if _WIN32_WINNT >= 0x0500
static enum rotation win32_display_server_get_screen_orientation(void *data)
{
   DEVMODE dm = {0};
   win32_get_video_output(&dm, -1);

   switch (dm.dmDisplayOrientation)
   {
      case DMDO_90:
         return ORIENTATION_FLIPPED_ROTATED;
      case DMDO_180:
         return ORIENTATION_FLIPPED;
      case DMDO_270:
         return ORIENTATION_VERTICAL;
      case DMDO_DEFAULT:
      default:
         break;
   }

   return ORIENTATION_NORMAL;
}

static void win32_display_server_set_screen_orientation(void *data,
      enum rotation rotation)
{
   DEVMODE dm = {0};
   win32_get_video_output(&dm, -1);

   switch (rotation)
   {
      case ORIENTATION_NORMAL:
      default:
      {
         int width      = dm.dmPelsWidth;

         if ((  dm.dmDisplayOrientation == DMDO_90
             || dm.dmDisplayOrientation == DMDO_270)
             && (width != (int)dm.dmPelsHeight))
         {
            /* Device is changing orientations, swap the aspect */
            dm.dmPelsWidth  = dm.dmPelsHeight;
            dm.dmPelsHeight = width;
         }

         dm.dmDisplayOrientation = DMDO_DEFAULT;
         break;
      }
      case ORIENTATION_VERTICAL:
      {
         int width      = dm.dmPelsWidth;

         if ((  dm.dmDisplayOrientation == DMDO_DEFAULT
             || dm.dmDisplayOrientation == DMDO_180)
             && (width != (int)dm.dmPelsHeight))
         {
            /* Device is changing orientations, swap the aspect */
            dm.dmPelsWidth  = dm.dmPelsHeight;
            dm.dmPelsHeight = width;
         }

         dm.dmDisplayOrientation = DMDO_270;
         break;
      }
      case ORIENTATION_FLIPPED:
      {
         int width      = dm.dmPelsWidth;

         if ((  dm.dmDisplayOrientation == DMDO_90
             || dm.dmDisplayOrientation == DMDO_270)
             && (width != (int)dm.dmPelsHeight))
         {
            /* Device is changing orientations, swap the aspect */
            dm.dmPelsWidth  = dm.dmPelsHeight;
            dm.dmPelsHeight = width;
         }

         dm.dmDisplayOrientation = DMDO_180;
         break;
      }
      case ORIENTATION_FLIPPED_ROTATED:
      {
         int width      = dm.dmPelsWidth;

         if ((  dm.dmDisplayOrientation == DMDO_DEFAULT
             || dm.dmDisplayOrientation == DMDO_180)
             && (width != (int)dm.dmPelsHeight))
         {
            /* Device is changing orientations, swap the aspect */
            dm.dmPelsWidth  = dm.dmPelsHeight;
            dm.dmPelsHeight = width;
         }

         dm.dmDisplayOrientation = DMDO_90;
         break;
      }
   }

   win32_change_display_settings(NULL, &dm, 0);
}
#endif

/* The refresh rate of an active display path: the first path's when
 * @origin is NULL, else the path whose source sits at @origin in desktop
 * coordinates - which is how a monitor and a display path are matched
 * without the device-name query, whose structs no older SDK carries. */
static float win32_display_config_refresh_rate(const POINTL *origin)
{
#if _WIN32_WINNT >= 0x0601 || _WIN32_WINDOWS >= 0x0601 /* Win 7 */
   UINT32 TopologyID;
   float refresh_rate                                = 0.0f;
   unsigned int NumPathArrayElements                 = 0;
   unsigned int NumModeInfoArrayElements             = 0;
   DISPLAYCONFIG_PATH_INFO_CUSTOM *PathInfoArray     = NULL;
   DISPLAYCONFIG_MODE_INFO_CUSTOM *ModeInfoArray     = NULL;
#ifdef HAVE_DYLIB
   static QUERYDISPLAYCONFIG          pQueryDisplayConfig;
   static GETDISPLAYCONFIGBUFFERSIZES pGetDisplayConfigBufferSizes;

   if (!pQueryDisplayConfig || !pGetDisplayConfigBufferSizes)
   {
      HMODULE user32                  = GetModuleHandle("user32.dll");
      if (!pQueryDisplayConfig)
         pQueryDisplayConfig          = (QUERYDISPLAYCONFIG)
            GetProcAddress(user32, "QueryDisplayConfig");
      if (!pGetDisplayConfigBufferSizes)
         pGetDisplayConfigBufferSizes = (GETDISPLAYCONFIGBUFFERSIZES)
            GetProcAddress(user32, "GetDisplayConfigBufferSizes");
   }
#else
   static QUERYDISPLAYCONFIG          pQueryDisplayConfig          =
      (QUERYDISPLAYCONFIG)QueryDisplayConfig;
   static GETDISPLAYCONFIGBUFFERSIZES pGetDisplayConfigBufferSizes = GetDisplayConfigBufferSizes;
#endif

   /* Both function pointers must be valid before proceeding. */
   if (!pQueryDisplayConfig || !pGetDisplayConfigBufferSizes)
      return 0.0f;

   if (pGetDisplayConfigBufferSizes(
            origin ? QDC_ONLY_ACTIVE_PATHS : QDC_DATABASE_CURRENT,
            &NumPathArrayElements,
            &NumModeInfoArrayElements) != ERROR_SUCCESS)
      return 0.0f;

   PathInfoArray = (DISPLAYCONFIG_PATH_INFO_CUSTOM *)
      malloc(sizeof(DISPLAYCONFIG_PATH_INFO_CUSTOM) * NumPathArrayElements);
   if (!PathInfoArray)
      return 0.0f;

   ModeInfoArray = (DISPLAYCONFIG_MODE_INFO_CUSTOM *)
      malloc(sizeof(DISPLAYCONFIG_MODE_INFO_CUSTOM) * NumModeInfoArrayElements);
   if (!ModeInfoArray)
   {
      free(PathInfoArray);
      return 0.0f;
   }

   if (pQueryDisplayConfig(
            origin ? QDC_ONLY_ACTIVE_PATHS : QDC_DATABASE_CURRENT,
            &NumPathArrayElements,
            PathInfoArray,
            &NumModeInfoArrayElements,
            ModeInfoArray,
            origin ? NULL : &TopologyID) == ERROR_SUCCESS)
   {
      unsigned i;
      for (i = 0; i < NumPathArrayElements; i++)
      {
         const DISPLAYCONFIG_PATH_INFO_CUSTOM *path = &PathInfoArray[i];
         if (origin)
         {
            UINT32 idx = path->sourceInfo.dummyunionname.modeInfoIdx;
            const DISPLAYCONFIG_SOURCE_MODE_CUSTOM *src;
            if (     idx >= NumModeInfoArrayElements
                  || ModeInfoArray[idx].infoType
                     != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE_CUSTOM)
               continue;
            src = &ModeInfoArray[idx].dummyunionname.sourceMode;
            if (     src->position.x != origin->x
                  || src->position.y != origin->y)
               continue;
         }
         if (path->targetInfo.refreshRate.Denominator != 0)
            refresh_rate = (float)path->targetInfo.refreshRate.Numerator
               / path->targetInfo.refreshRate.Denominator;
         break;
      }
   }

   free(ModeInfoArray);
   free(PathInfoArray);

   return refresh_rate;
#else
   return 0.0f;
#endif
}

#ifdef HAVE_VIDEO_WINDOWS
/* DISPLAYCONFIG_VIDEO_OUTPUT_TECHNOLOGY as Linux names connectors */
static const char *win32_display_config_prefix(UINT32 technology)
{
   switch (technology)
   {
      case 0:          /* HD15 */
         return "VGA";
      case 4:
         return "DVI";
      case 5:
         return "HDMI";
      case 6:
         return "LVDS";
      case 10:         /* DISPLAYPORT_EXTERNAL */
      case 18:         /* DISPLAYPORT_USB_TUNNEL */
         return "DP";
      case 11:         /* DISPLAYPORT_EMBEDDED */
         return "eDP";
      case 13:         /* UDI_EMBEDDED */
      case 0x80000000: /* INTERNAL */
         return "Internal";
      default:
         break;
   }
   return "Output";
}

void win32_display_config_connectors(video_window_display_t *list,
      unsigned count)
{
#if _WIN32_WINNT >= 0x0601 || _WIN32_WINDOWS >= 0x0601 /* Win 7 */
   UINT32 i;
   unsigned tries;
   LONG res                              = ERROR_INSUFFICIENT_BUFFER;
   UINT32 path_count                     = 0;
   UINT32 mode_count                     = 0;
   DISPLAYCONFIG_PATH_INFO_CUSTOM *paths = NULL;
   DISPLAYCONFIG_MODE_INFO_CUSTOM *modes = NULL;
#ifdef HAVE_DYLIB
   static QUERYDISPLAYCONFIG          pQueryDisplayConfig;
   static GETDISPLAYCONFIGBUFFERSIZES pGetDisplayConfigBufferSizes;
   static DISPLAYCONFIGGETDEVICEINFO  pDisplayConfigGetDeviceInfo;

   if (     !pQueryDisplayConfig || !pGetDisplayConfigBufferSizes
         || !pDisplayConfigGetDeviceInfo)
   {
      HMODULE user32               = GetModuleHandle("user32.dll");
      pQueryDisplayConfig          = (QUERYDISPLAYCONFIG)
         GetProcAddress(user32, "QueryDisplayConfig");
      pGetDisplayConfigBufferSizes = (GETDISPLAYCONFIGBUFFERSIZES)
         GetProcAddress(user32, "GetDisplayConfigBufferSizes");
      pDisplayConfigGetDeviceInfo  = (DISPLAYCONFIGGETDEVICEINFO)
         GetProcAddress(user32, "DisplayConfigGetDeviceInfo");
   }
#else
   static QUERYDISPLAYCONFIG          pQueryDisplayConfig          =
      (QUERYDISPLAYCONFIG)QueryDisplayConfig;
   static GETDISPLAYCONFIGBUFFERSIZES pGetDisplayConfigBufferSizes = GetDisplayConfigBufferSizes;
   static DISPLAYCONFIGGETDEVICEINFO  pDisplayConfigGetDeviceInfo  =
      (DISPLAYCONFIGGETDEVICEINFO)DisplayConfigGetDeviceInfo;
#endif

   if (     !count || !pQueryDisplayConfig || !pGetDisplayConfigBufferSizes
         || !pDisplayConfigGetDeviceInfo)
      return;
   /* Paths added between the sizes and the query: sized again */
   for (tries = 0; tries < 3 && res == ERROR_INSUFFICIENT_BUFFER; tries++)
   {
      free(modes);
      free(paths);
      modes = NULL;
      paths = NULL;
      if (     pGetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS,
                  &path_count, &mode_count) != ERROR_SUCCESS
            || !path_count || !mode_count
            || !(paths = (DISPLAYCONFIG_PATH_INFO_CUSTOM*)
                  malloc(sizeof(*paths) * path_count))
            || !(modes = (DISPLAYCONFIG_MODE_INFO_CUSTOM*)
                  malloc(sizeof(*modes) * mode_count)))
         break;
      res = pQueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths,
            &mode_count, modes, NULL);
   }
   for (i = 0; res == ERROR_SUCCESS && i < path_count; i++)
   {
      DISPLAYCONFIG_SOURCE_DEVICE_NAME_CUSTOM source;
      DISPLAYCONFIG_TARGET_DEVICE_NAME_CUSTOM target;
      DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_CUSTOM color;
      video_window_display_t *display = NULL;
      /* Each UTF-16 code unit needs at most three UTF-8 bytes. */
      char friendly[3 * (ARRAY_SIZE(target.monitorFriendlyDeviceName) - 1) + 1];
      unsigned j, k;
      memset(&source, 0, sizeof(source));
      source.header.type      =
         DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME_CUSTOM;
      source.header.size      = sizeof(source);
      source.header.adapterId = paths[i].sourceInfo.adapterId;
      source.header.id        = paths[i].sourceInfo.id;
      if (pDisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS)
         continue;
      /* GDI device names are ASCII; one renamed already no longer
       * matches, so a cloned source keeps its first target */
      for (k = 0; k < count && !display; k++)
      {
         const char *device = list[k].name;
         j = 0;
         while (     j < 31 && device[j]
               && source.viewGdiDeviceName[j]
                  == (WCHAR)(unsigned char)device[j])
            j++;
         if (!device[j] && !source.viewGdiDeviceName[j])
            display = &list[k];
      }
      if (!display)
         continue;
      memset(&target, 0, sizeof(target));
      target.header.type      =
         DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME_CUSTOM;
      target.header.size      = sizeof(target);
      target.header.adapterId = paths[i].targetInfo.adapterId;
      target.header.id        = paths[i].targetInfo.id;
      if (pDisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS)
         continue;
      /* 0 is the only connector of its kind on the adapter */
      snprintf(display->name, sizeof(display->name), "%s-%u",
            win32_display_config_prefix(target.outputTechnology),
            target.connectorInstance
            ? (unsigned)target.connectorInstance : 1u);
      target.monitorFriendlyDeviceName[ARRAY_SIZE(target.monitorFriendlyDeviceName) - 1] = 0;
      if (target.monitorFriendlyDeviceName[0]
            && WideCharToMultiByte(CP_UTF8, 0, target.monitorFriendlyDeviceName,
                  -1, friendly, sizeof(friendly), NULL, NULL))
         utf8cpy(display->model, sizeof(display->model), friendly,
               (size_t)-1);
      memset(&color, 0, sizeof(color));
      color.header.type      =
         DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_CUSTOM;
      color.header.size      = sizeof(color);
      color.header.adapterId = paths[i].targetInfo.adapterId;
      color.header.id        = paths[i].targetInfo.id;
      /* Advanced colour on (bit 1), wide colour not enforced (bit 2) */
      if (pDisplayConfigGetDeviceInfo(&color.header) == ERROR_SUCCESS)
      {
         display->hdr_known = true;
         display->hdr       = (color.value & 0x2u) && !(color.value & 0x4u);
      }
   }
   free(modes);
   free(paths);
#endif
}
#endif

static float win32_display_server_get_refresh_rate(void *data)
{
   return win32_display_config_refresh_rate(NULL);
}

/* The refresh rate of the monitor the window is on, which on a desktop
 * of several is not the first display's. */
static float win32_display_server_get_window_refresh_rate(void *data)
{
   MONITORINFOEX mon;
   DEVMODE       dm;
   HWND          hwnd = win32_get_window();
   HMONITOR      hm;
   float         rate;

   if (!hwnd || !(hm = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)))
      return 0.0f;
   memset(&mon, 0, sizeof(mon));
   mon.cbSize = sizeof(mon);
   if (!GetMonitorInfo(hm, (LPMONITORINFO)&mon))
      return 0.0f;

   {
      POINTL origin;
      origin.x = mon.rcMonitor.left;
      origin.y = mon.rcMonitor.top;
      if ((rate = win32_display_config_refresh_rate(&origin)) > 0.0f)
         return rate;
   }

   /* No display configuration API (before Windows 7): the monitor's
    * mode, in whole hertz */
   memset(&dm, 0, sizeof(dm));
   dm.dmSize = sizeof(dm);
   if (     EnumDisplaySettings(mon.szDevice, ENUM_CURRENT_SETTINGS, &dm)
         && dm.dmDisplayFrequency > 1)
      return (float)dm.dmDisplayFrequency;
   return 0.0f;
}

static void win32_display_server_get_video_output_size(void *data,
      unsigned *dims, char *s, size_t len)
{
   DEVMODE dm;
   (void)data;
   if (dims)
      *dims = 0;
   if (s && len)
      s[0] = '\0';
   if (win32_get_video_output_info(&dm, -1, s, len) && dims)
      *dims = VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight);
}

static void win32_display_server_get_video_output_prev(void *data)
{
   MONITORINFOEX current_mon;
   HMONITOR hm_to_use    = NULL;
   unsigned mon_id       = 0;
   unsigned i;
   DEVMODE dm;
   DEVMODE prev_dm;
   bool have_prev        = false;
   unsigned curr_dims    = 0;

   if (win32_get_video_output(&dm, -1))
   {
      curr_dims = VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight);
   }

   for (i = 0; win32_get_video_output(&dm, i); i++)
   {
      if (   VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight) == curr_dims)
      {
         if (have_prev)
            break;
      }
      else
      {
         prev_dm   = dm;
         have_prev = true;
      }
   }

   if (have_prev)
   {
      win32_monitor_info(&current_mon, &hm_to_use, &mon_id);
      win32_change_display_settings(
            (const char*)&current_mon.szDevice, &prev_dm, 0);
   }
}

static void win32_display_server_get_video_output_next(void *data)
{
   MONITORINFOEX current_mon;
   HMONITOR hm_to_use   = NULL;
   unsigned mon_id      = 0;
   int i;
   DEVMODE dm;
   bool found           = false;
   unsigned curr_dims   = 0;

   if (win32_get_video_output(&dm, -1))
   {
      curr_dims = VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight);
   }

   for (i = 0; win32_get_video_output(&dm, i); i++)
   {
      if (found)
      {
         if (   VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight) != curr_dims)
         {
            win32_monitor_info(&current_mon, &hm_to_use, &mon_id);
            win32_change_display_settings(
                  (const char*)&current_mon.szDevice, &dm, 0);
            break;
         }
      }

      if (   VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight) == curr_dims)
         found = true;
   }
}

static bool win32_display_server_get_metrics(void *data,
      enum display_metric_types type, float *value)
{
   HDC monitor;

   if (type == DISPLAY_METRIC_NONE)
   {
      *value = 0;
      return false;
   }

   monitor = GetDC(NULL);
   if (!monitor)
   {
      *value = 0;
      return false;
   }

   switch (type)
   {
      case DISPLAY_METRIC_PIXEL_WIDTH:
         *value = (float)GetDeviceCaps(monitor, HORZRES);
         break;
      case DISPLAY_METRIC_PIXEL_HEIGHT:
         *value = (float)GetDeviceCaps(monitor, VERTRES);
         break;
      case DISPLAY_METRIC_MM_WIDTH:
         *value = (float)GetDeviceCaps(monitor, HORZSIZE);
         break;
      case DISPLAY_METRIC_MM_HEIGHT:
         *value = (float)GetDeviceCaps(monitor, VERTSIZE);
         break;
      case DISPLAY_METRIC_DPI:
         /* 25.4 mm in an inch. */
         {
            int pixels_x       = GetDeviceCaps(monitor, HORZRES);
            int physical_width = GetDeviceCaps(monitor, HORZSIZE);
            *value = (physical_width > 0)
               ? (float)(254 * pixels_x) / (float)(physical_width * 10)
               : 0.0f;
         }
         break;
      case DISPLAY_METRIC_SCALE:
         {
            settings_t *settings               = config_get_ptr();
            const char *ident                  = video_driver_get_ident();
            HWND hwnd                          = (HWND)video_driver_window_get();
            GETDPIFORWINDOW get_dpi_for_window = (GETDPIFORWINDOW)
               GetProcAddress(GetModuleHandle("user32.dll"), "GetDpiForWindow");
            int dpi                            = get_dpi_for_window
               ? get_dpi_for_window(hwnd) : 0;
            HMODULE shcore                     = NULL;

            *value = (dpi ? dpi : GetDeviceCaps(monitor, LOGPIXELSX)) / 96.0f;

            if (     !settings->bools.video_windowed_fullscreen
                  && (settings->bools.video_fullscreen
                     || (video_driver_get_disp_flags() & VIDEO_FLAG_FORCE_FULLSCREEN))
                  && (   string_starts_with(ident, "d3d8")
                      || string_starts_with(ident, "d3d9")))
               shcore = LoadLibraryA("shcore.dll");

            if (shcore)
            {
               int scale;
               GETSCALEFACTOR get_scale_factor = (GETSCALEFACTOR)
                  GetProcAddress(shcore, "GetScaleFactorForMonitor");
               if (     get_scale_factor
                     && get_scale_factor(MonitorFromWindow(hwnd,
                           MONITOR_DEFAULTTONEAREST), &scale) == S_OK)
                  *value = scale / 100.0f;
               FreeLibrary(shcore);
            }
         }
         break;
      default:
         *value = 0;
         ReleaseDC(NULL, monitor);
         return false;
   }

   ReleaseDC(NULL, monitor);
   return true;
}


#ifdef HAVE_MODELINE
#define WIN32_MODELINE_DISPLAY_MAX 16

typedef struct
{
   HMONITOR h_monitor;
   int index;
} win32_monitor_enum_t;

static BOOL CALLBACK win32_modeline_monitor_by_index(HMONITOR h_monitor,
      HDC hdc, LPRECT rect, LPARAM data)
{
   win32_monitor_enum_t *mon = (win32_monitor_enum_t*)data;
   if (--mon->index < 0)
   {
      mon->h_monitor = h_monitor;
      return FALSE;
   }
   return TRUE;
}

typedef struct
{
   video_output_info_t *out;
   int max;
   int n;
} win32_output_enum_t;

static BOOL CALLBACK win32_modeline_output_enum(HMONITOR h_monitor,
      HDC hdc, LPRECT rect, LPARAM data)
{
   MONITORINFOEXA info;
   win32_output_enum_t *e = (win32_output_enum_t*)data;
   video_output_info_t *o;

   if (e->n >= e->max)
      return FALSE;
   memset(&info, 0, sizeof(info));
   info.cbSize = sizeof(info);
   if (!GetMonitorInfoA(h_monitor, (LPMONITORINFO)&info))
      return TRUE;

   o          = &e->out[e->n];
   memset(o, 0, sizeof(*o));
   o->id      = e->n;
   o->x       = info.rcMonitor.left;
   o->y       = info.rcMonitor.top;
   o->dims = VIDEO_SCALE_PACK(info.rcMonitor.right - info.rcMonitor.left, info.rcMonitor.bottom - info.rcMonitor.top);
   o->primary = (info.dwFlags & MONITORINFOF_PRIMARY) ? true : false;
   strlcpy(o->name, info.szDevice, sizeof(o->name));
   e->n++;
   return TRUE;
}

static int win32_display_server_modeline_list_outputs(void *data,
      video_output_info_t *out, int max)
{
   win32_output_enum_t e;
   e.out = out;
   e.max = max;
   e.n   = 0;
   EnumDisplayMonitors(NULL, NULL, win32_modeline_output_enum, (LPARAM)&e);
   return e.n;
}

static bool win32_display_server_modeline_open(void *data,
      const video_modeline_disp_t *ds)
{
   int idev  = 0;
   int found = -1;
   int i;
   unsigned vendor, device;
   char display[32];
   DISPLAY_DEVICEA *dd;
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;

   if (ml->opened)
      return true;

   /* The device table is too large for a frame */
   dd = (DISPLAY_DEVICEA*)calloc(WIN32_MODELINE_DISPLAY_MAX, sizeof(*dd));
   if (!dd)
      return false;

   memset(ml, 0, sizeof(*ml));
   ml->keep_changes           = ds->keep_changes;
   ml->lock_unsupported_modes = ds->lock_unsupported_modes;
   display[0]                 = '\0';

   /* A one-digit screen is a monitor index; resolve it to a device */
   if (strlen(ds->screen) == 1)
   {
      win32_monitor_enum_t mon;
      int monitor_index = ds->screen[0] - '0';
      if (monitor_index < 0 || monitor_index > 9)
      {
         RARCH_ERR("[Modeline] Bad monitor index %d\n", monitor_index);
         free(dd);
         return false;
      }
      mon.index     = monitor_index;
      mon.h_monitor = NULL;
      EnumDisplayMonitors(NULL, NULL, win32_modeline_monitor_by_index, (LPARAM)&mon);
      if (!mon.h_monitor)
      {
         RARCH_ERR("[Modeline] Couldn't find handle for monitor index %d\n",
               monitor_index);
         free(dd);
         return false;
      }
      else
      {
         MONITORINFOEXA info;
         memset(&info, 0, sizeof(info));
         info.cbSize = sizeof(info);
         GetMonitorInfoA(mon.h_monitor, (LPMONITORINFO)&info);
         strlcpy(display, info.szDevice, sizeof(display));
         RARCH_LOG("[Modeline] Display %s\n", display);
      }
   }
   else
      strlcpy(display, ds->screen, sizeof(display));

   /* "auto" is the head the RetroArch window sits on; without a
    * window yet it is the primary device */
   if (!strcmp(display, "auto"))
   {
      HWND win = win32_get_window();
      if (win)
      {
         HMONITOR hm = MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST);
         MONITORINFOEXA info;
         memset(&info, 0, sizeof(info));
         info.cbSize = sizeof(info);
         if (hm && GetMonitorInfoA(hm, (LPMONITORINFO)&info) && info.szDevice[0])
         {
            strlcpy(display, info.szDevice, sizeof(display));
            RARCH_LOG("[Modeline] Window is on %s\n", display);
         }
      }
   }

   /* Device by name, or the primary one for "auto" */
   while (idev < WIN32_MODELINE_DISPLAY_MAX)
   {
      memset(&dd[idev], 0, sizeof(dd[idev]));
      dd[idev].cb = sizeof(dd[idev]);
      if (!EnumDisplayDevicesA(NULL, idev, &dd[idev], 0))
         break;
      if ((!strcmp(display, "auto") && (dd[idev].StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE))
            || !strcmp(display, dd[idev].DeviceName))
         found = idev;
      idev++;
   }

   if (found == -1)
   {
      RARCH_ERR("[Modeline] Failed obtaining the display's video registry key\n");
      free(dd);
      return false;
   }

   strlcpy(ml->device_name, dd[found].DeviceName, sizeof(ml->device_name));
   strlcpy(ml->device_id, dd[found].DeviceID, sizeof(ml->device_id));
   RARCH_DBG("[Modeline] %s: %s (%s)\n", ml->device_name,
         dd[found].DeviceString, ml->device_id);

   /* The registry key comes from the first device sharing the
    * adapter's string, with the \Registry\Machine\ prefix dropped */
   for (i = 0; i < idev; i++)
   {
      if (strstr(dd[i].DeviceString, dd[found].DeviceString))
      {
         found = i;
         break;
      }
   }
   strlcpy(ml->device_key, dd[found].DeviceKey + 18, sizeof(ml->device_key));
   RARCH_DBG("[Modeline] Device key: %s\n", ml->device_key);

   /* Vendor timing path: PowerStrip when asked, else by PCI id */
   vendor = device = 0;
   if (!strcmp(ds->api, "powerstrip"))
      ml->has_backend = win32_modeline_pstrip_create(&ml->backend,
            ml->device_name, ds);
   else
   {
      sscanf(ml->device_id, "PCI\\VEN_%x&DEV_%x", &vendor, &device);
      if (vendor == 0x1002)
      {
         if (win32_modeline_ati_is_legacy(vendor, device))
            ml->has_backend = win32_modeline_ati_create(&ml->backend,
                  ml->device_name, ml->device_key, ds);
         else
            ml->has_backend = win32_modeline_adl_create(&ml->backend,
                  ml->device_name, ml->device_key, ds);
      }
      else
         RARCH_LOG("[Modeline] Video chipset has no custom timing path\n");
   }

   /* Desktop mode, for restore */
   memset(&ml->devmode, 0, sizeof(ml->devmode));
   ml->devmode.dmSize = sizeof(ml->devmode);
   EnumDisplaySettingsExA(ml->device_name, ENUM_CURRENT_SETTINGS, &ml->devmode, 0);

   free(dd);
   ml->opened = true;
   return true;
}

static void win32_display_server_modeline_close(void *data)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;

   if (!ml->opened)
      return;
   if (!ml->keep_changes)
      ChangeDisplaySettingsExA(ml->device_name, NULL, NULL, 0, 0);
   if (ml->has_backend && ml->backend.close)
      ml->backend.close(ml->backend.ctx);
   ml->has_backend = false;
   ml->opened      = false;
}

static unsigned win32_display_server_modeline_caps(void *data)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;
   if (ml->has_backend && ml->backend.caps)
      return ml->backend.caps(ml->backend.ctx);
   return 0;
}

static int win32_display_server_modeline_enum(void *data,
      video_modeline_t *modes, int max)
{
   int i;
   int mode_num = 0;
   int n        = 0;
   int custom   = 0;
   DEVMODEA dm;
   video_modeline_t desktop;
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;

   if (!ml->opened)
      return -1;

   memset(&desktop, 0, sizeof(desktop));
   desktop.dims      = (ml->devmode.dmDisplayOrientation == DMDO_DEFAULT
         || ml->devmode.dmDisplayOrientation == DMDO_180)
      ? VIDEO_SCALE_PACK(ml->devmode.dmPelsWidth, ml->devmode.dmPelsHeight)
      : VIDEO_SCALE_PACK(ml->devmode.dmPelsHeight, ml->devmode.dmPelsWidth);
   desktop.refresh   = ml->devmode.dmDisplayFrequency;
   desktop.interlace = (ml->devmode.dmDisplayFlags & DM_INTERLACED) ? 1 : 0;

   memset(&dm, 0, sizeof(dm));
   dm.dmSize = sizeof(dm);

   RARCH_DBG("[Modeline] Searching for custom video modes...\n");
   while (n < max && EnumDisplaySettingsExA(ml->device_name, mode_num, &dm,
            ml->lock_unsupported_modes ? 0 : EDS_RAWMODE) != 0)
   {
      video_modeline_t m;
      bool dup = false;

      mode_num++;
      if (dm.dmBitsPerPel != 32 || dm.dmDisplayFixedOutput != DMDFO_DEFAULT)
         continue;

      memset(&m, 0, sizeof(m));
      m.interlace = (dm.dmDisplayFlags & DM_INTERLACED) ? 1 : 0;
      m.dims      = (dm.dmDisplayOrientation == DMDO_DEFAULT
            || dm.dmDisplayOrientation == DMDO_180)
         ? VIDEO_SCALE_PACK(dm.dmPelsWidth, dm.dmPelsHeight)
         : VIDEO_SCALE_PACK(dm.dmPelsHeight, dm.dmPelsWidth);
      m.refresh   = dm.dmDisplayFrequency;
      m.hactive   = (int)VIDEO_SCALE_W(m.dims);
      m.vactive   = (int)VIDEO_SCALE_H(m.dims);
      m.vfreq     = m.refresh;
      m.type     |= (dm.dmDisplayOrientation == DMDO_90
            || dm.dmDisplayOrientation == DMDO_270) ? MODELINE_ROTATED : MODELINE_OK;

      for (i = 0; i < n; i++)
      {
         if (modes[i].dims == m.dims
               && modes[i].refresh == m.refresh && modes[i].interlace == m.interlace)
         {
            dup = true;
            break;
         }
      }
      if (dup)
         continue;

      if (m.dims == desktop.dims
            && m.refresh == desktop.refresh && m.interlace == desktop.interlace)
         m.type |= MODELINE_DESKTOP;

      if (ml->has_backend && ml->backend.get_timing
            && ml->backend.get_timing(ml->backend.ctx, &m))
         custom++;
      else
         m.type |= MODELINE_TIMING_SYSTEM;

      modes[n++] = m;
   }

   RARCH_DBG("[Modeline] Found %d custom of %d active video modes\n",
         custom, n);
   return n;
}

static bool win32_display_server_modeline_add(void *data,
      video_modeline_t *mode)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;
   if (ml->has_backend && ml->backend.add_mode)
      return ml->backend.add_mode(ml->backend.ctx, mode);
   return false;
}

static bool win32_display_server_modeline_update(void *data,
      video_modeline_t *mode)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;
   if (ml->has_backend && ml->backend.update_mode)
      return ml->backend.update_mode(ml->backend.ctx, mode);
   return false;
}

static bool win32_display_server_modeline_delete(void *data,
      video_modeline_t *mode)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;
   if (ml->has_backend && ml->backend.delete_mode)
      return ml->backend.delete_mode(ml->backend.ctx, mode);
   return false;
}

static bool win32_display_server_modeline_flush(void *data)
{
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;
   if (ml->has_backend && ml->backend.flush)
      return ml->backend.flush(ml->backend.ctx);
   return true;
}

/* CDS switches between listed modes; the timing behind the listed
 * WxH@R was rewritten by the vendor path at flush. */
static bool win32_display_server_modeline_set(void *data,
      video_modeline_t *mode)
{
   LONG result;
   DEVMODEA dm;
   dispserv_win32_t *dispserv = (dispserv_win32_t*)data;
   win32_modeline_t *ml       = &dispserv->ml;

   if (!ml->opened || !mode)
      return false;

   memset(&dm, 0, sizeof(dm));
   dm.dmSize             = sizeof(dm);
   dm.dmPelsWidth        = (mode->type & MODELINE_ROTATED)
      ? VIDEO_SCALE_H(mode->dims) : VIDEO_SCALE_W(mode->dims);
   dm.dmPelsHeight       = (mode->type & MODELINE_ROTATED)
      ? VIDEO_SCALE_W(mode->dims) : VIDEO_SCALE_H(mode->dims);
   dm.dmDisplayFrequency = mode->refresh;
   dm.dmDisplayFlags     = mode->interlace ? DM_INTERLACED : 0;
   dm.dmFields           = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_DISPLAYFLAGS;

   RARCH_LOG("[Modeline] Set desktop mode: %s (%dx%d@%d) flags(%x)\n",
         ml->device_name, (int)dm.dmPelsWidth, (int)dm.dmPelsHeight,
         (int)dm.dmDisplayFrequency, (int)dm.dmDisplayFlags);

   result = ChangeDisplaySettingsExA(ml->device_name, &dm, NULL,
         (ml->keep_changes ? CDS_UPDATEREGISTRY : CDS_FULLSCREEN) | CDS_RESET, 0);
   if (result == DISP_CHANGE_SUCCESSFUL)
      return true;
   RARCH_ERR("[Modeline] ChangeDisplaySettingsExA error(%x)\n", (int)result);
   return false;
}
#endif /* HAVE_MODELINE */

static uint32_t win32_display_server_get_flags(void *data)
{
   uint32_t flags   = 0;

   BIT32_SET(flags, DISPSERV_CTX_MODELINE);

   return flags;
}

#ifdef HAVE_D3DKMT
static int win32_display_server_get_scanline(void *data)
{
   (void)data;
   return d3dkmt_scanline_get();
}

static unsigned win32_display_server_wait_vblank(void *data,
      unsigned seen, unsigned timeout_us, retro_time_t *at)
{
   (void)data;
   return d3dkmt_vblank_wait(seen, timeout_us, at);
}
#endif

/* The EDID of the monitor under the RetroArch window, from the PnP
 * monitor's registry key: monitor.sys has kept the raw block at
 * HKLM\SYSTEM\CurrentControlSet\Enum\DISPLAY\<PnP id>\<instance>\
 * Device Parameters\EDID since Windows 2000 and still does. The
 * instance path comes from EnumDisplayDevices' second level with
 * EDD_GET_DEVICE_INTERFACE_NAME, as a device interface name
 * (\\?\DISPLAY#GSM5B09#5&2a1b3c4d&0&UID4352#{guid}) that maps onto
 * the Enum key by dropping the prefix and the GUID and turning the
 * separators back into backslashes. Windows 9x and NT4 have neither
 * the flag nor the key: -1 there. */
#ifndef EDD_GET_DEVICE_INTERFACE_NAME
#define EDD_GET_DEVICE_INTERFACE_NAME 0x00000001
#endif

static int win32_display_server_get_edid(void *data, uint8_t *out, size_t max)
{
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0500
   dispserv_win32_t *serv = (dispserv_win32_t*)data;
   const char *adapter    = NULL;
   HWND win;
   HMONITOR hm;
   MONITORINFOEXA info;
   DISPLAY_DEVICEA dd;
   char key[512];
   const char *p;
   size_t _len;
   HKEY hkey;
   DWORD type = 0, size;
   LONG rc;
   int n = -1;

   if (!out || max < 128)
      return -1;

   /* The adapter: the one the modeline path has open when the CRT
    * switcher is running, since that is the display being driven - on
    * a two-head box the window sits on the desktop monitor while the
    * CRT is the other one - else the one under the window, else the
    * primary */
#ifdef HAVE_MODELINE
   if (serv && serv->ml.opened && serv->ml.device_name[0])
      adapter = serv->ml.device_name;
#else
   (void)serv;
#endif
   memset(&info, 0, sizeof(info));
   info.cbSize = sizeof(info);
   if (!adapter)
   {
      win = win32_get_window();
      hm  = MonitorFromWindow(win, MONITOR_DEFAULTTOPRIMARY);
      if (!hm || !GetMonitorInfoA(hm, (LPMONITORINFO)&info) || !info.szDevice[0])
         return -1;
      adapter = info.szDevice;
   }

   /* Its first monitor, as an interface name */
   memset(&dd, 0, sizeof(dd));
   dd.cb = sizeof(dd);
   if (!EnumDisplayDevicesA(adapter, 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME)
         || !dd.DeviceID[0])
      return -1;

   /* \\?\DISPLAY#GSM5B09#5&2a1b&0&UID4352#{guid}
    *  -> SYSTEM\CurrentControlSet\Enum\DISPLAY\GSM5B09\5&2a1b&0&UID4352 */
   p = dd.DeviceID;
   if (!strncmp(p, "\\\\?\\", 4))
      p += 4;
   _len = strlcpy(key, "SYSTEM\\CurrentControlSet\\Enum\\", sizeof(key));
   for (; *p && *p != '{' && _len < sizeof(key) - 1; p++)
      key[_len++] = (*p == '#') ? '\\' : *p;
   /* the '#' before the GUID became a trailing backslash */
   while (_len > 0 && key[_len - 1] == '\\')
      _len--;
   key[_len] = '\0';
   strlcpy(key + _len, "\\Device Parameters", sizeof(key) - _len);

   if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &hkey) != ERROR_SUCCESS)
      return -1;
   /* Size first: a block longer than the caller's buffer is read
    * through a scratch copy, since the registry API refuses a
    * partial read rather than truncating */
   size = 0;
   rc   = RegQueryValueExA(hkey, "EDID", NULL, &type, NULL, &size);
   if (rc == ERROR_SUCCESS && type == REG_BINARY && size >= 128)
   {
      if (size <= max)
      {
         if (RegQueryValueExA(hkey, "EDID", NULL, &type, out, &size) == ERROR_SUCCESS)
            n = (int)(size - size % 128);
      }
      else
      {
         uint8_t *tmp = (uint8_t*)malloc(size);
         if (tmp)
         {
            if (RegQueryValueExA(hkey, "EDID", NULL, &type, tmp, &size) == ERROR_SUCCESS)
            {
               n = (int)(max - max % 128);
               memcpy(out, tmp, (size_t)n);
            }
            free(tmp);
         }
      }
   }
   RegCloseKey(hkey);
   return n;
#else
   (void)data;
   (void)out;
   (void)max;
   return -1;
#endif
}

#if defined(HAVE_WINRAWINPUT) && !defined(_XBOX) && _WIN32_WINNT >= 0x0501 && !defined(__WINRT__)
extern bool winraw_poll_owns_thread(void);
#define WIN32_RAW_INPUT_IS_POLLED() winraw_poll_owns_thread()
#else
#define WIN32_RAW_INPUT_IS_POLLED() false
#endif

/* The calling thread's own message queue is where every Win32 input
 * path begins. With no handles the wait is on the queue alone; with
 * QS_ALLINPUT and MWMO_INPUTAVAILABLE it returns for any message,
 * including one already queued, and removes nothing.
 *
 * Not for raw input, on a thread whose raw input the poll reads
 * (winraw_input.c, "Read by the poll"). The reports of the keyboard,
 * the mouse and the controllers are in this thread's queue then, and
 * a controller that reports a thousand times a second - whether or
 * not anything on it moves, and whether or not RetroArch has the
 * focus - would end this wait within a millisecond every time: the
 * paused or unfocused loop it paces would turn a thousand times a
 * second instead of a hundred. Before the poll read them, those
 * reports were in the video thread's queue and did not wake this one
 * either; the loop still polls on every turn and sees them within
 * the bound. */
static bool win32_display_server_idle_wait(void *data, unsigned ms)
{
   DWORD wake = QS_ALLINPUT;
   (void)data;
#ifdef QS_RAWINPUT
   if (WIN32_RAW_INPUT_IS_POLLED())
      wake &= ~QS_RAWINPUT;
#endif
   MsgWaitForMultipleObjectsEx(0, NULL, ms, wake, MWMO_INPUTAVAILABLE);
   return true;
}

const video_display_server_t dispserv_win32 = {
   win32_display_server_init,
   win32_display_server_destroy,
   win32_display_server_set_window_opacity,
   win32_display_server_set_window_progress,
   win32_display_server_set_window_decorations,
   win32_display_server_set_resolution,
   win32_display_server_get_resolution_list,
   NULL, /* get_output_options */
#if _WIN32_WINNT >= 0x0500
   win32_display_server_set_screen_orientation,
   win32_display_server_get_screen_orientation,
#else
   NULL,
   NULL,
#endif
   win32_display_server_get_refresh_rate,
   win32_display_server_get_video_output_size,
   win32_display_server_get_video_output_prev,
   win32_display_server_get_video_output_next,
   win32_display_server_get_metrics,
   win32_display_server_get_flags,
#ifdef HAVE_D3DKMT
   win32_display_server_get_scanline,
   win32_display_server_wait_vblank,
#else
   NULL,
   NULL,
#endif
#ifdef HAVE_MODELINE
   win32_display_server_modeline_list_outputs,
   win32_display_server_modeline_open,
   win32_display_server_modeline_close,
   win32_display_server_modeline_caps,
   win32_display_server_modeline_enum,
   win32_display_server_modeline_add,
   win32_display_server_modeline_update,
   win32_display_server_modeline_delete,
   win32_display_server_modeline_set,
   win32_display_server_modeline_flush,
#else
   NULL, /* modeline_list_outputs */
   NULL, /* modeline_open */
   NULL, /* modeline_close */
   NULL, /* modeline_caps */
   NULL, /* modeline_enum */
   NULL, /* modeline_add */
   NULL, /* modeline_update */
   NULL, /* modeline_delete */
   NULL, /* modeline_set */
   NULL, /* modeline_flush */
#endif
   win32_display_server_get_edid,
   win32_display_server_idle_wait,
   "win32",
   win32_display_server_get_window_refresh_rate,
   win32_display_server_begin_media_refresh,
   win32_display_server_end_media_refresh,
   win32_display_server_media_refresh_current
};
