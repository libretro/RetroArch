/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RARCH_WINDOWS_CAMERA_H
#define RARCH_WINDOWS_CAMERA_H

#include <retro_miscellaneous.h>
#include "mf_camera.h"

RETRO_BEGIN_DECLS
#ifdef HAVE_THREADS
bool camera_ps3eye_step(char *device, size_t size, bool next);
#endif
bool camera_dshow_step(char *device, size_t size, bool next, bool ffmpeg);
#ifdef HAVE_MF_CAMERA
bool camera_mf_step(char *device, size_t size, bool next);
#endif
RETRO_END_DECLS

#if defined(__cplusplus) && defined(_WINDOWS_)
namespace win_camera {
static inline HMODULE system_library(const WCHAR *name)
{
   WCHAR path[MAX_PATH + 32];
   UINT n = GetSystemDirectoryW(path, MAX_PATH);
   if (!n || n >= MAX_PATH || wcslen(name) >= 31)
      return NULL;
   path[n++] = L'\\';
   wcscpy(path + n, name);
   return LoadLibraryW(path);
}

template<class T> bool symbol(HMODULE lib, const char *name, T &dest)
{
   FARPROC f = GetProcAddress(lib, name);
   if (!f || sizeof(f) != sizeof(dest))
      return false;
   memcpy(&dest, &f, sizeof(f));
   return true;
}


/* Leave the empty default between the last device and the first. */
struct DeviceStep
{
   const char *current;
   bool next, prefix, found, complete, any;
   char result[NAME_MAX_LENGTH];

   DeviceStep(const char *device, bool forward, bool ffmpeg = false)
      : current(device), next(forward), prefix(ffmpeg), found(!*device),
        complete(false), any(false)
   {
      result[0] = 0;
      if (*current && !strncmp(current, "video=", 6))
         current += 6;
   }

   void add(const WCHAR *name)
   {
      char text[NAME_MAX_LENGTH];
      unsigned offset = prefix ? 6 : 0;
      if (complete || !name || !*name || !WideCharToMultiByte(CP_UTF8, 0,
               name, -1, text + offset, sizeof(text) - offset, NULL, NULL))
         return;
      if (prefix)
         memcpy(text, "video=", 6);
      any = true;
      if (!strcmp(text + offset, current))
      {
         found = true;
         complete = !next;
      }
      else if (!next || found)
      {
         memcpy(result, text, strlen(text) + 1);
         complete = next;
      }
   }

   bool apply(char *device, size_t size)
   {
      if (!any)
         return false;
      if (!found)
         result[0] = 0;
      size_t n = strlen(result) + 1;
      if (n > size)
         return false;
      memcpy(device, result, n);
      return true;
   }
};
}
#endif
#endif
