/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_SPU_INTERNAL_H
#define LIBRETRO_RDVD_SPU_INTERNAL_H

#include <formats/rdvd_spu.h>

#define RDVD_SPU_MAX_BYTES 65535

/* Standalone readers allocate buffer on the first fragment. The overlay
 * embeds the reader and supplies its pending slot at construction. */
struct rdvd_spu_stream
{
   uint64_t pts;
   uint8_t *buffer;
   size_t have;
   size_t expected;
};

#endif
