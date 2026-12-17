/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef RDTS_OUTPUT_H
#define RDTS_OUTPUT_H

#include <formats/rdts.h>

RETRO_BEGIN_DECLS

/* Internal transfer destination. Indices refer to ascending speaker order.
 * Exactly one PCM pointer must hold samples * channels entries. */
struct rdts_output
{
   float *f32;
   int16_t *s16;
   unsigned channels;
   const int *first, *second;
   const float *gain;
};

size_t rdts_decode_mapped(rdts_decoder_t *d, const uint8_t *src, size_t len,
      const struct rdts_output *output, rdts_frame_info_t *info);

RETRO_END_DECLS
#endif
