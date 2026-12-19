/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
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

#include <memory/mem_stats.h>
#include <stdio.h>
#include <string.h>

#include <compat/strl.h>
#include <string/stdstring.h>
#include <retro_miscellaneous.h>
#include <libretro.h>

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#if defined(_3DS)
#include <3ds.h>
#endif

#include "frontend_driver.h"
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

#ifndef __WINRT__
#if defined(WINAPI_FAMILY) && WINAPI_FAMILY == WINAPI_FAMILY_PHONE_APP
#define __WINRT__
#endif
#endif

static frontend_ctx_driver_t frontend_ctx_null = {
   NULL,                         /* environment_get */
   NULL,                         /* init */
   NULL,                         /* deinit */
   NULL,                         /* exitspawn */
   NULL,                         /* process_args */
   NULL,                         /* exec */
   NULL,                         /* set_fork */
   NULL,                         /* shutdown */
   NULL,                         /* get_name */
   NULL,                         /* get_os */
   NULL,                         /* load_content */
   NULL,                         /* get_architecture */
   NULL,                         /* get_powerstate */
   NULL,                         /* parse_drive_list */
   NULL,                         /* install_signal_handler */
   NULL,                         /* get_sighandler_state */
   NULL,                         /* set_sighandler_state */
   NULL,                         /* destroy_sighandler_state */
   NULL,                         /* attach_console */
   NULL,                         /* detach_console */
   NULL,                         /* get_lakka_version */
   NULL,                         /* set_screen_brightness */
   NULL,                         /* set_sustained_performance_mode */
   NULL,                         /* get_cpu_model_name */
   NULL,                         /* get_user_language */
   NULL,                         /* is_narrator_running */
   NULL,                         /* accessibility_speak */
   NULL,                         /* set_gamemode */
   NULL,                         /* get_display_type */
   "null",
   NULL,                         /* get_video_driver */
};

static frontend_ctx_driver_t *frontend_ctx_drivers[] = {
#if defined(__EMSCRIPTEN__)
   &frontend_ctx_emscripten,
#endif
#if defined(__PS3__)
   &frontend_ctx_ps3,
#endif
#if defined(_XBOX)
   &frontend_ctx_xdk,
#endif
#if defined(GEKKO)
   &frontend_ctx_gx,
#endif
#if defined(WIIU)
   &frontend_ctx_wiiu,
#endif
#if defined(__QNX__)
   &frontend_ctx_qnx,
#endif
#if defined(__APPLE__) && defined(__MACH__)
   &frontend_ctx_darwin,
#endif
#if defined(__linux__) || (defined(BSD) && !defined(__MACH__))
   &frontend_ctx_unix,
#endif
#if defined(PSP) || defined(VITA)
   &frontend_ctx_psp,
#endif
#if defined(PS2)
   &frontend_ctx_ps2,
#endif
#if defined(_3DS)
   &frontend_ctx_ctr,
#endif
#if defined(SWITCH)
   &frontend_ctx_switch,
#endif
#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
   &frontend_ctx_win32,
#endif
#if defined(__WINRT__)
   &frontend_ctx_uwp,
#endif
#ifdef XENON
   &frontend_ctx_xenon,
#endif
#ifdef DJGPP
   &frontend_ctx_dos,
#endif
#if defined(ORBIS)
   &frontend_ctx_orbis,
#endif
   &frontend_ctx_null,
   NULL
};

static frontend_state_t frontend_driver_st = { 0 };

frontend_state_t *frontend_state_get_ptr(void)
{
   return &frontend_driver_st;
}

/**
 * frontend_ctx_find_driver:
 * @ident               : Identifier name of driver to find.
 *
 * Finds driver with @ident. Does not initialize.
 *
 * Returns: pointer to driver if successful, otherwise NULL.
 **/
frontend_ctx_driver_t *frontend_ctx_find_driver(const char *ident)
{
   unsigned i;

   for (i = 0; frontend_ctx_drivers[i]; i++)
   {
      if (string_is_equal(frontend_ctx_drivers[i]->ident, ident))
         return frontend_ctx_drivers[i];
   }

   return NULL;
}

/**
 * frontend_ctx_init_first:
 *
 * Finds first suitable driver and initialize.
 *
 * Returns: pointer to first suitable driver, otherwise NULL.
 **/
frontend_ctx_driver_t *frontend_ctx_init_first(void)
{
   return frontend_ctx_drivers[0];
}

size_t frontend_driver_get_core_extension(char *s, size_t len)
{
#ifdef HAVE_DYNAMIC
#if defined(__SWITCH2__)
   return strlcpy_lit(s, "nro", len);
#elif defined(_WIN32)
   return strlcpy_lit(s, "dll", len);
#elif (TARGET_OS_IPHONE && defined(HAVE_FRAMEWORKS)) || (TARGET_OS_OSX && defined(HAVE_APPLE_STORE))
   return strlcpy_lit(s, "framework", len);
#elif defined(__APPLE__) || defined(__MACH__)
   return strlcpy_lit(s, "dylib" ,len);
#else
   return strlcpy_lit(s, "so", len);
#endif
#else
#if defined(PSP)
   return strlcpy_lit(s, "pbp", len);
#elif defined(ORBIS) || defined(VITA) || defined(__PS3__)
   return strlcpy_lit(s, "self|bin", len);
#elif defined(PS2)
   return strlcpy_lit(s, "elf", len);
#elif defined(_XBOX1)
   return strlcpy_lit(s, "xbe", len);
#elif defined(_XBOX360)
   return strlcpy_lit(s, "xex", len);
#elif defined(GEKKO)
   return strlcpy_lit(s, "dol", len);
#elif defined(HW_WUP)
   return strlcpy_lit(s, "rpx|elf", len);
#elif defined(__linux__)
   return strlcpy_lit(s, "elf", len);
#elif defined(HAVE_LIBNX)
   return strlcpy_lit(s, "nro", len);
#elif defined(DJGPP)
   return strlcpy_lit(s, "exe", len);
#elif defined(_3DS)
   if (envIsHomebrew())
      return strlcpy_lit(s, "3dsx", len);
   return strlcpy_lit(s, "cia", len);
#elif defined(__EMSCRIPTEN__)
   /* may not contain the core */
   return strlcpy_lit(s, "core", len);
#else
   return 0;
#endif
#endif
}

bool frontend_driver_get_salamander_basename(char *s, size_t len)
{
#ifdef HAVE_DYNAMIC
   return false;
#else

#if defined(PSP)
   strlcpy_lit(s, "EBOOT.PBP", len);
   return true;
#elif defined(ORBIS)
   strlcpy_lit(s, "eboot.bin", len);
   return true;
#elif defined(VITA)
   strlcpy_lit(s, "eboot.bin", len);
   return true;
#elif defined(PS2)
   strlcpy_lit(s, "raboot.elf", len);
   return true;
#elif defined(__PSL1GHT__) || defined(__PS3__)
   strlcpy_lit(s, "EBOOT.BIN", len);
   return true;
#elif defined(_XBOX1)
   strlcpy_lit(s, "default.xbe", len);
   return true;
#elif defined(_XBOX360)
   strlcpy_lit(s, "default.xex", len);
   return true;
#elif defined(HW_RVL)
   strlcpy_lit(s, "boot.dol", len);
   return true;
#elif defined(HW_WUP)
   strlcpy_lit(s, "retroarch.rpx", len);
   return true;
#elif defined(_3DS)
   strlcpy_lit(s, "retroarch.core", len);
   return true;
#elif defined(DJGPP)
   strlcpy_lit(s, "retrodos.exe", len);
   return true;
#elif defined(__SWITCH2__)
   strlcpy_lit(s, "retroarch_switch2.nro", len);
   return true;
#elif defined(SWITCH)
   strlcpy_lit(s, "retroarch_switch.nro", len);
   return true;
#else
   return false;
#endif

#endif
}

frontend_ctx_driver_t *frontend_get_ptr(void)
{
   frontend_state_t *frontend_st = &frontend_driver_st;
   return frontend_st->current_frontend_ctx;
}

int frontend_driver_parse_drive_list(void *data, bool load_content)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->parse_drive_list)
      return frontend->parse_drive_list(data, load_content);
   return -1;
}

bool frontend_driver_root_in_drive_list(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->root_in_drive_list)
      return frontend->root_in_drive_list();
   return true;
}

void frontend_driver_content_loaded(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->content_loaded)
      frontend->content_loaded();
}

bool frontend_driver_has_fork(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   return frontend && frontend->set_fork;
}

bool frontend_driver_set_fork(enum frontend_fork fork_mode)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (!frontend || !frontend_driver_has_fork())
      return false;
   if (!frontend->set_fork(fork_mode))
      return false;
   frontend_st->fork_mode = fork_mode;
   return true;
}

enum frontend_fork frontend_driver_get_fork(void)
{
   return frontend_driver_st.fork_mode;
}

void frontend_driver_process_args(int *argc, char *argv[])
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->process_args)
      frontend->process_args(argc, argv);
}

bool frontend_driver_is_inited(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   return frontend != NULL;
}

void frontend_driver_init_first(void *args)
{
   frontend_state_t *frontend_st     = &frontend_driver_st;
   frontend_st->current_frontend_ctx = (frontend_ctx_driver_t*)
      frontend_ctx_init_first();

   if (     frontend_st->current_frontend_ctx
         && frontend_st->current_frontend_ctx->init)
      frontend_st->current_frontend_ctx->init(args);
}

void frontend_driver_free(void)
{
   frontend_state_t *frontend_st     = &frontend_driver_st;

   frontend_st->current_frontend_ctx = NULL;
}

bool frontend_driver_has_get_video_driver_func(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   return frontend && frontend->get_video_driver;
}

const struct video_driver *frontend_driver_get_video_driver(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (!frontend || !frontend->get_video_driver)
      return NULL;
   return frontend->get_video_driver();
}

void frontend_driver_exitspawn(char *s, size_t len, char *args)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->exitspawn)
      frontend->exitspawn(s, len, args);
}

void frontend_driver_deinit(void *args)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->deinit)
      frontend->deinit(args);
}

void frontend_driver_shutdown(bool a)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->shutdown)
      frontend->shutdown(a);
}

enum frontend_architecture frontend_driver_get_cpu_architecture(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->get_architecture)
      return frontend->get_architecture();
   return FRONTEND_ARCH_NONE;
}

const void *frontend_driver_get_cpu_architecture_str(char *s, size_t len)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   enum frontend_architecture arch = frontend_driver_get_cpu_architecture();

   switch (arch)
   {
      case FRONTEND_ARCH_X86:
         s[0] = 'x';
         s[1] = '8';
         s[2] = '6';
         s[3] = '\0';
         break;
      case FRONTEND_ARCH_X86_64:
         s[0] = 'x';
         s[1] = '6';
         s[2] = '4';
         s[3] = '\0';
         break;
      case FRONTEND_ARCH_PPC:
         s[0] = 'P';
         s[1] = 'P';
         s[2] = 'C';
         s[3] = '\0';
         break;
      case FRONTEND_ARCH_ARM:
         s[0] = 'A';
         s[1] = 'R';
         s[2] = 'M';
         s[3] = '\0';
         break;
      case FRONTEND_ARCH_ARMV7:
         s[0] = 'A';
         s[1] = 'R';
         s[2] = 'M';
         s[3] = 'v';
         s[4] = '7';
         s[5] = '\0';
         break;
      case FRONTEND_ARCH_ARMV8:
         s[0] = 'A';
         s[1] = 'R';
         s[2] = 'M';
         s[3] = 'v';
         s[4] = '8';
         s[5] = '\0';
         break;
      case FRONTEND_ARCH_MIPS:
         s[0] = 'M';
         s[1] = 'I';
         s[2] = 'P';
         s[3] = 'S';
         s[4] = '\0';
         break;
      case FRONTEND_ARCH_TILE:
         s[0] = 'T';
         s[1] = 'i';
         s[2] = 'l';
         s[3] = 'e';
         s[4] = 'r';
         s[5] = 'a';
         s[6] = '\0';
         break;
      case FRONTEND_ARCH_NONE:
      default:
         s[0] = 'N';
         s[1] = '/';
         s[2] = 'A';
         s[3] = '\0';
         break;
   }

   return frontend;
}



void frontend_driver_install_signal_handler(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->install_signal_handler)
      frontend->install_signal_handler();
}

int frontend_driver_get_signal_handler_state(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->get_signal_handler_state)
      return frontend->get_signal_handler_state();
   return -1;
}

void frontend_driver_set_signal_handler_state(int value)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->set_signal_handler_state)
      frontend->set_signal_handler_state(value);
}

void frontend_driver_attach_console(void)
{
   /* TODO/FIXME - the frontend driver code is garbage and needs to be
      redesigned. Apparently frontend_driver_attach_console can be called
      BEFORE frontend_driver_init_first is called, hence why we need
      to resort to the check for non-NULL below. This is just awful,
      BEFORE we make any frontend function call, we should be 100%
      sure frontend_driver_init_first has already been called first.

      For now, we do this hack, but this absolutely should be redesigned
      as soon as possible.
    */
   if (     frontend_driver_st.current_frontend_ctx
         && frontend_driver_st.current_frontend_ctx->attach_console)
      frontend_driver_st.current_frontend_ctx->attach_console();
}

void frontend_driver_set_screen_brightness(int value)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->set_screen_brightness)
      frontend->set_screen_brightness(value);
}

bool frontend_driver_can_set_screen_brightness(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   return (frontend && frontend->set_screen_brightness);
}

void frontend_driver_detach_console(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->detach_console)
      frontend->detach_console();
}

void frontend_driver_destroy_signal_handler_state(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->destroy_signal_handler_state)
      frontend->destroy_signal_handler_state();
}

void frontend_driver_set_sustained_performance_mode(bool on)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->set_sustained_performance_mode)
      frontend->set_sustained_performance_mode(on);
}

const char* frontend_driver_get_cpu_model_name(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->get_cpu_model_name)
      return frontend->get_cpu_model_name();
   return NULL;
}

enum retro_language frontend_driver_get_user_language(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->get_user_language)
      return frontend->get_user_language();
   return RETRO_LANGUAGE_ENGLISH;
}

bool frontend_driver_has_gamemode(void)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   return frontend && frontend->set_gamemode;
}

bool frontend_driver_set_gamemode(bool on)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->set_gamemode)
      return frontend->set_gamemode(on);
   return false;
}

bool frontend_driver_set_power_plan(bool on, bool idle_disable)
{
   frontend_state_t *frontend_st   = &frontend_driver_st;
   frontend_ctx_driver_t *frontend = frontend_st->current_frontend_ctx;
   if (frontend && frontend->set_power_plan)
      return frontend->set_power_plan(on, idle_disable);
   return false;
}

#include "clipboard.h"

#ifdef HAVE_CLIPBOARD_PNG_WRITE
#include <formats/image.h>
#include <formats/rpng.h>
uint8_t *frontend_clipboard_encode_image(const struct texture_image *image, size_t *size)
{
   uint64_t bytes = 0;
   uint8_t *png;
   if (!image || !image->pixels || !image->width || !image->height
         || image->width > CLIPBOARD_MAX_PIXELS / image->height
         || image->pix10 || image->fp16)
      return NULL;
   png = rpng_save_image_xrgb_string(image->pixels, image->width, image->height,
         image->supports_rgba, &bytes);
   *size = (size_t)bytes;
   return png;
}
#endif

#if defined(HAVE_IMAGEVIEWER) && defined(HAVE_RPNG) && !defined(ANDROID) && !defined(__APPLE__) && !defined(__WINRT__)
#include <formats/image.h>
static bool clipboard_decode_png(const char *data, size_t len, void *userdata)
{
   struct clipboard_image *image = (struct clipboard_image*)userdata;
   struct texture_image tex = {0};
   const unsigned char *p = (const unsigned char*)data;
   uint32_t w, h;
   if (len < 33 || len > 64u * 1024u * 1024u || memcmp(p, "\x89PNG\r\n\x1a\n", 8) || memcmp(p + 12, "IHDR", 4))
      return false;
   w = ((uint32_t)p[16] << 24) | (p[17] << 16) | (p[18] << 8) | p[19];
   h = ((uint32_t)p[20] << 24) | (p[21] << 16) | (p[22] << 8) | p[23];
   if (!w || !h || w > CLIPBOARD_MAX_PIXELS / h ||
         !image_texture_load_buffer(&tex, IMAGE_TYPE_PNG, (void*)data, len))
      return false;
   image->pixels = tex.pixels;
   image->width = tex.width;
   image->height = tex.height;
   tex.pixels = NULL;
   image_texture_free(&tex);
   return image->pixels != NULL;
}

#endif

#if defined(_WIN32) && !defined(_XBOX) && !defined(__WINRT__)
#include <windows.h>
#include <encodings/utf.h>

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

static char *clipboard_ansi_to_utf8(const char *ansi)
{
   int units = MultiByteToWideChar(CP_ACP, 0, ansi, -1, NULL, 0);
   wchar_t *wide;
   char *utf8 = NULL;
   if (units <= 0 || !(wide = (wchar_t*)calloc(units, sizeof(*wide))))
      return NULL;
   if (MultiByteToWideChar(CP_ACP, 0, ansi, -1, wide, units))
      utf8 = clipboard_wide_to_utf8(wide, units - 1);
   free(wide);
   return utf8;
}

/* Read the packed DROPFILES list in place. Windows 9x can publish the
 * ANSI form and does not need the wide Shell query entry points. */
#include <shlobj.h>

char *frontend_clipboard_get_file(void)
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
      size_t size = GlobalSize(handle);
      if (size >= sizeof(*drop) && drop->pFiles >= sizeof(*drop) && drop->pFiles < size)
      {
         const char *names = (const char*)drop + drop->pFiles;
         size_t left = size - drop->pFiles;
         if (drop->fWide && !(drop->pFiles % sizeof(wchar_t)))
         {
            const wchar_t *wide = (const wchar_t*)names;
            size_t i;
            for (i = 0; i + 1 < left / sizeof(*wide); i++)
               if (!wide[i])
               {
                  if (i && !wide[i + 1])
                     result = clipboard_wide_to_utf8(wide, i);
                  break;
               }
         }
         else if (!drop->fWide && left >= 2 && *names)
         {
            const char *end = (const char*)memchr(names, 0, left - 1);
            if (end && !end[1])
               result = clipboard_ansi_to_utf8(names);
         }
      }
      GlobalUnlock(handle);
   }
   CloseClipboard();
   return result;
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

#ifdef HAVE_CLIPBOARD_IMAGE_WRITE
#include <formats/image.h>
bool frontend_clipboard_set_image(const struct texture_image *image)
{
   HWND owner = win32_clipboard_owner();
   size_t pixels, i;
   HGLOBAL block;
   BITMAPINFOHEADER *header;
   uint32_t *dst;
   if (!owner || !image->pixels || !image->width || !image->height
         || image->width > CLIPBOARD_MAX_PIXELS / image->height
         || image->pix10 || image->fp16)
      return false;
   pixels = (size_t)image->width * image->height;
   block = GlobalAlloc(GHND, sizeof(*header) + pixels * sizeof(*dst));
   if (!block)
      return false;
   header = (BITMAPINFOHEADER*)GlobalLock(block);
   if (header)
   {
      header->biSize = sizeof(*header);
      header->biWidth = image->width;
      header->biHeight = -(LONG)image->height;
      header->biPlanes = 1;
      header->biBitCount = 32;
      header->biCompression = BI_RGB;
      dst = (uint32_t*)(header + 1);
      if (!image->supports_rgba)
         memcpy(dst, image->pixels, pixels * sizeof(*dst));
      else
         for (i = 0; i < pixels; i++)
         {
            uint32_t v = image->pixels[i];
            dst[i] = (v & 0xff00ff00u) | ((v & 0xff) << 16) | ((v >> 16) & 0xff);
         }
      GlobalUnlock(block);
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
            ok = EmptyClipboard() && SetClipboardData(CF_DIB, block);
            CloseClipboard();
         }
         DestroyWindow(owner);
         if (ok)
            return true;
      }
   }
   GlobalFree(block);
   return false;
}
#endif

#ifdef HAVE_IMAGEVIEWER
bool frontend_clipboard_get_image(struct clipboard_image *image)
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
         ok = clipboard_decode_png(bytes, GlobalSize(h), image);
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
#endif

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
         result = clipboard_ansi_to_utf8((const char*)data);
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
#elif defined(__WINRT__) || defined(ANDROID) || (defined(__APPLE__) && defined(__MACH__))
/* Implemented in the native frontend. */
#else
#define FRONTEND_CLIPBOARD_DESKTOP
#ifdef HAVE_WAYLAND
bool wayland_clipboard_active(void);
char *wayland_clipboard_get(void);
bool wayland_clipboard_read(frontend_clipboard_reader_t reader, void *userdata);
bool wayland_clipboard_offer(const char *text, void *owner, frontend_clipboard_release_t release);
#endif
#ifdef HAVE_X11
bool x11_clipboard_active(void);
bool x11_clipboard_read(frontend_clipboard_reader_t reader, void *userdata);
bool x11_clipboard_offer(const char *text, void *owner, frontend_clipboard_release_t release);
#endif
#ifdef HAVE_SDL3
#include <SDL3/SDL.h>
#elif defined(HAVE_SDL2)
#include "SDL.h"
#endif

#if defined(HAVE_X11) || defined(HAVE_SDL2) || defined(HAVE_SDL3)
static bool clipboard_duplicate(const char *text, size_t length, void *userdata)
{
   char **result = (char**)userdata;
   (void)length;
   *result = strdup(text);
   return *result != NULL;
}
#endif

char *frontend_clipboard_get_text(void)
{
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_get();
#endif
#if defined(HAVE_X11) || defined(HAVE_SDL2) || defined(HAVE_SDL3)
   {
      char *result = NULL;
      frontend_clipboard_read_text(clipboard_duplicate, &result);
      return result;
   }
#else
   return NULL;
#endif
}

#ifdef HAVE_X11
bool x11_clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata);
#endif
#ifdef HAVE_WAYLAND
bool wayland_clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata);
#endif

static bool clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata)
{
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_read_format(mime, reader, userdata);
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active())
      return x11_clipboard_read_format(mime, reader, userdata);
#endif
#ifdef HAVE_SDL3
   {
      size_t len = 0;
      void *data = SDL_GetClipboardData(mime, &len);
      bool ok = data && reader((const char*)data, len, userdata);
      SDL_free(data);
      return ok;
   }
#else
   return false;
#endif
}

/* Clipboard URI lists use CRLF and may contain comment lines. Only
 * one local file can be the target of a single Load Content operation. */
static bool clipboard_read_uri(const char *data, size_t len, void *userdata)
{
   char **result = (char**)userdata;
   const char *path = NULL;
   size_t size = 0;
   /* GNOME prefixes the URI list with the file manager operation. */
   if (len >= 5 && !memcmp(data, "copy\n", 5))
   {
      data += 5;
      len -= 5;
   }
   else if (len >= 4 && !memcmp(data, "cut\n", 4))
   {
      data += 4;
      len -= 4;
   }
   while (len)
   {
      const char *end = (const char*)memchr(data, '\n', len);
      size_t step = end ? (size_t)(end - data) + 1 : len;
      size_t n = end ? step - 1 : step;
      if (n && data[n - 1] == '\r')
         n--;
      if (n && data[0] != '#')
      {
         size_t prefix;
         if (path)
            return false;
         if (n >= 8 && !memcmp(data, "file:///", 8))
            prefix = 7;
         else if (n >= 17 && !memcmp(data, "file://localhost/", 17))
            prefix = 16;
         else
            return false;
         path = data + prefix;
         size = n - prefix;
      }
      len -= step;
      data += step;
   }
   if (path && size < PATH_MAX_LENGTH && !memchr(path, 0, size))
   {
      char *copy = (char*)malloc(size + 1);
      int decoded;
      if (!copy)
         return false;
      memcpy(copy, path, size);
      copy[size] = 0;
      decoded = string_percent_decode(copy, size + 1, copy);
      if (decoded > 0 && (size_t)decoded == strlen(copy))
      {
         *result = copy;
         return true;
      }
      free(copy);
   }
   return false;
}

char *frontend_clipboard_get_file(void)
{
   char *result = NULL;
   if (!clipboard_read_format("text/uri-list", clipboard_read_uri, &result))
      clipboard_read_format("x-special/gnome-copied-files", clipboard_read_uri, &result);
   return result;
}

#ifdef HAVE_IMAGEVIEWER
bool frontend_clipboard_get_image(struct clipboard_image *image)
{
#ifdef HAVE_RPNG
   return clipboard_read_format("image/png", clipboard_decode_png, image);
#else
   (void)image;
   return false;
#endif
}
#endif

#ifdef HAVE_CLIPBOARD_PNG_WRITE
#ifdef HAVE_X11
bool x11_clipboard_offer_png(uint8_t *png, size_t size);
#endif
#if defined(HAVE_WAYLAND) && defined(HAVE_THREADS)
bool wayland_clipboard_offer_png(uint8_t *png, size_t size);
#endif
bool frontend_clipboard_set_image(const struct texture_image *image)
{
   size_t size;
   uint8_t *png = frontend_clipboard_encode_image(image, &size);
   if (!png)
      return false;
#if defined(HAVE_WAYLAND) && defined(HAVE_THREADS)
   if (wayland_clipboard_active() && wayland_clipboard_offer_png(png, size))
      return true;
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active() && x11_clipboard_offer_png(png, size))
      return true;
#endif
   free(png);
   return false;
}
#endif

typedef bool (*clipboard_offer_t)(const char *text, void *owner, frontend_clipboard_release_t release);

static clipboard_offer_t clipboard_deferred_writer(void)
{
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_offer;
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active())
      return x11_clipboard_offer;
#endif
   return NULL;
}

bool frontend_clipboard_set_text(const char *text)
{
   clipboard_offer_t offer = clipboard_deferred_writer();
   if (offer)
   {
      char *copy = text ? strdup(text) : NULL;
      if (copy && offer(copy, copy, free))
         return true;
      free(copy);
      return false;
   }
#ifdef HAVE_SDL3
   return text && SDL_SetClipboardText(text);
#elif defined(HAVE_SDL2)
   return text && SDL_SetClipboardText(text) == 0;
#else
   (void)text;
   return false;
#endif
}
#endif

bool frontend_clipboard_offer_text(const char *text, void *owner,
      frontend_clipboard_release_t release)
{
#ifdef FRONTEND_CLIPBOARD_DESKTOP
   clipboard_offer_t offer = clipboard_deferred_writer();
#endif
   if (!text || !release)
      return false;
#ifdef FRONTEND_CLIPBOARD_DESKTOP
   if (offer)
      return offer(text, owner, release);
#endif
   if (!frontend_clipboard_set_text(text))
      return false;
   release(owner);
   return true;
}

bool frontend_clipboard_take_text(char *text)
{
   return frontend_clipboard_offer_text(text, text, free);
}

#if !(defined(__APPLE__) && defined(__MACH__))
bool frontend_clipboard_read_text(frontend_clipboard_reader_t reader, void *userdata)
{
   if (!reader)
      return false;
#ifdef FRONTEND_CLIPBOARD_DESKTOP
#ifdef HAVE_WAYLAND
   if (wayland_clipboard_active())
      return wayland_clipboard_read(reader, userdata);
#endif
#ifdef HAVE_X11
   if (x11_clipboard_active())
      return x11_clipboard_read(reader, userdata);
#endif
#if defined(HAVE_SDL3) || defined(HAVE_SDL2)
   {
      char *text = SDL_HasClipboardText() ? SDL_GetClipboardText() : NULL;
      bool ok = text && reader(text, strlen(text), userdata);
      SDL_free(text);
      return ok;
   }
#else
   (void)userdata;
   return false;
#endif
#else
   {
      char *text = frontend_clipboard_get_text();
      bool ok = text && reader(text, strlen(text), userdata);
      free(text);
      return ok;
   }
#endif
}
#endif
