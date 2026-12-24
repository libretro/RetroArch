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

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <streams/file_stream.h>

#include "nfc_reader.h"
#include "../verbosity.h"

/* Largest tag file taken: MIFARE Classic 4K */
#define NFC_READER_FILE_MAX 4096

typedef struct nfc_reader
{
   /* One allocation: the file's bytes, zeros up to the tag's size where
    * the file is shorter, then the path. NULL with no tag. */
   uint8_t *data;
   bool (*held)(void);
   uint32_t file_size;
   uint32_t size;
   uint32_t serial;
   enum retro_nfc_tag_type type;
   bool requested;
   bool dirty;
} nfc_reader_t;

static nfc_reader_t nfc_reader_st;

#define NFC_READER_PATH(rd) ((const char*)(rd)->data + \
      ((rd)->file_size > (rd)->size ? (rd)->file_size : (rd)->size))

/* The tag a dump of @file_size bytes holds: its memory size, 0 if no tag
 * has a dump of that size. */
static uint32_t nfc_reader_tag_size(uint32_t file_size,
      enum retro_nfc_tag_type *type)
{
   switch (file_size)
   {
      case 64:   /* MIFARE Ultralight */
      case 180:  /* NTAG213 */
      case 540:  /* NTAG215 */
      case 924:  /* NTAG216 */
         *type = RETRO_NFC_TAG_TYPE2;
         return file_size;
      case 532:  /* NTAG215 without its password pages */
      case 572:  /* NTAG215 followed by its signature */
         *type = RETRO_NFC_TAG_TYPE2;
         return 540;
      case 320:  /* MIFARE Mini */
      case 1024: /* MIFARE Classic 1K */
      case 4096: /* MIFARE Classic 4K */
         *type = RETRO_NFC_TAG_MIFARE_CLASSIC;
         return file_size;
      default:
         break;
   }
   return 0;
}

static void nfc_reader_flush(nfc_reader_t *rd)
{
   if (!rd->dirty)
      return;
   rd->dirty = false;
   if (!filestream_write_file_atomic(NFC_READER_PATH(rd),
            rd->data, rd->file_size))
      RARCH_WARN("[NFC] Failed to write \"%s\".\n", NFC_READER_PATH(rd));
}

static bool RETRO_CALLCONV nfc_reader_get_tag(struct retro_nfc_tag *tag)
{
   nfc_reader_t *rd = &nfc_reader_st;
   if (!tag || !rd->data || (rd->held && rd->held()))
      return false;
   tag->data   = rd->data;
   tag->size   = rd->size;
   tag->serial = rd->serial;
   tag->type   = rd->type;
   return true;
}

static bool RETRO_CALLCONV nfc_reader_commit(uint32_t serial,
      uint32_t offset, uint32_t len)
{
   nfc_reader_t *rd = &nfc_reader_st;
   if (     !rd->data
         || serial != rd->serial
         || !len
         || offset >= rd->size
         || len > rd->size - offset
         || (rd->held && rd->held()))
      return false;
   rd->dirty = true;
   return true;
}

bool nfc_reader_get_interface(struct retro_nfc_interface *iface,
      bool (*held)(void))
{
   nfc_reader_t *rd = &nfc_reader_st;
   if (!iface || !iface->interface_version)
      return false;
   iface->interface_version = RETRO_NFC_INTERFACE_VERSION;
   iface->get_tag           = nfc_reader_get_tag;
   iface->commit            = nfc_reader_commit;
   rd->held                 = held;
   rd->requested            = true;
   return true;
}

bool nfc_reader_place(const char *path)
{
   nfc_reader_t *rd              = &nfc_reader_st;
   enum retro_nfc_tag_type type  = RETRO_NFC_TAG_UNKNOWN;
   uint8_t *data                 = NULL;
   uint32_t file_size            = 0;
   uint32_t size                 = 0;
   size_t path_size;
   int64_t len;
   RFILE *file;

   if (!path || !*path)
      return false;

   /* The file may be the one on the reader */
   if (rd->data)
      nfc_reader_flush(rd);

   if (!(file = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
      return false;

   len = filestream_get_size(file);
   if (len > 0 && len <= NFC_READER_FILE_MAX)
   {
      file_size = (uint32_t)len;
      size      = nfc_reader_tag_size(file_size, &type);
   }
   if (size)
   {
      uint32_t held_size = file_size > size ? file_size : size;
      path_size          = strlen(path) + 1;
      if ((data = (uint8_t*)calloc(1, held_size + path_size)))
      {
         if (filestream_read(file, data, file_size) == (int64_t)file_size)
            memcpy(data + held_size, path, path_size);
         else
         {
            free(data);
            data = NULL;
         }
      }
   }
   filestream_close(file);

   if (!data)
      return false;

   free(rd->data);
   rd->data      = data;
   rd->file_size = file_size;
   rd->size      = size;
   rd->type      = type;
   rd->dirty     = false;
   if (!++rd->serial)
      rd->serial = 1;
   return true;
}

void nfc_reader_remove(void)
{
   nfc_reader_t *rd = &nfc_reader_st;
   if (!rd->data)
      return;
   nfc_reader_flush(rd);
   free(rd->data);
   rd->data = NULL;
}

unsigned nfc_reader_flags(void)
{
   const nfc_reader_t *rd = &nfc_reader_st;
   return (rd->requested ? NFC_READER_FLAG_REQUESTED : 0)
        | (rd->data      ? NFC_READER_FLAG_TAG       : 0);
}

void nfc_reader_deinit(void)
{
   nfc_reader_remove();
   nfc_reader_st.held      = NULL;
   nfc_reader_st.requested = false;
}
