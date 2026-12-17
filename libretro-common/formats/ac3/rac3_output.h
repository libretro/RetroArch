/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RAC3_OUTPUT_H
#define RAC3_OUTPUT_H

#include <formats/rac3.h>

RETRO_BEGIN_DECLS

/* Transfer-only routing. Each output selects one native channel with
 * gain. The same source can feed multiple destinations. */
struct rac3_output_map
{
   unsigned channels;
   const int *source;
   const float *gain;
};

size_t rac3_decode_mapped(rac3_decoder_t *d, const uint8_t *src, size_t len,
      float *out, int16_t *out16, const struct rac3_output_map *map,
      rac3_frame_info_t *info);

RETRO_END_DECLS
#endif
