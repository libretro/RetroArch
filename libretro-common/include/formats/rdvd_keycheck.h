/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#ifndef LIBRETRO_RDVD_KEYCHECK_H
#define LIBRETRO_RDVD_KEYCHECK_H
#include <stdint.h>
#include <boolean.h>
#include <retro_common_api.h>
RETRO_BEGIN_DECLS
typedef struct rdvd_keycheck rdvd_keycheck_t;
typedef bool (*rdvd_keycheck_read_t)(void *opaque, uint32_t lba,
      uint8_t sector[2048]);
typedef bool (*rdvd_keycheck_cancel_t)(void *opaque);
enum rdvd_keycheck_result
{
   RDVD_KEYCHECK_VALID = 0,
   RDVD_KEYCHECK_INVALID,
   RDVD_KEYCHECK_IO,
   RDVD_KEYCHECK_CANCELLED
};
/* Setup/worker only. Owns reusable decoder/buffers, never retains a key.
 * Content validation is not a cryptographic authenticator. The caller must
 * obtain candidate keys independently from authentication or key recovery. */
rdvd_keycheck_t *rdvd_keycheck_new(void);
void rdvd_keycheck_free(rdvd_keycheck_t *check);
void rdvd_keycheck_reset(rdvd_keycheck_t *check);
/* Probe up to the bounded range (1..256, no LBA wrap), decrypt
 * private copies, and reject decoder errors/skipped pictures before proof.
 * Stops at the first qualifying I frame, before parsing later picture headers. Requires
 * encrypted intra-block bytes in a fully coded, legal DVD I frame.
 * Encrypted PES-cross-sector layouts and field-only streams
 * conservatively fail. Cancellation is checked between sectors/packets.
 * The range must start at a sequence/I-picture boundary. No decoder flush
 * fabricates success from truncated input; completed pictures need a real
 * following start code. Reader owns the meaning of its LBA namespace. */
enum rdvd_keycheck_result rdvd_keycheck_verify(rdvd_keycheck_t *check,
      rdvd_keycheck_read_t read, void *opaque, const uint8_t key[5],
      uint32_t first, unsigned count, rdvd_keycheck_cancel_t cancel,
      void *cancel_opaque);
RETRO_END_DECLS
#endif
