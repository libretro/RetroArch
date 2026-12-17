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

RETRO_BEGIN_DECLS
/* Four palette indices per byte, low pair first. */
bool rdvd_spu_decode_packed_row(const rdvd_spu_packet_t *packet, unsigned start,
      unsigned width, uint8_t *output, size_t capacity, unsigned *next);
RETRO_END_DECLS

#endif
