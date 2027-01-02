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

#if !defined(_XBOX)

#define WIN32_LEAN_AND_MEAN

/* Snapshot the actual target before requesting newer SDK declarations. */
#if defined(HAVE_MTP_WIN32) && ((defined(_WIN32_WINNT) && _WIN32_WINNT < 0x0501) \
      || (defined(WINVER) && WINVER < 0x0501))
#undef HAVE_MTP_WIN32
#endif

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601 /* Windows 7 */
#endif

#if !defined(_MSC_VER) || _WIN32_WINNT >= 0x0601
#undef WINVER
#define WINVER 0x0601
#endif

#define IDI_ICON 1

#ifndef CINTERFACE
#define CINTERFACE
#endif
#include <windows.h>
#ifndef _XBOX
/* win32_dwm_last_vblank_time() reads the compositor's last vblank
 * through DwmGetCompositionTimingInfo, resolved at runtime: dwmapi is
 * not linked, and its header is not included either, since the SDKs
 * the oldest MSVC job builds with do not have it. The structure below
 * is DWM_TIMING_INFO exactly as the SDK lays it out; only cbSize and
 * qpcVBlank are read, but the size must match for the call to accept
 * it, so every field is here. UNSIGNED_RATIO is two UINT32s, and the
 * SDK declares the whole thing byte-packed, which changes its size. */
#pragma pack(push, 1)
typedef struct
{
   UINT32 uiNumerator;
   UINT32 uiDenominator;
} win32_dwm_ratio_t;

typedef struct
{
   UINT32 cbSize;
   win32_dwm_ratio_t rateRefresh;
   ULONGLONG qpcRefreshPeriod;
   win32_dwm_ratio_t rateCompose;
   ULONGLONG qpcVBlank;
   ULONGLONG cRefresh;
   UINT cDXRefresh;
   ULONGLONG qpcCompose;
   ULONGLONG cFrame;
   UINT cDXPresent;
   ULONGLONG cRefreshFrame;
   ULONGLONG cFrameSubmitted;
   UINT cDXPresentSubmitted;
   ULONGLONG cFrameConfirmed;
   UINT cDXPresentConfirmed;
   ULONGLONG cRefreshConfirmed;
   UINT cDXRefreshConfirmed;
   ULONGLONG cFramesLate;
   UINT cFramesOutstanding;
   ULONGLONG cFrameDisplayed;
   ULONGLONG qpcFrameDisplayed;
   ULONGLONG cRefreshFrameDisplayed;
   ULONGLONG cFrameComplete;
   ULONGLONG qpcFrameComplete;
   ULONGLONG cFramePending;
   ULONGLONG qpcFramePending;
   ULONGLONG cFramesDisplayed;
   ULONGLONG cFramesComplete;
   ULONGLONG cFramesPending;
   ULONGLONG cFramesAvailable;
   ULONGLONG cFramesDropped;
   ULONGLONG cFramesMissed;
   ULONGLONG cRefreshNextDisplayed;
   ULONGLONG cRefreshNextPresented;
   ULONGLONG cRefreshesDisplayed;
   ULONGLONG cRefreshesPresented;
   ULONGLONG cRefreshStarted;
   ULONGLONG cPixelsReceived;
   ULONGLONG cPixelsDrawn;
   ULONGLONG cBuffersEmpty;
} win32_dwm_timing_info_t;
#pragma pack(pop)

/* Where the SDK header exists, the local layout is checked against it
 * at compile time; a mismatch is a build error, not a wrong vblank. */
#if defined(__MINGW32__) || defined(__MINGW64__)
#include <dwmapi.h>
typedef char win32_dwm_timing_info_size_check[
   sizeof(win32_dwm_timing_info_t) == sizeof(DWM_TIMING_INFO) ? 1 : -1];
#endif
#endif
#endif /* !defined(_XBOX) */
#include <math.h>
#include <wchar.h>

#include <retro_miscellaneous.h>
#include <compat/strl.h>
#include <string/stdstring.h>
#include <retro_atomic.h>
#include <retro_timers.h>
#include <features/features_cpu.h>
#ifdef HAVE_THREADS
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>
#endif
#ifdef HAVE_DYLIB
#include <dynamic/dylib.h>
#endif

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "win32_common.h"
#include "win32_msg_route.h"
#include "win32_ime.h"
#include "../../input/input_text_slots.h"
#include "win32_opacity.h"
#include "win32_foreground.h"


#ifdef HAVE_GDI
#include "gdi_defines.h"
#endif

#include "../../frontend/frontend_driver.h"
#include "../../configuration.h"
#include "../../verbosity.h"
#include "../../paths.h"
#include "../../retroarch.h"
#include "../video_driver.h"
#ifdef HAVE_THREADS
#include "../video_thread_wrapper.h"
#endif
#include "../../runloop.h"
#include "../../audio/audio_driver.h"
#include "../../tasks/tasks_internal.h"
#include "../../core_info.h"
#include "../../ui/drivers/ui_win32.h"

#if !defined(_XBOX)

#include <commdlg.h>
#include <dbt.h>
#include "../../input/input_keymaps.h"
#include <shellapi.h>

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#if !defined(__WINRT__)
#ifdef HAVE_RQR
#include "win32_qr_drag.h"
#endif
#include "win32_text_drop.h"
#endif
#endif

#include <encodings/utf.h>

/* Assume W-functions do not work below Win2K and Xbox platforms */
#if defined(_WIN32_WINNT) && _WIN32_WINNT < 0x0500 || defined(_XBOX)
#ifndef LEGACY_WIN32
#define LEGACY_WIN32
#endif
#endif

/* For some reason this is missing from mingw winuser.h */
#ifndef EDS_ROTATEDMODE
#define EDS_ROTATEDMODE 4
#endif

/* These are defined in later SDKs, thus ifdeffed. */
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL                  0x20e
#endif

#ifndef WM_MOUSEWHEEL
#define WM_MOUSEWHEEL                   0x020A
#endif

#ifndef WM_POINTERUPDATE
#define WM_POINTERUPDATE                0x0245
#endif

#ifndef WM_POINTERDOWN
#define WM_POINTERDOWN                  0x0246
#endif

#ifndef WM_POINTERUP
#define WM_POINTERUP                    0x0247
#endif

#ifndef WM_POINTERCAPTURECHANGED
#define WM_POINTERCAPTURECHANGED        0x024C
#endif

/* Win32 UI resource identifiers (formerly ui_win32_resource.h) */

const GUID GUID_DEVINTERFACE_HID = { 0x4d1e55b2, 0xf16f, 0x11Cf, { 0x88, 0xcb, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30 } };
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x501
static HDEVNOTIFY notification_handler;
#endif

/* A window left up across a driver restart (see win32_window_keep()),
 * and one of those on its way out: destroying it is not the program
 * being closed. */
static HWND  win32_kept_hwnd;
static DWORD win32_kept_tid;
static int   win32_kept_family;
static HWND  win32_retiring_hwnd;
static win32_foreground_t win32_foreground;
/* Which driver's window it is, within a family whose drivers cannot
 * all use each other's (win32_window_tag()), and whether the window in
 * use was taken from the last driver rather than made. */
static const char *win32_wnd_tag;
static const char *win32_kept_tag;
static bool        win32_wnd_taken;
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x501
static HDEVNOTIFY win32_kept_notification;
#endif

#ifdef HAVE_WIN32INPUT
/* input/drivers/win32_input.c */
extern void win32_input_key_message(unsigned scancode, bool down);
#endif

#ifdef HAVE_DINPUT
extern bool dinput_handle_message(void *dinput, UINT message,
      WPARAM wParam, LPARAM lParam);
#endif

#if !defined(_XBOX)
extern bool winraw_handle_message(UINT message,
      WPARAM wParam, LPARAM lParam);
#endif

HACCEL window_accelerators;

/* Power Request APIs */

#if !defined(_XBOX) && (_MSC_VER == 1310)
typedef struct _REASON_CONTEXT
{
   ULONG Version;
   DWORD Flags;
   union
   {
      struct
      {
         HMODULE LocalizedReasonModule;
         ULONG LocalizedreasonId;
         ULONG ReasonStringCount;
         LPWSTR *ReasonStrings;
      } Detailed;
      LPWSTR SimpleReasonString;
   } Reason;
} REASON_CONTEXT, *PREASON_CONTEXT;

typedef enum _POWER_REQUEST_TYPE
{
   PowerRequestDisplayRequired,
   PowerRequestSystemRequired,
   PowerRequestAwayModeRequired,
   PowerRequestExecutionRequired
} POWER_REQUEST_TYPE, *PPOWER_REQUEST_TYPE;

#define POWER_REQUEST_CONTEXT_VERSION         0
#define POWER_REQUEST_CONTEXT_SIMPLE_STRING   1
#define POWER_REQUEST_CONTEXT_DETAILED_STRING 2
#endif

#ifdef _WIN32_WINNT_WIN7
typedef REASON_CONTEXT POWER_REQUEST_CONTEXT, *PPOWER_REQUEST_CONTEXT, *LPPOWER_REQUEST_CONTEXT;
#endif

#ifndef MAX_MONITORS
#define MAX_MONITORS 9
#endif

#define MIN_WIDTH  320
#define MIN_HEIGHT 240

#ifdef HAVE_D3DKMT
/* The adapter and VidPn source of the monitor the window is on, under
 * a seqlock: the window's thread rebinds them (win32_d3dkmt_follow),
 * and the video and main threads read them. */
static HMONITOR d3dkmt_monitor;
static retro_atomic_int_t d3dkmt_seq     = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t d3dkmt_adapter = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t d3dkmt_source  = RETRO_ATOMIC_INT_INITIALIZER(0);
/* Counts the monitors followed (win32_d3dkmt_generation) */
static retro_atomic_int_t d3dkmt_moves   = RETRO_ATOMIC_INT_INITIALIZER(0);

static bool d3dkmt_bound(D3DKMT_HANDLE *adapter, UINT *source)
{
   for (;;)
   {
      int seq = retro_atomic_load_acquire_int(&d3dkmt_seq);
      if (seq & 1)
         continue;
      *adapter = (D3DKMT_HANDLE)retro_atomic_load_relaxed_int(&d3dkmt_adapter);
      *source  = (UINT)retro_atomic_load_relaxed_int(&d3dkmt_source);
      retro_atomic_thread_fence_acquire();
      if (retro_atomic_load_relaxed_int(&d3dkmt_seq) == seq)
         break;
   }
   return *adapter != 0;
}

static bool d3dkmt_open(const char *device, D3DKMT_HANDLE *adapter,
      UINT *source)
{
   bool ret = false;
   HDC hdc  = CreateDC(NULL, device, NULL, NULL);
   if (hdc)
   {
      D3DKMT_OPENADAPTERFROMHDC desc;
      desc.hDc                  = hdc;
      desc.hAdapter             = 0;
      desc.AdapterLuid.LowPart  = 0;
      desc.AdapterLuid.HighPart = 0;
      desc.VidPnSourceId        = 0;
      if (     pD3DKMTOpenAdapterFromHdc(&desc) == STATUS_SUCCESS
            && desc.hAdapter)
      {
         *adapter = desc.hAdapter;
         *source  = desc.VidPnSourceId;
         ret      = true;
      }
      DeleteDC(hdc);
   }
   return ret;
}

static void d3dkmt_bind(D3DKMT_HANDLE adapter, UINT source)
{
   int seq           = retro_atomic_load_relaxed_int(&d3dkmt_seq);
   D3DKMT_HANDLE old = (D3DKMT_HANDLE)
      retro_atomic_load_relaxed_int(&d3dkmt_adapter);
   retro_atomic_store_relaxed_int(&d3dkmt_seq, seq + 1);
   retro_atomic_thread_fence_release();
   retro_atomic_store_relaxed_int(&d3dkmt_adapter, (int)adapter);
   retro_atomic_store_relaxed_int(&d3dkmt_source, (int)source);
   retro_atomic_thread_fence_release();
   retro_atomic_store_release_int(&d3dkmt_seq, seq + 2);
   /* A call still in flight on the old handle fails or completes */
   if (old && pD3DKMTCloseAdapter)
   {
      D3DKMT_CLOSEADAPTER close_data;
      close_data.hAdapter = old;
      pD3DKMTCloseAdapter(&close_data);
   }
}

/* Without a monitor to follow: the first display device that opens */
static void d3dkmt_bind_first(void)
{
   unsigned i;
   DISPLAY_DEVICE add;
   add.cb = sizeof(add);
   for (i = 0; EnumDisplayDevices(NULL, i, &add, 0); i++)
   {
      D3DKMT_HANDLE adapter = 0;
      UINT source           = 0;
      if (d3dkmt_open(add.DeviceName, &adapter, &source))
      {
         d3dkmt_bind(adapter, source);
         break;
      }
   }
}

void win32_d3dkmt_follow(HWND hwnd, bool force)
{
   MONITORINFOEX info;
   D3DKMT_HANDLE adapter = 0;
   UINT source           = 0;
   HMONITOR mon          = hwnd
      ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : NULL;
   if (!mon || (mon == d3dkmt_monitor && !force))
      return;
   /* Whether or not it opens: a window being dragged asks on every
    * move */
   d3dkmt_monitor = mon;
   retro_atomic_inc_int(&d3dkmt_moves);
   /* Both exports are WDDM, absent under XDDM: nothing is bound, and
    * d3dkmt_scanline_get() reports -1. */
   if (!pD3DKMTOpenAdapterFromHdc)
      return;
   memset(&info, 0, sizeof(info));
   info.cbSize    = sizeof(MONITORINFOEX);
   if (     GetMonitorInfo(mon, (LPMONITORINFO)&info)
         && d3dkmt_open(info.szDevice, &adapter, &source))
      d3dkmt_bind(adapter, source);
}

unsigned win32_d3dkmt_generation(void)
{
   return (unsigned)retro_atomic_load_relaxed_int(&d3dkmt_moves);
}

static void d3dkmt_init(void)
{
   D3DKMT_HANDLE adapter;
   UINT source;
   if (!pD3DKMTOpenAdapterFromHdc)
   {
      HMODULE gdi32 = GetModuleHandle("gdi32.dll");
      pD3DKMTOpenAdapterFromHdc = (D3DKMTOPENADAPTERFROMHDC)
            GetProcAddress(gdi32, "D3DKMTOpenAdapterFromHdc");
      pD3DKMTGetScanLine = (D3DKMTGETSCANLINE)
            GetProcAddress(gdi32, "D3DKMTGetScanLine");
      /* Optional: d3dkmt_vblank_wait() reports its absence so the
       * caller can fall back, and an adapter left open is only that. */
      pD3DKMTWaitForVerticalBlankEvent = (D3DKMTWAITFORVERTICALBLANKEVENT)
            GetProcAddress(gdi32, "D3DKMTWaitForVerticalBlankEvent");
      pD3DKMTCloseAdapter = (D3DKMTCLOSEADAPTER)
            GetProcAddress(gdi32, "D3DKMTCloseAdapter");
      if (!pD3DKMTGetScanLine)
         pD3DKMTOpenAdapterFromHdc = NULL;
   }
   /* Until a window says which monitor it is on */
   if (pD3DKMTOpenAdapterFromHdc && !d3dkmt_bound(&adapter, &source))
      d3dkmt_bind_first();
}

#ifdef HAVE_THREADS
/* The vblank clock. D3DKMTWaitForVerticalBlankEvent takes no timeout
 * and cannot be interrupted, so a thread of its own waits on it and
 * counts for d3dkmt_vblank_wait(). It parks once nobody has asked for
 * D3DKMT_VBLANK_IDLE vblanks and while the wait fails, and is never
 * joined. */
#define D3DKMT_VBLANK_IDLE 256
static retro_eventcount_t d3dkmt_vb_tick;
static retro_eventcount_t d3dkmt_vb_wake;
static retro_atomic_int_t d3dkmt_vb_count   = RETRO_ATOMIC_INT_INITIALIZER(0);
#ifdef RETRO_ATOMIC_HAS_64
/* the latest one's time, whole */
static retro_atomic_64_t  d3dkmt_vb_at64;
#else
/* low 32 bits of the latest one's time, widened by a reading */
static retro_atomic_int_t d3dkmt_vb_at      = RETRO_ATOMIC_INT_INITIALIZER(0);
#endif
static retro_atomic_int_t d3dkmt_vb_asked   = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t d3dkmt_vb_ticking = RETRO_ATOMIC_INT_INITIALIZER(0);
/* The caller's: 0 not started, 1 running, -1 cannot */
static int d3dkmt_vb_state;

static void d3dkmt_vblank_thread(void *userdata)
{
   unsigned idle  = 0;
   unsigned quick = 0;
   (void)userdata;
   SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
   for (;;)
   {
      int key;
      D3DKMT_WAITFORVERTICALBLANKEVENT vb;
      if (retro_atomic_exchange_int(&d3dkmt_vb_asked, 0))
         idle = 0;
      if (     idle++ < D3DKMT_VBLANK_IDLE
            && d3dkmt_bound(&vb.hAdapter, &vb.VidPnSourceId))
      {
         cpu_features_bound_t waited;
         /* hDevice is documented optional and is not needed to wait
          * on a VidPn source. */
         vb.hDevice = 0;
         cpu_features_bound_begin(&waited, 200);
         if (pD3DKMTWaitForVerticalBlankEvent(&vb) == STATUS_SUCCESS)
         {
            /* The vblank's instant, published on the clock the pacer
             * holds it against */
            retro_time_t now = cpu_features_get_time_usec();
            int n            = (int)((unsigned)
               retro_atomic_load_relaxed_int(&d3dkmt_vb_count) + 1u);
            /* Called just ahead of a vblank it comes straight back
             * once; one that keeps doing so is not waiting at all */
            quick            = cpu_features_bound_left(&waited) > 0
               ? quick + 1 : 0;
            if (quick < 2)
            {
#ifdef RETRO_ATOMIC_HAS_64
               retro_atomic_store_release_64(&d3dkmt_vb_at64, (int64_t)now);
#else
               retro_atomic_store_release_int(&d3dkmt_vb_at,
                     (int)(uint32_t)now);
#endif
               retro_atomic_store_release_int(&d3dkmt_vb_count,
                     n ? n : 1);
               retro_atomic_store_release_int(&d3dkmt_vb_ticking, 1);
               retro_eventcount_notify(&d3dkmt_vb_tick);
               continue;
            }
         }
      }
      retro_atomic_store_release_int(&d3dkmt_vb_ticking, 0);
      retro_eventcount_notify(&d3dkmt_vb_tick);
      key = retro_eventcount_prepare_wait(&d3dkmt_vb_wake);
      if (retro_atomic_load_acquire_int(&d3dkmt_vb_asked))
         retro_eventcount_cancel_wait(&d3dkmt_vb_wake);
      else
         retro_eventcount_commit_wait(&d3dkmt_vb_wake, key);
      idle  = 0;
      quick = 0;
   }
}
#endif

unsigned d3dkmt_vblank_wait(unsigned seen, unsigned timeout_us,
      retro_time_t *at)
{
#ifdef HAVE_THREADS
   unsigned n;
   retro_time_t left;
#ifndef RETRO_ATOMIC_HAS_64
   retro_time_t now;
#endif
   cpu_features_bound_t bound;
   if (d3dkmt_vb_state <= 0)
   {
      sthread_t *thread;
      if (d3dkmt_vb_state < 0 || !pD3DKMTWaitForVerticalBlankEvent)
         return 0;
      d3dkmt_vb_state = -1;
      if (     !retro_eventcount_init(&d3dkmt_vb_tick)
            || !retro_eventcount_init(&d3dkmt_vb_wake)
            || !(thread = sthread_create(d3dkmt_vblank_thread, NULL)))
         return 0;
      sthread_detach(thread);
      d3dkmt_vb_state = 1;
   }
   if (!retro_atomic_load_relaxed_int(&d3dkmt_vb_asked))
   {
      retro_atomic_store_release_int(&d3dkmt_vb_asked, 1);
      retro_eventcount_notify(&d3dkmt_vb_wake);
   }
   cpu_features_bound_begin(&bound, (retro_time_t)timeout_us);
   for (;;)
   {
      int key = retro_eventcount_prepare_wait(&d3dkmt_vb_tick);
      if (!retro_atomic_load_acquire_int(&d3dkmt_vb_ticking))
      {
         retro_eventcount_cancel_wait(&d3dkmt_vb_tick);
         return 0;
      }
      n = (unsigned)retro_atomic_load_acquire_int(&d3dkmt_vb_count);
      if (n != seen || (left = cpu_features_bound_left(&bound)) <= 0)
      {
         retro_eventcount_cancel_wait(&d3dkmt_vb_tick);
         break;
      }
      retro_eventcount_commit_wait_timeout(&d3dkmt_vb_tick, key, left);
   }
#ifdef RETRO_ATOMIC_HAS_64
   *at = (retro_time_t)retro_atomic_load_acquire_64(&d3dkmt_vb_at64);
#else
   /* The vblank's 32-bit stamp widened to a reading */
   now = cpu_features_get_time_usec();
   *at = now - (retro_time_t)(uint32_t)((uint32_t)now
         - (uint32_t)retro_atomic_load_acquire_int(&d3dkmt_vb_at));
#endif
   return n;
#else
   return 0;
#endif
}

int d3dkmt_scanline_get(void)
{
   D3DKMT_GETSCANLINE sl;
   if (     pD3DKMTGetScanLine
         && d3dkmt_bound(&sl.hAdapter, &sl.VidPnSourceId))
   {
      sl.InVerticalBlank = FALSE;
      sl.ScanLine        = 0;
      if (pD3DKMTGetScanLine(&sl) == STATUS_SUCCESS)
         return sl.ScanLine;
   }
   return -1;
}
#endif /* HAVE_D3DKMT */

typedef struct win32_common_state
{
   /* Where the window sits and how big its frame is, in
    * VIDEO_POS_PACK's and VIDEO_SCALE_PACK's layouts. The origin
    * goes negative on a display left of or above the primary one,
    * and only means anything once pos_set is up. */
   unsigned pos;
   unsigned pos_dims;
#ifdef HAVE_TASKBAR
   unsigned taskbar_message;
#endif
   unsigned monitor_count;
   /* Up once a position has come from the config or from the window
    * itself. Until then the window is created wherever Windows
    * decides to put it. */
   bool pos_set;
} win32_common_state_t;

/* Module-level state: resize dimensions, refresh rate, and main window handle.
 * These are written from the window message loop and read by the video driver. */
unsigned g_win32_resize_width       = 0;
unsigned g_win32_resize_height      = 0;
float g_win32_refresh_rate          = 0.0f;
ui_window_win32_t main_window;

/* Module-level flags byte (WIN32_CMN_FLAG_*). */
uint8_t g_win32_flags               = 0;
static HMONITOR win32_monitor_last;
static HMONITOR win32_monitor_all[MAX_MONITORS];

#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
/* The monitors' handles and how many it published last for the
 * screens' Display setting, on the main window's thread. dirty:
 * enumerate again; own_dirty: the main window may be on another one;
 * published: the list up is this one, not another driver's. */
static HMONITOR win32_video_monitor_handles[VIDEO_WINDOW_DISPLAYS_MAX];
static unsigned win32_video_monitor_count;
static bool win32_video_monitors_dirty;
static bool win32_video_monitors_own_dirty;
static bool win32_video_monitors_published;
#endif

static win32_common_state_t win32_st =
{
   0,                   /* pos */
   0,                   /* pos_dims */
#ifdef HAVE_TASKBAR
   0,                   /* taskbar_message */
#endif
   0,                   /* monitor_count */
   false,               /* pos_set */
};

uint8_t win32_get_flags(void)
{
   return g_win32_flags;
}


static BOOL CALLBACK win32_monitor_enum_proc(HMONITOR hMonitor,
      HDC hdcMonitor, LPRECT lprcMonitor, LPARAM dwData)
{
   win32_common_state_t
      *g_win32           = (win32_common_state_t*)&win32_st;
   if (g_win32->monitor_count >= MAX_MONITORS)
      return FALSE;
   win32_monitor_all[g_win32->monitor_count++] = hMonitor;
   return TRUE;
}

#ifndef _XBOX
/* The foreground across a driver restart.
 *
 * A restart of the video driver - content loaded or closed, a setting
 * changed - destroys the window and makes another. When the window
 * goes, Windows hands the foreground to the next window down, which
 * is some other program's: the terminal RetroArch was started from,
 * say. The new window then asks for the foreground and is refused,
 * because Windows only lets the foreground process, or the one that
 * got the last keyboard or mouse input, take it - and with the content
 * chosen on a controller, that last input was the Enter typed in the
 * terminal. So the new window came up behind the terminal.
 *
 * If the window being destroyed is the foreground window, that is
 * noted, and the process gives itself leave to take the foreground
 * (AllowSetForegroundWindow(), which a process may call for itself
 * while it still has the foreground). The window made next asks for
 * the foreground as it always did; if it is still refused - the leave
 * is withdrawn by any keyboard or mouse input in between - it joins
 * the input queue of whichever thread has the foreground for the one
 * call, which is the way the refusal is got round. Only for a window
 * that replaces one that had the foreground a moment before: a window
 * that did not have it does not take it. */
static DWORD win32_had_foreground_at;

static void win32_foreground_note(HWND hwnd)
{
   typedef BOOL (WINAPI *allow_t)(DWORD);
   HMODULE user32;
   allow_t allow;

   win32_had_foreground_at = 0;
   if (!hwnd || win32_foreground_window() != hwnd)
      return;
   win32_had_foreground_at = GetTickCount() | 1;
   /* by name: not in every user32 this is built for */
   if (     (user32 = GetModuleHandleA("user32.dll"))
         && (allow = (allow_t)GetProcAddress(user32,
               "AllowSetForegroundWindow")))
      allow(GetCurrentProcessId());
}

static void win32_foreground_take_back(HWND hwnd)
{
   HWND  fg;
   DWORD at = win32_had_foreground_at;

   win32_had_foreground_at = 0;
   if (!at || !hwnd || GetTickCount() - at > 15000)
      return;
   if (SetForegroundWindow(hwnd) || GetForegroundWindow() == hwnd)
      return;
   if ((fg = GetForegroundWindow()))
   {
      DWORD fg_tid = GetWindowThreadProcessId(fg, NULL);
      DWORD tid    = GetCurrentThreadId();
      if (fg_tid && fg_tid != tid && AttachThreadInput(tid, fg_tid, TRUE))
      {
         SetForegroundWindow(hwnd);
         AttachThreadInput(tid, fg_tid, FALSE);
      }
   }
}

void win32_monitor_from_window(void)
{
   ui_window_t *window       = NULL;

   win32_monitor_last        =
      MonitorFromWindow(main_window.hwnd, MONITOR_DEFAULTTONEAREST);
   win32_foreground_note(main_window.hwnd);

   window = (ui_window_t*)ui_companion_driver_get_window_ptr();

   if (window)
      window->destroy(&main_window);
}
#endif

int win32_change_display_settings(const char *str, void *devmode_data,
      unsigned flags)
{
#if _WIN32_WINDOWS >= 0x0410 || _WIN32_WINNT >= 0x0410
   /* Windows 98 and later codepath */
   return ChangeDisplaySettingsEx(str, (DEVMODE*)devmode_data,
         NULL, flags, NULL);
#else
   /* Windows 95 / NT codepath */
   return ChangeDisplaySettings((DEVMODE*)devmode_data, flags);
#endif
}

void win32_monitor_get_info(void)
{
   MONITORINFOEX current_mon;

   memset(&current_mon, 0, sizeof(current_mon));
   current_mon.cbSize = sizeof(MONITORINFOEX);

   GetMonitorInfo(win32_monitor_last, (LPMONITORINFO)&current_mon);

   win32_change_display_settings(current_mon.szDevice, NULL, 0);
}

void win32_monitor_info(void *data, void *hm_data, unsigned *mon_id)
{
   unsigned i;
   settings_t *settings  = config_get_ptr();
   MONITORINFOEX *mon    = (MONITORINFOEX*)data;
   HMONITOR *hm_to_use   = (HMONITOR*)hm_data;
   /* Reached from the display server's teardown as well as from
    * window setup, and the settings are gone by the end of a
    * shutdown: without one, the monitor the window is on is the
    * only answer there is. */
   unsigned fs_monitor   = settings ? settings->uints.video_monitor_index : 0;
   win32_common_state_t
      *g_win32           = (win32_common_state_t*)&win32_st;

   if (!win32_monitor_last)
      win32_monitor_last = MonitorFromWindow(GetDesktopWindow(),
            MONITOR_DEFAULTTONEAREST);

   *hm_to_use            = win32_monitor_last;

   if (fs_monitor && fs_monitor <= g_win32->monitor_count
         && win32_monitor_all[fs_monitor - 1])
   {
      *hm_to_use = win32_monitor_all[fs_monitor - 1];
      *mon_id    = fs_monitor - 1;
   }
   else
   {
      for (i = 0; i < g_win32->monitor_count; i++)
      {
         if (win32_monitor_all[i] != *hm_to_use)
            continue;

         *mon_id = i;
         break;
      }
   }

   if (*hm_to_use)
   {
      memset(mon, 0, sizeof(*mon));
      mon->cbSize = sizeof(MONITORINFOEX);

      GetMonitorInfo(*hm_to_use, (LPMONITORINFO)mon);
   }
}

void win32_get_video_size(void *data,
      unsigned *dims)
{
   HWND         window     = win32_get_window();

   if (window)
   {
      *dims = VIDEO_SCALE_PACK(g_win32_resize_width, g_win32_resize_height);
   }
   else
   {
      RECT mon_rect;
      MONITORINFOEX current_mon;
      unsigned mon_id      = 0;
      HMONITOR hm_to_use   = NULL;

      win32_monitor_info(&current_mon, &hm_to_use, &mon_id);
      mon_rect             = current_mon.rcMonitor;
      *dims = VIDEO_SCALE_PACK(mon_rect.right - mon_rect.left,
            mon_rect.bottom - mon_rect.top);
   }
}



static void win32_resize_after_display_change(HWND hwnd, HMONITOR monitor)
{
   MONITORINFO info;
   info.cbSize = sizeof(info);
   if (GetMonitorInfo(monitor, &info))
      SetWindowPos(hwnd, 0, 0, 0,
            info.rcMonitor.right  - info.rcMonitor.left,
            info.rcMonitor.bottom - info.rcMonitor.top,
            SWP_NOMOVE);
}



static void win32_save_position(void)
{
   RECT rect;
   WINDOWPLACEMENT placement;
   win32_common_state_t *g_win32     = (win32_common_state_t*)&win32_st;
   settings_t *settings              = config_get_ptr();
   bool window_save_positions        = settings->bools.video_window_save_positions;

   placement.length                  = sizeof(placement);
   placement.flags                   = 0;
   placement.showCmd                 = 0;
   placement.ptMinPosition.x         = 0;
   placement.ptMinPosition.y         = 0;
   placement.ptMaxPosition.x         = 0;
   placement.ptMaxPosition.y         = 0;
   placement.rcNormalPosition.left   = 0;
   placement.rcNormalPosition.top    = 0;
   placement.rcNormalPosition.right  = 0;
   placement.rcNormalPosition.bottom = 0;

   /* If SETTINGS_FLG_SKIP_WINDOW_POSITIONS is set, it means we've
    * just unloaded an override that had fullscreen mode
    * enabled while we have windowed mode set globally,
    * in this case we skip the following blocks to not
    * end up with fullscreen size and position. */
   if (!(settings->flags & SETTINGS_FLG_SKIP_WINDOW_POSITIONS))
   {
      if (GetWindowPlacement(main_window.hwnd, &placement))
      {
         g_win32->pos        = VIDEO_POS_PACK(
               placement.rcNormalPosition.left,
               placement.rcNormalPosition.top);
         g_win32->pos_set    = true;
      }

      if (GetWindowRect(main_window.hwnd, &rect))
      {
         g_win32->pos_dims   = VIDEO_SCALE_PACK(
               rect.right  - rect.left,
               rect.bottom - rect.top);
      }
   }
   else
      settings->flags &= ~SETTINGS_FLG_SKIP_WINDOW_POSITIONS;

   if (window_save_positions)
   {
      video_driver_state_t *video_st = video_state_get_ptr();
      uint32_t video_st_flags        = (uint32_t)retro_atomic_load_relaxed_int(&video_st->flags);
      bool video_fullscreen          = settings->bools.video_fullscreen;

      if (     !video_fullscreen
            && !(video_st_flags & VIDEO_FLAG_FORCE_FULLSCREEN)
            && !(video_st_flags & VIDEO_FLAG_IS_SWITCHING_DISPLAY_MODE))
      {
         bool ui_menubar_enable                     = settings->bools.ui_menubar_enable;
         bool window_show_decor                     = settings->bools.video_window_show_decorations;
         unsigned win_w                             = VIDEO_SCALE_W(g_win32->pos_dims);
         unsigned win_h                             = VIDEO_SCALE_H(g_win32->pos_dims);

         /* The frame the window reports includes whatever chrome it
          * is wearing; the setting holds the client area, so take the
          * chrome off both axes before the pair is stored. */
         if (window_show_decor)
         {
            int border_thickness                    = GetSystemMetrics(SM_CXSIZEFRAME);
            int title_bar_height                    = GetSystemMetrics(SM_CYCAPTION);
            win_w                                  -= border_thickness * 2;
            win_h                                  -= border_thickness * 2;
            win_h                                  -= title_bar_height;
         }
         if (ui_menubar_enable)
         {
            int menu_bar_height                     = GetSystemMetrics(SM_CYMENU);
            win_h                                  -= menu_bar_height;
         }

         settings->uints.window_position_pos        = g_win32->pos;
         settings->uints.window_position_dims       = VIDEO_SCALE_PACK(win_w, win_h);
      }
   }
}

/* Get minimum window size for running core. */
static void win32_get_av_info_geometry(unsigned *width, unsigned *height)
{
   video_driver_state_t *video_st = video_state_get_ptr();
   runloop_state_t *runloop_st    = runloop_state_get_ptr();

   /* Don't bother while fast-forwarding. */
   if (!video_st || runloop_st->flags & RUNLOOP_FLAG_FASTMOTION)
      return;

   if (video_st->av_info.geometry.aspect_ratio > 0)
      *width                      = roundf(
              video_st->av_info.geometry.base_height
            * video_st->av_info.geometry.aspect_ratio);
   else
      *width                      = video_st->av_info.geometry.base_width;

   *height                        = video_st->av_info.geometry.base_height;
}

/* Published RETROKMOD_* mask, written only by
 * win32_update_keyboard_mods() from the thread that owns the main
 * window's message queue, read from anywhere. */
static retro_atomic_int_t win32_kb_mods;

/* GetKeyState and GetKeyboardState read the same per-thread
 * synchronous key table, but only GetKeyboardState exposes it in its
 * documented form: a 256-byte array with 0x80 for down and 0x01 for
 * toggled. GetKeyState repacks those bits into a SHORT in which only
 * bit 15 is contractual.
 *
 * Every implementation happens to also set bit 7 on the down value,
 * so the 0x80 mask this code used to apply did work - user.exe
 * 4.10.2222 (Windows 98 SE, 16-bit) builds it with mov bx,0xff80,
 * user32 5.1.2600.2180 (XP SP2, x86) with or edi,0xff80, and user32
 * 10.0.26100.7462 (24H2, x64) with or ax,0xff80. Three unrelated
 * implementations, twenty-six years, no shared code, same constant.
 * It is still undocumented, and GetAsyncKeyState in those same three
 * binaries returns 0x8000 with bit 7 clear, so the mask is not even
 * consistent between the two calls. Use the documented byte form.
 *
 * One call is also cheaper, and more so the older the target. On NT
 * the GetKeyState cache covers virtual-key codes below 0x20 only, so
 * VK_NUMLOCK, VK_SCROLL, VK_LWIN and VK_RWIN each took an
 * unconditional kernel transition per key. On 9x user32 does not
 * implement either function: both are four-byte stubs that select a
 * thunk ordinal and jump into 16-bit user.exe through FT_Thunk, so
 * every query was a 32->16 transition. There GetKeyboardState is a
 * flat 256-byte copy of the table in its native layout while
 * GetKeyState is the call doing extra work to repack it.
 *
 * The table is per-thread and is only advanced as that thread
 * dispatches keyboard messages, so this must run on the thread owning
 * the main window. Every caller below is a window procedure for that
 * window, or window creation on the same thread. Everyone else reads
 * the published value through win32_get_keyboard_mods(). */
uint16_t win32_update_keyboard_mods(void)
{
   BYTE ks[256];
   uint16_t mod = 0;

   if (!GetKeyboardState(ks))
      return (uint16_t)retro_atomic_load_acquire_int(&win32_kb_mods);

   if (ks[VK_SHIFT]   & 0x80)
      mod |= RETROKMOD_SHIFT;
   if (ks[VK_CONTROL] & 0x80)
      mod |= RETROKMOD_CTRL;
   if (ks[VK_MENU]    & 0x80)
      mod |= RETROKMOD_ALT;
   if (ks[VK_CAPITAL] & 0x01)
      mod |= RETROKMOD_CAPSLOCK;
   if (ks[VK_SCROLL]  & 0x01)
      mod |= RETROKMOD_SCROLLOCK;
   if (ks[VK_NUMLOCK] & 0x01)
      mod |= RETROKMOD_NUMLOCK;
   if ((ks[VK_LWIN] | ks[VK_RWIN]) & 0x80)
      mod |= RETROKMOD_META;

   retro_atomic_store_release_int(&win32_kb_mods, (int)mod);
   return mod;
}

uint16_t win32_get_keyboard_mods(void)
{
   return (uint16_t)retro_atomic_load_acquire_int(&win32_kb_mods);
}

#if !defined(_XBOX)
#ifndef WM_ENTERSIZEMOVE
#define WM_ENTERSIZEMOVE 0x0231
#endif
#ifndef WM_EXITSIZEMOVE
#define WM_EXITSIZEMOVE  0x0232
#endif
#ifndef WM_ENTERMENULOOP
#define WM_ENTERMENULOOP 0x0211
#endif
#ifndef WM_EXITMENULOOP
#define WM_EXITMENULOOP  0x0212
#endif

#include "win32_pump.h"

static retro_atomic_int_t win32_modal_count = RETRO_ATOMIC_INT_INITIALIZER(0);

#ifndef HAVE_THREADS
static unsigned win32_modal_depth;
static win32_pump_t win32_messages;
static uint8_t win32_sizemove_depth;
static bool win32_sizemove_stopped_audio;
#elif defined(_MSC_VER)
static __declspec(thread) unsigned win32_modal_depth;
static __declspec(thread) win32_pump_t win32_messages;
static __declspec(thread) uint8_t win32_sizemove_depth;
static __declspec(thread) bool win32_sizemove_stopped_audio;
#else
static __thread unsigned win32_modal_depth;
static __thread win32_pump_t win32_messages;
static __thread uint8_t win32_sizemove_depth;
static __thread bool win32_sizemove_stopped_audio;
#endif

void win32_message_pump_free(void)
{
   if (win32_pump_free(&win32_messages) && win32_modal_depth)
   {
      retro_atomic_fetch_sub_int(&win32_modal_count, (int)win32_modal_depth);
      win32_modal_depth = 0;
   }
}

bool win32_message_pump(bool (*next)(void))
{
#ifdef HAVE_THREADS
   if (!win32_messages.messages && !task_is_on_main_thread()
         && !video_thread_host_set_cleanup(win32_message_pump_free))
      return false;
#endif
   return win32_pump_run(&win32_messages, next);
}

bool win32_message_modal_active(void)
{
   return retro_atomic_load_acquire_int(&win32_modal_count) > 0;
}

bool win32_message_dispatching(void)
{
   return win32_pump_dispatching(&win32_messages);
}

bool win32_message_idle(HWND hwnd)
{
   return win32_pump_idle(&win32_messages, hwnd);
}

bool win32_message_paint(HWND hwnd)
{
   return win32_pump_paint(&win32_messages, hwnd);
}

void win32_sizemove_enter(HWND hwnd)
{
   win32_modal_depth++;
   retro_atomic_fetch_add_int(&win32_modal_count, 1);
   if (win32_pump_enter(&win32_messages, hwnd))
      return;
   if (win32_sizemove_depth++ || video_driver_is_threaded())
      return;
   win32_sizemove_stopped_audio = false;
   if (!(runloop_state_get_ptr()->flags & RUNLOOP_FLAG_PAUSED))
      win32_sizemove_stopped_audio = audio_driver_stop();
}

void win32_sizemove_exit(HWND hwnd)
{
   (void)hwnd;
   if (win32_modal_depth)
   {
      win32_modal_depth--;
      retro_atomic_fetch_sub_int(&win32_modal_count, 1);
   }
   if (win32_messages.depth)
   {
      win32_pump_leave(&win32_messages);
      return;
   }
   if (!win32_sizemove_depth || --win32_sizemove_depth
         || video_driver_is_threaded())
      return;
   if (win32_sizemove_stopped_audio && !audio_driver_start(false))
      RARCH_WARN("[Win32] Audio did not restart after a window size/move.\n");
   win32_sizemove_stopped_audio = false;
}

void win32_sizemove_abort(HWND hwnd)
{
   if ((win32_messages.modal_window == hwnd || win32_sizemove_depth)
         && win32_modal_depth)
   {
      retro_atomic_fetch_sub_int(&win32_modal_count, (int)win32_modal_depth);
      win32_modal_depth = 0;
   }
   win32_pump_abort(&win32_messages, hwnd);
   win32_sizemove_depth         = 0;
   win32_sizemove_stopped_audio = false;
}

/* Older SDK headers stop short of the resume notification. */
#ifndef WM_POWERBROADCAST
#define WM_POWERBROADCAST 0x0218
#endif
#ifndef PBT_APMRESUMEAUTOMATIC
#define PBT_APMRESUMEAUTOMATIC 0x0012
#endif

#ifdef HAVE_DINPUT
/* dinput_joypad.c; also set and cleared by xinput_hybrid_joypad.c */
extern volatile bool g_dinput_enum_inflight;
#endif

/* Called from the input driver's WM_DEVICECHANGE, on the thread that
 * owns the main window - the one the device notification is
 * registered on. */
void win32_hotplug_arm(void)
{
   if (main_window.hwnd)
      SetTimer(main_window.hwnd, WIN32_HOTPLUG_TIMER_ID,
            WIN32_HOTPLUG_SETTLE_MS, NULL);
}

/* Called from the input driver's WM_TIMER. Returns true when the
 * joypad driver should be reinitialised now. While a DirectInput
 * enumeration from the previous reinit is still walking the device
 * tree, re-arm and look again one settle period later instead:
 * reinitialising now would discard that walk and queue a fresh one
 * behind it, since the task queue runs one task at a time. */
bool win32_hotplug_due(void)
{
   if (!main_window.hwnd)
      return false;
   KillTimer(main_window.hwnd, WIN32_HOTPLUG_TIMER_ID);
#ifdef HAVE_DINPUT
   if (g_dinput_enum_inflight)
   {
      win32_hotplug_arm();
      return false;
   }
#endif
   return true;
}
#endif

static LRESULT CALLBACK wnd_proc_common(
      bool *quit, HWND hwnd, UINT message,
      WPARAM wparam, LPARAM lparam)
{
#ifdef HAVE_TASKBAR
   win32_common_state_t *g_win32 = (win32_common_state_t*)&win32_st;
   if (   !(g_win32_flags & WIN32_CMN_FLAG_TASKBAR_CREATED)
       && g_win32->taskbar_message
       && message == g_win32->taskbar_message)
      g_win32_flags |= WIN32_CMN_FLAG_TASKBAR_CREATED;
#endif

   switch (message)
   {
      case WM_SYSCOMMAND:
         /* Prevent screensavers, etc, while running. */
         switch (wparam)
         {
            case SC_SCREENSAVE:
            case SC_MONITORPOWER:
               *quit = true;
               break;
         }
         break;
      case WM_DROPFILES:
         win32_drag_query_file(hwnd, wparam, NULL);
         DragFinish((HDROP)wparam);
         break;
      case WM_CHAR:
         *quit = true;
         {
            uint16_t mod          = 0;

            mod = win32_update_keyboard_mods();

            /* Seems to be hard to synchronize
             * WM_CHAR and WM_KEYDOWN properly.
             */
            input_keyboard_event(true, RETROK_UNKNOWN,
                  (uint32_t)wparam, mod, RETRO_DEVICE_KEYBOARD);
         }
         return TRUE;
      case WM_CLOSE:
      case WM_DESTROY:
      case WM_QUIT:
#if !defined(_XBOX)
         win32_sizemove_abort(hwnd);
#endif
         g_win32_flags |= WIN32_CMN_FLAG_QUIT;
         *quit          = true;
         /* fall-through */
      case WM_MOVE:
         win32_save_position();
#ifdef HAVE_D3DKMT
         win32_d3dkmt_follow(hwnd, false);
#endif
         /* It may be on another monitor now */
         video_driver_window_output_changed();
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
         win32_video_monitors_own_dirty = true;
#endif
         break;
#if !defined(_XBOX)
      case WM_ENTERSIZEMOVE:
      case WM_ENTERMENULOOP:
         win32_sizemove_enter(hwnd);
         break;
      case WM_EXITSIZEMOVE:
      case WM_EXITMENULOOP:
         win32_sizemove_exit(hwnd);
         break;
      case WM_POWERBROADCAST:
         /* The system has woken from sleep or hibernation. A
          * controller can come back from that with its handle dead
          * and no device-change notification to say so: a DirectInput
          * pad then reports itself lost, is dropped, and nothing
          * brings it back short of replugging it. Look for
          * controllers again the way a device change does - through
          * the same settle timer, so the reinit runs once and after
          * the bus has had a moment to come back. A device that
          * takes longer still announces itself with a device change
          * of its own. */
         if (wparam == PBT_APMRESUMEAUTOMATIC)
            win32_hotplug_arm();
         break;
      case WM_TIMER:
         /* A hotplug timer reaching here was armed by an input driver
          * this window's wndproc does not route it to. It is one-shot
          * by intent; stop it rather than let it tick forever. */
         if (wparam == WIN32_HOTPLUG_TIMER_ID)
         {
            KillTimer(hwnd, WIN32_HOTPLUG_TIMER_ID);
            *quit = true;
            return 0;
         }
         break;
#endif
      case WM_SIZE:
         /* Do not send resize message if we minimize. */
         if (     wparam != SIZE_MAXHIDE
               && wparam != SIZE_MINIMIZED)
         {
            if (     LOWORD(lparam) != g_win32_resize_width
                  || HIWORD(lparam) != g_win32_resize_height)
            {
               g_win32_resize_width  = LOWORD(lparam);
               g_win32_resize_height = HIWORD(lparam);
               g_win32_flags        |= WIN32_CMN_FLAG_RESIZED;
            }
         }
         *quit = true;
         break;
      case WM_GETMINMAXINFO:
         {
            MINMAXINFO FAR *lpMinMaxInfo   = (MINMAXINFO FAR *)lparam;
            settings_t *settings           = config_get_ptr();
            unsigned min_width             = MIN_WIDTH;
            unsigned min_height            = MIN_HEIGHT;
            bool window_show_decor         = settings ? settings->bools.video_window_show_decorations : true;
            bool ui_menubar_enable         = settings ? settings->bools.ui_menubar_enable : true;

            if (settings && settings->bools.video_window_save_positions)
               break;

            win32_get_av_info_geometry(&min_width, &min_height);

            if (window_show_decor)
            {
               int border_thickness        = GetSystemMetrics(SM_CXSIZEFRAME);
               int title_bar_height        = GetSystemMetrics(SM_CYCAPTION);

               min_width                  += border_thickness * 2;
               min_height                 += border_thickness * 2 + title_bar_height;
            }

            if (ui_menubar_enable)
            {
               int menu_bar_height         = GetSystemMetrics(SM_CYMENU);

               min_height                 += menu_bar_height;
            }

            lpMinMaxInfo->ptMinTrackSize.x = min_width;
            lpMinMaxInfo->ptMinTrackSize.y = min_height;

            lpMinMaxInfo->ptMaxTrackSize.x = min_width  * 20;
            lpMinMaxInfo->ptMaxTrackSize.y = min_height * 20;
         }
         break;
      case WM_COMMAND:
         win32_menu_loop(main_window.hwnd, wparam);
         break;
#ifdef HAVE_THREADS
      case WM_BROWSER_OPEN_RESULT:
         /* The threaded file-dialog picked a file.
          * LPARAM is a heap-allocated win32_browser_thread_data_t*. */
         {
            win32_browser_thread_data_t *td =
               (win32_browser_thread_data_t *)lparam;
            if (td)
            {
               settings_t      *settings = config_get_ptr();
               video_driver_state_t *video_st = video_state_get_ptr();

               switch (td->mode)
               {
                  case WIN32_BROWSER_MODE_LOAD_CORE:
                     win32_load_core_from_gui(td->path);
                     break;
                  case WIN32_BROWSER_MODE_LOAD_CONTENT:
                     win32_load_content_from_gui(td->path);
                     break;
                  default:
                     break;
               }

               /* Full screen: hide mouse now that the dialog is gone */
               if (settings->bools.video_fullscreen)
               {
                  if (     video_st->poke
                        && video_st->poke->show_mouse)
                     video_st->poke->show_mouse(video_st->data, false);
               }

               free(td);
            }
         }
         break;
      case WM_BROWSER_CANCELLED:
         /* The threaded file-dialog was cancelled / closed.
          * LPARAM is a heap-allocated win32_browser_thread_data_t*. */
         {
            win32_browser_thread_data_t *td =
               (win32_browser_thread_data_t *)lparam;
            if (td)
            {
               settings_t      *settings = config_get_ptr();
               video_driver_state_t *video_st = video_state_get_ptr();

               /* Full screen: hide mouse now that the dialog is gone */
               if (settings->bools.video_fullscreen)
               {
                  if (     video_st->poke
                        && video_st->poke->show_mouse)
                     video_st->poke->show_mouse(video_st->data, false);
               }

               free(td);
            }
         }
         break;
#endif /* HAVE_THREADS */
   }
   return 0;
}

/* The kind of input driver the window's messages are routed for, and
 * the video family the window belongs to. Both are set by
 * win32_window_proc_setup() before the window is created. */
static enum win32_input_kind   win32_wnd_input  = WIN32_INPUT_OTHER;
static enum win32_window_family win32_wnd_family = WIN32_WINDOW_D3D;

/* win32_msg_route.h spells out Windows' message numbers so that it can
 * be built without the SDK. They are the SDK's. */
typedef char win32_msg_route_numbers_check[
   (     WIN32_MSG_DESTROY            == WM_DESTROY
      && WIN32_MSG_MOVE               == WM_MOVE
      && WIN32_MSG_SIZE               == WM_SIZE
      && WIN32_MSG_SETFOCUS           == WM_SETFOCUS
      && WIN32_MSG_KILLFOCUS          == WM_KILLFOCUS
      && WIN32_MSG_CLOSE              == WM_CLOSE
      && WIN32_MSG_QUIT               == WM_QUIT
      && WIN32_MSG_GETMINMAXINFO      == WM_GETMINMAXINFO
      && WIN32_MSG_DISPLAYCHANGE      == WM_DISPLAYCHANGE
      && WIN32_MSG_NCLBUTTONDBLCLK    == WM_NCLBUTTONDBLCLK
      && WIN32_MSG_KEYDOWN            == WM_KEYDOWN
      && WIN32_MSG_KEYUP              == WM_KEYUP
      && WIN32_MSG_CHAR               == WM_CHAR
      && WIN32_MSG_SYSKEYDOWN         == WM_SYSKEYDOWN
      && WIN32_MSG_SYSKEYUP           == WM_SYSKEYUP
      && WIN32_MSG_IME_ENDCOMPOSITION == WM_IME_ENDCOMPOSITION
      && WIN32_MSG_IME_COMPOSITION    == WM_IME_COMPOSITION
      && WIN32_MSG_COMMAND            == WM_COMMAND
      && WIN32_MSG_SYSCOMMAND         == WM_SYSCOMMAND
      && WIN32_MSG_TIMER              == WM_TIMER
      && WIN32_MSG_MOUSEMOVE          == WM_MOUSEMOVE
      && WIN32_MSG_MOUSEWHEEL         == WM_MOUSEWHEEL
      && WIN32_MSG_MOUSEHWHEEL        == WM_MOUSEHWHEEL
      && WIN32_MSG_ENTERMENULOOP      == WM_ENTERMENULOOP
      && WIN32_MSG_EXITMENULOOP       == WM_EXITMENULOOP
      && WIN32_MSG_POWERBROADCAST     == WM_POWERBROADCAST
      && WIN32_MSG_DEVICECHANGE       == WM_DEVICECHANGE
      && WIN32_MSG_ENTERSIZEMOVE      == WM_ENTERSIZEMOVE
      && WIN32_MSG_EXITSIZEMOVE       == WM_EXITSIZEMOVE
      && WIN32_MSG_DROPFILES          == WM_DROPFILES
      && WIN32_MSG_POINTERUPDATE      == WM_POINTERUPDATE
      && WIN32_MSG_POINTERDOWN        == WM_POINTERDOWN
      && WIN32_MSG_POINTERUP          == WM_POINTERUP
      && WIN32_MSG_POINTERCAPTURECHANGED == WM_POINTERCAPTURECHANGED
#ifdef HAVE_THREADS
      && WIN32_MSG_BROWSER_OPEN_RESULT == WM_BROWSER_OPEN_RESULT
      && WIN32_MSG_BROWSER_CANCELLED   == WM_BROWSER_CANCELLED
#endif
      && WIN32_MSG_HOTPLUG_TIMER_ID   == WIN32_HOTPLUG_TIMER_ID) ? 1 : -1];

#if defined(_MSC_VER) && !defined(_XBOX)
#pragma comment(lib, "Imm32")
#endif

/* Offer a message to the input driver. True if the driver took it. */
static bool win32_wnd_input_message(UINT message,
      WPARAM wparam, LPARAM lparam)
{
   switch (win32_wnd_input)
   {
#ifdef HAVE_DINPUT
      case WIN32_INPUT_DINPUT:
         {
            void *input_data = (void*)(LONG_PTR)GetWindowLongPtr(
                  main_window.hwnd, GWLP_USERDATA);
            return input_data && dinput_handle_message(input_data,
                  message, wparam, lparam);
         }
#endif
#if defined(HAVE_WINRAWINPUT) && !defined(_XBOX)
      case WIN32_INPUT_WINRAW:
         return winraw_handle_message(message, wparam, lparam);
#endif
      default:
         break;
   }
   return false;
}

#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
static void win32_video_windows_unsettled(void);
static void win32_video_windows_ime_sync(void);
static win32_video_window_t *win32_video_window_of(HWND hwnd);
#endif

/* The window procedure, past the window's creation. What it does with
 * a message is win32_msg_route()'s answer for the kind of input driver
 * in use; the steps are taken here, in order. */
static LRESULT win32_wnd_proc_route(HWND hwnd,
      UINT message, WPARAM wparam, LPARAM lparam)
{
   win32_common_state_t *g_win32 = (win32_common_state_t*)&win32_st;
   unsigned route;

#ifdef HAVE_TASKBAR
   if (   !(g_win32_flags & WIN32_CMN_FLAG_TASKBAR_CREATED)
       && g_win32->taskbar_message
       && message == g_win32->taskbar_message)
      g_win32_flags |= WIN32_CMN_FLAG_TASKBAR_CREATED;
#endif

   route = win32_msg_route(win32_wnd_input,
#if defined(_XBOX)
         false,
#else
         true,
#endif
#ifdef HAVE_THREADS
         true,
#else
         false,
#endif
         (unsigned)message, wparam == WIN32_HOTPLUG_TIMER_ID);

   if (!route)
      return DefWindowProc(hwnd, message, wparam, lparam);

#if defined(HAVE_DINPUT) || !defined(_XBOX)
   if (route & WIN32_ROUTE_IME_END)
      input_keyboard_event(true, 1, 0x80000000, 0, RETRO_DEVICE_KEYBOARD);

   if (route & WIN32_ROUTE_IME_TEXT)
   {
      HIMC hIMC   = ImmGetContext(hwnd);
      bool korean = win32_ime_korean();

      if (hIMC)
      {
         /* What was committed, whole: written by Windows into a slot
          * of the frontend's, which puts it in the line from there. */
         if (lparam & GCS_RESULTSTR)
         {
            unsigned  slot;
            uint16_t *text = input_keyboard_text_claim(&slot);

            if (text)
            {
               LONG bytes = ImmGetCompositionStringW(hIMC, GCS_RESULTSTR,
                     text, INPUT_TEXT_SLOT_UNITS * sizeof(uint16_t));
               input_keyboard_text_commit(slot,
                     (bytes > 0 && bytes <= (LONG)(INPUT_TEXT_SLOT_UNITS
                        * sizeof(uint16_t)))
                     ? (size_t)bytes / sizeof(uint16_t) : 0);
            }
         }

         /* The Korean syllable being made, shown in the line: its
          * UTF-8 - 3 bytes at most, in the low 24 bits - and above 1
          * byte the composition flag in the high byte, as the receiver
          * expects. */
         if (korean && (lparam & GCS_COMPSTR))
         {
            wchar_t wstr[2];
            LONG    bytes = ImmGetCompositionStringW(hIMC,
                  GCS_COMPSTR, wstr, sizeof(wstr));

            if (bytes > 0 && bytes <= (LONG)sizeof(wstr))
            {
               const wchar_t *p   = wstr;
               const wchar_t *end = wstr + bytes / sizeof(wchar_t);
               while (p < end)
               {
                  uint32_t packed = 0;
                  uint32_t cp     = win32_ime_next_cp(&p, end);
                  size_t   len    = (cp < 0x10000)
                     ? utf8_put((char*)&packed, cp) : 0;

                  if (!len)
                     continue;
                  if (len >= 2)
                     ((unsigned char*)&packed)[3] = (unsigned char)
                        (GCS_COMPSTR | (GCS_COMPSTR >> 4));
                  input_keyboard_event(true, 1, packed, 0,
                        RETRO_DEVICE_KEYBOARD);
               }
            }
         }

         ImmReleaseContext(hwnd, hIMC);
      }

      /* Any other IME shows its composition itself. It is handed the
       * message without the result, which has been taken, so that it
       * makes no WM_IME_CHAR - and no WM_CHAR - of it as well. */
      if (!korean)
         return DefWindowProc(hwnd, message, wparam, lparam
               & ~(LPARAM)(GCS_RESULTSTR     | GCS_RESULTCLAUSE
                         | GCS_RESULTREADSTR | GCS_RESULTREADCLAUSE));
      return 0;
   }
#endif

   if (route & WIN32_ROUTE_KEY)
   {
      if (route & (WIN32_ROUTE_KEY_MODS | WIN32_ROUTE_KEY_EVENT))
      {
         bool keydown     = !(message == WM_KEYUP || message == WM_SYSKEYUP);
         unsigned keysym  = (lparam >> 16) & 0xff;
         bool extended    = (lparam >> 24) & 0x1;

         /* Virtual keyboards can send shortcuts and numeric edits without
          * a scan code. Preserve physical key positions whenever supplied. */
         if (!keysym && ((wparam >= 'A' && wparam <= 'Z') ||
               (wparam >= '0' && wparam <= '9') ||
               (wparam >= VK_NUMPAD0 && wparam <= VK_NUMPAD9) ||
               wparam == VK_RETURN || wparam == VK_BACK || wparam == VK_ESCAPE))
            keysym = MapVirtualKey((UINT)wparam, 0/*MAPVK_VK_TO_VSC*/);

         /* Virtual Delete can arrive with only the extended flag. */
         if (!keysym && wparam == VK_DELETE)
         {
            keysym   = 0x53;
            extended = true;
         }

         /* NumLock vs Pause correction */
         if (keysym == 0x45 && (wparam == VK_NUMLOCK || wparam == VK_PAUSE))
            extended = !extended;

         /* extended keys will map to dinput if the high bit is set */
         if (extended)
            keysym |= 0x80;

#ifdef HAVE_WIN32INPUT
         /* the plain Win32 input driver has the keys that are down
          * from here and nowhere else */
         win32_input_key_message(keysym, keydown);
#endif

         /* tell the driver about shift and alt key events */
         if (     (route & WIN32_ROUTE_KEY_MODS)
               && (     keysym == 0x2A/*DIK_LSHIFT*/
                     || keysym == 0x36/*DIK_RSHIFT*/
                     || keysym == 0x38/*DIK_LMENU*/
                     || keysym == 0xB8/*DIK_RMENU*/)
               && win32_wnd_input_message(message, wparam, lparam))
            return 0; /* key up already handled by the driver */

         if (route & WIN32_ROUTE_KEY_EVENT)
         {
            unsigned keycode = input_keymaps_translate_keysym_to_rk(keysym);
            uint16_t mod     = win32_update_keyboard_mods();

            input_keyboard_event(keydown, keycode,
                  0, mod, RETRO_DEVICE_KEYBOARD);
         }
      }

      if (message != WM_SYSKEYDOWN)
         return 0;

      if (     wparam == VK_F10
            || wparam == VK_MENU
            || wparam == VK_RSHIFT)
         return 0;
   }

   /* The focus lost by a window that is no longer the main window.
    *
    * The input driver keeps one focus for the process, and the mouse
    * is clipped for the process: both go by the main window. Threaded
    * video turned on or off moves the window to another thread: the
    * new window is another thread's, and the old one is told it lost
    * the focus through its own thread's queue, which that thread gets
    * to after the new window is up - the loss would then clear the
    * driver's focus and the keyboard would be dead until the next
    * Alt-Tab. That is not the process losing the focus, and it is not
    * passed on. If the focus does leave, the main window is told so
    * itself. */
   if (     message == WM_KILLFOCUS
         && main_window.hwnd && hwnd != main_window.hwnd)
      route &= ~(WIN32_ROUTE_INPUT | WIN32_ROUTE_CLIP_ON | WIN32_ROUTE_CLIP_OFF);
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
   /* To one of its own screens' windows: the mouse stays clipped */
   else if (message == WM_KILLFOCUS && wparam)
   {
      win32_video_window_t *to = win32_video_window_of((HWND)wparam);
      if (to && !to->common.closed)
         route &= ~WIN32_ROUTE_CLIP_OFF;
   }
#endif

#ifdef HAVE_CLIP_WINDOW
   if (     (route & (WIN32_ROUTE_CLIP_ON | WIN32_ROUTE_CLIP_OFF))
         && (input_driver_get_flags() & INP_FLAG_GRAB_MOUSE_STATE))
      win32_clip_window((route & WIN32_ROUTE_CLIP_ON) != 0);
#endif

   if (     (route & WIN32_ROUTE_INPUT)
         && win32_wnd_input_message(message, wparam, lparam))
      return 0;

   if (route & WIN32_ROUTE_COMMON)
   {
      bool quit   = false;
      LRESULT ret = wnd_proc_common(&quit, hwnd, message, wparam, lparam);
      if (quit)
         return ret;
   }

   if (route & WIN32_ROUTE_DISPLAY)
   {
      /* Fix size after display mode switch when using SR */
      HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
      if (mon)
         win32_resize_after_display_change(hwnd, mon);
#ifdef HAVE_D3DKMT
      win32_d3dkmt_follow(hwnd, true);
#endif
      video_driver_window_output_changed();
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
      win32_video_monitors_dirty     = true;
      win32_video_monitors_own_dirty = true;
      win32_video_windows_unsettled();
#endif
   }

   return DefWindowProc(hwnd, message, wparam, lparam);
}

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
extern void create_gl_context(HWND hwnd, bool *quit);
extern void create_gles_context(HWND hwnd, bool *quit);

static LRESULT wnd_proc_wgl_wm_create(HWND hwnd)
{
   extern enum gfx_ctx_api win32_api;
   bool is_quit = false;
   switch (win32_api)
   {
      case GFX_CTX_OPENGL_API:
#if (defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)) && !defined(HAVE_OPENGLES)
         create_gl_context(hwnd, &is_quit);
#endif
         break;

      case GFX_CTX_OPENGL_ES_API:
#if defined (HAVE_OPENGLES)
         create_gles_context(hwnd, &is_quit);
#endif
         break;

      case GFX_CTX_NONE:
      default:
         break;
   }
   if (is_quit)
      g_win32_flags |= WIN32_CMN_FLAG_QUIT;
   if (DragAcceptFiles_func)
      DragAcceptFiles_func(hwnd, true);
   g_win32_flags |= WIN32_CMN_FLAG_INITED;
   return 0;
}

#endif

#ifdef HAVE_VULKAN
#include "vulkan_common.h"

static LRESULT wnd_proc_wm_vk_create(HWND hwnd)
{
   RECT rect;
   extern int win32_vk_interval;
   extern gfx_ctx_vulkan_data_t win32_vk;
   unsigned width     = 0;
   unsigned height    = 0;
   HINSTANCE instance = GetModuleHandle(NULL);

   GetClientRect(hwnd, &rect);

   width              = rect.right - rect.left;
   height             = rect.bottom - rect.top;

   if (!vulkan_surface_create(&win32_vk,
            VULKAN_WSI_WIN32,
            &instance, &hwnd,
            VIDEO_SCALE_PACK(width, height), win32_vk_interval))
      g_win32_flags |= WIN32_CMN_FLAG_QUIT;
   g_win32_flags    |= WIN32_CMN_FLAG_INITED;
   if (DragAcceptFiles_func)
      DragAcceptFiles_func(hwnd, true);
   return 0;
}

#endif

#ifdef HAVE_GDI
static LRESULT wnd_proc_wm_gdi_create(HWND hwnd)
{
   extern HDC win32_gdi_hdc;
   win32_gdi_hdc = GetDC(hwnd);
   win32_setup_pixel_format(win32_gdi_hdc, false);
   g_win32_flags |= WIN32_CMN_FLAG_INITED;
   if (DragAcceptFiles_func)
      DragAcceptFiles_func(hwnd, true);
   return 0;
}

/* The WM_PAINT body for a GDI window.  Presents gdi->bmp scaled into the
 * aspect-ratio-aware viewport rect (gdi->vp), filling the area
 * outside the rect with black to produce letterbox / pillarbox
 * bars.  Reads bmp_dims for the source rect (the DDB's actual
 * size); when RGUI is alive bmp holds the menu image at the menu's
 * resolution while frame_dims still tracks the core, so frame_dims
 * is only the fallback. */
static void wnd_proc_gdi_paint(gdi_t *gdi)
{
   int       vp_x   = VIDEO_POS_X(gdi->vp.pos);
   int       vp_y   = VIDEO_POS_Y(gdi->vp.pos);
   unsigned  vp_dims  = gdi->vp.dims  ? gdi->vp.dims  : gdi->screen_dims;
   unsigned  src_dims = gdi->bmp_dims ? gdi->bmp_dims : gdi->frame_dims;
   unsigned  vp_w   = VIDEO_SCALE_W(vp_dims);
   unsigned  vp_h   = VIDEO_SCALE_H(vp_dims);
   unsigned  src_w  = VIDEO_SCALE_W(src_dims);
   unsigned  src_h  = VIDEO_SCALE_H(src_dims);

   /* The last frame was composed at the window's size, bars included */
   if (gdi->menu_textured_active && gdi->bmp_menu)
   {
      HBITMAP old = (HBITMAP)SelectObject(gdi->memDC, gdi->bmp_menu);
      BitBlt(gdi->winDC, 0, 0,
            VIDEO_SCALE_W(gdi->menu_surface_dims),
            VIDEO_SCALE_H(gdi->menu_surface_dims),
            gdi->memDC, 0, 0, SRCCOPY);
      SelectObject(gdi->memDC, old);
      return;
   }

   /* Letterbox / pillarbox bars: paint the four areas outside the
    * viewport rect black before the StretchBlt.  We do this even
    * when the viewport happens to fill the whole window — extra
    * FillRects on zero-area regions are cheap. */
   if (vp_x > 0 || vp_y > 0
         || vp_x + (int)vp_w  < (int)VIDEO_SCALE_W(gdi->screen_dims)
         || vp_y + (int)vp_h  < (int)VIDEO_SCALE_H(gdi->screen_dims))
   {
      RECT rect;
      HBRUSH black = (HBRUSH)GetStockObject(BLACK_BRUSH);
      /* Top */
      if (vp_y > 0)
      {
         rect.left = 0; rect.top = 0;
         rect.right = (LONG)VIDEO_SCALE_W(gdi->screen_dims); rect.bottom = vp_y;
         FillRect(gdi->winDC, &rect, black);
      }
      /* Bottom */
      if (vp_y + (int)vp_h < (int)VIDEO_SCALE_H(gdi->screen_dims))
      {
         rect.left = 0; rect.top = vp_y + (int)vp_h;
         rect.right = (LONG)VIDEO_SCALE_W(gdi->screen_dims);
         rect.bottom = (LONG)VIDEO_SCALE_H(gdi->screen_dims);
         FillRect(gdi->winDC, &rect, black);
      }
      /* Left */
      if (vp_x > 0)
      {
         rect.left = 0; rect.top = vp_y;
         rect.right = vp_x; rect.bottom = vp_y + (int)vp_h;
         FillRect(gdi->winDC, &rect, black);
      }
      /* Right */
      if (vp_x + (int)vp_w < (int)VIDEO_SCALE_W(gdi->screen_dims))
      {
         rect.left = vp_x + (int)vp_w; rect.top = vp_y;
         rect.right = (LONG)VIDEO_SCALE_W(gdi->screen_dims);
         rect.bottom = vp_y + (int)vp_h;
         FillRect(gdi->winDC, &rect, black);
      }
   }

   gdi->bmp_old = (HBITMAP)SelectObject(gdi->memDC, gdi->bmp);
   StretchBlt(gdi->winDC,
         vp_x, vp_y, vp_w, vp_h,
         gdi->memDC,
         0, 0, src_w, src_h,
         SRCCOPY);
   SelectObject(gdi->memDC, gdi->bmp_old);
}

#endif

/* The window procedure: one, for every video driver and every input
 * driver.
 *
 * A video family differs from another in what creating the window
 * sets up - a GL context, a Vulkan surface, a device context - and GDI
 * also paints from here. Everything else is win32_wnd_proc_route(). */
/* A line of text has been opened, or closed. From the frontend's
 * thread; the window's own thread does the work. */
void win32_text_entry(bool active)
{
   if (win32_ime_set(active))
      win32_ime_post(main_window.hwnd);
}

/* Let ShowWindow establish the client size and focus as usual, but
 * keep the empty window out of the compositor until a frame is ready.
 * The timer also lets a paused or stalled renderer show its window. */
#define WIN32_REVEAL_TIMER_ID 0x5243
#define WIN32_DWMWA_CLOAK     13
typedef HRESULT (WINAPI *win32_dwm_set_attr_t)(HWND, DWORD, LPCVOID, DWORD);
static win32_dwm_set_attr_t win32_dwm_set_attr;
static HWND win32_cloaked_hwnd;

static void win32_window_cloak(HWND hwnd)
{
   BOOL cloak = TRUE;
   if (!win32_dwm_set_attr)
   {
      HMODULE dwm = LoadLibraryA("dwmapi.dll");
      if (!dwm)
         return;
      win32_dwm_set_attr = (win32_dwm_set_attr_t)GetProcAddress(
            dwm, "DwmSetWindowAttribute");
      if (!win32_dwm_set_attr)
      {
         FreeLibrary(dwm);
         return;
      }
   }
   if (!SetTimer(hwnd, WIN32_REVEAL_TIMER_ID, 1000, NULL))
      return;
   if (SUCCEEDED(win32_dwm_set_attr(hwnd, WIN32_DWMWA_CLOAK,
               &cloak, sizeof(cloak))))
      win32_cloaked_hwnd = hwnd;
   else
      KillTimer(hwnd, WIN32_REVEAL_TIMER_ID);
}

void win32_window_reveal(void)
{
   HWND hwnd = win32_cloaked_hwnd;
   BOOL cloak = FALSE;
   if (hwnd && SUCCEEDED(win32_dwm_set_attr(hwnd, WIN32_DWMWA_CLOAK,
               &cloak, sizeof(cloak))))
   {
      win32_cloaked_hwnd = NULL;
      KillTimer(hwnd, WIN32_REVEAL_TIMER_ID);
   }
}

LRESULT CALLBACK win32_window_proc(HWND hwnd, UINT message,
      WPARAM wparam, LPARAM lparam)
{
   win32_foreground_message(&win32_foreground, message);
   if (hwnd == win32_cloaked_hwnd)
   {
      if (message == WM_DESTROY)
         win32_cloaked_hwnd = NULL;
      else if (message == WM_TIMER && wparam == WIN32_REVEAL_TIMER_ID)
      {
         win32_window_reveal();
         return 0;
      }
   }

   /* A window left up for a driver that did not take it, being taken
    * down: the main window's state, the input driver and the video
    * driver are the next driver's, and what the desktop sends a
    * window on its way out (its size, position, activation and focus)
    * is none of theirs. */
#if defined(HAVE_MENU) && !defined(_XBOX) && !defined(__WINRT__)
   if (message == WM_DESTROY)
      win32_text_drop_sync(hwnd, false);
#endif
   if (hwnd == win32_retiring_hwnd)
      return DefWindowProc(hwnd, message, wparam, lparam);

#ifdef HAVE_WINDOW_TRANSP
   if (message == WIN32_WM_OPACITY)
   {
      win32_opacity_apply(hwnd);
      return 0;
   }
#endif

#if defined(HAVE_MENU) && !defined(_XBOX) && !defined(__WINRT__)
   if (message == WM_CREATE)
      win32_text_drop_sync(hwnd, true);
#ifdef HAVE_RQR
   else if (message == WM_LBUTTONDOWN && hwnd == win32_text_drop_window &&
         win32_qr_drag(hwnd, wparam, lparam))
      return 0;
#endif
#if defined(HAVE_OVERLAY) && defined(HAVE_GFX_WIDGETS)
   else if (message == WM_LBUTTONDOWN && hwnd == main_window.hwnd)
      menu_media_placement_press(VIDEO_POS_PACK((short)LOWORD(lparam),
            (short)HIWORD(lparam)));
#endif
#endif
   if (message == WIN32_WM_TEXT_ENTRY)
   {
      win32_ime_sync(hwnd);
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
      win32_video_windows_ime_sync();
#endif
      return 0;
   }

   if (message == WM_CREATE)
   {
      win32_ime_sync(hwnd);

      switch (win32_wnd_family)
      {
#if defined(HAVE_OPENGL) || defined(HAVE_OPENGL1) || defined(HAVE_OPENGL_CORE)
         case WIN32_WINDOW_WGL:
            return wnd_proc_wgl_wm_create(hwnd);
#endif
#ifdef HAVE_VULKAN
         case WIN32_WINDOW_VULKAN:
            return wnd_proc_wm_vk_create(hwnd);
#endif
#ifdef HAVE_GDI
         case WIN32_WINDOW_GDI:
            return wnd_proc_wm_gdi_create(hwnd);
#endif
         case WIN32_WINDOW_D3D:
         default:
            break;
      }

      if (DragAcceptFiles_func)
         DragAcceptFiles_func(hwnd, true);

      g_win32_flags |= WIN32_CMN_FLAG_INITED;
      return 0;
   }

   if (message == WM_ENTERIDLE && win32_pump_idle(&win32_messages, hwnd))
      return 0;

   if (message == WM_PAINT && win32_pump_paint(&win32_messages, hwnd))
      return 0;

#ifdef HAVE_GDI
   if (message == WM_PAINT && win32_wnd_family == WIN32_WINDOW_GDI)
   {
      gdi_t *gdi = (gdi_t*)video_driver_get_ptr();
      if (gdi && gdi->memDC)
         wnd_proc_gdi_paint(gdi);
   }
#endif

   return win32_wnd_proc_route(hwnd, message, wparam, lparam);
}

/* Called by a video driver before it creates its window: which family
 * the window is, so that its creation sets up the right thing.
 *
 * The kind of input driver is read from the setting here, once, the
 * way each video driver used to read it to choose among its three
 * procedures. */
void win32_window_proc_setup(enum win32_window_family family)
{
   settings_t *settings = config_get_ptr();

   win32_wnd_family     = family;
   /* a driver that has one says so after this */
   win32_wnd_tag        = NULL;
   win32_wnd_input      = WIN32_INPUT_OTHER;
#ifdef HAVE_DINPUT
   if (string_is_equal(settings->arrays.input_driver, "dinput"))
      win32_wnd_input   = WIN32_INPUT_DINPUT;
#endif
#ifdef HAVE_WINRAWINPUT
   if (string_is_equal(settings->arrays.input_driver, "raw"))
      win32_wnd_input   = WIN32_INPUT_WINRAW;
#endif
   (void)settings;
}

/* The window across a driver restart.
 *
 * A restart of the video driver - content loaded or closed, a setting
 * changed - used to destroy the window and make another: the window
 * vanished and came back, lost its place in front of other windows,
 * and anything tied to it went with it. The driver that comes back is
 * nearly always the one that left, and has no need of a new window.
 *
 * So the context being freed may leave its window up
 * (win32_window_keep()), and win32_window_create() takes it instead of
 * making one: the style, place and size it would have been created
 * with are applied to it, and what creating a window sets up for the
 * video family - for Vulkan, the surface - is done for it.
 *
 * A window belongs to the thread that made it: only that thread can
 * take it back, or destroy it, and it goes when the thread ends. With
 * threaded video that thread is the video thread, which used to end
 * with the driver; it is held for the next one
 * (video_thread_host_hold()). If the driver that comes next runs on
 * another thread, or is of another kind, or does not come, the window
 * is taken down: win32_window_release_kept(), which the frontend
 * calls once the next driver is up.
 *
 * For the Vulkan and the GDI families - the ones whose window sets up
 * nothing a second driver of the same family cannot set up again on
 * the same window. Never when the program is shutting down.
 * RETROARCH_WINDOW_KEEP=0 in the environment turns it off.
 *
 * And for the OpenGL family, with one condition. A window's pixel
 * format is set once and cannot be changed, and the format OpenGL
 * wants depends on whether HDR is on. So a kept OpenGL window is
 * taken only if the format it has is the one that would be chosen for
 * it now (win32_window_pixel_format_fits()); otherwise it goes and a
 * new one is made.
 *
 * An OpenGL or Vulkan window also carries the way it is presented on,
 * native or through DXGI, as its tag (win32_window_tag_presentation()):
 * a window is not taken by a driver presenting the other way.
 *
 * And for a Direct3D driver that has given its window a tag
 * (win32_window_tag()), which says two things: that it frees
 * everything it had on the window before it leaves it, and that it
 * makes a new window if it cannot have the one it took
 * (win32_window_remake()). The tag is also what keeps one Direct3D
 * driver from taking another's window. */
static bool win32_window_family_keeps(void)
{
   if (     win32_wnd_family == WIN32_WINDOW_VULKAN
         || win32_wnd_family == WIN32_WINDOW_GDI
         || win32_wnd_family == WIN32_WINDOW_WGL)
      return true;
   return win32_wnd_family == WIN32_WINDOW_D3D && win32_wnd_tag;
}

static bool win32_window_pixel_format_fits(HWND hwnd);

void win32_window_tag(const char *tag)
{
   win32_wnd_tag = tag;
}

/* An OpenGL or Vulkan window that has carried a DXGI flip-model swap
 * chain does not go back to the driver's own presentation, and one
 * presented natively does not take a swap chain reliably either: the
 * presentation path is part of what the window is. A driver of either
 * family says which one it will use, and a kept window is taken only
 * by a driver using the same one; changing the setting, or an
 * override that changes it for one core, gets a new window. */
void win32_window_tag_presentation(bool dxgi)
{
   static const char tag_dxgi[] = "dxgi";
   win32_wnd_tag = dxgi ? tag_dxgi : NULL;
}

bool win32_window_was_taken(void)
{
   return win32_wnd_taken;
}

static void win32_window_destroy_kept(HWND hwnd)
{
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x501
   if (win32_kept_notification)
      UnregisterDeviceNotification(win32_kept_notification);
   win32_kept_notification = NULL;
#endif
   win32_retiring_hwnd = hwnd;
   DestroyWindow(hwnd);
   win32_retiring_hwnd = NULL;
}

/* 1, the default: the window is left up and taken back. With
 * RETROARCH_WINDOW_KEEP=0 it is destroyed with the driver, as it used
 * to be; with =2 it is left up and then not taken, so that the way
 * out for a window nothing takes can be run (the tests do). */
static int win32_window_keep_mode(void)
{
   const char *env = getenv("RETROARCH_WINDOW_KEEP");
   if (env && (env[0] == '0' || env[0] == '2'))
      return env[0] - '0';
   return 1;
}

/* the hook of video_thread_host_hold(): the video thread is ending
 * with kept windows still on it */
static void win32_window_kept_thread_ends(void)
{
   HWND hwnd = win32_kept_hwnd;
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
   win32_video_windows_release_kept();
#endif
   if (hwnd && win32_kept_tid == GetCurrentThreadId())
   {
      win32_kept_hwnd = NULL;
      win32_window_destroy_kept(hwnd);
   }
}

bool win32_window_keep(void)
{
   HWND hwnd       = main_window.hwnd;

   if (     !hwnd
         || win32_kept_hwnd
         || !win32_window_keep_mode()
         || !win32_window_family_keeps()
         /* the display's mode was changed for it: put back as ever */
         || (g_win32_flags & WIN32_CMN_FLAG_RESTORE_DESKTOP)
         || (runloop_get_flags() & RUNLOOP_FLAG_SHUTDOWN_INITIATED))
      return false;
   /* it lasts only as long as its thread does */
   if (!task_is_on_main_thread())
   {
#ifdef HAVE_THREADS
      if (!video_thread_host_hold(win32_window_kept_thread_ends))
#endif
         return false;
   }

   if (!win32_pump_cancel(&win32_messages))
      return false;
   win32_monitor_last = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
#ifndef _XBOX
   /* The next driver may not take it - another family, another
    * thread - and the window that replaces it then has to be given
    * the foreground it had: with the content chosen on a controller,
    * Windows refuses it otherwise and the keyboard goes elsewhere. */
   win32_foreground_note(hwnd);
#endif
   win32_kept_hwnd    = hwnd;
   win32_kept_tid     = GetCurrentThreadId();
   win32_kept_family  = (int)win32_wnd_family;
   win32_kept_tag     = win32_wnd_tag;
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x501
   win32_kept_notification = notification_handler;
   notification_handler    = NULL;
#endif
   main_window.hwnd   = NULL;
   video_driver_window_set(0);
   RARCH_LOG("[Win32] The window is left up for the next video driver.\n");
   return true;
}

void win32_window_release_kept(void)
{
   HWND hwnd = win32_kept_hwnd;

#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
   /* Screens' windows kept on this thread that nobody took */
   win32_video_windows_release_kept();
#endif
   if (!hwnd)
   {
#ifdef HAVE_THREADS
      /* screens' windows alone may hold it: they go as it ends */
      if (video_thread_host_is_held())
         video_thread_host_stop();
#endif
      return;
   }
   if (!IsWindow(hwnd))
      win32_kept_hwnd = NULL;
   else if (win32_kept_tid == GetCurrentThreadId())
   {
      win32_kept_hwnd = NULL;
      win32_window_destroy_kept(hwnd);
   }
#ifdef HAVE_THREADS
   else if (video_thread_host_is_held())
      /* its thread takes it down as it ends */
      video_thread_host_stop();
#endif
   else
      return; /* its own thread's to let go of */

   RARCH_LOG("[Win32] The window left up was not taken: destroyed.\n");
   if (!main_window.hwnd)
      UnregisterClass("RetroArch", GetModuleHandle(NULL));
}

/* The kept window, if this thread can have it and the family is the
 * one it was kept by. One this thread cannot use but can destroy
 * goes here. */
static HWND win32_window_take_kept(void)
{
   HWND hwnd = win32_kept_hwnd;

   if (!hwnd)
      return NULL;
   if (!IsWindow(hwnd))
   {
      win32_kept_hwnd = NULL;
      return NULL;
   }
   if (win32_kept_tid != GetCurrentThreadId())
      return NULL;
   win32_kept_hwnd = NULL;
   if (     (int)win32_wnd_family != win32_kept_family
         || win32_wnd_tag != win32_kept_tag
         || win32_window_keep_mode() != 1
         || (   win32_wnd_family == WIN32_WINDOW_WGL
             && !win32_window_pixel_format_fits(hwnd)))
   {
      win32_window_destroy_kept(hwnd);
      RARCH_LOG("[Win32] The window left up is not one this driver takes: destroyed.\n");
      return NULL;
   }
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x501
   notification_handler    = win32_kept_notification;
   win32_kept_notification = NULL;
#endif
   return hwnd;
}

/* The menu bar while the window has none.
 *
 * The menu bar belongs to the windowed state. It was destroyed
 * whenever the window went fullscreen, or was taken back from the
 * last driver, and a new one built - made from its template and
 * every item put into the user's language - each time the window was
 * windowed again: once for every return from fullscreen and every
 * driver restart. It is the same menu each time.
 *
 * It is now taken off the window and kept, and put back when the
 * window is windowed again. A new one is built only when there is
 * none kept, and the kept one is dropped when the language changes
 * (win32_menu_kept_drop(), from win32_menubar_rebuild()). A menu that
 * is on no window belongs to no window: it outlives the window it
 * was taken from and goes onto the next. */
static HMENU win32_menu_kept;

void win32_menu_kept_drop(void)
{
   if (win32_menu_kept)
      DestroyMenu(win32_menu_kept);
   win32_menu_kept = NULL;
}

/* The window's menu bar, if it has one, taken off it and kept. */
static void win32_menu_put_away(HWND hwnd)
{
   HMENU menu = GetMenu(hwnd);
   if (!menu)
      return;
   SetMenu(hwnd, NULL);
   if (win32_menu_kept && win32_menu_kept != menu)
      DestroyMenu(win32_menu_kept);
   win32_menu_kept = menu;
}

/* A menu bar for a windowed window: the kept one, or a new one. */
static HMENU win32_menu_take(void)
{
   HMENU menu      = win32_menu_kept;
   win32_menu_kept = NULL;
   if (!menu)
   {
      menu         = win32_resources_create_menu();
      win32_localize_menu(menu);
      RARCH_DBG("[Win32] Menu bar built.\n");
   }
   return menu;
}

bool win32_window_set_opacity(HWND hwnd, unsigned opacity,
      bool fullscreen, bool vrr_workaround)
{
#ifdef HAVE_WINDOW_TRANSP
   return win32_opacity_request(hwnd, opacity, fullscreen, vrr_workaround);
#else
   (void)hwnd;
   (void)opacity;
   (void)fullscreen;
   (void)vrr_workaround;
   return false;
#endif
}

static bool win32_window_create(void *data, unsigned style,
      RECT *mon_rect, unsigned width,
      unsigned height, bool fullscreen)
{
   win32_common_state_t *g_win32 = (win32_common_state_t*)&win32_st;
   settings_t       *settings    = config_get_ptr();
#ifdef HAVE_TASKBAR
   DEV_BROADCAST_DEVICEINTERFACE notification_filter;
#endif
   bool    window_save_positions = settings->bools.video_window_save_positions;
   unsigned    user_width        = width;
   unsigned    user_height       = height;
   bool        reused            = false;

   if (window_save_positions && !fullscreen)
   {
      user_width                 = VIDEO_SCALE_W(g_win32->pos_dims);
      user_height                = VIDEO_SCALE_H(g_win32->pos_dims);
   }

   win32_wnd_taken               = false;
   if ((main_window.hwnd = win32_window_take_kept()))
   {
      HWND  hwnd      = main_window.hwnd;
      HMENU menu      = GetMenu(hwnd);
      bool was_popup  = (GetWindowLongPtr(hwnd, GWL_STYLE) & WS_POPUP) != 0;
      UINT swp        = SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED;
      int  x          = mon_rect->left;
      int  y          = mon_rect->top;

      reused          = true;
      win32_wnd_taken = true;

      /* A window minimised has no client area, and the driver makes
       * its surface for the one it finds below (a Vulkan swapchain is
       * refused at 0x0): it is put back up first, as a new window
       * would be shown, and before it is restyled - a style without
       * WS_MINIMIZE on a window still minimised leaves the two out of
       * step. */
      if (IsIconic(hwnd))
         ShowWindow(hwnd, SW_RESTORE);

      /* win32_set_window() gives a windowed window its menu again:
       * the same one, which is kept in the meantime */
      if (menu)
         win32_menu_put_away(hwnd);
      /* The style, place and size it would have been created with. A
       * windowed window stays where it is - unless it was fullscreen,
       * and is put where a new one would have been as far as that can
       * be said: at its saved position, or over the monitor's corner. */
      if (!fullscreen)
      {
         if (!was_popup)
            swp      |= SWP_NOMOVE;
         else if (g_win32->pos_set)
         {
            x         = VIDEO_POS_X(g_win32->pos);
            y         = VIDEO_POS_Y(g_win32->pos);
         }
      }
      SetWindowLongPtr(hwnd, GWL_STYLE,
            (LONG_PTR)style
            | (IsWindowVisible(hwnd) ? WS_VISIBLE : 0));
      SetWindowPos(hwnd, NULL, x, y, user_width, user_height, swp);

      /* what creating it sets up for the video family */
      g_win32_flags &= ~WIN32_CMN_FLAG_INITED;
      win32_window_proc(hwnd, WM_CREATE, 0, 0);
      RARCH_LOG("[Win32] Took the window left up by the last video driver.\n");
   }
   else
   {
#ifdef LEGACY_WIN32
      char title_buf[128];
      char *title_local = utf8_to_local_string_buf_or_alloc(msg_hash_to_str(MSG_PROGRAM),
            title_buf, sizeof(title_buf));
      main_window.hwnd = CreateWindowEx(0,
            "RetroArch", title_local,
#else
      wchar_t title_buf[128];
      wchar_t *title_local = utf8_to_utf16_string_buf_or_alloc(msg_hash_to_str(MSG_PROGRAM),
            title_buf, ARRAY_SIZE(title_buf));
      main_window.hwnd = CreateWindowExW(0,
            L"RetroArch", title_local,
#endif
            style,
            fullscreen ? mon_rect->left
               : (g_win32->pos_set ? VIDEO_POS_X(g_win32->pos)
                                   : CW_USEDEFAULT),
            fullscreen ? mon_rect->top
               : (g_win32->pos_set ? VIDEO_POS_Y(g_win32->pos)
                                   : CW_USEDEFAULT),
            user_width,
            user_height,
            NULL, NULL, NULL, data);
      if (title_local != title_buf)
         free(title_local);
   }
   if (!main_window.hwnd)
      return false;
#ifdef HAVE_D3DKMT
   win32_d3dkmt_follow(main_window.hwnd, false);
#endif

   window_accelerators = win32_resources_get_accelerator();

#ifdef HAVE_TASKBAR
   g_win32->taskbar_message            =
      RegisterWindowMessage("TaskbarButtonCreated");

   notification_filter.dbcc_size       = sizeof(DEV_BROADCAST_DEVICEINTERFACE);
   notification_filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
   notification_filter.dbcc_classguid  = GUID_DEVINTERFACE_HID;
   notification_filter.dbcc_reserved   = 0;
   notification_filter.dbcc_name[0]    = 0;
   /* a window taken back is still registered */
   if (!reused)
      notification_handler             = RegisterDeviceNotification(
         main_window.hwnd, &notification_filter, DEVICE_NOTIFY_WINDOW_HANDLE);

   if (!notification_handler)
      RARCH_ERR("[Win32] Error registering for notifications.\n");
#endif

   video_driver_display_type_set(RARCH_DISPLAY_WIN32);
   video_driver_display_set(0);
   video_driver_display_userdata_set((uintptr_t)&main_window);
   video_driver_window_set((uintptr_t)main_window.hwnd);

   if (!fullscreen && !reused)
      win32_window_cloak(main_window.hwnd);

#ifdef HAVE_WINDOW_TRANSP
   win32_window_set_opacity(main_window.hwnd, settings->uints.video_window_opacity,
         fullscreen, settings->bools.video_windowed_vrr_workaround);
#endif
   return true;
}

#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
#define WIN32_VIDEO_WINDOW_CLASS "RetroArch Screen"
#define WIN32_VIDEO_WINDOW_CLASS_W L"RetroArch Screen"
/* The property an open one has */
#define WIN32_VIDEO_WINDOW_OPEN  "RetroArch Screen open"
#define WIN32_VIDEO_WINDOW_STYLE (WS_OVERLAPPEDWINDOW | WS_CLIPSIBLINGS \
      | WS_CLIPCHILDREN)
#define WIN32_VIDEO_WINDOW_FULLSCREEN_STYLE (WS_POPUP | WS_CLIPSIBLINGS \
      | WS_CLIPCHILDREN)

/* Secondary screens' windows, by screen */
static win32_video_window_t *win32_video_windows[RETRO_VIDEO_VIEWS_MAX];
/* By screen, its HWND and the generation it was made with, for the
 * input drivers on the frontend's thread; the generation first */
static retro_atomic_size_t win32_video_window_hwnds[RETRO_VIDEO_VIEWS_MAX];
static retro_atomic_int_t  win32_video_window_gens[RETRO_VIDEO_VIEWS_MAX];
static unsigned win32_video_window_count;
static void win32_video_window_let_go(win32_video_window_t *state);

static video_window_common_t *win32_video_window_at(unsigned screen)
{
   return win32_video_windows[screen]
      ? &win32_video_windows[screen]->common : NULL;
}

static win32_video_window_t *win32_video_window_of(HWND hwnd)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (win32_video_windows[i] && win32_video_windows[i]->hwnd == hwnd)
         return win32_video_windows[i];
   return NULL;
}

unsigned win32_video_window_under(POINT screen, unsigned *generation,
      POINT *client)
{
   unsigned i;
   HWND hwnd;
   *generation = 0;

   /* The setting can be on with just the main window. Avoid a desktop
    * hit test then. The count belongs to the video thread, so use the
    * handles it publishes to input. */
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (retro_atomic_load_acquire_size(&win32_video_window_hwnds[i]))
         break;
   if (i == RETRO_VIDEO_VIEWS_MAX)
      return 0;

   hwnd = WindowFromPoint(screen);
   if (!hwnd)
      return 0;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (retro_atomic_load_acquire_size(&win32_video_window_hwnds[i])
            == (size_t)(uintptr_t)hwnd)
      {
         *generation = (unsigned)retro_atomic_load_acquire_int(
               &win32_video_window_gens[i]);
         *client     = screen;
         ScreenToClient(hwnd, client);
         return i;
      }
   return 0;
}

bool win32_video_window_point(unsigned window, unsigned generation,
      POINT screen, POINT *client)
{
   HWND hwnd;
   if (     !window || window >= RETRO_VIDEO_VIEWS_MAX
         || (unsigned)retro_atomic_load_acquire_int(
               &win32_video_window_gens[window]) != generation
         || !(hwnd = (HWND)(uintptr_t)retro_atomic_load_acquire_size(
               &win32_video_window_hwnds[window])))
      return false;
   *client = screen;
   return ScreenToClient(hwnd, client) != 0;
}

/* Asks Windows alone, so it changes with the foreground in one step */
bool win32_video_window_open(HWND hwnd)
{
   DWORD pid = 0;
   return    hwnd
          && GetWindowThreadProcessId(hwnd, &pid)
          && pid == GetCurrentProcessId()
          && GetPropA(hwnd, WIN32_VIDEO_WINDOW_OPEN);
}

/* Windows moves windows as the displays change: not the user's. Each
 * is placed again at the next poll, as its settings have it on the
 * displays as they are now: a fullscreen one covers its rotated or
 * resized monitor, a windowed one comes back onto a work area. A
 * maximised one Windows keeps filling its monitor itself. */
static void win32_video_windows_unsettled(void)
{
   unsigned i;
   retro_time_t now = cpu_features_get_time_usec();
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      win32_video_window_t *state = win32_video_windows[i];
      if (!state || state->common.closed)
         continue;
      video_window_unsettled(&state->common, now);
      if (!state->destroyed && !IsZoomed(state->hwnd))
         state->apply = true;
   }
}

/* The main window's rule for the IME, on the same thread */
static void win32_video_windows_ime_sync(void)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (win32_video_windows[i] && win32_video_windows[i]->hwnd)
         win32_ime_sync(win32_video_windows[i]->hwnd);
}

/* Presentable while shown, not minimised and not of zero size. Shown
 * by its own style: IsWindowVisible() is false for every window of a
 * desktop that is never shown, as a service's. */
static void win32_video_window_presentable(win32_video_window_t *state)
{
   RECT client;
   video_window_native_t *window = state->common.native;
   bool presentable              =
         (GetWindowLongPtr(state->hwnd, GWL_STYLE) & WS_VISIBLE)
      && !IsIconic(state->hwnd)
      && GetClientRect(state->hwnd, &client)
      && client.right  > client.left
      && client.bottom > client.top;
   if (presentable == window->presentable)
      return;
   window->presentable = presentable;
   if (presentable)
   {
      state->common.pending &= ~VIDEO_WINDOW_EVENT_BIT(SUSPEND);
      state->common.pending |=  VIDEO_WINDOW_EVENT_BIT(RESUME);
   }
   else
   {
      state->common.pending &= ~VIDEO_WINDOW_EVENT_BIT(RESUME);
      state->common.pending |=  VIDEO_WINDOW_EVENT_BIT(SUSPEND);
   }
}

/* Gone mid-drag: the drag's modal loop goes with it. Not exit()'s
 * audio restart, which on a driver being torn down mutes the session. */
static void win32_video_window_end_sizemove(win32_video_window_t *state)
{
   if (!state->sizemove)
      return;
   state->sizemove = 0;
   win32_sizemove_abort(state->hwnd);
}

static LRESULT CALLBACK win32_video_window_proc(HWND hwnd, UINT message,
      WPARAM wparam, LPARAM lparam)
{
   LRESULT ret;
   video_window_native_t *window;
   win32_video_window_t *state = win32_video_window_of(hwnd);

   win32_foreground_message(&win32_foreground, message);

   /* A touch's end, handed on whatever the window's state: a lift can
    * come once its user has closed it, and a lost touch as it goes,
    * after destroy() has taken it out */
   if (     message == WM_POINTERUP
         || message == WM_POINTERCAPTURECHANGED)
      return win32_wnd_proc_route(hwnd, message, wparam, lparam);

   if (!state)
      return DefWindowProc(hwnd, message, wparam, lparam);
   window = state->common.native;

   switch (message)
   {
      /* Its modal loops run on the main window's thread too. The
       * frame this can yield to may free 'state'. */
      case WM_ENTERSIZEMOVE:
      case WM_ENTERMENULOOP:
         state->sizemove++;
         win32_sizemove_enter(hwnd);
         return DefWindowProc(hwnd, message, wparam, lparam);
      case WM_EXITSIZEMOVE:
      case WM_EXITMENULOOP:
         if (state->sizemove)
            state->sizemove--;
         win32_sizemove_exit(hwnd);
         break;
      case WM_ENTERIDLE:
         if (win32_message_idle(hwnd))
            return 0;
         break;
      case WM_PAINT:
         if (win32_message_paint(hwnd))
            return 0;
         break;
      /* Unlike the main window's, this close does not quit, and the
       * window stays until its owner destroys it */
      case WM_CLOSE:
         video_window_mark_closed_by_user(&state->common);
         RemovePropA(hwnd, WIN32_VIDEO_WINDOW_OPEN);
         return 0;
      /* By something else: destroy() takes the window out first */
      case WM_DESTROY:
         win32_video_window_end_sizemove(state);
         video_window_mark_closed(&state->common);
         RemovePropA(hwnd, WIN32_VIDEO_WINDOW_OPEN);
         state->destroyed = true;
         state->hwnd      = NULL;
         break;
      default:
         break;
   }

   if (state->common.closed)
      return DefWindowProc(hwnd, message, wparam, lparam);

   switch (message)
   {
      /* Keys, touches, the pen and the wheel go where the main
       * window's go: the input driver places them by the window under
       * them */
      case WM_KEYDOWN:
      case WM_KEYUP:
      case WM_SYSKEYDOWN:
      case WM_SYSKEYUP:
      case WM_CHAR:
      case WM_IME_COMPOSITION:
      case WM_IME_ENDCOMPOSITION:
      case WM_POINTERDOWN:
      case WM_POINTERUPDATE:
      case WM_MOUSEWHEEL:
      case WM_MOUSEHWHEEL:
         return win32_wnd_proc_route(hwnd, message, wparam, lparam);
      case WM_WINDOWPOSCHANGED:
         /* the WM_SIZE and WM_MOVE it makes first */
         ret = DefWindowProc(hwnd, message, wparam, lparam);
         if ((state = win32_video_window_of(hwnd)) && !state->common.closed)
         {
            /* Judged once both are in. Nothing is the user's while it
             * is hidden or minimised. */
            retro_time_t now = cpu_features_get_time_usec();
            if (!state->common.native->presentable)
               video_window_unsettled(&state->common, now);
            video_window_moved(&state->common, state->common.pos, true,
                  state->common.native->dims,
                     !IsZoomed(hwnd) && !IsIconic(hwnd)
                  && !state->common.request.settings.fullscreen, now);
            win32_video_window_presentable(state);
         }
         return ret;
      case WM_SIZE:
         if (     wparam != SIZE_MINIMIZED
               && LOWORD(lparam) && HIWORD(lparam))
         {
            unsigned dims = VIDEO_SCALE_PACK(LOWORD(lparam), HIWORD(lparam));
            if (dims != window->dims)
            {
               window->dims           = dims;
               state->common.pending |= VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
            }
         }
         break;
      case WM_MOVE:
         /* a minimised window's position is a placeholder */
         if (!IsIconic(hwnd))
         {
            unsigned pos = VIDEO_POS_PACK((short)LOWORD(lparam),
                  (short)HIWORD(lparam));
            if (pos != state->common.pos)
            {
               state->common.pos      = pos;
               state->common.pending |= VIDEO_WINDOW_EVENT_BIT(GEOMETRY);
            }
         }
         break;
      case WM_SETFOCUS:
         window->focused        = true;
         state->common.pending |= VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN);
         break;
      case WM_KILLFOCUS:
         window->focused        = false;
         state->common.pending &= ~VIDEO_WINDOW_EVENT_BIT(FOCUS_GAIN);
         state->common.pending |=  VIDEO_WINDOW_EVENT_BIT(FOCUS_LOSS);
#ifdef HAVE_CLIP_WINDOW
         /* Out of RetroArch's windows: the main window's loss to this
          * one kept the clip */
         if (     (HWND)wparam != main_window.hwnd
               && (input_driver_get_flags() & INP_FLAG_GRAB_MOUSE_STATE))
         {
            win32_video_window_t *to = wparam
                  ? win32_video_window_of((HWND)wparam) : NULL;
            if (!to || to->common.closed)
               win32_clip_window(false);
         }
#endif
         break;
      default:
         break;
   }
   return DefWindowProc(hwnd, message, wparam, lparam);
}

static bool win32_video_window_class(HINSTANCE instance)
{
   WNDCLASSEX wndclass;
   memset(&wndclass, 0, sizeof(wndclass));
   wndclass.cbSize        = sizeof(wndclass);
   if (GetClassInfoEx(instance, WIN32_VIDEO_WINDOW_CLASS, &wndclass))
      return true;
   memset(&wndclass, 0, sizeof(wndclass));
   wndclass.cbSize        = sizeof(wndclass);
   /* a DC of its own keeps a context's pixel format */
   wndclass.style         = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
   wndclass.lpfnWndProc   = win32_video_window_proc;
   wndclass.hInstance     = instance;
   wndclass.hCursor       = LoadCursor(NULL, IDC_ARROW);
   wndclass.hIcon         = LoadIcon(instance, MAKEINTRESOURCE(IDI_ICON));
   wndclass.hIconSm       = (HICON)LoadImage(instance,
         MAKEINTRESOURCE(IDI_ICON), IMAGE_ICON, 16, 16, 0);
   wndclass.lpszClassName = WIN32_VIDEO_WINDOW_CLASS;
   return RegisterClassEx(&wndclass) != 0;
}

typedef struct
{
   HMONITOR all[MAX_MONITORS];
   unsigned count;
} win32_video_monitors_t;

static BOOL CALLBACK win32_video_window_monitor(HMONITOR hm,
      HDC hdc, LPRECT rect, LPARAM data)
{
   win32_video_monitors_t *list = (win32_video_monitors_t*)data;
   if (list->count >= MAX_MONITORS)
      return FALSE;
   list->all[list->count++] = hm;
   return TRUE;
}

/* GetPointerDevices() (Windows 8): POINTER_DEVICE_INFO, as the SDK has
 * it, where older ones have none */
typedef struct
{
   DWORD    displayOrientation;
   HANDLE   device;
   DWORD    pointerDeviceType;
   HMONITOR monitor;
   ULONG    startingCursorId;
   USHORT   maxActiveContacts;
   WCHAR    productString[520];
} win32_pointer_device_info_t;
typedef BOOL (WINAPI *win32_get_pointer_devices_t)(UINT32*,
      win32_pointer_device_info_t*);
/* POINTER_DEVICE_TYPE_INTEGRATED_PEN and _TOUCH: on a monitor */
#define WIN32_POINTER_DEVICE_INTEGRATED_PEN 1
#define WIN32_POINTER_DEVICE_TOUCH          3
#define WIN32_POINTER_DEVICES_MAX           16

/* Each of @count monitors in @all that a touch screen or a pen
 * digitizer is on marked touch in @list; none before Windows 8 */
static void win32_video_monitors_touch(video_window_display_t *list,
      const HMONITOR *all, unsigned count)
{
   static win32_get_pointer_devices_t get_devices;
   static bool tried;
   win32_pointer_device_info_t *devices;
   UINT32 n = 0;
   UINT32 d;
   unsigned i;
   if (!tried)
   {
      HMODULE user32 = GetModuleHandle("user32.dll");
      tried          = true;
      if (user32)
         get_devices = (win32_get_pointer_devices_t)GetProcAddress(user32,
               "GetPointerDevices");
   }
   if (!get_devices || !get_devices(&n, NULL) || !n)
      return;
   if (n > WIN32_POINTER_DEVICES_MAX)
      n = WIN32_POINTER_DEVICES_MAX;
   /* Not on the stack: over a kilobyte each */
   if (!(devices = (win32_pointer_device_info_t*)
            calloc(n, sizeof(*devices))))
      return;
   if (get_devices(&n, devices))
      for (d = 0; d < n; d++)
      {
         if (     devices[d].pointerDeviceType != WIN32_POINTER_DEVICE_TOUCH
               && devices[d].pointerDeviceType
                  != WIN32_POINTER_DEVICE_INTEGRATED_PEN)
            continue;
         for (i = 0; i < count; i++)
            if (all[i] == devices[d].monitor)
               list[i].touch = true;
      }
   free(devices);
}

/* The monitors for the screens' Display setting, in the order the
 * windows' monitor setting counts them (win32_video_window_place()).
 * Enumerated only when dirty; else only the main window's is found
 * again. Published only when changed, or another list is up. */
static void win32_video_monitors_publish(void)
{
   unsigned i, was_count;
   const video_window_display_t *was =
      video_driver_published_window_displays(&was_count);
   video_window_display_t *list      = video_driver_lend_window_displays();
   unsigned count                    = win32_video_monitor_count;
   HMONITOR own                      = main_window.hwnd
      ? MonitorFromWindow(main_window.hwnd, MONITOR_DEFAULTTONEAREST)
      : NULL;

   if (!win32_video_monitors_published || was_count != count)
      win32_video_monitors_dirty  = true;
   win32_video_monitors_own_dirty = false;

   if (!win32_video_monitors_dirty)
   {
      /* The same list: copied into a new slot only for a new owner */
      for (i = 0; i < count; i++)
         if (was[i].own != (win32_video_monitor_handles[i] == own))
            break;
      if (i == count)
         return;
      memcpy(list, was, count * sizeof(*list));
      for (i = 0; i < count; i++)
         list[i].own = win32_video_monitor_handles[i] == own;
   }
   else
   {
      win32_video_monitors_t monitors;
      win32_video_monitors_dirty = false;
      monitors.count             = 0;
      EnumDisplayMonitors(NULL, NULL, win32_video_window_monitor,
            (LPARAM)&monitors);
      count = monitors.count < VIDEO_WINDOW_DISPLAYS_MAX
         ? monitors.count : VIDEO_WINDOW_DISPLAYS_MAX;
      for (i = 0; i < count; i++)
      {
         MONITORINFOEX info;
         video_window_display_t *display = &list[i];
         unsigned w                      = 0;
         unsigned h                      = 0;
         memset(display, 0, sizeof(*display));
         memset(&info, 0, sizeof(info));
         info.cbSize                     = sizeof(info);
         win32_video_monitor_handles[i]  = monitors.all[i];
         display->ordinal                = i + 1;
         display->own                    = monitors.all[i] == own;
         display->valid                  = true;
         display->on                     = true;
         display->physical               = true;
         display->monitor                = true;
         if (GetMonitorInfo(monitors.all[i], (LPMONITORINFO)&info))
         {
            w = info.rcMonitor.right  - info.rcMonitor.left;
            h = info.rcMonitor.bottom - info.rcMonitor.top;
            strlcpy(display->name, info.szDevice, sizeof(display->name));
            display->pos = VIDEO_POS_PACK(info.rcMonitor.left,
                  info.rcMonitor.top);
         }
         if (VIDEO_SCALE_FITS(w, h))
            display->dims = VIDEO_SCALE_PACK(w, h);
      }
      win32_video_monitors_touch(list, monitors.all, count);
      win32_display_config_connectors(list, count);
      if (     win32_video_monitors_published
            && count == was_count
            && (!count || !memcmp(list, was, count * sizeof(*list))))
         return;
   }
   win32_video_monitor_count      = count;
   win32_video_monitors_published = true;
   video_driver_publish_lent_window_displays(count, false);
}

/* The window rect for 'settings' on the monitors there are now: on
 * 'monitor' if given, else the preferred one (counted as for the main
 * window), else with an automatic monitor the one the saved bounds are
 * mostly on, else the main window's, else the primary. Saved bounds
 * partly off its work area are moved onto it; bounds not on it at all,
 * automatic ones and ones with no position set are centred on it.
 * Fullscreen covers it. */
static void win32_video_window_place(
      const video_window_settings_t *settings, HMONITOR monitor, RECT *out)
{
   RECT frame;
   MONITORINFO info;
   video_window_rect_t rect, work;
   unsigned cw    = VIDEO_SCALE_W(settings->dims);
   unsigned ch    = VIDEO_SCALE_H(settings->dims);
   bool automatic = !settings->dims || !settings->pos_set;

   if (!settings->dims)
   {
      RECT client;
      cw = 640;
      ch = 480;
      if (     main_window.hwnd && GetClientRect(main_window.hwnd, &client)
            && client.right > 0 && client.bottom > 0)
      {
         cw = client.right;
         ch = client.bottom;
      }
   }
   /* saved bounds are the client area's */
   frame.left   = VIDEO_POS_X(settings->pos);
   frame.top    = VIDEO_POS_Y(settings->pos);
   frame.right  = frame.left + (int)cw;
   frame.bottom = frame.top  + (int)ch;
   AdjustWindowRectEx(&frame, WIN32_VIDEO_WINDOW_STYLE, FALSE, 0);

   if (!monitor && settings->monitor)
   {
      win32_video_monitors_t monitors;
      monitors.count = 0;
      EnumDisplayMonitors(NULL, NULL, win32_video_window_monitor,
            (LPARAM)&monitors);
      if (settings->monitor <= monitors.count)
         monitor = monitors.all[settings->monitor - 1];
   }
   if (!monitor && !settings->monitor && !automatic)
      monitor = MonitorFromRect(&frame, MONITOR_DEFAULTTONULL);
   if (!monitor && main_window.hwnd)
      monitor = MonitorFromWindow(main_window.hwnd, MONITOR_DEFAULTTONULL);
   memset(&info, 0, sizeof(info));
   info.cbSize = sizeof(info);
   if (!monitor || !GetMonitorInfo(monitor, &info))
   {
      POINT origin;
      origin.x = 0;
      origin.y = 0;
      GetMonitorInfo(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY),
            &info);
   }

   if (settings->fullscreen)
   {
      *out = info.rcMonitor;
      return;
   }
   rect.x = frame.left;
   rect.y = frame.top;
   rect.w = frame.right  - frame.left;
   rect.h = frame.bottom - frame.top;
   work.x = info.rcWork.left;
   work.y = info.rcWork.top;
   work.w = info.rcWork.right  - info.rcWork.left;
   work.h = info.rcWork.bottom - info.rcWork.top;
   video_window_place_rect(&rect, &work, automatic);
   out->left   = rect.x;
   out->top    = rect.y;
   out->right  = rect.x + rect.w;
   out->bottom = rect.y + rect.h;
}

/* Puts the window where its request has it */
static void win32_video_window_apply(win32_video_window_t *state)
{
   RECT frame, rect;
   UINT flags                         = SWP_NOZORDER | SWP_NOACTIVATE;
   HMONITOR monitor                   = NULL;
   const video_window_settings_t *now = &state->common.request.settings;
   video_window_settings_t place      = *now;

   state->apply = false;
   /* placed from its restored size, not its maximised one */
   if (IsZoomed(state->hwnd))
      ShowWindow(state->hwnd, SW_SHOWNOACTIVATE);
   /* fullscreen on no monitor in particular is on the one it is on */
   if (now->fullscreen && !now->monitor)
      monitor = MonitorFromWindow(state->hwnd, MONITOR_DEFAULTTONEAREST);
   /* a window again with no position of its own: where it was, at its
    * own size if it has one, moved onto its monitor */
   if (     !now->fullscreen && state->fullscreen
         && (!now->dims || !now->pos_set) && state->windowed_set)
   {
      RECT edge;
      SetRectEmpty(&edge);
      AdjustWindowRectEx(&edge, WIN32_VIDEO_WINDOW_STYLE, FALSE, 0);
      /* placed by its client area */
      place.pos     = VIDEO_POS_PACK(state->windowed.left - edge.left,
            state->windowed.top - edge.top);
      place.pos_set = true;
      if (!now->dims)
         place.dims = VIDEO_SCALE_PACK(
               (state->windowed.right  - state->windowed.left)
                  - (edge.right  - edge.left),
               (state->windowed.bottom - state->windowed.top)
                  - (edge.bottom - edge.top));
   }
   win32_video_window_place(&place, monitor, &rect);
   if (now->fullscreen != state->fullscreen)
   {
      if (now->fullscreen)
         state->windowed_set = GetWindowRect(state->hwnd,
               &state->windowed) != 0;
      SetWindowLongPtr(state->hwnd, GWL_STYLE, (now->fullscreen
               ? WIN32_VIDEO_WINDOW_FULLSCREEN_STYLE
               : WIN32_VIDEO_WINDOW_STYLE)
            | (GetWindowLongPtr(state->hwnd, GWL_STYLE) & WS_VISIBLE));
      state->fullscreen = now->fullscreen;
      flags            |= SWP_FRAMECHANGED;
   }
   /* placed by its client area, as GEOMETRY reports it */
   SetRectEmpty(&frame);
   AdjustWindowRectEx(&frame, now->fullscreen
         ? WIN32_VIDEO_WINDOW_FULLSCREEN_STYLE
         : WIN32_VIDEO_WINDOW_STYLE, FALSE, 0);
   video_window_placed(&state->common,
         VIDEO_POS_PACK(rect.left - frame.left, rect.top - frame.top),
         VIDEO_SCALE_PACK(
            (rect.right  - rect.left) - (frame.right  - frame.left),
            (rect.bottom - rect.top)  - (frame.bottom - frame.top)),
         cpu_features_get_time_usec());
   SetWindowPos(state->hwnd, NULL, rect.left, rect.top,
         rect.right - rect.left, rect.bottom - rect.top, flags);
}

bool win32_video_window_create(void *owner,
      const video_window_request_t *request, video_window_native_t *window)
{
   char title[64];
#ifdef LEGACY_WIN32
   char title_buf[sizeof(title)], *title_local;
#else
   wchar_t title_buf[sizeof(title)], *title_local;
#endif
   RECT rect, client;
   POINT origin;
   win32_video_window_t *state;
   HINSTANCE instance = GetModuleHandle(NULL);

   if (     request && request->screen < RETRO_VIDEO_VIEWS_MAX
         && win32_video_windows[request->screen]
         && !win32_video_windows[request->screen]->common.owner)
      win32_video_window_let_go(win32_video_windows[request->screen]);
   if (     !owner || !request || !window || window->state
         || !main_window.hwnd
         /* the only pump that sees its messages is this thread's */
         || GetWindowThreadProcessId(main_window.hwnd, NULL)
            != GetCurrentThreadId()
         || !request->generation
         || !request->screen
         || request->screen >= RETRO_VIDEO_VIEWS_MAX
         || request->settings.mode != VIDEO_WINDOW_SEPARATE
         || win32_video_windows[request->screen]
         || (request->settings.dims
            && (  !VIDEO_SCALE_W(request->settings.dims)
               || !VIDEO_SCALE_H(request->settings.dims))))
      return false;
   if (     !win32_video_window_class(instance)
         || !(state = (win32_video_window_t*)calloc(1, sizeof(*state))))
   {
      if (!win32_video_window_count)
         UnregisterClass(WIN32_VIDEO_WINDOW_CLASS, instance);
      return false;
   }

   state->common.owner   = owner;
   state->common.native  = window;
   state->common.request = *request;
   state->thread         = GetCurrentThreadId();
   state->fullscreen     = request->settings.fullscreen;
   memset(window, 0, sizeof(*window));
   window->state         = state;
   window->display       = instance;
   window->kind          = VIDEO_WINDOW_NATIVE_WIN32;
   window->generation    = request->generation;
   window->configured    = true;

   win32_video_window_place(&request->settings, NULL, &rect);
   video_window_title(request, title, sizeof(title));
#ifdef LEGACY_WIN32
   title_local = utf8_to_local_string_buf_or_alloc(title, title_buf, sizeof(title_buf));
   state->hwnd = CreateWindowEx(0, WIN32_VIDEO_WINDOW_CLASS, title_local,
#else
   title_local = utf8_to_utf16_string_buf_or_alloc(title, title_buf, ARRAY_SIZE(title_buf));
   state->hwnd = CreateWindowExW(0, WIN32_VIDEO_WINDOW_CLASS_W, title_local,
#endif
         state->fullscreen
         ? WIN32_VIDEO_WINDOW_FULLSCREEN_STYLE
         : WIN32_VIDEO_WINDOW_STYLE,
         rect.left, rect.top,
         rect.right - rect.left, rect.bottom - rect.top,
         NULL, NULL, instance, NULL);
   if (title_local != title_buf)
      free(title_local);
   if (!state->hwnd)
   {
      free(state);
      memset(window, 0, sizeof(*window));
      if (!win32_video_window_count)
         UnregisterClass(WIN32_VIDEO_WINDOW_CLASS, instance);
      return false;
   }
   win32_ime_sync(state->hwnd);
   SetPropA(state->hwnd, WIN32_VIDEO_WINDOW_OPEN, (HANDLE)1);

   /* as it came up; its messages keep these from here on */
   memset(&client, 0, sizeof(client));
   GetClientRect(state->hwnd, &client);
   origin.x          = 0;
   origin.y          = 0;
   ClientToScreen(state->hwnd, &origin);
   window->surface   = state->hwnd;
   window->dims      = VIDEO_SCALE_PACK(client.right, client.bottom);
   state->common.pos = VIDEO_POS_PACK(origin.x, origin.y);
   video_window_placed(&state->common, state->common.pos, window->dims,
         cpu_features_get_time_usec());
   win32_video_windows[request->screen] = state;
   retro_atomic_store_release_int(&win32_video_window_gens[request->screen],
         (int)request->generation);
   retro_atomic_store_release_size(&win32_video_window_hwnds[request->screen],
         (size_t)(uintptr_t)state->hwnd);
   win32_video_window_count++;
   return true;
}

void win32_video_window_show(video_window_native_t *window)
{
   win32_video_window_t *state = window
      ? (win32_video_window_t*)window->state : NULL;
   if (!state)
      return;
   /* the main window keeps the focus */
   ShowWindow(state->hwnd, SW_SHOWNOACTIVATE);
   win32_video_window_presentable(state);
}

void win32_video_window_update(void *owner, video_window_native_t *window,
      const video_window_request_t *request)
{
   const video_window_settings_t *now;
   const video_window_settings_t *was;
   win32_video_window_t *state = window
      ? (win32_video_window_t*)window->state : NULL;

   if (     !state || state->common.owner != owner || !request
         || state->common.closed
         || request->screen     != state->common.request.screen
         || request->generation != state->common.request.generation)
      return;
   now = &request->settings;
   was = &state->common.request.settings;
   if (     (now->dims && (!VIDEO_SCALE_W(now->dims) || !VIDEO_SCALE_H(now->dims)))
         || (     now->pos        == was->pos
               && now->dims       == was->dims
               && now->pos_set    == was->pos_set
               && now->monitor    == was->monitor
               && now->fullscreen == was->fullscreen))
      return;
   state->common.request    = *request;
   /* A drag not yet out does not overwrite this */
   state->common.save_dims  = 0;
   state->common.save_moved = false;
   /* a minimised window takes it once restored, in poll() */
   if (IsIconic(state->hwnd))
      state->apply = true;
   else
      win32_video_window_apply(state);
}

unsigned win32_video_window_poll(void *owner, video_window_event_t *events,
      unsigned capacity)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
   {
      win32_video_window_t *state = win32_video_windows[i];
      if (     state && state->apply && state->common.owner == owner
            && !state->common.closed && !IsIconic(state->hwnd))
         win32_video_window_apply(state);
   }
   return video_windows_drain(owner, win32_video_window_at, events,
         capacity);
}

void win32_video_window_destroy(void *owner, video_window_native_t *window)
{
   win32_video_window_t *state = window
      ? (win32_video_window_t*)window->state : NULL;

   if (!state || state->common.owner != owner)
      return;
   /* out of the table first: nothing destroying it sends is reported */
   win32_video_windows[state->common.request.screen] = NULL;
   retro_atomic_store_release_size(
         &win32_video_window_hwnds[state->common.request.screen], 0);
   win32_video_window_count--;
   /* as win32_pump_cancel() does: its loop ends when it next runs */
   if (state->sizemove && !state->destroyed)
      SendMessage(state->hwnd, WM_CANCELMODE, 0, 0);
   win32_video_window_end_sizemove(state);
   if (!state->destroyed)
   {
      RemovePropA(state->hwnd, WIN32_VIDEO_WINDOW_OPEN);
      DestroyWindow(state->hwnd);
   }
   free(state);
   memset(window, 0, sizeof(*window));
   if (!win32_video_window_count)
      UnregisterClass(WIN32_VIDEO_WINDOW_CLASS, GetModuleHandle(NULL));
}

/* A kept window nobody took, destroyed as its own teardown does: only
 * by its own thread */
static void win32_video_window_let_go(win32_video_window_t *state)
{
   video_window_native_t window;
   if (state->thread != GetCurrentThreadId())
      return;
   window               = state->common.kept;
   state->common.native = &window;
   win32_video_window_destroy(NULL, &window);
}

void win32_video_windows_release_kept(void)
{
   unsigned i;
   for (i = 1; i < RETRO_VIDEO_VIEWS_MAX; i++)
      if (win32_video_windows[i] && !win32_video_windows[i]->common.owner)
         win32_video_window_let_go(win32_video_windows[i]);
}

void win32_video_window_keep(void *owner, video_window_native_t *window)
{
   win32_video_window_t *state = window
      ? (win32_video_window_t*)window->state : NULL;
   if (!state || state->common.owner != owner)
      return;
   if (runloop_get_flags() & RUNLOOP_FLAG_SHUTDOWN_INITIATED)
   {
      win32_video_window_destroy(owner, window);
      return;
   }
   /* it lasts only as long as its thread does */
   if (!task_is_on_main_thread())
   {
#ifdef HAVE_THREADS
      if (!video_thread_host_hold(win32_window_kept_thread_ends))
#endif
      {
         win32_video_window_destroy(owner, window);
         return;
      }
   }
   video_window_hold(&state->common, window);
}

bool win32_video_window_take(void *owner, unsigned screen,
      video_window_native_t *window, unsigned *display, int format)
{
   HDC hdc;
   int has = 0;
   win32_video_window_t *state = screen < RETRO_VIDEO_VIEWS_MAX
      ? win32_video_windows[screen] : NULL;
   if (     !owner || !state || state->common.owner || !window
         || window->state
         || state->thread != GetCurrentThreadId())
      return false;
   if (!state->destroyed && (hdc = GetDC(state->hwnd)))
   {
      has = GetPixelFormat(hdc);
      ReleaseDC(state->hwnd, hdc);
   }
   /* One the user closed meanwhile is taken, for its close to land; one
    * with another pixel format is not, as a window's is set once */
   if (state->destroyed || has != format)
   {
      win32_video_window_let_go(state);
      return false;
   }
   video_window_adopt(&state->common, owner, window);
   *display = state->common.request.display;
   /* RetroArch is in front, so the window the user left it on can be */
   if (     state->common.kept_focus && window->presentable
         && !state->common.closed)
      SetForegroundWindow(state->hwnd);
   return true;
}

void win32_video_windows_free(void *owner,
      void (*destroy)(void *owner, video_window_native_t *window))
{
   video_windows_sweep(owner, win32_video_window_at, destroy);
}

static bool win32_video_window_create_shown(void *owner,
      const video_window_request_t *request, video_window_native_t *window)
{
   if (!win32_video_window_create(owner, request, window))
      return false;
   win32_video_window_show(window);
   return true;
}

const gfx_ctx_window_driver_t win32_video_window_driver = {
   win32_video_window_create_shown,
   win32_video_window_update,
   win32_video_window_poll,
   NULL, /* bind_gl */
   NULL, /* present_gl */
   win32_video_window_destroy
};
#endif
#endif

void win32_monitor_init(void)
{
#if !defined(_XBOX)
   win32_common_state_t
      *g_win32            = (win32_common_state_t*)&win32_st;
   g_win32->monitor_count = 0;
   EnumDisplayMonitors(NULL, NULL,
         win32_monitor_enum_proc, 0);
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
   /* Nothing kept from the last driver: another driver's list may be up */
   if (!win32_kept_hwnd)
      win32_video_monitors_published = false;
   win32_video_monitors_dirty     = true;
#endif
#endif
   g_win32_flags         &= ~WIN32_CMN_FLAG_QUIT;
}

#if !defined(_XBOX)
void win32_show_cursor(void *data, bool state)
{
   if (state)
      while (ShowCursor(TRUE) < 0);
   else
      while (ShowCursor(FALSE) >= 0);
}

void win32_check_window(void *data,
      bool *quit, bool *resize,
      unsigned *dims)
{
   bool video_is_threaded = video_driver_is_threaded();
   if (video_is_threaded)
      ui_companion_win32.application->process_events();
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
   if (win32_video_monitors_dirty || win32_video_monitors_own_dirty)
      win32_video_monitors_publish();
#endif
   *quit                  = (g_win32_flags & WIN32_CMN_FLAG_QUIT) ? true : false;

   if (g_win32_flags & WIN32_CMN_FLAG_RESIZED)
   {
      *resize             = true;
      *dims               = VIDEO_SCALE_PACK(g_win32_resize_width, g_win32_resize_height);
      g_win32_flags      &= ~WIN32_CMN_FLAG_RESIZED;
      /* Save the current position and size if set so. */
      win32_save_position();
   }
}
#endif

#ifdef HAVE_CLIP_WINDOW
void win32_clip_window(bool state)
{
   if (state && main_window.hwnd)
   {
      WINDOWINFO info;
      RECT clip_rect;
      info.cbSize      = sizeof(WINDOWINFO);

      if (GetWindowInfo(main_window.hwnd, &info))
         clip_rect = info.rcClient;
      else
      {
         clip_rect.left   = 0;
         clip_rect.top    = 0;
         clip_rect.right  = 0;
         clip_rect.bottom = 0;
      }

      ClipCursor(&clip_rect);
   }
   else
      ClipCursor(NULL);
}
#endif


typedef HRESULT (WINAPI *win32_dwm_timing_fn)(HWND, win32_dwm_timing_info_t*);

retro_time_t win32_dwm_last_vblank_time(void)
{
#ifdef _XBOX
   return 0;
#else
   win32_dwm_timing_info_t info;
   static win32_dwm_timing_fn get_timing;
   static bool                resolved;
   static LARGE_INTEGER       freq;

   /* dwmapi does not exist before Vista and the tree still builds for
    * older targets, so the entry point is resolved once at runtime, as
    * the D3DKMT ones above are. */
   if (!resolved)
   {
      HMODULE dwm = LoadLibrary("dwmapi.dll");
      resolved    = true;
      if (dwm)
         get_timing = (win32_dwm_timing_fn)GetProcAddress(dwm,
               "DwmGetCompositionTimingInfo");
   }
   if (!get_timing)
      return 0;

   info.cbSize = sizeof(info);
   if (FAILED(get_timing(NULL, &info)))
      return 0;
   if (!info.qpcVBlank)
      return 0;
   if (!freq.QuadPart && !QueryPerformanceFrequency(&freq))
      return 0;
   return (retro_time_t)((info.qpcVBlank / freq.QuadPart * 1000000)
        + (info.qpcVBlank % freq.QuadPart * 1000000 / freq.QuadPart));
#endif
}

#ifdef _XBOX
HWND win32_foreground_window(void) { return main_window.hwnd; }
BOOL IsIconic(HWND hwnd) { return FALSE; }
bool win32_has_focus(void *data) { return true; }
HWND win32_get_window(void) { return NULL; }
#else
HWND win32_foreground_window(void)
{
   return win32_foreground_get(&win32_foreground);
}

bool win32_has_focus(void *data)
{
   settings_t *settings           = config_get_ptr();

   /* Apply/enforce windowed mode size. */
   if (      settings
         && !settings->bools.video_fullscreen)
   {
      /* A window fitted to the display keeps the fitted size; only
       * its position is remembered */
      bool window_save_positions =  settings->bools.video_window_save_positions
                                && !settings->bools.video_window_fit_display;
      unsigned extra_w           = 0;
      unsigned extra_h           = 0;
      unsigned win_w             = 0;
      unsigned win_h             = 0;

      /* Follow windowed mode size options in realtime when remembering position. */
      if (window_save_positions)
      {
         win_w = VIDEO_SCALE_W(settings->uints.window_position_dims);
         win_h = VIDEO_SCALE_H(settings->uints.window_position_dims);
      }
      /* Ensure window size is big enough for core geometry. */
      else
         win32_get_av_info_geometry(&win_w, &win_h);

      if (settings->bools.video_window_show_decorations)
      {
         int border_thickness     = GetSystemMetrics(SM_CXSIZEFRAME);
         int title_bar_height     = GetSystemMetrics(SM_CYCAPTION);

         extra_w                 += border_thickness * 2;
         extra_h                 += border_thickness * 2 + title_bar_height;
      }

      if (settings->bools.ui_menubar_enable)
         extra_h                 += GetSystemMetrics(SM_CYMENU);

      if (     (  window_save_positions
               && (  win_w != g_win32_resize_width
                  || win_h != g_win32_resize_height))
            || (  !window_save_positions
               && (  win_w > g_win32_resize_width
                  || win_h > g_win32_resize_height)
               && win_w - g_win32_resize_width  < MIN_WIDTH  / 1.5f
               && win_h - g_win32_resize_height < MIN_HEIGHT / 1.5f)
         )
         SetWindowPos(main_window.hwnd, NULL, 0, 0,
               win_w + extra_w,
               win_h + extra_h,
               SWP_NOMOVE);
   }

   if (g_win32_flags & WIN32_CMN_FLAG_INITED)
   {
      HWND fg = win32_foreground_window();
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
      win32_video_window_t *state = fg ? win32_video_window_of(fg) : NULL;
      if (state && !state->common.closed)
         return true;
#endif
      if (fg == main_window.hwnd)
         return true;
   }

   return false;
}

HWND win32_get_window(void) { return main_window.hwnd; }

bool win32_suspend_screensaver(void *data, bool enable)
{
   /* REASON_CONTEXT, spelled out for SDKs that predate it. */
   typedef struct
   {
      ULONG Version;
      DWORD Flags;
      union
      {
         struct
         {
            HMODULE LocalizedReasonModule;
            ULONG LocalizedReasonId;
            ULONG ReasonStringCount;
            LPWSTR *ReasonStrings;
         } Detailed;
         LPWSTR SimpleReasonString;
      } Reason;
   } win32_reason_context_t;
   typedef HANDLE (WINAPI *PowerCreateRequest_t)(win32_reason_context_t*);
   typedef BOOL   (WINAPI *PowerRequest_t)(HANDLE, int);
   typedef DWORD  (WINAPI *SetThreadExecutionState_t)(DWORD);
   /* One request for the process. Windows counts every
    * PowerSetRequest, so it is set only when it is not already. Calls
    * never overlap: they come from the thread that owns the video
    * driver. */
   static HANDLE request               = NULL;
   static PowerRequest_t set_request   = NULL;
   static PowerRequest_t clear_request = NULL;
   static bool request_set             = false;
   static bool request_probed          = false;
   SetThreadExecutionState_t set_state;
   HMODULE kernel32                    = GetModuleHandleA("kernel32.dll");

   if (!kernel32)
      return false;

   /* Windows 7 and later */
   if (!request_probed)
   {
      PowerCreateRequest_t create = (PowerCreateRequest_t)
         GetProcAddress(kernel32, "PowerCreateRequest");
      set_request    = (PowerRequest_t)
         GetProcAddress(kernel32, "PowerSetRequest");
      clear_request  = (PowerRequest_t)
         GetProcAddress(kernel32, "PowerClearRequest");
      request_probed = true;

      if (create && set_request && clear_request)
      {
         win32_reason_context_t ctx;
         ctx.Version                   = 0; /* POWER_REQUEST_CONTEXT_VERSION */
         ctx.Flags                     = 0x1; /* ..._SIMPLE_STRING */
         ctx.Reason.SimpleReasonString = (LPWSTR)L"RetroArch running";
         request                       = create(&ctx);
         if (request == INVALID_HANDLE_VALUE)
            request = NULL;
      }
   }

   /* PowerRequestDisplayRequired */
   if (request)
   {
      if (enable == request_set)
         return true;
      if (!(enable
               ? set_request(request, 0)
               : clear_request(request, 0)))
         return false;
      request_set = enable;
      return true;
   }

   /* 98 / 2000 / XP / Vista: continuous state for the calling thread,
    * ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED. */
   if ((set_state = (SetThreadExecutionState_t)
            GetProcAddress(kernel32, "SetThreadExecutionState")))
      return set_state(enable ? 0x80000003 : 0x80000000) != 0;

   /* 95 / NT 4 have no way to hold the screensaver off. */
   return true;
}

static bool win32_monitor_set_fullscreen(
      unsigned width, unsigned height,
      unsigned refresh, bool interlaced, char *dev_name)
{
   DEVMODE devmode;
   memset(&devmode, 0, sizeof(devmode));
   devmode.dmSize             = sizeof(DEVMODE);
   devmode.dmPelsWidth        = width;
   devmode.dmPelsHeight       = height;
   devmode.dmDisplayFrequency = refresh;
   devmode.dmFields           = DM_PELSWIDTH
                              | DM_PELSHEIGHT
                              | DM_DISPLAYFREQUENCY;
#if !(_MSC_VER && (_MSC_VER < 1600))
   devmode.dmDisplayFlags     = interlaced ? DM_INTERLACED : 0;
   if (interlaced)
      devmode.dmFields       |= DM_DISPLAYFLAGS;
#endif
   return win32_change_display_settings(dev_name, &devmode,
         CDS_FULLSCREEN) == DISP_CHANGE_SUCCESSFUL;
}

bool win32_set_style(MONITORINFOEX *current_mon, HMONITOR *hm_to_use,
   unsigned *width, unsigned *height, bool fullscreen, bool windowed_full,
   RECT *rect, RECT *mon_rect, DWORD *style)
{
   settings_t *settings             = config_get_ptr();
   bool mode_set                    = true;

   if (fullscreen)
   {
      /* Windows only reports the refresh rates for modelines as
       * an integer, so video_refresh_rate needs to be rounded. Also, account
       * for black frame insertion using video_refresh_rate set to a portion
       * of the display refresh rate, as well as higher vsync swap intervals. */
      float refresh_rate     = settings->floats.video_refresh_rate;
      unsigned bfi           = settings->uints.video_black_frame_insertion;
      unsigned swap_interval = settings->uints.video_swap_interval;
      unsigned
         shader_subframes    = settings->uints.video_shader_subframes;

      /* if refresh_rate is <=60hz, adjust for modifiers, if it is higher
         assume modifiers already factored into setting. Multiplying by
         modifiers will still leave result at original value when they
         are not set. Swap interval 0 is automatic, but at automatic
         we should default to checking for normal SI 1 for rate change*/
      if (swap_interval == 0)
        ++swap_interval;
      if ((int)refresh_rate <= 60)
         refresh_rate     = refresh_rate * (bfi + 1) * swap_interval * shader_subframes;

      if (windowed_full)
      {
         *style                = WS_EX_TOPMOST | WS_POPUP;
         g_win32_resize_width  = *width  = mon_rect->right  - mon_rect->left;
         g_win32_resize_height = *height = mon_rect->bottom - mon_rect->top;
      }
      else
      {
         *style          = WS_POPUP | WS_VISIBLE;

         mode_set = win32_monitor_set_fullscreen(*width, *height,
               (int)refresh_rate, false, current_mon->szDevice);
         if (mode_set)
         {
            RARCH_LOG("[Video] Fullscreen set to %ux%u @ %uHz on device %s.\n",
                  *width, *height, (int)refresh_rate, current_mon->szDevice);
         }

         /* Display settings might have changed, get new coordinates. */
         GetMonitorInfo(*hm_to_use, (LPMONITORINFO)current_mon);
         *mon_rect = current_mon->rcMonitor;
      }
   }
   else
   {
      win32_common_state_t *g_win32    = (win32_common_state_t*)&win32_st;
      bool position_set_from_config    = false;
      bool window_save_positions       = settings->bools.video_window_save_positions;
      bool window_show_decor           = settings->bools.video_window_show_decorations;

      *style          = WS_OVERLAPPEDWINDOW | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
      rect->right     = *width;
      rect->bottom    = *height;

      if (!window_show_decor)
      {
         *style &= ~WS_OVERLAPPEDWINDOW;
         *style |= WS_POPUP;
      }

      AdjustWindowRect(rect, *style, FALSE);

      if (window_save_positions)
      {
         /* Set position from config */
         int border_thickness             = window_show_decor ? GetSystemMetrics(SM_CXSIZEFRAME) : 0;
         int title_bar_height             = window_show_decor ? GetSystemMetrics(SM_CYCAPTION) : 0;
         unsigned window_position_width   = VIDEO_SCALE_W(settings->uints.window_position_dims);
         unsigned window_position_height  = VIDEO_SCALE_H(settings->uints.window_position_dims);

         g_win32->pos                     = settings->uints.window_position_pos;
         g_win32->pos_set                 = true;
         /* A window fitted to the display keeps the fitted size */
         if (settings->bools.video_window_fit_display)
            g_win32->pos_dims             = VIDEO_SCALE_PACK(
                  rect->right  - rect->left,
                  rect->bottom - rect->top);
         else
            g_win32->pos_dims             = VIDEO_SCALE_PACK(
                  window_position_width  + border_thickness * 2,
                  window_position_height + border_thickness * 2
                     + title_bar_height);

         if (     VIDEO_SCALE_W(g_win32->pos_dims) != 0
               && VIDEO_SCALE_H(g_win32->pos_dims) != 0)
            position_set_from_config = true;
      }

      if (position_set_from_config)
      {
         g_win32_resize_width  = *width   = VIDEO_SCALE_W(g_win32->pos_dims);
         g_win32_resize_height = *height  = VIDEO_SCALE_H(g_win32->pos_dims);
      }
      else
      {
         g_win32_resize_width  = *width   = rect->right  - rect->left;
         g_win32_resize_height = *height  = rect->bottom - rect->top;
      }
   }
   return mode_set;
}

void win32_set_window(unsigned *width, unsigned *height,
      bool fullscreen, bool windowed_full, void *rect_data)
{
   RECT *rect            = (RECT*)rect_data;

   if (!fullscreen || windowed_full)
   {
      settings_t *settings      = config_get_ptr();
      const ui_window_t *window = ui_companion_driver_get_window_ptr();
#ifdef HAVE_MENU
      bool ui_menubar_enable    = settings->bools.ui_menubar_enable;

      if (!fullscreen && ui_menubar_enable)
      {
         HMENU menuItem;
         RECT rc_temp;
         rc_temp.left   = 0;
         rc_temp.top    = 0;
         /* The menu may wrap. Measure it at the same outer width
          * SetWindowPos will use so every row fits above the game. */
         rc_temp.right  = (LONG)*width;
         rc_temp.bottom = 0x7FFF;

         /* (a window that has one keeps it) */
         if (!(menuItem = GetMenu(main_window.hwnd)))
         {
            menuItem = win32_menu_take();
            SetMenu(main_window.hwnd, menuItem);
         }

         SendMessage(main_window.hwnd, WM_NCCALCSIZE, FALSE, (LPARAM)&rc_temp);
         g_win32_resize_height = *height += rc_temp.top + rect->top;
         SetWindowPos(main_window.hwnd, NULL, 0, 0, *width, *height, SWP_NOMOVE);
      }
#endif

      ShowWindow(main_window.hwnd, SW_RESTORE);
      UpdateWindow(main_window.hwnd);
      SetForegroundWindow(main_window.hwnd);

      if (window)
         window->set_focused(&main_window);
   }

   /* the window this one replaces had the foreground */
   win32_foreground_take_back(main_window.hwnd);

   win32_show_cursor(NULL, !fullscreen);
}

/* What the video driver is told is the size the window has now.
 *
 * Setting a window up leaves g_win32_resize_width/height holding sizes
 * worked out on the way - a window's outer size, then one with the
 * menu bar added - and counts on a WM_SIZE that follows to put the
 * client's size there. That message only comes if the size changes,
 * or when a window is first shown. For a window that is already on
 * screen and ends up the size it had, or the size Windows holds it to,
 * none comes and the worked-out size stays: the driver draws for a
 * window of another size than the one on screen, and the picture sits
 * in a part of it. So for a window that was already there - restyled
 * by the fullscreen toggle, or taken back from the last driver - the
 * client's size is put there by hand. */
static void win32_window_tell_client_size(HWND hwnd)
{
   RECT client;
   if (     hwnd
         && GetClientRect(hwnd, &client)
         && client.right  > client.left
         && client.bottom > client.top)
   {
      g_win32_resize_width  = client.right  - client.left;
      g_win32_resize_height = client.bottom - client.top;
      g_win32_flags        |= WIN32_CMN_FLAG_RESIZED;
   }
}

/* The size the window's client area really is, packed as the drivers
 * keep sizes; @dims if there is no window to ask.
 *
 * It is not always the size that was asked for: Windows does not let
 * a window grow past the screen, and a menu bar takes its share. A
 * swap chain made the size asked for is then stretched over the
 * window until the first resize notice has been acted on, a frame or
 * two later - and with a window kept across a restart those frames
 * are on screen. A driver that makes its swap chain this size has
 * nothing to put right. */
unsigned win32_window_client_dims(unsigned dims)
{
   RECT client;
   HWND hwnd = main_window.hwnd;
   if (     hwnd
         && GetClientRect(hwnd, &client)
         && client.right  > client.left
         && client.bottom > client.top)
      return VIDEO_SCALE_PACK(
            (unsigned)(client.right  - client.left),
            (unsigned)(client.bottom - client.top));
   return dims;
}

bool win32_set_video_mode(void *data,
      unsigned dims,
      bool fullscreen)
{
   unsigned width  = VIDEO_SCALE_W(dims);
   unsigned height = VIDEO_SCALE_H(dims);
   DWORD style;
   MSG msg;
   RECT mon_rect;
   RECT rect;
   MONITORINFOEX current_mon;
   int res               = 0;
   unsigned mon_id       = 0;
   HMONITOR hm_to_use    = NULL;
   settings_t *settings  = config_get_ptr();
   bool windowed_full    = settings->bools.video_windowed_fullscreen;

   rect.left             = 0;
   rect.top              = 0;
   rect.right            = 0;
   rect.bottom           = 0;

   win32_monitor_info(&current_mon, &hm_to_use, &mon_id);

   mon_rect                    = current_mon.rcMonitor;
   g_win32_resize_width        = width;
   g_win32_resize_height       = height;
   g_win32_refresh_rate        = settings->floats.video_refresh_rate;

   win32_set_style(&current_mon, &hm_to_use, &width, &height,
         fullscreen, windowed_full, &rect, &mon_rect, &style);

   if (!win32_window_create(data, style,
            &mon_rect, width, height, fullscreen))
      return false;

   win32_set_window(&width, &height,
         fullscreen, windowed_full, &rect);

   /* A window taken back from the last driver was on screen all
    * along: no WM_SIZE need have come of any of the above. */
   if (win32_wnd_taken)
      win32_window_tell_client_size(main_window.hwnd);

   /* Wait until context is created (or failed to do so ...).
    * Please don't remove the (res = ) as GetMessage can return -1. */
   while (  !(g_win32_flags & WIN32_CMN_FLAG_INITED)
         && !(g_win32_flags & WIN32_CMN_FLAG_QUIT)
         && (res = GetMessage(&msg, main_window.hwnd, 0, 0)) != 0)
   {
      if (res == -1)
      {
         RARCH_ERR("[Win32] GetMessage error code %d.\n", GetLastError());
         break;
      }

      TranslateMessage(&msg);
      DispatchMessage(&msg);
   }

   if (g_win32_flags & WIN32_CMN_FLAG_QUIT)
      return false;

   /* Seed the published mask so the lock states are not reported as
    * clear until the first key event reaches the window procedure. */
   win32_update_keyboard_mods();

#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__)
   /* Before the first frame lays the screens out */
   if (win32_video_monitors_dirty || win32_video_monitors_own_dirty)
      win32_video_monitors_publish();
#endif

   return true;
}

/* For a driver that took the window the last one left up and finds it
 * cannot have it - DXGI will not make a swap chain on it: the window
 * goes and one is made as if none had been kept. The window procedure
 * and its class are as the driver set them up. */
bool win32_window_remake(void *data, unsigned dims, bool fullscreen)
{
   HWND hwnd = main_window.hwnd;

   if (hwnd)
   {
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x501
      if (notification_handler)
         UnregisterDeviceNotification(notification_handler);
      notification_handler = NULL;
#endif
      main_window.hwnd     = NULL;
      video_driver_window_set(0);
      win32_retiring_hwnd  = hwnd;
      DestroyWindow(hwnd);
      win32_retiring_hwnd  = NULL;
   }
   win32_wnd_taken         = false;
   g_win32_flags          &= ~WIN32_CMN_FLAG_INITED;
   RARCH_WARN("[Win32] The window taken from the last video driver could"
         " not be used: making a new one.\n");
   return win32_set_video_mode(data, dims, fullscreen);
}

bool win32_fullscreen_in_place(void)
{
   static int in_place = -1;
   if (in_place < 0)
   {
      const char *env = getenv("RETROARCH_FULLSCREEN_IN_PLACE");
      in_place        = (env && env[0] == '0') ? 0 : 1;
   }
   return in_place != 0;
}

/* Restyle on the window thread. Exclusive callers handle GPU ownership. */
static bool win32_window_change_fullscreen(unsigned dims, bool fullscreen,
      bool allow_exclusive)
{
   DWORD style;
   RECT mon_rect;
   RECT rect;
   MONITORINFOEX current_mon;
   int x, y;
   unsigned width       = VIDEO_SCALE_W(dims);
   unsigned height      = VIDEO_SCALE_H(dims);
   unsigned mon_id      = 0;
   HMONITOR hm_to_use   = NULL;
   HWND hwnd            = main_window.hwnd;
   settings_t *settings = config_get_ptr();
   win32_common_state_t *g_win32 = (win32_common_state_t*)&win32_st;
   bool windowed_full   = settings->bools.video_windowed_fullscreen;
   /* where the window stood before it last went fullscreen */
   static RECT windowed_rect;
   static HWND windowed_rect_of;

   if (!hwnd || (!windowed_full && !allow_exclusive))
      return false;

   if (!fullscreen && (g_win32_flags & WIN32_CMN_FLAG_RESTORE_DESKTOP))
   {
      win32_monitor_get_info();
      g_win32_flags &= ~WIN32_CMN_FLAG_RESTORE_DESKTOP;
   }

   /* fullscreen on the monitor the window is on, as a restart has it */
   win32_monitor_last = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
   win32_monitor_info(&current_mon, &hm_to_use, &mon_id);
   mon_rect           = current_mon.rcMonitor;

   rect.left          = 0;
   rect.top           = 0;
   rect.right         = 0;
   rect.bottom        = 0;

   if (fullscreen && !(GetWindowLongPtr(hwnd, GWL_STYLE) & WS_POPUP))
   {
      GetWindowRect(hwnd, &windowed_rect);
      windowed_rect_of = hwnd;
   }

   /* A fullscreen size of 0x0 means the monitor's own: the display
    * mode asked for and the window put over it are the monitor's
    * current size, as a driver starting up resolves it. */
   if (fullscreen && (!width || !height))
   {
      width  = mon_rect.right  - mon_rect.left;
      height = mon_rect.bottom - mon_rect.top;
   }

   if (!win32_set_style(&current_mon, &hm_to_use, &width, &height,
            fullscreen, windowed_full, &rect, &mon_rect, &style))
      return false;
   if (fullscreen && !windowed_full)
   {
      win32_monitor_last = hm_to_use;
      g_win32_flags |= WIN32_CMN_FLAG_RESTORE_DESKTOP;
   }

   if (fullscreen)
   {
      /* the menu bar belongs to the windowed state: kept until then */
      win32_menu_put_away(hwnd);
      x = mon_rect.left;
      y = mon_rect.top;
   }
   else if (g_win32->pos_set)
   {
      x = VIDEO_POS_X(g_win32->pos);
      y = VIDEO_POS_Y(g_win32->pos);
   }
   else if (windowed_rect_of == hwnd)
   {
      x = windowed_rect.left;
      y = windowed_rect.top;
   }
   else
   {
      /* never windowed yet: the middle of its monitor */
      x = mon_rect.left + ((mon_rect.right  - mon_rect.left) - (int)width)  / 2;
      y = mon_rect.top  + ((mon_rect.bottom - mon_rect.top)  - (int)height) / 2;
      if (x < mon_rect.left)
         x = mon_rect.left;
      if (y < mon_rect.top)
         y = mon_rect.top;
   }

#ifdef HAVE_WINDOW_TRANSP
   win32_window_set_opacity(hwnd, settings->uints.video_window_opacity,
         fullscreen, settings->bools.video_windowed_vrr_workaround);
#endif
   SetWindowLongPtr(hwnd, GWL_STYLE, style | WS_VISIBLE);
   SetWindowPos(hwnd, HWND_TOP, x, y, width, height,
         SWP_FRAMECHANGED | SWP_NOOWNERZORDER);

   win32_set_window(&width, &height, fullscreen, windowed_full, &rect);

   /* what the video driver is told is the size the window has now */
   win32_window_tell_client_size(hwnd);

   return true;
}
bool win32_window_set_fullscreen(unsigned dims, bool fullscreen)
{
   return win32_window_change_fullscreen(dims, fullscreen, false);
}

bool win32_window_set_fullscreen_exclusive(unsigned dims, bool fullscreen)
{
   return win32_window_change_fullscreen(dims, fullscreen, true);
}

#endif

bool win32_get_client_rect(RECT* rect)
{
   return GetClientRect(main_window.hwnd, rect);
}

void win32_window_reset(void)
{
   g_win32_flags &= ~(WIN32_CMN_FLAG_QUIT
                    | WIN32_CMN_FLAG_RESTORE_DESKTOP);
}

void win32_destroy_window(void)
{
#ifndef _XBOX
   UnregisterClass("RetroArch",
         GetModuleHandle(NULL));
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x500 /* 2K */
   UnregisterDeviceNotification(notification_handler);
#endif
#endif
   main_window.hwnd = NULL;
#if defined(HAVE_VIDEO_WINDOWS) && !defined(__WINRT__) && !defined(_XBOX)
   /* Its monitors go with it, from its own thread. A kept window's
    * stay up for the next driver. */
   win32_video_monitor_count = 0;
   video_driver_publish_window_displays(NULL, 0);
#endif
   /* video_st->window is a copy of this handle taken by
    * win32_window_create(). Nothing else clears it - video_driver.c
    * only resets it at the top of the next
    * video_driver_init_internal() - so without this the two disagree
    * from here until the next video driver init, and
    * video_driver_window_get() hands out a destroyed HWND in between. */
   video_driver_window_set(0);
}

/* --- HDR (scRGB) pixel format support -------------------------------
 *
 * Selecting an FP16 backbuffer needs wglChoosePixelFormatARB, which can
 * only be resolved with a live GL context, while SetPixelFormat is
 * once-per-window: the classic WGL bootstrap problem.  It is solved the
 * classic way, with a throwaway hidden window + legacy context used only
 * to resolve the ARB entry points, torn down before the real window's
 * format is set.
 *
 * Backwards compatibility is the primary constraint here: the legacy
 * ChoosePixelFormat path below is byte-for-byte untouched and remains
 * the default.  The float path only runs when (1) the caller is a GL
 * context, (2) the user enabled HDR, (3) the display is actually in HDR
 * mode (probed through the dynamically-loaded DXGI helper, so no new
 * link-time imports and no behavior on systems without it), and (4) the
 * ARB float-pixel-format extensions resolve and produce a format.  Any
 * failure at any step leaves the window untouched and falls through to
 * the legacy path. */

static bool win32_scrgb_backbuffer = false;

bool win32_backbuffer_is_scrgb(void)
{
   return win32_scrgb_backbuffer;
}

#if !defined(_XBOX) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGL1))

#ifndef WGL_DRAW_TO_WINDOW_ARB
#define WGL_DRAW_TO_WINDOW_ARB    0x2001
#endif
#ifndef WGL_ACCELERATION_ARB
#define WGL_ACCELERATION_ARB      0x2003
#endif
#ifndef WGL_SUPPORT_OPENGL_ARB
#define WGL_SUPPORT_OPENGL_ARB    0x2010
#endif
#ifndef WGL_DOUBLE_BUFFER_ARB
#define WGL_DOUBLE_BUFFER_ARB     0x2011
#endif
#ifndef WGL_PIXEL_TYPE_ARB
#define WGL_PIXEL_TYPE_ARB        0x2013
#endif
#ifndef WGL_RED_BITS_ARB
#define WGL_RED_BITS_ARB          0x2015
#endif
#ifndef WGL_GREEN_BITS_ARB
#define WGL_GREEN_BITS_ARB        0x2017
#endif
#ifndef WGL_BLUE_BITS_ARB
#define WGL_BLUE_BITS_ARB         0x2019
#endif
#ifndef WGL_ALPHA_BITS_ARB
#define WGL_ALPHA_BITS_ARB        0x201B
#endif
#ifndef WGL_DEPTH_BITS_ARB
#define WGL_DEPTH_BITS_ARB        0x2022
#endif
#ifndef WGL_STENCIL_BITS_ARB
#define WGL_STENCIL_BITS_ARB      0x2023
#endif
#ifndef WGL_FULL_ACCELERATION_ARB
#define WGL_FULL_ACCELERATION_ARB 0x2027
#endif
/* WGL_ARB_pixel_format_float; WGL_ATI_pixel_format_float uses the
 * same token value. */
#ifndef WGL_TYPE_RGBA_FLOAT_ARB
#define WGL_TYPE_RGBA_FLOAT_ARB   0x21A0
#endif
/* WGL_EXT_colorspace */
#ifndef WGL_COLORSPACE_EXT
#define WGL_COLORSPACE_EXT        0x309D
#endif
#ifndef WGL_COLORSPACE_LINEAR_EXT
#define WGL_COLORSPACE_LINEAR_EXT 0x308A
#endif

#if defined(HAVE_D3D10) || defined(HAVE_D3D11) || defined(HAVE_D3D12)
/* Implemented in dxgi_common.c; declared here rather than by including
 * dxgi_common.h, so this TU pulls no COM/DXGI headers: their
 * C-interface setup (CINTERFACE / COBJMACROS before any Windows
 * include) differs from what the rest of this file establishes, and
 * MSVC against the real SDK headers rejects the mix -- MinGW's
 * headers are lenient and masked it. */
bool dxgi_display_hdr_active(HWND hwnd);
#endif

/* Display-in-HDR-mode probe.  Goes through the DXGI helper, which
 * dylib_loads dxgi.dll at runtime -- no new imports; on systems
 * without DXGI 1.6 / HDR it simply reports false and the legacy
 * pixel format is used. */
bool win32_display_hdr_active(HWND hwnd)
{
#if defined(HAVE_D3D10) || defined(HAVE_D3D11) || defined(HAVE_D3D12)
   return dxgi_display_hdr_active(hwnd);
#else
   /* No DXGI in this build: no way to know the display is in HDR
    * mode, so never select the float format. */
   return false;
#endif
}

/* Resolve wglChoosePixelFormatARB via a throwaway window + context and
 * pick an FP16 format for target_hdc.  Returns the pixel format index,
 * or 0 on any failure (extension missing, no format, etc.); the dummy
 * window and context are always torn down. */
static int win32_try_scrgb_pixel_format(HDC target_hdc)
{
   typedef BOOL (WINAPI *choose_fmt_t)(HDC, const int*, const FLOAT*,
         UINT, int*, UINT*);
   typedef const char *(WINAPI *get_exts_t)(HDC);
   WNDCLASSEXA  wc;
   HWND         dummy_wnd = NULL;
   HDC          dummy_dc  = NULL;
   HGLRC        dummy_rc  = NULL;
   HDC          prev_dc   = NULL;
   HGLRC        prev_rc   = NULL;
   int          result    = 0;
   static const char *probe_class = "RetroArch-WGL-Probe";

   wc.cbSize        = sizeof(wc);
   wc.style         = CS_OWNDC;
   wc.lpfnWndProc   = DefWindowProcA;
   wc.hInstance     = GetModuleHandle(NULL);
   wc.lpszClassName = probe_class;
   wc.cbClsExtra    = 0;
   wc.cbWndExtra    = 0;
   wc.hIcon         = NULL;
   wc.hCursor       = NULL;
   wc.hbrBackground = NULL;
   wc.lpszMenuName  = NULL;
   wc.hIconSm       = NULL;

   if (!RegisterClassExA(&wc))
      return 0;

   dummy_wnd = CreateWindowExA(0, probe_class, "", WS_OVERLAPPED,
         0, 0, 1, 1, NULL, NULL, wc.hInstance, NULL);
   if (dummy_wnd)
      dummy_dc = GetDC(dummy_wnd);

   if (dummy_dc)
   {
      int pf;
      PIXELFORMATDESCRIPTOR pfd = {0};
      pfd.nSize      = sizeof(PIXELFORMATDESCRIPTOR);
      pfd.nVersion   = 1;
      pfd.dwFlags    = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL
                     | PFD_DOUBLEBUFFER;
      pfd.iPixelType = PFD_TYPE_RGBA;
      pfd.cColorBits = 32;
      pfd.iLayerType = PFD_MAIN_PLANE;

      pf = ChoosePixelFormat(dummy_dc, &pfd);
      if (pf && SetPixelFormat(dummy_dc, pf, &pfd))
      {
         prev_dc  = wglGetCurrentDC();
         prev_rc  = wglGetCurrentContext();
         dummy_rc = wglCreateContext(dummy_dc);
         if (dummy_rc && wglMakeCurrent(dummy_dc, dummy_rc))
         {
            get_exts_t   get_exts   = (get_exts_t)
                  wglGetProcAddress("wglGetExtensionsStringARB");
            choose_fmt_t choose_fmt = (choose_fmt_t)
                  wglGetProcAddress("wglChoosePixelFormatARB");
            const char  *exts       = get_exts
                  ? get_exts(dummy_dc) : NULL;

            if (     choose_fmt && exts
                  && string_has_token(exts, ' ', "WGL_ARB_pixel_format")
                  && (   string_has_token(exts, ' ',
                           "WGL_ARB_pixel_format_float")
                      || string_has_token(exts, ' ',
                           "WGL_ATI_pixel_format_float")))
            {
               int  fmt      = 0;
               UINT num_fmts = 0;
               int  attribs[26];
               int  n        = 0;

               attribs[n++] = WGL_DRAW_TO_WINDOW_ARB; attribs[n++] = 1;
               attribs[n++] = WGL_SUPPORT_OPENGL_ARB; attribs[n++] = 1;
               attribs[n++] = WGL_DOUBLE_BUFFER_ARB;  attribs[n++] = 1;
               attribs[n++] = WGL_ACCELERATION_ARB;
               attribs[n++] = WGL_FULL_ACCELERATION_ARB;
               attribs[n++] = WGL_PIXEL_TYPE_ARB;
               attribs[n++] = WGL_TYPE_RGBA_FLOAT_ARB;
               attribs[n++] = WGL_RED_BITS_ARB;       attribs[n++] = 16;
               attribs[n++] = WGL_GREEN_BITS_ARB;     attribs[n++] = 16;
               attribs[n++] = WGL_BLUE_BITS_ARB;      attribs[n++] = 16;
               attribs[n++] = WGL_ALPHA_BITS_ARB;     attribs[n++] = 16;
               attribs[n++] = WGL_DEPTH_BITS_ARB;     attribs[n++] = 0;
               attribs[n++] = WGL_STENCIL_BITS_ARB;   attribs[n++] = 0;
               /* Formalize the linear (scRGB) interpretation of the
                * float buffer where the driver supports saying so.
                * Linear is also the extension's documented default, so
                * this cannot change behavior on conforming drivers --
                * and it is only passed when advertised, since unknown
                * attributes can fail the choose call on others. */
               if (string_has_token(exts, ' ', "WGL_EXT_colorspace"))
               {
                  attribs[n++] = WGL_COLORSPACE_EXT;
                  attribs[n++] = WGL_COLORSPACE_LINEAR_EXT;
               }
               attribs[n]   = 0;

               if (     choose_fmt(target_hdc, attribs, NULL,
                              1, &fmt, &num_fmts)
                     && num_fmts >= 1)
                  result = fmt;
            }
         }
      }
   }

   /* Tear down the probe completely, restoring whatever context was
    * current before (normally none this early). */
   wglMakeCurrent(prev_dc, prev_rc);
   if (dummy_rc)
      wglDeleteContext(dummy_rc);
   if (dummy_dc)
      ReleaseDC(dummy_wnd, dummy_dc);
   if (dummy_wnd)
      DestroyWindow(dummy_wnd);
   UnregisterClassA(probe_class, wc.hInstance);

   return result;
}
#endif /* !_XBOX && GL */

void win32_setup_pixel_format(HDC hdc, bool supports_gl)
{
   int pf;
   PIXELFORMATDESCRIPTOR pfd = {0};

   win32_scrgb_backbuffer = false;

#if !defined(_XBOX) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGL1))
   /* HDR: try an FP16 (scRGB) backbuffer, strictly opt-in and with the
    * legacy path as the fallback for every possible failure.  Windows
    * has no WGL colorspace API; the vendor contract is that an FP16
    * backbuffer under an HDR display is composited as scRGB
    * (1.0 = 80 nits). */
   if (supports_gl)
   {
      unsigned hdr_mode = video_driver_hdr_main()->mode;
      if (hdr_mode > 0)
      {
         if (win32_display_hdr_active(WindowFromDC(hdc)))
         {
            int fpf = win32_try_scrgb_pixel_format(hdc);
            if (fpf)
            {
               PIXELFORMATDESCRIPTOR fpfd = {0};
               fpfd.nSize = sizeof(PIXELFORMATDESCRIPTOR);
               DescribePixelFormat(hdc, fpf, sizeof(fpfd), &fpfd);
               /* (a window taken back from the last driver has it
                * already; it can be set only once) */
               if (     GetPixelFormat(hdc) == fpf
                     || SetPixelFormat(hdc, fpf, &fpfd))
               {
                  win32_scrgb_backbuffer = true;
                  RARCH_LOG("[Win32] Using FP16 scRGB backbuffer for HDR.\n");
                  if (hdr_mode == 1)
                     RARCH_LOG("[Win32] OpenGL HDR output is scRGB-only; HDR10 setting maps to scRGB.\n");
                  return;
               }
               RARCH_WARN("[Win32] FP16 SetPixelFormat failed; using SDR pixel format.\n");
            }
            else
               RARCH_LOG("[Win32] FP16 pixel format unavailable; using SDR pixel format.\n");
         }
         else
            RARCH_LOG("[Win32] HDR requested but display is not in HDR mode; using SDR pixel format.\n");
      }
   }
#endif

   pfd.nSize        = sizeof(PIXELFORMATDESCRIPTOR);
   pfd.nVersion     = 1;
   pfd.dwFlags      = PFD_DRAW_TO_WINDOW | PFD_DOUBLEBUFFER;
   pfd.iPixelType   = PFD_TYPE_RGBA;
   pfd.cColorBits   = 32;
   pfd.cDepthBits   = 0;
   pfd.cStencilBits = 0;
   pfd.iLayerType   = PFD_MAIN_PLANE;

   if (supports_gl)
      pfd.dwFlags  |= PFD_SUPPORT_OPENGL;

   pf = ChoosePixelFormat(hdc, &pfd);
   if (     pf == 0
         || (   GetPixelFormat(hdc) != pf
             && !SetPixelFormat(hdc, pf, &pfd)))
      RARCH_ERR("[Win32] Failed to set pixel format.\n");
}

/* For a window that already has a pixel format - one left up by the
 * last OpenGL driver: whether it is the format
 * win32_setup_pixel_format() would give the window now. It follows
 * that function's choice step for step: the FP16 format when HDR is
 * asked for, the display is in HDR mode and the format can be had,
 * the plain one otherwise. */
static bool win32_window_pixel_format_fits(HWND hwnd)
{
   PIXELFORMATDESCRIPTOR pfd = {0};
   HDC hdc                   = GetDC(hwnd);
   int cur, want             = 0;

   if (!hdc)
      return false;
   cur = GetPixelFormat(hdc);
   if (cur)
   {
#if !defined(_XBOX) && (defined(HAVE_OPENGL) || defined(HAVE_OPENGL_CORE) || defined(HAVE_OPENGL1))
      if (     video_driver_hdr_main()->mode > 0
            && win32_display_hdr_active(hwnd))
         want          = win32_try_scrgb_pixel_format(hdc);
#endif
      if (!want)
      {
         pfd.nSize        = sizeof(PIXELFORMATDESCRIPTOR);
         pfd.nVersion     = 1;
         pfd.dwFlags      = PFD_DRAW_TO_WINDOW | PFD_DOUBLEBUFFER
                          | PFD_SUPPORT_OPENGL;
         pfd.iPixelType   = PFD_TYPE_RGBA;
         pfd.cColorBits   = 32;
         pfd.cDepthBits   = 0;
         pfd.cStencilBits = 0;
         pfd.iLayerType   = PFD_MAIN_PLANE;
         want             = ChoosePixelFormat(hdc, &pfd);
      }
   }
   ReleaseDC(hwnd, hdc);
   /* none set yet: whatever is wanted can be */
   return !cur || want == cur;
}

#ifndef __WINRT__
unsigned short win32_get_langid_from_retro_lang(enum retro_language lang);

bool win32_window_init(WNDCLASSEX *wndclass,
      bool fullscreen, const char *class_name)
{
#if _WIN32_WINNT >= 0x0501
   /* Use the language set in the config for the menubar...
    * also changes the console language. */
   SetThreadUILanguage(win32_get_langid_from_retro_lang(
            (enum retro_language)
            *msg_hash_get_uint(MSG_HASH_USER_LANGUAGE)));
#endif
   wndclass->cbSize           = sizeof(WNDCLASSEX);
   wndclass->style            = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
   wndclass->hInstance        = GetModuleHandle(NULL);
   wndclass->hCursor          = LoadCursor(NULL, IDC_ARROW);
   wndclass->lpszClassName    = class_name ? class_name : "RetroArch";
   wndclass->hIcon            = LoadIcon(GetModuleHandle(NULL),
         MAKEINTRESOURCE(IDI_ICON));
   wndclass->hIconSm          = (HICON)LoadImage(GetModuleHandle(NULL),
         MAKEINTRESOURCE(IDI_ICON), IMAGE_ICON, 16, 16, 0);

   if (GetSystemMetrics(SM_SWAPBUTTON))
      g_win32_flags          |=  WIN32_CMN_FLAG_SWAP_MOUSE_BTNS;
   else
      g_win32_flags          &= ~WIN32_CMN_FLAG_SWAP_MOUSE_BTNS;

   if (!fullscreen)
      wndclass->hbrBackground = (HBRUSH)COLOR_WINDOW;

   if (class_name)
      wndclass->style        |= CS_CLASSDC;

#ifdef HAVE_D3DKMT
   d3dkmt_init();
#endif

   /* still registered, for a window left up across the restart
    * (win32_window_keep()): one procedure serves every family, so
    * the class is the same one */
   {
      WNDCLASSEX has;
      has.cbSize = sizeof(has);
      if (GetClassInfoEx(wndclass->hInstance, wndclass->lpszClassName, &has))
         return true;
   }

   return RegisterClassEx(wndclass);
}

/* ----------------------------------------------------------------
 * PROGRAMMATIC WIN32 RESOURCES
 *
 * Replaces the menu, dialog, accelerator, and manifest resources
 * formerly in media/rarch.rc and media/rarch_ja.rc.
 *
 * The icon resource remains in rarch.rc so the executable has
 * an embedded icon visible in Explorer / taskbar / Alt+Tab.
 *
 *   IDR_MENU          → win32_resources_create_menu()  [in ui_win32.c]
 *   IDR_ACCELERATOR1  → win32_resources_get_accelerator()
 *   IDD_PICKCORE      → win32_resources_pick_core_dialog()  [in ui_win32.c]
 *   rarch.manifest    → win32_apply_dpi_awareness()
 *                       (called from the top of rarch_main, before
 *                        any window is created)
 * ---------------------------------------------------------------- */

static HACCEL s_accel_table = NULL;

/* DPI AWARENESS  (replaces media/rarch.manifest)
 * The manifest contained <dpiAware>true</dpiAware>.
 * We call the equivalent API at runtime.
 *
 * Must be called before the process creates any HWND (direct or
 * transitive, e.g. via CoInitialize or AllocConsole).  Once any
 * top-level window exists, SetProcessDpiAwareness returns
 * E_ACCESSDENIED and the process stays Unaware — meaning GetDeviceCaps
 * reports a fixed 96 DPI regardless of monitor or scaling settings.
 * See call site in retroarch.c (top of rarch_main). */
typedef HRESULT (WINAPI *pfn_SetProcessDpiAwareness)(int);
typedef BOOL    (WINAPI *pfn_SetProcessDPIAware)(void);

void win32_apply_dpi_awareness(void)
{
#ifdef HAVE_DYLIB
   dylib_t lib;

   /* Windows 8.1+: SetProcessDpiAwareness in shcore.dll. */
   if ((lib = dylib_load("shcore.dll")))
   {
      pfn_SetProcessDpiAwareness fn = (pfn_SetProcessDpiAwareness)
         dylib_proc(lib, "SetProcessDpiAwareness");
      if (fn)
      {
         fn(1); /* PROCESS_SYSTEM_DPI_AWARE */
         dylib_close(lib);
         return;
      }
      dylib_close(lib);
   }

   /* Vista / Win 7 / Win 8 fallback: SetProcessDPIAware in user32.dll. */
   if ((lib = dylib_load("user32.dll")))
   {
      pfn_SetProcessDPIAware fn = (pfn_SetProcessDPIAware)
         dylib_proc(lib, "SetProcessDPIAware");
      if (fn)
         fn();
      dylib_close(lib);
   }
   /* Older than Vista: no API available; process stays DPI-Unaware,
    * which is the correct behaviour for those systems anyway. */
#endif
}

/* ACCELERATOR TABLE  (replaces IDR_ACCELERATOR1)
 *   Ctrl+O     → ID_M_LOAD_CONTENT
 *   Alt+Enter  → ID_M_FULL_SCREEN */
static HACCEL create_accelerator_table(void)
{
   ACCEL accel[2];
   accel[0].fVirt = FCONTROL | FVIRTKEY | FNOINVERT;
   accel[0].key   = 'O';
   accel[0].cmd   = ID_M_LOAD_CONTENT;
   accel[1].fVirt = FALT | FVIRTKEY | FNOINVERT;
   accel[1].key   = VK_RETURN;
   accel[1].cmd   = ID_M_FULL_SCREEN;
   return CreateAcceleratorTableW(accel, 2);
}


void win32_resources_init(void)
{
   /* NOTE: DPI awareness is applied separately, at the very top of
    * rarch_main(), to guarantee it runs before any window is created
    * (including the hidden OLE window CoInitialize may create).
    * See win32_apply_dpi_awareness(). */
   s_accel_table = create_accelerator_table();
}

void win32_resources_free(void)
{
   if (s_accel_table)
   {
      DestroyAcceleratorTable(s_accel_table);
      s_accel_table = NULL;
   }
}

HACCEL win32_resources_get_accelerator(void)
{
   return s_accel_table;
}
#endif /* !__WINRT__ */

