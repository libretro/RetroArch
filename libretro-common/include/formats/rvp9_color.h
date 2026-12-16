/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RVP9_COLOR_H
#define LIBRETRO_RVP9_COLOR_H
#include <formats/rvp9.h>
#include <formats/rvp9_config.h>

/* Coded/container colour consistency, independent of decoder capabilities. */
static INLINE bool rvp9_color_resolve(const rvp9_hdr *header,
      const video_color_metadata_t *container, video_color_metadata_t *out)
{
   static const unsigned primaries[6] = {0, 0, 1, 6, 7, 9};
   static const unsigned matrices[6] = {0, 6, 1, 6, 7, 9};
   video_color_metadata_t color;
   unsigned matrix, range;
   if (!out)
      return false;
   memset(&color, 0, sizeof(color));
   if (container)
      color = *container;
   memset(out, 0, sizeof(*out));
   if (!header || header->profile < 0 || header->profile > 3
         || (header->profile < 2 ? header->bit_depth != 8
               : (header->bit_depth != 10 && header->bit_depth != 12))
         || header->subsampling_x < 0 || header->subsampling_x > 1
         || header->subsampling_y < 0 || header->subsampling_y > 1
         || ((header->profile & 1)
               ? (header->subsampling_x && header->subsampling_y)
               : (header->subsampling_x != 1 || header->subsampling_y != 1))
         || header->color_range < 0 || header->color_range > 1
         || header->color_space < 0 || header->color_space > 7
         || header->color_space == 6
         || color.range > 2)
      return false;
   if (header->color_space == 7)
   {
      if (header->subsampling_x || header->subsampling_y
            || !header->color_range || (color.matrix && color.matrix != 2)
            || (color.range && color.range != 2)
            || !rvp9_config_merge_value(&color.primaries, 1))
         return false;
      color.matrix = 0;
      color.range = 2;
      *out = color;
      return true;
   }
   matrix = matrices[header->color_space];
   if (header->color_space == 1)
   {
      if ((color.primaries && color.primaries != 2
                && color.primaries != 5 && color.primaries != 6)
            || (color.matrix && color.matrix != 2
                && color.matrix != 5 && color.matrix != 6))
         return false;
      if (color.matrix == 5)
         matrix = 5;
   }
   range = header->color_range ? 2 : 1;
   if ((color.range && color.range != range)
         || (primaries[header->color_space]
               && !rvp9_config_merge_value(&color.primaries,
                     primaries[header->color_space]))
         || (matrix && !rvp9_config_merge_value(&color.matrix, matrix)))
      return false;
   color.range = range;
   *out = color;
   return true;
}
#endif
