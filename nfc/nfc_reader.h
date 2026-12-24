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
 * from a tag file. Main thread only. */

#define NFC_READER_FLAG_REQUESTED (1 << 0) /* the core has the interface */
#define NFC_READER_FLAG_TAG       (1 << 1) /* a tag is on the reader */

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

/* Core unload: takes the tag off and forgets the core. */
void nfc_reader_deinit(void);

RETRO_END_DECLS

#endif
