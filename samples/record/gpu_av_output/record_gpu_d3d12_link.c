/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later */
/* The pieces of record_gpu_d3d12.c a test links rather than includes.
 * The command line names them as RECORD_GPU_D3D12_LINK_<piece>; the
 * test's own translation unit ignores those, so it can still include
 * other pieces itself. */
#define RECORD_GPU_D3D12_ONLY
#ifdef RECORD_GPU_D3D12_LINK_CAPTURE
#define RECORD_GPU_D3D12_WITH_CAPTURE
#endif
#ifdef RECORD_GPU_D3D12_LINK_WORKER
#define RECORD_GPU_D3D12_WITH_WORKER
#endif
#ifdef RECORD_GPU_D3D12_LINK_OUTPUT
#define RECORD_GPU_D3D12_WITH_OUTPUT
#endif
#ifdef RECORD_GPU_D3D12_LINK_SESSION
#define RECORD_GPU_D3D12_WITH_SESSION
#endif
#ifdef RECORD_GPU_D3D12_LINK_DISPATCH
#define RECORD_GPU_D3D12_WITH_DISPATCH
#endif
#include "../../../record/record_gpu_d3d12.c"
