/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_CSS_DISC_H
#define LIBRETRO_RDVD_CSS_DISC_H
#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
typedef struct rdvd_css_disc rdvd_css_disc_t;
typedef bool (*rdvd_css_disc_cancel_t)(void *opaque);
enum rdvd_css_disc_error
{
   RDVD_CSS_DISC_OK = 0,
   RDVD_CSS_DISC_INVALID,
   RDVD_CSS_DISC_MEMORY,
   RDVD_CSS_DISC_IO,
   RDVD_CSS_DISC_METADATA,
   RDVD_CSS_DISC_KEY,
   RDVD_CSS_DISC_LIMIT,
   RDVD_CSS_DISC_CANCELLED,
   RDVD_CSS_DISC_UNSUPPORTED
};
/* Blocking, opt-in physical DVD-Video setup on the loading/I/O worker.
 * Enumerates VMG/VTS menu and title VOBs, with one standard CSS key per
 * VMGM menu, VTS menu or concatenated VTS title domain, mapped to file extents;
 * authenticates or recovers keys before returning. Closes all device/CDFS
 * handles and this session's AGID. Never changes drive region settings.
 * Only cdrom://...iso is accepted. ISO9660 bridge metadata is required.
 * Bounded to 200 domains and 1024 file extents. Recovery tries at most 256
 * scrambled sectors per domain; a missing
 * verifiable key fails setup. No missing key is deferred to emulation.
 * Up to 64 independently authenticated/recovered candidate keys may resolve
 * other domains only after a 16-byte known-plaintext check or strict bounded
 * MPEG-2 validation proves a complete
 * I picture consumed protected coded bytes. Unknown first domains are deferred
 * until later domains have supplied candidates; ambiguous matches fail.
 * Failure publishes no context; error is optional. Cancellation may be NULL. */
rdvd_css_disc_t *rdvd_css_disc_prepare(const char *physical_iso,
                                       rdvd_css_disc_cancel_t cancel,
                                       void *opaque,
                                       enum rdvd_css_disc_error *error);
/* Immutable context; no allocation, locks, I/O or recovery. Buffer contains
 * complete mutable 2048-byte sectors starting at absolute DVD LBA. Unknown
 * scrambled sectors fail closed. All ranges are checked before mutation;
 * clear sectors outside DVD-Video VOBs pass through unchanged. */
bool rdvd_css_disc_transform(const rdvd_css_disc_t *disc, uint32_t first_lba,
                             void *buffer, size_t bytes);
/* Memory only; no device operations. */
void rdvd_css_disc_free(rdvd_css_disc_t *disc);
RETRO_END_DECLS
#endif
