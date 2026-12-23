/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CORE_LOAD_FILE_H__
#define CORE_LOAD_FILE_H__

#include <stddef.h>

#include <boolean.h>
#include <dynamic/dylib.h>
#include <retro_common_api.h>

#include "core_signature.h"

RETRO_BEGIN_DECLS

/* Loads the core f (non-NULL) was opened from, path being the resolved
 * absolute path f was opened by (Android: its real path). Android loads
 * from f itself; Windows by path while f, sharing nothing but reads,
 * holds the file; elsewhere by path. f stays open: close it after. */
dylib_t core_load_file(core_file_t *f, const char *path);

/* Where a second instance of a core can be mapped from the core's own
 * file: Android 6+ (android_dlopen_ext's forced load) and glibc
 * (dlmopen into a namespace of its own). uClibc and musl have no
 * dlmopen. */
#if defined(ANDROID)
#define CORE_LOAD_FILE_INSTANCE 1
#elif defined(__linux__)
#include <limits.h> /* glibc's features.h: __GLIBC__ */
#if defined(__GLIBC__) && !defined(__UCLIBC__)
#define CORE_LOAD_FILE_INSTANCE 1
#endif
#endif

#ifdef CORE_LOAD_FILE_INSTANCE
/* A second instance of the core f (non-NULL) was opened from, mapped
 * from f with its own data, beside any instance loaded already: no
 * copy of the file. NULL where the linker can't (Android before 6, a
 * glibc out of namespaces or of static TLS). The caller makes sure the
 * result is not the loaded instance itself, from a linker that ignored
 * the request. f stays open. */
dylib_t core_load_file_instance(core_file_t *f, const char *path);

/* Before the first call into such an instance, on the thread that will
 * make it, when another thread loaded it. An instance has a C library of
 * its own, which has been set up for the thread that loaded it alone:
 * on any other, its isalpha(), tolower() and the like read through a
 * NULL table. */
void core_load_file_instance_adopt(dylib_t lib);
#endif

RETRO_END_DECLS

#endif
