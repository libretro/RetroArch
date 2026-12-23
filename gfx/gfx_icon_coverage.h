/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef GFX_ICON_COVERAGE_H
#define GFX_ICON_COVERAGE_H

#include <stdint.h>
#include <retro_miscellaneous.h>

/* Each nibble holds four horizontal samples. Menu icons use eight
 * subrows, overlay controls use four each for the fill and ink. */
static INLINE uint32_t gfx_icon_crossing(unsigned x)
{
   return (15u << (x & 3)) & 15u;
}

/* The last sample in each row carries across the pixel boundary. */
static INLINE uint32_t gfx_icon_carry(uint32_t mask)
{
   return ((mask >> 3) & 0x11111111u) * 15u;
}

static INLINE unsigned gfx_icon_samples(uint32_t bits)
{
   bits -= (bits >> 1) & 0x55555555u;
   bits = (bits & 0x33333333u) + ((bits >> 2) & 0x33333333u);
   return (((bits + (bits >> 4)) & 0x0f0f0f0fu) * 0x01010101u) >> 24;
}

#endif
