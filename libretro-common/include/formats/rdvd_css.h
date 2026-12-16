/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_CSS_H
#define LIBRETRO_RDVD_CSS_H

#include <stddef.h>
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

typedef struct rdvd_css rdvd_css_t;
typedef uint8_t rdvd_css_key_t[5];
enum rdvd_css_direction
{
   RDVD_CSS_NONE,
   RDVD_CSS_READ,
   RDVD_CSS_WRITE
};
/* One I/O worker owns the session. A successful transport reports the
 * actual transfer length. No retries, region writes or borrowed AGIDs. */
typedef bool (*rdvd_css_command_t)(void *opaque, const uint8_t cdb[12],
                                   enum rdvd_css_direction direction,
                                   void *data, size_t size,
                                   size_t *transferred);

rdvd_css_t *rdvd_css_new(rdvd_css_command_t command, void *opaque);
/* Invalidates only this session's owned AGID; may perform device I/O. */
void rdvd_css_free(rdvd_css_t *css);
/* Caller supplies a fresh ten-byte host challenge. Failure cleans up AGID. */
bool rdvd_css_authenticate(rdvd_css_t *css, const uint8_t challenge[10]);
/* Recover the disc key using supplied player keys. NULL/zero uses the
 * published interoperability-key set documented in the provenance file.
 * A matching disc-key self-check is mandatory. */
bool rdvd_css_disc_key(rdvd_css_t *css, const rdvd_css_key_t *player_keys,
                       size_t count);
/* Absolute DVD logical sector. Clear titles return a zero key; failure
 * never publishes an unverified/missing key. */
bool rdvd_css_title_key(rdvd_css_t *css, uint32_t lba, uint8_t key[5]);

/* Pure cipher primitives. Authentication kinds: 0=key1, 1=key2, 2=bus;
 * variants 0..31. Output may alias input. */
bool rdvd_css_auth_key(unsigned kind, unsigned variant,
                       const uint8_t challenge[10], uint8_t key[5]);
bool rdvd_css_decrypt_key(bool title, const uint8_t key[5],
                          const uint8_t encrypted[5], uint8_t clear[5]);
/* Classifies a complete DVD sector. A system header/NAV/padding stream
 * has no PES scrambling field at byte20 and is never classified as CSS. */
bool rdvd_css_sector_encrypted(const uint8_t sector[2048]);
/* In-place full-sector operation. Clear sectors need no key; encrypted
 * sectors require a supplied five-byte key. Clears PES scrambling bits
 * only after successful descrambling. This cipher primitive assumes the
 * DVD PES header layout; classify source sectors with the helper above. */
bool rdvd_css_unscramble(uint8_t sector[2048], const uint8_t key[5]);

/* Known plaintext must span at least 16 bytes at offset >=128 and fit the
 * encrypted sector. Bounded 2^18 register/carry pairs, full-span verification,
 * unique key required. No I/O/heap. Output must not overlap inputs. */
bool rdvd_css_recover_title_key(const uint8_t sector[2048], size_t offset,
                                const uint8_t *plaintext, size_t bytes,
                                uint8_t key[5]);
/* Try MPEG repetition, a padding PES header and trailing FF padding. At most
 * three searches (3*2^18 register/carry pairs total). False means this
 * sector supplies no known key; each result requires unique verification. */
bool rdvd_css_recover_sector_key(const uint8_t sector[2048], uint8_t key[5]);
/* Cheap check of an independently authenticated/recovered candidate against
 * those same three explicit sixteen-byte plaintext hypotheses. No key search,
 * mutation, heap or I/O. False is not evidence that a different key is absent;
 * callers must still recover new keys when their candidate pool fails.
 * As with recovery, classify source sectors separately before using hints. */
bool rdvd_css_check_sector_key(const uint8_t sector[2048],
      const uint8_t key[5]);

/* Images lack the drive's key transport. The caller must supply a key
 * provider or an explicit map; absence is an error, never cleartext. */
typedef bool (*rdvd_css_title_key_t)(void *opaque, uint32_t lba,
                                     uint8_t key[5]);
typedef struct rdvd_css_key_range
{
   uint32_t first_lba, last_lba;
   rdvd_css_key_t key;
} rdvd_css_key_range_t;
bool rdvd_css_key_lookup(const rdvd_css_key_range_t *ranges, size_t count,
                         uint32_t lba, uint8_t key[5]);

RETRO_END_DECLS
#endif
