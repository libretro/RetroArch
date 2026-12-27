/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RARCH_MF_CAMERA_H
#define RARCH_MF_CAMERA_H

/* Older MinGW SDKs can still build DirectShow alone. */
#if defined(HAVE_THREADS) && defined(__has_include)
#if __has_include(<mfreadwrite.h>) && __has_include(<mfidl.h>) && __has_include(<mfapi.h>)
#define HAVE_MF_CAMERA
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
bool camera_mf_available(void);
RETRO_END_DECLS
#endif
#endif
#endif
