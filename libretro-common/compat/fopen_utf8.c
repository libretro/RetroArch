/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (fopen_utf8.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include <compat/fopen_utf8.h>
#include <encodings/utf.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <boolean.h>
#if defined(_WIN32) && (!defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME))
#ifdef _XBOX
#include <xtl.h>
#else
#include <windows.h>
#endif
#endif
#if defined(__WINRT__)
#include <stdint.h>
#include <fileapifromapp.h>
#include <io.h>
#include <fcntl.h>
#endif

#ifdef _WIN32
#undef fopen

#if defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
static void *fopen_utf8_ansi(const char * filename, const char * mode)
{
   char local_buf[260];
   char *filename_local = utf8_to_local_string_buf_or_alloc(filename,
         local_buf, sizeof(local_buf));
   if (filename_local)
   {
      FILE *ret          = fopen(filename_local, mode);
      if (filename_local != local_buf)
         free(filename_local);
      return ret;
   }
   return NULL;
}
#endif

#if !defined(LEGACY_WIN32) || defined(LEGACY_WIN32_RUNTIME)
static wchar_t *fopen_utf8_to_wide(const char *str, wchar_t *buf, int capacity)
{
   if (!str || !*str)
      return NULL;
   if (MultiByteToWideChar(CP_UTF8, 0, str, -1, buf, capacity))
      return buf;
   /* Retain long strings and the existing ANSI code page fallback. */
   return utf8_to_utf16_string_alloc(str);
}

static void *fopen_utf8_wide(const char * filename, const char * mode)
{
   wchar_t filename_buf[MAX_PATH];
   wchar_t *filename_w = fopen_utf8_to_wide(filename, filename_buf, MAX_PATH);
   if (filename_w)
   {
      FILE    *ret       = NULL;
#if defined(__WINRT__)
      HANDLE   file_handle = INVALID_HANDLE_VALUE;
      DWORD    desired_access = 0;
      DWORD    creation_disposition = OPEN_EXISTING;
      int      open_flags = O_BINARY;
      int      fd = -1;
      bool     append = mode && strchr(mode, 'a');
      bool     write = mode && strchr(mode, 'w');
      bool     plus = mode && strchr(mode, '+');
      wchar_t *path = filename_w;

      while (*path)
      {
         if (*path == L'/')
            *path = L'\\';
         path++;
      }

      if (mode && strchr(mode, 'r'))
         desired_access |= GENERIC_READ;
      if (write || append || plus)
         desired_access |= GENERIC_WRITE;
      if (plus)
         desired_access |= GENERIC_READ;

      if (append)
         creation_disposition = OPEN_ALWAYS;
      else if (write)
         creation_disposition = CREATE_ALWAYS;

      if (plus)
         open_flags |= O_RDWR;
      else if (append || write)
         open_flags |= O_WRONLY;
      else
         open_flags |= O_RDONLY;

      if (append)
         open_flags |= O_APPEND;
      if (write || append)
         open_flags |= O_CREAT;
      if (write)
         open_flags |= O_TRUNC;

      file_handle = CreateFile2FromAppW(filename_w, desired_access,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            creation_disposition, NULL);
      if (file_handle != INVALID_HANDLE_VALUE)
      {
         fd = _open_osfhandle((intptr_t)file_handle, open_flags);
         if (fd != -1)
            ret = _fdopen(fd, mode);

         if (!ret)
         {
            if (fd != -1)
               _close(fd);
            else
               CloseHandle(file_handle);
         }
      }
#else
      wchar_t mode_buf[32];
      wchar_t *mode_w = fopen_utf8_to_wide(mode, mode_buf,
            sizeof(mode_buf) / sizeof(mode_buf[0]));
      if (mode_w)
      {
         ret             = _wfopen(filename_w, mode_w);
         if (mode_w != mode_buf)
            free(mode_w);
      }
#endif
      if (filename_w != filename_buf)
         free(filename_w);
      return ret;
   }
   return NULL;
}
#endif

void *fopen_utf8(const char * filename, const char * mode)
{
#if defined(LEGACY_WIN32_RUNTIME)
   if (win32_needs_local_encoding())
      return fopen_utf8_ansi(filename, mode);
   return fopen_utf8_wide(filename, mode);
#elif defined(LEGACY_WIN32)
   return fopen_utf8_ansi(filename, mode);
#else
   return fopen_utf8_wide(filename, mode);
#endif
}
#endif
