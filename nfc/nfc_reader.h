/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2026 - The RetroArch team
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef __NFC_READER_H
#define __NFC_READER_H

#include <boolean.h>
#include <retro_common_api.h>
#include <libretro.h>

RETRO_BEGIN_DECLS

/* The reader behind RETRO_ENVIRONMENT_GET_NFC_INTERFACE: one tag, served
 * from a tag file or, with no file placed, from a physical reader.
 * Main thread only. */

#define NFC_READER_FLAG_REQUESTED (1 << 0) /* the core has the interface */
#define NFC_READER_FLAG_TAG       (1 << 1) /* a tag file is on the reader */
#define NFC_READER_FLAG_HARDWARE  (1 << 2) /* a physical reader is in use */

/* A physical reader for NFC Forum Type 1 and 2 and MIFARE Classic tags. The
 * reader's worker thread calls everything but wake, and each call waits
 * no longer than a bound of its own. */
typedef struct nfc_transport
{
   /* Makes the handle the calls below take; reaches for no adapter yet. */
   void *(*open)(void);
   /* On either thread, once nothing else is in a call. */
   void (*close)(void *io);
   /* Looks for a tag afresh: 1 with its @uid and @sak, 2 for a Type 1
    * tag with the first four bytes of its UID, 0 with none in the
    * field, -1 if woken. */
   int (*detect)(void *io, uint8_t *uid, unsigned *uid_len, uint8_t *sak);
   bool (*connect)(void *io);
   void (*disconnect)(void *io);
   /* Sends one command to the connected tag, without its checksum: the
    * bytes of its reply, 0 for a reply with none, -1 on failure. */
   int (*transceive)(void *io, const uint8_t *tx, unsigned tx_len,
         uint8_t *rx, unsigned rx_cap);
   /* One block of the connected MIFARE Classic, authenticated with @key:
    * six bytes, then 0 for key A or 1 for key B. */
   bool (*mifare_read)(void *io, unsigned block, const uint8_t *key,
         uint8_t *data);
   bool (*mifare_write)(void *io, unsigned block, const uint8_t *key,
         const uint8_t *data);
   /* The wait between two looks. */
   void (*idle)(void *io);
   /* Main thread: ends a detect or idle wait early. Never blocks. */
   void (*wake)(void *io);
} nfc_transport_t;

/* @held is asked on each get_tag and commit; while it returns true the
 * reader is empty to the core. May be NULL. */
bool nfc_reader_get_interface(struct retro_nfc_interface *iface,
      bool (*held)(void));

/* Puts the tag file at @path on the reader, in place of any tag there.
 * On failure (not a tag file, unreadable) the reader is left as it was. */
bool nfc_reader_place(const char *path);

/* Takes the tag off and stores what the core committed to its file. */
void nfc_reader_remove(void);

/* NFC_READER_FLAG_* */
unsigned nfc_reader_flags(void);

#ifdef HAVE_NFC_LINUX
extern const nfc_transport_t nfc_transport_linux;
#endif

/* Starts serving tags from @io on a worker thread; true if it is, or
 * already was, in use. Stopping never waits for the worker. */
bool nfc_reader_hw_start(const nfc_transport_t *io);
void nfc_reader_hw_stop(void);

/* Core unload: takes the tag off, lets the physical reader go and
 * forgets the core. */
void nfc_reader_deinit(void);

RETRO_END_DECLS

#endif
