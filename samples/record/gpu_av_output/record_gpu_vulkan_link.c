/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
/* The pieces of record_gpu_vulkan.c a test links rather than includes.
 * The command line names them as RECORD_GPU_VULKAN_LINK_<piece>; the
 * test's own translation unit ignores those, so it can still include
 * other pieces itself. */
#define RECORD_GPU_VULKAN_ONLY
#ifdef RECORD_GPU_VULKAN_LINK_WORKER
#define RECORD_GPU_VULKAN_WITH_WORKER
#endif
#ifdef RECORD_GPU_VULKAN_LINK_OUTPUT
#define RECORD_GPU_VULKAN_WITH_OUTPUT
#endif
#ifdef RECORD_GPU_VULKAN_LINK_SESSION
#define RECORD_GPU_VULKAN_WITH_SESSION
#endif
#ifdef RECORD_GPU_VULKAN_LINK_DISPATCH
#define RECORD_GPU_VULKAN_WITH_DISPATCH
#endif
#ifdef RECORD_GPU_VULKAN_LINK_RENDERER
#define RECORD_GPU_VULKAN_WITH_RENDERER
#endif
#ifdef RECORD_GPU_VULKAN_LINK_HEVC_WORKER
#define RECORD_GPU_VULKAN_WITH_HEVC_WORKER
#endif
#ifdef RECORD_GPU_VULKAN_LINK_HEVC_SESSION
#define RECORD_GPU_VULKAN_WITH_HEVC_SESSION
#endif
#ifdef RECORD_GPU_VULKAN_LINK_HEVC_DISPATCH
#define RECORD_GPU_VULKAN_WITH_HEVC_DISPATCH
#endif
#include "../../../record/record_gpu_vulkan.c"
