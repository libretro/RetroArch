/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2026 - libretro team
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

/* Native Win32 desktop companion ("win32" companion UI driver).
 *
 * Pure C89, classic Win32 + common controls available on Windows 95/98
 * (comctl32 list box / list view / status bar, ANSI entry points only).
 * All model logic lives in ui/companion/companion_core; this file is
 * windowing, controls, layout and event wiring.
 *
 * The window lives on the main thread and is dispatched by the platform
 * driver's message pump (ui_win32.c pumps every window of the thread),
 * so nothing here blocks the RetroArch runloop: the only per-frame work
 * is a time-budgeted companion_core_iterate() from the iterate hook. */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>

#include <boolean.h>

#ifdef _MSC_VER
#pragma comment( lib, "comctl32" )
#pragma comment( lib, "shell32" )
#pragma comment( lib, "ole32" )
#endif

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0500
#endif
#ifndef _WIN32_IE
#define _WIN32_IE 0x0300
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <compat/strl.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <formats/image.h>
#include <streams/image_texture_file.h>
#include <lists/string_list.h>
#include <compat/msvc.h>
#include <string/stdstring.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../command.h"
#include "../../configuration.h"
#include "../../msg_hash.h"
#include "../../version.h"
#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../../input/input_keymaps.h"
#include "../../gfx/common/win32_common.h"
#ifdef HAVE_CORE_LOAD_CHECK
#include "../../core_load_check.h"
#include "../../paths.h"
#endif

#include "../ui_companion_driver.h"
#include "../companion/companion_core.h"
#include "../companion/companion_cheats.h"
#include "../companion/companion_thumbs.h"
#include "../companion/companion_controls.h"
#include "ui_win32.h"

#include <encodings/utf.h>

#ifndef WS_EX_LAYERED
#define WS_EX_LAYERED 0x00080000L
#endif
#ifndef LWA_ALPHA
#define LWA_ALPHA 0x00000002
#endif

/* Text crosses into Windows as UTF-16 through the W entry points, so
 * names in any script show and paths in any script open; Windows does
 * the font fallback. A legacy (Win9x) build has no W entry points and
 * goes through the A ones in the local code page instead. The core's
 * strings are UTF-8 either way: everything below converts at the edge,
 * and the A and W twins of a message or a struct are picked here. */
#ifdef LEGACY_WIN32
typedef char cw_tchar;
#define CW_AW(a, w) a
#else
typedef wchar_t cw_tchar;
#define CW_AW(a, w) w
#endif

/* DefWindowProc, with the dark theme's colours for the controls */
static LRESULT CALLBACK cw_def_window_proc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam);
static void cw_theme_new_window(HWND hwnd);
#define CwDefWindowProc    cw_def_window_proc
#define CwCallWindowProc   CW_AW(CallWindowProcA, CallWindowProcW)
#define CwSetWindowLongPtr CW_AW(SetWindowLongPtrA, SetWindowLongPtrW)
#define CwSendMessage      CW_AW(SendMessageA, SendMessageW)

#define CW_LVN_GETDISPINFO    CW_AW(LVN_GETDISPINFOA, LVN_GETDISPINFOW)
#define CW_LVN_GETINFOTIP     CW_AW(LVN_GETINFOTIPA, LVN_GETINFOTIPW)
#define CW_LVN_BEGINLABELEDIT CW_AW(LVN_BEGINLABELEDITA, LVN_BEGINLABELEDITW)
#define CW_LVN_ENDLABELEDIT   CW_AW(LVN_ENDLABELEDITA, LVN_ENDLABELEDITW)
typedef CW_AW(NMLVDISPINFOA, NMLVDISPINFOW)     cw_nmlvdispinfo_t;
typedef CW_AW(NMLVGETINFOTIPA, NMLVGETINFOTIPW) cw_nmlvgetinfotip_t;
typedef CW_AW(LVITEMA, LVITEMW)                 cw_lvitem_t;

/* Characters of a string converted on the stack; a longer one takes
 * the heap */
#define CW_TEXT_STACK 256

/* A malloc'd copy of @utf8 in the native string type */
static cw_tchar *cw_t(const char *utf8)
{
#ifdef LEGACY_WIN32
   return utf8_to_local_string_alloc(utf8 ? utf8 : "");
#else
   return utf8_to_utf16_string_alloc(utf8 ? utf8 : "");
#endif
}

/* @utf8 into a native buffer of @cap characters, cut short to fit */
static void cw_t_into(cw_tchar *dst, int cap, const char *utf8)
{
   if (!dst || cap <= 0)
      return;
   dst[0] = 0;
   if (!utf8)
      return;
#ifdef LEGACY_WIN32
   {
      /* through UTF-16 on the stack, as utf8_to_local_string_alloc goes
       * through the heap; Windows 95 has no UTF-8 and takes it as is */
      wchar_t wide[CW_TEXT_STACK];
      char   *local;
      if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wide, CW_TEXT_STACK) > 0)
      {
         if (WideCharToMultiByte(CP_ACP, 0, wide, -1, dst, cap, NULL, NULL) > 0)
            return;
      }
      else if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
      {
         strlcpy(dst, utf8, (size_t)cap);
         return;
      }
      dst[0] = 0;
      if ((local = utf8_to_local_string_alloc(utf8)))
      {
         strlcpy(dst, local, (size_t)cap);
         free(local);
      }
   }
#else
   if (!MultiByteToWideChar(CP_UTF8, 0, utf8, -1, dst, cap))
   {
      /* Too long: as much as fits, at a character boundary */
      int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
      if (n > 0)
      {
         wchar_t *all = (wchar_t*)malloc((size_t)n * sizeof(wchar_t));
         if (all)
         {
            MultiByteToWideChar(CP_UTF8, 0, utf8, -1, all, n);
            memcpy(dst, all, (size_t)(cap - 1) * sizeof(wchar_t));
            free(all);
         }
      }
      dst[cap - 1] = 0;
   }
#endif
}

/* @utf8 in the native string type: in @buf (@cap characters) when it
 * fits, which it does for any shorter in UTF-8, else in *@heap, for the
 * caller to free */
static const cw_tchar *cw_t_lend(const char *utf8, cw_tchar *buf, int cap,
      cw_tchar **heap)
{
   *heap = NULL;
   if (!utf8)
      utf8 = "";
   if (strlen(utf8) < (size_t)cap)
   {
      cw_t_into(buf, cap, utf8);
      return buf;
   }
   return *heap = cw_t(utf8);
}

/* Native @src into a UTF-8 buffer of @cap bytes */
static void cw_u8_into(char *dst, size_t cap, const cw_tchar *src)
{
   if (!dst || !cap)
      return;
   dst[0] = '\0';
   if (!src)
      return;
#ifdef LEGACY_WIN32
   /* into @dst, through the stack */
   local_to_utf8_string(src, dst, cap);
#else
   /* straight into @dst; only one that does not fit goes through a copy */
   if (!WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)cap, NULL, NULL))
   {
      char *u8 = utf16_to_utf8_string_alloc(src);
      dst[0]   = '\0';
      if (u8)
      {
         strlcpy(dst, u8, cap);
         free(u8);
      }
   }
#endif
}

/* A malloc'd UTF-8 copy of native @src */
static char *cw_u8(const cw_tchar *src)
{
   if (!src)
      return NULL;
#ifdef LEGACY_WIN32
   return local_to_utf8_string_alloc(src);
#else
   return utf16_to_utf8_string_alloc(src);
#endif
}

/* The message carrying a native string for the ANSI one named */
static UINT cw_msg(UINT msg)
{
#ifndef LEGACY_WIN32
   switch (msg)
   {
      case SB_SETTEXTA:       return SB_SETTEXTW;
      case LVM_INSERTITEMA:   return LVM_INSERTITEMW;
      case LVM_SETITEMTEXTA:  return LVM_SETITEMTEXTW;
      case LVM_SETITEMA:      return LVM_SETITEMW;
      case LVM_INSERTCOLUMNA: return LVM_INSERTCOLUMNW;
      case LVM_EDITLABELA:    return LVM_EDITLABELW;
      case TCM_INSERTITEMA:   return TCM_INSERTITEMW;
      default:                break;
   }
#endif
   return msg;
}

static HWND cw_create(DWORD ex_style, const char *cls, const char *text,
      DWORD style, int x, int y, int width, int height, HWND parent,
      HMENU menu, HINSTANCE inst, void *param)
{
   HWND      hwnd;
   cw_tchar *c = cw_t(cls);
   cw_tchar *t = cw_t(text);
   hwnd = CW_AW(CreateWindowExA, CreateWindowExW)(ex_style, c, t, style,
         x, y, width, height, parent, menu, inst, param);
   free(c);
   free(t);
   cw_theme_new_window(hwnd);
   return hwnd;
}

static ATOM cw_register_class(const WNDCLASSA *wc)
{
#ifdef LEGACY_WIN32
   return RegisterClassA(wc);
#else
   ATOM      atom;
   WNDCLASSW w;
   wchar_t  *name = utf8_to_utf16_string_alloc(wc->lpszClassName);
   w.style         = wc->style;
   w.lpfnWndProc   = wc->lpfnWndProc;
   w.cbClsExtra    = wc->cbClsExtra;
   w.cbWndExtra    = wc->cbWndExtra;
   w.hInstance     = wc->hInstance;
   w.hIcon         = wc->hIcon;
   w.hCursor       = wc->hCursor;
   w.hbrBackground = wc->hbrBackground;
   w.lpszMenuName  = NULL;
   w.lpszClassName = name;
   atom            = RegisterClassW(&w);
   free(name);
   return atom;
#endif
}

static BOOL cw_unregister_class(const char *cls, HINSTANCE inst)
{
   BOOL      ok;
   cw_tchar *c = cw_t(cls);
   ok = CW_AW(UnregisterClassA, UnregisterClassW)(c, inst);
   free(c);
   return ok;
}

/* --- Dark theme ---------------------------------------------------------
 * Which theme, and its colours, are the shared ones
 * (companion_theme_*, the setting the Qt frontend writes too). Windows
 * has no dark common controls to switch on, so this draws them: the
 * buttons, check boxes, radio buttons, group boxes and tabs are
 * painted here (a subclass that leaves them to the system when the
 * theme is light), the rest take colours (WM_CTLCOLOR*, the list view
 * colours) and the dark variants of the system's visual styles, which
 * Windows 10 has and older ones ignore. The title bar and the menus
 * follow where the system allows. Nothing here is done on a legacy
 * build, nor with a light theme. */
#ifndef LEGACY_WIN32

#define CW_UAH_DRAWMENU     0x0091
#define CW_UAH_DRAWMENUITEM 0x0092

typedef struct
{
   HMENU hmenu;
   HDC   hdc;
   DWORD flags;
} cw_uahmenu_t;

typedef struct
{
   DRAWITEMSTRUCT dis;
   cw_uahmenu_t   um;
   int            position;
} cw_uahdrawmenuitem_t;

typedef BOOL    (WINAPI *cw_set_window_theme_t)(HWND, LPCWSTR, LPCWSTR);
typedef HRESULT (WINAPI *cw_dwm_set_attribute_t)(HWND, DWORD, LPCVOID, DWORD);
typedef int     (WINAPI *cw_set_preferred_app_mode_t)(int);
typedef void    (WINAPI *cw_flush_menu_themes_t)(void);
typedef LONG    (WINAPI *cw_rtl_get_version_t)(OSVERSIONINFOW*);

static struct
{
   bool          dark;
   uint32_t      rgb[COMPANION_COLOR_COUNT]; /* 0xRRGGBB */
   uint32_t      highlight;                  /* what the system has */
   HBRUSH        brush[COMPANION_COLOR_COUNT];
   HPEN          text_pen;                   /* the glyphs' strokes */
   bool          loaded;
   cw_set_window_theme_t        set_window_theme;
   cw_dwm_set_attribute_t       dwm_set_attribute;
   cw_set_preferred_app_mode_t  set_app_mode;
   cw_flush_menu_themes_t       flush_menu_themes;
} cw_theme;

#define CW_PROP_ORIG  L"RetroArchCompanionDarkProc"
#define CW_PROP_HOT   L"RetroArchCompanionDarkHot"

static COLORREF cw_theme_ref(enum companion_color c)
{
   uint32_t v = cw_theme.rgb[c];
   return RGB((v >> 16) & 0xff, (v >> 8) & 0xff, v & 0xff);
}

static HBRUSH cw_theme_brush(enum companion_color c)
{
   return cw_theme.brush[c];
}

/* What a system colour is in the current theme */
static enum companion_color cw_theme_role(int index)
{
   switch (index)
   {
      case COLOR_BTNFACE:      return COMPANION_COLOR_WINDOW;
      case COLOR_WINDOW:       return COMPANION_COLOR_PANEL;
      case COLOR_BTNTEXT:
      case COLOR_WINDOWTEXT:   return COMPANION_COLOR_TEXT;
      case COLOR_BTNSHADOW:    return COMPANION_COLOR_BORDER;
      case COLOR_GRAYTEXT:     return COMPANION_COLOR_DISABLED;
      case COLOR_HIGHLIGHT:    return COMPANION_COLOR_HIGHLIGHT;
      case COLOR_HIGHLIGHTTEXT: return COMPANION_COLOR_HIGHLIGHT_TEXT;
      default:                 break;
   }
   return COMPANION_COLOR_COUNT;
}

static COLORREF cw_color(int index)
{
   enum companion_color role;
   if (!cw_theme.dark || (role = cw_theme_role(index)) == COMPANION_COLOR_COUNT)
      return GetSysColor(index);
   return cw_theme_ref(role);
}

static HBRUSH cw_brush(int index)
{
   enum companion_color role;
   if (!cw_theme.dark || (role = cw_theme_role(index)) == COMPANION_COLOR_COUNT)
      return GetSysColorBrush(index);
   return cw_theme.brush[role];
}

static bool cw_is_dark(void) { return cw_theme.dark; }

static bool cw_theme_is_class(HWND hwnd, const char *cls)
{
   char name[64];
   if (!GetClassNameA(hwnd, name, sizeof(name)))
      return false;
   return string_is_equal_case_insensitive(name, cls);
}

/* The Windows build, which GetVersionEx hides from unmanifested apps */
static DWORD cw_windows_build(void)
{
   OSVERSIONINFOW vi;
   HMODULE ntdll = GetModuleHandleA("ntdll.dll");
   cw_rtl_get_version_t get = ntdll
      ? (cw_rtl_get_version_t)GetProcAddress(ntdll, "RtlGetVersion") : NULL;
   memset(&vi, 0, sizeof(vi));
   vi.dwOSVersionInfoSize = sizeof(vi);
   if (!get || get(&vi) != 0 || vi.dwMajorVersion < 10)
      return 0;
   return vi.dwBuildNumber;
}

static bool cw_theme_is_companion(HWND hwnd)
{
   char name[64];
   return GetClassNameA(hwnd, name, sizeof(name))
      && !strncmp(name, "RetroArchCompanion", 18);
}

static void cw_theme_load(void)
{
   HMODULE ux, dwm;
   if (cw_theme.loaded)
      return;
   cw_theme.loaded = true;
   ux  = LoadLibraryA("uxtheme.dll");
   dwm = LoadLibraryA("dwmapi.dll");
   if (ux)
   {
      cw_theme.set_window_theme = (cw_set_window_theme_t)
         GetProcAddress(ux, "SetWindowTheme");
      /* Only exported by ordinal, and only these functions from 1903
       * (18362) on: 1809 has another signature there, older builds
       * other functions altogether */
      if (cw_windows_build() >= 18362)
      {
         cw_theme.set_app_mode = (cw_set_preferred_app_mode_t)
            GetProcAddress(ux, MAKEINTRESOURCEA(135));
         cw_theme.flush_menu_themes = (cw_flush_menu_themes_t)
            GetProcAddress(ux, MAKEINTRESOURCEA(136));
      }
   }
   if (dwm)
      cw_theme.dwm_set_attribute = (cw_dwm_set_attribute_t)
         GetProcAddress(dwm, "DwmSetWindowAttribute");
}

static void cw_theme_visual_style(HWND hwnd, const wchar_t *dark_name)
{
   if (cw_theme.set_window_theme)
      cw_theme.set_window_theme(hwnd, cw_theme.dark ? dark_name : NULL, NULL);
}

/* The Windows setting for apps */
static bool cw_theme_system_dark(void)
{
   HKEY  key;
   DWORD value = 1, size = sizeof(value), type = 0;
   bool  dark  = false;
   if (RegOpenKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &key) != ERROR_SUCCESS)
      return false;
   if (RegQueryValueExW(key, L"AppsUseLightTheme", NULL, &type,
            (LPBYTE)&value, &size) == ERROR_SUCCESS && type == REG_DWORD)
      dark = value == 0;
   RegCloseKey(key);
   return dark;
}

static void cw_theme_button_hot(HWND hwnd, bool hot)
{
   if (hot == (GetPropW(hwnd, CW_PROP_HOT) != NULL))
      return;
   if (hot)
      SetPropW(hwnd, CW_PROP_HOT, (HANDLE)1);
   else
      RemovePropW(hwnd, CW_PROP_HOT);
   InvalidateRect(hwnd, NULL, FALSE);
}

/* Vertical blend, @top to @bottom, as the Qt style sheet's gradients */
static void cw_theme_gradient(HDC hdc, const RECT *rc, COLORREF top,
      COLORREF bottom)
{
   int y, h = rc->bottom - rc->top;
   /* each line an opaque empty text run: no brush made per line */
   COLORREF old = GetBkColor(hdc);
   for (y = 0; y < h; y++)
   {
      RECT     line;
      int      t  = h > 1 ? y * 256 / (h - 1) : 0;
      COLORREF c  = RGB(
            GetRValue(top) + (GetRValue(bottom) - GetRValue(top)) * t / 256,
            GetGValue(top) + (GetGValue(bottom) - GetGValue(top)) * t / 256,
            GetBValue(top) + (GetBValue(bottom) - GetBValue(top)) * t / 256);
      line.left = rc->left; line.right = rc->right;
      line.top  = rc->top + y; line.bottom = line.top + 1;
      SetBkColor(hdc, c);
      ExtTextOutA(hdc, 0, 0, ETO_OPAQUE, &line, NULL, 0, NULL);
   }
   SetBkColor(hdc, old);
}

static COLORREF cw_theme_shade(COLORREF c, int delta)
{
   int r = GetRValue(c) + delta, g = GetGValue(c) + delta, b = GetBValue(c) + delta;
   return RGB(r < 0 ? 0 : r > 255 ? 255 : r, g < 0 ? 0 : g > 255 ? 255 : g,
         b < 0 ? 0 : b > 255 ? 255 : b);
}

static void cw_theme_text_rect(HDC hdc, const wchar_t *text, RECT *rc,
      UINT flags)
{
   if (text && *text)
      DrawTextW(hdc, text, -1, rc, flags);
}

/* A button's own look: push button, check box, radio button, group box */
static void cw_theme_paint_button(HWND hwnd, HDC hdc)
{
   RECT     rc, r;
   wchar_t  text[256];
   HFONT    font  = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
   HFONT    old   = font ? (HFONT)SelectObject(hdc, font) : NULL;
   LONG     style = GetWindowLongW(hwnd, GWL_STYLE);
   LRESULT  state = SendMessageW(hwnd, BM_GETSTATE, 0, 0);
   unsigned type  = (unsigned)(style & BS_TYPEMASK);
   bool     off   = !IsWindowEnabled(hwnd);
   bool     hot   = GetPropW(hwnd, CW_PROP_HOT) != NULL;
   bool     check = (type == BS_CHECKBOX || type == BS_AUTOCHECKBOX
         || type == BS_3STATE || type == BS_AUTO3STATE
         || type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON)
      && !(style & BS_PUSHLIKE);
   HBRUSH   back  = (HBRUSH)SendMessageW(GetParent(hwnd), WM_CTLCOLORBTN,
         (WPARAM)hdc, (LPARAM)hwnd);
   COLORREF ink   = cw_theme_ref(off ? COMPANION_COLOR_DISABLED
         : COMPANION_COLOR_TEXT);
   int      dpi   = GetDeviceCaps(hdc, LOGPIXELSX);
   UINT     align;

   GetClientRect(hwnd, &rc);
   GetWindowTextW(hwnd, text, sizeof(text) / sizeof(text[0]));
   SetBkMode(hdc, TRANSPARENT);
   SetTextColor(hdc, ink);

   if (type == BS_GROUPBOX)
   {
      TEXTMETRICW tm;
      SIZE        sz;
      HBRUSH      edge = cw_theme_brush(COMPANION_COLOR_BORDER);
      int         pad  = MulDiv(8, dpi, 96);
      GetTextMetricsW(hdc, &tm);
      r        = rc;
      r.top    = tm.tmHeight / 2;
      FrameRect(hdc, &r, edge);
      if (text[0])
      {
         GetTextExtentPoint32W(hdc, text, (int)wcslen(text), &sz);
         r.left   = pad;
         r.top    = 0;
         r.right  = pad + sz.cx + MulDiv(6, dpi, 96);
         r.bottom = tm.tmHeight;
         FillRect(hdc, &r, back ? back : cw_theme_brush(COMPANION_COLOR_WINDOW));
         r.left  += MulDiv(3, dpi, 96);
         cw_theme_text_rect(hdc, text, &r, DT_LEFT | DT_SINGLELINE | DT_NOCLIP);
      }
   }
   else if (check)
   {
      int  box   = MulDiv(13, dpi, 96);
      bool right = (style & BS_RIGHTBUTTON) != 0;
      bool radio = type == BS_RADIOBUTTON || type == BS_AUTORADIOBUTTON;
      bool on    = (state & BST_CHECKED) != 0;
      bool mixed = (state & BST_INDETERMINATE) != 0;
      HBRUSH fill, edge;
      FillRect(hdc, &rc, back ? back : cw_theme_brush(COMPANION_COLOR_WINDOW));
      r.left   = right ? rc.right - box : rc.left;
      r.right  = r.left + box;
      r.top    = (rc.top + rc.bottom - box) / 2;
      r.bottom = r.top + box;
      fill = cw_theme_brush(COMPANION_COLOR_INPUT);
      edge = cw_theme_brush(hot && !off ? COMPANION_COLOR_HIGHLIGHT
            : COMPANION_COLOR_BORDER);
      if (radio)
      {
         SelectObject(hdc, GetStockObject(DC_PEN));
         SetDCPenColor(hdc, cw_theme_ref(hot && !off ? COMPANION_COLOR_HIGHLIGHT
               : COMPANION_COLOR_BORDER));
         SelectObject(hdc, fill);
         Ellipse(hdc, r.left, r.top, r.right, r.bottom);
      }
      else
      {
         FillRect(hdc, &r, fill);
         FrameRect(hdc, &r, edge);
      }
      if (on || mixed)
      {
         int  in  = box / 4 + 1;
         RECT dot = r;
         dot.left += in; dot.top += in; dot.right -= in; dot.bottom -= in;
         if (radio)
         {
            HBRUSH hb = cw_theme_brush(off ? COMPANION_COLOR_DISABLED
                  : mixed ? COMPANION_COLOR_BORDER : COMPANION_COLOR_HIGHLIGHT);
            SelectObject(hdc, hb);
            SelectObject(hdc, GetStockObject(NULL_PEN));
            Ellipse(hdc, dot.left, dot.top, dot.right + 1, dot.bottom + 1);
         }
         else
            FillRect(hdc, &dot, cw_theme_brush(off ? COMPANION_COLOR_DISABLED
                     : mixed ? COMPANION_COLOR_BORDER : COMPANION_COLOR_HIGHLIGHT));
      }
      r        = rc;
      if (right)
         r.right -= box + MulDiv(4, dpi, 96);
      else
         r.left  += box + MulDiv(4, dpi, 96);
      align = (style & BS_MULTILINE) ? DT_WORDBREAK : DT_SINGLELINE;
      align |= DT_VCENTER | ((style & BS_RIGHT) ? DT_RIGHT : DT_LEFT);
      cw_theme_text_rect(hdc, text, &r, align);
      if (state & BST_FOCUS)
      {
         RECT fr = r;
         fr.left -= 1; fr.right += 1;
         InflateRect(&fr, 0, -1);
         DrawFocusRect(hdc, &fr);
      }
   }
   else
   {
      bool   down = (state & BST_PUSHED) != 0
         || ((style & BS_PUSHLIKE) && (state & BST_CHECKED));
      bool   def  = type == BS_DEFPUSHBUTTON;
      COLORREF face = cw_theme_ref(down ? COMPANION_COLOR_BUTTON_DOWN
            : hot && !off ? COMPANION_COLOR_BUTTON_HOT : COMPANION_COLOR_BUTTON);
      cw_theme_gradient(hdc, &rc, cw_theme_shade(face, down ? -8 : 14),
            cw_theme_shade(face, down ? 6 : -12));
      FrameRect(hdc, &rc, cw_theme_brush(def || (state & BST_FOCUS)
               ? COMPANION_COLOR_HIGHLIGHT : COMPANION_COLOR_BORDER));
      r = rc;
      if (down)
         OffsetRect(&r, 1, 1);
      cw_theme_text_rect(hdc, text, &r, DT_CENTER | DT_VCENTER
            | DT_SINGLELINE | DT_END_ELLIPSIS);
   }
   if (old)
      SelectObject(hdc, old);
}

static LRESULT CALLBACK cw_theme_button_proc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam)
{
   WNDPROC orig = (WNDPROC)(UINT_PTR)GetPropW(hwnd, CW_PROP_ORIG);
   LONG    type = GetWindowLongW(hwnd, GWL_STYLE);
   LRESULT res;

   if (!orig)
      return DefWindowProcW(hwnd, msg, wparam, lparam);
   if (msg == WM_NCDESTROY)
   {
      RemovePropW(hwnd, CW_PROP_ORIG);
      RemovePropW(hwnd, CW_PROP_HOT);
      SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)orig);
      return CallWindowProcW(orig, hwnd, msg, wparam, lparam);
   }
   /* Left to the system: not dark, or not drawn by the button class
    * itself (images, owner-drawn, split and command links) */
   if (!cw_theme.dark || (type & (BS_ICON | BS_BITMAP))
         || (type & BS_TYPEMASK) == BS_OWNERDRAW
         || (type & BS_TYPEMASK) > BS_AUTORADIOBUTTON)
      return CallWindowProcW(orig, hwnd, msg, wparam, lparam);

   switch (msg)
   {
      case WM_ERASEBKGND:
         return 1;
      case WM_PAINT:
      case WM_PRINTCLIENT:
         {
            PAINTSTRUCT ps;
            HDC hdc = msg == WM_PRINTCLIENT ? (HDC)wparam
               : BeginPaint(hwnd, &ps);
            cw_theme_paint_button(hwnd, hdc);
            if (msg == WM_PAINT)
               EndPaint(hwnd, &ps);
         }
         return 0;
      case WM_MOUSEMOVE:
         if (!GetPropW(hwnd, CW_PROP_HOT))
         {
            TRACKMOUSEEVENT t;
            t.cbSize      = sizeof(t);
            t.dwFlags     = TME_LEAVE;
            t.hwndTrack   = hwnd;
            t.dwHoverTime = 0;
            TrackMouseEvent(&t);
            cw_theme_button_hot(hwnd, true);
         }
         break;
      case WM_MOUSELEAVE:
         cw_theme_button_hot(hwnd, false);
         break;
      default:
         break;
   }
   res = CallWindowProcW(orig, hwnd, msg, wparam, lparam);
   /* The class draws these changes itself, in its own colours */
   switch (msg)
   {
      case BM_SETCHECK:
      case BM_SETSTATE:
      case WM_ENABLE:
      case WM_SETTEXT:
      case WM_SETFOCUS:
      case WM_KILLFOCUS:
      case WM_LBUTTONDOWN:
      case WM_LBUTTONUP:
      case WM_KEYUP:
      case WM_CAPTURECHANGED:
         RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_UPDATENOW);
         break;
      default:
         break;
   }
   return res;
}

/* Tab strip: the tabs as buttons, the selected one as the panel */
static void cw_theme_paint_tabs(HWND hwnd, HDC hdc)
{
   RECT    rc, r;
   HFONT   font = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
   HFONT   old  = font ? (HFONT)SelectObject(hdc, font) : NULL;
   int     i, n = (int)SendMessageW(hwnd, TCM_GETITEMCOUNT, 0, 0);
   int     sel  = (int)SendMessageW(hwnd, TCM_GETCURSEL, 0, 0);
   GetClientRect(hwnd, &rc);
   FillRect(hdc, &rc, cw_theme_brush(COMPANION_COLOR_WINDOW));
   SetBkMode(hdc, TRANSPARENT);
   for (i = 0; i < n; i++)
   {
      wchar_t  text[128];
      TCITEMW  item;
      memset(&item, 0, sizeof(item));
      text[0]       = 0;
      item.mask     = TCIF_TEXT;
      item.pszText  = text;
      item.cchTextMax = sizeof(text) / sizeof(text[0]);
      if (!SendMessageW(hwnd, TCM_GETITEMRECT, (WPARAM)i, (LPARAM)&r))
         continue;
      SendMessageW(hwnd, TCM_GETITEMW, (WPARAM)i, (LPARAM)&item);
      FillRect(hdc, &r, cw_theme_brush(i == sel ? COMPANION_COLOR_PANEL
               : COMPANION_COLOR_BUTTON));
      FrameRect(hdc, &r, cw_theme_brush(COMPANION_COLOR_BORDER));
      SetTextColor(hdc, cw_theme_ref(COMPANION_COLOR_TEXT));
      cw_theme_text_rect(hdc, text, &r, DT_CENTER | DT_VCENTER
            | DT_SINGLELINE | DT_END_ELLIPSIS);
   }
   if (old)
      SelectObject(hdc, old);
}

static LRESULT CALLBACK cw_theme_tab_proc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam)
{
   WNDPROC orig = (WNDPROC)(UINT_PTR)GetPropW(hwnd, CW_PROP_ORIG);
   if (!orig)
      return DefWindowProcW(hwnd, msg, wparam, lparam);
   if (msg == WM_NCDESTROY)
   {
      RemovePropW(hwnd, CW_PROP_ORIG);
      SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)orig);
   }
   else if (cw_theme.dark)
   {
      if (msg == WM_ERASEBKGND)
         return 1;
      if (msg == WM_PAINT || msg == WM_PRINTCLIENT)
      {
         PAINTSTRUCT ps;
         HDC hdc = msg == WM_PRINTCLIENT ? (HDC)wparam : BeginPaint(hwnd, &ps);
         cw_theme_paint_tabs(hwnd, hdc);
         if (msg == WM_PAINT)
            EndPaint(hwnd, &ps);
         return 0;
      }
   }
   return CallWindowProcW(orig, hwnd, msg, wparam, lparam);
}

static void cw_theme_chain(HWND hwnd, UINT msg, WNDPROC *orig)
{
   *orig = (WNDPROC)(UINT_PTR)GetPropW(hwnd, CW_PROP_ORIG);
   if (msg == WM_NCDESTROY && *orig)
   {
      RemovePropW(hwnd, CW_PROP_ORIG);
      SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)*orig);
   }
}

/* Drop-down list: the box, the chosen text and an arrow */
static void cw_theme_paint_combo(HWND hwnd, HDC hdc)
{
   RECT    rc, ar;
   wchar_t text[256];
   HFONT   font = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
   HFONT   old  = font ? (HFONT)SelectObject(hdc, font) : NULL;
   bool    off  = !IsWindowEnabled(hwnd);
   bool    open = SendMessageW(hwnd, CB_GETDROPPEDSTATE, 0, 0) != 0;
   int     sel  = (int)SendMessageW(hwnd, CB_GETCURSEL, 0, 0);
   int     bw, cx, cy;
   POINT   tri[3];
   HBRUSH  ink;
   GetClientRect(hwnd, &rc);
   FillRect(hdc, &rc, cw_theme_brush(COMPANION_COLOR_INPUT));
   FrameRect(hdc, &rc, cw_theme_brush(open || GetFocus() == hwnd
            ? COMPANION_COLOR_HIGHLIGHT : COMPANION_COLOR_BORDER));
   bw = GetSystemMetrics(SM_CXVSCROLL);
   ar = rc;
   InflateRect(&ar, -1, -1);
   ar.left = ar.right - bw;
   cw_theme_gradient(hdc, &ar, cw_theme_shade(cw_theme_ref(COMPANION_COLOR_BUTTON), 14),
         cw_theme_shade(cw_theme_ref(COMPANION_COLOR_BUTTON), -12));
   cx = (ar.left + ar.right) / 2; cy = (ar.top + ar.bottom) / 2;
   tri[0].x = cx - 4; tri[0].y = cy - 2;
   tri[1].x = cx + 4; tri[1].y = cy - 2;
   tri[2].x = cx;     tri[2].y = cy + 2;
   ink = cw_theme_brush(off ? COMPANION_COLOR_DISABLED : COMPANION_COLOR_TEXT);
   SelectObject(hdc, ink);
   SelectObject(hdc, GetStockObject(NULL_PEN));
   Polygon(hdc, tri, 3);
   text[0] = 0;
   if (sel >= 0)
      SendMessageW(hwnd, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)text);
   rc.left += 4; rc.right = ar.left - 2;
   SetBkMode(hdc, TRANSPARENT);
   SetTextColor(hdc, cw_theme_ref(off ? COMPANION_COLOR_DISABLED
            : COMPANION_COLOR_TEXT));
   cw_theme_text_rect(hdc, text, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE
         | DT_END_ELLIPSIS | DT_NOPREFIX);
   if (old)
      SelectObject(hdc, old);
}

/* Slider: a groove and a thumb */
static void cw_theme_paint_slider(HWND hwnd, HDC hdc)
{
   RECT rc, ch, th;
   GetClientRect(hwnd, &rc);
   FillRect(hdc, &rc, cw_theme_brush(COMPANION_COLOR_WINDOW));
   SendMessageW(hwnd, TBM_GETCHANNELRECT, 0, (LPARAM)&ch);
   SendMessageW(hwnd, TBM_GETTHUMBRECT, 0, (LPARAM)&th);
   FillRect(hdc, &ch, cw_theme_brush(COMPANION_COLOR_INPUT));
   FrameRect(hdc, &ch, cw_theme_brush(COMPANION_COLOR_BORDER));
   cw_theme_gradient(hdc, &th, cw_theme_shade(cw_theme_ref(COMPANION_COLOR_BUTTON_HOT), 20),
         cw_theme_ref(COMPANION_COLOR_BUTTON_HOT));
   FrameRect(hdc, &th, cw_theme_brush(IsWindowEnabled(hwnd)
            ? COMPANION_COLOR_HIGHLIGHT : COMPANION_COLOR_BORDER));
}

/* Status bar: its parts' text on the window colour */
static void cw_theme_paint_status(HWND hwnd, HDC hdc)
{
   RECT    rc, r;
   HFONT   font = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
   HFONT   old  = font ? (HFONT)SelectObject(hdc, font) : NULL;
   int     i, n = (int)SendMessageW(hwnd, SB_GETPARTS, 0, 0);
   GetClientRect(hwnd, &rc);
   FillRect(hdc, &rc, cw_theme_brush(COMPANION_COLOR_WINDOW));
   SetBkMode(hdc, TRANSPARENT);
   SetTextColor(hdc, cw_theme_ref(COMPANION_COLOR_TEXT));
   for (i = 0; i < n; i++)
   {
      wchar_t text[512];
      text[0] = 0;
      if (!SendMessageW(hwnd, SB_GETRECT, (WPARAM)i, (LPARAM)&r))
         continue;
      SendMessageW(hwnd, SB_GETTEXTW, (WPARAM)i, (LPARAM)text);
      r.left += 3;
      cw_theme_text_rect(hdc, text, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE
            | DT_END_ELLIPSIS | DT_NOPREFIX);
   }
   if (old)
      SelectObject(hdc, old);
}

static LRESULT CALLBACK cw_theme_paint_proc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam)
{
   WNDPROC orig;
   cw_theme_chain(hwnd, msg, &orig);
   if (!orig)
      return DefWindowProcW(hwnd, msg, wparam, lparam);
   if (cw_theme.dark)
   {
      if (msg == WM_ERASEBKGND)
         return 1;
      if (msg == WM_PAINT || msg == WM_PRINTCLIENT)
      {
         PAINTSTRUCT ps;
         HDC  hdc = msg == WM_PRINTCLIENT ? (HDC)wparam : BeginPaint(hwnd, &ps);
         char cls[32];
         GetClassNameA(hwnd, cls, sizeof(cls));
         if (string_is_equal_case_insensitive(cls, "ComboBox"))
            cw_theme_paint_combo(hwnd, hdc);
         else if (string_is_equal_case_insensitive(cls, "msctls_trackbar32"))
            cw_theme_paint_slider(hwnd, hdc);
         else
            cw_theme_paint_status(hwnd, hdc);
         if (msg == WM_PAINT)
            EndPaint(hwnd, &ps);
         return 0;
      }
      if (msg == WM_SETTEXT || msg == SB_SETTEXTW || msg == SB_SETTEXTA
            || msg == CB_SETCURSEL || msg == WM_ENABLE
            || msg == WM_SETFOCUS || msg == WM_KILLFOCUS
            || msg == TBM_SETPOS)
      {
         LRESULT r = CallWindowProcW(orig, hwnd, msg, wparam, lparam);
         InvalidateRect(hwnd, NULL, FALSE);
         return r;
      }
   }
   return CallWindowProcW(orig, hwnd, msg, wparam, lparam);
}

static void cw_theme_subclass(HWND hwnd, WNDPROC proc)
{
   WNDPROC prev;
   if (GetPropW(hwnd, CW_PROP_ORIG))
      return;
   prev = (WNDPROC)SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)proc);
   SetPropW(hwnd, CW_PROP_ORIG, (HANDLE)(UINT_PTR)prev);
}

/* One control (or one of our own windows' children) to the theme */
static void cw_theme_control(HWND hwnd)
{
   char cls[64];
   if (!GetClassNameA(hwnd, cls, sizeof(cls)))
      return;
   if (string_is_equal_case_insensitive(cls, "Button"))
      cw_theme_subclass(hwnd, cw_theme_button_proc);
   else if (string_is_equal_case_insensitive(cls, "SysTabControl32"))
      cw_theme_subclass(hwnd, cw_theme_tab_proc);
   else if (string_is_equal_case_insensitive(cls, "ComboBox")
         && (GetWindowLongW(hwnd, GWL_STYLE) & 3) == CBS_DROPDOWNLIST)
      cw_theme_subclass(hwnd, cw_theme_paint_proc);
   else if (string_is_equal_case_insensitive(cls, "msctls_trackbar32")
         || string_is_equal_case_insensitive(cls, "msctls_statusbar32"))
      cw_theme_subclass(hwnd, cw_theme_paint_proc);
   else if (string_is_equal_case_insensitive(cls, "Edit")
         || string_is_equal_case_insensitive(cls, "ComboBox")
         || string_is_equal_case_insensitive(cls, "ComboLBox"))
      cw_theme_visual_style(hwnd, L"DarkMode_CFD");
   else if (string_is_equal_case_insensitive(cls, "SysListView32"))
   {
      HWND header = (HWND)SendMessageW(hwnd, LVM_GETHEADER, 0, 0);
      cw_theme_visual_style(hwnd, L"DarkMode_Explorer");
      if (header)
         cw_theme_visual_style(header, L"DarkMode_ItemsView");
      SendMessageW(hwnd, LVM_SETBKCOLOR, 0, (LPARAM)cw_color(COLOR_WINDOW));
      SendMessageW(hwnd, LVM_SETTEXTBKCOLOR, 0, (LPARAM)cw_color(COLOR_WINDOW));
      SendMessageW(hwnd, LVM_SETTEXTCOLOR, 0, (LPARAM)cw_color(COLOR_WINDOWTEXT));
   }
   else if (string_is_equal_case_insensitive(cls, "msctls_updown32")
         || string_is_equal_case_insensitive(cls, "ScrollBar"))
      cw_theme_visual_style(hwnd, L"DarkMode_Explorer");
   else if (strncmp(cls, "RetroArchCompanion", 18) == 0)
   {
      /* ours: the background and the scroll bars of the scrolled ones */
      SetClassLongPtrW(hwnd, GCLP_HBRBACKGROUND, (LONG_PTR)cw_brush(COLOR_BTNFACE));
      if (GetWindowLongW(hwnd, GWL_STYLE) & (WS_VSCROLL | WS_HSCROLL))
         cw_theme_visual_style(hwnd, L"DarkMode_Explorer");
   }
   InvalidateRect(hwnd, NULL, TRUE);
}

static BOOL CALLBACK cw_theme_child_cb(HWND hwnd, LPARAM lparam)
{
   (void)lparam;
   cw_theme_control(hwnd);
   return TRUE;
}

static void cw_theme_top(HWND hwnd)
{
   BOOL dark = cw_theme.dark ? TRUE : FALSE;
   cw_theme_load();
   if (cw_theme.dwm_set_attribute)
   {
      /* 20 from Windows 10 2004, 19 before */
      if (cw_theme.dwm_set_attribute(hwnd, 20, &dark, sizeof(dark)) != S_OK)
         cw_theme.dwm_set_attribute(hwnd, 19, &dark, sizeof(dark));
   }
   cw_theme_control(hwnd);
   EnumChildWindows(hwnd, cw_theme_child_cb, 0);
   if (GetMenu(hwnd))
      DrawMenuBar(hwnd);
   RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME
         | RDW_ALLCHILDREN);
}

/* The companion's windows and what they own: not RetroArch's own
 * window or dialogs, which share the thread */
static BOOL CALLBACK cw_theme_top_cb(HWND hwnd, LPARAM lparam)
{
   HWND owner = GetWindow(hwnd, GW_OWNER);
   (void)lparam;
   if (     cw_theme_is_companion(hwnd)
         || (owner && cw_theme_is_companion(owner)))
      cw_theme_top(hwnd);
   return TRUE;
}

/* The theme the settings call for, applied to every window when it is
 * not what the windows have. @force: whether or not it changed. */
static void cw_theme_update(bool force)
{
   settings_t *settings = config_get_ptr();
   bool        dark;
   uint32_t    highlight;
   int         i;
   DWORD       c;
   HBRUSH      old[COMPANION_COLOR_COUNT];
   HPEN        old_pen;

   cw_theme_load();
   dark = companion_theme_is_dark(
         settings ? settings->uints.desktop_menu_theme : 0,
         cw_theme_system_dark());
   c         = GetSysColor(COLOR_HIGHLIGHT);
   highlight = ((c & 0xff) << 16) | (c & 0xff00) | ((c >> 16) & 0xff);
   if (cw_theme.rgb[COMPANION_COLOR_HIGHLIGHT]
         == companion_theme_color(COMPANION_COLOR_HIGHLIGHT, highlight)
         && dark == cw_theme.dark && cw_theme.brush[0] && !force)
      return;

   cw_theme.dark      = dark;
   cw_theme.highlight = highlight;
   for (i = 0; i < COMPANION_COLOR_COUNT; i++)
   {
      old[i]            = cw_theme.brush[i];
      cw_theme.rgb[i]   = companion_theme_color((enum companion_color)i, highlight);
      cw_theme.brush[i] = CreateSolidBrush(cw_theme_ref((enum companion_color)i));
   }
   old_pen           = cw_theme.text_pen;
   cw_theme.text_pen = CreatePen(PS_SOLID, 1,
         cw_theme_ref(COMPANION_COLOR_TEXT));
   if (cw_theme.set_app_mode)
      cw_theme.set_app_mode(dark ? 2 : 0); /* ForceDark, Default */
   if (cw_theme.flush_menu_themes)
      cw_theme.flush_menu_themes();
   EnumThreadWindows(GetCurrentThreadId(), cw_theme_top_cb, 0);
   /* The windows have the new brushes: the old can go */
   for (i = 0; i < COMPANION_COLOR_COUNT; i++)
      if (old[i])
         DeleteObject(old[i]);
   if (old_pen)
      DeleteObject(old_pen);
}

/* Every window and control, as it is made */
static void cw_theme_new_window(HWND hwnd)
{
   if (!cw_theme.dark || !hwnd)
      return;
   if (GetParent(hwnd))
      cw_theme_control(hwnd);
   else
      cw_theme_top(hwnd);
}

/* WM_CTLCOLOR* for what the controls ask their parent about */
static bool cw_theme_ctlcolor(UINT msg, WPARAM wparam, LPARAM lparam,
      LRESULT *res)
{
   HDC  hdc = (HDC)wparam;
   HWND ctl = (HWND)lparam;
   bool box = msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORLISTBOX
      || (msg == WM_CTLCOLORSTATIC && cw_theme_is_class(ctl, "Edit"));
   if (!cw_theme.dark)
      return false;
   switch (msg)
   {
      case WM_CTLCOLOREDIT:
      case WM_CTLCOLORLISTBOX:
      case WM_CTLCOLORSTATIC:
      case WM_CTLCOLORBTN:
         break;
      default:
         return false;
   }
   SetTextColor(hdc, cw_theme_ref(IsWindowEnabled(ctl)
            ? COMPANION_COLOR_TEXT : COMPANION_COLOR_DISABLED));
   SetBkColor(hdc, cw_theme_ref(box ? COMPANION_COLOR_INPUT
            : COMPANION_COLOR_WINDOW));
   *res = (LRESULT)cw_theme_brush(box ? COMPANION_COLOR_INPUT
         : COMPANION_COLOR_WINDOW);
   return true;
}

/* The menu bar the system draws in light colours: painted over, the
 * way the messages Windows 10 sends for it allow. */
static void cw_theme_menu_line(HWND hwnd)
{
   MENUBARINFO mbi;
   RECT        client, window, line;
   HDC         hdc;
   memset(&mbi, 0, sizeof(mbi));
   mbi.cbSize = sizeof(mbi);
   if (!GetMenuBarInfo(hwnd, OBJID_MENU, 0, &mbi))
      return;
   GetClientRect(hwnd, &client);
   MapWindowPoints(hwnd, NULL, (POINT*)&client, 2);
   GetWindowRect(hwnd, &window);
   OffsetRect(&client, -window.left, -window.top);
   line        = client;
   line.bottom = client.top;
   line.top--;
   if ((hdc = GetWindowDC(hwnd)))
   {
      FillRect(hdc, &line, cw_theme_brush(COMPANION_COLOR_WINDOW));
      ReleaseDC(hwnd, hdc);
   }
}

static bool cw_theme_menu_message(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam, LRESULT *res)
{
   if (!cw_theme.dark)
      return false;
   switch (msg)
   {
      case CW_UAH_DRAWMENU:
         {
            cw_uahmenu_t *um = (cw_uahmenu_t*)lparam;
            MENUBARINFO   mbi;
            RECT          bar, window;
            memset(&mbi, 0, sizeof(mbi));
            mbi.cbSize = sizeof(mbi);
            if (!um || !GetMenuBarInfo(hwnd, OBJID_MENU, 0, &mbi))
               return false;
            GetWindowRect(hwnd, &window);
            bar = mbi.rcBar;
            OffsetRect(&bar, -window.left, -window.top);
            FillRect(um->hdc, &bar, cw_theme_brush(COMPANION_COLOR_WINDOW));
            *res = 1;
            return true;
         }
      case CW_UAH_DRAWMENUITEM:
         {
            cw_uahdrawmenuitem_t *it = (cw_uahdrawmenuitem_t*)lparam;
            wchar_t  text[128];
            DWORD    flags = DT_CENTER | DT_SINGLELINE | DT_VCENTER;
            enum companion_color face = COMPANION_COLOR_WINDOW;
            if (!it)
               return false;
            text[0] = 0;
            GetMenuStringW(it->um.hmenu, (UINT)it->position, text,
                  sizeof(text) / sizeof(text[0]), MF_BYPOSITION);
            if (it->dis.itemState & (ODS_HOTLIGHT | ODS_SELECTED))
               face = COMPANION_COLOR_BUTTON_HOT;
            if (it->dis.itemState & ODS_NOACCEL)
               flags |= DT_HIDEPREFIX;
            FillRect(it->dis.hDC, &it->dis.rcItem, cw_theme_brush(face));
            SetBkMode(it->dis.hDC, TRANSPARENT);
            SetTextColor(it->dis.hDC, cw_theme_ref(
                     (it->dis.itemState & (ODS_GRAYED | ODS_DISABLED))
                     ? COMPANION_COLOR_DISABLED : COMPANION_COLOR_TEXT));
            DrawTextW(it->dis.hDC, text, -1, &it->dis.rcItem, flags);
            *res = 1;
            return true;
         }
      case WM_NCPAINT:
      case WM_NCACTIVATE:
         *res = DefWindowProcW(hwnd, msg, wparam, lparam);
         cw_theme_menu_line(hwnd);
         return true;
      default:
         break;
   }
   return false;
}

/* The glyphs of a dock strip, in the text colour of the theme */
static void cw_theme_strip(HDC hdc, const RECT *r)
{
   RECT edge = *r;
   cw_theme_gradient(hdc, r, RGB(90, 90, 90), RGB(65, 65, 65));
   edge.top = edge.bottom - 1;
   FillRect(hdc, &edge, cw_theme_brush(COMPANION_COLOR_BORDER));
}

static void cw_theme_glyph(HDC hdc, const RECT *r, bool close)
{
   int  m = (r->right - r->left) / 4;
   RECT g;
   HPEN old = (HPEN)SelectObject(hdc, cw_theme.text_pen
         ? (HGDIOBJ)cw_theme.text_pen : GetStockObject(WHITE_PEN));
   g.left = r->left + m; g.top = r->top + m;
   g.right = r->right - m; g.bottom = r->bottom - m;
   if (close)
   {
      MoveToEx(hdc, g.left, g.top, NULL);
      LineTo(hdc, g.right, g.bottom);
      MoveToEx(hdc, g.left, g.bottom - 1, NULL);
      LineTo(hdc, g.right, g.top - 1);
   }
   else
   {
      SelectObject(hdc, GetStockObject(NULL_BRUSH));
      Rectangle(hdc, g.left, g.top, g.right, g.bottom);
   }
   SelectObject(hdc, old);
}

#else /* LEGACY_WIN32 */

#define cw_color(index) GetSysColor(index)
#define cw_brush(index) GetSysColorBrush(index)
static void cw_theme_update(bool force) { (void)force; }
static void cw_theme_new_window(HWND hwnd) { (void)hwnd; }
static bool cw_is_dark(void) { return false; }
static void cw_theme_strip(HDC hdc, const RECT *r) { (void)hdc; (void)r; }
static bool cw_theme_menu_message(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam, LRESULT *res)
{
   (void)hwnd; (void)msg; (void)wparam; (void)lparam; (void)res;
   return false;
}
static void cw_theme_glyph(HDC hdc, const RECT *r, bool close)
{
   (void)hdc; (void)r; (void)close;
}

#endif

static LRESULT CALLBACK cw_def_window_proc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam)
{
#ifndef LEGACY_WIN32
   LRESULT res;
   if (msg >= WM_CTLCOLORMSGBOX && msg <= WM_CTLCOLORSTATIC
         && cw_theme_ctlcolor(msg, wparam, lparam, &res))
      return res;
#endif
   return CW_AW(DefWindowProcA, DefWindowProcW)(hwnd, msg, wparam, lparam);
}

static void cw_set_text(HWND hwnd, const char *utf8)
{
   cw_tchar  buf[CW_TEXT_STACK];
   cw_tchar *heap;
   CW_AW(SetWindowTextA, SetWindowTextW)(hwnd,
         cw_t_lend(utf8, buf, CW_TEXT_STACK, &heap));
   free(heap);
}

/* The window's text as UTF-8, into @cap bytes; its length */
static int cw_get_text(HWND hwnd, char *buf, int cap)
{
   cw_tchar  stack[CW_TEXT_STACK];
   int       n = CW_AW(GetWindowTextLengthA, GetWindowTextLengthW)(hwnd);
   cw_tchar *t = n < CW_TEXT_STACK ? stack
      : (cw_tchar*)calloc((size_t)n + 1, sizeof(cw_tchar));
   if (!buf || cap <= 0)
   {
      if (t != stack)
         free(t);
      return 0;
   }
   buf[0] = '\0';
   if (t)
   {
      t[0] = 0;
      CW_AW(GetWindowTextA, GetWindowTextW)(hwnd, t, n + 1);
      cw_u8_into(buf, (size_t)cap, t);
      if (t != stack)
         free(t);
   }
   return (int)strlen(buf);
}

/* A message whose lParam is a string */
static LRESULT cw_send_text(HWND hwnd, UINT msg, WPARAM wparam,
      const char *utf8)
{
   cw_tchar  buf[CW_TEXT_STACK];
   cw_tchar *heap;
   LRESULT   r = CwSendMessage(hwnd, cw_msg(msg), wparam,
         (LPARAM)cw_t_lend(utf8, buf, CW_TEXT_STACK, &heap));
   free(heap);
   return r;
}

/* A list view item message, @it built with UTF-8 text */
static LRESULT cw_lv_item(HWND lv, UINT msg, WPARAM wparam,
      const LVITEMA *it)
{
   LRESULT   r;
   cw_tchar  buf[CW_TEXT_STACK];
   cw_tchar *heap = NULL;
#ifdef LEGACY_WIN32
   LVITEMA a  = *it;
   if ((a.mask & LVIF_TEXT) && a.pszText && a.pszText != LPSTR_TEXTCALLBACKA)
      a.pszText = (LPSTR)cw_t_lend(a.pszText, buf, CW_TEXT_STACK, &heap);
   r = SendMessageA(lv, msg, wparam, (LPARAM)&a);
#else
   LVITEMW  w;
   memcpy(&w, it, sizeof(w) < sizeof(*it) ? sizeof(w) : sizeof(*it));
   if (it->mask & LVIF_TEXT)
   {
      if (it->pszText == LPSTR_TEXTCALLBACKA)
         w.pszText = LPSTR_TEXTCALLBACKW;
      else if (it->pszText)
         w.pszText = (LPWSTR)cw_t_lend(it->pszText, buf, CW_TEXT_STACK,
               &heap);
   }
   r = SendMessageW(lv, cw_msg(msg), wparam, (LPARAM)&w);
#endif
   free(heap);
   return r;
}

/* A list view column message, @c built with UTF-8 text */
static LRESULT cw_lv_column(HWND lv, UINT msg, WPARAM wparam,
      const LVCOLUMNA *c)
{
#ifdef LEGACY_WIN32
   LRESULT  r;
   LVCOLUMNA a = *c;
   char    *t  = NULL;
   if ((a.mask & LVCF_TEXT) && a.pszText)
      a.pszText = t = utf8_to_local_string_alloc(a.pszText);
   r = SendMessageA(lv, msg, wparam, (LPARAM)&a);
   free(t);
   return r;
#else
   LRESULT   r;
   LVCOLUMNW w;
   wchar_t  *t = NULL;
   memcpy(&w, c, sizeof(w) < sizeof(*c) ? sizeof(w) : sizeof(*c));
   if ((c->mask & LVCF_TEXT) && c->pszText)
      w.pszText = t = utf8_to_utf16_string_alloc(c->pszText);
   r = SendMessageW(lv, cw_msg(msg), wparam, (LPARAM)&w);
   free(t);
   return r;
#endif
}

/* A tab control item message, @ti built with UTF-8 text */
static LRESULT cw_tab_item(HWND tab, UINT msg, WPARAM wparam,
      const TCITEMA *ti)
{
#ifdef LEGACY_WIN32
   LRESULT r;
   TCITEMA a = *ti;
   char   *t = NULL;
   if ((a.mask & TCIF_TEXT) && a.pszText)
      a.pszText = t = utf8_to_local_string_alloc(a.pszText);
   r = SendMessageA(tab, msg, wparam, (LPARAM)&a);
   free(t);
   return r;
#else
   LRESULT  r;
   TCITEMW  w;
   wchar_t *t = NULL;
   memcpy(&w, ti, sizeof(w) < sizeof(*ti) ? sizeof(w) : sizeof(*ti));
   if ((ti->mask & TCIF_TEXT) && ti->pszText)
      w.pszText = t = utf8_to_utf16_string_alloc(ti->pszText);
   r = SendMessageW(tab, cw_msg(msg), wparam, (LPARAM)&w);
   free(t);
   return r;
#endif
}

static BOOL cw_append_menu(HMENU menu, UINT flags, UINT_PTR id,
      const char *utf8)
{
   BOOL      ok;
   cw_tchar *t;
   if (flags & (MF_SEPARATOR | MF_BITMAP | MF_OWNERDRAW))
      return CW_AW(AppendMenuA, AppendMenuW)(menu, flags, id, NULL);
   t  = cw_t(utf8);
   ok = CW_AW(AppendMenuA, AppendMenuW)(menu, flags, id, t);
   free(t);
   return ok;
}

static int cw_message_box(HWND hwnd, const char *text,
      const char *caption, UINT type)
{
   int       r;
   cw_tchar *t = cw_t(text);
   cw_tchar *c = cw_t(caption);
   r = CW_AW(MessageBoxA, MessageBoxW)(hwnd, t, c, type);
   free(t);
   free(c);
   return r;
}

static int cw_draw_text(HDC hdc, const char *utf8, int len, RECT *rc,
      UINT format)
{
   int       r;
   char     *cut = NULL;
   cw_tchar *t;
   if (len >= 0)
   {
      if ((cut = (char*)malloc((size_t)len + 1)))
      {
         memcpy(cut, utf8, (size_t)len);
         cut[len] = '\0';
      }
      utf8 = cut;
   }
   t = cw_t(utf8);
   r = CW_AW(DrawTextA, DrawTextW)(hdc, t, -1, rc, format);
   free(t);
   free(cut);
   return r;
}

/* GetOpenFileName with a UTF-8 result in @out (@cap bytes): one full
 * path, or with OFN_ALLOWMULTISELECT the directory and then each file,
 * each NUL-terminated and the list ended by an empty one. @filter is
 * ASCII, its pairs NUL-separated and the list ending in two NULs. */
/* @dir may be @out: it is read before anything is written there */
static bool cw_open_file(HWND owner, const char *filter, const char *title,
      const char *dir, bool save, DWORD flags, char *out, size_t cap)
{
#ifdef LEGACY_WIN32
   OPENFILENAMEA ofn;
   bool          ok;
   char         *t = utf8_to_local_string_alloc(title ? title : "");
   char         *d = (dir && *dir) ? utf8_to_local_string_alloc(dir) : NULL;
   memset(&ofn, 0, sizeof(ofn));
   ofn.lStructSize     = sizeof(ofn);
   ofn.hwndOwner       = owner;
   ofn.lpstrFilter     = filter;
   ofn.lpstrFile       = out;
   ofn.nMaxFile        = (DWORD)cap;
   ofn.lpstrTitle      = t;
   ofn.lpstrInitialDir = d;
   ofn.Flags           = flags;
   out[0]              = '\0';
   ok                  = (save ? GetSaveFileNameA(&ofn)
         : GetOpenFileNameA(&ofn)) && out[0];
   free(t);
   free(d);
   if (ok)
   {
      /* The names are in the local code page; the core wants UTF-8 */
      char  *conv = (char*)calloc(1, cap);
      size_t o    = 0;
      const char *p = out;
      if (!conv)
         return false;
      while (*p && o + 1 < cap)
      {
         char *u = local_to_utf8_string_alloc(p);
         if (u)
         {
            size_t n = strlen(u);
            if (o + n + 2 > cap)
            {
               free(u);
               break;
            }
            memcpy(conv + o, u, n + 1);
            o += n + 1;
            free(u);
         }
         p += strlen(p) + 1;
      }
      memcpy(out, conv, cap);
      free(conv);
   }
   return ok;
#else
   OPENFILENAMEW ofn;
   bool          ok;
   size_t        flen = 0;
   wchar_t      *wf   = NULL;
   wchar_t      *wt   = utf8_to_utf16_string_alloc(title ? title : "");
   wchar_t      *wd   = (dir && *dir) ? utf8_to_utf16_string_alloc(dir) : NULL;
   wchar_t      *buf  = (wchar_t*)calloc(cap, sizeof(wchar_t));
   if (!buf)
   {
      free(wt);
      free(wd);
      return false;
   }
   /* The filter's length, both NULs at its end included */
   while (filter[flen] || filter[flen + 1])
      flen++;
   flen += 2;
   if ((wf = (wchar_t*)calloc(flen, sizeof(wchar_t))))
      MultiByteToWideChar(CP_UTF8, 0, filter, (int)flen, wf, (int)flen);
   memset(&ofn, 0, sizeof(ofn));
   ofn.lStructSize = sizeof(ofn);
   ofn.hwndOwner   = owner;
   ofn.lpstrFilter = wf;
   ofn.lpstrFile   = buf;
   ofn.nMaxFile    = (DWORD)cap;
   ofn.lpstrTitle      = wt;
   ofn.lpstrInitialDir = wd;
   ofn.Flags           = flags;
   out[0]              = '\0';
   ok                  = (save ? GetSaveFileNameW(&ofn)
         : GetOpenFileNameW(&ofn)) && buf[0];
   if (ok)
   {
      size_t o = 0;
      const wchar_t *p = buf;
      while (*p)
      {
         int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, out + o,
               (int)(cap - o - 1), NULL, NULL);
         if (n <= 0)
            break;
         o += (size_t)n;
         p += wcslen(p) + 1;
      }
      out[o < cap ? o : cap - 1] = '\0';
   }
   free(buf);
   free(wf);
   free(wt);
   free(wd);
   return ok && out[0];
#endif
}

/* The folder picker; the chosen directory as UTF-8 in @out */
static bool cw_pick_folder(HWND owner, const char *title, char *out,
      size_t cap)
{
   bool         ok = false;
   LPITEMIDLIST pidl;
#ifdef LEGACY_WIN32
   BROWSEINFOA bi;
   char        dir[MAX_PATH];
   char       *t = utf8_to_local_string_alloc(title ? title : "");
   bi.hwndOwner      = owner;
   bi.lpszTitle      = t;
   bi.ulFlags        = BIF_RETURNONLYFSDIRS;
   bi.pidlRoot       = NULL;
   bi.pszDisplayName = NULL;
   bi.lpfn           = NULL;
   bi.lParam         = 0;
   bi.iImage         = 0;
   pidl         = SHBrowseForFolderA(&bi);
   free(t);
   if (!pidl)
      return false;
   dir[0] = '\0';
   if (SHGetPathFromIDListA(pidl, dir) && dir[0])
   {
      char *u = local_to_utf8_string_alloc(dir);
      if (u)
      {
         strlcpy(out, u, cap);
         free(u);
         ok = true;
      }
   }
#else
   BROWSEINFOW bi;
   wchar_t     dir[MAX_PATH];
   wchar_t    *t = utf8_to_utf16_string_alloc(title ? title : "");
   bi.hwndOwner      = owner;
   bi.lpszTitle      = t;
   bi.ulFlags        = BIF_RETURNONLYFSDIRS;
   bi.pidlRoot       = NULL;
   bi.pszDisplayName = NULL;
   bi.lpfn           = NULL;
   bi.lParam         = 0;
   bi.iImage         = 0;
   pidl         = SHBrowseForFolderW(&bi);
   free(t);
   if (!pidl)
      return false;
   dir[0] = 0;
   if (SHGetPathFromIDListW(pidl, dir) && dir[0])
   {
      cw_u8_into(out, cap, dir);
      ok = out[0] != '\0';
   }
#endif
   CoTaskMemFree(pidl);
   return ok;
}

/* The number of files dropped, or file @i's path as UTF-8 in @out */
static UINT cw_drop_count(HDROP drop)
{
   return CW_AW(DragQueryFileA, DragQueryFileW)(drop, 0xFFFFFFFF, NULL, 0);
}

static void cw_drop_path(HDROP drop, UINT i, char *out, size_t cap)
{
   UINT      n = CW_AW(DragQueryFileA, DragQueryFileW)(drop, i, NULL, 0);
   cw_tchar *t = (cw_tchar*)calloc((size_t)n + 1, sizeof(cw_tchar));
   out[0] = '\0';
   if (!t)
      return;
   CW_AW(DragQueryFileA, DragQueryFileW)(drop, i, t, n + 1);
   cw_u8_into(out, cap, t);
   free(t);
}

/* The system image list index for @path's icon, or 0 */
static int cw_file_icon(const char *path, DWORD attrs, UINT flags)
{
   int       icon = 0;
   cw_tchar *t    = cw_t(path);
   CW_AW(SHFILEINFOA, SHFILEINFOW) sfi;
   memset(&sfi, 0, sizeof(sfi));
   if (t && CW_AW(SHGetFileInfoA, SHGetFileInfoW)(t, attrs, &sfi,
            sizeof(sfi), flags))
      icon = sfi.iIcon;
   free(t);
   return icon;
}

#ifndef IDI_ICON
#define IDI_ICON 1
#endif

/* MSVC 6 headers predate UINT_PTR. */
#if defined(_MSC_VER) && _MSC_VER <= 1200
#define UINT_PTR_COMPAT UINT
#else
#define UINT_PTR_COMPAT UINT_PTR
#endif

#define COMPANION_WIN32_CLASS      "RetroArchCompanion"
#define COMPANION_WIN32_CORES_CLASS "RetroArchCompanionCores"
#define COMPANION_WIN32_FLOAT_CLASS "RetroArchCompanionDock"
/* The Load Core picker: its button strip, and the size it never opens
 * below (logical px; the same floor as the Qt and Cocoa pickers). */
#define COMPANION_WIN32_CORES_STRIP 34
#define COMPANION_WIN32_CORES_MIN_W 420
#define COMPANION_WIN32_CORES_MIN_H 400
#define COMPANION_WIN32_OPTS_CLASS  "RetroArchCompanionCoreOptions"
#define COMPANION_WIN32_OPTS_BODY_CLASS "RetroArchCompanionCoreOptionsBody"
#define COMPANION_WIN32_CTL_CLASS  "RetroArchCompanionControls"
#define COMPANION_WIN32_CTL_BODY_CLASS "RetroArchCompanionControlsBody"
/* Most option rows its window lays out */
#define CW_OPTS_ROW_MAX            16000
/* Controls: the most input rows, and settings of the settings page */
#define CW_CTL_ROW_MAX             4000
#define CW_CTL_SETTINGS_MAX        (3 * COMPANION_CONTROLS_SETTINGS_MAX)
#define CW_SHP_TOP_MAX             5   /* the shader settings, the last the simulated resolution */
#define CW_SHP_PASS_MAX            64
#define CW_SHP_PARAM_MAX           7000
#define COMPANION_WIN32_SHP_CLASS   "RetroArchCompanionShaderParams"
#define COMPANION_WIN32_SHP_BODY_CLASS "RetroArchCompanionShaderParamsBody"
#define COMPANION_WIN32_CHT_CLASS   "RetroArchCompanionCheats"
#define COMPANION_WIN32_CHTED_CLASS "RetroArchCompanionCheatEdit"
#define COMPANION_WIN32_SET_CLASS   "RetroArchCompanionOptions"
#define COMPANION_WIN32_SC_CLASS    "RetroArchCompanionShortcuts"
#define COMPANION_WIN32_TITLE      "RetroArch"
/* Startup window size, matching the Qt companion, clamped to the work
 * area with a floor so it stays usable on sub-720p displays (a 640x480
 * or 800x600 CRT on the 9x baseline included). */
#define COMPANION_WIN32_INIT_W     1280
#define COMPANION_WIN32_INIT_H     720
#define COMPANION_WIN32_ITER_US    2000
#define COMPANION_WIN32_PANE_MIN   100
#define COMPANION_WIN32_SPLIT_W    5     /* draggable gap between panes */
#define COMPANION_WIN32_MIN_W      480
#define COMPANION_WIN32_MIN_H      320
#define COMPANION_WIN32_LOG_H      120   /* log pane height when shown */
#define COMPANION_WIN32_INFO_W     280   /* core-info pane width when shown */
#define COMPANION_WIN32_SEARCH_H   24    /* search strip above the entries */
#define COMPANION_WIN32_LABEL_H    18    /* section caption ("Search", "Core"...) */
#define COMPANION_WIN32_TAB_H      24    /* Playlists / File Browser tab strip */
#define COMPANION_WIN32_CTRL_H     24    /* combo / button row */
#define COMPANION_WIN32_FOOTER_H   28    /* "N items" + View combo under the list */
#define COMPANION_WIN32_PL_ICON    32    /* playlist icon; sets the row height, as Qt's */
#define COMPANION_WIN32_DOCS_URL   "https://docs.libretro.com/"

/* Every size above is in 96-dpi logical pixels, as Qt's are; Qt renders
 * them at the monitor's DPI, so at 200% its 1280x720 window fills a
 * 2560x1440 screen. Scale ours the same way or the companion comes up
 * half the size with a font that does not fit its rows. */
#define CW_S(w, x) MulDiv((x), (w)->dpi, 96)

#define COMPANION_WIN32_THUMB      128   /* icon-view thumbnail edge, px */
/* Icon view: one thumbnail decoded per frame from the iterate hook, so a
 * playlist of any size never costs more than one file decode per frame. */
/* The log edit is trimmed from the front when it passes this, in one
 * cut, so appends stay O(line) instead of the control's O(text). */
#define COMPANION_WIN32_LOG_MAX    (256 * 1024)

/* Control / command IDs. Kept clear of the ID_M_* range in ui_win32.h. */
#include "ui_win32_companion_ids.h"

/* Pre-Win98 SDKs lack these; the messages themselves date from 95. */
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
#include "../companion/companion_dock.h"

typedef struct ui_companion_win32_wimp
{
   companion_core_t *core;
   HWND hwnd;
   HWND playlists;   /* LISTBOX  */
   HWND entries;     /* SysListView32, report view */
   HWND status;      /* msctls_statusbar32 */
   HWND log;         /* read-only multiline EDIT (the Log pane) */
   HWND info;        /* core information: SysListView32 key / value */
   HWND search;      /* EDIT above the entries; substring filter */
   char filter[128]; /* lower-cased search text, "" = show all */
   HWND clear_btn;
   HWND tabs;
   HWND core_combo, core_info_btn, run_btn, stop_btn;
   WNDPROC search_proc;    /* the EDIT's original procedure */
   HWND items_label, view_label, view_combo;
   HFONT font;              /* the system message font at this DPI */
   int dpi;                 /* LOGPIXELSX; all layout sizes scale by it */
   int text_h;              /* font height in px, drives row heights */
   HIMAGELIST pl_icons;     /* folder icon for the playlist list */
   HWND zoom_label, zoom, thumb_combo;
   int thumb_px;            /* icon-view thumbnail edge in px, from zoom */
   int icon_cx, icon_cy;    /* icon spacing last given to the control  */
   /* The four thumbnail panes (Boxart, Title Screen, Screenshot, Logo:
    * companion_dock_id order): each a STATIC (SS_BITMAP) showing the
    * selected entry's image of its type. Frames of an animation are
    * copied into the pane's own DIB section rather than creating and
    * destroying a GDI object per frame. */
   struct
   {
      HWND ctl;
      HBITMAP bmp;
      void *bits;       /* the DIB's pixels */
      unsigned dims;    /* its size */
      long entry;       /* entry index shown, -1 = none, -2 = refresh */
      bool recheck;     /* a notice: shown again only if @path changed */
      char path[PATH_MAX_LENGTH]; /* the file shown */
   } thumb_pane[4];
   /* The docks: the shared model, its geometry for the current client
    * size, the metrics it was laid out with, a floating pane's own
    * window, the side a floating pane came from, and the drag in
    * progress (a gap being moved or a strip being dragged, with the
    * drop it would make). */
   companion_dock_layout_t dock;
   companion_dock_layout_t dock_scratch; /* the copy scaled for the rows */
   companion_dock_geometry_t geom;
   companion_dock_metrics_t dm;
   companion_dock_drop_t drop;
   HWND floats[COMPANION_DOCK_COUNT];
   HMENU closed_docks_menu;   /* View > Closed Docks, filled as it opens */
   int last_side[COMPANION_DOCK_COUNT];
   POINT drag_start;
   int drag_gap;
   int drag_pane;
   bool drag_moved;
   bool drop_valid;
   bool float_class_registered;
   /* Scratch for cw_core_combo_fill: the launch options of an entry
    * (some kilobytes of names and paths, kept off the stack). */
   companion_launch_option_t combo_opts[6];
   /* Core the info pane currently describes; the pane follows the
    * running core from the iterate hook (only the shader commands are
    * forwarded to companions, so a load/unload is not an event here). */
   char info_core[PATH_MAX_LENGTH];
   /* Files browser: the entries list shows the filesystem instead of the
    * selected playlist; a directory descends, a file loads. */
   bool browse_mode;
   /* Icon (grid) view: thumbnails in a 32-bit image list, index 0 the
    * placeholder; pending items decode one per frame while the view
    * is showing. */
   HWND br_up, br_start, br_downloads; /* file-browser buttons (browse mode) */
   HIMAGELIST hdr_arrows;  /* header sort arrows: 0 up, 1 down (pre-v6 comctl32) */
   HIMAGELIST sys_small;   /* the shell's small image list, for browse rows */
   /* Per browse row: the shell icon index, resolved once by attributes
    * (no disk); size / type / date come from the core, gathered with the
    * listing off the UI thread. */
   int *browse_icon;
   HIMAGELIST thumbs;
   /* The entry list is a virtual (LVS_OWNERDATA) list view: the control
    * asks for each row's text and image as it draws (LVN_GETDISPINFO),
    * so populating it costs one LVM_SETITEMCOUNT however large the
    * playlist. Thumbnails come from the shared engine (see the
    * "Thumbnails" section). */
   size_t *rows;           /* visible row -> entry (or browse) index */
   size_t row_count;
   int *thumb_idx;         /* per row: 0 unknown, -1 requested, -2 none, >0 image */
   unsigned gen;           /* bumped per rebuild; in a request's tag */
   companion_thumbs_t *thumbs_engine;
   size_t vis_first, vis_last; /* visible rows last frame */
   /* Image-list slots (recycled ring) holding what is on / near screen;
    * the engine holds the real cache. */
   size_t *slot_row;
   size_t slot_cap, slot_used, slot_next;
   int slots_edge;
   const char *slots_subdir;
   bool icon_view;
   /* Which repository subdirectory the icon view and boxart pane show;
    * from desktop_menu_thumbnail_type, boxart default. */
   const char *thumb_subdir;
   bool started;   /* initial_playlist applied once after the first list */
   /* Load Core window (non-modal: a DialogBox would run its own loop). */
   HWND cores_hwnd;
   HWND cores_status;  /* its status bar */
   HWND opts_hwnd, opts_body, opts_tips; /* Core Options (Qt's dialog) */
   WNDPROC opts_combo_proc;            /* the drop-downs' original procedure */
   uint32_t opts_extras;               /* companion_core_option_extras() at the last layout */
   unsigned opts_serial;               /* the option layout it shows */
   int opts_scroll, opts_height;       /* body offset and height, px */
   bool opts_built;
   /* Controls (Qt's Controls dialog): the shared state, and the window's */
   HWND ctl_hwnd, ctl_body, ctl_tips;
   companion_controls_t ctl;
   HFONT ctl_bold;
   int ctl_scroll, ctl_height;         /* body offset and height, px */
   int ctl_detect_id;                  /* the bind button waiting for a press */
   bool ctl_built, ctl_syncing;
   rarch_setting_t *ctl_adc;           /* the Analog to Digital Type setting */
   rarch_setting_t *ctl_settings[CW_CTL_SETTINGS_MAX];
   size_t ctl_nsettings;
   /* Shader Options (Qt's Shader dialog) */
   HWND shp_hwnd, shp_body;
   HFONT shp_bold;
   int shp_scroll, shp_height;         /* body offset and height, px */
   bool shp_built, shp_syncing;
   uint32_t shp_structure;             /* companion_core_shader_structure() at the last layout */
   rarch_setting_t *shp_top[CW_SHP_TOP_MAX];
   RECT shp_group[CW_SHP_PASS_MAX];    /* each pass's box in the body, empty if not shown */
   /* Cheats: the list is virtual over the cheats the filter lets
    * through (cht_shown); the search page has a list of its own over
    * the matches; the editor is the window of one cheat's fields */
   HWND cht_hwnd, cht_list, cht_matches, cht_editor;
   unsigned *cht_shown;
   size_t cht_shown_n;
   companion_cheats_match_t *cht_match;
   size_t cht_match_n;
   size_t cht_edit_idx;
   int cht_drag, cht_drag_over;  /* a row being dragged, and where over */
   bool cht_search_page;
   float quick_menu_opacity;
   unsigned theme_seen; /* desktop_menu_theme last applied */
   HHOOK cycle_hook; /* WH_KEYBOARD, this thread's: the cycle's hotkey */
   HWND set_hwnd, set_list, set_edit;  /* Options (Qt's View > Options) */
   HWND sc_hwnd, sc_list, sc_edit, sc_help; /* Controller Shortcuts */
   HWND cores_list;
   bool cores_class_registered;
   /* When the Load Core window was opened to run a specific content
    * item (Run on an entry with no core), the content to launch with
    * the picked core; empty when it is a plain "load a core" request. */
   char cores_content[PATH_MAX_LENGTH];
   /* The Core combo's last real pick, put back when the Load Core
    * window the "Load Core..." item opened goes away (Qt's
    * last_launch_with_index); -1 = none. */
   int combo_last;
   /* Playlist a context menu was opened on (a list box does not move
    * its selection on right-click); (size_t)-1 = use the selection. */
   size_t ctx_playlist;
   /* The Shortcuts pane: a BUTTON per built-in shortcut (NULL when
    * removed or not offered here), in the strip's order; the tooltip
    * window that names them; the button a context menu is for. */
   HWND scut_btn[COMPANION_SHORTCUT_COUNT];
   HBITMAP scut_bmp[COMPANION_SHORTCUT_COUNT];
   unsigned char scut_order[COMPANION_SHORTCUT_COUNT];
   HWND scut_tips;
   int scut_menu;
   bool class_registered;
} ui_companion_win32_wimp_t;

/* One driver instance; the WNDPROC needs to find it. */
static ui_companion_win32_wimp_t *g_win32_wimp = NULL;

/* --- Presentation helpers -------------------------------------------- */

static void cw_status_set(ui_companion_win32_wimp_t *w, const char *msg)
{
   if (w && w->status)
      cw_send_text(w->status, SB_SETTEXTA, 0, (msg ? msg : ""));
}

/* Case-insensitive substring test against the current filter; empty
 * filter matches everything. */
static bool cw_filter_match(ui_companion_win32_wimp_t *w, const char *s)
{
   char low[PATH_MAX_LENGTH];
   size_t i;
   if (!w->filter[0])
      return true;
   if (!s)
      return false;
   for (i = 0; s[i] && i < sizeof(low) - 1; i++)
      low[i] = (char)tolower((unsigned char)s[i]);
   low[i] = '\0';
   return strstr(low, w->filter) != NULL;
}

static HBITMAP cw_boxart_scale(const struct texture_image *img,
      int maxw, int maxh, uint32_t bg);
static uint32_t cw_sys_color_argb(int index);
static const char *cw_combo_core_path(ui_companion_win32_wimp_t *w);
static void cw_status_default(ui_companion_win32_wimp_t *w);

static void cw_playlists_rebuild(ui_companion_win32_wimp_t *w)
{
   size_t i, n;
   if (!w || !w->playlists)
      return;

   SendMessageA(w->playlists, LVM_DELETEALLITEMS, 0, 0);
   SendMessageA(w->playlists, WM_SETREDRAW, FALSE, 0);
   /* Drop last time's asset icons; index 0 (the shell folder) stays. */
   if (w->pl_icons)
      while (ImageList_GetImageCount(w->pl_icons) > 1)
         ImageList_Remove(w->pl_icons, 1);
   n = companion_core_playlist_count(w->core);
   for (i = 0; i < n; i++)
   {
      LVITEMA item;
      char icon[PATH_MAX_LENGTH];
      const char *name = companion_core_playlist_name(w->core, i);
      int img          = 0;

      /* Qt's per-system XMB dot-art icon, when the asset exists. */
      if (w->pl_icons && companion_core_playlist_icon_path(w->core, i,
               icon, sizeof(icon)))
      {
         struct texture_image ti;
         memset(&ti, 0, sizeof(ti));
         if (image_texture_load(&ti, icon))
         {
            HBITMAP bmp = cw_boxart_scale(&ti,
                  CW_S(w, COMPANION_WIN32_PL_ICON),
                  CW_S(w, COMPANION_WIN32_PL_ICON),
                  cw_sys_color_argb(COLOR_WINDOW));
            image_texture_free(&ti);
            if (bmp)
            {
               int idx = ImageList_Add(w->pl_icons, bmp, NULL);
               DeleteObject(bmp);
               if (idx > 0)
                  img = idx;
            }
         }
      }

      memset(&item, 0, sizeof(item));
      item.mask    = LVIF_TEXT | LVIF_IMAGE;
      item.iItem   = (int)i;
      item.iImage  = img;
      item.pszText = (LPSTR)(name ? name : "");
      cw_lv_item(w->playlists, LVM_INSERTITEMA, 0, &item);
   }
   SendMessageA(w->playlists, WM_SETREDRAW, TRUE, 0);
   /* One column, sized to the pane. */
   SendMessageA(w->playlists, LVM_SETCOLUMNWIDTH, 0, LVSCW_AUTOSIZE_USEHEADER);
}

/* --- Icon view thumbnails ---------------------------------------------- */

/* A 32-bit BGRA DIB of @dims from @bits (ARGB8888 as image_texture
 * decodes when supports_rgba is false - the Windows byte order). */
static HBITMAP cw_dib_from_argb(const uint32_t *bits, unsigned dims)
{
   BITMAPINFO bmi;
   void *dst = NULL;
   HBITMAP bmp;

   bmi.bmiHeader.biSize          = sizeof(BITMAPINFOHEADER);
   bmi.bmiHeader.biWidth         = (LONG)VIDEO_SCALE_W(dims);
   bmi.bmiHeader.biHeight        = -(LONG)VIDEO_SCALE_H(dims); /* top-down */
   bmi.bmiHeader.biPlanes      = 1;
   bmi.bmiHeader.biBitCount      = 32;
   bmi.bmiHeader.biCompression   = BI_RGB;
   bmi.bmiHeader.biSizeImage     = 0;
   bmi.bmiHeader.biXPelsPerMeter = 0;
   bmi.bmiHeader.biYPelsPerMeter = 0;
   bmi.bmiHeader.biClrUsed       = 0;
   bmi.bmiHeader.biClrImportant  = 0;
   bmi.bmiColors[0].rgbBlue      = 0;
   bmi.bmiColors[0].rgbGreen     = 0;
   bmi.bmiColors[0].rgbRed       = 0;
   bmi.bmiColors[0].rgbReserved  = 0;

   bmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &dst, NULL, 0);
   if (bmp && dst)
      memcpy(dst, bits,
            (size_t)VIDEO_SCALE_W(dims) * VIDEO_SCALE_H(dims) * 4);
   return bmp;
}

/* Letterbox @img into a square of THUMB px, nearest-neighbour: cheap,
 * and thumbnails are viewed at that size. */
/* Icon-view thumbnail edge for a zoom of 0..100: 64..320 logical px,
 * scaled to the display, like Qt's zoom slider range. */
static int cw_thumb_edge(ui_companion_win32_wimp_t *w)
{
   unsigned z = companion_core_pref_icon_view_zoom(w->core);
   return CW_S(w, 64 + (int)(z * 256 / 100));
}

/* Icon-view cell spacing for the current thumbnail edge: the thumbnail
 * plus room for a two-line label, like Qt's grid cells. */
static void cw_icon_spacing_apply(ui_companion_win32_wimp_t *w)
{
   int T  = cw_thumb_edge(w);
   int cx = T + CW_S(w, 24);
   int cy = T + CW_S(w, 40);
   w->thumb_px = T;
   /* LVM_SETICONSPACING makes the control re-lay-out every item, and
    * this is reached on every list change. Same edge and DPI, same
    * spacing: nothing to tell it. */
   if (cx == w->icon_cx && cy == w->icon_cy)
      return;
   w->icon_cx = cx;
   w->icon_cy = cy;
   SendMessageA(w->entries, LVM_SETICONSPACING, 0, MAKELPARAM(cx, cy));
}

/* Invalidate the icon-view cell of @row if any of it is on screen.
 * Same grid arithmetic as cw_visible_rows(); LVM_REDRAWITEMS would
 * ask the control for the rect instead, which in icon view on a
 * virtual list is a layout pass, and it does so even for rows well
 * off screen - which most delivered thumbnails are, since two screens
 * either side are prefetched. */
static void cw_cell_invalidate(ui_companion_win32_wimp_t *w, size_t row)
{
   RECT client, rc;
   POINT origin;
   int cols;
   if (!w->entries || w->icon_cx <= 0 || w->icon_cy <= 0)
      return;
   GetClientRect(w->entries, &client);
   origin.x = origin.y = 0;
   SendMessageA(w->entries, LVM_GETORIGIN, 0, (LPARAM)&origin);
   cols = (client.right - client.left) / w->icon_cx;
   if (cols < 1)
      cols = 1;
   rc.left   = (LONG)(row % (size_t)cols) * w->icon_cx - origin.x - 8;
   rc.top    = (LONG)(row / (size_t)cols) * w->icon_cy - origin.y - 8;
   rc.right  = rc.left + w->icon_cx + 16;
   rc.bottom = rc.top  + w->icon_cy + 16;
   if (rc.bottom < client.top || rc.top > client.bottom)
      return;
   InvalidateRect(w->entries, &rc, FALSE);
}

static uint32_t cw_sys_color_argb(int index)
{
   DWORD c = cw_color(index); /* 0x00BBGGRR */
   return 0xff000000u | ((c & 0xff) << 16) | (c & 0xff00) | ((c >> 16) & 0xff);
}

/* New image list for the current entry list: placeholder at 0, every
 * item pointed at it, decoding restarted from the top. */
/* --- Thumbnails: the shared engine, driven the way Qt drives it -------- */
/* The engine (ui/companion/companion_thumbs) decodes on threads and
 * caches by (path, edge). This backend's whole job:
 *   - once per frame, work out which rows the list view has on screen
 *     (from its own item rects; positions are monotonic in row order,
 *     so a binary search finds the first visible row) and request those
 *     urgently, plus a prefetch band of the next screen at low priority
 *     - the same "visible indexes" model as the Qt companion, and never
 *     a request per LVN_GETDISPINFO, which comctl32 fires for every one
 *     of a virtual icon view's items while laying it out
 *   - poll the engine once per frame and blit finished pixels into a
 *     recycled image-list slot, redrawing that row
 *   - LVN_GETDISPINFO only reads the row's slot.
 * thumb_idx per row: 0 unknown, -1 requested, -2 no thumbnail file,
 * > 0 image-list index. A row's tag carries (row, rebuild generation)
 * so a result for a list that has since changed is ignored. */

static void cw_thumbs_reset(ui_companion_win32_wimp_t *w, size_t count)
{
   HBITMAP placeholder;
   uint32_t *bits;
   const int T = cw_thumb_edge(w);

   w->thumb_px = T;
   if (w->icon_view)
      cw_icon_spacing_apply(w);

   /* Drop what was queued for the old list; the engine's cache stays. */
   if (w->thumbs_engine)
      companion_thumbs_cancel(w->thumbs_engine);
   w->gen++;
   if (w->thumb_idx)
      memset(w->thumb_idx, 0, w->row_count * sizeof(*w->thumb_idx));
   w->vis_first = w->vis_last = (size_t)-1;
   (void)count;

   /* The image list holds one screen's worth plus prefetch, recycled;
    * the engine holds the real cache. Rebuilt only when the size or
    * type changes. */
   if (w->thumbs && w->slots_edge == T && w->slots_subdir == w->thumb_subdir)
   {
      size_t i;
      for (i = 0; i < w->slot_used; i++)
         w->slot_row[i] = (size_t)-1;
      return;
   }
   if (w->thumbs)
   {
      SendMessageA(w->entries, LVM_SETIMAGELIST, LVSIL_NORMAL, (LPARAM)NULL);
      ImageList_Destroy(w->thumbs);
      w->thumbs = NULL;
   }
   w->slot_used = w->slot_next = 0;
   /* No table, no grid: the rows show without thumbnails, and the next
    * reset tries again */
   if (!w->slot_row)
   {
      if (!(w->slot_row = (size_t*)calloc(1024, sizeof(*w->slot_row))))
         return;
      w->slot_cap = 1024;
   }
   w->slots_edge   = T;
   w->slots_subdir = w->thumb_subdir;
   w->thumbs = ImageList_Create(T, T, ILC_COLOR32, (int)w->slot_cap + 1, 0);
   if (!w->thumbs)
      return;

   bits = (uint32_t*)malloc((size_t)T * T * sizeof(uint32_t));
   if (bits)
   {
      int i;
      uint32_t bg = cw_sys_color_argb(COLOR_BTNFACE);
      for (i = 0; i < T * T; i++)
         bits[i] = bg;
      placeholder = cw_dib_from_argb(bits, VIDEO_SCALE_PACK(T, T));
      free(bits);
      if (placeholder)
      {
         ImageList_Add(w->thumbs, placeholder, NULL);
         DeleteObject(placeholder);
      }
   }
   SendMessageA(w->entries, LVM_SETIMAGELIST, LVSIL_NORMAL, (LPARAM)w->thumbs);
}

/* Resolve row -> thumbnail file path (UI thread; the core is single-
 * threaded). false when the entry has no thumbnail file. */
static bool cw_thumb_path(ui_companion_win32_wimp_t *w, size_t row,
      char *path, size_t len)
{
   char db_name[NAME_MAX_LENGTH];
   const struct playlist_entry *e;
   if (w->browse_mode || row >= w->row_count)
      return false;
   e = companion_core_entry(w->core, w->rows[row]);
   if (!e)
      return false;
   companion_core_entry_thumbnail_system(w->core, w->rows[row],
         db_name, sizeof(db_name));
   return companion_core_thumbnail_path(w->core, db_name,
         w->thumb_subdir ? w->thumb_subdir : COMPANION_THUMB_BOXART,
         !string_is_empty(e->label) ? e->label : path_basename(e->path),
         e->path, path, len);
}

/* Put @bits (T x T ARGB) into an image-list slot for @row. */
static void cw_thumb_install(ui_companion_win32_wimp_t *w, size_t row,
      const uint32_t *bits)
{
   HBITMAP bmp;
   int slot;
   if (!w->thumbs || row >= w->row_count)
      return;
   bmp = cw_dib_from_argb(bits,
         VIDEO_SCALE_PACK(w->thumb_px, w->thumb_px));
   if (!bmp)
      return;
   if (w->slot_used < w->slot_cap)
   {
      slot = (int)w->slot_used++;
      ImageList_Add(w->thumbs, bmp, NULL);
   }
   else
   {
      size_t victim;
      slot         = (int)w->slot_next;
      w->slot_next = (w->slot_next + 1) % w->slot_cap;
      victim       = w->slot_row[slot];
      if (victim < w->row_count && w->thumb_idx[victim] == slot + 1)
      {
         w->thumb_idx[victim] = 0; /* falls back to the engine cache */
         cw_cell_invalidate(w, victim);
      }
      ImageList_Replace(w->thumbs, slot + 1, bmp, NULL);
   }
   DeleteObject(bmp);
   w->slot_row[slot] = row;
   w->thumb_idx[row] = slot + 1;
   cw_cell_invalidate(w, row);
}

/* Engine delivery: tag = row | (gen << 32) (gen in the high bits on
 * 64-bit; on 32-bit the row alone, checked against row_count). */
/* The generation rides in the top 32 bits where there are any. A
 * sizeof() ternary does not help: both arms are still compiled, so a
 * 32-bit build gets a shift by 32 - undefined, and MSVC's C4293. The
 * preprocessor has to make the choice. */
#if defined(UINTPTR_MAX) && UINTPTR_MAX > 0xffffffffu
#define CW_TAG(row, gen) ((uintptr_t)(row) | ((uintptr_t)(gen) << 32))
#define CW_TAG_ROW(t)    ((size_t)((t) & 0xffffffffu))
#define CW_TAG_GEN(t)    ((unsigned)((t) >> 32))
#define CW_TAG_HAS_GEN   1
#else
/* 32-bit: no room for it, so every delivery is current (the row and
 * size checks still reject a stale one). */
#define CW_TAG(row, gen) ((uintptr_t)(row))
#define CW_TAG_ROW(t)    ((size_t)(t))
#define CW_TAG_GEN(t)    (0u)
#define CW_TAG_HAS_GEN   0
#endif

/* Thumbnail-pane requests are tagged with the entry id, the pane
 * index (bits 29-30) and this bit; a file-browser preview's id carries
 * bit 28 so it cannot collide with a playlist entry's. */
#define CW_TAG_BOXART       ((uintptr_t)1 << (sizeof(uintptr_t) * 8 - 1))
#define CW_TAG_PANE(t)      ((int)(((t) >> 29) & 3))
#define CW_TAG_ID(t)        ((long)((t) & 0x1fffffffu))
#define CW_TAG_MAKE(id, pn) ((uintptr_t)((id) & 0x1fffffffL) | ((uintptr_t)(pn) << 29) | CW_TAG_BOXART)
#define CW_BROWSE_ID        0x10000000L

static void cw_boxart_show(ui_companion_win32_wimp_t *w, int t,
      const uint32_t *bits, unsigned dims);

static void cw_thumb_done(void *ud, const char *path, unsigned dims,
      uintptr_t tag, const uint32_t *bits)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)ud;
   size_t row;
   (void)path;
   if (tag & CW_TAG_BOXART)
   {
      /* The pane: show it if it is still the selected entry's. */
      int t = CW_TAG_PANE(tag);
      if (CW_TAG_ID(tag) == w->thumb_pane[t].entry && bits)
         cw_boxart_show(w, t, bits, dims);
      return;
   }
   row = CW_TAG_ROW(tag);
   if (CW_TAG_HAS_GEN && CW_TAG_GEN(tag) != w->gen)
      return;                       /* for a list since replaced */
   if (     row >= w->row_count
         || dims != VIDEO_SCALE_PACK(w->thumb_px, w->thumb_px))
      return;
   if (w->thumb_idx[row] != -1)
      return;                       /* row re-resolved meanwhile */
   if (!bits)
   {
      w->thumb_idx[row] = -2;
      return;
   }
   cw_thumb_install(w, row, bits);
}

/* Make sure @row has its thumbnail on the way (or installed from the
 * engine cache right now). @urgent: on screen; else prefetch. */
static void cw_thumb_want(ui_companion_win32_wimp_t *w, size_t row, bool urgent)
{
   char path[PATH_MAX_LENGTH];
   const uint32_t *bits;
   if (row >= w->row_count || w->thumb_idx[row] != 0)
      return;
   if (!cw_thumb_path(w, row, path, sizeof(path)))
   {
      w->thumb_idx[row] = -2;
      return;
   }
   bits = companion_thumbs_get(w->thumbs_engine, path,
         VIDEO_SCALE_PACK(w->thumb_px, w->thumb_px));
   if (bits)
   {
      cw_thumb_install(w, row, bits);   /* cached: no decode, shown now */
      return;
   }
   w->thumb_idx[row] = -1;
   companion_thumbs_request(w->thumbs_engine, path,
         VIDEO_SCALE_PACK(w->thumb_px, w->thumb_px), CW_TAG(row, w->gen), urgent, cw_sys_color_argb(COLOR_WINDOW));
}

/* Rows currently on screen: [first, last], from the grid geometry the
 * control was given, never from LVM_GETITEMRECT. In icon view a virtual
 * list has no stored positions: every LVM_GETITEMRECT for row r lays
 * out rows 0..r again, measuring each label with DrawText through
 * LVN_GETDISPINFO. A binary search over 42k rows did that sixteen
 * times per frame and the window sat in comctl32 for seconds at a
 * time ("Not Responding" with the main window still rendering).
 * Icon view fills rows left to right, top to bottom, on the spacing
 * cw_icon_spacing_apply() set, so the visible range is arithmetic:
 * the scroll origin and the client height pick the rows, the client
 * width picks the columns. Clamped to the row count; a partial last
 * row is fine. Never returns fewer rows than the control shows. */
static bool cw_visible_rows(ui_companion_win32_wimp_t *w, size_t *first,
      size_t *last)
{
   RECT client;
   POINT origin;
   DWORD sp;
   int cx, cy, cols, top, bot;
   size_t f, l;
   if (!w->row_count || !w->entries)
      return false;
   GetClientRect(w->entries, &client);
   origin.x = origin.y = 0;
   SendMessageA(w->entries, LVM_GETORIGIN, 0, (LPARAM)&origin);
   sp = (DWORD)SendMessageA(w->entries, LVM_GETITEMSPACING, FALSE, 0);
   cx = (int)LOWORD(sp);
   cy = (int)HIWORD(sp);
   if (cx <= 0 || cy <= 0)
      return false;
   cols = (client.right - client.left) / cx;
   if (cols < 1)
      cols = 1;
   top = origin.y / cy;
   if (top < 0)
      top = 0;
   bot = (origin.y + (client.bottom - client.top)) / cy;
   if (bot < top)
      bot = top;
   f = (size_t)top * (size_t)cols;
   l = ((size_t)bot + 1) * (size_t)cols;
   if (f >= w->row_count)
      return false;
   if (l > w->row_count)
      l = w->row_count;
   *first = f;
   *last  = l - 1;
   return true;
}

/* Per frame: request what is on screen (and about to be), deliver what
 * finished. Cheap when nothing moved: the visible range is compared to
 * last frame's before any row is touched. */
static void cw_thumb_tick(ui_companion_win32_wimp_t *w)
{
   size_t first, last, i, span;
   if (!w->thumbs_engine)
      return;

   if (!w->thumbs || !w->icon_view || w->browse_mode)
   {
      /* No grid, but the boxart pane may be waiting on a decode. */
      companion_thumbs_poll(w->thumbs_engine, cw_thumb_done, w, 0, 4000);
      return;
   }

   if (cw_visible_rows(w, &first, &last)
         && (first != w->vis_first || last != w->vis_last))
   {
      w->vis_first = first;
      w->vis_last  = last;
      /* On screen, topmost last so it is served first (newest-first). */
      for (i = last + 1; i > first; i--)
         cw_thumb_want(w, i - 1, true);
      /* Prefetch the next screen (below), then the previous (above). */
      span = last - first + 1;
      for (i = last + 1; i <= last + span && i < w->row_count; i++)
         cw_thumb_want(w, i, false);
      for (i = first; i > 0 && i + span > first; i--)
         cw_thumb_want(w, i - 1, false);
   }

   companion_thumbs_poll(w->thumbs_engine, cw_thumb_done, w, 0, 4000);

   /* Idle with rows still marked "requested": their decodes were
    * abandoned (a cancel) or dropped from a full queue. Ask again. */
   if (!companion_thumbs_pending(w->thumbs_engine)
         && w->vis_first != (size_t)-1)
   {
      bool any = false;
      for (i = w->vis_first; i <= w->vis_last && i < w->row_count; i++)
         if (w->thumb_idx[i] == -1)
         {
            w->thumb_idx[i] = 0;
            any = true;
         }
      if (any)
         w->vis_first = w->vis_last = (size_t)-1; /* re-request next tick */
   }
}

static void cw_set_icon_view(ui_companion_win32_wimp_t *w, bool icons)
{
   LONG style;
   if (!w || !w->entries)
      return;
   if (w->icon_view != icons && w->started)
      companion_core_pref_set_icon_view(w->core, icons);
   w->icon_view = icons;
   style  = GetWindowLongA(w->entries, GWL_STYLE);
   style &= ~(LVS_TYPEMASK);
   style |= icons ? LVS_ICON : LVS_REPORT;
   SetWindowLongA(w->entries, GWL_STYLE, style);
   if (icons)
   {
      cw_icon_spacing_apply(w);
      SendMessageA(w->entries, LVM_ARRANGE, LVA_DEFAULT, 0);
   }
   InvalidateRect(w->entries, NULL, TRUE);
}

/* Size the row map and per-row thumbnail table for @n rows. */
static bool cw_rows_alloc(ui_companion_win32_wimp_t *w, size_t n)
{
   size_t *r, *rr;
   int *t;
   bool ok;
   /* Any result in flight is for the old list: the generation in its
    * tag no longer matches. */
   w->gen++;
   w->row_count = 0;
   r  = (size_t*)realloc(w->rows, (n ? n : 1) * sizeof(*r));
   t  = (int*)realloc(w->thumb_idx, (n ? n : 1) * sizeof(*t));
   if (r) w->rows      = r;
   if (t) w->thumb_idx = t;
   ok = (r && t);
   if (ok)
      memset(w->thumb_idx, 0, (n ? n : 1) * sizeof(*t));
   rr = r; (void)rr;
   return ok;
}

/* Hand the control its new row count; it draws through LVN_GETDISPINFO. */
static void cw_rows_commit(ui_companion_win32_wimp_t *w, size_t n)
{
   w->row_count = n;
   SendMessageA(w->entries, LVM_SETITEMCOUNT, (WPARAM)n,
         LVSICF_NOSCROLL);
   InvalidateRect(w->entries, NULL, TRUE);
}

/* Qt's File Browser: the folder tree lives in the left pane and the
 * content view shows the selected folder's files. Here the left list
 * shows the current folder's subfolders (".." first) and the entries
 * view its files; a folder descends on double-click / Enter. */
static void cw_boxart_update(ui_companion_win32_wimp_t *w, long entry);
static void cw_set_icon_view(ui_companion_win32_wimp_t *w, bool icons);
static void cw_layout(ui_companion_win32_wimp_t *w);
static void cw_info_fill(ui_companion_win32_wimp_t *w);
static bool cw_scut_context_menu(ui_companion_win32_wimp_t *w, HWND hwnd,
      int x, int y);
static bool cw_scut_command(ui_companion_win32_wimp_t *w, int id);
static long cw_focused_entry(ui_companion_win32_wimp_t *w);
static LRESULT CALLBACK cw_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

/* Shell icon for browse row @row, decided from name and attributes
 * alone (SHGFI_USEFILEATTRIBUTES: no shell or disk lookup); a drive
 * keeps its real icon. Resolved once per row. */
static int cw_browse_icon_get(ui_companion_win32_wimp_t *w, size_t row)
{
   size_t bi;
   const char *fp;
   bool is_dir, is_drive;
   if (!w->browse_icon || row >= w->row_count)
      return 0;
   if (w->browse_icon[row] >= 0)
      return w->browse_icon[row];
   bi       = w->rows[row];
   fp       = companion_core_browse_path(w->core, bi);
   is_dir   = companion_core_browse_is_dir(w->core, bi);
   is_drive = fp && strlen(fp) <= 3 && fp[1] == ':';
   w->browse_icon[row] = 0;
   if (fp)
      w->browse_icon[row] = cw_file_icon(fp,
            is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL,
            SHGFI_SYSICONINDEX | SHGFI_SMALLICON
            | (is_drive ? 0 : SHGFI_USEFILEATTRIBUTES));
   return w->browse_icon[row];
}

/* The report view's columns: Name / Core for playlists, Qt's
 * Name / Size / Type / Date Modified for the file browser. */
static void cw_entries_columns(ui_companion_win32_wimp_t *w, bool browse)
{
   LVCOLUMNA c;
   int n = (int)SendMessageA(ListView_GetHeader(w->entries), HDM_GETITEMCOUNT, 0, 0);
   const char *titles[4];
   int i, want = browse ? 4 : 2;
   titles[0] = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NAME);
   titles[1] = browse ? "Size" : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE);
   titles[2] = "Type";
   titles[3] = "Date Modified";
   while (n > want)
      SendMessageA(w->entries, LVM_DELETECOLUMN, (WPARAM)--n, 0);
   for (i = 0; i < want; i++)
   {
      memset(&c, 0, sizeof(c));
      c.pszText = (LPSTR)titles[i];
      c.cx      = CW_S(w, i == 0 ? 300 : 120);
      if (i < n)
      {
         /* An existing column keeps the width the user gave it: the
          * browser rebuilds on every landing and every sort. */
         c.mask = LVCF_TEXT;
         SendMessageA(w->entries, LVM_SETCOLUMNA, (WPARAM)i, (LPARAM)&c);
      }
      else
      {
         c.mask = LVCF_TEXT | LVCF_WIDTH;
         cw_lv_column(w->entries, LVM_INSERTCOLUMNA, (WPARAM)i, &c);
      }
   }
}

/* Two 16 x 16 arrow bitmaps (up, down), drawn with GDI on the button
 * colour, for the header of a comctl32 without theming (no v6 manifest
 * in this build): HDF_IMAGE with an image on the right of the caption
 * is how a pre-XP header shows the sort direction. */
static HIMAGELIST cw_header_arrows(ui_companion_win32_wimp_t *w)
{
   const int S = CW_S(w, 16);
   int k;
   if (w->hdr_arrows)
      return w->hdr_arrows;
   w->hdr_arrows = ImageList_Create(S, S, ILC_COLOR32, 2, 0);
   if (!w->hdr_arrows)
      return NULL;
   for (k = 0; k < 2; k++)
   {
      uint32_t *bits = (uint32_t*)malloc((size_t)S * S * 4);
      HBITMAP bmp;
      int i;
      uint32_t bg = cw_sys_color_argb(COLOR_BTNFACE);
      if (!bits)
         break;
      for (i = 0; i < S * S; i++)
         bits[i] = bg;
      bmp = cw_dib_from_argb(bits, VIDEO_SCALE_PACK(S, S));
      free(bits);
      if (!bmp)
         break;
      {
         HDC hdc = CreateCompatibleDC(NULL);
         if (hdc)
         {
            HGDIOBJ old   = SelectObject(hdc, bmp);
            HBRUSH br     = CreateSolidBrush(cw_color(COLOR_BTNSHADOW));
            HPEN pen      = CreatePen(PS_SOLID, 1, cw_color(COLOR_BTNSHADOW));
            HGDIOBJ obr   = SelectObject(hdc, br);
            HGDIOBJ open  = SelectObject(hdc, pen);
            POINT tri[3];
            int cx = S / 2, cy = S / 2, h = S / 4;
            if (k == 0) /* up */
            {
               tri[0].x = cx;     tri[0].y = cy - h;
               tri[1].x = cx - h; tri[1].y = cy + h / 2;
               tri[2].x = cx + h; tri[2].y = cy + h / 2;
            }
            else        /* down */
            {
               tri[0].x = cx;     tri[0].y = cy + h;
               tri[1].x = cx - h; tri[1].y = cy - h / 2;
               tri[2].x = cx + h; tri[2].y = cy - h / 2;
            }
            Polygon(hdc, tri, 3);
            SelectObject(hdc, open);
            SelectObject(hdc, obr);
            SelectObject(hdc, old);
            DeleteObject(pen);
            DeleteObject(br);
            DeleteDC(hdc);
         }
      }
      ImageList_Add(w->hdr_arrows, bmp, NULL);
      DeleteObject(bmp);
   }
   return w->hdr_arrows;
}

/* Sort arrow on the header of the core's current sort column: the
 * themed HDF_SORTUP / SORTDOWN for a v6 comctl32, and an image on the
 * right of the caption (HDF_IMAGE) for every other one. */
static void cw_browse_sort_arrow(ui_companion_win32_wimp_t *w)
{
   HWND hdr = ListView_GetHeader(w->entries);
   int n    = (int)SendMessageA(hdr, HDM_GETITEMCOUNT, 0, 0);
   int cur  = (int)companion_core_browse_sort_column(w->core);
   bool asc = companion_core_browse_sort_ascending(w->core);
   HIMAGELIST arrows = cw_header_arrows(w);
   int i;
   if (arrows)
      SendMessageA(hdr, HDM_SETIMAGELIST, 0, (LPARAM)arrows);
   for (i = 0; i < n; i++)
   {
      HDITEMA it;
      memset(&it, 0, sizeof(it));
      it.mask = HDI_FORMAT | HDI_IMAGE;
      if (!SendMessageA(hdr, HDM_GETITEMA, (WPARAM)i, (LPARAM)&it))
         continue;
      it.mask  = HDI_FORMAT | HDI_IMAGE;
      it.fmt  &= ~(HDF_IMAGE | HDF_BITMAP_ON_RIGHT);
#if defined(HDF_SORTUP) && defined(HDF_SORTDOWN)
      it.fmt  &= ~(HDF_SORTUP | HDF_SORTDOWN);
#endif
      it.iImage = -1;
      if (i == cur)
      {
#if defined(HDF_SORTUP) && defined(HDF_SORTDOWN)
         it.fmt |= asc ? HDF_SORTUP : HDF_SORTDOWN;
#endif
         if (arrows)
         {
            it.fmt   |= HDF_IMAGE | HDF_BITMAP_ON_RIGHT;
            it.iImage = asc ? 0 : 1;
         }
      }
      SendMessageA(hdr, HDM_SETITEMA, (WPARAM)i, (LPARAM)&it);
   }
   InvalidateRect(hdr, NULL, TRUE);
}

static void cw_browse_rebuild(ui_companion_win32_wimp_t *w)
{
   size_t i, n = companion_core_browse_count(w->core);
   size_t dc   = companion_core_browse_dir_count(w->core);
   const char *dir = companion_core_browse_dir(w->core);
   char buf[64];

   /* Left pane: the folders (".." first). */
   SendMessageA(w->playlists, LVM_DELETEALLITEMS, 0, 0);
   SendMessageA(w->playlists, WM_SETREDRAW, FALSE, 0);
   for (i = 0; i < dc; i++)
   {
      LVITEMA item;
      const char *name = companion_core_browse_name(w->core, i);
      memset(&item, 0, sizeof(item));
      item.mask    = LVIF_TEXT | LVIF_IMAGE;
      item.iItem   = (int)i;
      item.iImage  = 0; /* folder */
      item.pszText = (LPSTR)(name ? name : "");
      cw_lv_item(w->playlists, LVM_INSERTITEMA, 0, &item);
   }
   SendMessageA(w->playlists, WM_SETREDRAW, TRUE, 0);

   /* Content view: the whole listing, folders first, like Qt's table. */
   if (!cw_rows_alloc(w, n))
      n = 0;
   for (i = 0; i < n; i++)
      w->rows[i] = i;
   free(w->browse_icon);
   w->browse_icon = (int*)malloc((n ? n : 1) * sizeof(int));
   if (w->browse_icon)
      for (i = 0; i < n; i++)
         w->browse_icon[i] = -1;
   cw_entries_columns(w, true);
   cw_rows_commit(w, n);
   cw_thumbs_reset(w, n);
   /* The browser is a table: Qt shows it as one whatever the playlist
    * view type. */
   {
      LONG style = GetWindowLongA(w->entries, GWL_STYLE);
      style = (style & ~LVS_TYPEMASK) | LVS_REPORT;
      SetWindowLongA(w->entries, GWL_STYLE, style);
      if (w->sys_small)
         SendMessageA(w->entries, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)w->sys_small);
   }
   /* After the row image list: a report-view list view hands its small
    * image list to its header, so the header's own (the arrows) must be
    * set afterwards or index 0 / 1 turn into the shell's first icons. */
   cw_browse_sort_arrow(w);

   {
      const char *fmt = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ITEMS_COUNT);
      const char *p1  = strstr(fmt, "%1");
      if (p1)
         snprintf(buf, sizeof(buf), "%.*s%u%s", (int)(p1 - fmt), fmt,
               (unsigned)n, p1 + 2);
      else
         snprintf(buf, sizeof(buf), "%u", (unsigned)n);
   }
   if (w->items_label)
      cw_set_text(w->items_label, buf);
   cw_status_set(w, (dir && *dir) ? dir : "Computer");

   /* Qt shows no boxart for a file-browser selection. */
   cw_boxart_update(w, -1);
}

/* Leaving the browser: the left pane shows playlists again. */
static void cw_browse_leave(ui_companion_win32_wimp_t *w)
{
   if (!w->browse_mode)
      return;
   w->browse_mode = false;
   ShowWindow(w->br_up, SW_HIDE);
   ShowWindow(w->br_start, SW_HIDE);
   ShowWindow(w->br_downloads, SW_HIDE);
   SendMessageA(w->entries, LVM_SETIMAGELIST, LVSIL_SMALL, (LPARAM)NULL);
   cw_entries_columns(w, false);
   {
      /* no arrow on the playlist columns */
      HWND hdr = ListView_GetHeader(w->entries);
      int i, n = (int)SendMessageA(hdr, HDM_GETITEMCOUNT, 0, 0);
      for (i = 0; i < n; i++)
      {
         HDITEMA it;
         memset(&it, 0, sizeof(it));
         it.mask = HDI_FORMAT;
         if (SendMessageA(hdr, HDM_GETITEMA, (WPARAM)i, (LPARAM)&it))
         {
            it.fmt &= ~(HDF_IMAGE | HDF_BITMAP_ON_RIGHT);
#if defined(HDF_SORTUP) && defined(HDF_SORTDOWN)
            it.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
#endif
            SendMessageA(hdr, HDM_SETITEMA, (WPARAM)i, (LPARAM)&it);
         }
      }
   }
   cw_set_icon_view(w, w->icon_view); /* restore the playlist view type */
   cw_playlists_rebuild(w);
   cw_layout(w);
}

static void cw_entries_rebuild(ui_companion_win32_wimp_t *w)
{
   size_t i, n, row;
   char buf[64];

   if (!w || !w->entries)
      return;

   if (w->browse_mode)
   {
      cw_browse_rebuild(w);
      return;
   }

   n = companion_core_entry_count(w->core);

   /* Visible rows: every entry, or those matching the search filter.
    * That is the whole cost of populating the view - no per-item
    * inserts; the control draws rows through LVN_GETDISPINFO. */
   if (!cw_rows_alloc(w, n))
      n = 0;
   for (i = 0, row = 0; i < n; i++)
   {
      const struct playlist_entry *e = companion_core_entry(w->core, i);
      const char *label;
      if (!e)
         continue;
      if (w->filter[0])
      {
         label = !string_is_empty(e->label) ? e->label
               : (e->path ? e->path : "");
         if (!cw_filter_match(w, label))
            continue;
      }
      w->rows[row++] = i;
   }
   cw_rows_commit(w, row);
   cw_thumbs_reset(w, row);

   /* Qt selects the first entry of a freshly loaded playlist, so the
    * boxart pane and Core section show something at once. */
   if (row > 0)
      ListView_SetItemState(w->entries, 0,
            LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);

   /* Qt's footer: "%1 items". */
   {
      /* The string is Qt-style "%1 items"; swap the placeholder for %u. */
      const char *fmt = msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ITEMS_COUNT);
      const char *p1  = strstr(fmt, "%1");
      if (p1)
         snprintf(buf, sizeof(buf), "%.*s%u%s", (int)(p1 - fmt), fmt,
               (unsigned)row, p1 + 2);
      else
         snprintf(buf, sizeof(buf), "%u", (unsigned)row);
   }
   if (w->items_label)
      cw_set_text(w->items_label, buf);
   /* The playlist has loaded; the status bar goes back to Qt's
    * "<version> - <core>" rather than staying on "Loading playlist...". */
   cw_status_default(w);
}

/* Logical (96-dpi) pixels of the dock rows <-> pixels at this DPI. */
#define CW_TO_LOGICAL(w, x) MulDiv((x), 96, (w)->dpi)

/* --- Docks ------------------------------------------------------------
 *
 * The panes are docks in the sense the Qt companion's are: the shared
 * model (ui/companion/companion_dock.c) owns where every pane is, how
 * big, whether it is tabbed with others, floating or hidden, and this
 * backend renders it. Each pane is a set of child controls; cw_layout()
 * asks the model for the rectangles and moves the controls into them
 * (a hidden pane's controls are hidden, a floating pane's are
 * re-parented into a window of its own), then paints the title strips,
 * tab bars and the drop marker itself in WM_PAINT, since no control is
 * drawing there. A strip drags its pane (mouse capture, as the
 * splitters already did); a strip's two glyphs float and close it, a
 * double-click floats or re-docks, a tab raises. */

/* The pane's title, from the same strings Qt's docks use. */
static const char *cw_pane_title(enum companion_dock_id p)
{
   switch (p)
   {
      case COMPANION_DOCK_SEARCH:     return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH);
      case COMPANION_DOCK_PLAYLISTS:  return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_DOCK_CONTENT_BROWSER);
      case COMPANION_DOCK_CORE:       return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE);
      case COMPANION_DOCK_BOXART:     return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_BOXART);
      case COMPANION_DOCK_TITLE:      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_TITLE_SCREEN);
      case COMPANION_DOCK_SCREENSHOT: return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_SCREENSHOT);
      case COMPANION_DOCK_LOGO:       return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_LOGO);
      case COMPANION_DOCK_CORE_INFO:  return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_INFO);
      case COMPANION_DOCK_LOG:        return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOG);
      case COMPANION_DOCK_SHORTCUTS:  return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS);
      default:                        break;
   }
   return "";
}

/* Whether Shortcuts button @i shows: a window button always, a dock
 * button while its dock is closed (it reopens it), as Qt's. */
static bool cw_scut_visible(ui_companion_win32_wimp_t *w, size_t i)
{
   const companion_shortcut_t *sc = companion_shortcut_get(i);
   if (!w->scut_btn[i] || !sc)
      return false;
   return sc->kind != COMPANION_SHORTCUT_DOCK || !w->dock.shown[sc->target];
}

/* The thumbnail pane index (0..3) of a thumbnail dock id, -1 otherwise. */
static int cw_thumb_index(enum companion_dock_id p)
{
   if (p >= COMPANION_DOCK_BOXART && p <= COMPANION_DOCK_LOGO)
      return (int)p - COMPANION_DOCK_BOXART;
   return -1;
}

/* The repository subdirectory a thumbnail pane shows. */
static const char *cw_thumb_subdir(int t)
{
   switch (t)
   {
      case 1:  return COMPANION_THUMB_TITLE;
      case 2:  return COMPANION_THUMB_SCREENSHOT;
      case 3:  return COMPANION_THUMB_LOGO;
      default: return COMPANION_THUMB_BOXART;
   }
}

/* Every control of a pane, in a fixed order; NULL-terminated. */
static int cw_pane_controls(ui_companion_win32_wimp_t *w,
      enum companion_dock_id p, HWND *out, int max)
{
   int n = 0;
   int t = cw_thumb_index(p);
#define CW_ADD(h) do { if ((h) && n < max) out[n++] = (h); } while (0)
   switch (p)
   {
      case COMPANION_DOCK_SEARCH:
         CW_ADD(w->search); CW_ADD(w->clear_btn);
         break;
      case COMPANION_DOCK_PLAYLISTS:
         CW_ADD(w->tabs); CW_ADD(w->br_up); CW_ADD(w->br_start);
         CW_ADD(w->br_downloads); CW_ADD(w->playlists);
         break;
      case COMPANION_DOCK_CORE:
         CW_ADD(w->core_combo); CW_ADD(w->core_info_btn);
         CW_ADD(w->run_btn); CW_ADD(w->stop_btn);
         break;
      case COMPANION_DOCK_CORE_INFO:
         CW_ADD(w->info);
         break;
      case COMPANION_DOCK_LOG:
         CW_ADD(w->log);
         break;
      case COMPANION_DOCK_SHORTCUTS:
      {
         size_t i;
         for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
            CW_ADD(w->scut_btn[i]);
         break;
      }
      default:
         if (t >= 0)
            CW_ADD(w->thumb_pane[t].ctl);
         break;
   }
#undef CW_ADD
   return n;
}

/* Lay the controls of pane @p out in @r (client coordinates of the
 * window they are children of). */
static void cw_pane_layout(ui_companion_win32_wimp_t *w,
      enum companion_dock_id p, const RECT *r)
{
   const int L  = w->text_h + CW_S(w, 4);   /* a caption line */
   const int C  = w->text_h + CW_S(w, 10);  /* a control row */
   const int P  = CW_S(w, 4);               /* padding */
   int x = r->left + P, y = r->top + P;
   int wd = r->right - r->left - 2 * P;
   int ht = r->bottom - r->top - 2 * P;
   int t  = cw_thumb_index(p);
   if (wd < 0) wd = 0;
   if (ht < 0) ht = 0;
   switch (p)
   {
      case COMPANION_DOCK_SEARCH:
      {
         int btn_w = CW_S(w, 56);
         MoveWindow(w->search, x, y, wd - P - btn_w, C, TRUE);
         MoveWindow(w->clear_btn, x + wd - btn_w, y, btn_w, C, TRUE);
         break;
      }
      case COMPANION_DOCK_PLAYLISTS:
      {
         const int TAB_H = w->text_h + CW_S(w, 10);
         int pl_h;
         MoveWindow(w->tabs, x, y, wd, TAB_H, TRUE);
         y += TAB_H;
         if (w->browse_mode)
         {
            /* Up | Start Directory | Downloads, three equal buttons. */
            int bw3 = (wd - 2 * P) / 3;
            MoveWindow(w->br_up,        x,                   y, bw3, C, TRUE);
            MoveWindow(w->br_start,     x + P + bw3,         y, bw3, C, TRUE);
            MoveWindow(w->br_downloads, x + 2 * (P + bw3),   y, bw3, C, TRUE);
            y += C + P;
         }
         pl_h = r->bottom - P - y;
         if (pl_h < 0) pl_h = 0;
         MoveWindow(w->playlists, x, y, wd, pl_h, TRUE);
         /* One column, the width of the list less the icon. */
         SendMessageA(w->playlists, LVM_SETCOLUMNWIDTH, 0,
               wd - CW_S(w, COMPANION_WIN32_PL_ICON) - CW_S(w, 24));
         break;
      }
      case COMPANION_DOCK_CORE:
      {
         int sm_w = CW_S(w, 48); /* "Info" / "Run" */
         /* A COMBOBOX's height is its dropped-list height; the closed
          * control stays one row tall regardless. */
         MoveWindow(w->core_combo, x, y, wd - 3 * P - 3 * sm_w,
               C + 10 * (w->text_h + CW_S(w, 4)), TRUE);
         MoveWindow(w->core_info_btn, x + wd - 2 * P - 3 * sm_w, y, sm_w, C, TRUE);
         MoveWindow(w->run_btn,       x + wd - P - 2 * sm_w,     y, sm_w, C, TRUE);
         MoveWindow(w->stop_btn,      x + wd - sm_w,             y, sm_w, C, TRUE);
         break;
      }
      case COMPANION_DOCK_CORE_INFO:
         MoveWindow(w->info, x, y, wd, ht, TRUE);
         /* One text column; wide enough that long firmware lines
          * scroll horizontally rather than truncate, as Qt's do. */
         SendMessageA(w->info, LVM_SETCOLUMNWIDTH, 0, CW_S(w, 800));
         break;
      case COMPANION_DOCK_LOG:
         MoveWindow(w->log, x, y, wd, ht, TRUE);
         break;
      case COMPANION_DOCK_SHORTCUTS:
      {
         /* 36 px buttons 2 px apart, in rows as wide as the pane. */
         const int B = CW_S(w, 36), G = CW_S(w, 2);
         int cols = (wd + G) / (B + G), n = 0;
         size_t k;
         if (cols < 1)
            cols = 1;
         for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
         {
            size_t i = w->scut_order[k];
            if (!cw_scut_visible(w, i))
               continue;
            MoveWindow(w->scut_btn[i], x + (n % cols) * (B + G),
                  y + (n / cols) * (B + G), B, B, TRUE);
            n++;
         }
         break;
      }
      default:
         if (t >= 0)
            MoveWindow(w->thumb_pane[t].ctl, x, y, wd, ht, TRUE);
         break;
   }
   (void)L;
}

#define CW_PANE_CTL_MAX (COMPANION_SHORTCUT_COUNT + 4)

static void cw_pane_show(ui_companion_win32_wimp_t *w,
      enum companion_dock_id p, bool show)
{
   HWND ctl[CW_PANE_CTL_MAX];
   int i, n = cw_pane_controls(w, p, ctl, CW_PANE_CTL_MAX);
   if (p == COMPANION_DOCK_SHORTCUTS)
   {
      size_t k;
      for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
         if (w->scut_btn[k])
            ShowWindow(w->scut_btn[k],
                  show && cw_scut_visible(w, k) ? SW_SHOW : SW_HIDE);
      return;
   }
   for (i = 0; i < n; i++)
   {
      /* The browser buttons only show under the File Browser tab. */
      if (     (ctl[i] == w->br_up || ctl[i] == w->br_start || ctl[i] == w->br_downloads)
            && !w->browse_mode)
         ShowWindow(ctl[i], SW_HIDE);
      else
         ShowWindow(ctl[i], show ? SW_SHOW : SW_HIDE);
   }
}

/* Re-parent pane @p's controls into @parent. */
static void cw_pane_reparent(ui_companion_win32_wimp_t *w,
      enum companion_dock_id p, HWND parent)
{
   HWND ctl[CW_PANE_CTL_MAX];
   int i, n = cw_pane_controls(w, p, ctl, CW_PANE_CTL_MAX);
   for (i = 0; i < n; i++)
      if (GetParent(ctl[i]) != parent)
         SetParent(ctl[i], parent);
}

static LRESULT CALLBACK cw_float_wndproc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam);

/* The floating pane's own window: created the first time the pane
 * floats, hidden while it is docked. Owned by the companion window so
 * it stays above it and hides with it. */
static HWND cw_float_window(ui_companion_win32_wimp_t *w, enum companion_dock_id p)
{
   HINSTANCE inst = GetModuleHandleA(NULL);
   if (w->floats[p])
      return w->floats[p];
   if (!w->float_class_registered)
   {
      WNDCLASSA wc;
      wc.lpfnWndProc   = cw_float_wndproc;
      wc.hInstance     = inst;
      wc.hCursor       = LoadCursorA(NULL, MAKEINTRESOURCEA(32512));
      wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
      wc.lpszClassName = COMPANION_WIN32_FLOAT_CLASS;
      wc.hIcon         = LoadIconA(inst, MAKEINTRESOURCEA(IDI_ICON));
      wc.style         = 0;
      wc.cbClsExtra    = 0;
      wc.cbWndExtra    = 0;
      wc.lpszMenuName  = NULL;
      if (!cw_register_class(&wc))
         return NULL;
      w->float_class_registered = true;
   }
   w->floats[p] = cw_create(WS_EX_TOOLWINDOW, COMPANION_WIN32_FLOAT_CLASS,
         cw_pane_title(p), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
         CW_USEDEFAULT, CW_USEDEFAULT, CW_S(w, 300), CW_S(w, 240),
         w->hwnd, NULL, inst, NULL);
   if (w->floats[p])
      SetWindowLongPtrA(w->floats[p], GWLP_USERDATA, (LONG_PTR)(int)p);
   return w->floats[p];
}

/* The dock rows are logical pixels; the model here is in pixels. */
static void cw_dock_scale(companion_dock_layout_t *l, int num, int den)
{
   int s, i;
   for (s = 0; s < COMPANION_DOCK_SIDES; s++)
   {
      l->side_size[s] = MulDiv(l->side_size[s], num, den);
      for (i = 0; i < l->nslots[s]; i++)
         l->slot[s][i].size = MulDiv(l->slot[s][i].size, num, den);
   }
   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
   {
      companion_rect_t *fr = &l->floats[i];
      fr->pos  = VIDEO_POS_PACK(MulDiv(VIDEO_POS_X(fr->pos), num, den),
                                MulDiv(VIDEO_POS_Y(fr->pos), num, den));
      fr->dims = VIDEO_SCALE_PACK(
            MulDiv((int)VIDEO_SCALE_W(fr->dims), num, den),
            MulDiv((int)VIDEO_SCALE_H(fr->dims), num, den));
   }
}

/* The layout from the shared dock rows (the same rows the Qt companion
 * saves and restores), or Qt's default when there is nothing to
 * apply. Once, from init, after every control exists. */
static void cw_dock_load(ui_companion_win32_wimp_t *w)
{
   int i;
   companion_dock_from_rows(config_get_ptr(), &w->dock);
   cw_dock_scale(&w->dock, w->dpi, 96);
   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
      w->last_side[i] = w->dock.area[i] == COMPANION_DOCK_FLOAT
         ? COMPANION_DOCK_RIGHT : w->dock.area[i];
}

/* The layout on screen back into the dock rows so the Qt companion (or
 * this one next launch) opens to it. */
static void cw_dock_store(ui_companion_win32_wimp_t *w)
{
   settings_t *settings = config_get_ptr();
   if (!settings->bools.desktop_menu_save_dock_positions)
      return;
   w->dock_scratch = w->dock;
   cw_dock_scale(&w->dock_scratch, 96, w->dpi);
   companion_dock_to_rows(settings, &w->dock_scratch);
}

/* The window's screen rectangle into desktop_menu_window_* (logical
 * pixels, as Qt's), under "Remember Window Geometry"; only a window
 * that is up and not minimised has one worth keeping. */
static void cw_geometry_store(ui_companion_win32_wimp_t *w)
{
   settings_t *settings = config_get_ptr();
   RECT r;
   if (     !settings->bools.desktop_menu_save_geometry || !w->hwnd
         || !IsWindowVisible(w->hwnd) || IsIconic(w->hwnd)
         || !GetWindowRect(w->hwnd, &r))
      return;
   if (r.right <= r.left || r.bottom <= r.top)
      return;
   settings->uints.desktop_menu_window_pos    = VIDEO_POS_PACK(
         (r.left < 0 ? 0 : CW_TO_LOGICAL(w, r.left)),
         (r.top  < 0 ? 0 : CW_TO_LOGICAL(w, r.top)));
   settings->uints.desktop_menu_window_dims   = VIDEO_SCALE_PACK(
         CW_TO_LOGICAL(w, r.right  - r.left),
         CW_TO_LOGICAL(w, r.bottom - r.top));
}

/* A floating pane's window: position from the model (a fresh float
 * with no rectangle yet takes Qt's habit of the pane's docked size at
 * the pointer), shown, its controls inside it. */
static void cw_float_show(ui_companion_win32_wimp_t *w, enum companion_dock_id p)
{
   HWND fw = cw_float_window(w, p);
   companion_rect_t *fr = &w->dock.floats[p];
   RECT rc;
   if (!fw)
      return;
   cw_pane_reparent(w, p, fw);
   if (VIDEO_SCALE_W(fr->dims) > 0 && VIDEO_SCALE_H(fr->dims) > 0)
   {
      /* A saved position on a monitor that is gone stays reachable. */
      RECT wa;
      int x = VIDEO_POS_X(fr->pos);
      int y = VIDEO_POS_Y(fr->pos);
      int fw_w = (int)VIDEO_SCALE_W(fr->dims);
      int fw_h = (int)VIDEO_SCALE_H(fr->dims);
      if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0))
      {
         wa.left = wa.top = 0;
         wa.right  = GetSystemMetrics(SM_CXSCREEN);
         wa.bottom = GetSystemMetrics(SM_CYSCREEN);
      }
      if (x + fw_w > wa.right)  x = wa.right  - fw_w;
      if (y + fw_h > wa.bottom) y = wa.bottom - fw_h;
      if (x < wa.left) x = wa.left;
      if (y < wa.top)  y = wa.top;
      SetWindowPos(fw, NULL, x, y, fw_w, fw_h, SWP_NOZORDER | SWP_NOACTIVATE);
   }
   if (!IsWindowVisible(fw))
      ShowWindow(fw, SW_SHOWNOACTIVATE);
   GetClientRect(fw, &rc);
   cw_pane_layout(w, p, &rc);
   cw_pane_show(w, p, true);
}

static void cw_layout(ui_companion_win32_wimp_t *w)
{
   RECT rc, sb;
   int status_h = 0;
   companion_rect_t client;
   int i;
   const int C = w ? w->text_h + CW_S(w, 10) : 24;
   const int L = w ? w->text_h + CW_S(w, 4) : 18;
   const int P = w ? CW_S(w, 4) : 4;

   if (!w || !w->hwnd)
      return;

   GetClientRect(w->hwnd, &rc);
   if (w->status)
   {
      SendMessageA(w->status, WM_SIZE, 0, 0);
      GetWindowRect(w->status, &sb);
      status_h = sb.bottom - sb.top;
   }
   client.pos  = VIDEO_POS_PACK(0, 0);
   client.dims = VIDEO_SCALE_PACK(rc.right,
         rc.bottom - status_h < 0 ? 0 : rc.bottom - status_h);

   w->dm.gap      = CW_S(w, COMPANION_WIN32_SPLIT_W);
   w->dm.strip_h  = w->text_h + CW_S(w, 6);
   w->dm.tab_h    = w->text_h + CW_S(w, 8);
   w->dm.min_pane = CW_S(w, 40);
   w->dm.def_side = CW_S(w, 280);
   w->dm.def_bar  = CW_S(w, COMPANION_WIN32_LOG_H);
   w->dm.def_slot = CW_S(w, 200);
   /* The pane's padding around one button row, under its strip. */
   w->dm.def_shortcuts = w->dm.strip_h + CW_S(w, 36) + 2 * CW_S(w, 4);
   companion_dock_layout(&w->dock, &w->dm, &client, &w->geom);

   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
   {
      enum companion_dock_id p = (enum companion_dock_id)i;
      if (w->geom.laid_out[i])
      {
         RECT r;
         cw_pane_reparent(w, p, w->hwnd);
         r.left   = VIDEO_POS_X(w->geom.pane[i].pos);
         r.top    = VIDEO_POS_Y(w->geom.pane[i].pos);
         r.right  = r.left + (int)VIDEO_SCALE_W(w->geom.pane[i].dims);
         r.bottom = r.top  + (int)VIDEO_SCALE_H(w->geom.pane[i].dims);
         cw_pane_layout(w, p, &r);
         cw_pane_show(w, p, true);
         if (w->floats[i] && IsWindowVisible(w->floats[i]))
            ShowWindow(w->floats[i], SW_HIDE);
      }
      else if (w->dock.area[i] == COMPANION_DOCK_FLOAT && w->dock.shown[i]
            && IsWindowVisible(w->hwnd))
         cw_float_show(w, p);
      else
      {
         cw_pane_show(w, p, false);
         if (w->floats[i] && IsWindowVisible(w->floats[i]))
            ShowWindow(w->floats[i], SW_HIDE);
      }
   }

   /* Centre: the content view with Qt's footer ("N items" left, View
    * combo right). */
   {
      int entry_x   = VIDEO_POS_X(w->geom.content.pos);
      int entry_w   = (int)VIDEO_SCALE_W(w->geom.content.dims);
      int fh        = C + 2 * P;
      int eh        = (int)VIDEO_SCALE_H(w->geom.content.dims) - fh;
      int cb_w      = CW_S(w, 110);   /* View combo */
      int lb_w      = CW_S(w, 44);    /* "View" caption */
      int list_room = C + 5 * (w->text_h + CW_S(w, 4)); /* combo drop room */
      int tb_w      = CW_S(w, 130);   /* Thumbnail type combo */
      int zs_w      = CW_S(w, 140);   /* zoom slider */
      int x         = entry_x + entry_w - P;
      int top       = VIDEO_POS_Y(w->geom.content.pos);
      if (eh < 0)
         eh = 0;
      MoveWindow(w->entries, entry_x, top, entry_w, eh, TRUE);
      MoveWindow(w->items_label, entry_x + P, top + eh + P + (C - L) / 2,
            CW_S(w, 160), L, TRUE);
      /* Right-aligned run, as Qt's footer: View, Thumbnail, Zoom. */
      x -= cb_w;
      MoveWindow(w->view_combo, x, top + eh + P, cb_w, list_room, TRUE);
      x -= P + tb_w;
      MoveWindow(w->thumb_combo, x, top + eh + P, tb_w, list_room, TRUE);
      x -= P + zs_w;
      MoveWindow(w->zoom, x, top + eh + P, zs_w, C, TRUE);
      x -= P + lb_w;
      MoveWindow(w->zoom_label, x, top + eh + P + (C - L) / 2, lb_w, L, TRUE);
      MoveWindow(w->view_label, 0, 0, 0, 0, TRUE); /* Qt shows none */
      /* Name / Core columns share the list width (Qt: name wider). */
      SendMessageA(w->entries, LVM_SETCOLUMNWIDTH, 0, (entry_w * 2) / 3 - CW_S(w, 8));
      SendMessageA(w->entries, LVM_SETCOLUMNWIDTH, 1, entry_w / 3 - CW_S(w, 24));
   }

   /* The strips, tab bars and gaps are painted by the window. */
   InvalidateRect(w->hwnd, NULL, TRUE);

   /* Keep the shared rows current so a quit from RetroArch's own menu
    * writes what is on screen (retroarch.cfg is written before the
    * companion is torn down); nothing while hidden or minimised, a
    * hidden window has no layout worth keeping. */
   if (IsWindowVisible(w->hwnd) && !IsIconic(w->hwnd))
      cw_dock_store(w);
}

/* The two glyphs at the right of a strip: float, then close. */
static void cw_strip_glyphs(ui_companion_win32_wimp_t *w,
      const companion_rect_t *strip, RECT *fl, RECT *cl)
{
   int sz = (int)VIDEO_SCALE_H(strip->dims) - CW_S(w, 4);
   cl->right  = VIDEO_POS_X(strip->pos) + (int)VIDEO_SCALE_W(strip->dims)
      - CW_S(w, 2);
   cl->left   = cl->right - sz;
   cl->top    = VIDEO_POS_Y(strip->pos) + CW_S(w, 2);
   cl->bottom = cl->top + sz;
   fl->right  = cl->left - CW_S(w, 2);
   fl->left   = fl->right - sz;
   fl->top    = cl->top;
   fl->bottom = cl->bottom;
}

static void cw_paint_docks(ui_companion_win32_wimp_t *w, HDC hdc)
{
   int i, k;
   HFONT old = w->font ? (HFONT)SelectObject(hdc, w->font) : NULL;
   SetBkMode(hdc, TRANSPARENT);
   for (i = 0; i < COMPANION_DOCK_COUNT; i++)
   {
      const companion_rect_t *st = &w->geom.strip[i];
      RECT r, fl, cl;
      if (!w->geom.laid_out[i])
         continue;
      /* The strip: a light band with the title, the glyphs at the right. */
      r.left = VIDEO_POS_X(st->pos); r.top = VIDEO_POS_Y(st->pos);
      r.right  = r.left + (int)VIDEO_SCALE_W(st->dims);
      r.bottom = r.top  + (int)VIDEO_SCALE_H(st->dims);
      if (cw_is_dark())
         cw_theme_strip(hdc, &r);
      else
         FillRect(hdc, &r, cw_brush(COLOR_BTNFACE));
      SetTextColor(hdc, cw_color(COLOR_BTNTEXT));
      r.left += CW_S(w, 6);
      cw_draw_text(hdc, cw_pane_title((enum companion_dock_id)i), -1, &r,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
      cw_strip_glyphs(w, st, &fl, &cl);
      if (cw_is_dark())
      {
         cw_theme_glyph(hdc, &fl, false);
         cw_theme_glyph(hdc, &cl, true);
      }
      else
      {
         DrawFrameControl(hdc, &fl, DFC_CAPTION, DFCS_CAPTIONRESTORE | DFCS_FLAT);
         DrawFrameControl(hdc, &cl, DFC_CAPTION, DFCS_CAPTIONCLOSE | DFCS_FLAT);
      }
      /* The tab bar of a group: one tab per shown member, the raised
       * one in the window colour, the rest as buttons. */
      if (VIDEO_SCALE_H(w->geom.tabbar[i].dims) > 0)
      {
         enum companion_dock_area side;
         int idx, shown = 0, n = 0, x, tw;
         int bar_x = VIDEO_POS_X(w->geom.tabbar[i].pos);
         int bar_y = VIDEO_POS_Y(w->geom.tabbar[i].pos);
         int bar_w = (int)VIDEO_SCALE_W(w->geom.tabbar[i].dims);
         int bar_h = (int)VIDEO_SCALE_H(w->geom.tabbar[i].dims);
         const companion_dock_slot_t *sl;
         if (!companion_dock_find(&w->dock, (enum companion_dock_id)i, &side, &idx))
            continue;
         sl = &w->dock.slot[side][idx];
         for (k = 0; k < sl->n; k++)
            if (w->dock.shown[sl->members[k]])
               shown++;
         if (shown < 2)
            continue;
         tw = bar_w / shown;
         x  = bar_x;
         for (k = 0; k < sl->n; k++)
         {
            int m = sl->members[k];
            if (!w->dock.shown[m])
               continue;
            r.left = x; r.top = bar_y;
            r.right = (n == shown - 1) ? bar_x + bar_w : x + tw;
            r.bottom = r.top + bar_h;
            if (m == i)
            {
               FillRect(hdc, &r, cw_brush(COLOR_WINDOW));
               if (cw_is_dark())
                  FrameRect(hdc, &r, cw_brush(COLOR_BTNSHADOW));
               else
                  DrawEdge(hdc, &r, EDGE_ETCHED, BF_LEFT | BF_RIGHT | BF_BOTTOM);
            }
            else
            {
               if (cw_is_dark())
               {
                  FillRect(hdc, &r, cw_brush(COLOR_BTNFACE));
                  FrameRect(hdc, &r, cw_brush(COLOR_BTNSHADOW));
               }
               else
                  DrawFrameControl(hdc, &r, DFC_BUTTON, DFCS_BUTTONPUSH);
            }
            r.left += CW_S(w, 4); r.right -= CW_S(w, 4);
            cw_draw_text(hdc, cw_pane_title((enum companion_dock_id)m), -1, &r,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            x += tw;
            n++;
         }
      }
   }
   /* The drop marker while a strip is being dragged: a hatched frame
    * over where the pane would land. */
   if (w->drag_pane >= 0 && w->drop_valid && w->drop.kind != COMPANION_DOCK_DROP_FLOAT)
   {
      RECT r;
      HBRUSH hb = CreateHatchBrush(HS_DIAGCROSS, cw_color(COLOR_HIGHLIGHT));
      r.left   = VIDEO_POS_X(w->drop.indicator.pos);
      r.top    = VIDEO_POS_Y(w->drop.indicator.pos);
      r.right  = r.left + (int)VIDEO_SCALE_W(w->drop.indicator.dims);
      r.bottom = r.top  + (int)VIDEO_SCALE_H(w->drop.indicator.dims);
      if (hb)
      {
         RECT inner = r;
         int b = CW_S(w, 4);
         InflateRect(&inner, -b, -b);
         FrameRect(hdc, &r, hb);
         FrameRect(hdc, &inner, hb);
         DeleteObject(hb);
      }
   }
   if (old)
      SelectObject(hdc, old);
}

/* Hidden panes, for View > Closed Docks. */
static bool cw_dock_hidden(ui_companion_win32_wimp_t *w, int i)
{
   return !w->dock.shown[i];
}

static void cw_dock_show_pane(ui_companion_win32_wimp_t *w,
      enum companion_dock_id p, bool show)
{
   int t;
   companion_dock_set_shown(&w->dock, p, show);
   if (show)
      companion_dock_raise(&w->dock, p);
   cw_layout(w);
   if (!show)
      return;
   if (p == COMPANION_DOCK_CORE_INFO)
      cw_info_fill(w);
   t = cw_thumb_index(p);
   if (t >= 0)
   {
      w->thumb_pane[t].entry = -2; /* force a refresh */
      cw_boxart_update(w, cw_focused_entry(w));
   }
}

/* Float @p: at its docked rectangle, as Qt does on a strip double-click
 * or the float glyph. */
static void cw_dock_float_pane(ui_companion_win32_wimp_t *w, enum companion_dock_id p)
{
   companion_rect_t r;
   POINT pt;
   enum companion_dock_area side;
   int idx, rw, rh;
   if (!companion_dock_find(&w->dock, p, &side, &idx))
      return;
   w->last_side[p] = side;
   pt.x = VIDEO_POS_X(w->geom.strip[p].pos);
   pt.y = VIDEO_POS_Y(w->geom.strip[p].pos);
   ClientToScreen(w->hwnd, &pt);
   rw = (int)VIDEO_SCALE_W(w->geom.strip[p].dims);
   rh = VIDEO_POS_Y(w->geom.pane[p].pos) + (int)VIDEO_SCALE_H(w->geom.pane[p].dims)
      + (int)VIDEO_SCALE_H(w->geom.tabbar[p].dims) - VIDEO_POS_Y(w->geom.strip[p].pos);
   if (rw < w->dm.min_pane) rw = w->dm.def_side;
   if (rh < w->dm.min_pane) rh = w->dm.def_slot;
   r.pos  = VIDEO_POS_PACK(pt.x, pt.y);
   r.dims = VIDEO_SCALE_PACK(rw, rh);
   companion_dock_float(&w->dock, p, &r);
   cw_layout(w);
}

/* Dock a floating pane back: the end of the side it came from. */
static void cw_dock_redock_pane(ui_companion_win32_wimp_t *w, enum companion_dock_id p)
{
   if (w->dock.area[p] != COMPANION_DOCK_FLOAT)
      return;
   companion_dock_place(&w->dock, p, (enum companion_dock_area)w->last_side[p],
         COMPANION_DOCK_COUNT);
   cw_layout(w);
}

/* Where a strip drag would drop, for the marker and the release. */
static void cw_drag_update(ui_companion_win32_wimp_t *w, int x, int y)
{
   RECT rc, sb;
   companion_rect_t client;
   int status_h = 0;
   GetClientRect(w->hwnd, &rc);
   if (w->status)
   {
      GetWindowRect(w->status, &sb);
      status_h = sb.bottom - sb.top;
   }
   client.pos  = VIDEO_POS_PACK(0, 0);
   client.dims = VIDEO_SCALE_PACK(rc.right,
         rc.bottom - status_h < 0 ? 0 : rc.bottom - status_h);
   companion_dock_drop_target(&w->dock, &w->geom, &w->dm, &client,
         (enum companion_dock_id)w->drag_pane, x, y, &w->drop);
   w->drop_valid = true;
   InvalidateRect(w->hwnd, NULL, FALSE);
}

static void cw_drag_end(ui_companion_win32_wimp_t *w, int x, int y, bool apply)
{
   enum companion_dock_id p = (enum companion_dock_id)w->drag_pane;
   if (w->drag_pane < 0)
      return;
   w->drag_pane = -1;
   if (apply && w->drag_moved && w->drop_valid)
   {
      companion_rect_t r;
      POINT pt;
      enum companion_dock_area side;
      int idx, rw, rh;
      pt.x = x; pt.y = y;
      ClientToScreen(w->hwnd, &pt);
      /* A float lands with its strip under the pointer, at its docked
       * size. */
      rw = VIDEO_SCALE_W(w->geom.strip[p].dims) > 0
         ? (int)VIDEO_SCALE_W(w->geom.strip[p].dims) : w->dm.def_side;
      rh = w->geom.laid_out[p]
         ? VIDEO_POS_Y(w->geom.pane[p].pos) + (int)VIDEO_SCALE_H(w->geom.pane[p].dims)
           + (int)VIDEO_SCALE_H(w->geom.tabbar[p].dims) - VIDEO_POS_Y(w->geom.strip[p].pos)
         : w->dm.def_slot;
      r.pos  = VIDEO_POS_PACK(pt.x - rw / 2, pt.y - w->dm.strip_h / 2);
      r.dims = VIDEO_SCALE_PACK(rw, rh);
      if (companion_dock_find(&w->dock, p, &side, &idx))
         w->last_side[p] = side;
      companion_dock_apply_drop(&w->dock, p, &w->drop, &r);
   }
   w->drop_valid = false;
   cw_layout(w);
}

/* The strip glyph under a point: 1 float, 2 close, 0 neither. */
static int cw_strip_glyph_hit(ui_companion_win32_wimp_t *w,
      enum companion_dock_id p, int x, int y)
{
   RECT fl, cl;
   POINT pt;
   pt.x = x; pt.y = y;
   cw_strip_glyphs(w, &w->geom.strip[p], &fl, &cl);
   if (PtInRect(&cl, pt)) return 2;
   if (PtInRect(&fl, pt)) return 1;
   return 0;
}

/* Mouse on the companion window's own surface: the strips, tabs and
 * gaps. Returns true when handled. */
static bool cw_dock_mouse(ui_companion_win32_wimp_t *w, UINT msg, int x, int y)
{
   companion_dock_hit_t hit;
   switch (msg)
   {
      case WM_LBUTTONDOWN:
         companion_dock_hit_test(&w->dock, &w->geom, &w->dm, x, y, &hit);
         switch (hit.kind)
         {
            case COMPANION_DOCK_HIT_GAP:
               w->drag_gap = hit.gap;
               SetCapture(w->hwnd);
               return true;
            case COMPANION_DOCK_HIT_STRIP:
               switch (cw_strip_glyph_hit(w, hit.pane, x, y))
               {
                  case 2: cw_dock_show_pane(w, hit.pane, false); return true;
                  case 1: cw_dock_float_pane(w, hit.pane);       return true;
                  default: break;
               }
               w->drag_pane    = (int)hit.pane;
               w->drag_moved   = false;
               w->drop_valid   = false;
               w->drag_start.x = x;
               w->drag_start.y = y;
               SetCapture(w->hwnd);
               return true;
            case COMPANION_DOCK_HIT_TAB:
               companion_dock_raise(&w->dock, hit.pane);
               cw_layout(w);
               cw_dock_show_pane(w, hit.pane, true);
               return true;
            default:
               break;
         }
         return false;
      case WM_LBUTTONDBLCLK:
         companion_dock_hit_test(&w->dock, &w->geom, &w->dm, x, y, &hit);
         if (hit.kind == COMPANION_DOCK_HIT_STRIP && !cw_strip_glyph_hit(w, hit.pane, x, y))
         {
            cw_dock_float_pane(w, hit.pane);
            return true;
         }
         return false;
      case WM_MOUSEMOVE:
         if (w->drag_gap >= 0)
         {
            RECT rc, sb;
            companion_rect_t client;
            int status_h = 0;
            bool vertical = VIDEO_SCALE_H(w->geom.gaps[w->drag_gap].rect.dims)
                          > VIDEO_SCALE_W(w->geom.gaps[w->drag_gap].rect.dims);
            GetClientRect(w->hwnd, &rc);
            if (w->status)
            {
               GetWindowRect(w->status, &sb);
               status_h = sb.bottom - sb.top;
            }
            client.pos  = VIDEO_POS_PACK(0, 0);
            client.dims = VIDEO_SCALE_PACK(rc.right,
                  rc.bottom - status_h < 0 ? 0 : rc.bottom - status_h);
            companion_dock_drag_gap(&w->dock, &w->geom, &w->dm, &client, w->drag_gap,
                  vertical ? x : y);
            cw_layout(w);
            return true;
         }
         if (w->drag_pane >= 0)
         {
            if (     !w->drag_moved
                  && abs(x - w->drag_start.x) < CW_S(w, 4)
                  && abs(y - w->drag_start.y) < CW_S(w, 4))
               return true;
            w->drag_moved = true;
            cw_drag_update(w, x, y);
            return true;
         }
         return false;
      case WM_LBUTTONUP:
         if (w->drag_gap >= 0)
         {
            w->drag_gap = -1;
            ReleaseCapture();
            return true;
         }
         if (w->drag_pane >= 0)
         {
            /* The drop first: ReleaseCapture() sends WM_CAPTURECHANGED,
             * which cancels a drag still in progress. */
            cw_drag_end(w, x, y, true);
            ReleaseCapture();
            return true;
         }
         return false;
      default:
         break;
   }
   return false;
}

/* The pointer, in the companion window's client, while a floating
 * pane's window is being dragged: a drop target over the docks shows
 * the marker (the strip drag's), elsewhere none. */
static void cw_float_moving(ui_companion_win32_wimp_t *w, enum companion_dock_id p)
{
   POINT pt;
   if (!GetCursorPos(&pt))
      return;
   ScreenToClient(w->hwnd, &pt);
   w->drag_pane  = (int)p;
   w->drag_moved = true;
   cw_drag_update(w, pt.x, pt.y);
   if (w->drop.kind == COMPANION_DOCK_DROP_FLOAT)
      w->drop_valid = false;
}

/* The drag ended: dock the pane where the marker was, or leave it
 * floating where it was put. */
static void cw_float_moved(ui_companion_win32_wimp_t *w, enum companion_dock_id p)
{
   if (w->drag_pane != (int)p)
      return;
   w->drag_pane = -1;
   if (w->drop_valid && w->drop.kind != COMPANION_DOCK_DROP_FLOAT)
   {
      w->last_side[p] = w->dock.area[p] == COMPANION_DOCK_FLOAT
         ? w->last_side[p] : w->dock.area[p];
      companion_dock_apply_drop(&w->dock, p, &w->drop, NULL);
   }
   w->drop_valid = false;
   cw_layout(w);
}

/* A floating pane's window: the pane's controls sit in it; the
 * controls' notifications go to the companion window's procedure as
 * if it were the parent; closing hides the pane (Qt's dock close);
 * a double-click on the caption docks it back (Qt's). */
static LRESULT CALLBACK cw_float_wndproc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   int p = (int)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
   switch (msg)
   {
      case WM_SIZE:
      case WM_MOVE:
         if (w && p >= 0 && p < COMPANION_DOCK_COUNT && w->floats[p] == hwnd)
         {
            RECT rc;
            if (!IsIconic(hwnd) && GetWindowRect(hwnd, &rc))
            {
               w->dock.floats[p].pos  = VIDEO_POS_PACK(rc.left, rc.top);
               w->dock.floats[p].dims = VIDEO_SCALE_PACK(rc.right - rc.left,
                     rc.bottom - rc.top);
            }
            if (msg == WM_SIZE)
            {
               GetClientRect(hwnd, &rc);
               cw_pane_layout(w, (enum companion_dock_id)p, &rc);
            }
            if (IsWindowVisible(hwnd))
               cw_dock_store(w);
         }
         return 0;
      /* Dragged by its caption over the companion window, the pane
       * docks where a strip drag would drop it, as Qt's floating docks
       * do: WM_MOVING tracks the pointer against the dock geometry and
       * shows the marker, WM_EXITSIZEMOVE applies the drop. */
      case WM_MOVING:
         if (w && p >= 0 && p < COMPANION_DOCK_COUNT && w->floats[p] == hwnd)
            cw_float_moving(w, (enum companion_dock_id)p);
         break;
      /* Apply the drop after the modal loop; docking may destroy it. */
      case WM_PAINT:
         {
            LRESULT result = DefWindowProc(hwnd, msg, wparam, lparam);
            win32_message_paint(hwnd);
            return result;
         }
      case WM_ENTERIDLE:
         win32_message_idle(hwnd);
         break;
      case WM_ENTERSIZEMOVE:
      case WM_ENTERMENULOOP:
         win32_sizemove_enter(hwnd);
         break;
      case WM_EXITMENULOOP:
         win32_sizemove_exit(hwnd);
         break;
      case WM_EXITSIZEMOVE:
         win32_sizemove_exit(hwnd);
         if (w && p >= 0 && p < COMPANION_DOCK_COUNT && w->floats[p] == hwnd)
            cw_float_moved(w, (enum companion_dock_id)p);
         break;
      case WM_DESTROY:
         win32_sizemove_abort(hwnd);
         break;
      case WM_CLOSE:
         win32_sizemove_abort(hwnd);
         if (w && p >= 0 && p < COMPANION_DOCK_COUNT)
            cw_dock_show_pane(w, (enum companion_dock_id)p, false);
         return 0;
      case WM_NCLBUTTONDBLCLK:
         if (w && wparam == HTCAPTION && p >= 0 && p < COMPANION_DOCK_COUNT)
         {
            cw_dock_redock_pane(w, (enum companion_dock_id)p);
            return 0;
         }
         break;
      case WM_COMMAND:
      case WM_NOTIFY:
      case WM_HSCROLL:
      case WM_VSCROLL:
      case WM_CONTEXTMENU:
      case WM_CTLCOLORSTATIC:
      case WM_CTLCOLOREDIT:
      case WM_CTLCOLORLISTBOX:
      case WM_MEASUREITEM:
      case WM_DRAWITEM:
         if (w && w->hwnd)
            return cw_wndproc(w->hwnd, msg, wparam, lparam);
         break;
      default:
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

/* Core information pane: the rows companion_core_core_info_rows()
 * produces for the running core, as a two-column list. Rebuilt when the
 * pane is shown and when the core changes. */
static void cw_info_fill(ui_companion_win32_wimp_t *w)
{
   struct string_list *keys, *values;
   size_t i;
   LVITEMA item;

   if (!w || !w->info || !w->dock.shown[COMPANION_DOCK_CORE_INFO])
      return;

   keys   = string_list_new();
   values = string_list_new();
   if (!keys || !values)
   {
      string_list_free(keys);
      string_list_free(values);
      return;
   }

   /* Qt shows the core picked in the Core combo (the entry's own or the
    * playlist default), not only the running one. */
   strlcpy(w->info_core, cw_combo_core_path(w), sizeof(w->info_core));
   companion_core_core_info_rows(w->info_core, keys, values);

   SendMessageA(w->info, WM_SETREDRAW, FALSE, 0);
   SendMessageA(w->info, LVM_DELETEALLITEMS, 0, 0);
   for (i = 0; i < keys->size; i++)
   {
      /* Qt renders each row as "Key: value" on one line; do the same in
       * a single column so nothing is cut at a column boundary. */
      char line[1024];
      const char *k = keys->elems[i].data   ? keys->elems[i].data   : "";
      const char *v = values->elems[i].data ? values->elems[i].data : "";
      if (*k && *v)
         snprintf(line, sizeof(line), "%s %s", k, v);
      else
         strlcpy(line, *k ? k : v, sizeof(line));
      memset(&item, 0, sizeof(item));
      item.mask     = LVIF_TEXT;
      item.iItem    = (int)i;
      item.pszText  = line;
      cw_lv_item(w->info, LVM_INSERTITEMA, 0, &item);
   }
   SendMessageA(w->info, WM_SETREDRAW, TRUE, 0);

   string_list_free(keys);
   string_list_free(values);
}

/* Scale @img to fit @maxw x @maxh preserving aspect, as a 32-bit DIB. */
static HBITMAP cw_boxart_scale(const struct texture_image *img,
      int maxw, int maxh, uint32_t bg)
{
   uint32_t *buf;
   HBITMAP bmp;
   int dw, dh, x, y;

   if (!img->pixels || !img->width || !img->height || maxw < 1 || maxh < 1)
      return NULL;

   dw = maxw;
   dh = (int)((unsigned)maxw * img->height / img->width);
   if (dh > maxh)
   {
      dh = maxh;
      dw = (int)((unsigned)maxh * img->width / img->height);
   }
   if (dw < 1) dw = 1;
   if (dh < 1) dh = 1;

   buf = (uint32_t*)malloc((size_t)dw * dh * sizeof(uint32_t));
   if (!buf)
      return NULL;
   for (y = 0; y < dh; y++)
   {
      const uint32_t *src = img->pixels
         + (size_t)((unsigned)y * img->height / dh) * img->width;
      uint32_t *dst = buf + (size_t)y * dw;
      for (x = 0; x < dw; x++)
      {
         /* Composite the source alpha over @bg so transparent PNGs (the
          * XMB icons) sit on the control colour rather than on black;
          * the result is opaque, which every comctl32 draws the same. */
         uint32_t s = src[(unsigned)x * img->width / dw];
         unsigned a = (s >> 24) & 0xff;
         if (a == 0xff || bg == 0)
            dst[x] = s | 0xff000000u;
         else
         {
            unsigned ia = 255 - a;
            unsigned r  = (((s >> 16) & 0xff) * a + ((bg >> 16) & 0xff) * ia) / 255;
            unsigned g  = (((s >>  8) & 0xff) * a + ((bg >>  8) & 0xff) * ia) / 255;
            unsigned b  = (( s        & 0xff) * a + ( bg        & 0xff) * ia) / 255;
            dst[x] = 0xff000000u | (r << 16) | (g << 8) | b;
         }
      }
   }
   bmp = cw_dib_from_argb(buf, VIDEO_SCALE_PACK(dw, dh));
   free(buf);
   return bmp;
}

/* Put engine pixels (@dims) into thumbnail pane @t's static control.
 * Frames of an animation arrive here at up to the container's rate:
 * keep one DIB section per pane and copy each frame into its pixels,
 * rather than creating and destroying a GDI object per frame. A new
 * size (the pane was resized, a different aspect) rebuilds it. */
static void cw_boxart_show(ui_companion_win32_wimp_t *w, int t,
      const uint32_t *bits, unsigned dims)
{
   if (!w->thumb_pane[t].bmp || !w->thumb_pane[t].bits
         || w->thumb_pane[t].dims != dims)
   {
      BITMAPINFO bmi;
      void *dst = NULL;
      HBITMAP bmp;
      bmi.bmiHeader.biSize          = sizeof(BITMAPINFOHEADER);
      bmi.bmiHeader.biWidth         = (LONG)VIDEO_SCALE_W(dims);
      bmi.bmiHeader.biHeight        = -(LONG)VIDEO_SCALE_H(dims); /* top-down */
      bmi.bmiHeader.biPlanes      = 1;
      bmi.bmiHeader.biBitCount      = 32;
      bmi.bmiHeader.biCompression   = BI_RGB;
      bmi.bmiHeader.biSizeImage     = 0;
      bmi.bmiHeader.biXPelsPerMeter = 0;
      bmi.bmiHeader.biYPelsPerMeter = 0;
      bmi.bmiHeader.biClrUsed       = 0;
      bmi.bmiHeader.biClrImportant  = 0;
      bmi.bmiColors[0].rgbBlue      = 0;
      bmi.bmiColors[0].rgbGreen     = 0;
      bmi.bmiColors[0].rgbRed       = 0;
      bmi.bmiColors[0].rgbReserved  = 0;
      bmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &dst, NULL, 0);
      if (!bmp || !dst)
      {
         if (bmp)
            DeleteObject(bmp);
         return;
      }
      SendMessageA(w->thumb_pane[t].ctl, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)bmp);
      if (w->thumb_pane[t].bmp)
         DeleteObject(w->thumb_pane[t].bmp);
      w->thumb_pane[t].bmp  = bmp;
      w->thumb_pane[t].bits = dst;
      w->thumb_pane[t].dims = dims;
   }
   /* GdiFlush: the DIB's pixels are written from this thread while GDI
    * may still be batching a draw of the previous frame from them. */
   GdiFlush();
   memcpy(w->thumb_pane[t].bits, bits,
         (size_t)VIDEO_SCALE_W(dims) * VIDEO_SCALE_H(dims) * 4);
   InvalidateRect(w->thumb_pane[t].ctl, NULL, FALSE);
}

/* Show the image at @path in thumbnail pane @t, tagged @id (entry
 * index, or a browse index with CW_BROWSE_ID). From the engine cache
 * at once, otherwise an urgent request that lands through
 * cw_thumb_done; the pane is cleared meanwhile. Never decodes on the
 * UI thread. A pane that is not on screen (hidden, or a tab that is
 * not raised) is left alone: it is refreshed when it comes up. */
static void cw_boxart_update_path(ui_companion_win32_wimp_t *w, int t,
      const char *path, long id)
{
   const uint32_t *bits;
   RECT rc;
   unsigned dims;
   bool same = false;
   HWND ctl  = w->thumb_pane[t].ctl;

   if (!w || !ctl || !IsWindowVisible(ctl))
      return;
   if (id == w->thumb_pane[t].entry)
   {
      /* After a notice the same file keeps its image and animation; a
       * pane still waiting is asked again (the cancel dropped it). */
      if (!w->thumb_pane[t].recheck)
         return;
      w->thumb_pane[t].recheck = false;
      if (string_is_equal(path ? path : "", w->thumb_pane[t].path))
      {
         if (w->thumb_pane[t].bits)
            return;
         same = true;
      }
   }
   if (!same)
   {
      w->thumb_pane[t].entry   = id;
      w->thumb_pane[t].recheck = false;
      strlcpy(w->thumb_pane[t].path, path ? path : "",
            sizeof(w->thumb_pane[t].path));

      /* Whatever was animating stops with the old selection. */
      if (w->thumbs_engine)
         companion_thumbs_animate_stop(w->thumbs_engine);

      /* Clear. A static control does not repaint on STM_SETIMAGE NULL
       * by itself (it keeps drawing the old image until invalidated),
       * so invalidate it; the old bitmap goes once it is no longer
       * set. */
      SendMessageA(ctl, STM_SETIMAGE, IMAGE_BITMAP, (LPARAM)NULL);
      if (w->thumb_pane[t].bmp)
      {
         DeleteObject(w->thumb_pane[t].bmp);
         w->thumb_pane[t].bmp = NULL;
      }
      w->thumb_pane[t].bits = NULL;
      w->thumb_pane[t].dims = 0;
      InvalidateRect(ctl, NULL, TRUE);
   }
   if (id < 0 || !w->thumbs_engine || string_is_empty(path))
      return;

   GetClientRect(ctl, &rc);
   if (rc.right < 5 || rc.bottom < 5)
      return;
   dims = VIDEO_SCALE_PACK(rc.right - 4, rc.bottom - 4);
   bits = companion_thumbs_get(w->thumbs_engine, path, dims);
   if (bits)
      cw_boxart_show(w, t, bits, dims);
   else
      companion_thumbs_request(w->thumbs_engine, path, dims,
            CW_TAG_MAKE(id, t), true, cw_sys_color_argb(COLOR_BTNFACE));
   /* And, like RetroArch's File Browser, an APNG / animated WEBP /
    * WEBM / MP4 plays in the pane: frames land through cw_thumb_done
    * with the same tag. A still animates nothing. */
   if (!same)
      companion_thumbs_animate(w->thumbs_engine, path, dims,
            CW_TAG_MAKE(id, t), cw_sys_color_argb(COLOR_BTNFACE));
}

/* Every thumbnail pane on screen shows playlist entry @entry, each
 * its own type. */
static void cw_boxart_update(ui_companion_win32_wimp_t *w, long entry)
{
   char path[PATH_MAX_LENGTH];
   char db_name[NAME_MAX_LENGTH];
   const struct playlist_entry *e = NULL;
   int t;

   if (!w)
      return;
   if (entry >= 0 && !w->browse_mode)
      e = companion_core_entry(w->core, (size_t)entry);
   if (e)
      companion_core_entry_thumbnail_system(w->core, (size_t)entry,
            db_name, sizeof(db_name));
   for (t = 0; t < 4; t++)
   {
      if (!e)
      {
         cw_boxart_update_path(w, t, NULL, -1);
         continue;
      }
      if (!companion_core_thumbnail_path(w->core, db_name, cw_thumb_subdir(t),
               !string_is_empty(e->label) ? e->label : path_basename(e->path),
               e->path, path, sizeof(path)))
         path[0] = '\0';
      cw_boxart_update_path(w, t, path, entry);
   }
}

/* File browser selection: an image file previews in every thumbnail
 * pane on screen, as in the Qt companion; anything else clears them. */
static void cw_boxart_browse(ui_companion_win32_wimp_t *w, long row)
{
   const char *fp = NULL;
   int t;
   if (!w)
      return;
   if (row >= 0 && (size_t)row < w->row_count)
   {
      fp = companion_core_browse_path(w->core, w->rows[row]);
      if (!fp || companion_core_browse_is_dir(w->core, w->rows[row])
            || image_texture_get_type(fp) == IMAGE_TYPE_NONE)
         fp = NULL;
   }
   for (t = 0; t < 4; t++)
      cw_boxart_update_path(w, t, fp, fp ? (long)(CW_BROWSE_ID | row) : -1);
}

/* The playlist-entry index behind the entries' focused row, or -1. */
static long cw_focused_entry(ui_companion_win32_wimp_t *w)
{
   LRESULT row = SendMessageA(w->entries, LVM_GETNEXTITEM,
         (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
   if (row < 0 || w->browse_mode || (size_t)row >= w->row_count)
      return -1;
   return (long)w->rows[row];
}

static void cw_boxart_toggle(ui_companion_win32_wimp_t *w)
{
   if (w)
      cw_dock_show_pane(w, COMPANION_DOCK_BOXART, !w->dock.shown[COMPANION_DOCK_BOXART]);
}

static void cw_info_toggle(ui_companion_win32_wimp_t *w)
{
   if (w)
      cw_dock_show_pane(w, COMPANION_DOCK_CORE_INFO, !w->dock.shown[COMPANION_DOCK_CORE_INFO]);
}

/* Append one log line to the EDIT: move the caret to the end and
 * replace the (empty) selection, which is the only O(line) append the
 * control offers. Newlines become CRLF as the control wants. */
/* Posted to the companion window with a heap copy of one log line.
 * RARCH_LOG runs on whatever thread logs - the video thread under
 * threaded video, a core's own workers - and the log edit belongs to
 * the run loop's thread. A SendMessage from another thread blocks until
 * that thread pumps, and it does not pump while it waits on the video
 * thread (video_thread_wait_reply), so the two deadlocked: seen as a
 * hang on F5 with threaded video + Vulkan. PostMessage never blocks. */
#define CW_WM_LOG_LINE    (WM_APP + 0x0510)
/* Same shape for the status bar. runloop_msg_queue_push() runs its
 * body on the main thread only - off-main callers ride the runloop
 * deferral - and PostMessage is still required: it is what makes
 * this safe from the wndproc's own reentry, and this thread must
 * never block toward the window (a SendMessage here can deadlock
 * against video_thread_wait_reply). */
#define CW_WM_STATUS_TEXT (WM_APP + 0x0511)
/* The core's options changed (ui_companion_driver_notify_core_options,
 * any thread): one posted wake for any number of changes. */
#define CW_WM_CORE_OPTIONS (WM_APP + 0x0512)
/* The window cycle: the toggle hotkey seen in a companion window (from
 * the keyboard hook, which must not do the work itself), and the focus
 * handed back once a quick menu window is gone (lparam: that window). */
#define CW_WM_CYCLE        (WM_APP + 0x0513)
#define CW_WM_CYCLE_FOCUS  (WM_APP + 0x0514)
/* The Controls window lays itself out again, from outside the
 * notification of the control that asked */
#define CW_WM_CONTROLS     (WM_APP + 0x0515)
/* Shader Options: look at the shader again */
#define CW_WM_SHADERS      (WM_APP + 0x0516)

/* Run loop thread only: put one line into the edit. */
static void cw_log_commit(ui_companion_win32_wimp_t *w, const char *line)
{
   LRESULT len;
   if (!w || !w->log)
      return;
   len = SendMessageA(w->log, WM_GETTEXTLENGTH, 0, 0);
   if (len > COMPANION_WIN32_LOG_MAX)
   {
      /* Drop the oldest half in one replacement. */
      SendMessageA(w->log, EM_SETSEL, 0, len / 2);
      cw_send_text(w->log, EM_REPLACESEL, FALSE, "");
      len = SendMessageA(w->log, WM_GETTEXTLENGTH, 0, 0);
   }
   SendMessageA(w->log, EM_SETSEL, len, len);
   cw_send_text(w->log, EM_REPLACESEL, FALSE, line);
}

/* Any thread. Converts, copies and posts; the wndproc commits. A full
 * queue drops the line rather than waiting. */
static void cw_log_append(ui_companion_win32_wimp_t *w, const char *msg)
{
   char *line;
   size_t i, j;

   if (!w || !w->hwnd || !w->log || !msg)
      return;
   if (!(line = (char*)malloc(1024 + 3)))
      return;

   for (i = 0, j = 0; msg[i] && j < 1024; i++)
   {
      if (msg[i] == '\n')
      {
         line[j++] = '\r';
         line[j++] = '\n';
      }
      else if (msg[i] != '\r')
         line[j++] = msg[i];
   }
   line[j] = '\0';

   if (!PostMessageA(w->hwnd, CW_WM_LOG_LINE, 0, (LPARAM)line))
      free(line);
}

/* Lines posted but not yet dispatched when the window goes away would
 * leak; drain them on the owning thread before DestroyWindow. */
static void cw_log_drain(HWND hwnd)
{
   MSG m;
   if (!hwnd)
      return;
   while (PeekMessageA(&m, hwnd, CW_WM_LOG_LINE, CW_WM_STATUS_TEXT, PM_REMOVE))
      free((char*)m.lParam);
}

static void cw_log_toggle(ui_companion_win32_wimp_t *w)
{
   if (w)
      cw_dock_show_pane(w, COMPANION_DOCK_LOG, !w->dock.shown[COMPANION_DOCK_LOG]);
}

/* --- companion_core -> Win32 callbacks -------------------------------- */

static void cw_on_playlists_changed(void *ud)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)ud;
   if (w && w->browse_mode)
      return; /* the left pane is showing folders; playlists refresh on return */
   cw_playlists_rebuild(w);

   /* Startup: open the playlist Qt would - desktop_menu_initial_playlist,
    * falling back to History. Once. */
   if (w && !w->started)
   {
      char initial[PATH_MAX_LENGTH];
      size_t i, n = companion_core_playlist_count(w->core);
      long pick   = -1;
      w->started  = true;

      strlcpy(initial, companion_core_pref_initial_playlist(w->core),
            sizeof(initial));
      if (initial[0])
      {
         for (i = 0; i < n && pick < 0; i++)
         {
            const char *p_i = companion_core_playlist_path(w->core, i);
            if (p_i && string_is_equal(p_i, initial))
               pick = (long)i;
         }
      }
      /* No (or unknown) start playlist: All Playlists, index 0, as the
       * Qt companion opens. */
      if (pick < 0 && n > 0)
         pick = 0;
      if (pick >= 0 && w->playlists)
      {
         ListView_SetItemState(w->playlists, (int)pick,
               LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
         ListView_EnsureVisible(w->playlists, (int)pick, FALSE);
         /* LVN_ITEMCHANGED from the above selects it through
          * cw_select_playlist. */
      }
   }
}

static void cw_on_playlist_changed(void *ud)
{
   cw_entries_rebuild((ui_companion_win32_wimp_t*)ud);
}

static void cw_on_status_message(void *ud, const char *msg,
      unsigned prio, unsigned duration, bool flush)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)ud;
   char *copy;
   size_t n;
   (void)prio; (void)duration; (void)flush;
   if (!w || !w->hwnd || !msg)
      return;
   n = strlen(msg) + 1;
   if (!(copy = (char*)malloc(n)))
      return;
   memcpy(copy, msg, n);
   if (!PostMessageA(w->hwnd, CW_WM_STATUS_TEXT, 0, (LPARAM)copy))
      free(copy);
}

static void cw_on_notify_refresh(void *ud)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)ud;
   if (w)
      companion_core_refresh_playlists(w->core);
}

static void cw_on_scan_finished(void *ud)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)ud;
   if (!w)
      return;
   companion_core_refresh_playlists(w->core);
   cw_status_set(w, "Scan finished.");
}

/* The listing landed (enumerated off the UI thread): rebuild the panes. */
static void cw_on_browse_changed(void *ud)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)ud;
   if (w && w->browse_mode)
      cw_browse_rebuild(w);
}

/* Rows without an image may have a stored match now: the next tick
 * asks for what is on screen again. A decode in flight is for the old
 * path, so it is dropped (new generation), and the panes, whose queued
 * requests the cancel drops too, are checked again. */
static void cw_on_thumbnails_changed(void *ud)
{
   size_t i;
   int t;
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)ud;
   if (!w || !w->thumb_idx || w->browse_mode)
      return;
   if (w->thumbs_engine)
      companion_thumbs_cancel(w->thumbs_engine);
   w->gen++;
   for (i = 0; i < w->row_count; i++)
      if (w->thumb_idx[i] < 0)
         w->thumb_idx[i] = 0;
   w->vis_first = w->vis_last = (size_t)-1;
   for (t = 0; t < 4; t++)
      w->thumb_pane[t].recheck = true;
   cw_boxart_update(w, cw_focused_entry(w));
}

static const companion_callbacks_t cw_callbacks = {
   cw_on_playlists_changed,
   cw_on_playlist_changed,
   cw_on_status_message,
   NULL, /* on_log_message */
   cw_on_notify_refresh,
   cw_on_scan_finished,
   NULL, /* on_thumbnail_downloaded */
   cw_on_browse_changed,
   cw_on_thumbnails_changed
};

/* --- Window procedure ------------------------------------------------- */

static void cw_select_playlist(ui_companion_win32_wimp_t *w)
{
   LRESULT sel = SendMessageA(w->playlists, LVM_GETNEXTITEM,
         (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
   if (sel < 0)
      return;
   if (w->tabs)
      SendMessageA(w->tabs, TCM_SETCURSEL, 0, 0);
   if (companion_core_select_playlist(w->core, (size_t)sel))
      cw_status_set(w, "Loading playlist...");
}

static void cw_cores_show(ui_companion_win32_wimp_t *w, const char *content);

/* Files dropped on the window (Qt's FileDropWidget / ThumbnailWidget):
 * an image dropped over the boxart pane becomes the selected entry's
 * thumbnail of the pane's type; anything else goes into the selected
 * playlist (directories walked). */
static void cw_drop_files(ui_companion_win32_wimp_t *w, HDROP drop)
{
   POINT pt;
   RECT rc;
   UINT i, n = cw_drop_count(drop);
   char **paths;
   int over_pane = -1; /* the thumbnail pane dropped on, if any */

   if (!n)
   {
      DragFinish(drop);
      return;
   }
   if (DragQueryPoint(drop, &pt))
   {
      int t;
      ClientToScreen(w->hwnd, &pt);
      for (t = 0; t < 4; t++)
         if (w->thumb_pane[t].ctl && IsWindowVisible(w->thumb_pane[t].ctl)
               && GetWindowRect(w->thumb_pane[t].ctl, &rc) && PtInRect(&rc, pt))
            over_pane = t;
   }
   paths = (char**)calloc(n, sizeof(char*));
   if (!paths)
   {
      DragFinish(drop);
      return;
   }
   for (i = 0; i < n; i++)
   {
      paths[i] = (char*)malloc(PATH_MAX_LENGTH);
      if (paths[i])
         cw_drop_path(drop, i, paths[i], PATH_MAX_LENGTH);
   }
   DragFinish(drop);

   if (over_pane >= 0 && paths[0] && image_texture_get_type(paths[0]) != IMAGE_TYPE_NONE
         && !w->browse_mode)
   {
      long entry = cw_focused_entry(w);
      const struct playlist_entry *e = entry >= 0
         ? companion_core_entry(w->core, (size_t)entry) : NULL;
      if (e)
      {
         char db_name[NAME_MAX_LENGTH], out[PATH_MAX_LENGTH];
         companion_core_entry_thumbnail_system(w->core, (size_t)entry,
               db_name, sizeof(db_name));
         if (companion_core_thumbnail_install(w->core, db_name,
                  cw_thumb_subdir(over_pane),
                  !string_is_empty(e->label) ? e->label : path_basename(e->path),
                  e->path, paths[0], out, sizeof(out)))
         {
            /* the file changed on disk: forget it and show it again */
            if (w->thumbs_engine)
               companion_thumbs_forget(w->thumbs_engine, out);
            w->thumb_pane[over_pane].entry = -2;
            cw_boxart_update(w, entry);
            cw_thumbs_reset(w, w->row_count);
            cw_status_set(w, "Thumbnail updated");
         }
         else
            cw_status_set(w, "Could not save the thumbnail");
      }
   }
   else if (!w->browse_mode)
   {
      const char *pl = companion_core_selected_playlist_path(w->core);
      size_t added   = pl ? companion_core_playlist_add_files(w->core, pl,
            (const char *const *)paths, n, NULL, NULL) : 0;
      char msg[96];
      snprintf(msg, sizeof(msg), "%u file(s) added", (unsigned)added);
      cw_status_set(w, added ? msg : "Nothing added (select a playlist first)");
   }
   for (i = 0; i < n; i++)
      free(paths[i]);
   free(paths);
}

/* Qt's "Add Files...": a multi-select picker into the selected playlist. */
static void cw_add_files_dialog(ui_companion_win32_wimp_t *w)
{
   char *buf = (char*)calloc(1, 65536);
   const char *pl = companion_core_selected_playlist_path(w->core);
   if (!buf || !pl || w->browse_mode)
   {
      free(buf);
      return;
   }
   if (cw_open_file(w->hwnd, "All files\0*.*\0",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ADD_FILES), NULL, false,
            OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY
            | OFN_ALLOWMULTISELECT | OFN_EXPLORER, buf, 65536))
   {
      /* dir\0file1\0file2\0\0 (the first string is the directory), or
       * a single full path */
      const char *p = buf + strlen(buf) + 1;
      const char **paths = NULL;
      size_t n = 0, cap = 0;
      char *full = (char*)malloc(PATH_MAX_LENGTH);
      if (!*p)
      {
         if ((paths = (const char**)malloc(sizeof(char*))))
         {
            paths[0] = buf;
            n = 1;
         }
      }
      else if (full)
      {
         while (*p)
         {
            char *fp;
            fill_pathname_join_special(full, buf, p, PATH_MAX_LENGTH);
            fp = strldup(full, strlen(full) + 1);
            if (n == cap)
            {
               /* Keep the old array on failure: add what was gathered. */
               const char **tmp = (const char**)realloc((void*)paths,
                     (cap ? cap * 2 : 8) * sizeof(char*));
               if (!tmp)
               {
                  free(fp);
                  break;
               }
               paths = tmp;
               cap   = cap ? cap * 2 : 8;
            }
            paths[n++] = fp;
            p += strlen(p) + 1;
         }
      }
      {
         size_t added = companion_core_playlist_add_files(w->core, pl, paths, n, NULL, NULL);
         char msg[96];
         snprintf(msg, sizeof(msg), "%u file(s) added", (unsigned)added);
         cw_status_set(w, msg);
      }
      if (n > 1 || (n == 1 && paths[0] != buf))
      {
         size_t i;
         for (i = 0; i < n; i++)
            free((void*)paths[i]);
      }
      free((void*)paths);
      free(full);
   }
   free(buf);
}

static void cw_run_with_combo(ui_companion_win32_wimp_t *w);

/* The search EDIT's subclass: Enter runs the focused entry, everything
 * else goes to the control. */
static LRESULT CALLBACK cw_search_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)GetWindowLongPtrA(hwnd, GWLP_USERDATA);
   if (w && msg == WM_KEYDOWN && wparam == VK_RETURN)
   {
      cw_run_with_combo(w);
      return 0;
   }
   if (w && msg == WM_CHAR && wparam == '\r')
      return 0;                    /* no beep for the swallowed Enter */
   return CwCallWindowProc(w ? w->search_proc : CwDefWindowProc, hwnd, msg, wparam, lparam);
}

/* --- Menu action lists (Manage Core Options, Overrides, presets) -------
 * A popup of the list as the menu builds it; the in-use file heads it,
 * greyed. Files are picked with the common dialog, names typed as the
 * file name of a save dialog in the folder the entry saves to. */
/* A common-dialog filter of one pattern: as its name, as its pattern,
 * then the empty pair that ends the list */
static void cw_filter(char *out, size_t len, const char *pattern)
{
   size_t n = strlcpy(out, pattern, (len - 1) / 2);
   if (n >= (len - 1) / 2)
      n = (len - 1) / 2 - 1;
   strlcpy(out + n + 1, pattern, n + 1);
   out[2 * n + 2] = '\0';
}

static void cw_actions_run(ui_companion_win32_wimp_t *w, HWND owner,
      size_t i)
{
   /* the folder to start in, then the file picked, in one buffer */
   char path[PATH_MAX_LENGTH];
   char pattern[32];
   char filter[64];
   enum companion_action_kind kind;
   const char *label = companion_core_action(w->core, i, &kind, NULL, 0);
   const char *ext;

   if (!label)
      return;
   if (kind == COMPANION_ACTION_RUN)
   {
      companion_core_action_run(w->core, i, NULL);
      return;
   }
   ext = companion_core_action_browse(w->core, i, path, sizeof(path));
   snprintf(pattern, sizeof(pattern), "*.%s", (ext && *ext) ? ext : "*");
   cw_filter(filter, sizeof(filter), pattern);
   if (!cw_open_file(owner, filter, label, path,
            kind == COMPANION_ACTION_NAME,
            OFN_PATHMUSTEXIST | OFN_HIDEREADONLY
            | (kind == COMPANION_ACTION_NAME ? OFN_OVERWRITEPROMPT
               : OFN_FILEMUSTEXIST), path, sizeof(path)))
      return;
   if (kind == COMPANION_ACTION_NAME)
   {
      /* the entry saves under its own folder: only the name is kept,
       * moved down in place */
      const char *base = path_basename(path);
      if (base != path)
         memmove(path, base, strlen(base) + 1);
      if (strlen(path) >= NAME_MAX_LENGTH)
         path[NAME_MAX_LENGTH - 1] = '\0';
      path_remove_extension(path);
   }
   companion_core_action_run(w->core, i, path);
}

static void cw_actions_popup(ui_companion_win32_wimp_t *w, HWND owner,
      HWND anchor, enum companion_action_list which)
{
   size_t i, n;
   RECT rc;
   int cmd;
   HMENU menu = CreatePopupMenu();
   if (!menu)
      return;
   n = companion_core_actions_build(w->core, which);
   for (i = 0; i < n && IDM_CW_ACTION_FIRST + i <= IDM_CW_ACTION_LAST; i++)
   {
      char text[NAME_MAX_LENGTH * 2];
      char value[NAME_MAX_LENGTH];
      enum companion_action_kind kind;
      const char *label = companion_core_action(w->core, i, &kind,
            value, sizeof(value));
      if (!label)
         continue;
      if (kind == COMPANION_ACTION_INFO)
      {
         snprintf(text, sizeof(text), "%s: %s", label, value);
         cw_append_menu(menu, MF_STRING | MF_GRAYED, 0, text);
         cw_append_menu(menu, MF_SEPARATOR, 0, NULL);
         continue;
      }
      snprintf(text, sizeof(text), "%s%s", label,
            kind == COMPANION_ACTION_RUN ? "" : "...");
      cw_append_menu(menu, MF_STRING, (UINT)(IDM_CW_ACTION_FIRST + i), text);
   }
   GetWindowRect(anchor, &rc);
   cmd = (int)TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_BOTTOMALIGN
         | TPM_RETURNCMD | TPM_RIGHTBUTTON, rc.left, rc.top, 0, owner, NULL);
   DestroyMenu(menu);
   if (cmd >= IDM_CW_ACTION_FIRST && cmd <= IDM_CW_ACTION_LAST)
      cw_actions_run(w, owner, (size_t)(cmd - IDM_CW_ACTION_FIRST));
}

/* --- Core Options window (Qt's Core Options dialog) -------------------
 * Native controls in a scrolled body, laid out as Qt's form: the active
 * options file and Manage Core Options on top; a push-like button per
 * category that opens its options; on each option a description, a
 * drop-down of its values and Reset; below, the Overrides button and the
 * override files in effect, a click on one opens it. Which categories
 * are open and when the layout is stale come from the companion. Values
 * are written when the core flushes, as the menu's are. */

/* A control of a scrolled body, in the GUI font */
static HWND cw_body_ctl(HWND body, const char *cls,
      const char *text, DWORD style, DWORD ex_style, int id,
      int x, int y, int cx, int cy)
{
   HWND h = cw_create(ex_style, cls, text,
         WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style,
         x, y, cx, cy, body, (HMENU)(UINT_PTR_COMPAT)id,
         GetModuleHandleA(NULL), NULL);
   if (h)
      SendMessageA(h, WM_SETFONT,
            (WPARAM)GetStockObject(DEFAULT_GUI_FONT), TRUE);
   return h;
}

static HWND cw_opts_ctl(ui_companion_win32_wimp_t *w, const char *cls,
      const char *text, DWORD style, DWORD ex_style, int id,
      int x, int y, int cx, int cy)
{
   return cw_body_ctl(w->opts_body, cls, text, style, ex_style, id,
         x, y, cx, cy);
}

/* "<label>: <file>" for the file in use by action list @which */
/* "label: file" of a list's file in effect; false when it has none */
static bool cw_file_text(const char *label, const char *file,
      char *text, size_t len)
{
   if (!label || !file)
      return false;
   snprintf(text, len, "%s: %s", label, file);
   return true;
}

/* The option's own description, on hover */
static void cw_body_tip(HWND tips, HWND body, HWND ctl, const char *info)
{
   CW_AW(TOOLINFOA, TOOLINFOW) ti;
   cw_tchar *t;
   if (!tips || !ctl || !info || !*info)
      return;
   t = cw_t(info);
   memset(&ti, 0, sizeof(ti));
   /* The v1 size: every comctl32 back to Windows 95 takes it. */
#ifdef TTTOOLINFOA_V1_SIZE
   ti.cbSize   = CW_AW(TTTOOLINFOA_V1_SIZE, TTTOOLINFOW_V1_SIZE);
#else
   ti.cbSize   = sizeof(ti);
#endif
   ti.uFlags   = TTF_IDISHWND | TTF_SUBCLASS;
   ti.hwnd     = body;
   ti.uId      = (UINT_PTR_COMPAT)ctl;
   ti.lpszText = t;
   SendMessageA(tips, CW_AW(TTM_ADDTOOLA, TTM_ADDTOOLW), 0,
         (LPARAM)&ti);
   free(t);
}

static void cw_opts_tip(ui_companion_win32_wimp_t *w, HWND ctl,
      const char *info)
{
   cw_body_tip(w->opts_tips, w->opts_body, ctl, info);
}

/* Moves the body to @pos pixels down its content, within what there is,
 * and sets the frame's scroll bar to match */
static int cw_body_scroll_to(HWND frame, HWND body, int content, int pos)
{
   RECT rc;
   SCROLLINFO si;
   int max, height;
   GetClientRect(frame, &rc);
   max = content - rc.bottom;
   if (max < 0)
      max = 0;
   if (pos > max)
      pos = max;
   if (pos < 0)
      pos = 0;
   height = content > rc.bottom ? content : rc.bottom;
   SetWindowPos(body, NULL, 0, -pos, rc.right, height,
         SWP_NOZORDER | SWP_NOACTIVATE);
   memset(&si, 0, sizeof(si));
   si.cbSize = sizeof(si);
   si.fMask  = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
   si.nMax   = content > 0 ? content - 1 : 0;
   si.nPage  = (UINT)rc.bottom;
   si.nPos   = pos;
   SetScrollInfo(frame, SB_VERT, &si, TRUE);
   RedrawWindow(body, NULL, NULL, RDW_INVALIDATE | RDW_ERASE
         | RDW_ALLCHILDREN | RDW_UPDATENOW);
   return pos;
}

/* A scroll bar or wheel message of the frame: where the body goes */
static int cw_body_scroll_msg(ui_companion_win32_wimp_t *w, HWND frame,
      int content, int pos, UINT msg, WPARAM wparam)
{
   int line = CW_S(w, 30);
   if (msg == WM_MOUSEWHEEL)
      return pos - (int)((short)HIWORD(wparam)) * 3 * line / WHEEL_DELTA;
   {
      SCROLLINFO si;
      memset(&si, 0, sizeof(si));
      si.cbSize = sizeof(si);
      si.fMask  = SIF_ALL;
      GetScrollInfo(frame, SB_VERT, &si);
      switch (LOWORD(wparam))
      {
         case SB_LINEUP:        return pos - line;
         case SB_LINEDOWN:      return pos + line;
         case SB_PAGEUP:        return pos - (int)si.nPage;
         case SB_PAGEDOWN:      return pos + (int)si.nPage;
         case SB_THUMBTRACK:
         case SB_THUMBPOSITION: return si.nTrackPos;
         case SB_TOP:           return 0;
         case SB_BOTTOM:        return content;
         default:               break;
      }
   }
   return pos;
}

static void cw_opts_scroll_to(ui_companion_win32_wimp_t *w, int pos)
{
   w->opts_scroll = cw_body_scroll_to(w->opts_hwnd, w->opts_body,
         w->opts_height, pos);
}

/* A drop-down that is not open leaves the wheel to the window, or
 * scrolling the list would change the option the pointer passes over */
static LRESULT CALLBACK cw_opts_combo_proc(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   if (     w && msg == WM_MOUSEWHEEL
         && !SendMessageA(hwnd, CB_GETDROPPEDSTATE, 0, 0))
      return SendMessageA(GetParent(GetParent(hwnd)), WM_MOUSEWHEEL,
            wparam, lparam);
   return CwCallWindowProc(w && w->opts_combo_proc
         ? w->opts_combo_proc : CwDefWindowProc, hwnd, msg, wparam, lparam);
}

/* Lays the whole window out again from the companion's rows */
static void cw_opts_build(ui_companion_win32_wimp_t *w,
      const companion_option_extras_t *ex, uint32_t extras)
{
   RECT rc;
   HWND c;
   companion_option_row_t row;
   char text[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   const char *layer;
   size_t r, n, len;
   bool open = true;
   int width, y, lw, cx, rw, bw;
   int m     = CW_S(w, 8);
   int pitch = CW_S(w, 30);
   int h     = CW_S(w, 24);

   if (!w->opts_body)
      return;
   GetClientRect(w->opts_hwnd, &rc);
   width = rc.right > CW_S(w, 240) ? rc.right : CW_S(w, 240);
   SendMessageA(w->opts_body, WM_SETREDRAW, FALSE, 0);
   if (w->opts_tips)
      DestroyWindow(w->opts_tips);
   while ((c = GetWindow(w->opts_body, GW_CHILD)))
      DestroyWindow(c);
   w->opts_tips = cw_create(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL,
         WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
         CW_USEDEFAULT, CW_USEDEFAULT, w->opts_hwnd, NULL,
         GetModuleHandleA(NULL), NULL);
   if (w->opts_tips)
      SendMessageA(w->opts_tips, TTM_SETMAXTIPWIDTH, 0, CW_S(w, 420));
   companion_core_option_take_changed(w->core);

   y  = m;
   bw = CW_S(w, 170);
   if (ex->options)
   {
      if (cw_file_text(ex->options_label, ex->options_file, text, sizeof(text)))
         cw_opts_ctl(w, "STATIC", text, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX
               | SS_ENDELLIPSIS, 0, IDC_CW_OPTS_FILE, m, y,
               width - 3 * m - bw, h);
      cw_opts_ctl(w, "BUTTON",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_OPTION_OVERRIDE_LIST),
            WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_OPTS_MANAGE,
            width - m - bw, y, bw, h);
      y += pitch;
   }

   lw = (width - 2 * m) * 2 / 5;
   rw = CW_S(w, 56);
   cx = m + lw + CW_S(w, 4);
   n  = companion_core_option_rows(w->core, &w->opts_serial);
   if (n > CW_OPTS_ROW_MAX)
      n = CW_OPTS_ROW_MAX;
   for (r = 0; r < n; r++)
   {
      int id, indent;
      HWND label, combo;
      size_t v, nv;
      if (!companion_core_option_row(w->core, r, &row))
         break;
      id = IDC_CW_OPTS_ROW_FIRST + 2 * (int)r;
      if (row.kind == COMPANION_OPTION_ROW_CATEGORY)
      {
         open = companion_core_option_category_open(w->core, row.key);
         c    = cw_opts_ctl(w, "BUTTON", row.desc, WS_TABSTOP
               | BS_AUTOCHECKBOX | BS_PUSHLIKE, 0, id, m, y, width - 2 * m, h);
         if (c)
            SendMessageA(c, BM_SETCHECK, open ? BST_CHECKED : BST_UNCHECKED, 0);
         cw_opts_tip(w, c, row.info);
         y += pitch;
         continue;
      }
      /* the options of a closed category are not laid out */
      if (row.heading != (size_t)-1 && !open)
         continue;
      indent = row.heading != (size_t)-1 ? CW_S(w, 12) : 0;
      label  = cw_opts_ctl(w, "STATIC", row.desc, SS_LEFT | SS_CENTERIMAGE
            | SS_NOPREFIX | SS_NOTIFY | SS_ENDELLIPSIS, 0, IDC_CW_OPTS_LABEL,
            m + indent, y, lw - indent, h);
      combo  = cw_opts_ctl(w, "COMBOBOX", "", WS_TABSTOP | WS_VSCROLL
            | CBS_DROPDOWNLIST, 0, id, cx, y, width - m - rw - CW_S(w, 4) - cx,
            h + CW_S(w, 200));
      if (combo)
      {
         WNDPROC prev = (WNDPROC)CwSetWindowLongPtr(combo, GWLP_WNDPROC,
               (LONG_PTR)cw_opts_combo_proc);
         if (!w->opts_combo_proc)
            w->opts_combo_proc = prev;
         nv = companion_core_option_value_count(w->core, row.option);
         for (v = 0; v < nv; v++)
            cw_send_text(combo, CB_ADDSTRING, 0,
                  companion_core_option_value_label(w->core, row.option, v));
         SendMessageA(combo, CB_SETCURSEL,
               companion_core_option_current(w->core, row.option), 0);
      }
      cw_opts_tip(w, label, row.info);
      cw_opts_tip(w, combo, row.info);
      cw_opts_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET),
            WS_TABSTOP | BS_PUSHBUTTON, 0, id + 1, width - m - rw, y, rw, h);
      y += pitch;
   }
   if (!n)
   {
      cw_opts_ctl(w, "STATIC", msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_NO_CORE_OPTIONS_AVAILABLE),
            SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX, 0, IDC_CW_OPTS_LABEL,
            m, y, width - 2 * m, h);
      y += pitch;
   }

   if (ex->overrides)
   {
      int i;
      y += m / 2;
      cw_opts_ctl(w, "STATIC", "", SS_ETCHEDHORZ, 0, IDC_CW_OPTS_LABEL,
            m, y, width - 2 * m, 2);
      y += m;
      bw = CW_S(w, 110);
      if (cw_file_text(ex->overrides_label, ex->overrides_file, text,
               sizeof(text)))
         cw_opts_ctl(w, "STATIC", text, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX
               | SS_ENDELLIPSIS, 0, IDC_CW_OPTS_OVR_FILE, m, y,
               width - 3 * m - bw, h);
      cw_opts_ctl(w, "BUTTON",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QUICK_MENU_OVERRIDE_OPTIONS),
            WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_OPTS_OVERRIDES,
            width - m - bw, y, bw, h);
      y += pitch;
      /* each file in effect, in the order applied */
      for (i = 0; i <= IDC_CW_OPTS_LINK_LAST - IDC_CW_OPTS_LINK_FIRST
            && (len = companion_core_override_layer(w->core, (size_t)i,
                  &layer)); i++)
      {
         if (len >= sizeof(text))
            len = sizeof(text) - 1;
         memcpy(text, layer, len);
         text[len] = '\0';
         cw_opts_ctl(w, "STATIC", text, SS_LEFT | SS_NOPREFIX | SS_NOTIFY
               | SS_ENDELLIPSIS, 0, IDC_CW_OPTS_LINK_FIRST + i, m, y,
               width - 2 * m, CW_S(w, 18));
         y += CW_S(w, 20);
      }
   }

   w->opts_height = y + m;
   w->opts_extras = extras;
   w->opts_built  = true;
   cw_opts_scroll_to(w, w->opts_scroll);
   SendMessageA(w->opts_body, WM_SETREDRAW, TRUE, 0);
   RedrawWindow(w->opts_body, NULL, NULL,
         RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

/* The values and file names as they are now, without laying out again */
static void cw_opts_sync(ui_companion_win32_wimp_t *w,
      const companion_option_extras_t *ex)
{
   size_t r, n;
   HWND c;
   char text[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   n = companion_core_option_rows(w->core, NULL);
   if (n > CW_OPTS_ROW_MAX)
      n = CW_OPTS_ROW_MAX;
   for (r = 0; r < n; r++)
   {
      companion_option_row_t row;
      size_t now;
      if (!companion_core_option_row(w->core, r, &row))
         break;
      if (     row.kind != COMPANION_OPTION_ROW_OPTION
            || !(c = GetDlgItem(w->opts_body,
                  IDC_CW_OPTS_ROW_FIRST + 2 * (int)r)))
         continue;
      now = companion_core_option_current(w->core, row.option);
      if ((size_t)SendMessageA(c, CB_GETCURSEL, 0, 0) != now)
         SendMessageA(c, CB_SETCURSEL, now, 0);
   }
   if (     (c = GetDlgItem(w->opts_body, IDC_CW_OPTS_FILE))
         && cw_file_text(ex->options_label, ex->options_file, text,
            sizeof(text)))
      cw_set_text(c, text);
   if (     (c = GetDlgItem(w->opts_body, IDC_CW_OPTS_OVR_FILE))
         && cw_file_text(ex->overrides_label, ex->overrides_file, text,
            sizeof(text)))
      cw_set_text(c, text);
}

/* The core's options changed, or the window is shown: values move in
 * place; a new layout or other files lay it out again */
static void cw_opts_refresh(ui_companion_win32_wimp_t *w)
{
   unsigned serial;
   uint32_t extras;
   companion_option_extras_t ex;
   if (!w->opts_body)
      return;
   companion_core_option_rows(w->core, &serial);
   /* the Manage and Overrides lists built once, for both paths */
   extras = companion_core_option_extras(w->core, &ex);
   if (     !w->opts_built
         || serial != w->opts_serial
         || extras != w->opts_extras)
      cw_opts_build(w, &ex, extras);
   else
   {
      companion_core_option_take_changed(w->core);
      cw_opts_sync(w, &ex);
   }
}

static void cw_window_persist(ui_companion_win32_wimp_t *w, HWND hwnd,
      enum companion_window id);

/* --- Window cycle (companion_core_cycle_*) --------------------------- */

static void cw_opts_show(ui_companion_win32_wimp_t *w);
static void cw_ctl_show(ui_companion_win32_wimp_t *w);
static void cw_shp_show(ui_companion_win32_wimp_t *w);
static void cw_cht_show(ui_companion_win32_wimp_t *w);

static enum companion_cycle_window cw_cycle_window_of(
      const ui_companion_win32_wimp_t *w, HWND hwnd)
{
   if (!w || !hwnd)
      return COMPANION_CYCLE_INACTIVE;
   if (hwnd == w->hwnd)
      return COMPANION_CYCLE_MAIN;
   if (hwnd == w->opts_hwnd)
      return COMPANION_CYCLE_CORE_OPTIONS;
   if (hwnd == w->ctl_hwnd)
      return COMPANION_CYCLE_CONTROLS;
   if (hwnd == w->shp_hwnd)
      return COMPANION_CYCLE_SHADERS;
   if (hwnd == w->cht_hwnd)
      return COMPANION_CYCLE_CHEATS;
   return COMPANION_CYCLE_INACTIVE;
}

static HWND cw_cycle_hwnd(const ui_companion_win32_wimp_t *w,
      enum companion_cycle_window window)
{
   switch (window)
   {
      case COMPANION_CYCLE_MAIN:         return w->hwnd;
      case COMPANION_CYCLE_CORE_OPTIONS: return w->opts_hwnd;
      case COMPANION_CYCLE_CONTROLS:     return w->ctl_hwnd;
      case COMPANION_CYCLE_SHADERS:      return w->shp_hwnd;
      case COMPANION_CYCLE_CHEATS:       return w->cht_hwnd;
      default:                           break;
   }
   return NULL;
}

/* Behind every other window, the video's among them */
static void cw_cycle_lower(HWND hwnd)
{
   SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0,
         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

/* A toggle press; false with the cycle off (the plain toggle then) */
static bool cw_cycle_step(ui_companion_win32_wimp_t *w, bool from_retroarch)
{
   enum companion_cycle_window show, hide;
   HWND old;
   if (!companion_core_cycle_step(w->core, from_retroarch,
            COMPANION_CYCLE_MASK(COMPANION_CYCLE_MAIN)
          | COMPANION_CYCLE_MASK(COMPANION_CYCLE_CORE_OPTIONS)
          | COMPANION_CYCLE_MASK(COMPANION_CYCLE_CONTROLS)
          | COMPANION_CYCLE_MASK(COMPANION_CYCLE_SHADERS)
          | (companion_cheats_available()
             ? COMPANION_CYCLE_MASK(COMPANION_CYCLE_CHEATS) : 0), &show, &hide))
      return false;
   switch (show)
   {
      case COMPANION_CYCLE_CORE_OPTIONS:
         cw_opts_show(w);
         cw_cycle_lower(w->hwnd);
         break;
      case COMPANION_CYCLE_CONTROLS:
         cw_ctl_show(w);
         cw_cycle_lower(w->hwnd);
         break;
      case COMPANION_CYCLE_SHADERS:
         cw_shp_show(w);
         cw_cycle_lower(w->hwnd);
         break;
      case COMPANION_CYCLE_CHEATS:
         cw_cht_show(w);
         cw_cycle_lower(w->hwnd);
         break;
      default:
         ShowWindow(w->hwnd, SW_SHOW);
         SetForegroundWindow(w->hwnd);
         break;
   }
   /* Hidden after the next is up, so the main window never shows
    * between two quick menu windows */
   if ((old = cw_cycle_hwnd(w, hide)))
      ShowWindow(old, SW_HIDE);
   companion_core_cycle_step_done(w->core);
   return true;
}

/* WM_SHOWWINDOW of a quick menu window: hidden, by any of its ways out */
static void cw_cycle_hidden(ui_companion_win32_wimp_t *w, HWND hwnd)
{
   unsigned todo;
   if (!w)
      return;
   todo = companion_core_cycle_window_hidden(w->core,
         cw_cycle_window_of(w, hwnd), GetForegroundWindow() == hwnd);
   if (todo & COMPANION_CYCLE_LOWER_MAIN)
      cw_cycle_lower(w->hwnd);
   if (todo & COMPANION_CYCLE_RETURN_FOCUS)
      PostMessageA(w->hwnd, CW_WM_CYCLE_FOCUS, 0, (LPARAM)hwnd);
}

/* WM_ACTIVATE of a cycle window: focus gone to a window that is not one
 * of the cycle's (the video's, another program's) starts it over */
static void cw_cycle_activate(ui_companion_win32_wimp_t *w,
      WPARAM wparam, LPARAM lparam)
{
   if (     w
         && LOWORD(wparam) == WA_INACTIVE
         && cw_cycle_window_of(w, (HWND)lparam) == COMPANION_CYCLE_INACTIVE)
      companion_core_cycle_deactivate(w->core);
}

/* A key message's RETROK_*, as RetroArch's own window procedure reads
 * it (win32_common.c): the scancode in lparam's bits 16-23, 0x80 added
 * for an extended key, through rarch_key_map_win32 (scancodes, not
 * virtual keys) looked up once into 256 entries */
static unsigned cw_key_to_retrok(WPARAM vk, LPARAM lparam)
{
   static uint16_t lut[256];
   static bool lut_built;
   unsigned scancode = (unsigned)((lparam >> 16) & 0xff);
   bool extended     = ((lparam >> 24) & 0x1) ? true : false;
   if (!lut_built)
   {
      size_t i;
      for (i = 0; rarch_key_map_win32[i].rk != RETROK_UNKNOWN; i++)
         if (rarch_key_map_win32[i].sym < 256 && !lut[rarch_key_map_win32[i].sym])
            lut[rarch_key_map_win32[i].sym] = (uint16_t)rarch_key_map_win32[i].rk;
      lut_built = true;
   }
   /* NumLock vs Pause correction, as there */
   if (scancode == 0x45 && (vk == VK_NUMLOCK || vk == VK_PAUSE))
      extended = !extended;
   if (extended)
      scancode |= 0x80;
   return lut[scancode & 0xff];
}

/* Keys reach whichever control has the focus, in any of the companion's
 * windows; a thread hook sees them all, as Qt's application event filter
 * does. Only key messages of this thread come here. */
static LRESULT CALLBACK cw_cycle_keyboard_hook(int code, WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   if (     code == HC_ACTION
         && w
         && !w->ctl.detecting
         && cw_cycle_window_of(w, GetForegroundWindow()) != COMPANION_CYCLE_INACTIVE)
   {
      bool down = !(lparam & 0x80000000L);
      /* bit 30: the key was down already, an auto-repeat */
      if (     !(down && (lparam & 0x40000000L))
            && companion_core_cycle_key(w->core, cw_key_to_retrok(wparam, lparam), down))
      {
         PostMessageA(w->hwnd, CW_WM_CYCLE, 0, 0);
         return 1;
      }
   }
   return CallNextHookEx(NULL, code, wparam, lparam);
}

/* The scrolled body the controls sit in: what the controls report goes
 * on to the window */
static LRESULT CALLBACK cw_opts_body_proc(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_COMMAND:
      case WM_CTLCOLORSTATIC:
         if (w && w->opts_hwnd)
            return SendMessageA(w->opts_hwnd, msg, wparam, lparam);
         break;
      default:
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

/* Opens an override file with whatever the system has for it */
static void cw_opts_open_link(ui_companion_win32_wimp_t *w, size_t i)
{
   const char *layer;
   char path[PATH_MAX_LENGTH];
   cw_tchar *t;
   size_t len = companion_core_override_layer(w->core, i, &layer);
   if (!len || len >= sizeof(path))
      return;
   memcpy(path, layer, len);
   path[len] = '\0';
   t = cw_t(path);
   CW_AW(ShellExecuteA, ShellExecuteW)(w->opts_hwnd, CW_AW("open", L"open"),
         t, NULL, NULL, SW_SHOWNORMAL);
   free(t);
}

static void cw_opts_command(ui_companion_win32_wimp_t *w, int id, int code,
      HWND ctl)
{
   companion_option_row_t row;
   size_t r;
   if (id == IDC_CW_OPTS_MANAGE || id == IDC_CW_OPTS_OVERRIDES)
   {
      cw_actions_popup(w, w->opts_hwnd, ctl, id == IDC_CW_OPTS_MANAGE
            ? COMPANION_ACTIONS_CORE_OPTIONS : COMPANION_ACTIONS_OVERRIDES);
      w->opts_built = false;
      cw_opts_refresh(w);
      return;
   }
   if (id >= IDC_CW_OPTS_LINK_FIRST && id <= IDC_CW_OPTS_LINK_LAST)
   {
      if (code == STN_CLICKED)
         cw_opts_open_link(w, (size_t)(id - IDC_CW_OPTS_LINK_FIRST));
      return;
   }
   if (     id < IDC_CW_OPTS_ROW_FIRST
         || id >= IDC_CW_OPTS_ROW_FIRST + 2 * CW_OPTS_ROW_MAX)
      return;
   r = (size_t)(id - IDC_CW_OPTS_ROW_FIRST) / 2;
   if (!companion_core_option_row(w->core, r, &row))
   {
      /* the options moved on under the window */
      cw_opts_refresh(w);
      return;
   }
   if (row.kind == COMPANION_OPTION_ROW_CATEGORY)
   {
      if (code == BN_CLICKED)
      {
         companion_core_option_category_set_open(w->core, row.key,
               SendMessageA(ctl, BM_GETCHECK, 0, 0) == BST_CHECKED);
         w->opts_built = false;
         cw_opts_refresh(w);
      }
   }
   else if ((id - IDC_CW_OPTS_ROW_FIRST) & 1)
   {
      if (code == BN_CLICKED)
      {
         companion_option_extras_t ex;
         companion_core_option_reset(w->core, row.option);
         companion_core_option_extras(w->core, &ex);
         cw_opts_sync(w, &ex);
      }
   }
   else if (code == CBN_SELCHANGE)
   {
      LRESULT sel = SendMessageA(ctl, CB_GETCURSEL, 0, 0);
      if (sel >= 0)
         companion_core_option_set(w->core, row.option, (size_t)sel);
   }
}

static LRESULT CALLBACK cw_opts_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_SHOWWINDOW:
         if (!wparam)
            cw_cycle_hidden(w, hwnd);
         break;
      case WM_ACTIVATE:
         cw_cycle_activate(w, wparam, lparam);
         break;
      case WM_EXITSIZEMOVE:
         cw_window_persist(w, hwnd, COMPANION_WINDOW_CORE_OPTIONS);
         break;
      case WM_SIZE:
         if (w && w->opts_body && wparam != SIZE_MINIMIZED)
         {
            w->opts_built = false;
            cw_opts_refresh(w);
         }
         return 0;
      case WM_VSCROLL:
      case WM_MOUSEWHEEL:
         if (w && w->opts_body)
            cw_opts_scroll_to(w, cw_body_scroll_msg(w, hwnd, w->opts_height,
                     w->opts_scroll, msg, wparam));
         return 0;
      case WM_CTLCOLORSTATIC:
         {
            int id = GetDlgCtrlID((HWND)lparam);
            if (id >= IDC_CW_OPTS_LINK_FIRST && id <= IDC_CW_OPTS_LINK_LAST)
            {
               SetTextColor((HDC)wparam, cw_is_dark()
                     ? cw_color(COLOR_HIGHLIGHT) : RGB(0, 0, 255));
               SetBkMode((HDC)wparam, TRANSPARENT);
               return (LRESULT)cw_brush(COLOR_BTNFACE);
            }
         }
         break;
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_COMMAND:
         if (!w)
            break;
         if (LOWORD(wparam) == IDCANCEL)
         {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
         }
         cw_opts_command(w, LOWORD(wparam), HIWORD(wparam), (HWND)lparam);
         return 0;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

/* Shared shape of the two secondary windows: class, frame, list. */
/* A list view's info tip is one line however long unless its tooltip
 * control is given a maximum width; give it one so a paragraph wraps
 * instead of running off the screen. The control exists once the
 * extended style is set; a missing one is harmless. */
static void cw_infotip_wrap(ui_companion_win32_wimp_t *w, HWND list)
{
   HWND tip = (HWND)SendMessageA(list, LVM_GETTOOLTIPS, 0, 0);
   if (tip)
      SendMessageA(tip, TTM_SETMAXTIPWIDTH, 0, CW_S(w, 420));
}

static HWND cw_table_window(ui_companion_win32_wimp_t *w, const char *cls,
      WNDPROC proc, const char *title, int width, HWND *list_out, int list_id,
      DWORD list_style)
{
   HINSTANCE inst = GetModuleHandleA(NULL);
   WNDCLASSA wc;
   HWND hwnd;
   wc.lpfnWndProc   = proc;
   wc.hInstance     = inst;
   wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
   wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
   wc.lpszClassName = cls;
   wc.style         = 0;
   wc.cbClsExtra    = 0;
   wc.cbWndExtra    = 0;
   wc.hIcon         = NULL;
   wc.lpszMenuName  = NULL;
   cw_register_class(&wc);
   hwnd = cw_create(WS_EX_TOOLWINDOW, cls, title, WS_OVERLAPPEDWINDOW,
         CW_USEDEFAULT, CW_USEDEFAULT, CW_S(w, width), CW_S(w, 420),
         w->hwnd, NULL, inst, NULL);
   if (!hwnd)
      return NULL;
   *list_out = cw_create(WS_EX_CLIENTEDGE, "SysListView32", "",
         WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS
         | list_style,
         0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)list_id, inst, NULL);
   SendMessageA(*list_out, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT);
   return hwnd;
}

static void cw_table_column(ui_companion_win32_wimp_t *w, HWND list, int idx,
      const char *title, int width)
{
   LVCOLUMNA col;
   memset(&col, 0, sizeof(col));
   col.mask    = LVCF_TEXT | LVCF_WIDTH;
   col.pszText = (LPSTR)title;
   col.cx      = CW_S(w, width);
   cw_lv_column(list, LVM_INSERTCOLUMNA, (WPARAM)idx, &col);
}

static void cw_table_button(HWND parent, const char *text, int id, bool def)
{
   HINSTANCE inst = GetModuleHandleA(NULL);
   cw_create(0, "BUTTON", text,
         WS_CHILD | WS_VISIBLE | WS_TABSTOP | (def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
         0, 0, 0, 0, parent, (HMENU)(UINT_PTR_COMPAT)id, inst, NULL);
}

static void cw_table_font(HWND parent)
{
   HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
   HWND c  = GetWindow(parent, GW_CHILD);
   for (; c; c = GetWindow(c, GW_HWNDNEXT))
      SendMessageA(c, WM_SETFONT, (WPARAM)f, TRUE);
}

/* The shared desktop_menu_*_window rows hold a utility window's client
 * area in screen coordinates, logical pixels (what Qt's geometry() is),
 * so either companion opens it where the other left it. */
static void cw_window_restore(ui_companion_win32_wimp_t *w, HWND hwnd,
      enum companion_window id)
{
   settings_t *settings = config_get_ptr();
   companion_rect_t r;
   RECT rc;
   size_t len;
   if (     !hwnd || !settings->bools.desktop_menu_save_geometry
         || !companion_window_row_parse(companion_window_row(settings, id, &len), &r))
      return;
   rc.left   = CW_S(w, VIDEO_POS_X(r.pos));
   rc.top    = CW_S(w, VIDEO_POS_Y(r.pos));
   rc.right  = rc.left + CW_S(w, (int)VIDEO_SCALE_W(r.dims));
   rc.bottom = rc.top  + CW_S(w, (int)VIDEO_SCALE_H(r.dims));
   AdjustWindowRectEx(&rc, (DWORD)GetWindowLongA(hwnd, GWL_STYLE), FALSE,
         (DWORD)GetWindowLongA(hwnd, GWL_EXSTYLE));
   SetWindowPos(hwnd, NULL, rc.left, rc.top, rc.right - rc.left,
         rc.bottom - rc.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void cw_window_persist(ui_companion_win32_wimp_t *w, HWND hwnd,
      enum companion_window id)
{
   settings_t *settings = config_get_ptr();
   companion_rect_t r;
   RECT rc;
   POINT tl;
   size_t len;
   char *row;
   if (     !w || !hwnd || !settings->bools.desktop_menu_save_geometry
         || !IsWindowVisible(hwnd) || IsIconic(hwnd)
         || !(row = companion_window_row(settings, id, &len)))
      return;
   GetClientRect(hwnd, &rc);
   tl.x = 0; tl.y = 0;
   ClientToScreen(hwnd, &tl);
   if (rc.right <= 0 || rc.bottom <= 0)
      return;
   r.pos  = VIDEO_POS_PACK(MulDiv(tl.x, 96, w->dpi), MulDiv(tl.y, 96, w->dpi));
   r.dims = VIDEO_SCALE_PACK(MulDiv(rc.right, 96, w->dpi), MulDiv(rc.bottom, 96, w->dpi));
   companion_window_row_format(row, len, &r);
}

static void cw_quick_menu_opacity(HWND hwnd, float opacity)
{
   typedef BOOL (WINAPI *set_alpha_t)(HWND, COLORREF, BYTE, DWORD);
   HMODULE user32;
   set_alpha_t set_alpha;
   LONG style;
   if (!hwnd)
      return;
   style = GetWindowLongA(hwnd, GWL_EXSTYLE);
   if (opacity >= 1.0f && !(style & WS_EX_LAYERED))
      return;
   user32 = GetModuleHandleA("user32.dll");
   set_alpha = user32 ? (set_alpha_t)GetProcAddress(user32,
         "SetLayeredWindowAttributes") : NULL;
   if (!set_alpha)
   {
      RARCH_WARN("[Companion] Window opacity is not supported on this Windows version.\n");
      return;
   }
   if (!(style & WS_EX_LAYERED))
   {
      SetLastError(0);
      if (!SetWindowLongA(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED)
            && GetLastError())
      {
         RARCH_WARN("[Companion] Failed to enable window opacity.\n");
         return;
      }
   }
   if (!set_alpha(hwnd, 0, (BYTE)(opacity * 255.0f + 0.5f), LWA_ALPHA))
      RARCH_WARN("[Companion] Failed to set window opacity.\n");
}

static void cw_opts_show(ui_companion_win32_wimp_t *w)
{
   if (!w->opts_hwnd)
   {
      HINSTANCE inst = GetModuleHandleA(NULL);
      WNDCLASSA wc;
      memset(&wc, 0, sizeof(wc));
      wc.lpfnWndProc   = cw_opts_wndproc;
      wc.hInstance     = inst;
      wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
      wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
      wc.lpszClassName = COMPANION_WIN32_OPTS_CLASS;
      cw_register_class(&wc);
      wc.lpfnWndProc   = cw_opts_body_proc;
      wc.lpszClassName = COMPANION_WIN32_OPTS_BODY_CLASS;
      cw_register_class(&wc);
      w->opts_hwnd = cw_create(WS_EX_TOOLWINDOW, COMPANION_WIN32_OPTS_CLASS,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_OPTIONS),
            WS_OVERLAPPEDWINDOW | WS_VSCROLL, CW_USEDEFAULT, CW_USEDEFAULT,
            CW_S(w, 620), CW_S(w, 480), w->hwnd, NULL, inst, NULL);
      if (!w->opts_hwnd)
         return;
      w->opts_body = cw_create(0, COMPANION_WIN32_OPTS_BODY_CLASS, "",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 0, 0,
            w->opts_hwnd, NULL, inst, NULL);
      cw_window_restore(w, w->opts_hwnd, COMPANION_WINDOW_CORE_OPTIONS);
      w->opts_built = false;
   }
   cw_opts_refresh(w);
   cw_quick_menu_opacity(w->opts_hwnd, companion_core_quick_menu_opacity());
   ShowWindow(w->opts_hwnd, SW_SHOW);
   SetForegroundWindow(w->opts_hwnd);
}

/* --- Controls window (Qt's Controls dialog) ---------------------------
 * The port, its device type and the core's inputs, each with the
 * controller button that gives it; the settings page has the turbo,
 * haptic and analog entries. The state and what a click does are
 * companion_controls.c; this draws it in a scrolled body. */

#define CW_CTL_ID_STEP 4 /* ids per setting: control, Reset, edit, spin */

static HWND cw_ctl_ctl(ui_companion_win32_wimp_t *w, const char *cls,
      const char *text, DWORD style, DWORD ex_style, int id,
      int x, int y, int cx, int cy)
{
   return cw_body_ctl(w->ctl_body, cls, text, style, ex_style, id,
         x, y, cx, cy);
}

static void cw_ctl_scroll_to(ui_companion_win32_wimp_t *w, int pos)
{
   w->ctl_scroll = cw_body_scroll_to(w->ctl_hwnd, w->ctl_body,
         w->ctl_height, pos);
}

static void cw_ctl_post_build(ui_companion_win32_wimp_t *w)
{
   w->ctl_built = false;
   if (w->ctl_hwnd)
      PostMessageA(w->ctl_hwnd, CW_WM_CONTROLS, 0, 0);
}

/* A drop-down that passes the wheel on to the scrolled body */
static HWND cw_body_combo(ui_companion_win32_wimp_t *w, HWND body, int id,
      int x, int y, int cx, int h)
{
   HWND combo = cw_body_ctl(body, "COMBOBOX", "", WS_TABSTOP | WS_VSCROLL
         | CBS_DROPDOWNLIST, 0, id, x, y, cx, h + CW_S(w, 200));
   if (combo)
   {
      WNDPROC prev = (WNDPROC)CwSetWindowLongPtr(combo, GWLP_WNDPROC,
            (LONG_PTR)cw_opts_combo_proc);
      if (!w->opts_combo_proc)
         w->opts_combo_proc = prev;
   }
   return combo;
}

static void cw_ctl_add_item(HWND combo, const char *text, unsigned value,
      bool current)
{
   LRESULT i = cw_send_text(combo, CB_ADDSTRING, 0, text);
   SendMessageA(combo, CB_SETITEMDATA, (WPARAM)i, (LPARAM)value);
   if (current)
      SendMessageA(combo, CB_SETCURSEL, (WPARAM)i, 0);
}

/* The choices of a setting, its value the one selected */
static void cw_ctl_fill_choices(HWND combo, rarch_setting_t *setting)
{
   size_t i, n   = companion_msetting_choice_count(setting);
   double now    = companion_msetting_get(setting);
   for (i = 0; i < n; i++)
   {
      unsigned value;
      char text[NAME_MAX_LENGTH];
      if (!companion_msetting_choice(setting, i, &value, text, sizeof(text)))
         break;
      cw_ctl_add_item(combo, text, value, (double)value == now);
   }
}

/* The text of an input's button, borrowed from the row or the messages */
static const char *cw_ctl_bind_text(const ui_companion_win32_wimp_t *w,
      const companion_controls_row_t *row)
{
   if (     w->ctl.detecting
         && w->ctl.detect_descriptor == row->descriptor
         && w->ctl.detect_keyboard   == row->keyboard)
      return msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONTROLS_DETECT);
   return row->mapped;
}

static void cw_ctl_number_text(const rarch_setting_t *setting, double value,
      char *s, size_t len)
{
   double min, max, step;
   unsigned decimals;
   companion_msetting_range(setting, &min, &max, &step, &decimals);
   snprintf(s, len, "%.*f", (int)decimals, value);
}

static int cw_ctl_slider_steps(const rarch_setting_t *setting)
{
   double min, max, step, n;
   unsigned decimals;
   companion_msetting_range(setting, &min, &max, &step, &decimals);
   n = step > 0.0 ? (max - min) / step : 100.0;
   if (n < 1.0)
      n = 1.0;
   if (n > 10000.0)
      n = 10000.0;
   return (int)(n + 0.5);
}

static void cw_ctl_set_slider(HWND body, int id, const rarch_setting_t *setting,
      double value)
{
   double min, max, step;
   unsigned decimals;
   int steps = cw_ctl_slider_steps(setting);
   HWND bar  = GetDlgItem(body, id);
   companion_msetting_range(setting, &min, &max, &step, &decimals);
   if (bar && max > min)
      SendMessageA(bar, TBM_SETPOS, TRUE,
            (LPARAM)(int)((value - min) * steps / (max - min) + 0.5));
}

/* The value of settings entry si in its controls, without a layout */
static void cw_ctl_sync_setting(ui_companion_win32_wimp_t *w, size_t si)
{
   rarch_setting_t *setting = w->ctl_settings[si];
   int id    = IDC_CW_CTL_ROW_FIRST + CW_CTL_ID_STEP * (int)si;
   double v  = companion_msetting_get(setting);
   HWND c    = GetDlgItem(w->ctl_body, id);
   char text[64];
   w->ctl_syncing = true;
   switch (companion_msetting_kind(setting))
   {
      case COMPANION_MSETTING_CHECK:
         if (c)
            SendMessageA(c, BM_SETCHECK, v != 0.0 ? BST_CHECKED
                  : BST_UNCHECKED, 0);
         break;
      case COMPANION_MSETTING_COMBO:
         if (c)
         {
            int i, n = (int)SendMessageA(c, CB_GETCOUNT, 0, 0);
            for (i = 0; i < n; i++)
               if ((double)SendMessageA(c, CB_GETITEMDATA, (WPARAM)i, 0) == v)
               {
                  SendMessageA(c, CB_SETCURSEL, (WPARAM)i, 0);
                  break;
               }
         }
         break;
      case COMPANION_MSETTING_SLIDER:
         cw_ctl_set_slider(w->ctl_body, id, setting, v);
         if ((c = GetDlgItem(w->ctl_body, id + 2)))
         {
            cw_ctl_number_text(setting, v, text, sizeof(text));
            cw_set_text(c, text);
         }
         break;
      case COMPANION_MSETTING_SPIN:
      case COMPANION_MSETTING_FLOAT:
         if (c)
         {
            cw_ctl_number_text(setting, v, text, sizeof(text));
            cw_set_text(c, text);
         }
         break;
      default:
         break;
   }
   w->ctl_syncing = false;
}

/* The text of the bind buttons as it is now */
static void cw_ctl_sync(ui_companion_win32_wimp_t *w)
{
   size_t r, n, s, cursor = 0;
   char text[COMPANION_CONTROLS_BIND_LEN];
   HWND c;
   if (!w->ctl_body)
      return;
   if (w->ctl.settings_page)
   {
      for (s = 0; s < w->ctl_nsettings; s++)
         cw_ctl_sync_setting(w, s);
      return;
   }
   n = companion_controls_row_count(&w->ctl);
   if (n > CW_CTL_ROW_MAX)
      n = CW_CTL_ROW_MAX;
   for (r = 0; r < n; r++)
   {
      companion_controls_row_t row;
      if (!companion_controls_row_next(&w->ctl, &cursor, &row, true))
         break;
      if (!(c = GetDlgItem(w->ctl_body, IDC_CW_CTL_ROW_FIRST + 3 * (int)r)))
         continue;
      cw_set_text(c, cw_ctl_bind_text(w, &row));
   }
   if ((c = GetDlgItem(w->ctl_body, IDC_CW_CTL_FILE)))
   {
      const char *label, *file;
      companion_core_actions_file(w->core, COMPANION_ACTIONS_REMAPS,
            &label, &file);
      if (cw_file_text(label, file, text, sizeof(text)))
         cw_set_text(c, text);
   }
}

static void cw_ctl_build_ports(ui_companion_win32_wimp_t *w, int *y, int width)
{
   HWND c;
   unsigned i;
   size_t n, types = companion_controls_device_count(&w->ctl);
   unsigned mapped = companion_controls_mapped_port(&w->ctl);
   unsigned remap  = companion_controls_remap_port(&w->ctl);
   char text[NAME_MAX_LENGTH];
   int m  = CW_S(w, 8);
   int h  = CW_S(w, 24);
   int x  = m;
   int cw = CW_S(w, 90);
   int lw = CW_S(w, 100);
   int gap = CW_S(w, 6);

   (void)width;
   c = cw_body_combo(w, w->ctl_body, IDC_CW_CTL_PORT, x, *y, cw, h);
   for (i = 0; c && i < MAX_USERS; i++)
   {
      companion_controls_port_label(i, text, sizeof(text));
      cw_ctl_add_item(c, text, i, i == w->ctl.user);
   }
   x += cw + gap;
   cw_ctl_ctl(w, "STATIC", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_REMAP_PORT),
         SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, IDC_CW_CTL_LABEL,
         x, *y, lw, h);
   x += lw;
   c = cw_body_combo(w, w->ctl_body, IDC_CW_CTL_MAPPED, x, *y, cw, h);
   if (c)
   {
      cw_ctl_add_item(c, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE),
            MAX_USERS, remap == MAX_USERS);
      for (i = 0; i < MAX_USERS; i++)
      {
         companion_controls_port_label(i, text, sizeof(text));
         cw_ctl_add_item(c, text, i, i == remap);
      }
   }
   x += cw + gap;
   cw_ctl_ctl(w, "STATIC", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_DEVICE_TYPE),
         SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, IDC_CW_CTL_LABEL,
         x, *y, lw, h);
   x += lw;
   c = cw_body_combo(w, w->ctl_body, IDC_CW_CTL_DEVICE, x, *y, CW_S(w, 170), h);
   if (c)
   {
      if (mapped < MAX_USERS)
         for (n = 0; n < types; n++)
         {
            unsigned device;
            bool current;
            if (!companion_controls_device(&w->ctl, n, &device, text,
                     sizeof(text), &current))
               break;
            cw_ctl_add_item(c, text, device, current);
         }
      else
      {
         cw_ctl_add_item(c, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NONE), 0, true);
         EnableWindow(c, FALSE);
      }
   }
   x += CW_S(w, 170) + gap;
   if (w->ctl_adc)
   {
      cw_ctl_ctl(w, "STATIC", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_INPUT_ADC_TYPE),
            SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, 0, IDC_CW_CTL_LABEL,
            x, *y, lw + CW_S(w, 20), h);
      x += lw + CW_S(w, 20);
      if ((c = cw_body_combo(w, w->ctl_body, IDC_CW_CTL_ADC, x, *y, CW_S(w, 150), h)))
         cw_ctl_fill_choices(c, w->ctl_adc);
   }
   *y += CW_S(w, 34);
}

static void cw_ctl_build_rows(ui_companion_win32_wimp_t *w, int *y, int width)
{
   size_t r, n, cursor = 0;
   char core[NAME_MAX_LENGTH], who[NAME_MAX_LENGTH + 64];
   HWND c;
   int m     = CW_S(w, 8);
   int h     = CW_S(w, 24);
   int pitch = CW_S(w, 30);
   int lw    = CW_S(w, 150);
   int bw    = CW_S(w, 70);
   int dw    = CW_S(w, 80);
   int cx    = m + lw + m;

   companion_controls_title(&w->ctl, core, sizeof(core), who, sizeof(who));
   c = cw_ctl_ctl(w, "STATIC", core, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX
         | SS_ENDELLIPSIS, 0, IDC_CW_CTL_LABEL, m, *y, lw, h);
   if (c && w->ctl_bold)
      SendMessageA(c, WM_SETFONT, (WPARAM)w->ctl_bold, TRUE);
   c = cw_ctl_ctl(w, "STATIC", who, SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX
         | SS_ENDELLIPSIS, 0, IDC_CW_CTL_LABEL, cx, *y,
         width - cx - m - bw - dw - 2 * m, h);
   if (c && w->ctl_bold)
      SendMessageA(c, WM_SETFONT, (WPARAM)w->ctl_bold, TRUE);
   *y += pitch;

   if (companion_controls_kind(&w->ctl) == COMPANION_CONTROLS_NONE)
   {
      cw_ctl_ctl(w, "STATIC",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CONTROLS_NO_MAPPING),
            SS_CENTER | SS_CENTERIMAGE | SS_NOPREFIX, 0, IDC_CW_CTL_LABEL,
            m, *y, width - 2 * m, h);
      *y += pitch;
      return;
   }
   n = companion_controls_row_count(&w->ctl);
   if (n > CW_CTL_ROW_MAX)
      n = CW_CTL_ROW_MAX;
   for (r = 0; r < n; r++)
   {
      companion_controls_row_t row;
      int id = IDC_CW_CTL_ROW_FIRST + 3 * (int)r;
      if (!companion_controls_row_next(&w->ctl, &cursor, &row, true))
         break;
      cw_ctl_ctl(w, "STATIC", row.label, SS_LEFT | SS_CENTERIMAGE
            | SS_NOPREFIX | SS_ENDELLIPSIS, 0, IDC_CW_CTL_LABEL,
            m, *y, lw, h);
      cw_ctl_ctl(w, "BUTTON", cw_ctl_bind_text(w, &row),
            WS_TABSTOP | BS_PUSHBUTTON, 0, id,
            cx, *y, width - cx - m - bw - dw - 2 * m, h);
      cw_ctl_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CLEAR_SETTING),
            WS_TABSTOP | BS_PUSHBUTTON, 0, id + 1,
            width - m - bw - dw - m, *y, bw, h);
      if (row.has_default)
         cw_ctl_ctl(w, "BUTTON",
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_BIND_DEFAULT),
               WS_TABSTOP | BS_PUSHBUTTON, 0, id + 2,
               width - m - dw, *y, dw, h);
      *y += pitch;
   }
}

/* One settings entry: its description, an editor for what it is, Reset */
static void cw_ctl_build_setting(ui_companion_win32_wimp_t *w, size_t si,
      int *y, int width)
{
   rarch_setting_t *setting = w->ctl_settings[si];
   int id    = IDC_CW_CTL_ROW_FIRST + CW_CTL_ID_STEP * (int)si;
   int m     = CW_S(w, 8);
   int h     = CW_S(w, 24);
   int lw    = CW_S(w, 200);
   int rw    = CW_S(w, 60);
   int cx    = m + lw + m;
   int cwid  = width - cx - m - rw - CW_S(w, 4);
   double min, max, step;
   unsigned decimals;
   HWND c;
   char text[64];

   companion_msetting_range(setting, &min, &max, &step, &decimals);
   cw_ctl_ctl(w, "STATIC", setting->short_description ?
         setting->short_description : "", SS_LEFT | SS_CENTERIMAGE
         | SS_NOPREFIX | SS_ENDELLIPSIS | SS_NOTIFY, 0, IDC_CW_CTL_LABEL,
         m, *y, lw, h);
   switch (companion_msetting_kind(setting))
   {
      case COMPANION_MSETTING_CHECK:
         cw_ctl_ctl(w, "BUTTON", "", WS_TABSTOP | BS_AUTOCHECKBOX, 0, id,
               cx, *y, cwid, h);
         break;
      case COMPANION_MSETTING_COMBO:
         if ((c = cw_body_combo(w, w->ctl_body, id, cx, *y, cwid, h)))
            cw_ctl_fill_choices(c, setting);
         break;
      case COMPANION_MSETTING_SLIDER:
         {
            int ew = CW_S(w, 70);
            c = cw_ctl_ctl(w, "msctls_trackbar32", "", WS_TABSTOP
                  | TBS_HORZ | TBS_NOTICKS, 0, id, cx, *y, cwid - ew - CW_S(w, 4), h);
            if (c)
               SendMessageA(c, TBM_SETRANGE, TRUE,
                     MAKELONG(0, cw_ctl_slider_steps(setting)));
            cw_ctl_ctl(w, "EDIT", "", WS_TABSTOP | ES_AUTOHSCROLL | ES_RIGHT,
                  WS_EX_CLIENTEDGE, id + 2, cx + cwid - ew, *y, ew, h);
         }
         break;
      case COMPANION_MSETTING_SPIN:
         c = cw_ctl_ctl(w, "EDIT", "", WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER
               | ES_RIGHT, WS_EX_CLIENTEDGE, id, cx, *y, CW_S(w, 90), h);
         if (c)
         {
            HWND ud = cw_ctl_ctl(w, "msctls_updown32", "", UDS_SETBUDDYINT
                  | UDS_ARROWKEYS | UDS_ALIGNRIGHT | UDS_NOTHOUSANDS, 0,
                  id + 3, 0, 0, 0, 0);
            if (ud)
            {
               SendMessageA(ud, UDM_SETBUDDY, (WPARAM)c, 0);
               SendMessageA(ud, UDM_SETRANGE32, (WPARAM)(int)min,
                     (LPARAM)(max > 2147483647.0 ? 2147483647 : (int)max));
            }
         }
         break;
      case COMPANION_MSETTING_FLOAT:
         cw_ctl_ctl(w, "EDIT", "", WS_TABSTOP | ES_AUTOHSCROLL | ES_RIGHT,
               WS_EX_CLIENTEDGE, id, cx, *y, CW_S(w, 90), h);
         break;
      default:
         break;
   }
   cw_ctl_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET),
         WS_TABSTOP | BS_PUSHBUTTON, 0, id + 1, width - m - rw, *y, rw, h);
   (void)text;
   cw_ctl_sync_setting(w, si);
   *y += CW_S(w, 30);
}

static void cw_ctl_build_settings(ui_companion_win32_wimp_t *w, int *y,
      int width)
{
   static const enum msg_hash_enums titles[3] = {
      MENU_ENUM_LABEL_VALUE_INPUT_TURBO_FIRE_SETTINGS,
      MENU_ENUM_LABEL_VALUE_INPUT_HAPTIC_FEEDBACK_SETTINGS,
      MENU_ENUM_LABEL_VALUE_QT_CONTROLS_ANALOG
   };
   int g;
   int m = CW_S(w, 8);
   w->ctl_nsettings = 0;
   for (g = 0; g < 3; g++)
   {
      rarch_setting_t *list[COMPANION_CONTROLS_SETTINGS_MAX];
      size_t i, n = companion_controls_settings(
            (enum companion_controls_group)g, list, ARRAY_SIZE(list));
      HWND c;
      if (!n)
         continue;
      c = cw_ctl_ctl(w, "STATIC", msg_hash_to_str(titles[g]), SS_LEFT
            | SS_CENTERIMAGE | SS_NOPREFIX, 0, IDC_CW_CTL_LABEL,
            m, *y, width - 2 * m, CW_S(w, 24));
      if (c && w->ctl_bold)
         SendMessageA(c, WM_SETFONT, (WPARAM)w->ctl_bold, TRUE);
      *y += CW_S(w, 28);
      for (i = 0; i < n && w->ctl_nsettings < CW_CTL_SETTINGS_MAX; i++)
      {
         w->ctl_settings[w->ctl_nsettings] = list[i];
         cw_ctl_build_setting(w, w->ctl_nsettings++, y, width);
      }
      *y += CW_S(w, 8);
   }
}

static void cw_ctl_build(ui_companion_win32_wimp_t *w)
{
   RECT rc;
   HWND c;
   char text[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   int width, y;
   int m  = CW_S(w, 8);
   int h  = CW_S(w, 24);
   int bw = CW_S(w, 150);

   if (!w->ctl_body)
      return;
   GetClientRect(w->ctl_hwnd, &rc);
   width = rc.right > CW_S(w, 420) ? rc.right : CW_S(w, 420);
   SendMessageA(w->ctl_body, WM_SETREDRAW, FALSE, 0);
   if (w->ctl_tips)
      DestroyWindow(w->ctl_tips);
   w->ctl_tips = NULL;
   while ((c = GetWindow(w->ctl_body, GW_CHILD)))
      DestroyWindow(c);
   if (!w->ctl_bold)
   {
      LOGFONTA lf;
      if (GetObjectA(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf))
      {
         lf.lfWeight = FW_BOLD;
         w->ctl_bold = CreateFontIndirectA(&lf);
      }
   }
   w->ctl_adc = companion_controls_adc_setting(&w->ctl);
   w->ctl_nsettings = 0;
   y = m;

   if (w->ctl.settings_page)
   {
      cw_ctl_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK),
            WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_CTL_PAGE,
            width - m - bw, y, bw, h);
      y += CW_S(w, 36);
      cw_ctl_build_settings(w, &y, width);
   }
   else
   {
      const char *label, *file;
      if (companion_core_actions_file(w->core, COMPANION_ACTIONS_REMAPS,
               &label, &file))
      {
         if (cw_file_text(label, file, text, sizeof(text)))
            cw_ctl_ctl(w, "STATIC", text, SS_LEFT | SS_CENTERIMAGE
                  | SS_NOPREFIX | SS_ENDELLIPSIS, 0, IDC_CW_CTL_FILE, m, y,
                  width - 3 * m - 2 * bw, h);
         cw_ctl_ctl(w, "BUTTON",
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_REMAP_FILE_MANAGER_LIST),
               WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_CTL_MANAGE,
               width - 2 * m - 2 * bw, y, bw, h);
      }
      cw_ctl_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SETTINGS_TAB),
            WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_CTL_PAGE,
            width - m - bw, y, bw, h);
      y += CW_S(w, 36);
      cw_ctl_build_ports(w, &y, width);
      cw_ctl_build_rows(w, &y, width);
   }

   w->ctl_height = y + m;
   w->ctl_built  = true;
   companion_controls_mark_built(&w->ctl);
   cw_ctl_scroll_to(w, w->ctl_scroll);
   SendMessageA(w->ctl_body, WM_SETREDRAW, TRUE, 0);
   RedrawWindow(w->ctl_body, NULL, NULL,
         RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

/* The window is shown or activated: the same rows move in place, others
 * lay it out again */
static void cw_ctl_refresh(ui_companion_win32_wimp_t *w)
{
   if (!w->ctl_body)
      return;
   if (!w->ctl_built || (!w->ctl.settings_page && companion_controls_stale(&w->ctl)))
      cw_ctl_build(w);
   else
      cw_ctl_sync(w);
}

static void cw_ctl_set_number(ui_companion_win32_wimp_t *w, size_t si, HWND ctl,
      bool slider)
{
   rarch_setting_t *setting = w->ctl_settings[si];
   double min, max, step, v;
   unsigned decimals;
   char text[64];
   int id = IDC_CW_CTL_ROW_FIRST + CW_CTL_ID_STEP * (int)si;
   if (w->ctl_syncing)
      return;
   text[0] = '\0';
   GetWindowTextA(ctl, text, sizeof(text));
   if (!text[0])
      return;
   companion_msetting_range(setting, &min, &max, &step, &decimals);
   v = atof(text);
   if (v < min)
      v = min;
   if (v > max)
      v = max;
   companion_msetting_set(setting, v);
   if (slider)
   {
      w->ctl_syncing = true;
      cw_ctl_set_slider(w->ctl_body, id, setting, v);
      w->ctl_syncing = false;
   }
}

static void cw_ctl_command(ui_companion_win32_wimp_t *w, int id, int code,
      HWND ctl)
{
   if (id == IDC_CW_CTL_MANAGE)
   {
      cw_actions_popup(w, w->ctl_hwnd, ctl, COMPANION_ACTIONS_REMAPS);
      cw_ctl_post_build(w);
      return;
   }
   if (id == IDC_CW_CTL_PAGE)
   {
      companion_controls_detect_stop(&w->ctl);
      w->ctl.settings_page = !w->ctl.settings_page;
      w->ctl_scroll        = 0;
      cw_ctl_post_build(w);
      return;
   }
   if (id == IDC_CW_CTL_PORT || id == IDC_CW_CTL_MAPPED
         || id == IDC_CW_CTL_DEVICE || id == IDC_CW_CTL_ADC)
   {
      LRESULT sel;
      unsigned value;
      if (code != CBN_SELCHANGE
            || (sel = SendMessageA(ctl, CB_GETCURSEL, 0, 0)) < 0)
         return;
      value = (unsigned)SendMessageA(ctl, CB_GETITEMDATA, (WPARAM)sel, 0);
      companion_controls_detect_stop(&w->ctl);
      if (id == IDC_CW_CTL_PORT)
         w->ctl.user = value;
      else if (id == IDC_CW_CTL_MAPPED)
         companion_controls_set_remap_port(&w->ctl, value);
      else if (id == IDC_CW_CTL_DEVICE)
         companion_controls_set_device(&w->ctl, value);
      else if (w->ctl_adc)
         companion_msetting_set(w->ctl_adc, (double)value);
      cw_ctl_post_build(w);
      return;
   }
   if (id < IDC_CW_CTL_ROW_FIRST)
      return;
   if (!w->ctl.settings_page)
   {
      companion_controls_row_t row;
      size_t r = (size_t)(id - IDC_CW_CTL_ROW_FIRST) / 3;
      if (code != BN_CLICKED || !companion_controls_row(&w->ctl, r, &row))
         return;
      switch ((id - IDC_CW_CTL_ROW_FIRST) % 3)
      {
         case 0:
            companion_controls_detect_start(&w->ctl, row.descriptor,
                  row.keyboard);
            break;
         case 1:
            companion_controls_detect_stop(&w->ctl);
            companion_controls_clear(&w->ctl, row.descriptor, row.keyboard);
            break;
         default:
            companion_controls_detect_stop(&w->ctl);
            companion_controls_set_default(&w->ctl, row.descriptor);
            break;
      }
      cw_ctl_refresh(w);
      return;
   }
   {
      size_t si = (size_t)(id - IDC_CW_CTL_ROW_FIRST) / CW_CTL_ID_STEP;
      int part  = (id - IDC_CW_CTL_ROW_FIRST) % CW_CTL_ID_STEP;
      rarch_setting_t *setting;
      if (si >= w->ctl_nsettings || w->ctl_syncing)
         return;
      setting = w->ctl_settings[si];
      if (part == 1)
      {
         if (code == BN_CLICKED)
         {
            companion_msetting_reset(setting);
            cw_ctl_sync_setting(w, si);
         }
         return;
      }
      switch (companion_msetting_kind(setting))
      {
         case COMPANION_MSETTING_CHECK:
            if (code == BN_CLICKED)
               companion_msetting_set(setting,
                     SendMessageA(ctl, BM_GETCHECK, 0, 0) == BST_CHECKED
                     ? 1.0 : 0.0);
            break;
         case COMPANION_MSETTING_COMBO:
            if (code == CBN_SELCHANGE)
            {
               LRESULT sel = SendMessageA(ctl, CB_GETCURSEL, 0, 0);
               if (sel >= 0)
                  companion_msetting_set(setting, (double)(unsigned)
                        SendMessageA(ctl, CB_GETITEMDATA, (WPARAM)sel, 0));
            }
            break;
         case COMPANION_MSETTING_SLIDER:
            if (code == EN_CHANGE && part == 2)
               cw_ctl_set_number(w, si, ctl, true);
            break;
         default:
            if (code == EN_CHANGE && part == 0)
               cw_ctl_set_number(w, si, ctl, false);
            break;
      }
   }
}

/* A slider moved */
static void cw_ctl_slide(ui_companion_win32_wimp_t *w, HWND bar)
{
   int id = GetDlgCtrlID(bar) - IDC_CW_CTL_ROW_FIRST;
   size_t si = (size_t)id / CW_CTL_ID_STEP;
   rarch_setting_t *setting;
   double min, max, step, v;
   unsigned decimals;
   char text[64];
   HWND edit;
   if (     w->ctl_syncing || id < 0 || id % CW_CTL_ID_STEP
         || si >= w->ctl_nsettings)
      return;
   setting = w->ctl_settings[si];
   companion_msetting_range(setting, &min, &max, &step, &decimals);
   v = min + (double)SendMessageA(bar, TBM_GETPOS, 0, 0) * (max - min)
      / cw_ctl_slider_steps(setting);
   companion_msetting_set(setting, v);
   if ((edit = GetDlgItem(w->ctl_body, GetDlgCtrlID(bar) + 2)))
   {
      cw_ctl_number_text(setting, v, text, sizeof(text));
      w->ctl_syncing = true;
      cw_set_text(edit, text);
      w->ctl_syncing = false;
   }
}

/* The body the controls sit in: what they report goes on to the window */
static LRESULT CALLBACK cw_ctl_body_proc(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_COMMAND:
      case WM_HSCROLL:
         if (w && w->ctl_hwnd)
            return SendMessageA(w->ctl_hwnd, msg, wparam, lparam);
         break;
      default:
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static LRESULT CALLBACK cw_ctl_wndproc(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_SHOWWINDOW:
         if (!wparam)
         {
            if (w)
               companion_controls_detect_stop(&w->ctl);
            cw_cycle_hidden(w, hwnd);
         }
         break;
      case WM_ACTIVATE:
         cw_cycle_activate(w, wparam, lparam);
         if (w && LOWORD(wparam) != WA_INACTIVE && !w->ctl.detecting)
            cw_ctl_refresh(w);
         break;
      case WM_EXITSIZEMOVE:
         cw_window_persist(w, hwnd, COMPANION_WINDOW_CONTROLS);
         break;
      case WM_SIZE:
         if (w && w->ctl_body && wparam != SIZE_MINIMIZED)
         {
            w->ctl_built = false;
            cw_ctl_refresh(w);
         }
         return 0;
      case CW_WM_CONTROLS:
         if (w)
            cw_ctl_refresh(w);
         return 0;
      case WM_VSCROLL:
      case WM_MOUSEWHEEL:
         if (w && w->ctl_body)
            cw_ctl_scroll_to(w, cw_body_scroll_msg(w, hwnd, w->ctl_height,
                     w->ctl_scroll, msg, wparam));
         return 0;
      case WM_HSCROLL:
         if (w && lparam)
            cw_ctl_slide(w, (HWND)lparam);
         return 0;
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_COMMAND:
         if (!w)
            break;
         if (LOWORD(wparam) == IDCANCEL)
         {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
         }
         cw_ctl_command(w, LOWORD(wparam), HIWORD(wparam), (HWND)lparam);
         return 0;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static void cw_ctl_show(ui_companion_win32_wimp_t *w)
{
   if (!w->ctl_hwnd)
   {
      HINSTANCE inst = GetModuleHandleA(NULL);
      WNDCLASSA wc;
      memset(&wc, 0, sizeof(wc));
      wc.lpfnWndProc   = cw_ctl_wndproc;
      wc.hInstance     = inst;
      wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
      wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
      wc.lpszClassName = COMPANION_WIN32_CTL_CLASS;
      cw_register_class(&wc);
      wc.lpfnWndProc   = cw_ctl_body_proc;
      wc.lpszClassName = COMPANION_WIN32_CTL_BODY_CLASS;
      cw_register_class(&wc);
      w->ctl_hwnd = cw_create(WS_EX_TOOLWINDOW, COMPANION_WIN32_CTL_CLASS,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INPUT_REMAPPING_OPTIONS),
            WS_OVERLAPPEDWINDOW | WS_VSCROLL, CW_USEDEFAULT, CW_USEDEFAULT,
            CW_S(w, 760), CW_S(w, 520), w->hwnd, NULL, inst, NULL);
      if (!w->ctl_hwnd)
         return;
      w->ctl_body = cw_create(0, COMPANION_WIN32_CTL_BODY_CLASS, "",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 0, 0,
            w->ctl_hwnd, NULL, inst, NULL);
      companion_controls_init(&w->ctl);
      cw_window_restore(w, w->ctl_hwnd, COMPANION_WINDOW_CONTROLS);
      w->ctl_built = false;
   }
   cw_ctl_refresh(w);
   cw_quick_menu_opacity(w->ctl_hwnd, companion_core_quick_menu_opacity());
   ShowWindow(w->ctl_hwnd, SW_SHOW);
   SetForegroundWindow(w->ctl_hwnd);
}

/* --- Shader Options window (Qt's Shader Options dialog) ----------------
 * The shader settings and the simulated input resolution on top, the
 * Load, Save, Remove Passes and Apply buttons, then a group per pass:
 * its filter, scale and place, and its parameters, each a check box or
 * a slider with its value, and Reset. A parameter with an empty range is
 * a heading. What each shows and does is companion_core's shader
 * functions; this draws it in a scrolled body, laid out again when the
 * passes or parameters change and synced in place when only values do. */

#define CW_SHP_ID_STEP 4 /* ids per parameter or pass */

static HWND cw_shp_ctl(ui_companion_win32_wimp_t *w, const char *cls,
      const char *text, DWORD style, DWORD ex_style, int id,
      int x, int y, int cx, int cy)
{
   return cw_body_ctl(w->shp_body, cls, text, style, ex_style, id,
         x, y, cx, cy);
}

static void cw_shp_scroll_to(ui_companion_win32_wimp_t *w, int pos)
{
   w->shp_scroll = cw_body_scroll_to(w->shp_hwnd, w->shp_body,
         w->shp_height, pos);
}

/* Look at the shader again, soon: it is being changed */
static void cw_shp_post_refresh(ui_companion_win32_wimp_t *w)
{
   if (w->shp_hwnd)
      PostMessageA(w->shp_hwnd, CW_WM_SHADERS, 0, 0);
}

/* The digits after the point a step takes */
/* A parameter's value in its controls, without a layout */
static void cw_shp_sync_param(ui_companion_win32_wimp_t *w, size_t i)
{
   int id = IDC_CW_SHP_PARAM_FIRST + CW_SHP_ID_STEP * (int)i;
   HWND c = GetDlgItem(w->shp_body, id);
   enum companion_shader_param_kind kind =
      companion_core_shader_param_kind(w->core, i);
   char text[64];
   if (!c || kind == COMPANION_SHADER_PARAM_HEADING)
      return;
   w->shp_syncing = true;
   if (kind == COMPANION_SHADER_PARAM_CHECK)
   {
      float min, max, step;
      companion_core_shader_param_range(w->core, i, &min, &max, &step, NULL);
      SendMessageA(c, BM_SETCHECK, companion_core_shader_param_current(
               w->core, i) == max ? BST_CHECKED : BST_UNCHECKED, 0);
   }
   else
   {
      SendMessageA(c, TBM_SETPOS, TRUE,
            (LPARAM)companion_core_shader_param_slider(w->core, i));
      if ((c = GetDlgItem(w->shp_body, id + 2)))
      {
         companion_core_shader_param_text(w->core, i, text, sizeof(text));
         cw_set_text(c, text);
      }
   }
   w->shp_syncing = false;
}

/* The shader settings, and the controls each one enables */
static void cw_shp_sync_top(ui_companion_win32_wimp_t *w)
{
   static const int sim_ids[] = {
      IDC_CW_SHP_SIM_W, IDC_CW_SHP_SIM_H, IDC_CW_SHP_SIM_RESET,
      IDC_CW_SHP_SIM_SET
   };
   size_t k;
   HWND c;
   bool on  = w->shp_top[0]
      && companion_msetting_get(w->shp_top[0]) != 0.0;
   bool sim = w->shp_top[CW_SHP_TOP_MAX - 1]
      && companion_msetting_get(w->shp_top[CW_SHP_TOP_MAX - 1]) != 0.0;
   w->shp_syncing = true;
   for (k = 0; k < CW_SHP_TOP_MAX; k++)
   {
      c = GetDlgItem(w->shp_body, IDC_CW_SHP_TOP_FIRST + (int)k);
      if (!c || !w->shp_top[k])
         continue;
      SendMessageA(c, BM_SETCHECK, companion_msetting_get(w->shp_top[k])
            != 0.0 ? BST_CHECKED : BST_UNCHECKED, 0);
      if (k && k < CW_SHP_TOP_MAX - 1)
         EnableWindow(c, on);
   }
   for (k = 0; k < ARRAY_SIZE(sim_ids); k++)
      if ((c = GetDlgItem(w->shp_body, sim_ids[k])))
         EnableWindow(c, sim);
   w->shp_syncing = false;
}

/* Every value as the shader has it now */
static void cw_shp_sync(ui_companion_win32_wimp_t *w)
{
   size_t i, n;
   if (!w->shp_body)
      return;
   cw_shp_sync_top(w);
   n = companion_core_shader_param_count(w->core);
   for (i = 0; i < n && i < CW_SHP_PARAM_MAX; i++)
      cw_shp_sync_param(w, i);
   n = companion_core_shader_pass_count(w->core);
   w->shp_syncing = true;
   for (i = 0; i < n && i < CW_SHP_PASS_MAX; i++)
   {
      companion_shader_pass_t pass;
      int id = IDC_CW_SHP_PASS_FIRST + CW_SHP_ID_STEP * (int)i;
      HWND c;
      if (!companion_core_shader_pass(w->core, i, &pass))
         continue;
      if ((c = GetDlgItem(w->shp_body, id)))
         SendMessageA(c, CB_SETCURSEL, (WPARAM)pass.filter, 0);
      if ((c = GetDlgItem(w->shp_body, id + 1)))
         SendMessageA(c, CB_SETCURSEL, (WPARAM)pass.scale, 0);
   }
   w->shp_syncing = false;
}

/* The shader settings and the simulated resolution, in two groups that
 * each have their check box on the frame, as Qt's checkable group boxes */
static void cw_shp_build_top(ui_companion_win32_wimp_t *w, int *y, int width)
{
   static const enum msg_hash_enums top[CW_SHP_TOP_MAX] = {
      MENU_ENUM_LABEL_VIDEO_SHADERS_ENABLE,
      MENU_ENUM_LABEL_VIDEO_SHADER_PRESET_SAVE_REFERENCE,
      MENU_ENUM_LABEL_SHADER_WATCH_FOR_CHANGES,
      MENU_ENUM_LABEL_VIDEO_SHADER_REMEMBER_LAST_DIR,
      MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES
   };
   size_t k;
   int m     = CW_S(w, 8);
   int h     = CW_S(w, 22);
   int step  = CW_S(w, 26);
   int colw  = (width - 3 * m) / 2;
   int gh    = CW_S(w, 30) + 3 * step + CW_S(w, 6);
   int rx    = 2 * m + colw;
   rarch_setting_t *wset, *hset;

   for (k = 0; k < CW_SHP_TOP_MAX; k++)
      w->shp_top[k] = companion_msetting_find(top[k]);
   wset = companion_msetting_find(
         MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_WIDTH);
   hset = companion_msetting_find(
         MENU_ENUM_LABEL_VIDEO_SHADER_SIMULATED_INPUT_RES_HEIGHT);
   if (!w->shp_top[0])
      return;

   cw_shp_ctl(w, "BUTTON", "", BS_GROUPBOX | WS_CLIPSIBLINGS, 0,
         IDC_CW_SHP_LABEL, m, *y, colw, gh);
   for (k = 0; k < CW_SHP_TOP_MAX - 1; k++)
   {
      if (!w->shp_top[k])
         continue;
      cw_shp_ctl(w, "BUTTON", w->shp_top[k]->short_description
            ? w->shp_top[k]->short_description : "",
            WS_TABSTOP | BS_AUTOCHECKBOX, 0, IDC_CW_SHP_TOP_FIRST + (int)k,
            m + CW_S(w, 8), *y + (k ? CW_S(w, 24) + (int)(k - 1) * step : 0),
            colw - CW_S(w, 16), h);
   }

   if (w->shp_top[CW_SHP_TOP_MAX - 1] && wset && hset)
   {
      int lw  = CW_S(w, 100);
      int bw  = CW_S(w, 56);
      int ex  = rx + CW_S(w, 8) + lw;
      int ew  = rx + colw - CW_S(w, 8) - bw - CW_S(w, 4) - ex;
      cw_shp_ctl(w, "BUTTON", "", BS_GROUPBOX | WS_CLIPSIBLINGS, 0,
            IDC_CW_SHP_LABEL, rx, *y, colw, gh);
      cw_shp_ctl(w, "BUTTON", w->shp_top[CW_SHP_TOP_MAX - 1]->short_description
            ? w->shp_top[CW_SHP_TOP_MAX - 1]->short_description : "",
            WS_TABSTOP | BS_AUTOCHECKBOX, 0,
            IDC_CW_SHP_TOP_FIRST + CW_SHP_TOP_MAX - 1,
            rx + CW_S(w, 8), *y, colw - CW_S(w, 16), h);
      cw_shp_ctl(w, "STATIC", wset->short_description ? wset->short_description
            : "", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, 0,
            IDC_CW_SHP_LABEL, rx + CW_S(w, 8), *y + CW_S(w, 24), lw, h);
      cw_shp_ctl(w, "EDIT", "", WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER
            | ES_RIGHT, WS_EX_CLIENTEDGE, IDC_CW_SHP_SIM_W, ex,
            *y + CW_S(w, 24), ew, h);
      cw_shp_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET),
            WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_SHP_SIM_RESET,
            rx + colw - CW_S(w, 8) - bw, *y + CW_S(w, 24), bw, h);
      cw_shp_ctl(w, "STATIC", hset->short_description ? hset->short_description
            : "", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, 0,
            IDC_CW_SHP_LABEL, rx + CW_S(w, 8), *y + CW_S(w, 24) + step, lw, h);
      cw_shp_ctl(w, "EDIT", "", WS_TABSTOP | ES_AUTOHSCROLL | ES_NUMBER
            | ES_RIGHT, WS_EX_CLIENTEDGE, IDC_CW_SHP_SIM_H, ex,
            *y + CW_S(w, 24) + step, ew, h);
      cw_shp_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SET),
            WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_SHP_SIM_SET,
            rx + colw - CW_S(w, 8) - bw, *y + CW_S(w, 24) + step, bw, h);
      {
         unsigned dims = companion_core_shader_sim_res(w->core,
               COMPANION_SIM_RES_CURRENT);
         char text[16];
         snprintf(text, sizeof(text), "%u", (unsigned)VIDEO_SCALE_W(dims));
         cw_set_text(GetDlgItem(w->shp_body, IDC_CW_SHP_SIM_W), text);
         snprintf(text, sizeof(text), "%u", (unsigned)VIDEO_SCALE_H(dims));
         cw_set_text(GetDlgItem(w->shp_body, IDC_CW_SHP_SIM_H), text);
      }
   }
   *y += gh + m;
}

/* The row of a parameter inside a pass's group, from x0 to x1 */
static void cw_shp_build_param(ui_companion_win32_wimp_t *w, size_t j,
      int *y, int x0, int x1)
{
   enum companion_shader_param_kind kind =
      companion_core_shader_param_kind(w->core, j);
   int id   = IDC_CW_SHP_PARAM_FIRST + CW_SHP_ID_STEP * (int)j;
   int h    = CW_S(w, 24);
   int rw   = CW_S(w, 60);
   int ew   = CW_S(w, 70);
   int lw   = (x1 - x0) * 2 / 5;
   int cx   = x0 + lw + CW_S(w, 8);
   int cwid = x1 - rw - CW_S(w, 8) - cx;
   const char *desc = companion_core_shader_param_desc(w->core, j);
   HWND c;

   if (kind == COMPANION_SHADER_PARAM_NONE || !desc)
      return;
   if (kind == COMPANION_SHADER_PARAM_HEADING)
   {
      c = cw_shp_ctl(w, "STATIC", desc, SS_LEFT | SS_CENTERIMAGE
            | SS_NOPREFIX | SS_ENDELLIPSIS, 0, IDC_CW_SHP_LABEL,
            x0, *y, x1 - x0, h);
      if (c && w->shp_bold)
         SendMessageA(c, WM_SETFONT, (WPARAM)w->shp_bold, TRUE);
      cw_shp_ctl(w, "STATIC", "", SS_ETCHEDHORZ, 0, IDC_CW_SHP_LABEL,
            x0, *y + h, x1 - x0, 2);
      *y += CW_S(w, 32);
      return;
   }
   cw_shp_ctl(w, "STATIC", desc, SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX
         | SS_ENDELLIPSIS, 0, IDC_CW_SHP_LABEL, x0, *y, lw, h);
   if (kind == COMPANION_SHADER_PARAM_CHECK)
      cw_shp_ctl(w, "BUTTON", "", WS_TABSTOP | BS_AUTOCHECKBOX, 0, id,
            cx, *y, cwid, h);
   else
   {
      c = cw_shp_ctl(w, "msctls_trackbar32", "", WS_TABSTOP | TBS_HORZ
            | TBS_NOTICKS, 0, id, cx, *y, cwid - ew - CW_S(w, 4), h);
      if (c)
         SendMessageA(c, TBM_SETRANGE, TRUE,
               MAKELONG(0, COMPANION_SHADER_SLIDER_MAX));
      cw_shp_ctl(w, "EDIT", "", WS_TABSTOP | ES_AUTOHSCROLL | ES_RIGHT,
            WS_EX_CLIENTEDGE, id + 2, cx + cwid - ew, *y, ew, h);
   }
   cw_shp_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET),
         WS_TABSTOP | BS_PUSHBUTTON, 0, id + 1, x1 - rw, *y, rw, h);
   cw_shp_sync_param(w, j);
   *y += CW_S(w, 30);
}

/* A pass's group: its filter and scale (right aligned, with the moves)
 * and the parameters it declares. Its box is made first, under them. */
static void cw_shp_build_pass(ui_companion_win32_wimp_t *w, size_t i,
      size_t passes, size_t params, int *y, int width)
{
   companion_shader_pass_t pass;
   char name[NAME_MAX_LENGTH], text[NAME_MAX_LENGTH];
   unsigned k;
   size_t j;
   HWND box, c;
   int m   = CW_S(w, 8);
   int h   = CW_S(w, 24);
   int x0  = m + CW_S(w, 10);
   int x1  = width - m - CW_S(w, 10);
   int top = *y;
   int id  = IDC_CW_SHP_PASS_FIRST + CW_SHP_ID_STEP * (int)i;
   int x   = x1;
   int bw  = CW_S(w, 44);
   int lw  = CW_S(w, 50);

   if (!companion_core_shader_pass(w->core, i, &pass))
      return;
   companion_core_shader_pass_name(w->core, i, name, sizeof(name));
   if (!name[0] || !pass.path || !pass.path[0])
      return;

   box = cw_shp_ctl(w, "BUTTON", name, BS_GROUPBOX | WS_CLIPSIBLINGS, 0,
         IDC_CW_SHP_LABEL, m, top, width - 2 * m, 0);
   *y += CW_S(w, 22);

   x -= bw;
   c  = cw_shp_ctl(w, "BUTTON", "Down", WS_TABSTOP | BS_PUSHBUTTON, 0,
         id + 3, x, *y, bw, h);
   if (c)
      EnableWindow(c, i + 1 < passes);
   x -= bw + CW_S(w, 4);
   c  = cw_shp_ctl(w, "BUTTON", "Up", WS_TABSTOP | BS_PUSHBUTTON, 0,
         id + 2, x, *y, bw, h);
   if (c)
      EnableWindow(c, i > 0);
   x -= CW_S(w, 16) + CW_S(w, 90);
   c  = cw_body_combo(w, w->shp_body, id + 1, x, *y, CW_S(w, 90), h);
   for (k = 0; c && k <= COMPANION_SHADER_SCALE_MAX; k++)
   {
      if (k)
         snprintf(text, sizeof(text), "%ux", k);
      else
         strlcpy(text, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_DONT_CARE),
               sizeof(text));
      cw_ctl_add_item(c, text, k, k == pass.scale);
   }
   x -= lw;
   snprintf(text, sizeof(text), "%s:", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_SCALE));
   cw_shp_ctl(w, "STATIC", text, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX,
         0, IDC_CW_SHP_LABEL, x, *y, lw - CW_S(w, 4), h);
   x -= CW_S(w, 8) + CW_S(w, 110);
   c  = cw_body_combo(w, w->shp_body, id, x, *y, CW_S(w, 110), h);
   for (k = 0; c && companion_core_shader_filter_label(k); k++)
      cw_ctl_add_item(c, companion_core_shader_filter_label(k), k,
            k == pass.filter);
   x -= lw;
   snprintf(text, sizeof(text), "%s:", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_FILTER));
   cw_shp_ctl(w, "STATIC", text, SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX,
         0, IDC_CW_SHP_LABEL, x, *y, lw - CW_S(w, 4), h);
   *y += CW_S(w, 32);

   for (j = 0; j < params && j < CW_SHP_PARAM_MAX; j++)
      if (companion_core_shader_param_pass(w->core, j) == (int)i)
         cw_shp_build_param(w, j, y, x0, x1);

   *y += CW_S(w, 6);
   if (box)
      MoveWindow(box, m, top, width - 2 * m, *y - top, TRUE);
   if (i < CW_SHP_PASS_MAX)
   {
      w->shp_group[i].left   = m;
      w->shp_group[i].top    = top;
      w->shp_group[i].right  = width - m;
      w->shp_group[i].bottom = *y;
   }
   *y += m;
}

static void cw_shp_build(ui_companion_win32_wimp_t *w)
{
   RECT rc;
   HWND c;
   char title[PATH_MAX_LENGTH + NAME_MAX_LENGTH];
   size_t i, passes, params;
   bool any = false;
   int width, y;
   int m  = CW_S(w, 8);
   int h  = CW_S(w, 26);
   int bw = CW_S(w, 110);

   if (!w->shp_body)
      return;
   GetClientRect(w->shp_hwnd, &rc);
   width = rc.right > CW_S(w, 420) ? rc.right : CW_S(w, 420);
   SendMessageA(w->shp_body, WM_SETREDRAW, FALSE, 0);
   while ((c = GetWindow(w->shp_body, GW_CHILD)))
      DestroyWindow(c);
   if (!w->shp_bold)
   {
      LOGFONTA lf;
      if (GetObjectA(GetStockObject(DEFAULT_GUI_FONT), sizeof(lf), &lf))
      {
         lf.lfWeight = FW_BOLD;
         w->shp_bold = CreateFontIndirectA(&lf);
      }
   }
   memset(w->shp_group, 0, sizeof(w->shp_group));
   companion_core_shader_title(w->core, title, sizeof(title));
   cw_set_text(w->shp_hwnd, title);
   y = m;

   cw_shp_build_top(w, &y, width);
   cw_shp_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD),
         WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_SHP_LOAD, m, y, bw, h);
   cw_shp_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SAVE),
         WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_SHP_SAVE,
         2 * m + bw, y, bw, h);
   cw_shp_ctl(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_REMOVE_PASSES),
         WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_SHP_REMOVE,
         3 * m + 2 * bw, y, bw + CW_S(w, 20), h);
   cw_shp_ctl(w, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_APPLY),
         WS_TABSTOP | BS_PUSHBUTTON, 0, IDC_CW_SHP_APPLY,
         4 * m + 3 * bw + CW_S(w, 20), y, bw, h);
   y += h + m;

   passes = companion_core_shader_pass_count(w->core);
   params = companion_core_shader_param_count(w->core);
   for (i = 0; i < passes && i < CW_SHP_PASS_MAX; i++)
   {
      int before = y;
      cw_shp_build_pass(w, i, passes, params, &y, width);
      any = any || y != before;
   }
   if (!any)
   {
      cw_shp_ctl(w, "STATIC", msg_hash_to_str(
               MENU_ENUM_LABEL_VALUE_QT_SHADER_NO_PASSES), SS_CENTER
            | SS_NOPREFIX, 0, IDC_CW_SHP_LABEL, m, y + m, width - 2 * m, h);
      y += h + 2 * m;
   }

   w->shp_height    = y;
   w->shp_built     = true;
   w->shp_structure = companion_core_shader_structure(w->core);
   cw_shp_sync_top(w);
   cw_shp_scroll_to(w, w->shp_scroll);
   SendMessageA(w->shp_body, WM_SETREDRAW, TRUE, 0);
   RedrawWindow(w->shp_body, NULL, NULL,
         RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

/* The window is shown or activated: the same layout takes the values in
 * place, another is laid out again */
static void cw_shp_refresh(ui_companion_win32_wimp_t *w)
{
   if (!w->shp_body)
      return;
   if (!w->shp_built
         || w->shp_structure != companion_core_shader_structure(w->core))
      cw_shp_build(w);
   else
      cw_shp_sync(w);
}

/* A file to load as a preset or add as a pass, picked where the menu
 * last did */
static bool cw_shp_pick(ui_companion_win32_wimp_t *w, bool pass,
      char *path, size_t len)
{
   char dir[PATH_MAX_LENGTH], exts[32], pattern[64], filter[132];
   char *p;
   size_t _len;
   companion_core_shader_preset_browse(w->core, pass, dir, sizeof(dir),
         exts, sizeof(exts));
   /* "cgp slangp" -> "*.cgp;*.slangp" */
   _len = strlcpy(pattern, "*.", sizeof(pattern));
   for (p = exts; *p && _len + 4 < sizeof(pattern); p++)
   {
      if (*p == ' ')
         _len += strlcpy(pattern + _len, ";*.", sizeof(pattern) - _len);
      else
         pattern[_len++] = *p;
   }
   pattern[_len] = '\0';
   cw_filter(filter, sizeof(filter), pattern);
   return cw_open_file(w->shp_hwnd, filter, msg_hash_to_str(pass
            ? MENU_ENUM_LABEL_VALUE_QT_SHADER_ADD_PASS
            : MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET),
         dir, false, OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST
         | OFN_HIDEREADONLY, path, len);
}

/* A menu under a button: the pick, or 0 */
static int cw_shp_menu(ui_companion_win32_wimp_t *w, HMENU menu, HWND anchor)
{
   RECT rc;
   int cmd;
   GetWindowRect(anchor, &rc);
   cmd = (int)TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN
         | TPM_RETURNCMD | TPM_RIGHTBUTTON, rc.left, rc.bottom, 0,
         w->shp_hwnd, NULL);
   DestroyMenu(menu);
   return cmd;
}

/* The three ways to load a preset, and a pass to add */
static void cw_shp_load(ui_companion_win32_wimp_t *w, HWND anchor)
{
   static const enum msg_hash_enums loads[3] = {
      MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET,
      MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET_PREPEND,
      MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PRESET_APPEND
   };
   char text[NAME_MAX_LENGTH], path[PATH_MAX_LENGTH];
   unsigned k;
   int cmd;
   HMENU menu = CreatePopupMenu();
   if (!menu)
      return;
   for (k = 0; k < ARRAY_SIZE(loads); k++)
   {
      snprintf(text, sizeof(text), "%s...", msg_hash_to_str(loads[k]));
      cw_append_menu(menu, MF_STRING, IDM_CW_PRESET_LOAD_FIRST + k, text);
   }
   cw_append_menu(menu, MF_STRING, IDM_CW_PASS_ADD,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHADER_ADD_PASS));
   cmd = cw_shp_menu(w, menu, anchor);
   if (cmd >= IDM_CW_PRESET_LOAD_FIRST && cmd <= IDM_CW_PRESET_LOAD_LAST)
   {
      if (cw_shp_pick(w, false, path, sizeof(path)))
         companion_core_shader_preset_load(w->core, path,
               (enum companion_shader_load)(cmd - IDM_CW_PRESET_LOAD_FIRST));
   }
   else if (cmd == IDM_CW_PASS_ADD && cw_shp_pick(w, true, path, sizeof(path)))
      companion_core_shader_pass_add(w->core, path);
}

/* A pass to remove, or all */
static void cw_shp_remove(ui_companion_win32_wimp_t *w, HWND anchor)
{
   char name[NAME_MAX_LENGTH];
   size_t i;
   int cmd;
   size_t n   = companion_core_shader_pass_count(w->core);
   HMENU menu = CreatePopupMenu();
   if (!menu)
      return;
   for (i = 0; i < n && i < CW_SHP_PASS_MAX; i++)
   {
      companion_core_shader_pass_name(w->core, i, name, sizeof(name));
      if (!name[0])
         snprintf(name, sizeof(name), "%u", (unsigned)(i + 1));
      cw_append_menu(menu, MF_STRING, (UINT)(IDM_CW_PASS_FIRST + i), name);
   }
   cw_append_menu(menu, MF_STRING, IDM_CW_PASS_CLEAR,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHADER_CLEAR_ALL_PASSES));
   cmd = cw_shp_menu(w, menu, anchor);
   if (cmd == IDM_CW_PASS_CLEAR)
      companion_core_shader_pass_remove(w->core, (size_t)-1);
   else if (cmd >= IDM_CW_PASS_FIRST && cmd <= IDM_CW_PASS_LAST)
      companion_core_shader_pass_remove(w->core,
            (size_t)(cmd - IDM_CW_PASS_FIRST));
}

/* Right-click on a pass's group: reset it, or all passes */
static void cw_shp_context(ui_companion_win32_wimp_t *w, POINT screen)
{
   size_t i;
   int cmd, pass = -1;
   POINT pt   = screen;
   HMENU menu = CreatePopupMenu();
   ScreenToClient(w->shp_body, &pt);
   for (i = 0; i < CW_SHP_PASS_MAX; i++)
      if (PtInRect(&w->shp_group[i], pt))
         pass = (int)i;
   if (pass < 0 || !menu)
   {
      if (menu)
         DestroyMenu(menu);
      return;
   }
   cw_append_menu(menu, MF_STRING, IDM_CW_SHP_RESET_PASS,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET_PASS));
   cw_append_menu(menu, MF_STRING, IDM_CW_SHP_RESET_ALL,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET_ALL_PASSES));
   cmd = (int)TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN
         | TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0,
         w->shp_hwnd, NULL);
   DestroyMenu(menu);
   if (cmd == IDM_CW_SHP_RESET_PASS || cmd == IDM_CW_SHP_RESET_ALL)
   {
      companion_core_shader_param_reset_pass(w->core,
            cmd == IDM_CW_SHP_RESET_PASS ? pass : -1);
      cw_shp_sync(w);
   }
}

/* The text of a value field was edited */
static void cw_shp_set_text(ui_companion_win32_wimp_t *w, size_t j, HWND ctl)
{
   float min, max, step;
   char text[64];
   double v;
   if (w->shp_syncing)
      return;
   text[0] = '\0';
   GetWindowTextA(ctl, text, sizeof(text));
   if (!text[0]
         || !companion_core_shader_param_range(w->core, j, &min, &max,
            &step, NULL))
      return;
   v = atof(text);
   if (v < min)
      v = min;
   if (v > max)
      v = max;
   companion_core_shader_param_set(w->core, j, (float)v);
   w->shp_syncing = true;
   SendMessageA(GetDlgItem(w->shp_body, IDC_CW_SHP_PARAM_FIRST
            + CW_SHP_ID_STEP * (int)j), TBM_SETPOS, TRUE,
         (LPARAM)companion_core_shader_param_slider(w->core, j));
   w->shp_syncing = false;
}

/* A parameter's slider moved */
static void cw_shp_slide(ui_companion_win32_wimp_t *w, HWND bar)
{
   int id = GetDlgCtrlID(bar) - IDC_CW_SHP_PARAM_FIRST;
   size_t j;
   HWND edit;
   char text[64];
   if (w->shp_syncing || id < 0 || id % CW_SHP_ID_STEP)
      return;
   j = (size_t)id / CW_SHP_ID_STEP;
   companion_core_shader_param_set_slider(w->core, j,
         (unsigned)SendMessageA(bar, TBM_GETPOS, 0, 0));
   if ((edit = GetDlgItem(w->shp_body, GetDlgCtrlID(bar) + 2)))
   {
      companion_core_shader_param_text(w->core, j, text, sizeof(text));
      w->shp_syncing = true;
      cw_set_text(edit, text);
      w->shp_syncing = false;
   }
}

static void cw_shp_pass_command(ui_companion_win32_wimp_t *w, int id,
      int code, HWND ctl)
{
   companion_shader_pass_t pass;
   size_t i = (size_t)(id - IDC_CW_SHP_PASS_FIRST) / CW_SHP_ID_STEP;
   LRESULT sel;
   int part = (id - IDC_CW_SHP_PASS_FIRST) % CW_SHP_ID_STEP;
   if (w->shp_syncing || !companion_core_shader_pass(w->core, i, &pass))
      return;
   if (part < 2)
   {
      if (code != CBN_SELCHANGE
            || (sel = SendMessageA(ctl, CB_GETCURSEL, 0, 0)) < 0)
         return;
      companion_core_shader_pass_set(w->core, i,
            part ? pass.filter : (unsigned)sel,
            part ? (unsigned)sel : pass.scale);
   }
   else if (code == BN_CLICKED)
   {
      companion_core_shader_pass_move(w->core, i, part == 2);
      cw_shp_post_refresh(w);
   }
}

static void cw_shp_command(ui_companion_win32_wimp_t *w, int id, int code,
      HWND ctl)
{
   if (id >= IDC_CW_SHP_PASS_FIRST)
   {
      cw_shp_pass_command(w, id, code, ctl);
      return;
   }
   if (id >= IDC_CW_SHP_PARAM_FIRST)
   {
      size_t j  = (size_t)(id - IDC_CW_SHP_PARAM_FIRST) / CW_SHP_ID_STEP;
      int part  = (id - IDC_CW_SHP_PARAM_FIRST) % CW_SHP_ID_STEP;
      if (w->shp_syncing)
         return;
      if (part == 1)
      {
         if (code == BN_CLICKED)
         {
            companion_core_shader_param_reset(w->core, j);
            cw_shp_sync_param(w, j);
         }
      }
      else if (part == 2)
      {
         if (code == EN_CHANGE)
            cw_shp_set_text(w, j, ctl);
      }
      else if (code == BN_CLICKED
            && companion_core_shader_param_kind(w->core, j)
            == COMPANION_SHADER_PARAM_CHECK)
      {
         float min, max, step;
         if (companion_core_shader_param_range(w->core, j, &min, &max,
                  &step, NULL))
            companion_core_shader_param_set(w->core, j,
                  SendMessageA(ctl, BM_GETCHECK, 0, 0) == BST_CHECKED
                  ? max : min);
      }
      return;
   }
   if (id >= IDC_CW_SHP_TOP_FIRST && id < IDC_CW_SHP_TOP_FIRST + CW_SHP_TOP_MAX)
   {
      rarch_setting_t *setting = w->shp_top[id - IDC_CW_SHP_TOP_FIRST];
      if (setting && !w->shp_syncing && code == BN_CLICKED)
      {
         companion_msetting_set(setting,
               SendMessageA(ctl, BM_GETCHECK, 0, 0) == BST_CHECKED
               ? 1.0 : 0.0);
         cw_shp_sync_top(w);
      }
      return;
   }
   switch (id)
   {
      case IDC_CW_SHP_SIM_RESET:
         {
            unsigned dims = companion_core_shader_sim_res(w->core,
                  COMPANION_SIM_RES_DEFAULT);
            char text[16];
            snprintf(text, sizeof(text), "%u", (unsigned)VIDEO_SCALE_W(dims));
            cw_set_text(GetDlgItem(w->shp_body, IDC_CW_SHP_SIM_W), text);
            snprintf(text, sizeof(text), "%u", (unsigned)VIDEO_SCALE_H(dims));
            cw_set_text(GetDlgItem(w->shp_body, IDC_CW_SHP_SIM_H), text);
         }
         break;
      case IDC_CW_SHP_SIM_SET:
         {
            char tw[16], th[16];
            tw[0] = th[0] = '\0';
            GetWindowTextA(GetDlgItem(w->shp_body, IDC_CW_SHP_SIM_W), tw,
                  sizeof(tw));
            GetWindowTextA(GetDlgItem(w->shp_body, IDC_CW_SHP_SIM_H), th,
                  sizeof(th));
            companion_core_shader_sim_res_set(w->core,
                  VIDEO_SCALE_PACK(atoi(tw), atoi(th)));
         }
         break;
      case IDC_CW_SHP_LOAD:
         cw_shp_load(w, ctl);
         cw_shp_post_refresh(w);
         break;
      case IDC_CW_SHP_SAVE:
         cw_actions_popup(w, w->shp_hwnd, ctl,
               COMPANION_ACTIONS_SHADER_PRESETS);
         cw_shp_post_refresh(w);
         break;
      case IDC_CW_SHP_REMOVE:
         cw_shp_remove(w, ctl);
         cw_shp_post_refresh(w);
         break;
      case IDC_CW_SHP_APPLY:
         companion_core_shader_apply(w->core);
         break;
      default:
         break;
   }
}

/* The body the controls sit in: what they report goes on to the window */
static LRESULT CALLBACK cw_shp_body_proc(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_COMMAND:
      case WM_HSCROLL:
      case WM_CONTEXTMENU:
         if (w && w->shp_hwnd)
            return SendMessageA(w->shp_hwnd, msg, wparam, lparam);
         break;
      default:
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static LRESULT CALLBACK cw_shp_wndproc(HWND hwnd, UINT msg, WPARAM wparam,
      LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_SHOWWINDOW:
         if (!wparam)
            cw_cycle_hidden(w, hwnd);
         break;
      case WM_ACTIVATE:
         cw_cycle_activate(w, wparam, lparam);
         if (w && LOWORD(wparam) != WA_INACTIVE)
            cw_shp_refresh(w);
         break;
      case WM_EXITSIZEMOVE:
         cw_window_persist(w, hwnd, COMPANION_WINDOW_SHADER_PARAMS);
         break;
      case WM_SIZE:
         if (w && w->shp_body && wparam != SIZE_MINIMIZED)
         {
            w->shp_built = false;
            cw_shp_refresh(w);
         }
         return 0;
      case CW_WM_SHADERS:
         if (w)
            cw_shp_refresh(w);
         return 0;
      case WM_VSCROLL:
         if (lparam) /* a control's, not the window's */
            return 0;
         /* fall through */
      case WM_MOUSEWHEEL:
         if (w && w->shp_body)
            cw_shp_scroll_to(w, cw_body_scroll_msg(w, hwnd, w->shp_height,
                     w->shp_scroll, msg, wparam));
         return 0;
      case WM_HSCROLL:
         if (w && lparam)
            cw_shp_slide(w, (HWND)lparam);
         return 0;
      case WM_CONTEXTMENU:
         if (w && w->shp_body)
         {
            POINT pt;
            pt.x = (short)LOWORD(lparam);
            pt.y = (short)HIWORD(lparam);
            if (lparam == (LPARAM)-1)
               GetCursorPos(&pt);
            cw_shp_context(w, pt);
         }
         return 0;
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_COMMAND:
         if (!w)
            break;
         if (LOWORD(wparam) == IDCANCEL)
         {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
         }
         cw_shp_command(w, LOWORD(wparam), HIWORD(wparam), (HWND)lparam);
         return 0;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static void cw_shp_show(ui_companion_win32_wimp_t *w)
{
   if (!w->shp_hwnd)
   {
      HINSTANCE inst = GetModuleHandleA(NULL);
      WNDCLASSA wc;
      memset(&wc, 0, sizeof(wc));
      wc.lpfnWndProc   = cw_shp_wndproc;
      wc.hInstance     = inst;
      wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
      wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
      wc.lpszClassName = COMPANION_WIN32_SHP_CLASS;
      cw_register_class(&wc);
      wc.lpfnWndProc   = cw_shp_body_proc;
      wc.lpszClassName = COMPANION_WIN32_SHP_BODY_CLASS;
      cw_register_class(&wc);
      w->shp_hwnd = cw_create(WS_EX_TOOLWINDOW, COMPANION_WIN32_SHP_CLASS,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SHADER_OPTIONS),
            WS_OVERLAPPEDWINDOW | WS_VSCROLL, CW_USEDEFAULT, CW_USEDEFAULT,
            CW_S(w, 760), CW_S(w, 600), w->hwnd, NULL, inst, NULL);
      if (!w->shp_hwnd)
         return;
      w->shp_body = cw_create(0, COMPANION_WIN32_SHP_BODY_CLASS, "",
            WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 0, 0,
            w->shp_hwnd, NULL, inst, NULL);
      cw_window_restore(w, w->shp_hwnd, COMPANION_WINDOW_SHADER_PARAMS);
      w->shp_built = false;
   }
   cw_shp_refresh(w);
   cw_quick_menu_opacity(w->shp_hwnd, companion_core_quick_menu_opacity());
   ShowWindow(w->shp_hwnd, SW_SHOW);
   SetForegroundWindow(w->shp_hwnd);
}

/* --- Cheats window (Qt's Cheats) --------------------------------------
 *
 * The same Cheats page as Qt's, over companion_cheats.h: a virtual list
 * of the cheats the filter lets through, the state image of its first
 * column the cheat's switch. Edit opens the fields of the cheat in a
 * window of their own; a row moves with Up and Down or by dragging it.
 * The search button turns the window to the cheat search and back. The
 * state and every action are the shared code's; this only draws them. */

#define CW_CHT_MAX_MATCHES 1000
#define CW_CHT_WM_REBUILD  (WM_APP + 41)

static void cw_cht_fill(ui_companion_win32_wimp_t *w);

static void cw_cht_show_ids(HWND hwnd, const int *ids, size_t n, int cmd)
{
   size_t i;
   for (i = 0; i < n; i++)
      ShowWindow(GetDlgItem(hwnd, ids[i]), cmd);
}

/* The window's two pages: the list, and the search */
static void cw_cht_page(ui_companion_win32_wimp_t *w, bool search)
{
   int i;
   static const int list_page[] = {
      IDC_CW_CHT_MANAGE, IDC_CW_CHT_APPLY, IDC_CW_CHT_AUTOLOAD,
      IDC_CW_CHT_AUTOTOGGLE, IDC_CW_CHT_FILTER_LABEL, IDC_CW_CHT_FILTER,
      IDC_CW_CHT_CLEAR, IDC_CW_CHT_LIST, IDC_CW_CHT_EDIT,
      IDC_CW_CHT_RESET, IDC_CW_CHT_UP, IDC_CW_CHT_DOWN };
   static const int search_page[] = {
      IDC_CW_CHT_MATCHES, IDC_CW_CHT_S_RUN, IDC_CW_CHT_S_ADD,
      IDC_CW_CHT_S_RESET, IDC_CW_CHT_S_COUNT, IDC_CW_CHT_S_CMPBOX,
      IDC_CW_CHT_S_SZBOX, IDC_CW_CHT_S_BIGENDIAN, IDC_CW_CHT_S_HEX,
      IDC_CW_CHT_S_VALUE_LABEL, IDC_CW_CHT_S_VALUE };
   w->cht_search_page = search;
   cw_cht_show_ids(w->cht_hwnd, list_page, sizeof(list_page) / sizeof(list_page[0]),
         search ? SW_HIDE : SW_SHOW);
   cw_cht_show_ids(w->cht_hwnd, search_page, sizeof(search_page) / sizeof(search_page[0]),
         search ? SW_SHOW : SW_HIDE);
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
      ShowWindow(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_CMP_FIRST + i),
            search ? SW_SHOW : SW_HIDE);
   for (i = 0; i <= 5; i++)
      ShowWindow(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_SZ_FIRST + i),
            search ? SW_SHOW : SW_HIDE);
   cw_set_text(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_SEARCH),
         msg_hash_to_str(search
            ? MENU_ENUM_LABEL_VALUE_BASIC_MENU_CONTROLS_BACK
            : MENU_ENUM_LABEL_VALUE_CHEAT_START_OR_CONT));
}

static void cw_cht_layout(ui_companion_win32_wimp_t *w, HWND hwnd)
{
   RECT rc;
   int i, m, bh, x, y, y1, half, rx, rw, gh, search_x, count_h;
   if (!w || !w->cht_list)
      return;
   GetClientRect(hwnd, &rc);
   m        = CW_S(w, 6);
   bh       = CW_S(w, 24);
   count_h  = CW_S(w, 18);
   search_x = rc.right - m - CW_S(w, 210);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_MANAGE), m, m, CW_S(w, 90), bh, TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_APPLY), m + CW_S(w, 96), m, CW_S(w, 110), bh, TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_SEARCH), search_x, m, CW_S(w, 210), bh, TRUE);
   /* the current cheat: after the buttons of the list page, first on the search's */
   x = w->cht_search_page ? m : m + CW_S(w, 214);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_FILE), x, m + CW_S(w, 5),
         search_x > x + CW_S(w, 60) ? search_x - x - m : CW_S(w, 60), CW_S(w, 16), TRUE);
   y1 = m + bh + m;

   /* the list page */
   y = y1;
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_AUTOLOAD), m, y, rc.right - 2 * m, CW_S(w, 20), TRUE);
   y += CW_S(w, 22);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_AUTOTOGGLE), m, y, rc.right - 2 * m, CW_S(w, 20), TRUE);
   y += CW_S(w, 26);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_FILTER_LABEL), m, y + CW_S(w, 4), CW_S(w, 50), CW_S(w, 18), TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_FILTER), m + CW_S(w, 54), y,
         rc.right - 2 * m - CW_S(w, 54) - CW_S(w, 70), CW_S(w, 22), TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_CLEAR), rc.right - m - CW_S(w, 64), y, CW_S(w, 64), CW_S(w, 22), TRUE);
   y += CW_S(w, 28);
   MoveWindow(w->cht_list, 0, y, rc.right, rc.bottom - y - bh - 2 * m, TRUE);
   y = rc.bottom - bh - m;
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_EDIT), m, y, CW_S(w, 70), bh, TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_RESET), m + CW_S(w, 76), y, CW_S(w, 70), bh, TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_UP), m + CW_S(w, 152), y, CW_S(w, 60), bh, TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_DOWN), m + CW_S(w, 218), y, CW_S(w, 60), bh, TRUE);

   /* the search page: the table has the left half, the rest the right */
   half = rc.right / 2;
   MoveWindow(w->cht_matches, m, y1, half - 2 * m,
         rc.bottom - y1 - count_h - 2 * m, TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_COUNT), m, rc.bottom - count_h - m,
         half - 2 * m, count_h, TRUE);
   rx = half + m;
   rw = rc.right - half - 2 * m;
   y  = y1;
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_RUN), rx, y, rw, bh, TRUE);
   y += bh + CW_S(w, 4);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_ADD), rx, y, rw, bh, TRUE);
   y += bh + CW_S(w, 4);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_RESET), rx, y, rw, bh, TRUE);
   y += bh + m;
   /* data size: six sizes and the two switches */
   gh = CW_S(w, 24 + 22 * 8);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_SZBOX), rx, y, rw, gh, TRUE);
   for (i = 0; i <= 5; i++)
      MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_SZ_FIRST + i), rx + CW_S(w, 12),
            y + CW_S(w, 18 + 22 * i), rw - CW_S(w, 24), CW_S(w, 20), TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_BIGENDIAN), rx + CW_S(w, 12),
         y + CW_S(w, 18 + 22 * 6), rw - CW_S(w, 24), CW_S(w, 20), TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_HEX), rx + CW_S(w, 12),
         y + CW_S(w, 18 + 22 * 7), rw - CW_S(w, 24), CW_S(w, 20), TRUE);
   y += gh + m;
   /* the comparison */
   gh = CW_S(w, 24 + 22 * COMPANION_CHEATS_SEARCH_COUNT);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_CMPBOX), rx, y, rw, gh, TRUE);
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
      MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_CMP_FIRST + i), rx + CW_S(w, 12),
            y + CW_S(w, 18 + 22 * i), rw - CW_S(w, 24), CW_S(w, 20), TRUE);
   y += gh + m;
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_VALUE_LABEL), rx, y + CW_S(w, 4),
         CW_S(w, 100), CW_S(w, 18), TRUE);
   MoveWindow(GetDlgItem(hwnd, IDC_CW_CHT_S_VALUE), rx + CW_S(w, 104), y,
         rw > CW_S(w, 104) ? rw - CW_S(w, 104) : CW_S(w, 20), CW_S(w, 22), TRUE);
}

/* --- The list page ------------------------------------------------------ */

/* The cheat the selected row is, -1 for none */
static int cw_cht_selected(ui_companion_win32_wimp_t *w)
{
   int sel = (int)SendMessageA(w->cht_list, LVM_GETNEXTITEM, (WPARAM)-1,
         MAKELPARAM(LVNI_SELECTED, 0));
   if (sel < 0 || (size_t)sel >= w->cht_shown_n)
      return -1;
   return (int)w->cht_shown[sel];
}

static void cw_cht_select_row(ui_companion_win32_wimp_t *w, int row)
{
   ListView_SetItemState(w->cht_list, row, LVIS_SELECTED | LVIS_FOCUSED,
         LVIS_SELECTED | LVIS_FOCUSED);
   SendMessageA(w->cht_list, LVM_ENSUREVISIBLE, (WPARAM)row, FALSE);
}

static void cw_cht_dispinfo(ui_companion_win32_wimp_t *w, cw_lvitem_t *it)
{
   size_t idx;
   char buf[96];
   if (it->iItem < 0 || (size_t)it->iItem >= w->cht_shown_n)
      return;
   idx = w->cht_shown[it->iItem];
   if ((it->mask & LVIF_STATE) && it->iSubItem == 0)
      it->state = INDEXTOSTATEIMAGEMASK(companion_cheats_enabled(idx) ? 2 : 1);
   if (!(it->mask & LVIF_TEXT) || !it->pszText || it->cchTextMax <= 0)
      return;
   if (it->iSubItem == 0)
      cw_t_into(it->pszText, it->cchTextMax, companion_cheats_desc(idx));
   else
   {
      companion_cheats_location(idx, buf, sizeof(buf));
      cw_t_into(it->pszText, it->cchTextMax, buf);
   }
}

static void cw_cht_toggle(ui_companion_win32_wimp_t *w, int row)
{
   size_t idx;
   if (row < 0 || (size_t)row >= w->cht_shown_n)
      return;
   idx = w->cht_shown[row];
   companion_cheats_set_enabled(idx, !companion_cheats_enabled(idx));
   InvalidateRect(w->cht_list, NULL, FALSE);
}

/* The rows the filter lets through, the switches, the current cheat */
static void cw_cht_fill(ui_companion_win32_wimp_t *w)
{
   char filter[256];
   char text[PATH_MAX_LENGTH + 64];
   size_t n = companion_cheats_count();
   HWND hwnd;
   if (!w->cht_list)
      return;
   hwnd = w->cht_hwnd;
   cw_get_text(GetDlgItem(hwnd, IDC_CW_CHT_FILTER), filter, sizeof(filter));
   free(w->cht_shown);
   w->cht_shown   = (unsigned*)malloc((n ? n : 1) * sizeof(unsigned));
   w->cht_shown_n = w->cht_shown
      ? companion_cheats_filter(filter, w->cht_shown, n ? n : 1) : 0;
   SendMessageA(w->cht_list, LVM_SETITEMCOUNT, (WPARAM)w->cht_shown_n, LVSICF_NOSCROLL);
   InvalidateRect(w->cht_list, NULL, FALSE);
   snprintf(text, sizeof(text), "%s %s",
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_CURRENT),
         companion_cheats_file());
   cw_set_text(GetDlgItem(hwnd, IDC_CW_CHT_FILE), text);
   SendMessageA(GetDlgItem(hwnd, IDC_CW_CHT_AUTOLOAD), BM_SETCHECK,
         companion_cheats_apply_after_load() ? BST_CHECKED : BST_UNCHECKED, 0);
   SendMessageA(GetDlgItem(hwnd, IDC_CW_CHT_AUTOTOGGLE), BM_SETCHECK,
         companion_cheats_apply_after_toggle() ? BST_CHECKED : BST_UNCHECKED, 0);
   /* a row moved in a filtered list has no place to land */
   EnableWindow(GetDlgItem(hwnd, IDC_CW_CHT_UP), !filter[0]);
   EnableWindow(GetDlgItem(hwnd, IDC_CW_CHT_DOWN), !filter[0]);
}

/* --- The window of one cheat's fields ------------------------------------ */

static void cw_chted_build(ui_companion_win32_wimp_t *w)
{
   HINSTANCE inst = GetModuleHandleA(NULL);
   HWND ed        = w->cht_editor;
   HWND c, next;
   unsigned f, v, rows = 0;
   RECT rc;
   int y, label_w, edit_x, edit_w;
   char text[PATH_MAX_LENGTH];

   /* the controls of the fields it had */
   for (c = GetWindow(ed, GW_CHILD); c; c = next)
   {
      next = GetWindow(c, GW_HWNDNEXT);
      DestroyWindow(c);
   }
   label_w = CW_S(w, 170);
   edit_x  = CW_S(w, 8) + label_w + CW_S(w, 8);
   edit_w  = CW_S(w, 300);
   for (f = 0; f < COMPANION_CHEAT_FIELD_COUNT; f++)
   {
      companion_cheat_field_info_t info;
      HWND ctl;
      int id = IDC_CW_CHT_FIELD_FIRST + (int)f;
      if (!companion_cheats_field(w->cht_edit_idx, (enum companion_cheat_field)f, &info))
         continue;
      y = CW_S(w, 8 + 28 * (int)rows);
      cw_create(0, "STATIC", msg_hash_to_str((enum msg_hash_enums)info.label),
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            CW_S(w, 8), y + CW_S(w, 4), label_w, CW_S(w, 18), ed, NULL, inst, NULL);
      switch (info.kind)
      {
         case COMPANION_CHEAT_KIND_TEXT:
            cw_create(WS_EX_CLIENTEDGE, "EDIT",
                  companion_cheats_field_text(w->cht_edit_idx, (enum companion_cheat_field)f),
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL,
                  edit_x, y, edit_w, CW_S(w, 22), ed,
                  (HMENU)(UINT_PTR_COMPAT)id, inst, NULL);
            break;
         case COMPANION_CHEAT_KIND_CHOICE:
            ctl = cw_create(0, "COMBOBOX", "",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                  edit_x, y, edit_w, CW_S(w, 220), ed,
                  (HMENU)(UINT_PTR_COMPAT)id, inst, NULL);
            if (ctl)
            {
               for (v = info.min; v <= info.max; v++)
                  cw_send_text(ctl, CB_ADDSTRING, 0, companion_cheats_field_choice(
                           (enum companion_cheat_field)f, v));
               SendMessageA(ctl, CB_SETCURSEL, (WPARAM)(companion_cheats_field_value(
                           w->cht_edit_idx, (enum companion_cheat_field)f) - info.min), 0);
            }
            break;
         case COMPANION_CHEAT_KIND_NUMBER:
            v = companion_cheats_field_value(w->cht_edit_idx, (enum companion_cheat_field)f);
            snprintf(text, sizeof(text), "%u (0x%X)", v, v);
            cw_create(WS_EX_CLIENTEDGE, "EDIT", text,
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL,
                  edit_x, y, edit_w, CW_S(w, 22), ed,
                  (HMENU)(UINT_PTR_COMPAT)id, inst, NULL);
            break;
         default:
            ctl = cw_create(0, "BUTTON", "",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
                  edit_x, y, CW_S(w, 20), CW_S(w, 22), ed,
                  (HMENU)(UINT_PTR_COMPAT)id, inst, NULL);
            if (ctl)
               SendMessageA(ctl, BM_SETCHECK, companion_cheats_field_value(
                        w->cht_edit_idx, (enum companion_cheat_field)f)
                     ? BST_CHECKED : BST_UNCHECKED, 0);
            break;
      }
      rows++;
   }
   y = CW_S(w, 8 + 28 * (int)rows);
   cw_table_button(ed, "Close", IDC_CW_CHT_ED_CLOSE, true);
   MoveWindow(GetDlgItem(ed, IDC_CW_CHT_ED_CLOSE),
         edit_x + edit_w - CW_S(w, 80), y + CW_S(w, 4), CW_S(w, 80), CW_S(w, 24), TRUE);
   cw_table_font(ed);
   /* the window as high as its fields */
   rc.left   = 0;
   rc.top    = 0;
   rc.right  = edit_x + edit_w + CW_S(w, 12);
   rc.bottom = y + CW_S(w, 40);
   AdjustWindowRect(&rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE);
   SetWindowPos(ed, NULL, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
         SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
   cw_set_text(ed, companion_cheats_desc(w->cht_edit_idx));
}

/* A field was changed: written to the cheat, as the menu's are */
static void cw_chted_commit(ui_companion_win32_wimp_t *w, int id, int code)
{
   companion_cheat_field_info_t info;
   enum companion_cheat_field f = (enum companion_cheat_field)(id - IDC_CW_CHT_FIELD_FIRST);
   HWND ctl = GetDlgItem(w->cht_editor, id);
   char text[PATH_MAX_LENGTH];
   unsigned v;
   char *p;
   int sel;

   if (!ctl || !companion_cheats_field(w->cht_edit_idx, f, &info))
      return;
   switch (info.kind)
   {
      case COMPANION_CHEAT_KIND_TEXT:
         if (code != EN_KILLFOCUS)
            return;
         cw_get_text(ctl, text, sizeof(text));
         companion_cheats_field_set_text(w->cht_edit_idx, f, text);
         break;
      case COMPANION_CHEAT_KIND_NUMBER:
         if (code != EN_KILLFOCUS)
            return;
         /* "262" or "0x106", with or without the part in brackets */
         cw_get_text(ctl, text, sizeof(text));
         if ((p = strchr(text, '(')))
            *p = '\0';
         if (companion_cheats_parse_number(text, &v))
            companion_cheats_field_set_value(w->cht_edit_idx, f, v);
         v = companion_cheats_field_value(w->cht_edit_idx, f);
         snprintf(text, sizeof(text), "%u (0x%X)", v, v);
         cw_set_text(ctl, text);
         break;
      case COMPANION_CHEAT_KIND_CHOICE:
         if (code != CBN_SELCHANGE)
            return;
         sel = (int)SendMessageA(ctl, CB_GETCURSEL, 0, 0);
         if (sel < 0)
            return;
         companion_cheats_field_set_value(w->cht_edit_idx, f, info.min + (unsigned)sel);
         /* a different handler or size: other fields apply; after this
          * notification, which comes from a control that goes */
         if (f == COMPANION_CHEAT_HANDLER || f == COMPANION_CHEAT_SEARCH_SIZE)
            PostMessageA(w->cht_editor, CW_CHT_WM_REBUILD, 0, 0);
         break;
      default:
         if (code != BN_CLICKED)
            return;
         companion_cheats_field_set_value(w->cht_edit_idx, f,
               SendMessageA(ctl, BM_GETCHECK, 0, 0) == BST_CHECKED ? 1 : 0);
         break;
   }
   InvalidateRect(w->cht_list, NULL, FALSE);
}

static LRESULT CALLBACK cw_chted_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case CW_CHT_WM_REBUILD:
         if (w && w->cht_edit_idx < companion_cheats_count())
            cw_chted_build(w);
         return 0;
      case WM_COMMAND:
         if (!w)
            break;
         if (LOWORD(wparam) == IDC_CW_CHT_ED_CLOSE || LOWORD(wparam) == IDCANCEL)
         {
            ShowWindow(hwnd, SW_HIDE);
            return 0;
         }
         if (     LOWORD(wparam) >= IDC_CW_CHT_FIELD_FIRST
               && LOWORD(wparam) <= IDC_CW_CHT_FIELD_LAST)
         {
            cw_chted_commit(w, LOWORD(wparam), HIWORD(wparam));
            return 0;
         }
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static void cw_chted_hide(ui_companion_win32_wimp_t *w)
{
   if (w->cht_editor)
      ShowWindow(w->cht_editor, SW_HIDE);
}

static void cw_chted_show(ui_companion_win32_wimp_t *w, size_t idx)
{
   if (!w->cht_editor)
   {
      HINSTANCE inst = GetModuleHandleA(NULL);
      WNDCLASSA wc;
      memset(&wc, 0, sizeof(wc));
      wc.lpfnWndProc   = cw_chted_wndproc;
      wc.hInstance     = inst;
      wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
      wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
      wc.lpszClassName = COMPANION_WIN32_CHTED_CLASS;
      cw_register_class(&wc);
      w->cht_editor = cw_create(WS_EX_TOOLWINDOW, COMPANION_WIN32_CHTED_CLASS, "",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_S(w, 520), CW_S(w, 400),
            w->cht_hwnd, NULL, inst, NULL);
      if (!w->cht_editor)
         return;
   }
   w->cht_edit_idx = idx;
   cw_chted_build(w);
   cw_quick_menu_opacity(w->cht_editor, companion_core_quick_menu_opacity());
   ShowWindow(w->cht_editor, SW_SHOW);
}

/* --- Manage, a row's menu, order --------------------------------------- */

static void cw_cht_manage_run(ui_companion_win32_wimp_t *w, HWND hwnd,
      enum companion_cheats_manage what)
{
   char dir[PATH_MAX_LENGTH], path[PATH_MAX_LENGTH];
   char name[NAME_MAX_LENGTH];
   char filter[32];
   const char *arg = NULL;

   if (what <= COMPANION_CHEATS_SAVE_AS)
   {
      cw_filter(filter, sizeof(filter), "*.cht");
      if (!companion_cheats_browse_dir(0, dir, sizeof(dir)))
         companion_cheats_browse_dir(1, dir, sizeof(dir));
      if (!cw_open_file(hwnd, filter, companion_cheats_manage_label(what), dir,
               what == COMPANION_CHEATS_SAVE_AS,
               what == COMPANION_CHEATS_SAVE_AS
               ? (OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY)
               : (OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY),
               path, sizeof(path)))
         return;
      arg = path;
      if (what == COMPANION_CHEATS_SAVE_AS)
      {
         /* saved in the cheat folder, under the name picked */
         strlcpy(name, path_basename(path), sizeof(name));
         path_remove_extension(name);
         arg = name;
      }
   }
   cw_chted_hide(w);
   companion_cheats_manage(what, arg);
   cw_cht_fill(w);
}

static void cw_cht_manage(ui_companion_win32_wimp_t *w, HWND hwnd, HWND anchor)
{
   unsigned i;
   RECT rc;
   int cmd;
   char text[NAME_MAX_LENGTH];
   HMENU menu = CreatePopupMenu();
   if (!menu)
      return;
   for (i = 0; i < COMPANION_CHEATS_MANAGE_COUNT; i++)
   {
      snprintf(text, sizeof(text), "%s%s",
            companion_cheats_manage_label((enum companion_cheats_manage)i),
            i <= COMPANION_CHEATS_SAVE_AS ? "..." : "");
      cw_append_menu(menu, MF_STRING, IDM_CW_CHT_MANAGE_FIRST + i, text);
   }
   GetWindowRect(anchor, &rc);
   cmd = (int)TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN
         | TPM_RETURNCMD | TPM_RIGHTBUTTON, rc.left, rc.bottom, 0, hwnd, NULL);
   DestroyMenu(menu);
   if (cmd >= IDM_CW_CHT_MANAGE_FIRST && cmd <= IDM_CW_CHT_MANAGE_LAST)
      cw_cht_manage_run(w, hwnd, (enum companion_cheats_manage)(cmd - IDM_CW_CHT_MANAGE_FIRST));
}

/* The right click on a cheat: the actions on it */
static void cw_cht_row_menu(ui_companion_win32_wimp_t *w, HWND hwnd, int row)
{
   unsigned i;
   int cmd;
   POINT pt;
   HMENU menu;
   if (row < 0 || (size_t)row >= w->cht_shown_n || !(menu = CreatePopupMenu()))
      return;
   for (i = 0; i < COMPANION_CHEATS_ROW_COUNT; i++)
      cw_append_menu(menu, MF_STRING, IDM_CW_CHT_ROW_FIRST + i,
            companion_cheats_row_label((enum companion_cheats_row)i));
   GetCursorPos(&pt);
   cmd = (int)TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN
         | TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
   DestroyMenu(menu);
   if (     cmd >= IDM_CW_CHT_ROW_FIRST && cmd <= IDM_CW_CHT_ROW_LAST
         && companion_cheats_row_action(
            (enum companion_cheats_row)(cmd - IDM_CW_CHT_ROW_FIRST),
            w->cht_shown[row]))
   {
      cw_chted_hide(w);
      cw_cht_fill(w);
   }
}

/* Cheat @from goes to place @to, and stays selected */
static void cw_cht_move(ui_companion_win32_wimp_t *w, int from, int to)
{
   if (from < 0 || to < 0 || from == to)
      return;
   if (!companion_cheats_move((size_t)from, (size_t)to))
      return;
   cw_chted_hide(w);
   cw_cht_fill(w);
   cw_cht_select_row(w, to);
}

/* --- The search page ------------------------------------------------------ */

static bool cw_cht_checked(HWND hwnd, int id)
{
   return SendMessageA(GetDlgItem(hwnd, id), BM_GETCHECK, 0, 0) == BST_CHECKED;
}

/* The entered value; false when it is not a number */
static bool cw_cht_search_value(ui_companion_win32_wimp_t *w, unsigned *value)
{
   char text[64], full[80];
   cw_get_text(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_S_VALUE), text, sizeof(text));
   if (cw_cht_checked(w->cht_hwnd, IDC_CW_CHT_S_HEX)
         && strncmp(text, "0x", 2) && strncmp(text, "0X", 2))
   {
      snprintf(full, sizeof(full), "0x%s", text);
      return companion_cheats_parse_number(full, value);
   }
   return companion_cheats_parse_number(text, value);
}

static int cw_cht_search_kind(ui_companion_win32_wimp_t *w)
{
   int i;
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
      if (cw_cht_checked(w->cht_hwnd, IDC_CW_CHT_CMP_FIRST + i))
         return i;
   return COMPANION_CHEATS_SEARCH_EQ;
}

/* The wording of the comparisons that hold the value, and what the
 * value box and the Search button may do */
static void cw_cht_search_labels(ui_companion_win32_wimp_t *w)
{
   int i;
   char text[160];
   unsigned value = 0;
   bool ok        = cw_cht_search_value(w, &value);
   bool uses      = companion_cheats_search_uses_value(
         (enum companion_cheats_search)cw_cht_search_kind(w));
   for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
   {
      companion_cheats_search_label((enum companion_cheats_search)i, value,
            text, sizeof(text));
      cw_set_text(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_CMP_FIRST + i), text);
   }
   EnableWindow(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_S_VALUE), uses);
   EnableWindow(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_S_RUN), !uses || ok);
}

/* The matches, the first of them */
static void cw_cht_match_fill(ui_companion_win32_wimp_t *w)
{
   char text[64];
   free(w->cht_match);
   w->cht_match   = (companion_cheats_match_t*)malloc(
         CW_CHT_MAX_MATCHES * sizeof(*w->cht_match));
   w->cht_match_n = w->cht_match ? companion_cheats_search_matches(0,
         w->cht_match, CW_CHT_MAX_MATCHES) : 0;
   SendMessageA(w->cht_matches, LVM_SETITEMCOUNT, (WPARAM)w->cht_match_n, LVSICF_NOSCROLL);
   InvalidateRect(w->cht_matches, NULL, FALSE);
   /* the menu's wording is a C format */
   snprintf(text, sizeof(text), msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_MATCHES),
         (unsigned)companion_cheats_search_count());
   cw_set_text(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_S_COUNT), text);
   cw_cht_search_labels(w);
}

static void cw_cht_match_dispinfo(ui_companion_win32_wimp_t *w, cw_lvitem_t *it)
{
   char buf[32];
   unsigned v;
   bool hex;
   if (!(it->mask & LVIF_TEXT) || !it->pszText || it->cchTextMax <= 0
         || it->iItem < 0 || (size_t)it->iItem >= w->cht_match_n)
      return;
   hex = cw_cht_checked(w->cht_hwnd, IDC_CW_CHT_S_HEX);
   if (it->iSubItem == 0)
      snprintf(buf, sizeof(buf), "%06X", w->cht_match[it->iItem].address);
   else
   {
      v = it->iSubItem == 1 ? w->cht_match[it->iItem].curr
         : w->cht_match[it->iItem].prev;
      companion_cheats_format_value(buf, sizeof(buf), v, hex);
   }
   cw_t_into(it->pszText, it->cchTextMax, buf);
}

/* Continues the search there is, or starts one, and shows its state */
static void cw_cht_search_enter(ui_companion_win32_wimp_t *w)
{
   int i;
   if (!companion_cheats_search_active())
      companion_cheats_search_start();
   for (i = 0; i <= 5; i++)
      SendMessageA(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_SZ_FIRST + i), BM_SETCHECK,
            (unsigned)i == companion_cheats_search_size() ? BST_CHECKED : BST_UNCHECKED, 0);
   SendMessageA(GetDlgItem(w->cht_hwnd, IDC_CW_CHT_S_BIGENDIAN), BM_SETCHECK,
         companion_cheats_search_big_endian() ? BST_CHECKED : BST_UNCHECKED, 0);
   cw_cht_match_fill(w);
}

static void cw_cht_search_toggle(ui_companion_win32_wimp_t *w)
{
   bool on = !w->cht_search_page;
   cw_cht_page(w, on);
   cw_cht_layout(w, w->cht_hwnd);
   if (on)
      cw_cht_search_enter(w);
   else
      cw_cht_fill(w);
}

/* The rows selected in the matches */
static size_t cw_cht_selected_matches(ui_companion_win32_wimp_t *w,
      companion_cheats_match_t *out, size_t max)
{
   size_t n = 0;
   int sel  = -1;
   while ((sel = (int)SendMessageA(w->cht_matches, LVM_GETNEXTITEM, (WPARAM)sel,
               MAKELPARAM(LVNI_SELECTED, 0))) >= 0 && n < max)
      if ((size_t)sel < w->cht_match_n)
         out[n++] = w->cht_match[sel];
   return n;
}

static void cw_cht_search_add(ui_companion_win32_wimp_t *w)
{
   size_t i, n;
   companion_cheats_match_t *rows = (companion_cheats_match_t*)malloc(
         CW_CHT_MAX_MATCHES * sizeof(*rows));
   if (!rows)
      return;
   n = cw_cht_selected_matches(w, rows, CW_CHT_MAX_MATCHES);
   for (i = 0; i < n; i++)
      companion_cheats_search_add(&rows[i]);
   free(rows);
}

static void cw_cht_matches_menu(ui_companion_win32_wimp_t *w, HWND hwnd)
{
   char text[96];
   POINT pt;
   int cmd;
   size_t i, n;
   companion_cheats_match_t *rows;
   HMENU menu = CreatePopupMenu();
   if (!menu)
      return;
   cw_append_menu(menu, MF_STRING, 1, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADD));
   cw_append_menu(menu, MF_STRING, 2, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_REMOVE_MATCH));
   snprintf(text, sizeof(text), msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_ADD_MATCHES),
         (unsigned)companion_cheats_search_count());
   cw_append_menu(menu, MF_STRING, 3, text);
   GetCursorPos(&pt);
   cmd = (int)TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN
         | TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
   DestroyMenu(menu);
   if (cmd == 1)
      cw_cht_search_add(w);
   else if (cmd == 3)
      companion_cheats_search_add_all();
   else if (cmd == 2 && (rows = (companion_cheats_match_t*)malloc(
               CW_CHT_MAX_MATCHES * sizeof(*rows))))
   {
      n = cw_cht_selected_matches(w, rows, CW_CHT_MAX_MATCHES);
      for (i = 0; i < n; i++)
         companion_cheats_search_remove(&rows[i]);
      free(rows);
      cw_cht_match_fill(w);
   }
}

/* --- The window ----------------------------------------------------------- */

static LRESULT CALLBACK cw_cht_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_SHOWWINDOW:
         if (!wparam)
            cw_cycle_hidden(w, hwnd);
         break;
      case WM_ACTIVATE:
         cw_cycle_activate(w, wparam, lparam);
         break;
      case WM_EXITSIZEMOVE:
         cw_window_persist(w, hwnd, COMPANION_WINDOW_CHEATS);
         break;
      case WM_GETMINMAXINFO:
         if (w)
         {
            MINMAXINFO *mm = (MINMAXINFO*)lparam;
            mm->ptMinTrackSize.x = CW_S(w, 640);
            mm->ptMinTrackSize.y = CW_S(w, 460);
         }
         return 0;
      case WM_SIZE:
         cw_cht_layout(w, hwnd);
         return 0;
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_MOUSEMOVE:
         /* a row dragged: where it would land is marked */
         if (w && w->cht_drag >= 0)
         {
            LVHITTESTINFO ht;
            POINT pt;
            pt.x = (short)LOWORD(lparam);
            pt.y = (short)HIWORD(lparam);
            MapWindowPoints(hwnd, w->cht_list, &pt, 1);
            ht.pt = pt;
            ListView_HitTest(w->cht_list, &ht);
            if (ht.iItem != w->cht_drag_over)
            {
               if (w->cht_drag_over >= 0)
                  ListView_SetItemState(w->cht_list, w->cht_drag_over, 0, LVIS_DROPHILITED);
               if (ht.iItem >= 0)
                  ListView_SetItemState(w->cht_list, ht.iItem, LVIS_DROPHILITED, LVIS_DROPHILITED);
               w->cht_drag_over = ht.iItem;
            }
            SetCursor(LoadCursor(NULL, IDC_SIZENS));
            return 0;
         }
         break;
      case WM_LBUTTONUP:
         if (w && w->cht_drag >= 0)
         {
            int from = w->cht_drag;
            int to   = w->cht_drag_over;
            if (to >= 0)
               ListView_SetItemState(w->cht_list, to, 0, LVIS_DROPHILITED);
            w->cht_drag      = -1;
            w->cht_drag_over = -1;
            ReleaseCapture();
            if (to >= 0 && (size_t)from < w->cht_shown_n && (size_t)to < w->cht_shown_n)
               cw_cht_move(w, (int)w->cht_shown[from], (int)w->cht_shown[to]);
            return 0;
         }
         break;
      case WM_CAPTURECHANGED:
         if (w && (HWND)lparam != hwnd && w->cht_drag >= 0)
         {
            if (w->cht_drag_over >= 0)
               ListView_SetItemState(w->cht_list, w->cht_drag_over, 0, LVIS_DROPHILITED);
            w->cht_drag      = -1;
            w->cht_drag_over = -1;
         }
         break;
      case WM_COMMAND:
         if (!w)
            break;
         if (     LOWORD(wparam) >= IDC_CW_CHT_SZ_FIRST
               && LOWORD(wparam) <= IDC_CW_CHT_SZ_FIRST + 5
               && HIWORD(wparam) == BN_CLICKED)
         {
            /* a new size starts the search over */
            companion_cheats_search_set_size((unsigned)(LOWORD(wparam) - IDC_CW_CHT_SZ_FIRST));
            cw_cht_match_fill(w);
            return 0;
         }
         if (     LOWORD(wparam) >= IDC_CW_CHT_CMP_FIRST
               && LOWORD(wparam) < IDC_CW_CHT_CMP_FIRST + COMPANION_CHEATS_SEARCH_COUNT
               && HIWORD(wparam) == BN_CLICKED)
         {
            cw_cht_search_labels(w);
            return 0;
         }
         switch (LOWORD(wparam))
         {
            case IDC_CW_CHT_MANAGE:
               cw_cht_manage(w, hwnd, (HWND)lparam);
               return 0;
            case IDC_CW_CHT_APPLY:
               companion_cheats_apply();
               return 0;
            case IDC_CW_CHT_SEARCH:
               cw_cht_search_toggle(w);
               return 0;
            case IDC_CW_CHT_AUTOLOAD:
               companion_cheats_set_apply_after_load(cw_cht_checked(hwnd, IDC_CW_CHT_AUTOLOAD));
               return 0;
            case IDC_CW_CHT_AUTOTOGGLE:
               companion_cheats_set_apply_after_toggle(cw_cht_checked(hwnd, IDC_CW_CHT_AUTOTOGGLE));
               return 0;
            case IDC_CW_CHT_FILTER:
               if (HIWORD(wparam) == EN_CHANGE)
                  cw_cht_fill(w);
               return 0;
            case IDC_CW_CHT_CLEAR:
               cw_set_text(GetDlgItem(hwnd, IDC_CW_CHT_FILTER), "");
               return 0;
            case IDC_CW_CHT_EDIT:
               {
                  int idx = cw_cht_selected(w);
                  if (idx >= 0)
                     cw_chted_show(w, (size_t)idx);
               }
               return 0;
            case IDC_CW_CHT_RESET:
               {
                  int idx = cw_cht_selected(w);
                  if (idx >= 0 && companion_cheats_reset((size_t)idx))
                  {
                     InvalidateRect(w->cht_list, NULL, FALSE);
                     if (w->cht_editor && IsWindowVisible(w->cht_editor))
                        cw_chted_build(w);
                  }
               }
               return 0;
            case IDC_CW_CHT_UP:
            case IDC_CW_CHT_DOWN:
               {
                  int idx = cw_cht_selected(w);
                  int to  = LOWORD(wparam) == IDC_CW_CHT_UP ? idx - 1 : idx + 1;
                  if (idx >= 0 && to >= 0 && (size_t)to < companion_cheats_count())
                     cw_cht_move(w, idx, to);
               }
               return 0;
            case IDC_CW_CHT_S_RUN:
               {
                  unsigned value = 0;
                  enum companion_cheats_search what =
                     (enum companion_cheats_search)cw_cht_search_kind(w);
                  if (companion_cheats_search_uses_value(what)
                        && !cw_cht_search_value(w, &value))
                     return 0;
                  companion_cheats_search_run(what, value);
                  cw_cht_match_fill(w);
               }
               return 0;
            case IDC_CW_CHT_S_ADD:
               cw_cht_search_add(w);
               return 0;
            case IDC_CW_CHT_S_RESET:
               companion_cheats_search_start();
               cw_cht_match_fill(w);
               return 0;
            case IDC_CW_CHT_S_BIGENDIAN:
               companion_cheats_search_set_big_endian(cw_cht_checked(hwnd, IDC_CW_CHT_S_BIGENDIAN));
               cw_cht_match_fill(w);
               return 0;
            case IDC_CW_CHT_S_HEX:
               InvalidateRect(w->cht_matches, NULL, FALSE);
               cw_cht_search_labels(w);
               return 0;
            case IDC_CW_CHT_S_VALUE:
               if (HIWORD(wparam) == EN_CHANGE)
                  cw_cht_search_labels(w);
               return 0;
         }
         break;
      case WM_NOTIFY:
         if (!w)
            break;
         {
            NMHDR *hdr = (NMHDR*)lparam;
            if (hdr->idFrom == IDC_CW_CHT_LIST)
            {
               if (hdr->code == CW_LVN_GETDISPINFO)
               {
                  cw_cht_dispinfo(w, &((cw_nmlvdispinfo_t*)lparam)->item);
                  return 0;
               }
               if (hdr->code == NM_CLICK)
               {
                  /* the box in front of a row switches the cheat */
                  LVHITTESTINFO ht;
                  ht.pt = ((NMITEMACTIVATE*)lparam)->ptAction;
                  ListView_HitTest(w->cht_list, &ht);
                  if (ht.iItem >= 0 && (ht.flags & LVHT_ONITEMSTATEICON))
                     cw_cht_toggle(w, ht.iItem);
                  return 0;
               }
               if (hdr->code == LVN_KEYDOWN)
               {
                  if (((NMLVKEYDOWN*)lparam)->wVKey == VK_SPACE)
                     cw_cht_toggle(w, (int)SendMessageA(w->cht_list, LVM_GETNEXTITEM,
                              (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0)));
                  return 0;
               }
               if (hdr->code == NM_RCLICK)
               {
                  cw_cht_row_menu(w, hwnd, ((NMITEMACTIVATE*)lparam)->iItem);
                  return 0;
               }
               if (hdr->code == LVN_BEGINDRAG)
               {
                  /* only the whole list moves: not under a filter */
                  if (IsWindowEnabled(GetDlgItem(hwnd, IDC_CW_CHT_UP)))
                  {
                     w->cht_drag      = ((NMLISTVIEW*)lparam)->iItem;
                     w->cht_drag_over = -1;
                     SetCapture(hwnd);
                  }
                  return 0;
               }
            }
            else if (hdr->idFrom == IDC_CW_CHT_MATCHES)
            {
               if (hdr->code == CW_LVN_GETDISPINFO)
               {
                  cw_cht_match_dispinfo(w, &((cw_nmlvdispinfo_t*)lparam)->item);
                  return 0;
               }
               if (hdr->code == NM_RCLICK)
               {
                  cw_cht_matches_menu(w, hwnd);
                  return 0;
               }
            }
         }
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static void cw_cht_show(ui_companion_win32_wimp_t *w)
{
   if (!w->cht_hwnd)
   {
      HINSTANCE inst = GetModuleHandleA(NULL);
      HWND hwnd;
      int i;
      w->cht_drag      = -1;
      w->cht_drag_over = -1;
      hwnd = w->cht_hwnd = cw_table_window(w, COMPANION_WIN32_CHT_CLASS,
            cw_cht_wndproc, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_CHEAT_OPTIONS),
            760, &w->cht_list, IDC_CW_CHT_LIST, LVS_OWNERDATA);
      if (!hwnd)
         return;
      /* the state image of a row is its switch */
      SendMessageA(w->cht_list, LVM_SETEXTENDEDLISTVIEWSTYLE, 0,
            LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES);
      cw_table_column(w, w->cht_list, 0,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_DESC), 460);
      cw_table_column(w, w->cht_list, 1,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADDRESS), 200);

      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_MANAGE), IDC_CW_CHT_MANAGE, false);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_CHANGES), IDC_CW_CHT_APPLY, false);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_START_OR_CONT), IDC_CW_CHT_SEARCH, false);
      cw_create(0, "STATIC", "", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_FILE, inst, NULL);
      cw_create(0, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_AFTER_LOAD),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_AUTOLOAD, inst, NULL);
      cw_create(0, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_APPLY_AFTER_TOGGLE),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_AUTOTOGGLE, inst, NULL);
      cw_create(0, "STATIC", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH),
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_FILTER_LABEL, inst, NULL);
      cw_create(WS_EX_CLIENTEDGE, "EDIT", "",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_FILTER, inst, NULL);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_SEARCH_CLEAR), IDC_CW_CHT_CLEAR, false);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_EDIT), IDC_CW_CHT_EDIT, false);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET), IDC_CW_CHT_RESET, false);
      cw_table_button(hwnd, "Up", IDC_CW_CHT_UP, false);
      cw_table_button(hwnd, "Down", IDC_CW_CHT_DOWN, false);

      /* the search page */
      w->cht_matches = cw_create(WS_EX_CLIENTEDGE, "SysListView32", "",
            WS_CHILD | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_OWNERDATA,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_MATCHES, inst, NULL);
      SendMessageA(w->cht_matches, LVM_SETEXTENDEDLISTVIEWSTYLE, 0, LVS_EX_FULLROWSELECT);
      cw_table_column(w, w->cht_matches, 0,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADDRESS), 90);
      cw_table_column(w, w->cht_matches, 1,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_CURR_VALUE), 90);
      cw_table_column(w, w->cht_matches, 2,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_PREV_VALUE), 90);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_SEARCH), IDC_CW_CHT_S_RUN, false);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ADD), IDC_CW_CHT_S_ADD, false);
      cw_table_button(hwnd, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET), IDC_CW_CHT_S_RESET, false);
      cw_create(0, "STATIC", "", WS_CHILD | SS_LEFT | SS_NOPREFIX,
            0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_S_COUNT, inst, NULL);
      cw_create(0, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_COMPARISON),
            WS_CHILD | BS_GROUPBOX, 0, 0, 0, 0, hwnd,
            (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_S_CMPBOX, inst, NULL);
      cw_create(0, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_DATA_SIZE),
            WS_CHILD | BS_GROUPBOX, 0, 0, 0, 0, hwnd,
            (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_S_SZBOX, inst, NULL);
      /* each set of radios is one group: the first of it starts it */
      for (i = 0; i < COMPANION_CHEATS_SEARCH_COUNT; i++)
         cw_create(0, "BUTTON", "",
               WS_CHILD | WS_TABSTOP | BS_AUTORADIOBUTTON | (i == 0 ? WS_GROUP : 0),
               0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)(IDC_CW_CHT_CMP_FIRST + i), inst, NULL);
      SendMessageA(GetDlgItem(hwnd, IDC_CW_CHT_CMP_FIRST + COMPANION_CHEATS_SEARCH_EQ),
            BM_SETCHECK, BST_CHECKED, 0);
      for (i = 0; i <= 5; i++)
         cw_create(0, "BUTTON", companion_cheats_field_choice(COMPANION_CHEAT_SEARCH_SIZE, (unsigned)i),
               WS_CHILD | WS_TABSTOP | BS_AUTORADIOBUTTON | (i == 0 ? WS_GROUP : 0),
               0, 0, 0, 0, hwnd, (HMENU)(UINT_PTR_COMPAT)(IDC_CW_CHT_SZ_FIRST + i), inst, NULL);
      cw_create(0, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CHEAT_BIG_ENDIAN),
            WS_CHILD | WS_TABSTOP | WS_GROUP | BS_AUTOCHECKBOX, 0, 0, 0, 0, hwnd,
            (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_S_BIGENDIAN, inst, NULL);
      cw_create(0, "BUTTON", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_HEX),
            WS_CHILD | WS_TABSTOP | BS_AUTOCHECKBOX, 0, 0, 0, 0, hwnd,
            (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_S_HEX, inst, NULL);
      cw_create(0, "STATIC", msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CHEATS_ENTER_VALUE),
            WS_CHILD | SS_LEFT | SS_NOPREFIX, 0, 0, 0, 0, hwnd,
            (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_S_VALUE_LABEL, inst, NULL);
      cw_create(WS_EX_CLIENTEDGE, "EDIT", "",
            WS_CHILD | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd,
            (HMENU)(UINT_PTR_COMPAT)IDC_CW_CHT_S_VALUE, inst, NULL);
      cw_table_font(hwnd);
      cw_window_restore(w, hwnd, COMPANION_WINDOW_CHEATS);
      cw_cht_page(w, false);
   }
   else if (w->cht_search_page)
      cw_cht_search_enter(w);
   cw_cht_layout(w, w->cht_hwnd);
   cw_cht_fill(w);
   cw_quick_menu_opacity(w->cht_hwnd, companion_core_quick_menu_opacity());
   ShowWindow(w->cht_hwnd, SW_SHOW);
   SetForegroundWindow(w->cht_hwnd);
}

/* --- Options window (Qt's View > Options) ------------------------------
 * setting | value. Double-click (or Enter) on a bool toggles it, on a
 * choice cycles it; on a number or text it opens the value for editing
 * in the field below; Apply sets it through the core. */

static void cw_set_fill(ui_companion_win32_wimp_t *w)
{
   size_t i, n;
   if (!w->set_list)
      return;
   SendMessageA(w->set_list, LVM_DELETEALLITEMS, 0, 0);
   n = companion_core_setting_count(w->core);
   for (i = 0; i < n; i++)
   {
      LVITEMA it;
      char buf[PATH_MAX_LENGTH];
      memset(&it, 0, sizeof(it));
      it.mask    = LVIF_TEXT;
      it.iItem   = (int)i;
      it.pszText = (LPSTR)companion_core_setting_label(w->core, i);
      cw_lv_item(w->set_list, LVM_INSERTITEMA, 0, &it);
      companion_core_setting_get(w->core, i, buf, sizeof(buf));
      if (companion_core_setting_kind(w->core, i) == COMPANION_SETTING_BOOL)
      {
         /* the value is read before the buffer is overwritten */
         bool on = (buf[0] == '1');
         if (on)
            strlcpy(buf, "Yes", sizeof(buf));
         else
            strlcpy(buf, "No", sizeof(buf));
      }
      it.iSubItem = 1;
      it.pszText  = buf;
      cw_lv_item(w->set_list, LVM_SETITEMTEXTA, (WPARAM)i, &it);
   }
   /* after every edit: the theme and highlight are among them */
   cw_theme_update(false);
}

static void cw_set_activate(ui_companion_win32_wimp_t *w, int item)
{
   char buf[PATH_MAX_LENGTH];
   if (item < 0 || (size_t)item >= companion_core_setting_count(w->core))
      return;
   companion_core_setting_get(w->core, (size_t)item, buf, sizeof(buf));
   switch (companion_core_setting_kind(w->core, (size_t)item))
   {
      case COMPANION_SETTING_BOOL:
         companion_core_setting_set(w->core, (size_t)item, buf[0] == '1' ? "0" : "1");
         break;
      case COMPANION_SETTING_CHOICE:
         {
            size_t c, n = companion_core_setting_choice_count(w->core, (size_t)item);
            for (c = 0; c < n; c++)
               if (string_is_equal(companion_core_setting_choice(w->core, (size_t)item, c), buf))
                  break;
            if (n)
               companion_core_setting_set(w->core, (size_t)item,
                     companion_core_setting_choice(w->core, (size_t)item, (c + 1) % n));
         }
         break;
      default:
         cw_set_text(w->set_edit, buf);
         SetFocus(w->set_edit);
         SendMessageA(w->set_edit, EM_SETSEL, 0, -1);
         return;
   }
   cw_set_fill(w);
   ListView_SetItemState(w->set_list, item, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

static LRESULT CALLBACK cw_set_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_SIZE:
         if (w && w->set_list)
         {
            RECT rc;
            GetClientRect(hwnd, &rc);
            MoveWindow(w->set_list, 0, 0, rc.right, rc.bottom - 34, TRUE);
            MoveWindow(w->set_edit, 5, rc.bottom - 29, rc.right - 190, 24, TRUE);
            MoveWindow(GetDlgItem(hwnd, IDC_CW_SET_APPLY), rc.right - 180, rc.bottom - 29, 85, 24, TRUE);
            MoveWindow(GetDlgItem(hwnd, IDC_CW_SET_CLOSE), rc.right - 90,  rc.bottom - 29, 85, 24, TRUE);
         }
         return 0;
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_COMMAND:
         if (!w)
            break;
         switch (LOWORD(wparam))
         {
            case IDC_CW_SET_APPLY:
            case IDOK:
               {
                  int sel = (int)SendMessageA(w->set_list, LVM_GETNEXTITEM, (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
                  char txt[PATH_MAX_LENGTH];
                  cw_get_text(w->set_edit, txt, sizeof(txt));
                  if (sel >= 0 && !companion_core_setting_set(w->core, (size_t)sel, txt))
                     MessageBeep(MB_ICONEXCLAMATION);
                  cw_set_fill(w);
               }
               return 0;
            case IDC_CW_SET_CLOSE:
            case IDCANCEL:
               ShowWindow(hwnd, SW_HIDE);
               return 0;
         }
         break;
      case WM_NOTIFY:
         if (w && ((NMHDR*)lparam)->idFrom == IDC_CW_SET_LIST)
         {
            NMHDR *hdr = (NMHDR*)lparam;
            if (hdr->code == CW_LVN_GETINFOTIP)
            {
               /* The tooltip for the hovered row: the same one-line help
                * the Qt dialog shows. */
               cw_nmlvgetinfotip_t *tip = (cw_nmlvgetinfotip_t*)lparam;
               const char *help = companion_core_setting_sublabel(w->core,
                     (size_t)tip->iItem);
               if (tip->pszText && tip->cchTextMax > 0 && help && *help)
                  cw_t_into(tip->pszText, tip->cchTextMax, help);
               return 0;
            }
            if (hdr->code == NM_DBLCLK || hdr->code == NM_RETURN)
            {
               int sel = (int)SendMessageA(w->set_list, LVM_GETNEXTITEM, (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
               cw_set_activate(w, sel);
               return 0;
            }
            if (hdr->code == NM_RCLICK)
            {
               /* Qt's right-click Reset to Default, on the row clicked */
               int sel = ((NMITEMACTIVATE*)lparam)->iItem;
               POINT pt;
               HMENU menu;
               if (sel < 0 || !(menu = CreatePopupMenu()))
                  return 0;
               cw_append_menu(menu, MF_STRING, IDM_CW_SET_RESET,
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RESET_TO_DEFAULT));
               GetCursorPos(&pt);
               if (     TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN
                           | TPM_RIGHTBUTTON | TPM_RETURNCMD,
                           pt.x, pt.y, 0, hwnd, NULL) == IDM_CW_SET_RESET
                     && companion_core_setting_row_reset(w->core, (size_t)sel))
               {
                  char buf[PATH_MAX_LENGTH];
                  cw_set_fill(w);
                  ListView_SetItemState(w->set_list, sel,
                        LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                  companion_core_setting_get(w->core, (size_t)sel, buf, sizeof(buf));
                  cw_set_text(w->set_edit, buf);
               }
               DestroyMenu(menu);
               return 0;
            }
            if (hdr->code == LVN_ITEMCHANGED)
            {
               NMLISTVIEW *nm = (NMLISTVIEW*)lparam;
               if ((nm->uChanged & LVIF_STATE) && (nm->uNewState & LVIS_SELECTED))
               {
                  char buf[PATH_MAX_LENGTH];
                  companion_core_setting_get(w->core, (size_t)nm->iItem, buf, sizeof(buf));
                  cw_set_text(w->set_edit, buf);
               }
            }
         }
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static void cw_set_show(ui_companion_win32_wimp_t *w)
{
   if (!w->set_hwnd)
   {
      HINSTANCE inst = GetModuleHandleA(NULL);
      w->set_hwnd = cw_table_window(w, COMPANION_WIN32_SET_CLASS, cw_set_wndproc,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS), 620,
            &w->set_list, IDC_CW_SET_LIST, 0);
      if (!w->set_hwnd)
         return;
      cw_table_column(w, w->set_list, 0, "Setting", 330);
      cw_table_column(w, w->set_list, 1, "Value", 260);
      /* Hover help per row, served from LVN_GETINFOTIP below. */
      SendMessageA(w->set_list, LVM_SETEXTENDEDLISTVIEWSTYLE,
            LVS_EX_INFOTIP, LVS_EX_INFOTIP);
      cw_infotip_wrap(w, w->set_list);
      w->set_edit = cw_create(WS_EX_CLIENTEDGE, "EDIT", "",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL,
            0, 0, 0, 0, w->set_hwnd, (HMENU)IDC_CW_SET_EDIT, inst, NULL);
      cw_table_button(w->set_hwnd, "Apply", IDC_CW_SET_APPLY, true);
      cw_table_button(w->set_hwnd, "Close", IDC_CW_SET_CLOSE, false);
      cw_table_font(w->set_hwnd);
   }
   cw_set_fill(w);
   ShowWindow(w->set_hwnd, SW_SHOW);
   SetForegroundWindow(w->set_hwnd);
}

/* --- Controller Shortcuts window ----------------------------------------
 * The hotkeys list's combinations and macros as rows of text: picking a
 * row puts its text in the field below and how it is written under the
 * list; Apply sets it, an empty field takes it out, and the rows are
 * read again - the empty row to add the next moves on. */

static void cw_sc_fill(ui_companion_win32_wimp_t *w, int keep)
{
   size_t i, n;
   if (!w->sc_list)
      return;
   SendMessageA(w->sc_list, LVM_DELETEALLITEMS, 0, 0);
   n = companion_core_shortcut_count(w->core);
   for (i = 0; i < n; i++)
   {
      LVITEMA it;
      char label[64], text[512];
      memset(&it, 0, sizeof(it));
      it.mask    = LVIF_TEXT;
      it.iItem   = (int)i;
      it.pszText = (LPSTR)companion_core_shortcut_label(w->core, i, label, sizeof(label));
      cw_lv_item(w->sc_list, LVM_INSERTITEMA, 0, &it);
      it.iSubItem = 1;
      it.pszText  = (LPSTR)companion_core_shortcut_get(w->core, i, text, sizeof(text));
      cw_lv_item(w->sc_list, LVM_SETITEMTEXTA, (WPARAM)i, &it);
   }
   if (keep >= 0 && (size_t)keep < n)
      ListView_SetItemState(w->sc_list, keep, LVIS_SELECTED | LVIS_FOCUSED,
            LVIS_SELECTED | LVIS_FOCUSED);
}

static int cw_sc_selected(ui_companion_win32_wimp_t *w)
{
   return (int)SendMessageA(w->sc_list, LVM_GETNEXTITEM, (WPARAM)-1,
         MAKELPARAM(LVNI_SELECTED, 0));
}

static void cw_sc_select(ui_companion_win32_wimp_t *w, int item)
{
   char text[512];
   char help[2048];
   if (item < 0)
      return;
   cw_set_text(w->sc_edit, companion_core_shortcut_get(w->core, (size_t)item,
            text, sizeof(text)));
   cw_set_text(w->sc_help, companion_core_shortcut_help(w->core,
            companion_core_shortcut_is_macro(w->core, (size_t)item),
            help, sizeof(help)));
}

static LRESULT CALLBACK cw_sc_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   switch (msg)
   {
      case WM_SIZE:
         if (w && w->sc_list)
         {
            RECT rc;
            GetClientRect(hwnd, &rc);
            MoveWindow(w->sc_list, 0, 0, rc.right, rc.bottom - 94, TRUE);
            MoveWindow(w->sc_help, 5, rc.bottom - 89, rc.right - 10, 56, TRUE);
            MoveWindow(w->sc_edit, 5, rc.bottom - 29, rc.right - 190, 24, TRUE);
            MoveWindow(GetDlgItem(hwnd, IDC_CW_SC_APPLY), rc.right - 180, rc.bottom - 29, 85, 24, TRUE);
            MoveWindow(GetDlgItem(hwnd, IDC_CW_SC_CLOSE), rc.right - 90,  rc.bottom - 29, 85, 24, TRUE);
         }
         return 0;
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_COMMAND:
         if (!w)
            break;
         switch (LOWORD(wparam))
         {
            case IDC_CW_SC_APPLY:
            case IDOK:
               {
                  int sel = cw_sc_selected(w);
                  char txt[512];
                  cw_get_text(w->sc_edit, txt, sizeof(txt));
                  if (sel < 0 || !companion_core_shortcut_set(w->core, (size_t)sel, txt))
                  {
                     MessageBeep(MB_ICONEXCLAMATION);
                     return 0;
                  }
                  cw_sc_fill(w, sel);
                  cw_sc_select(w, cw_sc_selected(w));
               }
               return 0;
            case IDC_CW_SC_CLOSE:
            case IDCANCEL:
               ShowWindow(hwnd, SW_HIDE);
               return 0;
         }
         break;
      case WM_NOTIFY:
         if (w && ((NMHDR*)lparam)->idFrom == IDC_CW_SC_LIST)
         {
            NMHDR *hdr = (NMHDR*)lparam;
            if (hdr->code == NM_DBLCLK || hdr->code == NM_RETURN)
            {
               SetFocus(w->sc_edit);
               SendMessageA(w->sc_edit, EM_SETSEL, 0, -1);
               return 0;
            }
            if (hdr->code == LVN_ITEMCHANGED)
            {
               NMLISTVIEW *nm = (NMLISTVIEW*)lparam;
               if ((nm->uChanged & LVIF_STATE) && (nm->uNewState & LVIS_SELECTED))
                  cw_sc_select(w, nm->iItem);
            }
         }
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static void cw_sc_show(ui_companion_win32_wimp_t *w)
{
   if (!w->sc_hwnd)
   {
      HINSTANCE inst = GetModuleHandleA(NULL);
      w->sc_hwnd = cw_table_window(w, COMPANION_WIN32_SC_CLASS, cw_sc_wndproc,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CONTROLLER_SHORTCUTS),
            640, &w->sc_list, IDC_CW_SC_LIST, 0);
      if (!w->sc_hwnd)
         return;
      cw_table_column(w, w->sc_list, 0, "Shortcut", 160);
      cw_table_column(w, w->sc_list, 1, "As written", 450);
      w->sc_help = cw_create(0, "STATIC", "",
            WS_CHILD | WS_VISIBLE | SS_LEFT,
            0, 0, 0, 0, w->sc_hwnd, (HMENU)IDC_CW_SC_HELP, inst, NULL);
      w->sc_edit = cw_create(WS_EX_CLIENTEDGE, "EDIT", "",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_AUTOHSCROLL,
            0, 0, 0, 0, w->sc_hwnd, (HMENU)IDC_CW_SC_EDIT, inst, NULL);
      cw_table_button(w->sc_hwnd, "Apply", IDC_CW_SC_APPLY, true);
      cw_table_button(w->sc_hwnd, "Close", IDC_CW_SC_CLOSE, false);
      cw_table_font(w->sc_hwnd);
   }
   cw_sc_fill(w, 0);
   cw_sc_select(w, cw_sc_selected(w));
   ShowWindow(w->sc_hwnd, SW_SHOW);
   SetForegroundWindow(w->sc_hwnd);
}

/* Qt's Load Custom Core: a file picker for a core library. */
/* Qt's Load Custom Core: pick a core library from disk and load it.
 * From the File menu (@owner the companion) and from the Load Core
 * window's button (@owner that window, which goes away on success). */
static void cw_load_custom_core(ui_companion_win32_wimp_t *w, HWND owner)
{
   char path[PATH_MAX_LENGTH];
   if (cw_open_file(owner, "Core libraries (*.dll)\0*.dll\0All files\0*.*\0",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CUSTOM_CORE), NULL, false,
            OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY,
            path, sizeof(path))
         && companion_core_load_core(w->core, path)
         && owner == w->cores_hwnd)
      ShowWindow(w->cores_hwnd, SW_HIDE);
}

static long cw_selected_entry(ui_companion_win32_wimp_t *w);
static void cw_run_selected(ui_companion_win32_wimp_t *w);

/* --- Core section (launch-with combo, like Qt's Core dock) ------------- */

/* Item data in the combo: the companion_launch_selection of that row; the
 * core path for the first three kinds is kept in a parallel table. */
#define CW_COMBO_MAX 8
static char cw_combo_paths[CW_COMBO_MAX][PATH_MAX_LENGTH];

static void cw_core_combo_fill(ui_companion_win32_wimp_t *w, long entry)
{
   companion_launch_option_t *opts = w->combo_opts;
   size_t i, n = 0;
   const struct playlist_entry *e = NULL;
   char pl_name[NAME_MAX_LENGTH];
   LRESULT idx;

   if (!w || !w->core_combo)
      return;
   SendMessageA(w->core_combo, CB_RESETCONTENT, 0, 0);

   pl_name[0] = '\0';
   if (entry >= 0 && !w->browse_mode)
      e = companion_core_entry(w->core, (size_t)entry);
   if (e && e->db_name)
   {
      strlcpy(pl_name, e->db_name, sizeof(pl_name));
      path_remove_extension(pl_name);
   }

   n = companion_core_launch_options(w->core,
         e ? e->core_path : NULL, e ? e->core_name : NULL, pl_name,
         companion_core_pref_suggest_loaded_core_first(w->core),
         opts, CW_COMBO_MAX - 2);

   for (i = 0; i < n; i++)
   {
      idx = cw_send_text(w->core_combo, CB_ADDSTRING, 0, opts[i].name);
      if (idx >= 0 && idx < CW_COMBO_MAX)
      {
         SendMessageA(w->core_combo, CB_SETITEMDATA, (WPARAM)idx,
               (LPARAM)opts[i].selection);
         strlcpy(cw_combo_paths[idx], opts[i].path, PATH_MAX_LENGTH);
      }
   }
   idx = cw_send_text(w->core_combo, CB_ADDSTRING, 0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_SELECTION_ASK));
   if (idx >= 0)
      SendMessageA(w->core_combo, CB_SETITEMDATA, (WPARAM)idx,
            (LPARAM)COMPANION_LAUNCH_ASK);
   {
      char label[64];
      snprintf(label, sizeof(label), "%s...",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CORE));
      idx = cw_send_text(w->core_combo, CB_ADDSTRING, 0, label);
      if (idx >= 0)
         SendMessageA(w->core_combo, CB_SETITEMDATA, (WPARAM)idx,
               (LPARAM)COMPANION_LAUNCH_LOAD_CORE);
   }
   SendMessageA(w->core_combo, CB_SETCURSEL, 0, 0);
   w->combo_last = 0;
}

/* Core path the Core combo currently names: the running / entry / default
 * core for those kinds, else the running core's path. */
static const char *cw_combo_core_path(ui_companion_win32_wimp_t *w)
{
   LRESULT idx, sel;
   if (!w->core_combo)
      return companion_core_current_core_path(w->core);
   idx = SendMessageA(w->core_combo, CB_GETCURSEL, 0, 0);
   if (idx < 0 || idx >= CW_COMBO_MAX)
      return companion_core_current_core_path(w->core);
   sel = SendMessageA(w->core_combo, CB_GETITEMDATA, (WPARAM)idx, 0);
   switch ((enum companion_launch_selection)sel)
   {
      case COMPANION_LAUNCH_CURRENT:
      case COMPANION_LAUNCH_PLAYLIST_SAVED:
      case COMPANION_LAUNCH_PLAYLIST_DEFAULT:
         if (cw_combo_paths[idx][0])
            return cw_combo_paths[idx];
         break;
      default:
         break;
   }
   return companion_core_current_core_path(w->core);
}

/* Run the selected entry with the core chosen in the combo. */
static void cw_run_with_combo(ui_companion_win32_wimp_t *w)
{
   char content[PATH_MAX_LENGTH];
   const struct playlist_entry *e;
   LRESULT idx;
   LRESULT sel;
   long entry = cw_selected_entry(w);

   if (w->browse_mode || entry < 0)
   {
      cw_run_selected(w); /* browse mode / nothing: the default path */
      return;
   }
   e = companion_core_entry(w->core, (size_t)entry);
   if (!e)
      return;

   idx = SendMessageA(w->core_combo, CB_GETCURSEL, 0, 0);
   sel = (idx >= 0) ? SendMessageA(w->core_combo, CB_GETITEMDATA, (WPARAM)idx, 0)
                    : COMPANION_LAUNCH_ASK;

   switch ((enum companion_launch_selection)sel)
   {
      case COMPANION_LAUNCH_CURRENT:
      case COMPANION_LAUNCH_PLAYLIST_SAVED:
      case COMPANION_LAUNCH_PLAYLIST_DEFAULT:
         if (idx < CW_COMBO_MAX && companion_core_request_load_content(
                  w->core, cw_combo_paths[idx], e->path, e->label,
                  e->db_name, e->crc32))
            ShowWindow(w->hwnd, SW_HIDE);
         else
            cw_status_set(w, "Failed to load the content.");
         return;
      case COMPANION_LAUNCH_LOAD_CORE:
         cw_cores_show(w, NULL);
         return;
      case COMPANION_LAUNCH_ASK:
      default:
         strlcpy(content, e->path ? e->path : "", sizeof(content));
         cw_cores_show(w, content);
         return;
   }
}

/* Status-bar default, as Qt shows: "<version> - <core or No Core>". */
static void cw_status_default(ui_companion_win32_wimp_t *w)
{
   char buf[NAME_MAX_LENGTH + 32];
   const char *core = companion_core_current_core_name(w->core);
   snprintf(buf, sizeof(buf), "%s - %s", PACKAGE_VERSION,
         (core && *core) ? core
         : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE));
   cw_status_set(w, buf);
}

static LRESULT cw_selected_row(ui_companion_win32_wimp_t *w)
{
   return SendMessageA(w->entries, LVM_GETNEXTITEM,
         (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
}

/* The playlist-entry (or browse) index behind the selected row. Browse
 * rows are never filtered so row == index there; playlist rows carry the
 * entry index in lParam because a filter makes rows non-contiguous.
 * Returns -1 when nothing is selected. */
static long cw_selected_entry(ui_companion_win32_wimp_t *w)
{
   LRESULT row = cw_selected_row(w);
   if (row < 0 || (size_t)row >= w->row_count)
      return -1;
   return (long)w->rows[row]; /* browse rows map 1:1 */
}

static void cw_run_selected(ui_companion_win32_wimp_t *w)
{
   char content[PATH_MAX_LENGTH];
   long idx = cw_selected_entry(w);
   if (idx < 0)
      return;

   if (w->browse_mode)
   {
      bool needs_core = false;
      int r = companion_core_browse_activate(w->core, (size_t)idx,
            NULL, &needs_core, content, sizeof(content));
      if (r == 0)
         cw_status_set(w, "Loading..."); /* entered a directory: lands via callback */
      else if (r == 1)
         ShowWindow(w->hwnd, SW_HIDE); /* content loaded */
      else if (needs_core)
         cw_cores_show(w, content);  /* pick a core for this file */
      return;
   }

   /* No usable core for this entry: ask, filtered to what runs it. */
   if (companion_core_entry_needs_core(w->core, (size_t)idx,
            content, sizeof(content)))
   {
      cw_cores_show(w, content);
      return;
   }

   if (companion_core_request_load_entry(w->core, (size_t)idx))
      ShowWindow(w->hwnd, SW_HIDE);
}

static void cw_browse_enter(ui_companion_win32_wimp_t *w)
{
   w->browse_mode = true;
   if (w->tabs)
      SendMessageA(w->tabs, TCM_SETCURSEL, 1, 0);
   /* Qt shows no boxart for the browser: clear now, not when the
    * listing lands. */
   cw_boxart_browse(w, -1);
   cw_core_combo_fill(w, -1);
   cw_info_fill(w);
   ShowWindow(w->br_up, SW_SHOW);
   ShowWindow(w->br_start, SW_SHOW);
   ShowWindow(w->br_downloads, SW_SHOW);
   cw_layout(w);
   /* First entry: the content directory, or the drive list / root; it
    * lands through the callback. Otherwise show what we have. */
   if (!companion_core_browse_count(w->core) && !companion_core_browse_busy(w->core))
   {
      companion_core_browse_open(w->core, NULL);
      cw_status_set(w, "Loading...");
   }
   else
      cw_browse_rebuild(w);
}

/* Reload the selected playlist after an edit (the core keeps its own
 * parsed copy; the edit went to disk / the menu's cached object). */
static void cw_reload_selected_playlist(ui_companion_win32_wimp_t *w)
{
   size_t sel = companion_core_selected_playlist(w->core);
   if (sel != (size_t)-1)
      companion_core_select_playlist(w->core, sel);
}

static void cw_delete_selected(ui_companion_win32_wimp_t *w)
{
   size_t sel = companion_core_selected_playlist(w->core);
   long idx   = cw_selected_entry(w);
   const char *path;

   if (idx < 0 || sel == (size_t)-1)
      return;
   if (cw_message_box(w->hwnd, "Delete this playlist entry?", COMPANION_WIN32_TITLE,
            MB_YESNO | MB_ICONQUESTION) != IDYES)
      return;

   /* The entry's own playlist file and its index there - under All
    * Playlists these differ from the selected slot / aggregate index. */
   path = companion_core_entry_playlist_path(w->core, (size_t)idx);
   if (path && companion_core_playlist_delete_entry(w->core, path,
            companion_core_entry_index_in_playlist(w->core, (size_t)idx)))
      cw_reload_selected_playlist(w);
}

static void cw_associate_core(ui_companion_win32_wimp_t *w, UINT id)
{
   size_t sel = w->ctx_playlist;
   const char *core_path = NULL;

   if (sel == (size_t)-1)
      sel = companion_core_selected_playlist(w->core);
   if (sel == (size_t)-1)
      return;
   if (id != IDM_CW_ASSOC_DETECT)
      core_path = companion_core_installed_core_path(w->core,
            (size_t)(id - IDM_CW_ASSOC_BASE));

   companion_core_playlist_set_default_core(w->core,
         companion_core_playlist_path(w->core, sel), core_path);
}

/* --- Load Core window -------------------------------------------------- */

/* The picker's status bar height (0 until it exists). */
static int cw_cores_status_height(ui_companion_win32_wimp_t *w)
{
   RECT r;
   if (!w->cores_status || !GetWindowRect(w->cores_status, &r))
      return 0;
   return r.bottom - r.top;
}

/* Size and place the picker: both columns at their content width, every
 * one of the @rows rows visible without a scrollbar when the work area
 * allows it, clamped to the work area otherwise, centred over the
 * companion window (companion_place_window: the same rule the Qt and
 * Cocoa pickers use). The need is the list's columns plus a vertical
 * scrollbar's worth in case the height is clamped, its header and rows,
 * the button strip and the window frame; the Version column takes any
 * spare width. */
static void cw_cores_place(ui_companion_win32_wimp_t *w, size_t rows)
{
   RECT wa, owner, item, hdr, frame;
   HWND header;
   int name_w, ver_w, row_h = 0, hdr_h = 0;
   int list_w, list_h;
   companion_rect_t avail, ownr, out;

   if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0))
   {
      wa.left = wa.top = 0;
      wa.right  = GetSystemMetrics(SM_CXSCREEN);
      wa.bottom = GetSystemMetrics(SM_CYSCREEN);
   }
   SendMessageA(w->cores_list, LVM_SETCOLUMNWIDTH, 0, LVSCW_AUTOSIZE);
   SendMessageA(w->cores_list, LVM_SETCOLUMNWIDTH, 1, LVSCW_AUTOSIZE);
   name_w = (int)SendMessageA(w->cores_list, LVM_GETCOLUMNWIDTH, 0, 0);
   ver_w  = (int)SendMessageA(w->cores_list, LVM_GETCOLUMNWIDTH, 1, 0);
   if (name_w < CW_S(w, 200))
   {
      name_w = CW_S(w, 200);
      SendMessageA(w->cores_list, LVM_SETCOLUMNWIDTH, 0, (LPARAM)name_w);
   }
   if (ver_w < CW_S(w, 90))
      ver_w = CW_S(w, 90);
   if (rows)
   {
      item.left = LVIR_BOUNDS;
      if (SendMessageA(w->cores_list, LVM_GETITEMRECT, 0, (LPARAM)&item))
         row_h = item.bottom - item.top;
   }
   if (row_h <= 0)
      row_h = w->text_h + CW_S(w, 4);
   header = (HWND)SendMessageA(w->cores_list, LVM_GETHEADER, 0, 0);
   if (header && GetWindowRect(header, &hdr))
      hdr_h = hdr.bottom - hdr.top;
   if (hdr_h <= 0)
      hdr_h = w->text_h + CW_S(w, 8);
   list_w = name_w + ver_w + GetSystemMetrics(SM_CXVSCROLL)
      + 2 * GetSystemMetrics(SM_CXEDGE) + CW_S(w, 4);
   list_h = hdr_h + (int)rows * row_h + 2 * GetSystemMetrics(SM_CYEDGE) + CW_S(w, 4);

   frame.left = frame.top = 0;
   frame.right  = list_w;
   frame.bottom = list_h + CW_S(w, COMPANION_WIN32_CORES_STRIP)
      + cw_cores_status_height(w);
   AdjustWindowRectEx(&frame, (DWORD)GetWindowLongPtrA(w->cores_hwnd, GWL_STYLE),
         FALSE, (DWORD)GetWindowLongPtrA(w->cores_hwnd, GWL_EXSTYLE));

   avail.pos  = VIDEO_POS_PACK(wa.left, wa.top);
   avail.dims = VIDEO_SCALE_PACK(wa.right - wa.left, wa.bottom - wa.top);
   if (w->hwnd && GetWindowRect(w->hwnd, &owner) && !IsIconic(w->hwnd))
   {
      ownr.pos  = VIDEO_POS_PACK(owner.left, owner.top);
      ownr.dims = VIDEO_SCALE_PACK(owner.right - owner.left,
            owner.bottom - owner.top);
   }
   else
      ownr = avail;
   companion_place_window(&avail, &ownr,
         VIDEO_SCALE_PACK(frame.right - frame.left, frame.bottom - frame.top),
         VIDEO_SCALE_PACK(CW_S(w, COMPANION_WIN32_CORES_MIN_W),
            CW_S(w, COMPANION_WIN32_CORES_MIN_H)),
         &out);
   SetWindowPos(w->cores_hwnd, NULL, VIDEO_POS_X(out.pos), VIDEO_POS_Y(out.pos),
         (int)VIDEO_SCALE_W(out.dims), (int)VIDEO_SCALE_H(out.dims),
         SWP_NOZORDER | SWP_NOACTIVATE);
   /* The Version column takes what is left of the client width. */
   {
      RECT rc;
      GetClientRect(w->cores_list, &rc);
      if (rc.right - name_w > ver_w)
         SendMessageA(w->cores_list, LVM_SETCOLUMNWIDTH, 1,
               (LPARAM)(rc.right - name_w));
      else
         SendMessageA(w->cores_list, LVM_SETCOLUMNWIDTH, 1, (LPARAM)ver_w);
   }
}

static void cw_cores_fill(ui_companion_win32_wimp_t *w)
{
   size_t i, n;
   LVITEMA item;

   size_t supported;

   SendMessageA(w->cores_list, LVM_DELETEALLITEMS, 0, 0);
   SendMessageA(w->cores_list, WM_SETREDRAW, FALSE, 0);

   /* When launching specific content, put the cores that can run it
    * first and show only those; otherwise show every installed core. */
   n = companion_core_installed_core_count(w->core);
   if (w->cores_content[0])
   {
      supported = companion_core_installed_cores_supporting(w->core,
            w->cores_content);
      if (supported > 0)
         n = supported;
   }

   for (i = 0; i < n; i++)
   {
      const char *name    = companion_core_installed_core_name(w->core, i);
      const char *version = companion_core_installed_core_version(w->core, i);

      memset(&item, 0, sizeof(item));
      item.mask     = LVIF_TEXT | LVIF_PARAM;
      item.iItem    = (int)i;
      item.lParam   = (LPARAM)i;
      item.pszText  = (LPSTR)(name ? name : "");
      /* LVS_SORTASCENDING files the row by name: the version goes on
       * the row the insert reports, not on row i. */
      item.iItem    = (int)cw_lv_item(w->cores_list, LVM_INSERTITEMA, 0, &item);
      if (item.iItem < 0)
         continue;
      item.mask     = LVIF_TEXT;
      item.iSubItem = 1;
      item.pszText  = (LPSTR)(version ? version : "");
      SendMessageA(w->cores_list, LVM_SETITEMA, 0, (LPARAM)&item);
   }

   SendMessageA(w->cores_list, WM_SETREDRAW, TRUE, 0);
   if (n)
      ListView_SetItemState(w->cores_list, 0,
            LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
   cw_cores_place(w, n);
}

static void cw_cores_load_selected(ui_companion_win32_wimp_t *w)
{
   LVITEMA item;
   LRESULT idx = SendMessageA(w->cores_list, LVM_GETNEXTITEM,
         (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
   const char *path;

   if (idx < 0)
      return;

   /* The list may be sorted by the user; the core index rides in lParam. */
   memset(&item, 0, sizeof(item));
   item.mask  = LVIF_PARAM;
   item.iItem = (int)idx;
   if (!SendMessageA(w->cores_list, LVM_GETITEMA, 0, (LPARAM)&item))
      return;

   path = companion_core_installed_core_path(w->core, (size_t)item.lParam);
   ShowWindow(w->cores_hwnd, SW_HIDE);

   if (w->cores_content[0])
   {
      /* Run the pending content with the chosen core. */
      if (companion_core_request_load_content(w->core, path,
               w->cores_content, NULL, NULL, NULL))
         ShowWindow(w->hwnd, SW_HIDE);
      else
         cw_status_set(w, "Failed to load the content.");
      w->cores_content[0] = '\0';
   }
   else if (companion_core_load_core(w->core, path))
      cw_status_set(w, "Core loaded.");
   else
   {
#ifdef HAVE_CORE_LOAD_CHECK
      /* Held back by the load check, which says why. The list's path
       * went with the load's rebuild of the list. */
      if (core_load_check_refused(path_get(RARCH_PATH_CORE)))
         cw_status_set(w, "");
      else
#endif
      cw_status_set(w, "Failed to load the core.");
   }
}

static LRESULT CALLBACK cw_cores_wndproc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;

   switch (msg)
   {
      case WM_SHOWWINDOW:
         /* Every way out of the window (Load, Cancel, the close box)
          * hides it: if the Core combo is sitting on "Load Core...",
          * put its last real pick back, as Qt does when its Load Core
          * window closes. */
         if (!wparam && w && w->core_combo && w->combo_last >= 0)
         {
            LRESULT idx = SendMessageA(w->core_combo, CB_GETCURSEL, 0, 0);
            if (     idx >= 0
                  && SendMessageA(w->core_combo, CB_GETITEMDATA, (WPARAM)idx, 0)
                     == COMPANION_LAUNCH_LOAD_CORE)
            {
               SendMessageA(w->core_combo, CB_SETCURSEL, (WPARAM)w->combo_last, 0);
               cw_info_fill(w);
            }
         }
         break;
      case WM_SIZE:
         if (w && w->cores_list)
         {
            /* Qt's LoadCoreWindow: the table, "Load Custom Core..." at
             * the bottom left, a status bar. */
            RECT rc;
            int strip    = CW_S(w, COMPANION_WIN32_CORES_STRIP);
            int bw       = CW_S(w, 130);
            int bh       = CW_S(w, 24);
            int gap      = CW_S(w, 5);
            int status_h = cw_cores_status_height(w);
            GetClientRect(hwnd, &rc);
            if (w->cores_status)
               SendMessageA(w->cores_status, WM_SIZE, 0, 0);
            MoveWindow(w->cores_list, 0, 0, rc.right, rc.bottom - status_h - strip, TRUE);
            MoveWindow(GetDlgItem(hwnd, IDC_CW_CORES_CUSTOM),
                  gap, rc.bottom - status_h - bh - gap, bw, bh, TRUE);
         }
         return 0;
      case WM_CLOSE:
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_COMMAND:
         if (!w)
            break;
         switch (LOWORD(wparam))
         {
            case IDOK:
               cw_cores_load_selected(w);
               return 0;
            case IDC_CW_CORES_CUSTOM:
               cw_load_custom_core(w, hwnd);
               return 0;
            case IDCANCEL:
               ShowWindow(hwnd, SW_HIDE);
               return 0;
            default:
               break;
         }
         break;
      case WM_NOTIFY:
         if (w && ((NMHDR*)lparam)->idFrom == IDC_CW_CORES)
         {
            switch (((NMHDR*)lparam)->code)
            {
               case NM_DBLCLK:
               case NM_RETURN:
                  cw_cores_load_selected(w);
                  return 0;
               case LVN_KEYDOWN:
                  /* Escape closes, as Qt's does. */
                  if (((NMLVKEYDOWN*)lparam)->wVKey == VK_ESCAPE)
                  {
                     ShowWindow(hwnd, SW_HIDE);
                     return 0;
                  }
                  break;
               default:
                  break;
            }
         }
         break;
      default:
         break;
   }
   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

static bool cw_cores_create(ui_companion_win32_wimp_t *w)
{
   WNDCLASSA wc;
   LVCOLUMNA col;
   HINSTANCE inst = GetModuleHandleA(NULL);

   if (w->cores_hwnd)
      return true;

   wc.lpfnWndProc   = cw_cores_wndproc;
   wc.hInstance     = inst;
   wc.hCursor       = LoadCursorA(NULL, MAKEINTRESOURCEA(32512));
   wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
   wc.lpszClassName = COMPANION_WIN32_CORES_CLASS;
   wc.hIcon         = LoadIconA(inst, MAKEINTRESOURCEA(IDI_ICON));
   wc.style         = 0;
   wc.cbClsExtra    = 0;
   wc.cbWndExtra    = 0;
   wc.lpszMenuName  = NULL;
   if (!cw_register_class(&wc))
      return false;
   w->cores_class_registered = true;

   /* Owned by the companion window so it stays above it and hides with
    * it; WS_EX_TOOLWINDOW keeps it off the taskbar. */
   w->cores_hwnd = cw_create(WS_EX_TOOLWINDOW, COMPANION_WIN32_CORES_CLASS,
         "Load Core", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
         CW_USEDEFAULT, CW_USEDEFAULT,
         CW_S(w, COMPANION_WIN32_CORES_MIN_W), CW_S(w, COMPANION_WIN32_CORES_MIN_H),
         w->hwnd, NULL, inst, NULL);
   if (!w->cores_hwnd)
      return false;

   w->cores_list = cw_create(WS_EX_CLIENTEDGE, "SysListView32", "",
         WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL
         | LVS_SHOWSELALWAYS | LVS_SORTASCENDING,
         0, 0, 0, 0, w->cores_hwnd, (HMENU)IDC_CW_CORES, inst, NULL);
   {
      HWND b = cw_create(0, "BUTTON",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CUSTOM_CORE),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, w->cores_hwnd, (HMENU)IDC_CW_CORES_CUSTOM, inst, NULL);
      if (b && w->font)
         SendMessageA(b, WM_SETFONT, (WPARAM)w->font, TRUE);
   }
   w->cores_status = cw_create(0, "msctls_statusbar32", "",
         WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
         0, 0, 0, 0, w->cores_hwnd, (HMENU)IDC_CW_CORES_STATUS, inst, NULL);
   if (!w->cores_list)
      return false;
   if (w->font)
      SendMessageA(w->cores_list, WM_SETFONT, (WPARAM)w->font, TRUE);

   SendMessageA(w->cores_list, LVM_SETEXTENDEDLISTVIEWSTYLE,
         LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);

   memset(&col, 0, sizeof(col));
   col.mask     = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
   col.pszText  = (LPSTR)"Name";
   col.cx       = 280;
   col.iSubItem = 0;
   cw_lv_column(w->cores_list, LVM_INSERTCOLUMNA, 0, &col);
   col.pszText  = (LPSTR)"Version";
   col.cx       = 110;
   col.iSubItem = 1;
   cw_lv_column(w->cores_list, LVM_INSERTCOLUMNA, 1, &col);

   SendMessageA(w->cores_hwnd, WM_SIZE, 0, 0);
   return true;
}

static void cw_cores_show(ui_companion_win32_wimp_t *w, const char *content)
{
   if (!cw_cores_create(w))
   {
      cw_status_set(w, "Could not open the core list.");
      return;
   }
   if (content && *content)
      strlcpy(w->cores_content, content, sizeof(w->cores_content));
   else
      w->cores_content[0] = '\0';
   cw_cores_fill(w);
   if (w->cores_status)
   {
      /* Qt's picker shows "<version> - <core>" at the right of its
       * status bar; two leading tabs right-align a status-bar part. */
      char buf[NAME_MAX_LENGTH + 34];
      const char *core = companion_core_current_core_name(w->core);
      snprintf(buf, sizeof(buf), "\t\t%s - %s", PACKAGE_VERSION,
            (core && *core) ? core
            : msg_hash_to_str(MENU_ENUM_LABEL_VALUE_NO_CORE));
      cw_send_text(w->cores_status, SB_SETTEXTA, 0, buf);
   }
   ShowWindow(w->cores_hwnd, SW_SHOW);
   SetForegroundWindow(w->cores_hwnd);
   SetFocus(w->cores_list);
}

/* SHBrowseForFolder is in shell32 on Windows 95 with the desktop update
 * and in every later release; ANSI entry point, no BIF_NEWDIALOGSTYLE. */
static void cw_scan_directory(ui_companion_win32_wimp_t *w)
{
   char dir[PATH_MAX_LENGTH];

   if (!cw_pick_folder(w->hwnd, "Select a directory to scan for content",
            dir, sizeof(dir)))
      return;
   if (companion_core_request_scan(w->core, dir))
      cw_status_set(w, "Scanning...");
   else
      cw_status_set(w, companion_core_scan_refusal());
}

static void cw_context_menu(ui_companion_win32_wimp_t *w, HWND from,
      int x, int y)
{
   HMENU menu = CreatePopupMenu();
   POINT pt;

   if (!menu)
      return;

   /* Keyboard-invoked (x,y == -1): anchor at the control. */
   if (x == -1 && y == -1)
   {
      RECT rc;
      GetWindowRect(from, &rc);
      x = rc.left + 8;
      y = rc.top  + 8;
   }
   pt.x = x;
   pt.y = y;

   if (from == w->entries)
   {
      cw_append_menu(menu, MF_STRING, IDM_CW_RUN,          "&Run");
      cw_append_menu(menu, MF_SEPARATOR, 0, NULL);
      cw_append_menu(menu, MF_STRING, IDM_CW_ADD_FILES,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_ADD_FILES));
      cw_append_menu(menu, MF_STRING, IDM_CW_DELETE_ENTRY, "&Delete Entry");
   }
   else if (from == w->playlists)
   {
      HMENU assoc = CreatePopupMenu();
      POINT cl    = pt;
      LRESULT hit;

      LVHITTESTINFO ht;
      ScreenToClient(w->playlists, &cl);
      memset(&ht, 0, sizeof(ht));
      ht.pt = cl;
      hit   = SendMessageA(w->playlists, LVM_HITTEST, 0, (LPARAM)&ht);
      w->ctx_playlist = (hit < 0) ? (size_t)-1 : (size_t)hit;

      if (assoc)
      {
         size_t i, n = companion_core_installed_core_count(w->core);
         if (n > (size_t)(IDM_CW_ASSOC_MAX - IDM_CW_ASSOC_BASE))
            n = (size_t)(IDM_CW_ASSOC_MAX - IDM_CW_ASSOC_BASE);

         cw_append_menu(assoc, MF_STRING, IDM_CW_ASSOC_DETECT, "<Detect>");
         if (n)
            cw_append_menu(assoc, MF_SEPARATOR, 0, NULL);
         for (i = 0; i < n; i++)
         {
            const char *name = companion_core_installed_core_name(w->core, i);
            cw_append_menu(assoc, MF_STRING, IDM_CW_ASSOC_BASE + (UINT)i,
                  name ? name : "");
         }
         cw_append_menu(menu, MF_POPUP, (UINT_PTR_COMPAT)assoc,
               "&Associate Core");
      }
      cw_append_menu(menu, MF_STRING, IDM_CW_NEW_PLAYLIST,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NEW_PLAYLIST));
      cw_append_menu(menu, MF_STRING, IDM_CW_RENAME_PLAYLIST,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_RENAME_PLAYLIST));
      cw_append_menu(menu, MF_STRING, IDM_CW_DELETE_PLAYLIST,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE_PLAYLIST));
      cw_append_menu(menu, MF_SEPARATOR, 0, NULL);
      cw_append_menu(menu, MF_STRING, IDM_CW_HIDE_PLAYLIST,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_HIDE));
      /* Qt's "Hidden Playlists": each entry puts itself back. */
      {
         size_t hi, hn = companion_core_hidden_count(w->core);
         HMENU hidden  = CreatePopupMenu();
         if (hn > (size_t)(IDM_CW_UNHIDE_LAST - IDM_CW_UNHIDE_FIRST + 1))
            hn = (size_t)(IDM_CW_UNHIDE_LAST - IDM_CW_UNHIDE_FIRST + 1);
         for (hi = 0; hi < hn; hi++)
         {
            const char *nm = companion_core_hidden_name(w->core, hi);
            cw_append_menu(hidden, MF_STRING, (UINT)(IDM_CW_UNHIDE_FIRST + hi),
                  nm ? nm : "");
         }
         if (!hn)
            cw_append_menu(hidden, MF_STRING | MF_GRAYED, 0, "(none)");
         cw_append_menu(menu, MF_POPUP, (UINT_PTR_COMPAT)hidden,
               msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_HIDDEN_PLAYLISTS));
      }
      cw_append_menu(menu, MF_SEPARATOR, 0, NULL);
      cw_append_menu(menu, MF_STRING, IDM_CW_REFRESH, "Re&fresh Playlists");
   }

   TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON,
         pt.x, pt.y, 0, w->hwnd, NULL);
   DestroyMenu(menu); /* destroys the submenu too */
}

/* File > New Playlist: a free default name, then the label is opened
 * for editing - the in-place rename the menu already has, so there is
 * no dialog to write. (Its own frame: the path buffer would otherwise
 * sit in the window procedure's.) */
static void cw_playlist_new(ui_companion_win32_wimp_t *w)
{
   char name[64], out[PATH_MAX_LENGTH];
   unsigned k;
   for (k = 0; k < 100; k++)
   {
      if (k)
         snprintf(name, sizeof(name), "New Playlist %u", k + 1);
      else
         strlcpy(name, "New Playlist", sizeof(name));
      if (companion_core_playlist_new(w->core, name, out, sizeof(out)))
         break;
   }
   if (k < 100)
   {
      size_t i, n = companion_core_playlist_count(w->core);
      for (i = 0; i < n; i++)
         if (string_is_equal(companion_core_playlist_path(w->core, i), out))
         {
            SetFocus(w->playlists);
            ListView_SetItemState(w->playlists, (int)i,
                  LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            CwSendMessage(w->playlists, cw_msg(LVM_EDITLABELA), (WPARAM)i, 0);
            break;
         }
   }
}

/* Delete Playlist, after a confirmation naming it. */
static void cw_playlist_delete(ui_companion_win32_wimp_t *w)
{
   LRESULT sel = SendMessageA(w->playlists, LVM_GETNEXTITEM,
         (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
   const char *p = (sel >= 0 && !w->browse_mode)
      ? companion_core_playlist_path(w->core, (size_t)sel) : NULL;
   char msg[NAME_MAX_LENGTH + 64];
   if (!p || string_is_equal(p, COMPANION_ALL_PLAYLISTS_TOKEN))
      return;
   snprintf(msg, sizeof(msg), "Delete \"%s\"?",
         companion_core_playlist_name(w->core, (size_t)sel));
   if (cw_message_box(w->hwnd, msg,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_DELETE_PLAYLIST),
            MB_YESNO | MB_ICONQUESTION) == IDYES
         && !companion_core_playlist_delete(w->core, p))
      cw_status_set(w, "Could not delete the playlist");
}

static LRESULT CALLBACK cw_wndproc(HWND hwnd, UINT msg,
      WPARAM wparam, LPARAM lparam)
{
   ui_companion_win32_wimp_t *w = g_win32_wimp;
   LRESULT themed;

   if (cw_theme_menu_message(hwnd, msg, wparam, lparam, &themed))
      return themed;

   switch (msg)
   {
      case WM_SETTINGCHANGE:
      case WM_SYSCOLORCHANGE:
         /* Windows' app theme ("ImmersiveColorSet") or colours */
         cw_theme_update(false);
         break;
      case CW_WM_LOG_LINE:
         cw_log_commit(w, (const char*)lparam);
         free((char*)lparam);
         return 0;
      case CW_WM_STATUS_TEXT:
         cw_status_set(w, (const char*)lparam);
         free((char*)lparam);
         return 0;
      case CW_WM_CYCLE:
         if (w)
            cw_cycle_step(w, false);
         return 0;
      case CW_WM_CYCLE_FOCUS:
         if (w && !IsWindowVisible((HWND)lparam))
            companion_core_cycle_focus_video((uintptr_t)w->hwnd,
                  (uintptr_t)lparam);
         return 0;
      case WM_ACTIVATE:
         cw_cycle_activate(w, wparam, lparam);
         break;
      case CW_WM_CORE_OPTIONS:
         if (w)
         {
            companion_core_option_take_changed(w->core);
            if (w->opts_hwnd && IsWindowVisible(w->opts_hwnd))
               cw_opts_refresh(w);
         }
         return 0;
      case WM_SIZE:
         cw_layout(w);
         if (w)
            cw_geometry_store(w);
         return 0;
      case WM_MOVE:
         if (w)
            cw_geometry_store(w);
         break;

      case WM_GETMINMAXINFO:
         {
            MINMAXINFO *mmi      = (MINMAXINFO*)lparam;
            mmi->ptMinTrackSize.x = w ? CW_S(w, COMPANION_WIN32_MIN_W) : COMPANION_WIN32_MIN_W;
            mmi->ptMinTrackSize.y = w ? CW_S(w, COMPANION_WIN32_MIN_H) : COMPANION_WIN32_MIN_H;
         }
         return 0;

      case WM_HSCROLL:
         /* Zoom slider: a released thumb (or keyboard step) re-sizes the
          * icon view's thumbnails; the drag itself is not chased. */
         if (w && (HWND)lparam == w->zoom
               && (LOWORD(wparam) == TB_ENDTRACK || LOWORD(wparam) == TB_LINEUP
                  || LOWORD(wparam) == TB_LINEDOWN || LOWORD(wparam) == TB_PAGEUP
                  || LOWORD(wparam) == TB_PAGEDOWN))
         {
            LRESULT z = SendMessageA(w->zoom, TBM_GETPOS, 0, 0);
            companion_core_pref_set_icon_view_zoom(w->core, (unsigned)z);
            if (w->icon_view)
               cw_entries_rebuild(w);
            else
               w->thumb_px = cw_thumb_edge(w);
            return 0;
         }
         break;

      case WM_CLOSE:
         /* Closing the companion never quits RetroArch. */
         win32_sizemove_abort(hwnd);
         ShowWindow(hwnd, SW_HIDE);
         return 0;
      case WM_DESTROY:
         win32_sizemove_abort(hwnd);
         break;

      /* Dragging or sizing this window, or browsing its menu bar, runs
       * a modal loop on the run loop's thread exactly as the main window
       * does; same handling, no run loop access. */
      case WM_ENTERIDLE:
         win32_message_idle(hwnd);
         break;
      case WM_ENTERSIZEMOVE:
      case WM_ENTERMENULOOP:
         win32_sizemove_enter(hwnd);
         break;
      case WM_EXITSIZEMOVE:
      case WM_EXITMENULOOP:
         win32_sizemove_exit(hwnd);
         break;

      /* The docks: strips, tabs and gaps are the window's own surface. */
      case WM_PAINT:
         if (w)
         {
            PAINTSTRUCT ps;
            HDC hdc = BeginPaint(hwnd, &ps);
            if (hdc)
               cw_paint_docks(w, hdc);
            EndPaint(hwnd, &ps);
            win32_message_paint(hwnd);
            return 0;
         }
         break;
      case WM_SETCURSOR:
         if (w && (HWND)wparam == hwnd && LOWORD(lparam) == HTCLIENT)
         {
            POINT pt;
            companion_dock_hit_t hit;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (w->drag_gap >= 0)
            {
               hit.kind = COMPANION_DOCK_HIT_GAP;
               hit.gap  = w->drag_gap;
            }
            else
               companion_dock_hit_test(&w->dock, &w->geom, &w->dm, pt.x, pt.y, &hit);
            if (hit.kind == COMPANION_DOCK_HIT_GAP)
            {
               /* IDC_SIZEWE for a vertical gap, IDC_SIZENS for a
                * horizontal one. */
               const companion_rect_t *gr = &w->geom.gaps[hit.gap].rect;
               SetCursor(LoadCursorA(NULL, MAKEINTRESOURCEA(
                     VIDEO_SCALE_H(gr->dims) > VIDEO_SCALE_W(gr->dims)
                     ? 32644 : 32645)));
               return TRUE;
            }
         }
         break;
      case WM_LBUTTONDOWN:
      case WM_LBUTTONDBLCLK:
      case WM_MOUSEMOVE:
      case WM_LBUTTONUP:
         if (w && cw_dock_mouse(w, msg, (int)(short)LOWORD(lparam),
                  (int)(short)HIWORD(lparam)))
            return 0;
         break;
      case WM_CAPTURECHANGED:
         if (w)
         {
            w->drag_gap = -1;
            if (w->drag_pane >= 0)
               cw_drag_end(w, 0, 0, false);
         }
         break;
      case WM_INITMENUPOPUP:
         /* View > Closed Docks: the hidden panes, rebuilt as it opens
          * (Qt's viewClosedDocksMenu). */
         if (w && w->closed_docks_menu && (HMENU)wparam == w->closed_docks_menu)
         {
            int i, n = 0;
            while (DeleteMenu(w->closed_docks_menu, 0, MF_BYPOSITION))
               ;
            for (i = 0; i < COMPANION_DOCK_COUNT; i++)
               if (cw_dock_hidden(w, i))
               {
                  cw_append_menu(w->closed_docks_menu, MF_STRING,
                        IDM_CW_DOCK_FIRST + i, cw_pane_title((enum companion_dock_id)i));
                  n++;
               }
            if (!n)
               cw_append_menu(w->closed_docks_menu, MF_STRING | MF_GRAYED, 0, "(none)");
            return 0;
         }
         break;

      case WM_COMMAND:
         if (!w)
            break;
         if (LOWORD(wparam) >= IDM_CW_DOCK_FIRST
               && LOWORD(wparam) <= IDM_CW_DOCK_LAST)
         {
            cw_dock_show_pane(w, (enum companion_dock_id)(LOWORD(wparam) - IDM_CW_DOCK_FIRST), true);
            return 0;
         }
         if (cw_scut_command(w, LOWORD(wparam)))
            return 0;
         if (LOWORD(wparam) >= IDM_CW_UNHIDE_FIRST
               && LOWORD(wparam) <= IDM_CW_UNHIDE_LAST)
         {
            /* the Hidden Playlists submenu: put that one back. A range,
             * so it cannot be a case label. */
            const char *hp = companion_core_hidden_path(w->core,
                  (size_t)(LOWORD(wparam) - IDM_CW_UNHIDE_FIRST));
            if (hp)
            {
               companion_core_playlist_set_hidden(w->core, hp, false);
               companion_core_refresh_playlists(w->core);
            }
            return 0;
         }
         switch (LOWORD(wparam))
         {
            case IDC_CW_BR_UP:
               if (w->browse_mode && companion_core_browse_up(w->core))
                  cw_status_set(w, "Loading...");
               return 0;
            case IDC_CW_BR_START:
               if (w->browse_mode)
               {
                  settings_t *st = config_get_ptr();
                  if (companion_core_browse_open(w->core,
                           !string_is_empty(st->paths.directory_menu_content)
                           ? st->paths.directory_menu_content : NULL))
                     cw_status_set(w, "Loading...");
               }
               return 0;
            case IDC_CW_BR_DOWNLOADS:
               if (w->browse_mode)
               {
                  settings_t *st = config_get_ptr();
                  if (!string_is_empty(st->paths.directory_core_assets)
                        && companion_core_browse_open(w->core, st->paths.directory_core_assets))
                     cw_status_set(w, "Loading...");
               }
               return 0;
            case IDC_CW_CLEAR:
               cw_set_text(w->search, ""); /* EN_CHANGE re-filters */
               return 0;
            case IDC_CW_RUN_BTN:
               cw_run_with_combo(w);
               return 0;
            case IDC_CW_STOP_BTN:
            case IDM_CW_UNLOAD_CORE:
               /* Qt's Stop / File > Unload Core */
               companion_core_unload_core(w->core);
               cw_core_combo_fill(w, cw_focused_entry(w));
               cw_info_fill(w);
               return 0;
            case IDM_CW_LOAD_CUSTOM_CORE:
               cw_load_custom_core(w, w->hwnd);
               return 0;
            case IDM_CW_CORE_OPTIONS:
               cw_opts_show(w);
               return 0;
            case IDM_CW_CONTROLS:
               cw_ctl_show(w);
               return 0;
            case IDM_CW_SHADER_PARAMS:
               cw_shp_show(w);
               return 0;
            case IDM_CW_CHEATS:
               cw_cht_show(w);
               return 0;
            case IDM_CW_OPTIONS:
               cw_set_show(w);
               return 0;
            case IDM_CW_SHORTCUTS:
               cw_sc_show(w);
               return 0;
            case IDC_CW_CORE_INFO_BTN:
               cw_info_toggle(w);
               return 0;
            case IDC_CW_CORE_COMBO:
               if (HIWORD(wparam) == CBN_SELCHANGE)
               {
                  /* "Load Core..." is an action, not a pick: it opens
                   * the Load Core window, as in Qt, and the combo goes
                   * back to its last pick when that window closes. */
                  LRESULT idx = SendMessageA(w->core_combo, CB_GETCURSEL, 0, 0);
                  LRESULT sel = (idx >= 0)
                     ? SendMessageA(w->core_combo, CB_GETITEMDATA, (WPARAM)idx, 0)
                     : COMPANION_LAUNCH_ASK;
                  if (sel == COMPANION_LAUNCH_LOAD_CORE)
                     cw_cores_show(w, NULL);
                  else
                  {
                     w->combo_last = (int)idx;
                     cw_info_fill(w);
                  }
               }
               return 0;
            case IDC_CW_THUMB_COMBO:
               if (HIWORD(wparam) == CBN_SELCHANGE)
               {
                  LRESULT t = SendMessageA(w->thumb_combo, CB_GETCURSEL, 0, 0);
                  companion_core_pref_set_thumbnail_type(w->core, (unsigned)t);
                  w->thumb_subdir = companion_core_pref_thumbnail_subdir(w->core);
                  cw_entries_rebuild(w); /* new image list, redecode */
               }
               return 0;
            case IDC_CW_VIEW_COMBO:
               if (HIWORD(wparam) == CBN_SELCHANGE)
                  cw_set_icon_view(w,
                        SendMessageA(w->view_combo, CB_GETCURSEL, 0, 0) == 1);
               return 0;
            case IDM_CW_HELP_DOCS:
               ShellExecuteA(hwnd, "open", COMPANION_WIN32_DOCS_URL,
                     NULL, NULL, SW_SHOWNORMAL);
               return 0;
            case IDM_CW_HELP_ABOUT:
               cw_message_box(hwnd, "RetroArch " PACKAGE_VERSION,
                     msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_ABOUT),
                     MB_OK | MB_ICONINFORMATION);
               return 0;
            case IDC_CW_SEARCH:
               if (HIWORD(wparam) == EN_CHANGE)
               {
                  char raw[128];
                  size_t k;
                  cw_get_text(w->search, raw, sizeof(raw));
                  for (k = 0; raw[k]; k++)
                     w->filter[k] = (char)tolower((unsigned char)raw[k]);
                  w->filter[k] = '\0';
                  /* Browse listing is not filtered; re-run the active one. */
                  if (w->browse_mode)
                     cw_browse_rebuild(w);
                  else
                     cw_entries_rebuild(w);
               }
               return 0;
            case IDM_CW_LOAD_CORE:
               /* The companion's own picker (installed cores by name /
                * version), like the Qt Load Core window. */
               cw_cores_show(w, NULL);
               return 0;
            case IDM_CW_LOAD_CONTENT:
               /* Reuse the platform driver's dialog flow exactly as the
                * main window menu does. */
               win32_menu_loop(main_window.hwnd, ID_M_LOAD_CONTENT);
               return 0;
            case IDM_CW_START_CORE:
               if (!companion_core_start_core(w->core))
                  cw_status_set(w, "Failed to start the core.");
               return 0;
            case IDM_CW_RUN:
               cw_run_selected(w);
               return 0;
            case IDM_CW_DELETE_ENTRY:
               cw_delete_selected(w);
               return 0;
            case IDM_CW_ASSOC_DETECT:
               cw_associate_core(w, IDM_CW_ASSOC_DETECT);
               return 0;
            case IDM_CW_HIDE_PLAYLIST:
               {
                  LRESULT sel = SendMessageA(w->playlists, LVM_GETNEXTITEM,
                        (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
                  const char *p = (sel >= 0 && !w->browse_mode)
                     ? companion_core_playlist_path(w->core, (size_t)sel) : NULL;
                  if (p && !string_is_equal(p, COMPANION_ALL_PLAYLISTS_TOKEN))
                  {
                     companion_core_playlist_set_hidden(w->core, p, true);
                     companion_core_refresh_playlists(w->core);
                  }
               }
               return 0;
            case IDM_CW_NEW_PLAYLIST:
               cw_playlist_new(w);
               return 0;
            case IDM_CW_DELETE_PLAYLIST:
               cw_playlist_delete(w);
               return 0;
            case IDM_CW_RENAME_PLAYLIST:
               {
                  /* in-place edit of the selected playlist's label;
                   * LVN_ENDLABELEDIT applies it through the core */
                  LRESULT sel = SendMessageA(w->playlists, LVM_GETNEXTITEM,
                        (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
                  if (sel >= 0 && !w->browse_mode)
                  {
                     SetFocus(w->playlists);
                     CwSendMessage(w->playlists, cw_msg(LVM_EDITLABELA), (WPARAM)sel, 0);
                  }
               }
               return 0;
            case IDM_CW_ADD_FILES:
               cw_add_files_dialog(w);
               return 0;
            case IDM_CW_REFRESH:
               companion_core_refresh_playlists(w->core);
               return 0;
            case IDM_CW_FIND:
               SetFocus(w->search);
               return 0;
            case IDM_CW_BROWSE_FILES:
               cw_browse_enter(w);
               return 0;
            case IDM_CW_SCAN_DIR:
               cw_scan_directory(w);
               return 0;
            case IDM_CW_TOGGLE_LOG:
               cw_log_toggle(w);
               return 0;
            case IDM_CW_TOGGLE_INFO:
               cw_info_toggle(w);
               return 0;
            case IDM_CW_TOGGLE_BOXART:
               cw_boxart_toggle(w);
               return 0;
            case IDM_CW_VIEW_LIST:
               cw_set_icon_view(w, false);
               return 0;
            case IDM_CW_VIEW_ICONS:
               cw_set_icon_view(w, true);
               return 0;
            case IDM_CW_CLOSE:
               ShowWindow(hwnd, SW_HIDE);
               return 0;
            case IDM_CW_QUIT:
               companion_core_event_command(w->core, CMD_EVENT_QUIT);
               return 0;
            default:
               if (     LOWORD(wparam) >= IDM_CW_ASSOC_BASE
                     && LOWORD(wparam) <= IDM_CW_ASSOC_MAX)
               {
                  cw_associate_core(w, LOWORD(wparam));
                  return 0;
               }
               break;
         }
         break;

      case WM_DROPFILES:
         if (w)
            cw_drop_files(w, (HDROP)wparam);
         return 0;

      case WM_CONTEXTMENU:
         if (w && cw_scut_context_menu(w, (HWND)wparam,
                  (int)(short)LOWORD(lparam), (int)(short)HIWORD(lparam)))
            return 0;
         if (w && ((HWND)wparam == w->entries || (HWND)wparam == w->playlists))
         {
            cw_context_menu(w, (HWND)wparam,
                  (int)(short)LOWORD(lparam), (int)(short)HIWORD(lparam));
            return 0;
         }
         break;

      case WM_NOTIFY:
         if (!w)
            break;
         {
            NMHDR *hdr = (NMHDR*)lparam;
            if (hdr->idFrom == IDC_CW_ENTRIES)
            {
               switch (hdr->code)
               {
                  case CW_LVN_GETDISPINFO:
                     {
                        /* Virtual list: text and image for one row, as
                         * the control draws it, its text formed in UTF-8
                         * and handed over in the control's own form. */
                        cw_lvitem_t *it = &((cw_nmlvdispinfo_t*)lparam)->item;
                        size_t row      = (size_t)it->iItem;
                        char text[512];
                        if (row >= w->row_count)
                           return 0;
                        if (it->mask & LVIF_TEXT)
                        {
                           const char *s = "";
                           if (w->browse_mode)
                           {
                              /* Qt's table: Name / Size / Type / Date,
                               * all formatted by the core from what it
                               * gathered with the listing - no I/O here. */
                              size_t bi = w->rows[row];
                              switch (it->iSubItem)
                              {
                                 case 1:
                                    companion_core_browse_size_str(w->core, bi, text, sizeof(text));
                                    s = text;
                                    break;
                                 case 2:
                                    companion_core_browse_type_str(w->core, bi, text, sizeof(text));
                                    s = text;
                                    break;
                                 case 3:
                                    companion_core_browse_date_str(w->core, bi, text, sizeof(text));
                                    s = text;
                                    break;
                                 default:
                                    s = companion_core_browse_name(w->core, bi);
                                    if (!s)
                                       s = "";
                                    break;
                              }
                           }
                           else
                           {
                              const struct playlist_entry *e =
                                 companion_core_entry(w->core, w->rows[row]);
                              if (e)
                                 s = (it->iSubItem == 1)
                                    ? (!string_is_empty(e->core_name) ? e->core_name : "")
                                    : (!string_is_empty(e->label) ? e->label
                                          : (e->path ? e->path : ""));
                           }
                           if (s)
                              cw_t_into(it->pszText, it->cchTextMax, s);
                        }
                        if (it->mask & LVIF_IMAGE)
                        {
                           if (w->browse_mode)
                           {
                              int ic = cw_browse_icon_get(w, row);
                              it->iImage = ic > 0 ? ic : 0;
                           }
                           else
                           {
                              /* Read only: what is on screen is requested
                               * from the per-frame tick, never from here
                               * (comctl32 asks for every item at layout). */
                              int t = w->thumb_idx ? w->thumb_idx[row] : 0;
                              it->iImage = t > 0 ? t : 0;
                           }
                        }
                        return 0;
                     }
                  case LVN_COLUMNCLICK:
                     if (w->browse_mode)
                     {
                        /* Same column again flips the direction; a new
                         * column starts ascending, as Qt's header does. */
                        int col = ((NMLISTVIEW*)lparam)->iSubItem;
                        bool asc = true;
                        if (col < 0) col = 0;
                        if (col > 3) col = 3;
                        if ((int)companion_core_browse_sort_column(w->core) == col)
                           asc = !companion_core_browse_sort_ascending(w->core);
                        companion_core_browse_sort(w->core,
                              (enum companion_browse_column)col, asc);
                        /* on_browse_changed -> cw_browse_rebuild */
                     }
                     return 0;
                  case NM_DBLCLK:
                  case NM_RETURN:
                     cw_run_selected(w);
                     return 0;
                  case LVN_ITEMCHANGED:
                     {
                        NMLISTVIEW *nm = (NMLISTVIEW*)lparam;
                        if ((nm->uChanged & LVIF_STATE)
                              && (nm->uNewState & LVIS_SELECTED))
                        {
                           if (w->browse_mode)
                              cw_boxart_browse(w, (long)nm->iItem); /* image preview */
                           else
                           {
                              long e = cw_focused_entry(w);
                              cw_boxart_update(w, e);
                              cw_core_combo_fill(w, e);
                              cw_info_fill(w);
                           }
                        }
                     }
                     break;
                  default:
                     break;
               }
            }
            else if (hdr->idFrom == IDC_CW_PLAYLISTS)
            {
               if (w->browse_mode)
               {
                  /* A folder: descend on double-click / Enter. */
                  if (hdr->code == NM_DBLCLK || hdr->code == NM_RETURN)
                  {
                     LRESULT sel = SendMessageA(w->playlists, LVM_GETNEXTITEM,
                           (WPARAM)-1, MAKELPARAM(LVNI_SELECTED, 0));
                     if (sel >= 0
                           && companion_core_browse_activate(w->core, (size_t)sel,
                              NULL, NULL, NULL, 0) == 0)
                        cw_status_set(w, "Loading...");
                     return 0;
                  }
               }
               else if (hdr->code == LVN_ITEMCHANGED)
               {
                  NMLISTVIEW *nm = (NMLISTVIEW*)lparam;
                  if ((nm->uChanged & LVIF_STATE)
                        && (nm->uNewState & LVIS_SELECTED))
                     cw_select_playlist(w);
               }
               else if (hdr->code == CW_LVN_ENDLABELEDIT)
               {
                  /* Qt's rename: the core moves the file; the list
                   * refreshes from the callback. FALSE keeps the old
                   * text when it is refused. */
                  cw_nmlvdispinfo_t *di = (cw_nmlvdispinfo_t*)lparam;
                  const char *path;
                  char *name;
                  BOOL renamed = FALSE;
                  if (!di->item.pszText || !*di->item.pszText)
                     return FALSE;
                  path = companion_core_playlist_path(w->core, (size_t)di->item.iItem);
                  name = cw_u8(di->item.pszText);
                  if (path && name && companion_core_playlist_rename(w->core,
                           path, name, NULL, 0))
                     renamed = TRUE;
                  free(name);
                  return renamed;
               }
               else if (hdr->code == CW_LVN_BEGINLABELEDIT)
                  return w->browse_mode ? TRUE : FALSE; /* TRUE cancels */
            }
            else if (hdr->idFrom == IDC_CW_TABS)
            {
               if (hdr->code == TCN_SELCHANGE)
               {
                  LRESULT tab = SendMessageA(w->tabs, TCM_GETCURSEL, 0, 0);
                  if (tab == 1)
                     cw_browse_enter(w);
                  else
                  {
                     cw_browse_leave(w);
                     cw_entries_rebuild(w);
                  }
                  companion_core_pref_set_last_tab(w->core, (int)tab);
                  return 0;
               }
            }
         }
         break;

      default:
         break;
   }

   return CwDefWindowProc(hwnd, msg, wparam, lparam);
}

/* --- Window construction ---------------------------------------------- */

static HMENU cw_build_menu(ui_companion_win32_wimp_t *w)
{
   HMENU bar  = CreateMenu();
   HMENU file = CreatePopupMenu();
   HMENU view = CreatePopupMenu();

   cw_append_menu(file, MF_STRING, IDM_CW_LOAD_CORE,    "Load &Core...");
   cw_append_menu(file, MF_STRING, IDM_CW_LOAD_CUSTOM_CORE,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_LOAD_CUSTOM_CORE));
   cw_append_menu(file, MF_STRING, IDM_CW_LOAD_CONTENT, "&Load Content...");
   cw_append_menu(file, MF_STRING, IDM_CW_START_CORE,   "&Start Core");
   cw_append_menu(file, MF_STRING, IDM_CW_UNLOAD_CORE,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_FILE_UNLOAD_CORE));
   cw_append_menu(file, MF_SEPARATOR, 0, NULL);
   cw_append_menu(file, MF_STRING, IDM_CW_BROWSE_FILES, "&Browse Files");
   cw_append_menu(file, MF_STRING, IDM_CW_SCAN_DIR,     "Scan &Directory...");
   cw_append_menu(file, MF_SEPARATOR, 0, NULL);
   cw_append_menu(file, MF_STRING, IDM_CW_CLOSE,        "&Close Window");
   cw_append_menu(file, MF_STRING, IDM_CW_QUIT,         "E&xit RetroArch");

   cw_append_menu(view, MF_STRING, IDM_CW_VIEW_LIST,    "&List");
   cw_append_menu(view, MF_STRING, IDM_CW_VIEW_ICONS,   "&Icons");
   cw_append_menu(view, MF_SEPARATOR, 0, NULL);
   cw_append_menu(view, MF_STRING, IDM_CW_RUN,          "&Run Selected\tEnter");
   cw_append_menu(view, MF_STRING, IDM_CW_REFRESH,      "Re&fresh Playlists\tF5");
   cw_append_menu(view, MF_SEPARATOR, 0, NULL);
   w->closed_docks_menu = CreatePopupMenu();
   cw_append_menu(view, MF_POPUP, (UINT_PTR_COMPAT)w->closed_docks_menu,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CLOSED_DOCKS));
   cw_append_menu(view, MF_SEPARATOR, 0, NULL);
   cw_append_menu(view, MF_STRING, IDM_CW_CORE_OPTIONS,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE_OPTIONS));
   cw_append_menu(view, MF_STRING, IDM_CW_CONTROLS,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_INPUT_REMAPPING_OPTIONS));
   cw_append_menu(view, MF_STRING, IDM_CW_SHADER_PARAMS,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_VIDEO_SHADER_PARAMETERS));
   if (companion_cheats_available())
      cw_append_menu(view, MF_STRING, IDM_CW_CHEATS,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_CORE_CHEAT_OPTIONS));
   cw_append_menu(view, MF_STRING, IDM_CW_OPTIONS,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_OPTIONS));
   cw_append_menu(view, MF_STRING, IDM_CW_SHORTCUTS,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW_CONTROLLER_SHORTCUTS));

   {
      /* Same top-level titles as the Qt menubar, from the same strings. */
      HMENU edit = CreatePopupMenu();
      HMENU help = CreatePopupMenu();
      char find[64];
      snprintf(find, sizeof(find), "%s\tCtrl+F",
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_EDIT_SEARCH));
      cw_append_menu(edit, MF_STRING, IDM_CW_FIND, find);
      cw_append_menu(help, MF_STRING, IDM_CW_HELP_DOCS,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_DOCUMENTATION));
      cw_append_menu(help, MF_STRING, IDM_CW_HELP_ABOUT,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP_ABOUT));
      cw_append_menu(bar, MF_POPUP, (UINT_PTR_COMPAT)file,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_FILE));
      cw_append_menu(bar, MF_POPUP, (UINT_PTR_COMPAT)edit,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_EDIT));
      cw_append_menu(bar, MF_POPUP, (UINT_PTR_COMPAT)view,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_VIEW));
      cw_append_menu(bar, MF_POPUP, (UINT_PTR_COMPAT)help,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_MENU_HELP));
   }
   return bar;
}

/* A plain child control: STATIC / BUTTON / COMBOBOX, in the GUI font. */
static HWND cw_make(ui_companion_win32_wimp_t *w, const char *cls,
      const char *text, DWORD style, int id)
{
   HWND h = cw_create(0, cls, text, WS_CHILD | WS_VISIBLE | style,
         0, 0, 0, 0, w->hwnd, (HMENU)(UINT_PTR_COMPAT)id,
         GetModuleHandleA(NULL), NULL);
   if (h && w->font)
      SendMessageA(h, WM_SETFONT, (WPARAM)w->font, TRUE);
   return h;
}

/* Apply the GUI font to every child; the default is the bold, bitmapped
 * System font, which is most of why the window looked nothing like Qt. */
static BOOL CALLBACK cw_setfont_cb(HWND h, LPARAM lp)
{
   SendMessageA(h, WM_SETFONT, (WPARAM)lp, TRUE);
   return TRUE;
}

/* --- Shortcuts pane ---------------------------------------------------
 *
 * Qt's Shortcuts dock from the shared table (companion_shortcut_get):
 * an icon button per utility window and per dock, a dock's button only
 * while that dock is closed; right-click removes a button or adds a
 * removed one back. Order and removals are the shared rows, so a
 * layout made in one companion holds in the other. */

static bool cw_scut_offered(size_t i)
{
   const companion_shortcut_t *sc = companion_shortcut_get(i);
   return sc && !(sc->kind == COMPANION_SHORTCUT_WINDOW
         && sc->target == COMPANION_WINDOW_CHEATS
         && !companion_cheats_available());
}

/* The asset tinted to the button text colour over the button face (the
 * monochrome XMB icons are white on transparent), with the 24 px inset
 * Qt trims off; opaque, so every comctl32 draws it the same. */
static HBITMAP cw_scut_bitmap(ui_companion_win32_wimp_t *w, size_t i)
{
   struct texture_image ti;
   char path[PATH_MAX_LENGTH];
   uint32_t ink = cw_sys_color_argb(COLOR_BTNTEXT) & 0x00ffffffu;
   HBITMAP bmp  = NULL;
   unsigned x, y;
   if (!companion_shortcut_icon_path(config_get_ptr(), i, path, sizeof(path)))
      return NULL;
   memset(&ti, 0, sizeof(ti));
   if (!image_texture_load(&ti, path))
      return NULL;
   if (ti.width > 48 && ti.height > 48)
   {
      /* Crop in place: rows only ever move towards the start. */
      unsigned cw = ti.width - 48, ch = ti.height - 48;
      for (y = 0; y < ch; y++)
         memmove(ti.pixels + (size_t)y * cw,
               ti.pixels + (size_t)(y + 24) * ti.width + 24,
               cw * sizeof(uint32_t));
      ti.width  = cw;
      ti.height = ch;
   }
   for (y = 0; y < ti.height; y++)
      for (x = 0; x < ti.width; x++)
      {
         uint32_t *px = &ti.pixels[(size_t)y * ti.width + x];
         *px = (*px & 0xff000000u) | ink;
      }
   bmp = cw_boxart_scale(&ti, CW_S(w, 32), CW_S(w, 32),
         cw_sys_color_argb(COLOR_BTNFACE));
   image_texture_free(&ti);
   return bmp;
}

static void cw_scut_create(ui_companion_win32_wimp_t *w, size_t i)
{
   const companion_shortcut_t *sc = companion_shortcut_get(i);
   const char *tip;
   HWND parent = w->floats[COMPANION_DOCK_SHORTCUTS]
      && w->dock.area[COMPANION_DOCK_SHORTCUTS] == COMPANION_DOCK_FLOAT
      ? w->floats[COMPANION_DOCK_SHORTCUTS] : w->hwnd;
   if (!sc || w->scut_btn[i] || !cw_scut_offered(i))
      return;
   tip = msg_hash_to_str((enum msg_hash_enums)sc->label);
   w->scut_bmp[i] = cw_scut_bitmap(w, i);
   /* Without its icon the button shows the name instead. */
   w->scut_btn[i] = cw_create(0, "BUTTON", tip,
         WS_CHILD | BS_PUSHBUTTON | (w->scut_bmp[i] ? BS_BITMAP : 0),
         0, 0, 0, 0, parent, (HMENU)(UINT_PTR_COMPAT)(IDC_CW_SCUT_FIRST + i),
         GetModuleHandleA(NULL), NULL);
   if (!w->scut_btn[i])
      return;
   if (w->font)
      SendMessageA(w->scut_btn[i], WM_SETFONT, (WPARAM)w->font, TRUE);
   if (w->scut_bmp[i])
      SendMessageA(w->scut_btn[i], BM_SETIMAGE, IMAGE_BITMAP, (LPARAM)w->scut_bmp[i]);
   if (w->scut_tips)
   {
      TOOLINFOA ti;
      memset(&ti, 0, sizeof(ti));
      /* The v1 size: every comctl32 back to Windows 95 takes it. */
#ifdef TTTOOLINFOA_V1_SIZE
      ti.cbSize = TTTOOLINFOA_V1_SIZE;
#else
      ti.cbSize = sizeof(ti);
#endif
      ti.uFlags   = TTF_IDISHWND | TTF_SUBCLASS;
      ti.hwnd     = w->hwnd;
      ti.uId      = (UINT_PTR_COMPAT)w->scut_btn[i];
      ti.lpszText = (LPSTR)tip;
      SendMessageA(w->scut_tips, TTM_ADDTOOLA, 0, (LPARAM)&ti);
   }
}

static void cw_scut_destroy(ui_companion_win32_wimp_t *w, size_t i)
{
   if (w->scut_btn[i])
      DestroyWindow(w->scut_btn[i]);
   if (w->scut_bmp[i])
      DeleteObject(w->scut_bmp[i]);
   w->scut_btn[i] = NULL;
   w->scut_bmp[i] = NULL;
}

/* The strip's order back into the shared row, leaving the tokens of
 * other companions (Qt's pinned pages) where they are. */
static void cw_scut_store_order(ui_companion_win32_wimp_t *w)
{
   settings_t *settings = config_get_ptr();
   const char *keys[COMPANION_SHORTCUT_COUNT];
   size_t k, n = 0;
   for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
      if (w->scut_btn[w->scut_order[k]])
         keys[n++] = companion_shortcut_get(w->scut_order[k])->key;
   companion_list_merge_order(settings->arrays.desktop_menu_shortcuts_order,
         sizeof(settings->arrays.desktop_menu_shortcuts_order), keys, n);
}

static void cw_scut_create_all(ui_companion_win32_wimp_t *w)
{
   settings_t *settings = config_get_ptr();
   size_t k;
   w->scut_tips = cw_create(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL,
         WS_POPUP | TTS_ALWAYSTIP, CW_USEDEFAULT, CW_USEDEFAULT,
         CW_USEDEFAULT, CW_USEDEFAULT, w->hwnd, NULL,
         GetModuleHandleA(NULL), NULL);
   companion_shortcuts_order(settings, w->scut_order);
   for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
      if (!companion_shortcut_removed(settings, w->scut_order[k]))
         cw_scut_create(w, w->scut_order[k]);
}

/* Right-click on a Shortcuts button: Remove, and Add to Shortcuts for
 * what was removed. True when @hwnd was one of ours. */
static bool cw_scut_context_menu(ui_companion_win32_wimp_t *w, HWND hwnd,
      int x, int y)
{
   settings_t *settings = config_get_ptr();
   HMENU menu, add = NULL;
   size_t i;
   int hit = -1;
   for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
      if (w->scut_btn[i] && w->scut_btn[i] == hwnd)
         hit = (int)i;
   if (hit < 0 || !(menu = CreatePopupMenu()))
      return false;
   w->scut_menu = hit;
   cw_append_menu(menu, MF_STRING, IDM_CW_SCUT_REMOVE,
         msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS_REMOVE));
   for (i = 0; i < COMPANION_SHORTCUT_COUNT; i++)
   {
      if (!cw_scut_offered(i) || !companion_shortcut_removed(settings, i))
         continue;
      if (!add && !(add = CreatePopupMenu()))
         break;
      cw_append_menu(add, MF_STRING, IDM_CW_SCUT_ADD_FIRST + (int)i,
            msg_hash_to_str((enum msg_hash_enums)companion_shortcut_get(i)->label));
   }
   if (add)
      cw_append_menu(menu, MF_POPUP, (UINT_PTR_COMPAT)add,
            msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_SHORTCUTS_ADD));
   if (x == -1 && y == -1)
   {
      /* From the keyboard: under the button. */
      RECT rc;
      GetWindowRect(hwnd, &rc);
      x = rc.left;
      y = rc.bottom;
   }
   TrackPopupMenu(menu, TPM_RIGHTBUTTON, x, y, 0, w->hwnd, NULL);
   DestroyMenu(menu);
   return true;
}

/* A Shortcuts button or its menu; true when @id was one of ours. */
static bool cw_scut_command(ui_companion_win32_wimp_t *w, int id)
{
   settings_t *settings = config_get_ptr();
   if (id >= IDC_CW_SCUT_FIRST && id < IDC_CW_SCUT_FIRST + COMPANION_SHORTCUT_COUNT)
   {
      const companion_shortcut_t *sc = companion_shortcut_get((size_t)(id - IDC_CW_SCUT_FIRST));
      if (sc->kind == COMPANION_SHORTCUT_DOCK)
         cw_dock_show_pane(w, (enum companion_dock_id)sc->target, true);
      else if (sc->target == COMPANION_WINDOW_CORE_OPTIONS)
         cw_opts_show(w);
      else if (sc->target == COMPANION_WINDOW_CONTROLS)
         cw_ctl_show(w);
      else if (sc->target == COMPANION_WINDOW_SHADER_PARAMS)
         cw_shp_show(w);
      else if (sc->target == COMPANION_WINDOW_CHEATS)
         cw_cht_show(w);
      return true;
   }
   if (id == IDM_CW_SCUT_REMOVE)
   {
      if (w->scut_menu >= 0 && w->scut_menu < COMPANION_SHORTCUT_COUNT)
      {
         companion_list_add(settings->arrays.desktop_menu_shortcuts_removed,
               sizeof(settings->arrays.desktop_menu_shortcuts_removed),
               companion_shortcut_get((size_t)w->scut_menu)->key);
         cw_scut_destroy(w, (size_t)w->scut_menu);
         cw_scut_store_order(w);
         cw_layout(w);
      }
      return true;
   }
   if (id >= IDM_CW_SCUT_ADD_FIRST && id < IDM_CW_SCUT_ADD_FIRST + COMPANION_SHORTCUT_COUNT)
   {
      size_t i = (size_t)(id - IDM_CW_SCUT_ADD_FIRST);
      companion_list_remove(settings->arrays.desktop_menu_shortcuts_removed,
            companion_shortcut_get(i)->key);
      cw_scut_create(w, i);
      cw_scut_store_order(w);
      cw_layout(w);
      return true;
   }
   return false;
}

static bool cw_create_window(ui_companion_win32_wimp_t *w)
{
   WNDCLASSA wc;
   LVCOLUMNA col;
   HINSTANCE inst = GetModuleHandleA(NULL);

   InitCommonControls();
   w->theme_seen = config_get_ptr()->uints.desktop_menu_theme;
   cw_theme_update(true);

   /* DPI and the system message font at that DPI, before any control is
    * created. lfMessageFont scales with the display; DEFAULT_GUI_FONT
    * is a fixed 8pt bitmap that does not. */
   {
      HDC hdc = GetDC(NULL);
      NONCLIENTMETRICSA ncm;
      TEXTMETRICA tm;
      w->dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
      if (w->dpi <= 0)
         w->dpi = 96;
      memset(&ncm, 0, sizeof(ncm));
      ncm.cbSize = sizeof(ncm);
      if (SystemParametersInfoA(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0))
         w->font = CreateFontIndirectA(&ncm.lfMessageFont);
      if (!w->font)
         w->font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
      w->text_h = CW_S(w, 16);
      if (hdc)
      {
         HFONT old = (HFONT)SelectObject(hdc, w->font);
         if (GetTextMetricsA(hdc, &tm))
            w->text_h = tm.tmHeight;
         SelectObject(hdc, old);
         ReleaseDC(NULL, hdc);
      }
   }
   w->drag_gap  = -1;
   w->drag_pane = -1;


   wc.style         = CS_HREDRAW | CS_VREDRAW;
   wc.lpfnWndProc   = cw_wndproc;
   wc.hInstance     = inst;
   wc.hCursor       = LoadCursorA(NULL, MAKEINTRESOURCEA(32512)); /* IDC_ARROW */
   wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
   wc.lpszClassName = COMPANION_WIN32_CLASS;
   wc.hIcon         = LoadIconA(inst, MAKEINTRESOURCEA(IDI_ICON));
   wc.cbClsExtra    = 0;
   wc.cbWndExtra    = 0;
   wc.lpszMenuName  = NULL;

   if (!cw_register_class(&wc))
      return false;
   w->class_registered = true;

   {
      /* Work area (screen minus taskbar); fall back to the full screen
       * if the call fails, as it can on 9x. */
      RECT wa;
      int sw, sh, ww, wh, wx, wy;
      if (!SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0))
      {
         wa.left = wa.top = 0;
         wa.right  = GetSystemMetrics(SM_CXSCREEN);
         wa.bottom = GetSystemMetrics(SM_CYSCREEN);
      }
      {
         /* Qt's 1280x720 is logical; at this DPI it is this many pixels. */
         int iw = CW_S(w, COMPANION_WIN32_INIT_W);
         int ih = CW_S(w, COMPANION_WIN32_INIT_H);
         int mw = CW_S(w, COMPANION_WIN32_MIN_W);
         int mh = CW_S(w, COMPANION_WIN32_MIN_H);
         sw = wa.right  - wa.left;
         sh = wa.bottom - wa.top;
         ww = (iw < sw) ? iw : sw;
         wh = (ih < sh) ? ih : sh;
         if (ww < mw && mw < sw)
            ww = mw;
         if (wh < mh && mh < sh)
            wh = mh;
      }
      wx = wa.left + (sw - ww) / 2;
      wy = wa.top  + (sh - wh) / 2;
      {
         /* "Remember Window Geometry": the rectangle the Qt companion
          * or this one last had, in logical pixels, kept inside the
          * work area so a window saved on a monitor that is gone is
          * still reachable. */
         settings_t *settings = config_get_ptr();
         if (     settings->bools.desktop_menu_save_geometry
               && VIDEO_SCALE_W(settings->uints.desktop_menu_window_dims) > 0
               && VIDEO_SCALE_H(settings->uints.desktop_menu_window_dims) > 0)
         {
            ww = CW_S(w,
                  (int)VIDEO_SCALE_W(settings->uints.desktop_menu_window_dims));
            wh = CW_S(w,
                  (int)VIDEO_SCALE_H(settings->uints.desktop_menu_window_dims));
            wx = CW_S(w, VIDEO_POS_X(settings->uints.desktop_menu_window_pos));
            wy = CW_S(w, VIDEO_POS_Y(settings->uints.desktop_menu_window_pos));
            if (ww > sw) ww = sw;
            if (wh > sh) wh = sh;
            if (wx + ww > wa.right)  wx = wa.right  - ww;
            if (wy + wh > wa.bottom) wy = wa.bottom - wh;
            if (wx < wa.left) wx = wa.left;
            if (wy < wa.top)  wy = wa.top;
         }
      }

      w->hwnd = cw_create(0, COMPANION_WIN32_CLASS,
            COMPANION_WIN32_TITLE, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            wx, wy, ww, wh, NULL, cw_build_menu(w), inst, NULL);
   }
   if (!w->hwnd)
      return false;

   /* Playlist list: a list view with a folder icon per row, like Qt's. */
   w->playlists = cw_create(WS_EX_CLIENTEDGE, "SysListView32", "",
         WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOCOLUMNHEADER
         | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_EDITLABELS,
         0, 0, 0, 0, w->hwnd, (HMENU)IDC_CW_PLAYLISTS, inst, NULL);
   if (w->playlists)
   {
      SHFILEINFOA sfi;
      LVCOLUMNA c;
      /* Every image here is an opaque composited bitmap, so no mask:
       * a masked list is what drew transparent pixels as black. */
      w->pl_icons = ImageList_Create(CW_S(w, COMPANION_WIN32_PL_ICON),
            CW_S(w, COMPANION_WIN32_PL_ICON), ILC_COLOR32, 1, 1);
      /* Index 0: the folder. The XMB folder.png asset (what Qt shows),
       * composited on the window colour so it is opaque; failing that,
       * the shell's folder icon drawn onto a window-coloured bitmap for
       * the same reason - an icon added raw draws its alpha as black in
       * a masked list. */
      if (w->pl_icons)
      {
         const int T = CW_S(w, COMPANION_WIN32_PL_ICON);
         char icon[PATH_MAX_LENGTH];
         HBITMAP bmp = NULL;
         if (companion_core_folder_icon_path(w->core, icon, sizeof(icon)))
         {
            struct texture_image ti;
            memset(&ti, 0, sizeof(ti));
            if (image_texture_load(&ti, icon))
            {
               bmp = cw_boxart_scale(&ti, T, T, cw_sys_color_argb(COLOR_WINDOW));
               image_texture_free(&ti);
            }
         }
         if (!bmp)
         {
            if (SHGetFileInfoA("folder", FILE_ATTRIBUTE_DIRECTORY, &sfi,
                     sizeof(sfi),
                     SHGFI_ICON | SHGFI_LARGEICON | SHGFI_USEFILEATTRIBUTES)
                  && sfi.hIcon)
            {
               uint32_t *bits = (uint32_t*)malloc((size_t)T * T * 4);
               if (bits)
               {
                  int k;
                  uint32_t bg = cw_sys_color_argb(COLOR_WINDOW);
                  for (k = 0; k < T * T; k++)
                     bits[k] = bg;
                  bmp = cw_dib_from_argb(bits, VIDEO_SCALE_PACK(T, T));
                  free(bits);
                  if (bmp)
                  {
                     HDC hdc = CreateCompatibleDC(NULL);
                     if (hdc)
                     {
                        HGDIOBJ old = SelectObject(hdc, bmp);
                        DrawIconEx(hdc, 0, 0, sfi.hIcon, T, T, 0, NULL, DI_NORMAL);
                        SelectObject(hdc, old);
                        DeleteDC(hdc);
                     }
                  }
               }
               DestroyIcon(sfi.hIcon);
            }
         }
         if (bmp)
         {
            ImageList_Add(w->pl_icons, bmp, NULL);
            DeleteObject(bmp);
         }
      }
      if (w->pl_icons)
         SendMessageA(w->playlists, LVM_SETIMAGELIST, LVSIL_SMALL,
               (LPARAM)w->pl_icons);
      memset(&c, 0, sizeof(c));
      c.mask = LVCF_WIDTH;
      c.cx   = 180;
      cw_lv_column(w->playlists, LVM_INSERTCOLUMNA, 0, &c);
      SendMessageA(w->playlists, LVM_SETEXTENDEDLISTVIEWSTYLE,
            LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
   }

   /* The controls that make up Qt's docks; the docks' own chrome (title
    * strips, tab bars) is painted by the window. */
   w->clear_btn     = cw_make(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_MENU_SEARCH_CLEAR), BS_PUSHBUTTON, IDC_CW_CLEAR);
   /* Qt's File Browser toolbar: Up / Start Directory / Downloads. Shown
    * under the tabs while the browser is up. */
   w->br_up        = cw_make(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER_UP), BS_PUSHBUTTON, IDC_CW_BR_UP);
   w->br_start     = cw_make(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_FAVORITES), BS_PUSHBUTTON, IDC_CW_BR_START);
   w->br_downloads = cw_make(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_DOWNLOADED_FILE_DETECT_CORE_LIST), BS_PUSHBUTTON,
            IDC_CW_BR_DOWNLOADS);
   ShowWindow(w->br_up, SW_HIDE);
   ShowWindow(w->br_start, SW_HIDE);
   ShowWindow(w->br_downloads, SW_HIDE);
   w->tabs          = cw_make(w, "SysTabControl32", "", WS_CLIPSIBLINGS, IDC_CW_TABS);
   if (w->tabs)
   {
      TCITEMA ti;
      memset(&ti, 0, sizeof(ti));
      ti.mask    = TCIF_TEXT;
      ti.pszText = (LPSTR)msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_PLAYLISTS);
      cw_tab_item(w->tabs, TCM_INSERTITEMA, 0, &ti);
      ti.pszText = (LPSTR)msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_TAB_FILE_BROWSER);
      cw_tab_item(w->tabs, TCM_INSERTITEMA, 1, &ti);
   }
   w->core_combo    = cw_make(w, "COMBOBOX", "",
         CBS_DROPDOWNLIST | WS_VSCROLL, IDC_CW_CORE_COMBO);
   w->core_info_btn = cw_make(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_INFO), BS_PUSHBUTTON, IDC_CW_CORE_INFO_BTN);
   w->run_btn       = cw_make(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_RUN), BS_PUSHBUTTON, IDC_CW_RUN_BTN);
   /* Qt's Stop beside Run: unloads the running core. */
   w->stop_btn      = cw_make(w, "BUTTON", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_STOP), BS_PUSHBUTTON, IDC_CW_STOP_BTN);
   w->items_label   = cw_make(w, "STATIC", "", SS_LEFT, IDC_CW_ITEMS_LABEL);
   w->view_label    = cw_make(w, "STATIC", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_VIEW), SS_RIGHT, IDC_CW_VIEW_LABEL);
   w->view_combo    = cw_make(w, "COMBOBOX", "", CBS_DROPDOWNLIST, IDC_CW_VIEW_COMBO);
   if (w->view_combo)
   {
      cw_send_text(w->view_combo, CB_ADDSTRING, 0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_LIST));
      cw_send_text(w->view_combo, CB_ADDSTRING, 0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_VIEW_TYPE_ICONS));
      SendMessageA(w->view_combo, CB_SETCURSEL, 0, 0);
   }
   /* Qt's footer also has a Zoom slider and a Thumbnail type combo. */
   w->zoom_label  = cw_make(w, "STATIC", msg_hash_to_str(
            MENU_ENUM_LABEL_VALUE_QT_ZOOM), SS_RIGHT, IDC_CW_ZOOM_LABEL);
   w->zoom        = cw_make(w, "msctls_trackbar32", "",
         TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, IDC_CW_ZOOM);
   if (w->zoom)
   {
      SendMessageA(w->zoom, TBM_SETRANGE, TRUE, MAKELPARAM(0, 100));
      SendMessageA(w->zoom, TBM_SETPOS, TRUE,
            (LPARAM)companion_core_pref_icon_view_zoom(w->core));
   }
   w->thumb_combo = cw_make(w, "COMBOBOX", "", CBS_DROPDOWNLIST, IDC_CW_THUMB_COMBO);
   if (w->thumb_combo)
   {
      cw_send_text(w->thumb_combo, CB_ADDSTRING, 0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_BOXART));
      cw_send_text(w->thumb_combo, CB_ADDSTRING, 0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_SCREENSHOT));
      cw_send_text(w->thumb_combo, CB_ADDSTRING, 0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_TITLE_SCREEN));
      cw_send_text(w->thumb_combo, CB_ADDSTRING, 0, msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_THUMBNAIL_LOGO));
      SendMessageA(w->thumb_combo, CB_SETCURSEL,
            (WPARAM)companion_core_pref_thumbnail_type(w->core), 0);
   }
   w->entries = cw_create(WS_EX_CLIENTEDGE, "SysListView32", "",
         WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS
         | LVS_OWNERDATA,
         0, 0, 0, 0, w->hwnd, (HMENU)IDC_CW_ENTRIES, inst, NULL);

   w->status = cw_create(0, "msctls_statusbar32", "",
         WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
         0, 0, 0, 0, w->hwnd, (HMENU)IDC_CW_STATUS, inst, NULL);

   /* Hidden until View > Log; ES_READONLY keeps the user out, the
    * companion appends through EM_REPLACESEL regardless. */
   w->log = cw_create(WS_EX_CLIENTEDGE, "EDIT", "",
         WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_READONLY
         | ES_AUTOVSCROLL | ES_LEFT,
         0, 0, 0, 0, w->hwnd, (HMENU)IDC_CW_LOG, inst, NULL);

   w->search = cw_create(WS_EX_CLIENTEDGE, "EDIT", "",
         WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
         0, 0, 0, 0, w->hwnd, (HMENU)IDC_CW_SEARCH, inst, NULL);
   if (w->search)
   {
      /* Enter in the search box runs the focused entry (Qt's
       * onSearchEnterPressed); the edit is subclassed for the key. */
      SetWindowLongPtrA(w->search, GWLP_USERDATA, (LONG_PTR)w);
      w->search_proc = (WNDPROC)CwSetWindowLongPtr(w->search, GWLP_WNDPROC,
            (LONG_PTR)cw_search_proc);
   }

   /* The four thumbnail panes (Boxart, Title Screen, Screenshot, Logo:
    * one STATIC each, ids IDC_CW_BOXART + index). */
   {
      int t;
      for (t = 0; t < 4; t++)
      {
         w->thumb_pane[t].ctl = cw_create(WS_EX_CLIENTEDGE, "STATIC", "",
               WS_CHILD | WS_VISIBLE | SS_BITMAP | SS_CENTERIMAGE,
               0, 0, 0, 0, w->hwnd, (HMENU)(UINT_PTR_COMPAT)(IDC_CW_BOXART + t), inst, NULL);
         w->thumb_pane[t].entry = -1;
      }
   }
   DragAcceptFiles(w->hwnd, TRUE);

   w->info = cw_create(WS_EX_CLIENTEDGE, "SysListView32", "",
         WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL,
         0, 0, 0, 0, w->hwnd, (HMENU)IDC_CW_INFO, inst, NULL);

   if (!w->playlists || !w->entries || !w->status || !w->log || !w->info
         || !w->search || !w->thumb_pane[0].ctl || !w->thumb_pane[3].ctl)
      return false;

   SendMessageA(w->info, LVM_SETEXTENDEDLISTVIEWSTYLE,
         LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);
   {
      LVCOLUMNA icol;
      memset(&icol, 0, sizeof(icol));
      icol.mask     = LVCF_WIDTH | LVCF_SUBITEM;
      icol.cx       = 800;
      icol.iSubItem = 0;
      cw_lv_column(w->info, LVM_INSERTCOLUMNA, 0, &icol);
   }

   /* Full-row select is an IE3+ extended style; harmless where absent. */
   SendMessageA(w->entries, LVM_SETEXTENDEDLISTVIEWSTYLE,
         LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);

   memset(&col, 0, sizeof(col));
   col.mask     = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
   col.pszText  = (LPSTR)msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_NAME);
   col.cx       = 380;
   col.iSubItem = 0;
   cw_lv_column(w->entries, LVM_INSERTCOLUMNA, 0, &col);
   col.pszText  = (LPSTR)msg_hash_to_str(MENU_ENUM_LABEL_VALUE_QT_CORE);
   col.cx       = 180;
   col.iSubItem = 1;
   cw_lv_column(w->entries, LVM_INSERTCOLUMNA, 1, &col);

   /* Every control in the GUI font (the ones created before the font was
    * chosen included). */
   if (w->font)
      EnumChildWindows(w->hwnd, cw_setfont_cb, (LPARAM)w->font);

   cw_layout(w);
   cw_status_default(w);
   cw_info_fill(w);
   cw_core_combo_fill(w, -1);
   w->thumbs_engine = companion_thumbs_new(0, 0);
   {
      /* The shell's small image list, shared system-wide: what Explorer
       * draws, so drives / folders / file types look right and its
       * transparency is the shell's own. Never destroyed by us. */
      SHFILEINFOA sfi;
      w->sys_small = (HIMAGELIST)SHGetFileInfoA("C:\\", 0, &sfi, sizeof(sfi),
            SHGFI_SYSICONINDEX | SHGFI_SMALLICON);
   }
   w->vis_first = w->vis_last = (size_t)-1;
   return true;
}

/* --- Driver entry points ---------------------------------------------- */

static void *ui_companion_win32_wimp_init(void)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)
      calloc(1, sizeof(*w));
   if (!w)
      return NULL;

   g_win32_wimp    = w;
   w->ctx_playlist = (size_t)-1;
   w->core         = companion_core_new(&cw_callbacks, w);

   if (!w->core || !cw_create_window(w))
   {
      if (w->hwnd)
         DestroyWindow(w->hwnd);
      if (w->class_registered)
         cw_unregister_class(COMPANION_WIN32_CLASS, GetModuleHandleA(NULL));
      companion_core_free(w->core);
      free(w);
      g_win32_wimp = NULL;
      return NULL;
   }

   /* Apply the shared companion settings (retroarch.cfg) the Qt
    * companion also honours. */
   if (companion_core_pref_icon_view(w->core))
      cw_set_icon_view(w, true);
   if (w->view_combo)
      SendMessageA(w->view_combo, CB_SETCURSEL, w->icon_view ? 1 : 0, 0);
   w->thumb_subdir = companion_core_pref_thumbnail_subdir(w->core);
   if (companion_core_pref_last_tab(w->core) == 1)
      cw_browse_enter(w);
   cw_scut_create_all(w);
   /* The dock layout the rows describe (or Qt's default), laid out. */
   cw_dock_load(w);
   cw_layout(w);

   /* Thread-local: key messages of this thread's windows only */
   w->cycle_hook = SetWindowsHookExA(WH_KEYBOARD, cw_cycle_keyboard_hook,
         NULL, GetCurrentThreadId());

   companion_core_refresh_playlists(w->core);
   return w;
}

static void ui_companion_win32_wimp_deinit(void *data)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   if (!w)
      return;
   if (w->cycle_hook)
   {
      UnhookWindowsHookEx(w->cycle_hook);
      w->cycle_hook = NULL;
   }
   /* Stop decoding before anything it could touch goes away. */
   if (w->thumbs_engine)
   {
      companion_thumbs_free(w->thumbs_engine);
      w->thumbs_engine = NULL;
   }

   /* Windows first, data after. A virtual list view can ask for rows
    * (LVN_GETDISPINFO) while it is being torn down; empty it so it asks
    * for nothing, then destroy it before anything it reads is freed. */
   if (w->entries)
   {
      w->row_count = 0;
      SendMessageA(w->entries, LVM_SETITEMCOUNT, 0, 0);
      SendMessageA(w->entries, LVM_SETIMAGELIST, LVSIL_NORMAL, (LPARAM)NULL);
   }
   if (w->cores_hwnd)
      DestroyWindow(w->cores_hwnd);
   if (w->opts_hwnd)
      DestroyWindow(w->opts_hwnd);
   if (w->ctl_hwnd)
      DestroyWindow(w->ctl_hwnd);
   if (w->ctl_bold)
      DeleteObject(w->ctl_bold);
   if (w->shp_hwnd)
      DestroyWindow(w->shp_hwnd);
   if (w->shp_bold)
      DeleteObject(w->shp_bold);
   if (w->cht_editor)
      DestroyWindow(w->cht_editor);
   if (w->cht_hwnd)
      DestroyWindow(w->cht_hwnd);
   free(w->cht_shown);
   free(w->cht_match);
   if (w->set_hwnd)
      DestroyWindow(w->set_hwnd);
   if (w->sc_hwnd)
      DestroyWindow(w->sc_hwnd);
   if (w->cores_class_registered)
      cw_unregister_class(COMPANION_WIN32_CORES_CLASS, GetModuleHandleA(NULL));
   cw_log_drain(w->hwnd);
   if (w->hwnd)
      DestroyWindow(w->hwnd);
   if (w->class_registered)
      cw_unregister_class(COMPANION_WIN32_CLASS, GetModuleHandleA(NULL));
   w->hwnd = w->entries = w->cores_hwnd = w->cores_status = NULL;

   {
      int t;
      for (t = 0; t < 4; t++)
         if (w->thumb_pane[t].bmp)
            DeleteObject(w->thumb_pane[t].bmp);
      for (t = 0; t < COMPANION_DOCK_COUNT; t++)
         if (w->floats[t])
            DestroyWindow(w->floats[t]);
      if (w->float_class_registered)
         cw_unregister_class(COMPANION_WIN32_FLOAT_CLASS, GetModuleHandleA(NULL));
   }
   if (w->pl_icons)
      ImageList_Destroy(w->pl_icons);
   {
      size_t k;
      for (k = 0; k < COMPANION_SHORTCUT_COUNT; k++)
         if (w->scut_bmp[k])
            DeleteObject(w->scut_bmp[k]);
   }
   if (w->font && w->font != (HFONT)GetStockObject(DEFAULT_GUI_FONT))
      DeleteObject(w->font);
   if (w->thumbs)
      ImageList_Destroy(w->thumbs);
   if (w->hdr_arrows)
      ImageList_Destroy(w->hdr_arrows);
   free(w->rows);
   free(w->thumb_idx);
   free(w->slot_row);
   free(w->browse_icon);
   companion_core_free(w->core);
   if (g_win32_wimp == w)
      g_win32_wimp = NULL;
   free(w);
}

static void ui_companion_win32_wimp_toggle(void *data, bool force)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   settings_t *settings         = config_get_ptr();

   if (!w || !w->hwnd)
      return;
   if (!(settings->bools.ui_companion_toggle || force))
      return;

   if (cw_cycle_step(w, true))
      return;
   companion_core_prepare_show_window(w->core);
   ShowWindow(w->hwnd, SW_SHOW);
   SetForegroundWindow(w->hwnd);
}

static void ui_companion_win32_wimp_iterate(void *data)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   float opacity;
   if (!w)
      return;
   companion_core_iterate(w->core, COMPANION_WIN32_ITER_US);
   /* The theme set elsewhere, as in the menu */
   if (w->theme_seen != config_get_ptr()->uints.desktop_menu_theme)
   {
      w->theme_seen = config_get_ptr()->uints.desktop_menu_theme;
      cw_theme_update(false);
   }
   opacity = companion_core_quick_menu_opacity();
   if (w->quick_menu_opacity != opacity)
   {
      w->quick_menu_opacity = opacity;
      cw_quick_menu_opacity(w->opts_hwnd, opacity);
      cw_quick_menu_opacity(w->ctl_hwnd, opacity);
      cw_quick_menu_opacity(w->shp_hwnd, opacity);
      cw_quick_menu_opacity(w->cht_hwnd, opacity);
      cw_quick_menu_opacity(w->cht_editor, opacity);
   }
   if (w->ctl_hwnd && w->ctl.detecting
         && companion_controls_detect_iterate(&w->ctl))
      cw_ctl_refresh(w);

   /* Thumbnails: request what is on screen, install what finished. */
   if (IsWindowVisible(w->hwnd))
      cw_thumb_tick(w);

   /* A short strcmp per frame: the info pane and the "<version> - <core>"
    * status follow the running core. */
   if (strcmp(w->info_core, cw_combo_core_path(w)))
   {
      if (w->dock.shown[COMPANION_DOCK_CORE_INFO])
         cw_info_fill(w);
      else
         strlcpy(w->info_core, cw_combo_core_path(w), sizeof(w->info_core));
      cw_status_default(w);
   }
}

static void ui_companion_win32_wimp_event_command(void *data,
      enum event_command cmd)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   if (!w || !w->hwnd)
      return;
   switch (cmd)
   {
      /* RetroArch is about to write retroarch.cfg (quit, or "Save
       * Current Configuration"): put the layout on screen into
       * settings_t first, as the Qt companion does. */
      case CMD_EVENT_QUIT:
      case CMD_EVENT_MENU_SAVE_CURRENT_CONFIG:
         if (IsWindowVisible(w->hwnd) && !IsIconic(w->hwnd))
         {
            cw_dock_store(w);
            cw_geometry_store(w);
         }
         break;
      /* the shader changed, here or in the menu: as Qt's dialog */
      case CMD_EVENT_SHADERS_APPLY_CHANGES:
      case CMD_EVENT_SHADER_PRESET_LOADED:
         if (w->shp_hwnd && IsWindowVisible(w->shp_hwnd))
            cw_shp_post_refresh(w);
         break;
      default:
         break;
   }
}

static void ui_companion_win32_wimp_notify_refresh(void *data)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   if (w)
      companion_core_notify_refresh(w->core);
}

static void ui_companion_win32_wimp_notify_core_options(void *data)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   if (     w && w->hwnd
         && companion_core_option_mark_changed(w->core)
         && !PostMessageA(w->hwnd, CW_WM_CORE_OPTIONS, 0, 0))
      companion_core_option_take_changed(w->core);
}

static void ui_companion_win32_wimp_notify_thumbnails(void *data,
      const char *playlist_path)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   if (w)
      companion_core_notify_thumbnails(w->core, playlist_path);
}

static void ui_companion_win32_wimp_msg_queue_push(void *data,
      const char *msg, unsigned priority, unsigned duration, bool flush)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   if (w)
      companion_core_status_message(w->core, msg, priority, duration, flush);
}

static void ui_companion_win32_wimp_log_msg(void *data, const char *msg)
{
   cw_log_append((ui_companion_win32_wimp_t*)data, msg);
}

static void *ui_companion_win32_wimp_get_main_window(void *data)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   return w ? (void*)w->hwnd : NULL;
}

static bool ui_companion_win32_wimp_is_active(void *data)
{
   ui_companion_win32_wimp_t *w = (ui_companion_win32_wimp_t*)data;
   return w && w->hwnd && IsWindowVisible(w->hwnd);
}

ui_companion_driver_t ui_companion_wimp_win32 = {
   ui_companion_win32_wimp_init,
   ui_companion_win32_wimp_deinit,
   ui_companion_win32_wimp_toggle,
   ui_companion_win32_wimp_iterate,
   ui_companion_win32_wimp_event_command,
   ui_companion_win32_wimp_notify_refresh,
   ui_companion_win32_wimp_notify_thumbnails,
   NULL, /* notify_core_updater_list */
   ui_companion_win32_wimp_notify_core_options,
   ui_companion_win32_wimp_msg_queue_push,
   NULL, /* render_messagebox */
   ui_companion_win32_wimp_get_main_window,
   ui_companion_win32_wimp_log_msg,
   ui_companion_win32_wimp_is_active,
   NULL, /* get_app_icons */
   NULL, /* set_app_icon */
   NULL, /* get_app_icon_texture */
   NULL, /* browser_window: platform driver's */
   NULL, /* msg_window:     platform driver's */
   NULL, /* window:         platform driver's */
   NULL, /* application:    pumped by the platform driver */
   "win32",
};
