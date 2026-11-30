/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier:
 * GPL-3.0-or-later */
/* The pieces of record_mediacodec.c a test links rather than includes.
 * The command line names them as RECORD_MEDIACODEC_LINK_<piece>; the
 * test's own translation unit ignores those, so it can still include
 * other pieces itself. */
#define RECORD_MEDIACODEC_ONLY
#ifdef RECORD_MEDIACODEC_LINK_ENCODER
#define RECORD_MEDIACODEC_WITH_ENCODER
#endif
#ifdef RECORD_MEDIACODEC_LINK_WORKER
#define RECORD_MEDIACODEC_WITH_WORKER
#endif
#ifdef RECORD_MEDIACODEC_LINK_SURFACE
#define RECORD_MEDIACODEC_WITH_SURFACE
#endif
#ifdef RECORD_MEDIACODEC_LINK_FILE_EDIT
#define RECORD_MEDIACODEC_WITH_FILE_EDIT
#endif
#ifdef RECORD_MEDIACODEC_LINK_GPU_WORKER
#define RECORD_MEDIACODEC_WITH_GPU_WORKER
#endif
#include "../../../record/record_mediacodec.c"
