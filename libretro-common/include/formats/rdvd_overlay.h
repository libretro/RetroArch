/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_OVERLAY_H
#define LIBRETRO_RDVD_OVERLAY_H
#include <formats/rdvd_packet.h>
#include <formats/rdvd_spu.h>
RETRO_BEGIN_DECLS

typedef struct rdvd_overlay rdvd_overlay_t;
enum rdvd_overlay_result
{
   RDVD_OVERLAY_ERROR = -1,
   RDVD_OVERLAY_MORE = 0,
   RDVD_OVERLAY_READY = 1,
   RDVD_OVERLAY_BUSY = 2
};
/* One session worker owns all calls. No I/O, clock reads, locks or waits.
 * Storage is bounded for DVD 720x576 and allocated only at construction.
 * Time arguments use the caller's monotonic 90-kHz playback timeline;
 * map PES timestamps onto that timeline before feeding SPU data. */
rdvd_overlay_t *rdvd_overlay_new(void);
void rdvd_overlay_free(rdvd_overlay_t *overlay);
void rdvd_overlay_reset(rdvd_overlay_t *overlay, uint64_t epoch);
/* A selected SPU stream changed within the current navigation epoch.
 * Retires its assembly/bitmap/control state while retaining palette,
 * timeline, inherited HLI, selection and any undrained button action. */
void rdvd_overlay_stream_reset(rdvd_overlay_t *overlay);
/* Palette words have DVD {reserved,Y,Cr,Cb} byte order. */
void rdvd_overlay_palette(rdvd_overlay_t *overlay, const uint32_t palette[16]);
void rdvd_overlay_subtitles(rdvd_overlay_t *overlay, bool enabled);
/* Payload begins after the selected DVD substream ID. Input is borrowed
 * only for this call. One complete future unit may be pending; BUSY
 * consumes zero bytes, and the caller must retry after advancing time.
 * Repeat for any unconsumed suffix. Epoch mismatch is an error. */
enum rdvd_overlay_result rdvd_overlay_feed(rdvd_overlay_t *overlay,
                                           const uint8_t *data, size_t size,
                                           uint64_t pts, uint64_t epoch,
                                           size_t *consumed);
/* PCI state is retained across PES reuse and HLI inheritance modes.
 * now maps its 32-bit timing fields to the playback timeline. */
bool rdvd_overlay_pci(rdvd_overlay_t *overlay, const rdvd_packet_t *packet,
                      uint64_t now, uint64_t epoch);
/* Applies all due control sequences. False rejects stale epochs or bad
 * data. Recomposition may be requested even with no new video frame. */
bool rdvd_overlay_tick(rdvd_overlay_t *overlay, uint64_t now, uint64_t epoch);
unsigned rdvd_overlay_selected(const rdvd_overlay_t *overlay);
/* Changes only when presentation/selection state is updated, not on
 * ordinary time ticks. Compare for inequality (unsigned wrap is allowed). */
unsigned rdvd_overlay_revision(const rdvd_overlay_t *overlay);
/* Explicit zero-based PCI display group (normal/letterbox/pan-scan).
 * Selection numbers remain one-based within the chosen group. */
bool rdvd_overlay_group(rdvd_overlay_t *overlay, unsigned group);
bool rdvd_overlay_select(rdvd_overlay_t *overlay, unsigned button);
bool rdvd_overlay_move(rdvd_overlay_t *overlay,
                       enum rdvd_button_direction direction);
bool rdvd_overlay_point(rdvd_overlay_t *overlay, unsigned x, unsigned y);
bool rdvd_overlay_activate(rdvd_overlay_t *overlay);
/* One-shot forced/auto/Enter action. Copies the eight-byte VM command.
 * Drain after every input/PCI/tick operation before processing another
 * action; this single-owner slot retains at most one action. */
bool rdvd_overlay_command(rdvd_overlay_t *overlay, uint8_t command[8]);
/* Copies immutable XRGB8888 base into caller output, then composites SPU
 * and selected/action highlights. Strides are pixels. Overlapping storage
 * is rejected, so still-menu recomposition cannot compound old alpha.
 * width<=720,height<=576. RLE is validated/decoded by tick; malformed data
 * makes the session fail until reset. Render allocates nothing. */
bool rdvd_overlay_render(rdvd_overlay_t *overlay, const uint32_t *base,
                         size_t base_stride, uint32_t *output,
                         size_t output_stride, unsigned width, unsigned height);
RETRO_END_DECLS
#endif
