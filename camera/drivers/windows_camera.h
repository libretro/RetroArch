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

#ifdef _WINDOWS_
#include <string.h>
#include <wchar.h>
#include <retro_inline.h>

/* REFGUID remains a reference in C++ even with CINTERFACE. */
#ifdef __cplusplus
#define WIN_CAMERA_REF(g) (g)
#else
#define WIN_CAMERA_REF(g) (&(g))
#endif
#define WIN_CAMERA_EQUAL(a, b) IsEqualGUID(WIN_CAMERA_REF(a), WIN_CAMERA_REF(b))
#define WIN_CAMERA_RELEASE(obj) do { if (obj) (obj)->lpVtbl->Release(obj); } while (0)

/* Leave the empty default between the last device and the first. */
typedef struct win_camera_step
{
   const char *current;
   bool next, prefix, found, complete, any;
   char result[NAME_MAX_LENGTH];
} win_camera_step_t;

static INLINE HMODULE win_camera_system_library(const WCHAR *name)
{
   WCHAR path[MAX_PATH + 32];
   UINT n = GetSystemDirectoryW(path, MAX_PATH);
   if (!n || n >= MAX_PATH || wcslen(name) >= 31)
      return NULL;
   path[n++] = L'\\';
   wcscpy(path + n, name);
   return LoadLibraryW(path);
}

#define win_camera_symbol(lib, name, dst) \
   win_camera_get_symbol(lib, name, &(dst), sizeof(dst))

static INLINE bool win_camera_get_symbol(HMODULE lib, const char *name,
      void *dest, size_t size)
{
   FARPROC f = GetProcAddress(lib, name);
   if (!f || sizeof(f) != size)
      return false;
   memcpy(dest, &f, sizeof(f));
   return true;
}

static INLINE void win_camera_step_init(win_camera_step_t *step,
      const char *device, bool forward, bool ffmpeg)
{
   memset(step, 0, sizeof(*step));
   step->current = !strncmp(device, "video=", 6) ? device + 6 : device;
   step->next    = forward;
   step->prefix  = ffmpeg;
   step->found   = !*device;
}

static INLINE void win_camera_step_add(win_camera_step_t *step, const WCHAR *name)
{
   char text[NAME_MAX_LENGTH];
   unsigned offset = step->prefix ? 6 : 0;
   if (step->complete || !name || !*name || !WideCharToMultiByte(CP_UTF8, 0,
            name, -1, text + offset, sizeof(text) - offset, NULL, NULL))
      return;
   if (step->prefix)
      memcpy(text, "video=", 6);
   step->any = true;
   if (!strcmp(text + offset, step->current))
   {
      step->found = true;
      step->complete = !step->next;
   }
   else if (!step->next || step->found)
   {
      memcpy(step->result, text, strlen(text) + 1);
      step->complete = step->next;
   }
}

static INLINE bool win_camera_step_apply(win_camera_step_t *step,
      char *device, size_t size)
{
   size_t n;
   if (!step->any)
      return false;
   if (!step->found)
      step->result[0] = 0;
   n = strlen(step->result) + 1;
   if (n > size)
      return false;
   memcpy(device, step->result, n);
   return true;
}
#endif
#endif
