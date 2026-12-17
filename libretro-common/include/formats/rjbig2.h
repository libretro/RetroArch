/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBRETRO_RJBIG2_H
#define LIBRETRO_RJBIG2_H
#include <stddef.h>
#include <stdint.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
/* Decode a single full-page arithmetic generic region (nominal template 0).
 * Returns caller-owned, MSB-first black bits, with each row byte-aligned. */
uint8_t *rjbig2_decode(const uint8_t *data, size_t length, unsigned width, unsigned height);
RETRO_END_DECLS
#endif
