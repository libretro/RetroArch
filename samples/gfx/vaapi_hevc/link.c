/* Copyright (C) 2026 The RetroArch team.
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* The pieces a test links rather than includes. The command line names
 * them as VAAPI_<codec>_LINK_<piece>; the test's own translation unit
 * ignores those, so it can still include other pieces itself. */

#if defined(VAAPI_AV1_LINK_SUBMIT) \
      || defined(VAAPI_AV1_LINK_POOL) \
      || defined(VAAPI_AV1_LINK_DECODER) \
      || defined(VAAPI_AV1_LINK_OWNER) \
      || defined(VAAPI_AV1_LINK_BACKEND)
#define VAAPI_AV1_ONLY
#ifdef VAAPI_AV1_LINK_SUBMIT
#define VAAPI_AV1_WITH_SUBMIT
#endif
#ifdef VAAPI_AV1_LINK_POOL
#define VAAPI_AV1_WITH_POOL
#endif
#ifdef VAAPI_AV1_LINK_DECODER
#define VAAPI_AV1_WITH_DECODER
#endif
#ifdef VAAPI_AV1_LINK_OWNER
#define VAAPI_AV1_WITH_OWNER
#endif
#ifdef VAAPI_AV1_LINK_BACKEND
#define VAAPI_AV1_WITH_BACKEND
#endif
#include "../../../gfx/common/vaapi_av1.c"
#endif

#if defined(VAAPI_VP9_LINK_SUBMIT) \
      || defined(VAAPI_VP9_LINK_POOL) \
      || defined(VAAPI_VP9_LINK_DECODER) \
      || defined(VAAPI_VP9_LINK_OWNER) \
      || defined(VAAPI_VP9_LINK_BACKEND)
#define VAAPI_VP9_ONLY
#ifdef VAAPI_VP9_LINK_SUBMIT
#define VAAPI_VP9_WITH_SUBMIT
#endif
#ifdef VAAPI_VP9_LINK_POOL
#define VAAPI_VP9_WITH_POOL
#endif
#ifdef VAAPI_VP9_LINK_DECODER
#define VAAPI_VP9_WITH_DECODER
#endif
#ifdef VAAPI_VP9_LINK_OWNER
#define VAAPI_VP9_WITH_OWNER
#endif
#ifdef VAAPI_VP9_LINK_BACKEND
#define VAAPI_VP9_WITH_BACKEND
#endif
#include "../../../gfx/common/vaapi_vp9.c"
#endif

#if defined(VAAPI_HEVC_LINK_SUBMIT) \
      || defined(VAAPI_HEVC_LINK_SESSION) \
      || defined(VAAPI_HEVC_LINK_RUNTIME) \
      || defined(VAAPI_HEVC_LINK_POOL) \
      || defined(VAAPI_HEVC_LINK_EXPORT) \
      || defined(VAAPI_HEVC_LINK_DECODER) \
      || defined(VAAPI_HEVC_LINK_OWNER) \
      || defined(VAAPI_HEVC_LINK_BACKEND)
#define VAAPI_HEVC_ONLY
#ifdef VAAPI_HEVC_LINK_SUBMIT
#define VAAPI_HEVC_WITH_SUBMIT
#endif
#ifdef VAAPI_HEVC_LINK_SESSION
#define VAAPI_HEVC_WITH_SESSION
#endif
#ifdef VAAPI_HEVC_LINK_RUNTIME
#define VAAPI_HEVC_WITH_RUNTIME
#endif
#ifdef VAAPI_HEVC_LINK_POOL
#define VAAPI_HEVC_WITH_POOL
#endif
#ifdef VAAPI_HEVC_LINK_EXPORT
#define VAAPI_HEVC_WITH_EXPORT
#endif
#ifdef VAAPI_HEVC_LINK_DECODER
#define VAAPI_HEVC_WITH_DECODER
#endif
#ifdef VAAPI_HEVC_LINK_OWNER
#define VAAPI_HEVC_WITH_OWNER
#endif
#ifdef VAAPI_HEVC_LINK_BACKEND
#define VAAPI_HEVC_WITH_BACKEND
#endif
#include "../../../gfx/common/vaapi_hevc.c"
#endif

#if defined(VAAPI_HEVC_VULKAN_LINK_RESOURCES) \
      || defined(VAAPI_HEVC_VULKAN_LINK_FRAME) \
      || defined(VAAPI_HEVC_VULKAN_LINK_SUBMIT) \
      || defined(VAAPI_HEVC_VULKAN_LINK_LEASE) \
      || defined(VAAPI_HEVC_VULKAN_LINK_CACHE)
#define VAAPI_HEVC_VULKAN_ONLY
#ifdef VAAPI_HEVC_VULKAN_LINK_RESOURCES
#define VAAPI_HEVC_VULKAN_WITH_RESOURCES
#endif
#ifdef VAAPI_HEVC_VULKAN_LINK_FRAME
#define VAAPI_HEVC_VULKAN_WITH_FRAME
#endif
#ifdef VAAPI_HEVC_VULKAN_LINK_SUBMIT
#define VAAPI_HEVC_VULKAN_WITH_SUBMIT
#endif
#ifdef VAAPI_HEVC_VULKAN_LINK_LEASE
#define VAAPI_HEVC_VULKAN_WITH_LEASE
#endif
#ifdef VAAPI_HEVC_VULKAN_LINK_CACHE
#define VAAPI_HEVC_VULKAN_WITH_CACHE
#endif
#include "../../../gfx/common/vaapi_hevc_vulkan.c"
#endif
