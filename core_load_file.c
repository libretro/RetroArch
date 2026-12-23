/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* dlmopen and LM_ID_NEWLM, before the first header */
#if defined(__linux__) && !defined(ANDROID) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <string.h>

#ifdef ANDROID
#include <dlfcn.h>
#include <unistd.h>
#include <android/dlext.h>
#endif

#include <file/file_path.h>
#include <string/stdstring.h>

#include "core_load_file.h"

#if defined(CORE_LOAD_FILE_INSTANCE) && !defined(ANDROID)
#include <dlfcn.h>
#endif

#ifdef ANDROID
typedef void *(*core_dlopen_ext_t)(const char *name, int flags,
      const android_dlextinfo *info);

/* ANDROID_DLEXT_FORCE_LOAD, Android 6: a new instance whatever is
 * loaded already. Older linkers refuse the bit. */
#define CORE_DLEXT_FORCE_LOAD 0x40

/* NULL without android_dlopen_ext (Jelly Bean) or when it refuses */
static dylib_t core_load_fd(core_file_t *f, const char *path,
      uint64_t flags, bool *have_ext)
{
   core_dlopen_ext_t dlopen_ext;
   android_dlextinfo info;
   /* Public from API 21; the Jelly Bean build targets 16 */
   void *sym = dlsym(RTLD_DEFAULT, "android_dlopen_ext");
   if (!(*have_ext = (sym != NULL)))
      return NULL;
   /* Android 5's linker reads the ELF header at the fd's offset,
    * which the check's hash or an earlier load may have moved */
   if (lseek(core_file_fd(f), 0, SEEK_SET) != 0)
      return NULL;
   memcpy(&dlopen_ext, &sym, sizeof(dlopen_ext));
   memset(&info, 0, sizeof(info));
   info.flags             = ANDROID_DLEXT_USE_LIBRARY_FD | flags;
   info.library_fd        = core_file_fd(f);
   info.library_fd_offset = 0;
   return dlopen_ext(path, RTLD_LAZY | RTLD_LOCAL, &info);
}
#endif

dylib_t core_load_file(core_file_t *f, const char *path)
{
#ifdef ANDROID
   bool have_ext;
   dylib_t lib = core_load_fd(f, path, 0, &have_ext);
   if (have_ext)
      return lib;
#else
   (void)f;
#endif
   return dylib_load(path);
}

#ifdef ANDROID
dylib_t core_load_file_instance(core_file_t *f, const char *path)
{
   bool have_ext;
   return core_load_fd(f, path, CORE_DLEXT_FORCE_LOAD, &have_ext);
}
#elif defined(CORE_LOAD_FILE_INSTANCE)
/* ThreadSanitizer knows only the threads its own libc starts: one the
 * second instance's libc starts and that calls into the frontend is a
 * thread it has never seen, and it faults. Under it the copy is made. */
#if defined(__SANITIZE_THREAD__)
#define CORE_LOAD_FILE_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define CORE_LOAD_FILE_TSAN 1
#endif
#endif

/* A namespace of its own: the linker maps the file again, with its
 * own copies of its dependencies, whatever is loaded already. Opened
 * through f's descriptor, so it is the file f holds and not whatever
 * the path names by now. */
dylib_t core_load_file_instance(core_file_t *f, const char *path)
{
   char fd_path[32];
   void *lib;
   (void)path;
#ifdef CORE_LOAD_FILE_TSAN
   (void)f;
   (void)fd_path;
   (void)lib;
   return NULL;
#else
   snprintf(fd_path, sizeof(fd_path), "/proc/self/fd/%d", core_file_fd(f));
   lib = dlmopen(LM_ID_NEWLM, fd_path, RTLD_LAZY | RTLD_LOCAL);
   return (dylib_t)lib;
#endif
}
#endif

#ifdef CORE_LOAD_FILE_INSTANCE
void core_load_file_instance_adopt(dylib_t lib)
{
#ifndef ANDROID
   /* what glibc itself calls on each thread that it starts */
   function_t init = lib ? dylib_proc(lib, "__ctype_init") : NULL;
   if (init)
      init();
#else
   (void)lib;
#endif
}
#endif
