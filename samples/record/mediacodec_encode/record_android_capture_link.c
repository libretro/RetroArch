/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier:
 * GPL-3.0-or-later */
/* The pieces of record_android_capture.c a test links rather than
 * includes. The command line names them as
 * RECORD_ANDROID_CAPTURE_LINK_<piece>; the test's own translation unit
 * ignores those, so it can still include other pieces itself. */
#define RECORD_ANDROID_CAPTURE_ONLY
#ifdef RECORD_ANDROID_CAPTURE_LINK_CONFIG
#define RECORD_ANDROID_CAPTURE_WITH_CONFIG
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_REQUEST
#define RECORD_ANDROID_CAPTURE_WITH_REQUEST
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_IMAGES
#define RECORD_ANDROID_CAPTURE_WITH_IMAGES
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_SUBMIT
#define RECORD_ANDROID_CAPTURE_WITH_SUBMIT
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_PIPE
#define RECORD_ANDROID_CAPTURE_WITH_PIPE
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_POOL
#define RECORD_ANDROID_CAPTURE_WITH_POOL
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_OPS
#define RECORD_ANDROID_CAPTURE_WITH_OPS
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_EGL
#define RECORD_ANDROID_CAPTURE_WITH_EGL
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_GL
#define RECORD_ANDROID_CAPTURE_WITH_GL
#endif
#ifdef RECORD_ANDROID_CAPTURE_LINK_DRAW
#define RECORD_ANDROID_CAPTURE_WITH_DRAW
#endif
#include "../../../record/record_android_capture.c"
