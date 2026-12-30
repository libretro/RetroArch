/* RetroArch - A frontend for libretro.
 * Copyright (C) 2011-2017 - Daniel De Matteis
 * Copyright (C) 2016-2019 - Brad Parker
 * Copyright (C) 2018-2019 - Andrés Suárez
 *
 * RetroArch is free software: you can redistribute it and/or modify it under the terms
 * of the GNU General Public License as published by the Free Software Found-
 * ation, either version 3 of the License, or (at your option) any later version.
 *
 * RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 * without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 * PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with RetroArch.
 * If not, see <http://www.gnu.org/licenses/>.
 */

#include <stdint.h>
#include <limits.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include <retro_miscellaneous.h>
#include <windows.h>
#if !defined(_XBOX) && !defined(__WINRT__)
#include <shellapi.h>
#include <shlobj.h>
#endif
#if defined(_WIN32) && !defined(_XBOX)
#include <process.h>
#endif

#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0600
#include <winreg.h>
#include <winerror.h>
#endif

#include <boolean.h>
#include <compat/strl.h>
#include <dynamic/dylib.h>
#include "../../menu/menu_rows.h"
#include <file/file_path.h>
#ifdef HAVE_COMPRESSION
#include <file/archive_file.h>
#endif
#include <string/stdstring.h>
#include <encodings/utf.h>
#include <features/features_cpu.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#include "../frontend_driver.h"
#include "../clipboard.h"
#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
#include <formats/image.h>
#endif
#include "../../configuration.h"
#include "../../defaults.h"
#include "../../paths.h"
#include "../../msg_hash.h"
#include "../../verbosity.h"
#include "../../msg_hash_lbl_str.h"
#include "../../ui/drivers/ui_win32.h"
#include "../../gfx/common/win32_common.h"

#include "platform_win32.h"
#ifdef HAVE_NVDA
#include "nvda_controller_win32.h"
#endif
#ifdef HAVE_THREADS
#include "../thread_elevation.h"
#endif

/* Only needed for MSVC 2005/2010 */
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif

#ifdef HAVE_SAPI
#define COBJMACROS
#include <sapi.h>
#include <ole2.h>
#endif

#ifndef SM_SERVERR2
#define SM_SERVERR2 89
#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
/* Windows 95 has the ANSI code page converters, but may lack CP_UTF8. */
static char *clipboard_wide_to_utf8(const wchar_t *wide, size_t units)
{
   size_t bytes;
   char *utf8;
   if (units > SIZE_MAX / 4 ||
         !utf16_conv_utf8(NULL, &bytes, (const uint16_t*)wide, units))
      return NULL;
   if (!(utf8 = (char*)malloc(bytes + 1)))
      return NULL;
   utf16_conv_utf8((uint8_t*)utf8, &bytes, (const uint16_t*)wide, units);
   utf8[bytes] = 0;
   return utf8;
}

static char *clipboard_ansi_to_utf8(const char *ansi, int length)
{
   int units = MultiByteToWideChar(CP_ACP, 0, ansi, length, NULL, 0);
   wchar_t *wide;
   char *utf8 = NULL;
   if (units <= 0 || !(wide = (wchar_t*)calloc(units, sizeof(*wide))))
      return NULL;
   if (MultiByteToWideChar(CP_ACP, 0, ansi, length, wide, units))
      utf8 = clipboard_wide_to_utf8(wide, units - 1);
   free(wide);
   return utf8;
}

/* Read the packed DROPFILES list in place. Windows 9x can publish the
 * ANSI form and does not need the wide Shell query entry points. */
static char *win32_clipboard_drop_paths(const DROPFILES *drop, size_t size,
      bool multiple)
{
   const char *names;
   const wchar_t *wide = NULL;
   size_t i, units, separators = 0;
   char *result;
   if (size < sizeof(*drop) || drop->pFiles < sizeof(*drop) ||
         drop->pFiles >= size)
      return NULL;
   names = (const char*)drop + drop->pFiles;
   units = size - drop->pFiles;
   if (drop->fWide)
   {
      if (drop->pFiles % sizeof(wchar_t))
         return NULL;
      wide = (const wchar_t*)names;
      units /= sizeof(*wide);
   }
   /* Require the final double NUL inside the locked allocation. Convert
    * the whole list once, preserving its embedded NULs until after decoding. */
   for (i = 0; i + 1 < units; i++)
   {
      unsigned ch = wide ? wide[i] : (unsigned char)names[i];
      if (ch == '\r' || ch == '\n')
         return NULL;
      if (ch)
         continue;
      if (!i)
         return NULL;
      if (wide ? !wide[i + 1] : !names[i + 1])
         break;
      if (!multiple)
         return NULL;
      separators++;
   }
   if (i + 1 >= units || (!wide && i >= INT_MAX))
      return NULL;
   result = wide ? clipboard_wide_to_utf8(wide, i)
                 : clipboard_ansi_to_utf8(names, (int)i + 1);
   if (result)
   {
      char *p = result;
      while (separators)
      {
         p += strlen(p);
         *p++ = '\n';
         separators--;
      }
   }
   return result;
}

static char *win32_clipboard_read_drop(bool multiple)
{
   HANDLE handle;
   DROPFILES *drop;
   char *result = NULL;
   if (!IsClipboardFormatAvailable(CF_HDROP) || !OpenClipboard(NULL))
      return NULL;
   handle = GetClipboardData(CF_HDROP);
   drop = handle ? (DROPFILES*)GlobalLock(handle) : NULL;
   if (drop)
   {
      result = win32_clipboard_drop_paths(drop, GlobalSize(handle), multiple);
      GlobalUnlock(handle);
   }
   CloseClipboard();
   return result;
}

#include <vfs/vfs_mtp.h>

char *frontend_clipboard_get_file(void)
{
   char *file = win32_clipboard_read_drop(false);
#ifdef VFS_HAVE_MTP
   if (!file && vfs_mtp_available())
   {
      UINT format = RegisterClipboardFormatA("Shell IDList Array");
      if (format && IsClipboardFormatAvailable(format) && OpenClipboard(NULL))
      {
         /* Resolving an Explorer folder can call into a device driver.
          * Release the clipboard before making any Shell calls. */
         HANDLE data = GetClipboardData(format);
         HGLOBAL copy = data ? (HGLOBAL)OleDuplicateData(data, format, 0) : NULL;
         CloseClipboard();
         if (copy)
         {
            file = vfs_mtp_shell_folder(copy);
            GlobalFree(copy);
         }
      }
   }
#endif
   return file;
}

char *frontend_clipboard_get_files(void)
{
   return win32_clipboard_read_drop(true);
}

static HWND win32_clipboard_owner(void)
{
   HWND owner = GetActiveWindow();
   if (!owner)
   {
      DWORD pid = 0;
      owner = GetForegroundWindow();
      if (!owner || !GetWindowThreadProcessId(owner, &pid) || pid != GetCurrentProcessId())
         return NULL;
   }
   return owner;
}

static bool win32_publish_block(UINT format, HGLOBAL block)
{
   HWND owner;
   /* The foreground window may be on the video thread. EmptyClipboard
    * synchronously notifies the old owner, so making that window the
    * owner can make a later copy wait for a busy renderer. Publish
    * eagerly from a hidden window belonging to this thread instead.
    * Windows keeps the DIB after the temporary owner is destroyed. */
   owner = CreateWindowExA(0, "STATIC", NULL, WS_POPUP,
         0, 0, 0, 0, NULL, NULL, GetModuleHandle(NULL), NULL);
   if (owner)
   {
      bool ok = false;
      if (OpenClipboard(owner))
      {
         ok = EmptyClipboard() && SetClipboardData(format, block);
         CloseClipboard();
      }
      DestroyWindow(owner);
      if (ok)
         return true;
   }
   GlobalFree(block);
   return false;
}

/* GlobalSize may include allocator padding. Prefix private clipboard
 * formats with an exact little-endian byte count on Windows. */
static UINT win32_transfer_format(const char *mime)
{
   char name[160];
   strlcpy(name, "Libretro Transfer v1 ", sizeof(name));
   strlcat(name, mime, sizeof(name));
   return RegisterClipboardFormatA(name);
}

bool frontend_clipboard_read_binary(const char *mime,
      frontend_clipboard_reader_t reader, void *userdata)
{
   UINT format = win32_transfer_format(mime);
   bool ok = false;
   if (format && IsClipboardFormatAvailable(format) && OpenClipboard(NULL))
   {
      HGLOBAL block = (HGLOBAL)GetClipboardData(format);
      SIZE_T capacity = block ? GlobalSize(block) : 0;
      const char *src = capacity > 4 ? (const char*)GlobalLock(block) : NULL;
      if (src)
      {
         uint32_t size;
         memcpy(&size, src, 4);
         if (size && size <= capacity - 4)
            ok = reader(src + 4, size, userdata);
         GlobalUnlock(block);
      }
      CloseClipboard();
   }
   return ok;
}

bool frontend_clipboard_set_binary(const char *mime, const void *data, size_t size)
{
   UINT format = win32_transfer_format(mime);
   uint32_t length = (uint32_t)size;
   HGLOBAL block;
   char *dst;
   if (!format || !size || size > UINT32_MAX - 4 || !win32_clipboard_owner())
      return false;
   block = GlobalAlloc(GHND, size + 4);
   dst = block ? (char*)GlobalLock(block) : NULL;
   if (dst)
   {
      memcpy(dst, &length, 4);
      memcpy(dst + 4, data, size);
      GlobalUnlock(block);
      return win32_publish_block(format, block);
   }
   if (block)
      GlobalFree(block);
   return false;
}

#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
#include "../../gfx/common/win32_dib.h"

static bool win32_publish_image(const struct texture_image *image,
      void (*paint)(uint32_t *pixels, unsigned side))
{
   HWND owner = win32_clipboard_owner();
   HGLOBAL block;
   if (!owner || !(block = win32_make_dib(image, paint)))
      return false;
   return win32_publish_block(CF_DIB, block);
}

bool frontend_clipboard_set_image(const struct texture_image *image)
{
   return win32_publish_image(image, NULL);
}

#ifdef HAVE_RQR
size_t frontend_clipboard_read_utf8_into(uint8_t *dst, size_t capacity)
{
   HANDLE block;
   const uint16_t *wide;
   size_t length = 0;
   if (!dst || !capacity || !IsClipboardFormatAvailable(CF_UNICODETEXT) ||
         !OpenClipboard(NULL))
      return 0;
   block = GetClipboardData(CF_UNICODETEXT);
   wide = block ? (const uint16_t*)GlobalLock(block) : NULL;
   if (wide)
   {
      size_t units = GlobalSize(block)/sizeof(*wide);
      size_t i = 0;
      while (i < units && i < capacity && wide[i])
         i++;
      /* utf16_conv_utf8 takes no output bound. A UTF-16 unit emits
       * at most three bytes, so count first only near capacity. */
      if (i < units && i < capacity && !wide[i] &&
            (i <= (capacity-1)/3 ||
             (utf16_conv_utf8(NULL, &length, wide, i) && length < capacity)) &&
            utf16_conv_utf8(dst, &length, wide, i))
         dst[length] = 0;
      else
         length = 0;
      GlobalUnlock(block);
   }
   CloseClipboard();
   return length;
}

bool frontend_clipboard_visit_bgrx(void (*visit)(const void *pixels,
      unsigned width, unsigned height, void *ctx), void *ctx)
{
   HANDLE block;
   const BITMAPINFOHEADER *dib;
   bool visited = false;
   if (!visit || !IsClipboardFormatAvailable(CF_DIB) || !OpenClipboard(NULL))
      return false;
   block = GetClipboardData(CF_DIB);
   dib = block ? (const BITMAPINFOHEADER*)GlobalLock(block) : NULL;
   if (dib)
   {
      size_t size = GlobalSize(block);
      /* Only the plain header has a known offset without parsing
       * palettes, masks or color profiles. Other layouts use GetDIBits. */
      if (size >= sizeof(*dib) && dib->biSize == sizeof(*dib) &&
            dib->biPlanes == 1 && dib->biBitCount == 32 &&
            dib->biCompression == BI_RGB && !dib->biClrUsed &&
            dib->biWidth > 0 && dib->biHeight < 0 && dib->biHeight >= -65535)
      {
         unsigned w = (unsigned)dib->biWidth;
         unsigned h = (unsigned)-dib->biHeight;
         if (w <= CLIPBOARD_MAX_PIXELS/h &&
               w <= (size - sizeof(*dib))/sizeof(uint32_t)/h)
         {
            visit(dib+1, w, h, ctx);
            visited = true;
         }
      }
      GlobalUnlock(block);
   }
   CloseClipboard();
   return visited;
}

bool frontend_clipboard_draw_square(unsigned side,
      void (*paint)(uint32_t *pixels, unsigned side))
{
   struct texture_image image = {0};
   image.width = image.height = side;
   return paint && win32_publish_image(&image, paint);
}
#endif
#endif

#ifdef HAVE_CLIPBOARD_PNG_VISIT
bool frontend_clipboard_get_image(struct clipboard_image *image)
{
   return frontend_clipboard_get_image_or_visit_png(image, NULL);
}

bool frontend_clipboard_get_image_or_visit_png(struct clipboard_image *image,
      bool (*visit)(const void *, size_t))
#else
bool frontend_clipboard_get_image(struct clipboard_image *image)
#endif
{
   BITMAP bitmap;
   BITMAPINFO info;
   HBITMAP handle;
   HDC dc;
   bool ok = false;
#ifdef HAVE_RPNG
   UINT png = RegisterClipboardFormatA("PNG");
   if (png && IsClipboardFormatAvailable(png) && OpenClipboard(NULL))
   {
      HANDLE h = GetClipboardData(png);
      char *bytes = h ? (char*)GlobalLock(h) : NULL;
      if (bytes)
      {
         size_t size = GlobalSize(h);
#ifdef HAVE_CLIPBOARD_PNG_VISIT
         if (visit && visit(bytes, size))
         {
            image->pixels = NULL;
            ok = true;
         }
         else
#endif
            ok = frontend_clipboard_decode_png(bytes, size, image);
         GlobalUnlock(h);
      }
      CloseClipboard();
      if (ok)
         return true;
   }
#endif
   if (!IsClipboardFormatAvailable(CF_BITMAP) || !OpenClipboard(NULL))
      return false;
   handle = (HBITMAP)GetClipboardData(CF_BITMAP);
   if (handle && GetObject(handle, sizeof(bitmap), &bitmap) &&
         bitmap.bmWidth > 0 && bitmap.bmHeight > 0 &&
         (unsigned)bitmap.bmWidth <= CLIPBOARD_MAX_PIXELS / (unsigned)bitmap.bmHeight &&
         (dc = GetDC(NULL)) != NULL)
   {
      memset(&info, 0, sizeof(info));
      info.bmiHeader.biSize = sizeof(info.bmiHeader);
      info.bmiHeader.biWidth = bitmap.bmWidth;
      info.bmiHeader.biHeight = -bitmap.bmHeight;
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 32;
      image->pixels = (uint32_t*)malloc((size_t)bitmap.bmWidth * bitmap.bmHeight * 4);
      if (image->pixels && GetDIBits(dc, handle, 0, bitmap.bmHeight,
               image->pixels, &info, DIB_RGB_COLORS) == bitmap.bmHeight)
      {
         image->width = bitmap.bmWidth;
         image->height = bitmap.bmHeight;
         ok = true;
      }
      else
      {
         free(image->pixels);
         image->pixels = NULL;
      }
      ReleaseDC(NULL, dc);
   }
   CloseClipboard();
   return ok;
}

char *frontend_clipboard_get_text(void)
{
   UINT format = IsClipboardFormatAvailable(CF_UNICODETEXT)
      ? CF_UNICODETEXT : CF_TEXT;
   HANDLE handle;
   void *data;
   char *result = NULL;
   if (!OpenClipboard(NULL))
      return NULL;
   handle = GetClipboardData(format);
   if (handle && (data = GlobalLock(handle)) != NULL)
   {
      size_t size = GlobalSize(handle);
      if (format == CF_UNICODETEXT)
      {
         size_t i;
         const wchar_t *wide = (const wchar_t*)data;
         for (i = 0; i < size / sizeof(*wide); i++)
            if (!wide[i])
            {
               result = clipboard_wide_to_utf8(wide, i);
               break;
            }
      }
      else if (memchr(data, 0, size))
         result = clipboard_ansi_to_utf8((const char*)data, -1);
      GlobalUnlock(handle);
   }
   CloseClipboard();
   return result;
}

bool frontend_clipboard_set_text(const char *text)
{
   HWND owner = win32_clipboard_owner();
   UINT format = (GetVersion() & 0x80000000UL) ? CF_TEXT : CF_UNICODETEXT;
   wchar_t *wide;
   size_t units, bytes;
   HGLOBAL handle = NULL;
   wchar_t *temporary = NULL;
   bool ok = false;

   if (!owner || !text || (bytes = strlen(text)) >= SIZE_MAX / sizeof(*wide))
      return false;
   if (format == CF_UNICODETEXT)
   {
      /* The UTF-8 byte count bounds the number of UTF-16 units. Zero the
       * unused tail because clipboard storage is visible to other apps. */
      handle = GlobalAlloc(GHND, (bytes + 1) * sizeof(*wide));
      wide = handle ? (wchar_t*)GlobalLock(handle) : NULL;
   }
   else
      wide = temporary = (wchar_t*)malloc((bytes + 1) * sizeof(*wide));
   if (wide)
   {
      units = utf8_conv_utf16((uint16_t*)wide, bytes + 1, text, bytes + 1);
      ok = units && !wide[units - 1];
      if (format == CF_UNICODETEXT)
         GlobalUnlock(handle);
      else if (ok)
      {
         int count = WideCharToMultiByte(CP_ACP, 0, wide, -1, NULL, 0, NULL, NULL);
         char *ansi;
         handle = count ? GlobalAlloc(GHND, count) : NULL;
         ansi = handle ? (char*)GlobalLock(handle) : NULL;
         ok = ansi && WideCharToMultiByte(CP_ACP, 0, wide, -1, ansi, count, NULL, NULL);
         if (ansi)
            GlobalUnlock(handle);
      }
   }
   free(temporary);
   if (ok && OpenClipboard(owner))
   {
      ok = EmptyClipboard() && SetClipboardData(format, handle);
      CloseClipboard();
   }
   else
      ok = false;
   if (handle && !ok)
      GlobalFree(handle);
   return ok;
}
#endif

#if defined(HAVE_COMPRESSION) && !defined(_XBOX) && !defined(__WINRT__) && !defined(LEGACY_WIN32)
typedef struct frontend_win32_process_string
{
   USHORT length;
   USHORT capacity;
   WCHAR *text;
} frontend_win32_process_string_t;
typedef LONG (WINAPI *frontend_win32_process_query_t)(HANDLE, ULONG,
      void *, ULONG, ULONG *);
#endif

enum platform_win32_flags
{
   PLAT_WIN32_FLAG_USE_POWERSHELL           = (1 << 0),
   PLAT_WIN32_FLAG_USE_NVDA                 = (1 << 1),
   PLAT_WIN32_FLAG_USE_NVDA_BRAILLE         = (1 << 2),
   PLAT_WIN32_FLAG_DWM_COMPOSITION_DISABLED = (1 << 3),
   PLAT_WIN32_FLAG_CONSOLE_NEEDS_FREE       = (1 << 4),
   PLAT_WIN32_FLAG_PROCESS_INSTANCE_SET     = (1 << 5),
   /* which C streams attach_console() put on the console */
   PLAT_WIN32_FLAG_CONSOLE_HAS_STDOUT       = (1 << 6),
   PLAT_WIN32_FLAG_CONSOLE_HAS_STDERR       = (1 << 7)
};

#ifdef HAVE_SAPI
static ISpVoice *voice_ptr        = NULL;
#endif
#ifdef HAVE_NVDA
static uint8_t g_plat_win32_flags = PLAT_WIN32_FLAG_USE_NVDA;
#else
static uint8_t g_plat_win32_flags = PLAT_WIN32_FLAG_USE_POWERSHELL;
#endif

/* static public global variable */
VOID (WINAPI *DragAcceptFiles_func)(HWND, BOOL);

/* TODO/FIXME - static global variables */
static char win32_cpu_model_name[64] = {0};
#ifdef HAVE_DYLIB
/* We only load this library once, so we let it be
 * unloaded at application shutdown, since unloading
 * it early seems to cause issues on some systems.
 */
static dylib_t dwm_lib;
#endif

#ifdef HAVE_NVDA
/* Bound to NVDA's controller endpoint */
static bool nvda_bound;
#endif

#if defined(HAVE_LANGEXTRA) && !defined(_XBOX)
#if (defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0500) || !defined(_MSC_VER)
struct win32_lang_pair
{
   unsigned short lang_ident;
   enum retro_language lang;
};

/* https://docs.microsoft.com/en-us/windows/desktop/Intl/language-identifier-constants-and-strings */
const struct win32_lang_pair win32_lang_pairs[] =
{
   /* array order MUST be kept, always largest ID first */
   {0x7c04, RETRO_LANGUAGE_CHINESE_TRADITIONAL}, /* neutral */
   {0x1404, RETRO_LANGUAGE_CHINESE_TRADITIONAL}, /* MO */
   {0x1004, RETRO_LANGUAGE_CHINESE_SIMPLIFIED},  /* SG */
   {0xC04,  RETRO_LANGUAGE_CHINESE_TRADITIONAL}, /* HK/PRC */
   {0x816,  RETRO_LANGUAGE_PORTUGUESE_PORTUGAL},
   {0x416,  RETRO_LANGUAGE_PORTUGUESE_BRAZIL},
   {0x2a,   RETRO_LANGUAGE_VIETNAMESE},
   {0x19,   RETRO_LANGUAGE_RUSSIAN},
   {0x16,   RETRO_LANGUAGE_PORTUGUESE_PORTUGAL},
   {0x15,   RETRO_LANGUAGE_POLISH},
   {0x13,   RETRO_LANGUAGE_DUTCH},
   {0x12,   RETRO_LANGUAGE_KOREAN},
   {0x11,   RETRO_LANGUAGE_JAPANESE},
   {0x10,   RETRO_LANGUAGE_ITALIAN},
   {0xd,    RETRO_LANGUAGE_HEBREW},
   {0xc,    RETRO_LANGUAGE_FRENCH},
   {0xa,    RETRO_LANGUAGE_SPANISH},
   {0x9,    RETRO_LANGUAGE_ENGLISH},
   {0x8,    RETRO_LANGUAGE_GREEK},
   {0x7,    RETRO_LANGUAGE_GERMAN},
   {0x4,    RETRO_LANGUAGE_CHINESE_SIMPLIFIED},  /* neutral */
   {0x1,    RETRO_LANGUAGE_ARABIC},
   /* MS does not support Esperanto */
   /*{0x0, RETRO_LANGUAGE_ESPERANTO},*/
};

unsigned short win32_get_langid_from_retro_lang(enum retro_language lang)
{
   size_t i;

   for (i = 0; i < ARRAY_SIZE(win32_lang_pairs); i++)
   {
      if (win32_lang_pairs[i].lang == lang)
         return win32_lang_pairs[i].lang_ident;
   }

   return 0x409; /* fallback to US English */
}

enum retro_language win32_get_retro_lang_from_langid(unsigned short langid)
{
   size_t i;

   for (i = 0; i < ARRAY_SIZE(win32_lang_pairs); i++)
   {
      if (win32_lang_pairs[i].lang_ident > 0x3ff)
      {
         if (langid == win32_lang_pairs[i].lang_ident)
            return win32_lang_pairs[i].lang;
      }
      else
      {
         if ((langid & 0x3ff) == win32_lang_pairs[i].lang_ident)
            return win32_lang_pairs[i].lang;
      }
   }

   return RETRO_LANGUAGE_ENGLISH;
}
#endif
#else
unsigned short win32_get_langid_from_retro_lang(enum retro_language lang)
{
   return 0x409; /* fallback to US English */
}

enum retro_language win32_get_retro_lang_from_langid(unsigned short langid)
{
   return RETRO_LANGUAGE_ENGLISH;
}
#endif

static void gfx_dwm_shutdown(void)
{
#ifdef HAVE_DYLIB
   if (dwm_lib)
      dylib_close(dwm_lib);
   dwm_lib     = NULL;
#endif
}

static VOID (WINAPI *win32_shell_drag_accept_files)(HWND, BOOL);
static BOOL (WINAPI *win32_msg_filter_ex)(HWND, UINT, DWORD, void*);
static BOOL (WINAPI *win32_msg_filter)(UINT, DWORD);

/* An elevated process gets no drops from Explorer unless WM_DROPFILES,
 * WM_COPYDATA and WM_COPYGLOBALDATA are let through to the window:
 * per window from Windows 7, per process on Vista. */
static VOID WINAPI win32_drag_accept_files(HWND hwnd, BOOL accept)
{
   if (accept)
   {
      static const UINT msgs[3] = { 0x0233, 0x004A, 0x0049 };
      size_t i;
      for (i = 0; i < ARRAY_SIZE(msgs); i++)
      {
         if (win32_msg_filter_ex)
            win32_msg_filter_ex(hwnd, msgs[i], 1 /* MSGFLT_ALLOW */, NULL);
         else if (win32_msg_filter)
            win32_msg_filter(msgs[i], 1 /* MSGFLT_ADD */);
      }
   }
   win32_shell_drag_accept_files(hwnd, accept);
}

/* shell32 has had drag and drop since Windows 95 and is always linked,
 * so this does not depend on dwmapi or on HAVE_DYLIB. */
static void win32_drag_drop_init(void)
{
   HMODULE shell32 = GetModuleHandleA("shell32.dll");
   HMODULE user32  = GetModuleHandleA("user32.dll");

   if (shell32)
      win32_shell_drag_accept_files = (VOID (WINAPI*)(HWND, BOOL))
         GetProcAddress(shell32, "DragAcceptFiles");
   if (user32)
   {
      win32_msg_filter_ex = (BOOL (WINAPI*)(HWND, UINT, DWORD, void*))
         GetProcAddress(user32, "ChangeWindowMessageFilterEx");
      win32_msg_filter    = (BOOL (WINAPI*)(UINT, DWORD))
         GetProcAddress(user32, "ChangeWindowMessageFilter");
   }

   DragAcceptFiles_func = win32_shell_drag_accept_files
      ? win32_drag_accept_files
      : NULL;
}

/* Returns whether DWM is available; dwmapi exists from Vista on. */
static bool gfx_init_dwm(void)
{
#ifdef HAVE_DYLIB
   HRESULT (WINAPI *mmcss)(BOOL) = NULL;
#endif
   static bool inited = false;

   if (inited)
#ifdef HAVE_DYLIB
      return dwm_lib != NULL;
#else
      return false;
#endif
   inited = true;

   atexit(gfx_dwm_shutdown);
   win32_drag_drop_init();

#ifdef HAVE_DYLIB
   if (!(dwm_lib = dylib_load("dwmapi.dll")))
   {
      RARCH_WARN("Did not find dwmapi.dll.\n");
      return false;
   }

   mmcss =
      (HRESULT(WINAPI*)(BOOL))dylib_proc(dwm_lib, "DwmEnableMMCSS");
   if (mmcss)
      mmcss(TRUE);
   return true;
#else
   return false;
#endif
}

static void gfx_set_dwm(void)
{
   HRESULT ret;
   HRESULT (WINAPI *composition_enable)(UINT) = NULL;
   settings_t *settings     = config_get_ptr();
   bool disable_composition = settings->bools.video_disable_composition;

   if (!gfx_init_dwm())
      return;

   if (disable_composition == (g_plat_win32_flags &
            PLAT_WIN32_FLAG_DWM_COMPOSITION_DISABLED))
      return;

#ifdef HAVE_DYLIB
   composition_enable =
      (HRESULT (WINAPI*)(UINT))dylib_proc(dwm_lib, "DwmEnableComposition");
#endif

   if (!composition_enable)
   {
      RARCH_ERR("Did not find DwmEnableComposition.\n");
      return;
   }

   ret = composition_enable(!disable_composition);
   if (FAILED(ret))
      RARCH_ERR("Failed to set composition state.\n");
   if (disable_composition)
      g_plat_win32_flags |= PLAT_WIN32_FLAG_DWM_COMPOSITION_DISABLED;
}

/* Windows OS detection.
 *
 * Registry helper. Use RegOpenKeyExA and RegQueryValueExA for wide
 * toolchain support, by reading registry strings without newer APIs.
 * Always NUL-terminate the output buffer for safe string use. */
static bool win32_reg_get_string_value(
      HKEY root, const char *subkey, const char *value_name,
      char *out, size_t out_size)
{
   HKEY  hKey = NULL;
   DWORD type = 0;
   DWORD size = 0;
   LONG  rc   = 0;

   if (!out || out_size == 0)
      return false;

   out[0] = '\0';

   rc = RegOpenKeyExA(root, subkey, 0, KEY_QUERY_VALUE, &hKey);
   if (rc != ERROR_SUCCESS)
      return false;

   size = (DWORD)out_size;

   rc = RegQueryValueExA(hKey, value_name, NULL, &type, (LPBYTE)out, &size);
   RegCloseKey(hKey);

   if (rc == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && out[0] != '\0')
   {
      out[out_size - 1] = '\0';
      return true;
   }

   out[0] = '\0';
   return false;
}

/* Some Windows releases cannot be identified by NT or build number alone.
 * XP x64, Server 2003, and 2003 R2 - All are NT 5.2 and build number 3790.
 * Vista, 7, Server 2008, and 2008 R2 - Overlapping NT 6.0/6.1 and/or build.
 * Because of this, these OSes need extra checks: read the Windows registry 
 * ProductType: "WinNT" is client (XP x64/Vista/7), otherwise it's server. */
static bool win32_is_server_from_registry(void)
{
   static int cached = -1;

   if (cached < 0)
   {
      char product_type[32] = {0};

      cached = 0;

      if (win32_reg_get_string_value(HKEY_LOCAL_MACHINE,
            "SYSTEM\\CurrentControlSet\\Control\\ProductOptions",
            "ProductType", product_type, sizeof(product_type)))
      {
         if (!string_is_equal(product_type, "WinNT"))
            cached = 1;
      }
   }

   return cached == 1;
}

static size_t frontend_win32_get_os(char *s, size_t len, int *major, int *minor)
{
   size_t _len              = 0;
   char build_str[16]       = {0};
   bool server              = false;
   const char *arch         = "";

#if 1
   /* Windows 2000 and later */
   SYSTEM_INFO si           = {{0}};
   OSVERSIONINFOEX vi       = {0};
   bool have_version        = false;

   /* Feature version (Windows 10+) */
   char display_version[64] = {0};
   char release_id[32]      = {0};

   vi.dwOSVersionInfoSize = sizeof(OSVERSIONINFOEX);
   vi.szCSDVersion[0]     = '\0';

   GetSystemInfo(&si);
   switch (si.wProcessorArchitecture)
   {
      case PROCESSOR_ARCHITECTURE_AMD64:
         arch = "x64";
         break;
      case PROCESSOR_ARCHITECTURE_INTEL:
         arch = "x86";
         break;
      case PROCESSOR_ARCHITECTURE_ARM:
         arch = "ARM";
         break;
      default:
         break;
   }

   /* Prefer 'RtlGetVersion' over 'GetVersionEx' (unaffected by manifest).
    * Windows 8.1 onwards will intentionally report an older OS version with
    * GetVersionEx if the application does not declare support for the OS
    * in the manifest, which can vary by toolchain/compiler. So instead use 
    * RtlGetVersion, available from NT 5.0 (Windows 2000+). GetVersionEx is
    * used solely on Win9x/pre-NT 5.0, and retained as a fallback on 5.0+ */
   {
      typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOEXW*);
      HMODULE ntdll_handle        = GetModuleHandleA("ntdll.dll");
      RtlGetVersionFn rtl_version = ntdll_handle ?
            (RtlGetVersionFn)GetProcAddress(ntdll_handle, "RtlGetVersion") : NULL;

      if (rtl_version)
      {
         OSVERSIONINFOEXW vi_w;
         vi_w.dwOSVersionInfoSize = sizeof(OSVERSIONINFOEXW);

         if (rtl_version(&vi_w) == 0)
         {
            vi.dwMajorVersion = vi_w.dwMajorVersion;
            vi.dwMinorVersion = vi_w.dwMinorVersion;
            vi.dwBuildNumber  = vi_w.dwBuildNumber;
            vi.dwPlatformId   = vi_w.dwPlatformId;
            vi.wProductType   = vi_w.wProductType;
            vi.wSuiteMask     = vi_w.wSuiteMask;

            if (vi_w.szCSDVersion[0])
               WideCharToMultiByte(CP_UTF8, 0, vi_w.szCSDVersion, -1,
                     vi.szCSDVersion, sizeof(vi.szCSDVersion), NULL, NULL);

            have_version = true;
         }
      }
   }

   if (!have_version)
      GetVersionEx((OSVERSIONINFO*)&vi);

   server = (vi.wProductType != VER_NT_WORKSTATION);

#else
   OSVERSIONINFO vi = {0};
   vi.dwOSVersionInfoSize = sizeof(OSVERSIONINFO);

   /* Available from NT 3.5 and Win95 */
   GetVersionEx(&vi);
#endif

   if (major)
      *major = (int)vi.dwMajorVersion;
   if (minor)
      *minor = (int)vi.dwMinorVersion;

   if (vi.dwMajorVersion == 4 && vi.dwMinorVersion == 0)
      snprintf(build_str, sizeof(build_str), "%lu",
            (DWORD)(LOWORD(vi.dwBuildNumber))); /* Windows 95 build number is in the low-order word only */
   else
      snprintf(build_str, sizeof(build_str), "%lu", (DWORD)vi.dwBuildNumber);

   /* Read Windows 10/11/Server feature version (e.g. "25H2") from registry.
    * Used solely for display; not relied upon for version detection. Note:
    * Windows Insider Preview builds may show channel labels (e.g. "Dev") */
   if (vi.dwMajorVersion >= 10)
   {
      const char win_ver_reg_key[] = "SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";

      if (!win32_reg_get_string_value(HKEY_LOCAL_MACHINE, win_ver_reg_key,
            "DisplayVersion", display_version, sizeof(display_version)))
         display_version[0] = '\0';

      /* ReleaseId is for older Win10 versions (e.g. 1511, 1607) */
      if (!win32_reg_get_string_value(HKEY_LOCAL_MACHINE, win_ver_reg_key,
            "ReleaseId", release_id, sizeof(release_id)))
         release_id[0] = '\0';

      /* The first Win10 release doesn't provide DisplayVersion/ReleaseId,
       * so use build number to insert version label */
      if (!server && vi.dwMajorVersion == 10 && vi.dwBuildNumber == 10240
            && !*display_version && !*release_id)
         strlcpy_lit(release_id, "1507", sizeof(release_id));
   }

   /* Detect Windows version from build number, NT version, or platform ID.
    * Windows 10, 11, and modern Windows Server all report NT 10.0, so each
    * is identified by using build numbers. Older NT-based Windows versions
    * mostly have unique major/minor versions; a few share versions between
    * client/server and require extra checks (e.g. ProductType, SM_SERVERR2).
    * Non-NT Windows (95/98/ME) are identified via the platform ID. */
   switch (vi.dwMajorVersion)
   {
      case 10:
         if (server)
         {
            if (vi.dwBuildNumber >= 26040)
               _len = strlcpy_lit(s, "Windows Server 2025", len);
            else if (vi.dwBuildNumber >= 20201)
               _len = strlcpy_lit(s, "Windows Server 2022", len);
            else if (vi.dwBuildNumber >= 17623)
               _len = strlcpy_lit(s, "Windows Server 2019", len);
            /* Early Server 2016 preview builds shared build numbers with
             * Windows 10 previews, so 10074 is used as a safe cutoff here */
            else if (vi.dwBuildNumber >= 10074)
               _len = strlcpy_lit(s, "Windows Server 2016", len);
            else
               _len = snprintf(s, len, "Windows Server NT kernel %lu.%lu",
                     (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
         }
         else
         {
            /* Detect Windows 11 starting from an early leaked preview build */
            if (vi.dwBuildNumber >= 21996)
               _len = strlcpy_lit(s, "Windows 11", len);
            /* Detect Windows 10 from the first NT 10.0-based preview build */
            else if (vi.dwBuildNumber >= 9888)
               _len = strlcpy_lit(s, "Windows 10", len);
            else
               _len = snprintf(s, len, "Windows NT kernel %lu.%lu",
                     (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
         }
         break;

      case 6:
         switch (vi.dwMinorVersion)
         {
            case 3:
               _len = strlcpy(s, server ? "Windows Server 2012 R2" : "Windows 8.1", len);
               break;
            case 2:
               _len = strlcpy(s, server ? "Windows Server 2012" : "Windows 8", len);
               break;
            case 1:
               {
                  bool is_server = server;
                  if (!is_server)
                     is_server = win32_is_server_from_registry();
                  _len = strlcpy(s, is_server ? "Windows Server 2008 R2" : "Windows 7", len);
               }
               break;
            case 0:
               {
                  bool is_server = server;
                  if (!is_server)
                     is_server = win32_is_server_from_registry();
                  _len = strlcpy(s, is_server ? "Windows Server 2008" : "Windows Vista", len);
               }
               break;
            default:
               _len = snprintf(s, len, "Windows NT kernel %lu.%lu",
                     (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
               break;
         }
         break;

      case 5:
         switch (vi.dwMinorVersion)
         {
            case 2:
               if (server || win32_is_server_from_registry())
               {
                  _len = strlcpy_lit(s, "Windows Server 2003", len);
                  if (GetSystemMetrics(SM_SERVERR2))
                     _len += strlcpy_lit(s + _len, " R2", len - _len);
               }
               else
               {
                  /* XP "x64 Edition" is NT 5.2 (XP is 5.1) and only ever had one
                   * edition, making it safe to use the full product name here */
                  _len = strlcpy_lit(s, "Windows XP Professional x64 Edition", len);
               }
               break;
            case 1:
               _len = strlcpy_lit(s, "Windows XP", len);
               break;
            case 0:
               _len = strlcpy_lit(s, "Windows 2000", len);
               break;
            default:
               _len = snprintf(s, len, "Windows NT kernel %lu.%lu",
                     (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
               break;
         }
         break;

      case 4:
         switch (vi.dwMinorVersion)
         {
            case 0:
               if (vi.dwPlatformId == VER_PLATFORM_WIN32_WINDOWS)
                  _len = strlcpy_lit(s, "Windows 95", len);
               else if (vi.dwPlatformId == VER_PLATFORM_WIN32_NT)
                  _len = strlcpy_lit(s, "Windows NT 4.0", len);
               else
                  _len = strlcpy_lit(s, "Unknown", len);
               break;
            case 90:
               /* Apparently it's not "ME". Official naming always uses "Me" */
               _len = strlcpy_lit(s, "Windows Me", len);
               break;
            case 10:
            {
               DWORD win98_build;
               win98_build = (DWORD)(LOWORD(vi.dwBuildNumber));
               _len = strlcpy_lit(s, "Windows 98", len);
               /* 98/98 SE are both Win9x 4.10, so detect SE by build number */
               if (win98_build >= 2222)
                  _len += strlcpy_lit(s + _len, " Second Edition", len - _len);
               break;
            }
            default:
               if (vi.dwPlatformId == VER_PLATFORM_WIN32_NT)
                  _len = snprintf(s, len, "Windows NT kernel %lu.%lu",
                        (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
               else
                  _len = snprintf(s, len, "Windows 9x version %lu.%lu",
                        (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
               break;
         }
         break;

      default:
         /* Fallback for completely unknown or future Windows versions */
         _len = snprintf(s, len, "Windows NT kernel %lu.%lu",
               (unsigned long)vi.dwMajorVersion, (unsigned long)vi.dwMinorVersion);
         break;
   }

/* OS display formatting */
   if (vi.dwMajorVersion >= 10)
   {
      if (*display_version)
      {
         _len += strlcpy_lit(s + _len, " (", len - _len);
         _len += strlcpy(s + _len, display_version, len - _len);
         _len += strlcpy_lit(s + _len, ")", len - _len);
      }
      else if (*release_id)
      {
         _len += strlcpy_lit(s + _len, " (", len - _len);
         _len += strlcpy(s + _len, release_id, len - _len);
         _len += strlcpy_lit(s + _len, ")", len - _len);
      }
   }
   /* Hide x86/x64 for XP x64 ("x64" is already shown in the OS name) 
   * and OSes older than XP x86, since they are all x86 only */
   if ((arch && *arch)
         &&  (vi.dwMajorVersion > 5 ||
             (vi.dwMajorVersion == 5 && vi.dwMinorVersion >= 1))
         && !(vi.dwMajorVersion == 5 && vi.dwMinorVersion == 2))
   {
      _len += strlcpy_lit(s + _len, " ",  len - _len);
      _len += strlcpy(s + _len, arch, len - _len);
   }

   _len += strlcpy_lit(s + _len, " - Build ", len - _len);
   _len += strlcpy(s + _len, build_str, len - _len);

   if (*vi.szCSDVersion)
   {
      _len += strlcpy_lit(s + _len, " ", len - _len);
      strlcpy(s + _len, vi.szCSDVersion, len - _len);
   }

   return _len;
}

#if defined(_WIN32) && !defined(_XBOX)
/* Opts out of EcoQoS and keeps the timer resolution request honoured
 * while the window is minimized or occluded.  Builds that predate the
 * timer flag reject it, so retry with execution speed alone. */
static void frontend_win32_disable_power_throttling(void)
{
   typedef struct
   {
      ULONG Version;
      ULONG ControlMask;
      ULONG StateMask;
   } win32_power_throttling_t;
   typedef BOOL (WINAPI *SetProcessInformation_t)(HANDLE, int,
         LPVOID, DWORD);
   win32_power_throttling_t state;
   SetProcessInformation_t set_info;
   HMODULE kernel32 = GetModuleHandleA("kernel32.dll");

   if (!kernel32)
      return;
   if (!(set_info = (SetProcessInformation_t)GetProcAddress(
               kernel32, "SetProcessInformation")))
      return;

   /* ProcessPowerThrottling; EXECUTION_SPEED | IGNORE_TIMER_RESOLUTION */
   state.Version     = 1;
   state.ControlMask = 0x1 | 0x4;
   state.StateMask   = 0;
   if (!set_info(GetCurrentProcess(), 4, &state, sizeof(state)))
   {
      state.ControlMask = 0x1;
      set_info(GetCurrentProcess(), 4, &state, sizeof(state));
   }
}

typedef DWORD (WINAPI *PowerGetActiveScheme_t)(HKEY, GUID**);
typedef DWORD (WINAPI *PowerSetActiveScheme_t)(HKEY, const GUID*);
typedef DWORD (WINAPI *PowerDuplicateScheme_t)(HKEY, const GUID*,
      GUID**);
typedef DWORD (WINAPI *PowerDeleteScheme_t)(HKEY, const GUID*);
typedef DWORD (WINAPI *PowerWriteACValueIndex_t)(HKEY, const GUID*,
      const GUID*, const GUID*, DWORD);
typedef DWORD (WINAPI *PowerWriteString_t)(HKEY, const GUID*,
      const GUID*, const GUID*, UCHAR*, DWORD);
typedef DWORD (WINAPI *PowerReadDescription_t)(HKEY, const GUID*,
      const GUID*, const GUID*, UCHAR*, DWORD*);

typedef struct
{
   PowerGetActiveScheme_t   get_active;
   PowerSetActiveScheme_t   set_active;
   PowerDuplicateScheme_t   duplicate;
   PowerDeleteScheme_t      remove;
   PowerWriteACValueIndex_t write_ac;
   PowerWriteString_t       write_name;
   PowerWriteString_t       write_desc;
   PowerReadDescription_t   read_desc;
} win32_powrprof_t;

enum win32_power_plan_flags
{
   WIN32_POWER_PLAN_LOADED       = (1 << 0),
   WIN32_POWER_PLAN_APPLIED      = (1 << 1),
   WIN32_POWER_PLAN_RECOVERED    = (1 << 2),
   /* The applied copy keeps the processor out of its idle states */
   WIN32_POWER_PLAN_IDLE_APPLIED = (1 << 3)
};

static win32_powrprof_t win32_powrprof;
static uint8_t win32_power_plan_flags = 0;

/* RetroArch's copy of the active plan.  Its description holds the
 * plan it was copied from, so a run that ended without restoring is
 * undone on the next start. */
static const GUID win32_power_plan_guid =
   { 0x56125c01, 0x3c55, 0x4c9b,
      { 0xab, 0x33, 0x55, 0xf2, 0xdf, 0xe1, 0x34, 0x15 } };
static const GUID win32_power_plan_balanced =
   { 0x381b4222, 0xf694, 0x41f0,
      { 0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e } };
static const GUID win32_power_sub_processor =
   { 0x54533251, 0x82be, 0x4824,
      { 0x96, 0xc1, 0x47, 0xb6, 0x0b, 0x74, 0x0d, 0x00 } };
static const GUID win32_power_perf_check =
   { 0x4d2b0152, 0x7d5c, 0x498b,
      { 0x88, 0xe2, 0x34, 0x34, 0x53, 0x92, 0xa2, 0xc5 } };
static const GUID win32_power_throttle_min =
   { 0x893dee8e, 0x2bef, 0x41e0,
      { 0x89, 0xc6, 0xb5, 0x5d, 0x09, 0x29, 0x96, 0x4c } };
static const GUID win32_power_throttle_max =
   { 0xbc5038f7, 0x23e0, 0x4960,
      { 0x96, 0xda, 0x33, 0xab, 0xaf, 0x59, 0x35, 0xec } };
static const GUID win32_power_parking_min_cores =
   { 0x0cc5b647, 0xc1df, 0x4637,
      { 0x89, 0x1a, 0xde, 0xc3, 0x5c, 0x31, 0x85, 0x83 } };
static const GUID win32_power_perf_epp =
   { 0x36687f9e, 0xe3a5, 0x4dbf,
      { 0xb1, 0xdc, 0x15, 0xeb, 0x38, 0x1c, 0x68, 0x63 } };
static const GUID win32_power_idle_disable =
   { 0x5d76a2ca, 0xe8c0, 0x402f,
      { 0xa1, 0x33, 0x21, 0x58, 0x49, 0x2d, 0x58, 0xad } };
static const GUID win32_power_sub_pciexpress =
   { 0x501a4d13, 0x42af, 0x4429,
      { 0x9f, 0xd1, 0xa8, 0x21, 0x8c, 0x26, 0x8e, 0x20 } };
static const GUID win32_power_aspm =
   { 0xee12f906, 0xd277, 0x404b,
      { 0xb6, 0xda, 0xe5, 0xfa, 0x1a, 0x57, 0x6d, 0xf5 } };
static const GUID win32_power_sub_usb =
   { 0x2a737441, 0x1930, 0x4402,
      { 0x8d, 0x77, 0xb2, 0xbe, 0xbb, 0xa3, 0x08, 0xa3 } };
static const GUID win32_power_usb_suspend =
   { 0x48e6b7a6, 0x50f5, 0x4782,
      { 0xa5, 0xd4, 0x53, 0xbb, 0x8f, 0x07, 0xe2, 0x26 } };
static const GUID win32_power_usb3_lpm =
   { 0xd4e98f31, 0x5ffe, 0x4ce1,
      { 0xbe, 0x31, 0x1b, 0x38, 0xb3, 0x84, 0xc0, 0x09 } };

/* Writes the 36 hex-and-dash characters of a GUID, no braces. */
static void win32_power_guid_to_wstr(const GUID *g, WCHAR *s)
{
   static const char hex[] = "0123456789ABCDEF";
   unsigned char b[16];
   size_t i, j = 0;

   b[0] = (unsigned char)(g->Data1 >> 24);
   b[1] = (unsigned char)(g->Data1 >> 16);
   b[2] = (unsigned char)(g->Data1 >>  8);
   b[3] = (unsigned char)(g->Data1      );
   b[4] = (unsigned char)(g->Data2 >>  8);
   b[5] = (unsigned char)(g->Data2      );
   b[6] = (unsigned char)(g->Data3 >>  8);
   b[7] = (unsigned char)(g->Data3      );
   for (i = 0; i < 8; i++)
      b[8 + i] = g->Data4[i];

   for (i = 0; i < 16; i++)
   {
      if (i == 4 || i == 6 || i == 8 || i == 10)
         s[j++] = L'-';
      s[j++] = (WCHAR)hex[b[i] >> 4];
      s[j++] = (WCHAR)hex[b[i] & 0xF];
   }
   s[j] = 0;
}

static bool win32_power_wstr_to_guid(const WCHAR *s, GUID *g)
{
   unsigned char b[16];
   size_t i, j = 0;

   for (i = 0; i < 16; i++)
   {
      unsigned v = 0;
      size_t k;
      if (i == 4 || i == 6 || i == 8 || i == 10)
      {
         if (s[j++] != L'-')
            return false;
      }
      for (k = 0; k < 2; k++)
      {
         WCHAR c = s[j++];
         v <<= 4;
         if (c >= L'0' && c <= L'9')
            v |= (unsigned)(c - L'0');
         else if (c >= L'A' && c <= L'F')
            v |= (unsigned)(c - L'A' + 10);
         else if (c >= L'a' && c <= L'f')
            v |= (unsigned)(c - L'a' + 10);
         else
            return false;
      }
      b[i] = (unsigned char)v;
   }
   if (s[j] != 0)
      return false;

   g->Data1 = ((unsigned long)b[0] << 24) | ((unsigned long)b[1] << 16)
            | ((unsigned long)b[2] <<  8) |  (unsigned long)b[3];
   g->Data2 = (unsigned short)((b[4] << 8) | b[5]);
   g->Data3 = (unsigned short)((b[6] << 8) | b[7]);
   for (i = 0; i < 8; i++)
      g->Data4[i] = b[8 + i];
   return true;
}

/* powrprof is resolved at runtime; it does not exist before Vista. */
static win32_powrprof_t *win32_powrprof_get(void)
{
   HMODULE lib;
   win32_powrprof_t *p = &win32_powrprof;

   if (win32_power_plan_flags & WIN32_POWER_PLAN_LOADED)
      return p->get_active ? p : NULL;
   win32_power_plan_flags |= WIN32_POWER_PLAN_LOADED;

   if (!(lib = LoadLibraryA("powrprof.dll")))
      return NULL;

   p->get_active = (PowerGetActiveScheme_t)GetProcAddress(lib,
         "PowerGetActiveScheme");
   p->set_active = (PowerSetActiveScheme_t)GetProcAddress(lib,
         "PowerSetActiveScheme");
   p->duplicate  = (PowerDuplicateScheme_t)GetProcAddress(lib,
         "PowerDuplicateScheme");
   p->remove     = (PowerDeleteScheme_t)GetProcAddress(lib,
         "PowerDeleteScheme");
   p->write_ac   = (PowerWriteACValueIndex_t)GetProcAddress(lib,
         "PowerWriteACValueIndex");
   p->write_name = (PowerWriteString_t)GetProcAddress(lib,
         "PowerWriteFriendlyName");
   p->write_desc = (PowerWriteString_t)GetProcAddress(lib,
         "PowerWriteDescription");
   p->read_desc  = (PowerReadDescription_t)GetProcAddress(lib,
         "PowerReadDescription");

   if (     !p->get_active || !p->set_active || !p->duplicate
         || !p->remove     || !p->write_ac   || !p->write_name
         || !p->write_desc || !p->read_desc)
   {
      p->get_active = NULL;
      return NULL;
   }
   return p;
}

/* Whether a run left the copy behind, kept in the registry: read
 * before powrprof is loaded at all, so a start with the setting off
 * and nothing to undo never loads it. */
#define WIN32_POWER_PLAN_KEY   "Software\\libretro\\RetroArch"
#define WIN32_POWER_PLAN_VALUE "LowLatencyPowerPlan"

static bool win32_power_plan_marked(void)
{
   HKEY  key;
   DWORD type = 0, data = 0, size = sizeof(data);
   bool  marked = false;

   if (RegOpenKeyExA(HKEY_CURRENT_USER, WIN32_POWER_PLAN_KEY, 0, KEY_READ,
            &key) != ERROR_SUCCESS)
      return false;
   if (     RegQueryValueExA(key, WIN32_POWER_PLAN_VALUE, NULL, &type,
               (LPBYTE)&data, &size) == ERROR_SUCCESS
         && type == REG_DWORD)
      marked = data != 0;
   RegCloseKey(key);
   return marked;
}

static void win32_power_plan_mark(bool on)
{
   HKEY key;
   if (on)
   {
      DWORD one = 1;
      if (RegCreateKeyExA(HKEY_CURRENT_USER, WIN32_POWER_PLAN_KEY, 0, NULL,
               0, KEY_WRITE, NULL, &key, NULL) != ERROR_SUCCESS)
         return;
      RegSetValueExA(key, WIN32_POWER_PLAN_VALUE, 0, REG_DWORD,
            (const BYTE*)&one, sizeof(one));
   }
   else
   {
      if (RegOpenKeyExA(HKEY_CURRENT_USER, WIN32_POWER_PLAN_KEY, 0,
               KEY_WRITE, &key) != ERROR_SUCCESS)
         return;
      RegDeleteValueA(key, WIN32_POWER_PLAN_VALUE);
   }
   RegCloseKey(key);
}

/* Reactivates the plan RetroArch's copy was made from, if the copy
 * is still active, then deletes the copy. */
static void win32_power_plan_restore(win32_powrprof_t *p)
{
   GUID *active = NULL;

   if (     p->get_active(NULL, &active) == ERROR_SUCCESS
         && active)
   {
      if (!memcmp(active, &win32_power_plan_guid, sizeof(GUID)))
      {
         WCHAR desc[64];
         DWORD size    = sizeof(desc);
         GUID original = win32_power_plan_balanced;

         if (p->read_desc(NULL, &win32_power_plan_guid, NULL, NULL,
                  (UCHAR*)desc, &size) == ERROR_SUCCESS)
         {
            desc[ARRAY_SIZE(desc) - 1] = 0;
            if (!win32_power_wstr_to_guid(desc, &original))
               original = win32_power_plan_balanced;
         }

         if (     p->set_active(NULL, &original) != ERROR_SUCCESS
               && memcmp(&original, &win32_power_plan_balanced,
                  sizeof(GUID)))
            p->set_active(NULL, &win32_power_plan_balanced);
      }
      LocalFree(active);
   }

   p->remove(NULL, &win32_power_plan_guid);
   win32_power_plan_mark(false);
}

/* Activates a copy of the current plan with processor performance
 * re-evaluation at its longest interval.  Minimum and maximum processor
 * state and unparked cores are pinned at 100% - the original may cap
 * the maximum - so there is nothing left for that check to decide.
 * The energy preference favours performance, and PCI Express links,
 * USB ports and USB 3 links are kept out of low-power states they take
 * time to wake from; a system without one of those settings goes without it.  With
 * idle_disable the processor also never enters an idle state.  Only AC
 * values change; on battery the copy behaves like the original. */
static bool win32_power_plan_apply(win32_powrprof_t *p, bool idle_disable)
{
   static const WCHAR name[] = L"RetroArch Low Latency";
   WCHAR desc[37];
   GUID copy     = win32_power_plan_guid;
   GUID *dst     = &copy;
   GUID *active  = NULL;
   bool ok       = false;

   win32_power_plan_restore(p);

   if (     p->get_active(NULL, &active) != ERROR_SUCCESS
         || !active)
      return false;

   win32_power_guid_to_wstr(active, desc);

   if (p->duplicate(NULL, active, &dst) == ERROR_SUCCESS)
   {
      /* A caller-supplied GUID is used as is; should a new one be
       * allocated instead, work on that so nothing writes to a plan
       * that does not exist. */
      if (dst && dst != &copy)
      {
         copy = *dst;
         LocalFree(dst);
      }
      ok =     p->write_name(NULL, &copy, NULL, NULL,
                     (UCHAR*)name, sizeof(name)) == ERROR_SUCCESS
            && p->write_desc(NULL, &copy, NULL, NULL,
                     (UCHAR*)desc, sizeof(desc)) == ERROR_SUCCESS
            && p->write_ac(NULL, &copy, &win32_power_sub_processor,
                     &win32_power_perf_check, 5000) == ERROR_SUCCESS
            && p->write_ac(NULL, &copy, &win32_power_sub_processor,
                     &win32_power_throttle_min, 100) == ERROR_SUCCESS
            && p->write_ac(NULL, &copy, &win32_power_sub_processor,
                     &win32_power_throttle_max, 100) == ERROR_SUCCESS
            && p->write_ac(NULL, &copy, &win32_power_sub_processor,
                     &win32_power_parking_min_cores, 100) == ERROR_SUCCESS;

      if (ok)
      {
         p->write_ac(NULL, &copy, &win32_power_sub_processor,
               &win32_power_perf_epp, 0);
         p->write_ac(NULL, &copy, &win32_power_sub_pciexpress,
               &win32_power_aspm, 0);
         p->write_ac(NULL, &copy, &win32_power_sub_usb,
               &win32_power_usb_suspend, 0);
         p->write_ac(NULL, &copy, &win32_power_sub_usb,
               &win32_power_usb3_lpm, 0);
         if (idle_disable)
            ok = p->write_ac(NULL, &copy, &win32_power_sub_processor,
                     &win32_power_idle_disable, 1) == ERROR_SUCCESS;
      }
      ok = ok && p->set_active(NULL, &copy) == ERROR_SUCCESS;

      if (!ok)
         p->remove(NULL, &copy);
   }

   LocalFree(active);
   return ok;
}

static bool frontend_win32_set_power_plan(bool on, bool idle_disable)
{
   win32_powrprof_t *p;

   if (     on
         && (win32_power_plan_flags & WIN32_POWER_PLAN_APPLIED)
         && idle_disable == !!(win32_power_plan_flags
            & WIN32_POWER_PLAN_IDLE_APPLIED))
      return true;
   if (     !on
         && !(win32_power_plan_flags & WIN32_POWER_PLAN_APPLIED))
   {
      if (win32_power_plan_flags & WIN32_POWER_PLAN_RECOVERED)
         return true;
      /* Nothing a run left behind: nothing to load, either */
      if (!win32_power_plan_marked())
      {
         win32_power_plan_flags |= WIN32_POWER_PLAN_RECOVERED;
         return true;
      }
   }
   if (!(p = win32_powrprof_get()))
      return false;

   win32_power_plan_flags |= WIN32_POWER_PLAN_RECOVERED;
   win32_power_plan_flags &= ~(WIN32_POWER_PLAN_APPLIED
         | WIN32_POWER_PLAN_IDLE_APPLIED);

#ifdef HAVE_THREADS
   thread_elevation_note_power_plan(false, false);
#endif
   if (!on)
   {
      win32_power_plan_restore(p);
      return true;
   }
   if (!win32_power_plan_apply(p, idle_disable))
   {
      RARCH_WARN("[Power] Could not activate the low-latency power plan.\n");
      return false;
   }
   win32_power_plan_flags |= WIN32_POWER_PLAN_APPLIED;
   if (idle_disable)
      win32_power_plan_flags |= WIN32_POWER_PLAN_IDLE_APPLIED;
   win32_power_plan_mark(true);
#ifdef HAVE_THREADS
   thread_elevation_note_power_plan(true, idle_disable);
#endif
   return true;
}

static void frontend_win32_deinit(void *data)
{
   if (win32_power_plan_flags & WIN32_POWER_PLAN_APPLIED)
      frontend_win32_set_power_plan(false, false);
}
#endif

static void frontend_win32_init(void *data)
{
   /* Initializes DPI awareness, accelerator table, and
    * prepares programmatic resources (replaces .rc file). */
   win32_resources_init();
#if defined(_WIN32) && !defined(_XBOX)
   frontend_win32_disable_power_throttling();
#endif
}


#ifdef HAVE_NVDA
/* Runs on each accessibility speak event: binds once, and where there
 * is no NVDA to bind to, PowerShell speaks instead */
static void init_nvda(void)
{
   if (!(g_plat_win32_flags & PLAT_WIN32_FLAG_USE_NVDA) || nvda_bound)
      return;
   if ((nvda_bound = nvda_controller_init()))
      return;
   g_plat_win32_flags &= ~PLAT_WIN32_FLAG_USE_NVDA;
   g_plat_win32_flags |=  PLAT_WIN32_FLAG_USE_POWERSHELL;
}
#endif

enum frontend_powerstate frontend_win32_get_powerstate(int *seconds, int *percent)
{
   SYSTEM_POWER_STATUS status;
   enum frontend_powerstate ret = FRONTEND_POWERSTATE_NONE;

   if (!GetSystemPowerStatus(&status))
      return ret;

   if (status.BatteryFlag == 0xFF)
      ret = FRONTEND_POWERSTATE_NONE;
   else if (status.BatteryFlag & (1 << 7))
      ret = FRONTEND_POWERSTATE_NO_SOURCE;
   else if (status.BatteryFlag & (1 << 3))
      ret = FRONTEND_POWERSTATE_CHARGING;
   else if (status.ACLineStatus == 1)
      ret = FRONTEND_POWERSTATE_CHARGED;
   else
      ret = FRONTEND_POWERSTATE_ON_POWER_SOURCE;

   *percent  = (int)status.BatteryLifePercent;
   *seconds  = (int)status.BatteryLifeTime;

#ifdef _WIN32
   if (*percent == 255)
      *percent = 0;
#endif

   return ret;
}

enum frontend_architecture frontend_win32_get_arch(void)
{
#if defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0500
   /* Windows 2000 and later */
   SYSTEM_INFO si = {{0}};

   GetSystemInfo(&si);

   switch (si.wProcessorArchitecture)
   {
      case PROCESSOR_ARCHITECTURE_AMD64:
         return FRONTEND_ARCH_X86_64;
      case PROCESSOR_ARCHITECTURE_INTEL:
         return FRONTEND_ARCH_X86;
      case PROCESSOR_ARCHITECTURE_ARM:
         return FRONTEND_ARCH_ARM;
      default:
         break;
   }
#endif

   return FRONTEND_ARCH_NONE;
}

static int frontend_win32_parse_drive_list(void *data, bool load_content)
{
#ifdef HAVE_MENU
   menu_rows_t *list = (menu_rows_t*)data;
   enum msg_hash_enums enum_idx = load_content ?
         MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR :
         MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY;
   size_t i          = 0;
   unsigned drives   = GetLogicalDrives();
   char    drive[]   = " :\\";

   for (i = 0; i < 32; i++)
   {
      drive[0] = 'A' + i;
      if (drives & (1 << i))
         menu_entries_append(list,
               drive,
               MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR_STR,
               enum_idx,
               FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
#endif

   return 0;
}

static void frontend_win32_env_get(int *argc, char *argv[],
      void *args, void *params_data)
{
   const char *tmp_dir = getenv("TMP");
   const char *libretro_directory = getenv("LIBRETRO_DIRECTORY");
   const char *libretro_assets_directory = getenv("LIBRETRO_ASSETS_DIRECTORY");
   const char* libretro_autoconfig_directory = getenv("LIBRETRO_AUTOCONFIG_DIRECTORY");
   const char* libretro_cheats_directory = getenv("LIBRETRO_CHEATS_DIRECTORY");
   const char* libretro_database_directory = getenv("LIBRETRO_DATABASE_DIRECTORY");
   const char* libretro_system_directory = getenv("LIBRETRO_SYSTEM_DIRECTORY");
   const char* libretro_video_filter_directory = getenv("LIBRETRO_VIDEO_FILTER_DIRECTORY");
   const char* libretro_video_shader_directory = getenv("LIBRETRO_VIDEO_SHADER_DIRECTORY");
   if (tmp_dir && *tmp_dir)
      fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CACHE],
         tmp_dir, sizeof(g_defaults.dirs[DEFAULT_DIR_CACHE]));

   gfx_set_dwm();

   if (libretro_assets_directory && *libretro_assets_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_ASSETS], libretro_assets_directory,
	      sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   else
       fill_pathname_expand_special(
	   g_defaults.dirs[DEFAULT_DIR_ASSETS],
	   ":\\assets", sizeof(g_defaults.dirs[DEFAULT_DIR_ASSETS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER],
      ":\\filters\\audio", sizeof(g_defaults.dirs[DEFAULT_DIR_AUDIO_FILTER]));
   if (libretro_video_filter_directory && *libretro_video_filter_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
	       libretro_video_filter_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   else
       fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER],
           ":\\filters\\video", sizeof(g_defaults.dirs[DEFAULT_DIR_VIDEO_FILTER]));
   if (libretro_cheats_directory && *libretro_cheats_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_CHEATS],
	       libretro_cheats_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
   else
       fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CHEATS],
           ":\\cheats", sizeof(g_defaults.dirs[DEFAULT_DIR_CHEATS]));
   if (libretro_database_directory && *libretro_database_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_DATABASE],
	       libretro_database_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));
   else
       fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_DATABASE],
           ":\\database\\rdb", sizeof(g_defaults.dirs[DEFAULT_DIR_DATABASE]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_PLAYLIST],
      ":\\playlists", sizeof(g_defaults.dirs[DEFAULT_DIR_PLAYLIST]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG],
      ":\\config\\record", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT],
      ":\\recordings", sizeof(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG],
      ":\\config", sizeof(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_REMAP],
      ":\\config\\remaps", sizeof(g_defaults.dirs[DEFAULT_DIR_REMAP]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_WALLPAPERS],
      ":\\assets\\wallpapers", sizeof(g_defaults.dirs[DEFAULT_DIR_WALLPAPERS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS],
      ":\\thumbnails", sizeof(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_OVERLAY],
      ":\\overlays", sizeof(g_defaults.dirs[DEFAULT_DIR_OVERLAY]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY],
      ":\\overlays\\keyboards", sizeof(g_defaults.dirs[DEFAULT_DIR_OSK_OVERLAY]));
   if (libretro_directory && *libretro_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_CORE], libretro_directory,
            sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));
   else
      fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CORE],
            ":\\cores", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE]));
   if (libretro_directory && *libretro_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_CORE_INFO], libretro_directory,
            sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
   else
       fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CORE_INFO],
           ":\\info", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_INFO]));
   if (libretro_autoconfig_directory && *libretro_autoconfig_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG],
	      libretro_autoconfig_directory,
	      sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]));
   else
       fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG],
             ":\\autoconfig", sizeof(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG]));
   if (libretro_video_filter_directory && *libretro_video_filter_directory)
      strlcpy(g_defaults.dirs[DEFAULT_DIR_SHADER],
	      libretro_video_shader_directory,
	      sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));
   else
       fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SHADER],
             ":\\shaders", sizeof(g_defaults.dirs[DEFAULT_DIR_SHADER]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS],
      ":\\downloads", sizeof(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT],
      ":\\screenshots", sizeof(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SRAM],
      ":\\saves", sizeof(g_defaults.dirs[DEFAULT_DIR_SRAM]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SAVESTATE],
      ":\\states", sizeof(g_defaults.dirs[DEFAULT_DIR_SAVESTATE]));
   if (libretro_system_directory && *libretro_system_directory)
       strlcpy(g_defaults.dirs[DEFAULT_DIR_SYSTEM],
	       libretro_system_directory,
	       sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));
   else
       fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_SYSTEM],
             ":\\system", sizeof(g_defaults.dirs[DEFAULT_DIR_SYSTEM]));
   fill_pathname_expand_special(g_defaults.dirs[DEFAULT_DIR_LOGS],
      ":\\logs", sizeof(g_defaults.dirs[DEFAULT_DIR_LOGS]));

#ifndef IS_SALAMANDER
   dir_check_defaults("custom.ini");
#endif
}

/* Not in older SDKs */
#define RARCH_QUICK_EDIT_MODE 0x0040
#define RARCH_EXTENDED_FLAGS  0x0080

#define RARCH_ATTACH_PARENT_PROCESS ((DWORD)-1)

typedef HWND (WINAPI *get_console_window_t)(void);
/* Windows XP on; an SDK targeting older Windows does not declare it */
typedef BOOL (WINAPI *attach_console_t)(DWORD);

static void frontend_win32_attach_console(void)
{
#ifdef _WIN32
#ifdef _WIN32_WINNT_WINXP
   /* MSys will start the process with FILE_TYPE_PIPE connected.
    * cmd will start the process with FILE_TYPE_UNKNOWN connected
    *   (since this is subsystem windows application
    * ... UNLESS stdout/stderr were redirected (then FILE_TYPE_DISK
    * will be connected most likely)
    * Explorer will start the process with NOTHING connected.
    *
    * Now, let's not reconnect anything that's already connected.
    * If any are disconnected, open a console, and connect to them.
    * In case we're launched from msys or cmd, try attaching to the
    * parent process console first.
    *
    * Take care to leave a record of what we did, so we can
    * undo it precisely.
    */

   bool need_stdout = (GetFileType(GetStdHandle(STD_OUTPUT_HANDLE))
         == FILE_TYPE_UNKNOWN);
   bool need_stderr = (GetFileType(GetStdHandle(STD_ERROR_HANDLE))
         == FILE_TYPE_UNKNOWN);

   if (config_get_ptr()->bools.log_to_file)
      return;

   if (need_stdout || need_stderr)
   {
      HWND fg = GetForegroundWindow();
      HMODULE kernel32 = GetModuleHandleA("kernel32.dll");
      attach_console_t attach = kernel32
         ? (attach_console_t)GetProcAddress(kernel32, "AttachConsole")
         : NULL;
      if (     !(attach && attach(RARCH_ATTACH_PARENT_PROCESS))
            && AllocConsole())
      {
         /* A selection in the window would block every log write */
         DWORD mode, pid = 0;
         get_console_window_t get_window = kernel32
            ? (get_console_window_t)GetProcAddress(kernel32,
                  "GetConsoleWindow")
            : NULL;
         HWND con = get_window ? get_window() : NULL;
         HANDLE in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE,
               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
               0, NULL);
         if (in != INVALID_HANDLE_VALUE)
         {
            if (GetConsoleMode(in, &mode))
               SetConsoleMode(in, (mode & ~RARCH_QUICK_EDIT_MODE)
                     | RARCH_EXTENDED_FLAGS);
            CloseHandle(in);
         }

         /* Behind the other windows, the focus back on ours */
         if (con)
            SetWindowPos(con, HWND_BOTTOM, 0, 0, 0, 0,
                  SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
         if (fg)
            GetWindowThreadProcessId(fg, &pid);
         if (pid == GetCurrentProcessId())
            SetForegroundWindow(fg);
      }

      SetConsoleTitle("Log Console");

      if (need_stdout && freopen("CONOUT$", "w", stdout))
         g_plat_win32_flags |= PLAT_WIN32_FLAG_CONSOLE_HAS_STDOUT;
      if (need_stderr && freopen("CONOUT$", "w", stderr))
         g_plat_win32_flags |= PLAT_WIN32_FLAG_CONSOLE_HAS_STDERR;

      g_plat_win32_flags |= PLAT_WIN32_FLAG_CONSOLE_NEEDS_FREE;
   }
#endif
#endif
}

static void frontend_win32_detach_console(void)
{
#if defined(_WIN32) && !defined(_XBOX)
#ifdef _WIN32_WINNT_WINXP
   if (g_plat_win32_flags & PLAT_WIN32_FLAG_CONSOLE_NEEDS_FREE)
   {
      /* Since Windows 8 a console's handles are real handles, and
       * FreeConsole() closes none of them: the C streams that
       * attach_console() opened on CONOUT$ and the standard handles
       * AllocConsole() gave the process all still refer to the
       * console afterwards, and its window stays up for as long as
       * they do - turning logging off left the log window open. So
       * they are let go of first. The streams go to NUL rather than
       * being closed: the log writes to stderr, and must have
       * somewhere to write until logging is turned on again. */
      static const DWORD ids[3] = {
         STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE };
      unsigned i;

      if (g_plat_win32_flags & PLAT_WIN32_FLAG_CONSOLE_HAS_STDOUT)
         freopen("NUL", "w", stdout);
      if (g_plat_win32_flags & PLAT_WIN32_FLAG_CONSOLE_HAS_STDERR)
         freopen("NUL", "w", stderr);
      for (i = 0; i < 3; i++)
      {
         DWORD mode;
         HANDLE h = GetStdHandle(ids[i]);
         /* only a handle that is a console's */
         if (     h && h != INVALID_HANDLE_VALUE
               && GetConsoleMode(h, &mode))
         {
            SetStdHandle(ids[i], NULL);
            CloseHandle(h);
         }
      }
      FreeConsole();
      g_plat_win32_flags &= ~(  PLAT_WIN32_FLAG_CONSOLE_NEEDS_FREE
                              | PLAT_WIN32_FLAG_CONSOLE_HAS_STDOUT
                              | PLAT_WIN32_FLAG_CONSOLE_HAS_STDERR);
   }
#endif
#endif
}

static const char* frontend_win32_get_cpu_model_name(void)
{
   /* The CPU does not change: read once, then lent to every caller */
   if (!win32_cpu_model_name[0])
      cpu_features_get_model_name(win32_cpu_model_name,
            sizeof(win32_cpu_model_name));
   return win32_cpu_model_name;
}

enum retro_language frontend_win32_get_user_language(void)
{
   enum retro_language lang = RETRO_LANGUAGE_ENGLISH;
#if defined(HAVE_LANGEXTRA) && !defined(_XBOX)
#if (defined(_WIN32_WINNT) && _WIN32_WINNT >= 0x0500) || !defined(_MSC_VER)
   LANGID langid = GetUserDefaultUILanguage();
   lang = win32_get_retro_lang_from_langid(langid);
#endif
#endif
   return lang;
}

#if defined(_WIN32) && !defined(_XBOX)
enum frontend_fork win32_fork_mode;

static void frontend_win32_respawn(char *s, size_t len, char *args)
{
   STARTUPINFO si;
   PROCESS_INFORMATION pi;
   char executable_path[PATH_MAX_LENGTH] = {0};

   if (win32_fork_mode != FRONTEND_FORK_RESTART)
      return;

   GetModuleFileName(NULL, executable_path, PATH_MAX_LENGTH);
   path_set(RARCH_PATH_CORE, executable_path);

   si.cb              = sizeof(si);
   si.lpReserved      = NULL;
   si.lpDesktop       = NULL;
   si.lpTitle         = NULL;
   si.dwX             = 0;
   si.dwY             = 0;
   si.dwXSize         = 0;
   si.dwYSize         = 0;
   si.dwXCountChars   = 0;
   si.dwYCountChars   = 0;
   si.dwFillAttribute = 0;
   si.dwFlags         = 0;
   si.wShowWindow     = 0;
   si.cbReserved2     = 0;
   si.lpReserved2     = NULL;
   si.hStdInput       = NULL;
   si.hStdOutput      = NULL;
   si.hStdError       = NULL;

   if (!CreateProcess(executable_path, GetCommandLine(),
         NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
      RARCH_ERR("Failed to restart RetroArch.\n");
}

static bool frontend_win32_set_fork(enum frontend_fork fork_mode)
{
   switch (fork_mode)
   {
      case FRONTEND_FORK_CORE:
         break;
      case FRONTEND_FORK_CORE_WITH_ARGS:
         break;
      case FRONTEND_FORK_RESTART:
         command_event(CMD_EVENT_QUIT, NULL);
         break;
      case FRONTEND_FORK_NONE:
      default:
         break;
   }
   win32_fork_mode = fork_mode;
   return true;
}
#endif

#if defined(_WIN32) && !defined(_XBOX)
static const char *accessibility_win_language_code(const char* language)
{
   if (string_is_equal(language,"en"))
      return "Microsoft David Desktop";
   else if (string_is_equal(language,"it"))
      return "Microsoft Cosimo Desktop";
   else if (string_is_equal(language,"sv"))
      return "Microsoft Bengt Desktop";
   else if (string_is_equal(language,"fr"))
      return "Microsoft Paul Desktop";
   else if (string_is_equal(language,"de"))
      return "Microsoft Stefan Desktop";
   else if (string_is_equal(language,"he"))
      return "Microsoft Asaf Desktop";
   else if (string_is_equal(language,"id"))
      return "Microsoft Andika Desktop";
   else if (string_is_equal(language,"es"))
      return "Microsoft Pablo Desktop";
   else if (string_is_equal(language,"nl"))
      return "Microsoft Frank Desktop";
   else if (string_is_equal(language,"ro"))
      return "Microsoft Andrei Desktop";
   else if (string_is_equal(language,"pt_pt"))
      return "Microsoft Helia Desktop";
   else if (string_is_equal(language,"pt_bt") || string_is_equal(language,"pt"))
      return "Microsoft Daniel Desktop";
   else if (string_is_equal(language,"th"))
      return "Microsoft Pattara Desktop";
   else if (string_is_equal(language,"ja"))
      return "Microsoft Ichiro Desktop";
   else if (string_is_equal(language,"sk"))
      return "Microsoft Filip Desktop";
   else if (string_is_equal(language,"hi"))
      return "Microsoft Hemant Desktop";
   else if (string_is_equal(language,"ar"))
      return "Microsoft Naayf Desktop";
   else if (string_is_equal(language,"hu"))
      return "Microsoft Szabolcs Desktop";
   else if (string_is_equal(language, "zh_tw")
            || string_is_equal(language,"zh-TW")
            || string_is_equal(language,"zh"))
      return "Microsoft Zhiwei Desktop";
   else if (string_is_equal(language,"el"))
      return "Microsoft Stefanos Desktop";
   else if (string_is_equal(language,"ru"))
      return "Microsoft Pavel Desktop";
   else if (string_is_equal(language,"no") || string_is_equal(language,"nb"))
      return "Microsoft Jon Desktop";
   else if (string_is_equal(language,"da"))
      return "Microsoft Helle Desktop";
   else if (string_is_equal(language,"fi"))
      return "Microsoft Heidi Desktop";
   else if (string_is_equal(language,"zh_hk"))
      return "Microsoft Danny Desktop";
   else if (string_is_equal(language,"zh_cn") || string_is_equal(language,"zh-CN"))
      return "Microsoft Kangkang Desktop";
   else if (string_is_equal(language,"tr"))
      return "Microsoft Tolga Desktop";
   else if (string_is_equal(language,"ko"))
      return "Microsoft Heami Desktop";
   else if (string_is_equal(language,"pl"))
      return "Microsoft Adam Desktop";
   else if (string_is_equal(language,"cs"))
      return "Microsoft Jakub Desktop";
   else if (string_is_equal(language,"vi"))
      return "Microsoft An Desktop";
   else if (string_is_equal(language,"hr"))
      return "Microsoft Matej Desktop";
   else if (string_is_equal(language,"bg"))
      return "Microsoft Ivan Desktop";
   else if (string_is_equal(language,"ms"))
      return "Microsoft Rizwan Desktop";
   else if (string_is_equal(language,"sl"))
      return "Microsoft Lado Desktop";
   else if (string_is_equal(language,"ta"))
      return "Microsoft Valluvar Desktop";
   else if (string_is_equal(language,"en_gb"))
      return "Microsoft George Desktop";
   else if (string_is_equal(language,"ca") || string_is_equal(language,"ca_ES@valencia"))
      return "Microsoft Herena Desktop";
   return "";
}

static void terminate_win32_process(PROCESS_INFORMATION pi)
{
   TerminateProcess(pi.hProcess,0);
   CloseHandle(pi.hProcess);
   CloseHandle(pi.hThread);
}

static PROCESS_INFORMATION g_pi;

static bool create_win32_process(char* cmd, const char * input)
{
   STARTUPINFO si;
   HANDLE rd = NULL;
   bool ret  = false;
   si.cb              = sizeof(si);
   si.lpReserved      = NULL;
   si.lpDesktop       = NULL;
   si.lpTitle         = NULL;
   si.dwX             = 0;
   si.dwY             = 0;
   si.dwXSize         = 0;
   si.dwYSize         = 0;
   si.dwXCountChars   = 0;
   si.dwYCountChars   = 0;
   si.dwFillAttribute = 0;
   si.dwFlags         = 0;
   si.wShowWindow     = 0;
   si.cbReserved2     = 0;
   si.lpReserved2     = NULL;
   si.hStdInput       = NULL;
   si.hStdOutput      = NULL;
   si.hStdError       = NULL;

   if (input)
   {
      DWORD dummy;
      HANDLE wr;
      size_t input_len = strlen(input);
      if (!CreatePipe(&rd, &wr, NULL, (DWORD)input_len))
         return false;

      SetHandleInformation(rd, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

      WriteFile(wr, input, (DWORD)input_len, &dummy, NULL);
      CloseHandle(wr);

      si.dwFlags    |= STARTF_USESTDHANDLES;
      si.hStdInput   = rd;
      si.hStdOutput  = GetStdHandle(STD_OUTPUT_HANDLE);
      si.hStdError   = GetStdHandle(STD_ERROR_HANDLE);
   }

   ret = CreateProcess(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW,
                      NULL, NULL, &si, &g_pi);
   if (rd)
      CloseHandle(rd);
   return ret;
}

static bool is_narrator_running_windows(void)
{
   DWORD status = 0;
#ifdef HAVE_NVDA
   init_nvda();
#endif

   if (g_plat_win32_flags & PLAT_WIN32_FLAG_USE_POWERSHELL)
   {
      if (!(g_plat_win32_flags & PLAT_WIN32_FLAG_PROCESS_INSTANCE_SET))
         return false;
      if (GetExitCodeProcess(g_pi.hProcess, &status))
         if (status == STILL_ACTIVE)
            return true;
      return false;
   }
#ifdef HAVE_NVDA
   else if (g_plat_win32_flags & PLAT_WIN32_FLAG_USE_NVDA)
   {
      if (nvda_controller_test_if_running() != 0)
      {
         /* The running nvda service wasn't found, so revert
            back to the powershell method
         */
         RARCH_ERR("Error communicating with NVDA.\n");
         g_plat_win32_flags |=  PLAT_WIN32_FLAG_USE_POWERSHELL;
         g_plat_win32_flags &= ~PLAT_WIN32_FLAG_USE_NVDA;
         return false;
      }
      return false;
   }
#endif
#ifdef HAVE_SAPI
   else
   {
      if (voice_ptr)
      {
         SPVOICESTATUS status_ptr;
         ISpVoice_GetStatus(voice_ptr, &status_ptr, NULL);
         if (status_ptr.dwRunningState == SPRS_IS_SPEAKING)
            return true;
      }
   }
#endif
   return false;
}

static bool accessibility_speak_windows(int speed,
      const char* speak_text, int priority)
{
   char cmd[512];
   const char *voice      = get_user_language_iso639_1(true);
   const char *language   = accessibility_win_language_code(voice);
   const char *speeds[10] = {"-10", "-7.5", "-5", "-2.5", "0", "2", "4", "6", "8", "10"};
   if (speed < 1)
      speed               = 1;
   else if (speed > 10)
      speed               = 10;

   if (priority < 10)
   {
      if (is_narrator_running_windows())
         return true;
   }
#ifdef HAVE_NVDA
   init_nvda();
#endif

   if (g_plat_win32_flags & PLAT_WIN32_FLAG_USE_POWERSHELL)
   {
      const char *template_lang = "powershell.exe -NoProfile -WindowStyle Hidden -Command \"Add-Type -AssemblyName System.Speech; $synth = New-Object System.Speech.Synthesis.SpeechSynthesizer; try { $synth.SelectVoice(\\\"%s\\\") } catch { }; $synth.Rate = %s; $synth.Speak($input);\"";
      const char *template_nolang = "powershell.exe -NoProfile -WindowStyle Hidden -Command \"Add-Type -AssemblyName System.Speech; $synth = New-Object System.Speech.Synthesis.SpeechSynthesizer; $synth.Rate = %s; $synth.Speak($input);\"";
      if (language && language[0] != '\0')
         snprintf(cmd, sizeof(cmd), template_lang, language, speeds[speed-1]);
      else
         snprintf(cmd, sizeof(cmd), template_nolang, speeds[speed-1]);
      if (g_plat_win32_flags & PLAT_WIN32_FLAG_PROCESS_INSTANCE_SET)
         terminate_win32_process(g_pi);
      if (create_win32_process(cmd, speak_text))
         g_plat_win32_flags |=  PLAT_WIN32_FLAG_PROCESS_INSTANCE_SET;
      else
         g_plat_win32_flags &= ~PLAT_WIN32_FLAG_PROCESS_INSTANCE_SET;
   }
#ifdef HAVE_NVDA
   else if (g_plat_win32_flags & PLAT_WIN32_FLAG_USE_NVDA)
   {
      wchar_t speech_buf[256];
      wchar_t *wc = utf8_to_utf16_string_buf_or_alloc(speak_text, speech_buf, ARRAY_SIZE(speech_buf));

      if (!wc || nvda_controller_test_if_running() != 0)
      {
         RARCH_ERR("Error communicating with NVDA.\n");
         /* Fallback on powershell immediately and retry */
         g_plat_win32_flags &= ~PLAT_WIN32_FLAG_USE_NVDA;
         g_plat_win32_flags |= PLAT_WIN32_FLAG_USE_POWERSHELL;
         if (wc != speech_buf)
            free(wc);
         return accessibility_speak_windows(speed, speak_text, priority);
      }

      nvda_controller_cancel_speech();

      if (g_plat_win32_flags & PLAT_WIN32_FLAG_USE_NVDA_BRAILLE)
         nvda_controller_braille_message(wc);
      else
         nvda_controller_speak_text(wc);
      if (wc != speech_buf)
         free(wc);
   }
#endif
#ifdef HAVE_SAPI
   else
   {
      HRESULT hr;
      /* stop the old voice if running */
      if (voice_ptr)
      {
         CoUninitialize();
         ISpVoice_Release(voice_ptr);
      }
      voice_ptr = NULL;

      /* Play the new voice */
      if (FAILED(CoInitialize(NULL)))
         return NULL;

      hr = CoCreateInstance(&CLSID_SpVoice, NULL,
            CLSCTX_ALL, &IID_ISpVoice, (void **)&voice_ptr);

      if (SUCCEEDED(hr))
      {
         wchar_t speech_buf[256];
         wchar_t *wc = utf8_to_utf16_string_buf_or_alloc(speak_text, speech_buf, ARRAY_SIZE(speech_buf));
         if (!wc)
            return false;
         hr = ISpVoice_Speak(voice_ptr, wc, SPF_ASYNC /*SVSFlagsAsync*/, NULL);
         if (wc != speech_buf)
            free(wc);
      }
   }
#endif

   return true;
}
#endif

static enum rarch_display_type frontend_win32_get_display_type(void)
{
   return RARCH_DISPLAY_WIN32;
}

#ifdef HAVE_DYNAMIC
static const char *frontend_win32_core_name(bool salamander)
{
   return salamander ? NULL : "dll";
}
#endif

frontend_ctx_driver_t frontend_ctx_win32 = {
   frontend_win32_env_get,         /* env_get   */
   frontend_win32_init,            /* init      */
#if defined(_WIN32) && !defined(_XBOX)
   frontend_win32_deinit,          /* deinit    */
#else
   NULL,                           /* deinit    */
#endif
#if defined(_WIN32) && !defined(_XBOX)
   frontend_win32_respawn,         /* exitspawn */
#else
   NULL,                           /* exitspawn */
#endif
   NULL,                           /* process_args */
   NULL,                           /* exec */
#if defined(_WIN32) && !defined(_XBOX)
   frontend_win32_set_fork,        /* set_fork */
#else
   NULL,                           /* set_fork */
#endif
   NULL,                           /* shutdown                  */
   NULL,                           /* get_name                  */
   frontend_win32_get_os,
   NULL,                           /* content_loaded            */
   frontend_win32_get_arch,        /* get_architecture          */
   frontend_win32_get_powerstate,
   frontend_win32_parse_drive_list,
   NULL,                            /* install_signal_handler   */
   NULL,                            /* get_sighandler_state     */
   NULL,                            /* set_sighandler_state     */
   NULL,                            /* destroy_sighandler_state */
   frontend_win32_attach_console,   /* attach_console           */
   frontend_win32_detach_console,   /* detach_console           */
   NULL,                            /* get_lakka_version        */
   NULL,                            /* set_screen_brightness    */
   NULL,                            /* set_sustained_performance_mode */
   frontend_win32_get_cpu_model_name,
   frontend_win32_get_user_language,
#if defined(_WIN32) && !defined(_XBOX)
   is_narrator_running_windows,     /* is_narrator_running */
   accessibility_speak_windows,     /* accessibility_speak */
#else
   NULL,                            /* is_narrator_running */
   NULL,                            /* accessibility_speak */
#endif
   NULL,                            /* set_gamemode        */
   frontend_win32_get_display_type,
   "win32",                         /* ident               */
   NULL,                            /* get_video_driver    */
   NULL,                            /* root_in_drive_list  */
#if defined(_WIN32) && !defined(_XBOX)
   frontend_win32_set_power_plan,    /* set_power_plan      */
#else
   NULL,                             /* set_power_plan      */
#endif
#ifdef HAVE_DYNAMIC
   frontend_win32_core_name
#endif
};

#if !defined(_XBOX) && !defined(__WINRT__)
#if defined(HAVE_COMPRESSION) && !defined(LEGACY_WIN32)
/* The returned string borrows query_buffer until the next process query. */
static WCHAR *frontend_win32_process_text(frontend_win32_process_query_t query,
      HANDLE process, ULONG kind, void *query_buffer, ULONG capacity)
{
   frontend_win32_process_string_t *value =
      (frontend_win32_process_string_t*)query_buffer;
   uintptr_t start = (uintptr_t)query_buffer;
   uintptr_t end = start + capacity;
   uintptr_t text;
   if (query(process, kind, query_buffer, capacity, NULL) < 0)
      return NULL;
   text = (uintptr_t)value->text;
   if (text < start + sizeof(*value) || text > end - sizeof(WCHAR)
         || value->length % sizeof(WCHAR)
         || value->length > end - text - sizeof(WCHAR))
      return NULL;
   value->text[value->length / sizeof(WCHAR)] = 0;
   return value->text;
}

struct winrar_member_query
{
   const char *archive;
   const char *basename;
   size_t archive_len;
   char *result;
   bool matched;
};

static void frontend_win32_match_member(const char *name, void *ctx)
{
   struct winrar_member_query *query = (struct winrar_member_query*)ctx;
   size_t len;
   if (!string_is_equal(path_basename(name), query->basename))
      return;
   if (query->matched)
   {
      free(query->result);
      query->result = NULL;
      return;
   }
   query->matched = true;
   len = strlen(name);
   if (len <= PATH_MAX_LENGTH - 2 - query->archive_len)
   {
      size_t size = query->archive_len + len + 2;
      if ((query->result = (char*)malloc(size)))
         fill_pathname_join_delim(query->result, query->archive, name, '#', size);
   }
}

static char *frontend_win32_winrar_member(const char *archive, const char *image)
{
   struct winrar_member_query query = {0};
   query.archive_len = strlen(archive);
   if (query.archive_len > PATH_MAX_LENGTH - 2)
      return NULL;
   query.archive = archive;
   query.basename = path_basename(image);
   if (file_archive_visit_names(archive, frontend_win32_match_member, &query))
      return query.result;
   free(query.result);
   return NULL;
}

/* WinRAR passes one extracted file. Its temporary directory identifies the
 * source process; recover the archive only during argument conversion at startup. */
static char *frontend_win32_winrar_image(const char *image)
{
   const char *component;
   char *tail;
   unsigned long pid;
   HANDLE process;
   HMODULE ntdll;
   frontend_win32_process_query_t query;
   void *query_buffer;
   WCHAR *value;
   LPWSTR *arguments = NULL;
   char *result = NULL;
   int count = 0;
   int i;
   if (path_is_media_type(image) != RARCH_CONTENT_IMAGE)
      return NULL;
   component = strstr(image, "Rar$DIa");
   if (!component || component == image
         || (component[-1] != '\\' && component[-1] != '/'))
      return NULL;
   if (component[7] < '1' || component[7] > '9')
      return NULL;
   pid = strtoul(component + 7, &tail, 10);
   if (!pid || tail == component + 7 || *tail++ != '.')
      return NULL;
   if (*tail < '0' || *tail > '9')
      return NULL;
   while (*tail >= '0' && *tail <= '9')
      tail++;
   if (strncmp(tail, ".rartemp", 8)
         || (tail[8] != '\\' && tail[8] != '/'))
      return NULL;
   ntdll = GetModuleHandleA("ntdll.dll");
   query = ntdll ? (frontend_win32_process_query_t)
      GetProcAddress(ntdll, "NtQueryInformationProcess") : NULL;
   if (!query)
      return NULL;
   process = OpenProcess(0x1000 /* PROCESS_QUERY_LIMITED_INFORMATION */, FALSE, (DWORD)pid);
   if (!process)
      return NULL;
   query_buffer = malloc(65536 + sizeof(frontend_win32_process_string_t));
   if (!query_buffer)
   {
      CloseHandle(process);
      return NULL;
   }
   value = frontend_win32_process_text(query, process, 27, query_buffer, 65536);
   if (value)
   {
      WCHAR *name = wcsrchr(value, L'\\');
      if (name && !lstrcmpiW(name + 1, L"WinRAR.exe"))
      {
         value = frontend_win32_process_text(query, process, 60, query_buffer, 65536);
         if (value)
            arguments = CommandLineToArgvW(value, &count);
      }
   }
   CloseHandle(process);
   free(query_buffer);
   for (i = 1; arguments && i < count; i++)
   {
      char buf[MAX_PATH];
      char *archive = utf16_to_utf8_string_buf_or_alloc(arguments[i], buf, sizeof(buf));
      const char *ext = archive ? path_get_extension(archive) : NULL;
      if (ext && (string_is_equal_noncase(ext, "zip")
               || (string_is_equal_noncase(ext, "rar")
                  && file_archive_get_rar_file_backend()))
            && path_is_valid(archive))
         result = frontend_win32_winrar_member(archive, image);
      if (archive != buf)
         free(archive);
      if (result)
         break;
   }
   if (arguments)
      LocalFree(arguments);
   return result;
}
#endif

int frontend_win32_main(int argc, char *argv[],
      int (*entry)(int, char *[], void *))
{
   char scratch[2048];
   char *next = scratch;
   size_t remaining = sizeof(scratch);
   char **utf8_argv;
   int i;
   int result = 1;
#if !defined(LEGACY_WIN32)
   LPWSTR *wide_argv = NULL;
#ifdef LEGACY_WIN32_RUNTIME
   if (!win32_needs_local_encoding())
#endif
   {
      wide_argv = CommandLineToArgvW(GetCommandLineW(), &argc);
      if (!wide_argv)
         return 1;
   }
#endif
   utf8_argv = (char**)calloc((size_t)argc + 1, 2 * sizeof(*utf8_argv));
   if (utf8_argv)
   {
      /* entry may reorder argv. Keep ownership separate from its pointers. */
      char **owned = utf8_argv + (size_t)argc + 1;
      for (i = 0; i < argc; i++)
      {
         char *arg;
#if !defined(LEGACY_WIN32)
         if (wide_argv && *wide_argv[i])
            arg = utf16_to_utf8_string_buf_or_alloc(wide_argv[i], next, remaining);
         else if (!wide_argv && *argv[i])
#else
         if (*argv[i])
#endif
            arg = local_to_utf8_string_buf_or_alloc(argv[i], next, remaining);
         else if (remaining)
         {
            arg  = next;
            *arg = '\0';
         }
         else
            arg = (char*)calloc(1, 1);
         if (!arg)
            break;
         if (arg == next)
         {
            size_t used = strlen(arg) + 1;
            next      += used;
            remaining -= used;
         }
         else
            owned[i] = arg;
         utf8_argv[i] = arg;
#if defined(HAVE_COMPRESSION) && !defined(LEGACY_WIN32)
         if (i > 0)
         {
            char *member = frontend_win32_winrar_image(utf8_argv[i]);
            if (member)
            {
               free(owned[i]);
               owned[i] = member;
               utf8_argv[i] = member;
            }
         }
#endif
      }
      if (i == argc)
         result = entry(argc, utf8_argv, NULL);
      for (i = 0; i < argc; i++)
         free(owned[i]);
      free(utf8_argv);
   }
#if !defined(LEGACY_WIN32)
   if (wide_argv)
      LocalFree(wide_argv);
#endif
   return result;
}
#endif

/* Windows GUI-subsystem entry point.
 *
 * RetroArch links as a GUI-subsystem app (-mwindows) so no console
 * window appears. The C runtime startup that this pulls in calls
 * WinMain rather than main on some toolchains (notably MSYS2's
 * mingw-w64, via crtexewin.o). RetroArch's actual entry is main()
 * (in retroarch.c, or ui_qt.cpp for Qt builds); that WinMain used to
 * be supplied by SDL's shim library (libSDL2main), but RetroArch now
 * sets SDL_MAIN_HANDLED and does not link -lSDL*main, so we provide
 * the one-line bridge ourselves here.
 *
 * This lives in platform_win32.c because it is compiled exactly once
 * for every Win32 desktop build regardless of which file owns main()
 * and regardless of whether SDL is enabled. main() always has C
 * linkage (the language gives it that specially), so no extern "C"
 * dance is needed even under CXX_BUILD. */
#if !defined(_XBOX) && !defined(__WINRT__)
#include <stdlib.h> /* __argc, __argv */

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,
      LPSTR lpCmdLine, int nShowCmd)
{
   int main(int argc, char *argv[]);
   (void)hInstance;
   (void)hPrevInstance;
   (void)lpCmdLine;
   (void)nShowCmd;
   return main(__argc, __argv);
}
#endif
