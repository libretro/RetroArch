/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_DTS_H
#define LIBRETRO_RDVD_DTS_H
#include <formats/rdvd_packet.h>
#include <formats/rdts.h>
RETRO_BEGIN_DECLS
/* Maximum 16384-byte core expanded into 14-bit words, rounded even. */
#define RDVD_DTS_BUFFER_BYTES 18726

typedef struct rdvd_dts
{
   const uint8_t *input;
   size_t remaining;
   uint8_t *buffer;
   size_t used;
   unsigned index;
   bool synchronized;
   bool borrowing;
   bool failed;
} rdvd_dts_t;

typedef struct rdvd_dts_frame
{
   const uint8_t *data;
   size_t size;
   rdts_frame_info_t info;
} rdvd_dts_frame_t;

enum rdvd_dts_result
{
   RDVD_DTS_MORE = 0,
   RDVD_DTS_FRAME,
   RDVD_DTS_ERROR
};

/* Available with HAVE_RDTS_DECODER. Core frames only; no DTS-HD extensions.
 * Caller owns at least BUFFER_BYTES of assembly storage, separate from PES
 * input. A single owner feeds one selected substream in uninterrupted order.
 * Whole frames borrow PES input; only spanning frames copy into storage. */
bool rdvd_dts_init(rdvd_dts_t *audio, unsigned index,
      uint8_t *buffer, size_t capacity);
/* Invalidates frames and drops fragments. Required after seek/discontinuity. */
void rdvd_dts_reset(rdvd_dts_t *audio);
/* Drain next to MORE before feeding again or releasing PES input. Other
 * substreams must be filtered by the caller. The first access-unit pointer
 * establishes initial sync; subsequent bytes must remain continuous. */
bool rdvd_dts_feed(rdvd_dts_t *audio, const rdvd_packet_t *packet);
/* Frames expire at next/feed/reset. Header framing is not CRC validation or
 * decoding. ERROR is sticky until reset; MORE with used != 0 at EOF is a
 * truncated frame. Neither call allocates, waits or performs I/O. */
enum rdvd_dts_result rdvd_dts_next(rdvd_dts_t *audio,
      rdvd_dts_frame_t *frame);
RETRO_END_DECLS
#endif
