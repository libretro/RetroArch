/* Copyright (C) 2026 The RetroArch team
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBRETRO_RJP2_H
#define LIBRETRO_RJP2_H
#include <stdint.h>
#include <stddef.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
/* Single-tile, one-layer, unsubsampled 8-bit grey/RGB Part 1 image.
 * Returns a caller-owned XRGB8888 surface with the requested dimensions. */
uint32_t *rjp2_decode(const uint8_t *src, size_t size, unsigned w, unsigned h);
RETRO_END_DECLS
#endif
