/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_DISC_H
#define LIBRETRO_RDVD_DISC_H
#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
#include <formats/rdvd_packet.h>
#include <formats/rdvd_nav.h>
#include <formats/rdvd_css.h>
RETRO_BEGIN_DECLS
typedef struct rdvd_disc rdvd_disc_t;
typedef struct rdvd_disc_info
{
   unsigned titles, title, chapters, chapter;
   unsigned audio_kind, audio_index;
   bool audio_known;
   bool navavailable, raw, physical, game_content;
} rdvd_disc_info_t;
#define RDVD_DISC_AUDIO_UNSUPPORTED 255
/* Blocking setup/read/selection: one I/O worker owns the disc and handles.
 * Paths: cooked ISO/physical ISO URI, VIDEO_TS directory or IFO, or one VOB.
 * ISO9660 bridge filesystems and linear single-angle titles are supported.
 * Navigation and decoder policies remain caller-owned; UDF-only images
 * are unsupported. CSS is handled only in this movie source adapter. */
/* Worker-owned CSS state caches verified VMGM/VTS-menu/VTS-title domain keys
 * across cells and concatenated title files. Cross-domain candidates require
 * a 16-byte known-plaintext check or strict protected-I validation; explicit
 * per-LBA key providers retain priority. Nonstandard intra-domain key changes
 * require such a provider. First-play recovery can probe bounded prefixes of
 * other VOB files without invalidating borrowed management views. */
rdvd_disc_t *rdvd_disc_open(const char *path, unsigned title, unsigned chapter);
/* Loads retained management metadata without implicitly selecting title 1.
 * A standalone VOB sets info.raw and leaves info.navavailable false. */
rdvd_disc_t *rdvd_disc_open_navigation(const char *path);
/* rdvd_nav_loader_t-compatible callback. VMG survives until close; loading
 * a different VTS invalidates previous VTS views. Same-VTS views persist. */
bool rdvd_disc_ifo_view(void *opaque, unsigned title_set, rdvd_ifo_t *view);
/* Opens the location's explicit domain/cell range. Reads stop at that
 * range's EOF; the navigation session chooses the next route/still. */
bool rdvd_disc_route(rdvd_disc_t *disc, const rdvd_nav_location_t *location);
/* Owning worker only. Binary-search title VOBU NAV elapsed times inside a
 * cell, returning the last decode entry at/before cell-relative 90k ticks.
 * Playback cursor is unchanged; scratch sectors are borrowed during reads. */
bool rdvd_disc_time_target(rdvd_disc_t *disc, const rdvd_cell_t *cell,
      uint64_t ticks, uint32_t *sector);
enum rdvd_disc_error
{
   RDVD_DISC_ERROR_NONE = 0,
   RDVD_DISC_ERROR_IO,
   RDVD_DISC_ERROR_METADATA,
   RDVD_DISC_ERROR_UNSUPPORTED,
   RDVD_DISC_ERROR_CSS,
   RDVD_DISC_ERROR_CANCELLED
};
enum rdvd_disc_error rdvd_disc_error(const rdvd_disc_t *disc);
/* Callback runs on the owning worker. ISO/physical LBAs are absolute;
 * folder/VOB LBAs are file-local and absolute is false. Name is a borrowed
 * VOB basename. Keys are retained privately; no key bytes are logged. */
typedef bool (*rdvd_disc_key_provider_t)(void *opaque, const char *name,
                                         uint32_t lba, bool absolute,
                                         uint8_t key[5]);
void rdvd_disc_set_key_provider(rdvd_disc_t *disc,
                                rdvd_disc_key_provider_t provider,
                                void *opaque);
typedef bool (*rdvd_disc_cancel_t)(void *opaque);
/* Optional atomic cancellation observer; checked during reads/recovery. */
void rdvd_disc_set_cancel(rdvd_disc_t *disc, rdvd_disc_cancel_t cancel,
                          void *opaque);
void rdvd_disc_close(rdvd_disc_t *disc);
/* Borrowed metadata; invalidated by select/close. */
const rdvd_disc_info_t *rdvd_disc_info(const rdvd_disc_t *disc);
/* Invalidates the playback cursor. Reset downstream decoders after success.
 * Failure leaves the disc unavailable for further reads; close it. */
bool rdvd_disc_select(rdvd_disc_t *disc, unsigned title, unsigned chapter);
/* Bytes read, zero at title EOF, -1 on error, -2 before a non-contiguous
 * cell/STC transition. Drain and reset downstream decoders on -2, then read
 * again. The caller supplies storage; complete spans read directly into it. */
int64_t rdvd_disc_read(rdvd_disc_t *disc, void *buffer, size_t capacity);
RETRO_END_DECLS
#endif
