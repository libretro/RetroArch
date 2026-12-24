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
#ifdef HAVE_THREADS
#include <retro_atomic.h>
#include <retro_spsc.h>
#include <rthreads/rthreads.h>
#endif

#include "nfc_reader.h"
#include "../verbosity.h"

/* Largest tag file taken: MIFARE Classic 4K */
#define NFC_READER_FILE_MAX 4096

/* Where the tag the core was last given came from */
enum nfc_reader_source
{
   NFC_READER_SOURCE_NONE = 0,
   NFC_READER_SOURCE_FILE,
   NFC_READER_SOURCE_HW
};

#ifdef HAVE_THREADS
#define NFC_HW_TAG_MAX     4096 /* MIFARE Classic 4K */
#define NFC_HW_PAGE        4
#define NFC_HW_BLOCK       16
#define NFC_HW_FAST_PAGES  16   /* pages a FAST_READ asks for */
#define NFC_HW_T1_BLOCK    8
#define NFC_HW_T1_SIZE     512  /* Topaz 512 */
#define NFC_HW_T1_SEGMENT  128  /* what an RSEG reads */
/* A Type 1 command: its code, an address, 8 bytes, the UID's first 4 */
#define NFC_HW_T1_CMD      14
#define NFC_HW_DIRTY       4    /* in nfc_hw::middle: not taken yet */
/* A write: generation, page or block, its bytes */
#define NFC_HW_WRITE_SIZE  20
/* Every page or block of the largest tag, once */
#define NFC_HW_WRITES_SIZE 8192
#define NFC_HW_SECTORS_MAX 40
#define NFC_HW_KEY_SIZE    7    /* struct retro_nfc_mifare_key */
/* An unlock: generation, sector count, a key for each sector */
#define NFC_HW_UNLOCK_SIZE (8 + NFC_HW_SECTORS_MAX * NFC_HW_KEY_SIZE)

#define NFC_HW_CLASSIC_SECTORS(size) \
      ((size) == 4096 ? 40u : (uint32_t)(size) / 64u)
#define NFC_HW_CLASSIC_SECTOR(block) \
      ((block) < 128 ? (block) / 4 : 32 + ((block) - 128) / 16)
#define NFC_HW_CLASSIC_TRAILER(block) \
      ((block) < 128 ? ((block) & 3) == 3 : (((block) - 128) & 15) == 15)

typedef struct nfc_hw_image
{
   uint32_t gen;
   uint32_t size;
   uint8_t uid[10];
   uint8_t uid_len;
   bool classic;
   bool type1;
   bool locked;                  /* a MIFARE Classic not read yet */
   uint8_t data[NFC_HW_TAG_MAX];
} nfc_hw_image_t;

/* A tag's memory goes from the worker to the main thread through three
 * images: the worker fills the one it holds and swaps it with the
 * middle one, the main thread swaps the one it lends the core with the
 * middle one. Neither waits, and neither writes what the other holds. */
typedef struct nfc_hw
{
   const nfc_transport_t *io;
   void *io_data;
   retro_spsc_t writes;          /* main thread to worker */
   retro_spsc_t unlocks;         /* main thread to worker */
   retro_atomic_int_t middle;    /* image index | NFC_HW_DIRTY */
   retro_atomic_int_t state;     /* generation << 1 | tag present */
   retro_atomic_int_t stop;
   retro_atomic_int_t refs;      /* main thread and worker */
   /* Worker */
   uint32_t gen;
   uint32_t size;
   unsigned back;
   uint8_t uid[10];
   uint8_t uid_len;
   uint8_t slow_uid[10];         /* its FAST_READ or RSEG failed */
   uint8_t keys[NFC_HW_SECTORS_MAX * NFC_HW_KEY_SIZE];
   bool present;
   bool classic;
   bool type1;
   bool locked;
   bool slow;
   /* Main thread */
   unsigned front;
   nfc_hw_image_t image[3];
} nfc_hw_t;
#endif

typedef struct nfc_reader
{
   /* One allocation: the file's bytes, zeros up to the tag's size where
    * the file is shorter, then the path. NULL with no tag file. */
   uint8_t *data;
   bool (*held)(void);
#ifdef HAVE_THREADS
   nfc_hw_t *hw;
#endif
   uint32_t file_size;
   uint32_t size;
   uint32_t file_id;             /* differs for each file placed */
   uint32_t source_id;           /* file_id or the generation served */
   uint32_t serial;
   enum retro_nfc_tag_type type;
   enum nfc_reader_source source;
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
      case 512:  /* Topaz 512 */
         *type = RETRO_NFC_TAG_TYPE1;
         return file_size;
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

#ifdef HAVE_THREADS
static void nfc_hw_release(nfc_hw_t *hw)
{
   if (retro_atomic_fetch_sub_int(&hw->refs, 1) != 1)
      return;
   hw->io->close(hw->io_data);
   retro_spsc_free(&hw->writes);
   retro_spsc_free(&hw->unlocks);
   free(hw);
}

/* What a core may store to. On a Type 2 tag not the UID, lock and
 * capability pages at the start, nor the lock and configuration pages
 * an NTAG21x ends with; on a MIFARE Classic not the manufacturer block,
 * nor a sector's trailer with its keys and access bits; on a Type 1 tag
 * not the UID block, the reserved one, nor the two with the lock bytes.
 * A wrong byte in any of those locks a tag for good. */
static bool nfc_hw_unit_writable(const nfc_hw_image_t *img, uint32_t unit)
{
   uint32_t pages;
   if (img->classic)
      return unit && !NFC_HW_CLASSIC_TRAILER(unit);
   if (img->type1)
      return unit && (unit < 0xd || unit > 0xf);
   pages = img->size / NFC_HW_PAGE;
   if (img->size == 180 || img->size == 540 || img->size == 924)
      pages -= 5;
   return unit >= 4 && unit < pages;
}

/* Worker: the image the worker holds is the tag in the field from now */
static void nfc_hw_publish(nfc_hw_t *hw, nfc_hw_image_t *img)
{
   if (!++hw->gen)
      hw->gen = 1;
   img->gen     = hw->gen;
   img->size    = hw->size;
   img->classic = hw->classic;
   img->type1   = hw->type1;
   img->locked  = hw->locked;
   img->uid_len = hw->uid_len;
   memcpy(img->uid, hw->uid, sizeof(img->uid));
   hw->back     = (unsigned)retro_atomic_exchange_int(
         &hw->middle, (int)(hw->back | NFC_HW_DIRTY)) & 3;
   hw->present  = true;
   retro_atomic_store_release_int(&hw->state, (int)((hw->gen << 1) | 1));
}

/* Worker: the connected Type 2 tag's memory into @img, false if the tag
 * did not answer throughout. */
static bool nfc_hw_read(nfc_hw_t *hw, nfc_hw_image_t *img)
{
   uint8_t cmd[3];
   uint8_t head[16];
   uint32_t pages;
   uint32_t page = 0;

   cmd[0] = 0x30; /* READ: four pages from the one named */
   cmd[1] = 0;
   if (hw->io->transceive(hw->io_data, cmd, 2, head, sizeof(head))
         != (int)sizeof(head))
      return false;

   /* The capability container gives the size in units of 8 bytes past
    * the first four pages; a tag without one is taken for an NTAG215,
    * which is what figures with their own bytes there are. */
   hw->size = 540;
   if (head[12] == 0xE1)
   {
      switch (head[14])
      {
         case 0x06:
            hw->size = 64;
            break;
         case 0x12:
            hw->size = 180;
            break;
         case 0x6D:
            hw->size = 924;
            break;
         default:
            break;
      }
   }
   pages = hw->size / NFC_HW_PAGE;

   while (page < pages)
   {
      uint32_t count = pages - page;
      int want, got;
      if (!hw->slow)
      {
         if (count > NFC_HW_FAST_PAGES)
            count = NFC_HW_FAST_PAGES;
         cmd[0] = 0x3A; /* FAST_READ: first page to last */
         cmd[1] = (uint8_t)page;
         cmd[2] = (uint8_t)(page + count - 1);
         want   = (int)(count * NFC_HW_PAGE);
         got    = hw->io->transceive(hw->io_data, cmd, 3,
               img->data + page * NFC_HW_PAGE, (unsigned)want);
         if (got != want)
         {
            /* A refused command halts the tag: the next look reads
             * it with READ */
            hw->slow = true;
            memcpy(hw->slow_uid, hw->uid, sizeof(hw->slow_uid));
            return false;
         }
      }
      else
      {
         /* READ wraps to page 0 past the last page */
         if (count > 4)
            count = 4;
         cmd[0] = 0x30;
         cmd[1] = (uint8_t)page;
         if (hw->io->transceive(hw->io_data, cmd, 2, head, sizeof(head))
               != (int)sizeof(head))
            return false;
         memcpy(img->data + page * NFC_HW_PAGE, head, count * NFC_HW_PAGE);
      }
      page += count;
   }
   return true;
}

/* Worker: a Type 1 command to the connected tag, which answers with the
 * address and then its bytes: whether @len of them came, into @out */
static bool nfc_hw_type1(nfc_hw_t *hw, unsigned code, unsigned address,
      const uint8_t *data, uint8_t *out, unsigned len)
{
   uint8_t cmd[NFC_HW_T1_CMD];
   uint8_t reply[1 + NFC_HW_T1_SEGMENT];
   cmd[0] = (uint8_t)code;
   cmd[1] = (uint8_t)address;
   if (data)
      memcpy(cmd + 2, data, NFC_HW_T1_BLOCK);
   else
      memset(cmd + 2, 0, NFC_HW_T1_BLOCK);
   memcpy(cmd + 10, hw->uid, 4);
   if (     hw->io->transceive(hw->io_data, cmd, sizeof(cmd), reply, len + 1)
            != (int)(len + 1)
         || reply[0] != (uint8_t)address)
      return false;
   memcpy(out, reply + 1, len);
   return true;
}

/* Worker: the connected Type 1 tag's memory into @img, false if it is
 * no Topaz 512 or did not answer throughout. */
static bool nfc_hw_read_type1(nfc_hw_t *hw, nfc_hw_image_t *img)
{
   uint8_t rid[7];
   uint8_t id[6];
   unsigned i;

   /* RID: the header ROM says which kind, 1 in its high half for a Type
    * 1 tag and anything but 1 in its low half for one with more than
    * the 120 bytes of a static one */
   memset(rid, 0, sizeof(rid));
   rid[0] = 0x78;
   if (     hw->io->transceive(hw->io_data, rid, sizeof(rid), id, sizeof(id))
            != (int)sizeof(id)
         || (id[0] >> 4) != 1
         || (id[0] & 0xf) == 1)
      return false;
   hw->size = NFC_HW_T1_SIZE;

   if (!hw->slow)
   {
      /* RSEG: a segment of 16 blocks */
      for (i = 0; i < NFC_HW_T1_SIZE / NFC_HW_T1_SEGMENT; i++)
      {
         if (nfc_hw_type1(hw, 0x10, i << 4, NULL,
                  img->data + i * NFC_HW_T1_SEGMENT, NFC_HW_T1_SEGMENT))
            continue;
         /* A reader that does not pass it on: the next look reads the
          * tag a block at a time */
         hw->slow = true;
         memcpy(hw->slow_uid, hw->uid, sizeof(hw->slow_uid));
         return false;
      }
      return true;
   }
   /* READ8: one block */
   for (i = 0; i < NFC_HW_T1_SIZE / NFC_HW_T1_BLOCK; i++)
      if (!nfc_hw_type1(hw, 0x02, i, NULL,
               img->data + i * NFC_HW_T1_BLOCK, NFC_HW_T1_BLOCK))
         return false;
   return true;
}

/* Worker: the MIFARE Classic in the field read with the keys the core
 * gave for it, if it gave any since the last look. The image has the
 * keys where a tag keeps them to itself, as a dump has. */
static void nfc_hw_unlock(nfc_hw_t *hw)
{
   uint8_t rec[NFC_HW_UNLOCK_SIZE];
   nfc_hw_image_t *img = &hw->image[hw->back];
   uint32_t blocks     = hw->size / NFC_HW_BLOCK;
   uint32_t block;
   bool have           = false;

   while (retro_spsc_read(&hw->unlocks, rec, sizeof(rec)) == sizeof(rec))
   {
      uint32_t gen;
      memcpy(&gen, rec, sizeof(gen));
      if (gen != hw->gen || rec[4] != NFC_HW_CLASSIC_SECTORS(hw->size))
         continue;
      memcpy(hw->keys, rec + 8, sizeof(hw->keys));
      have = true;
   }
   if (!have || !hw->io->connect(hw->io_data))
      return;

   for (block = 0; block < blocks; block++)
   {
      const uint8_t *key = hw->keys
            + NFC_HW_CLASSIC_SECTOR(block) * NFC_HW_KEY_SIZE;
      uint8_t *out       = img->data + block * NFC_HW_BLOCK;
      if (!hw->io->mifare_read(hw->io_data, block, key, out))
         break;
      if (NFC_HW_CLASSIC_TRAILER(block))
         memcpy(out + (key[6] ? 10 : 0), key, 6);
   }
   hw->io->disconnect(hw->io_data);
   if (block < blocks)
      return;
   hw->locked = false;
   nfc_hw_publish(hw, img);
}

/* Worker: what the core committed, to the tag in the field when @store
 * and it was committed to that tag; the rest is dropped. */
static void nfc_hw_writes(nfc_hw_t *hw, bool store)
{
   uint8_t rec[NFC_HW_WRITE_SIZE];
   uint8_t cmd[6];
   uint8_t back[16];
   bool connected = false;

   while (retro_spsc_read(&hw->writes, rec, sizeof(rec)) == sizeof(rec))
   {
      unsigned unit = rec[2];
      bool stored;
      if (     !store
            || rec[0] != (uint8_t)(hw->gen & 0xff)
            || rec[1] != (uint8_t)((hw->gen >> 8) & 0xff))
         continue;
      if (!connected && !(connected = hw->io->connect(hw->io_data)))
      {
         store = false;
         continue;
      }
      /* Readers differ in whether the tag's acknowledgement gets here:
       * what is read back decides */
      if (hw->classic)
      {
         const uint8_t *key = hw->keys
               + NFC_HW_CLASSIC_SECTOR(unit) * NFC_HW_KEY_SIZE;
         hw->io->mifare_write(hw->io_data, unit, key, rec + 4);
         stored = hw->io->mifare_read(hw->io_data, unit, key, back)
               && !memcmp(back, rec + 4, NFC_HW_BLOCK);
      }
      else if (hw->type1)
      {
         /* WRITE-E8: one block, erased first */
         nfc_hw_type1(hw, 0x54, unit, rec + 4, back, NFC_HW_T1_BLOCK);
         stored = nfc_hw_type1(hw, 0x02, unit, NULL, back, NFC_HW_T1_BLOCK)
               && !memcmp(back, rec + 4, NFC_HW_T1_BLOCK);
      }
      else
      {
         cmd[0] = 0xA2; /* WRITE: one page */
         cmd[1] = (uint8_t)unit;
         memcpy(cmd + 2, rec + 4, NFC_HW_PAGE);
         hw->io->transceive(hw->io_data, cmd, sizeof(cmd), back,
               sizeof(back));
         cmd[0] = 0x30;
         stored = hw->io->transceive(hw->io_data, cmd, 2, back,
               sizeof(back)) == (int)sizeof(back)
               && !memcmp(back, rec + 4, NFC_HW_PAGE);
      }
      if (!stored)
      {
         RARCH_WARN("[NFC] %s %u was not written.\n",
               (hw->classic || hw->type1) ? "Block" : "Page", unit);
         store = false;
      }
   }
   if (connected)
      hw->io->disconnect(hw->io_data);
}

static void nfc_hw_thread(void *userdata)
{
   nfc_hw_t *hw = (nfc_hw_t*)userdata;

   while (!retro_atomic_load_acquire_int(&hw->stop))
   {
      uint8_t uid[10];
      unsigned uid_len = 0;
      uint8_t sak      = 0;
      int found        = hw->io->detect(hw->io_data, uid, &uid_len, &sak);
      bool type1       = found == 2;
      /* The SAK tells a MIFARE Classic from a Type 2 tag */
      bool classic     = !type1 && (sak & 0x08) != 0;
      bool tag         = found > 0 && uid_len >= 4 && uid_len <= 10
            && (type1 || classic || !sak);

      /* Woken: for the stop above, or for something to store */
      if (found < 0)
         continue;

      if (tag)
      {
         if (hw->slow && memcmp(uid, hw->slow_uid, uid_len))
            hw->slow = false;
         if (     hw->present
               && uid_len == hw->uid_len
               && !memcmp(uid, hw->uid, uid_len))
         {
            if (hw->locked)
               nfc_hw_unlock(hw);
            else
               nfc_hw_writes(hw, true);
         }
         else
         {
            nfc_hw_image_t *img = &hw->image[hw->back];
            memset(hw->uid, 0, sizeof(hw->uid));
            memcpy(hw->uid, uid, uid_len);
            hw->uid_len = (uint8_t)uid_len;
            hw->classic = classic;
            hw->type1   = type1;
            hw->locked  = classic;
            if (classic)
               hw->size = (sak & 0x10) ? 4096 : (sak & 0x01) ? 320 : 1024;
            else
            {
               tag = hw->io->connect(hw->io_data);
               if (tag)
               {
                  tag = type1 ? nfc_hw_read_type1(hw, img)
                        : nfc_hw_read(hw, img);
                  hw->io->disconnect(hw->io_data);
               }
            }
            if (tag)
               nfc_hw_publish(hw, img);
         }
      }
      if (!tag)
      {
         uint8_t rec[NFC_HW_UNLOCK_SIZE];
         if (hw->present)
         {
            hw->present = false;
            retro_atomic_store_release_int(&hw->state, (int)(hw->gen << 1));
         }
         nfc_hw_writes(hw, false);
         while (retro_spsc_read(&hw->unlocks, rec, sizeof(rec))
               == sizeof(rec));
      }
      if (!retro_atomic_load_acquire_int(&hw->stop))
         hw->io->idle(hw->io_data);
   }
   nfc_hw_release(hw);
}

/* Main thread: the image of the tag in the field, NULL with none */
static nfc_hw_image_t *nfc_hw_image(nfc_hw_t *hw)
{
   int state           = retro_atomic_load_acquire_int(&hw->state);
   uint32_t gen        = (uint32_t)state >> 1;
   nfc_hw_image_t *img = &hw->image[hw->front];
   if (!(state & 1))
      return NULL;
   if (img->gen != gen)
   {
      if (retro_atomic_load_acquire_int(&hw->middle) & NFC_HW_DIRTY)
      {
         hw->front = (unsigned)retro_atomic_exchange_int(&hw->middle,
               (int)hw->front) & 3;
         img       = &hw->image[hw->front];
      }
      /* The worker has moved on since: the next call has it */
      if (img->gen != gen)
         return NULL;
   }
   return img;
}

static bool nfc_hw_commit(nfc_hw_t *hw, const nfc_hw_image_t *img,
      uint32_t offset, uint32_t len)
{
   uint32_t unit_size = img->classic ? NFC_HW_BLOCK
         : img->type1 ? NFC_HW_T1_BLOCK : NFC_HW_PAGE;
   uint32_t first     = offset / unit_size;
   uint32_t last      = (offset + len - 1) / unit_size;
   uint32_t unit;
   uint32_t count     = 0;

   for (unit = first; unit <= last; unit++)
      if (nfc_hw_unit_writable(img, unit))
         count++;
   if (retro_spsc_write_avail(&hw->writes) < count * NFC_HW_WRITE_SIZE)
      return false;

   for (unit = first; unit <= last; unit++)
   {
      uint8_t rec[NFC_HW_WRITE_SIZE];
      if (!nfc_hw_unit_writable(img, unit))
         continue;
      memset(rec, 0, sizeof(rec));
      rec[0] = (uint8_t)(img->gen & 0xff);
      rec[1] = (uint8_t)((img->gen >> 8) & 0xff);
      rec[2] = (uint8_t)unit;
      memcpy(rec + 4, img->data + unit * unit_size, unit_size);
      retro_spsc_write(&hw->writes, rec, sizeof(rec));
   }
   if (count)
      hw->io->wake(hw->io_data);
   return true;
}
#endif

static bool RETRO_CALLCONV nfc_reader_get_locked_tag(
      struct retro_nfc_locked_tag *tag)
{
#ifdef HAVE_THREADS
   nfc_reader_t *rd = &nfc_reader_st;
   nfc_hw_image_t *img;
   /* A tag file placed is the tag on the reader */
   if (     !tag
         || rd->data
         || !rd->hw
         || (rd->held && rd->held())
         || !(img = nfc_hw_image(rd->hw))
         || !img->locked)
      return false;
   tag->id      = img->gen;
   tag->size    = img->size;
   tag->type    = RETRO_NFC_TAG_MIFARE_CLASSIC;
   tag->uid_len = img->uid_len;
   memcpy(tag->uid, img->uid, sizeof(tag->uid));
   return true;
#else
   (void)tag;
   return false;
#endif
}

static bool RETRO_CALLCONV nfc_reader_unlock(uint32_t id,
      const struct retro_nfc_mifare_key *keys, unsigned sectors)
{
#ifdef HAVE_THREADS
   nfc_reader_t *rd = &nfc_reader_st;
   nfc_hw_image_t *img;
   uint8_t rec[NFC_HW_UNLOCK_SIZE];
   unsigned i;
   if (     !keys
         || rd->data
         || !rd->hw
         || (rd->held && rd->held())
         || !(img = nfc_hw_image(rd->hw))
         || !img->locked
         || img->gen != id
         || sectors != NFC_HW_CLASSIC_SECTORS(img->size)
         || retro_spsc_write_avail(&rd->hw->unlocks) < sizeof(rec))
      return false;
   memset(rec, 0, sizeof(rec));
   memcpy(rec, &id, sizeof(id));
   rec[4] = (uint8_t)sectors;
   for (i = 0; i < sectors; i++)
   {
      uint8_t *key = rec + 8 + i * NFC_HW_KEY_SIZE;
      memcpy(key, keys[i].key, 6);
      key[6] = keys[i].type == RETRO_NFC_MIFARE_KEY_B;
   }
   retro_spsc_write(&rd->hw->unlocks, rec, sizeof(rec));
   rd->hw->io->wake(rd->hw->io_data);
   return true;
#else
   (void)id;
   (void)keys;
   (void)sectors;
   return false;
#endif
}

/* The tag the core sees now: a file placed comes before a physical tag.
 * @hw_img is set for the latter. */
static enum nfc_reader_source nfc_reader_source(nfc_reader_t *rd,
      void **hw_img)
{
   enum nfc_reader_source source = NFC_READER_SOURCE_NONE;
   uint32_t id                   = 0;

   *hw_img = NULL;
   if (!rd->held || !rd->held())
   {
      if (rd->data)
      {
         source = NFC_READER_SOURCE_FILE;
         id     = rd->file_id;
      }
#ifdef HAVE_THREADS
      else if (rd->hw)
      {
         nfc_hw_image_t *img = nfc_hw_image(rd->hw);
         if (img && !img->locked)
         {
            source  = NFC_READER_SOURCE_HW;
            id      = img->gen;
            *hw_img = img;
         }
      }
#endif
   }
   if (source != rd->source || id != rd->source_id)
   {
      rd->source    = source;
      rd->source_id = id;
      if (!++rd->serial)
         rd->serial = 1;
   }
   return source;
}

static bool RETRO_CALLCONV nfc_reader_get_tag(struct retro_nfc_tag *tag)
{
   nfc_reader_t *rd = &nfc_reader_st;
   void *hw_img     = NULL;

   if (!tag)
      return false;
   switch (nfc_reader_source(rd, &hw_img))
   {
      case NFC_READER_SOURCE_FILE:
         tag->data = rd->data;
         tag->size = rd->size;
         tag->type = rd->type;
         break;
#ifdef HAVE_THREADS
      case NFC_READER_SOURCE_HW:
         tag->data = ((nfc_hw_image_t*)hw_img)->data;
         tag->size = ((nfc_hw_image_t*)hw_img)->size;
         tag->type = ((nfc_hw_image_t*)hw_img)->classic
               ? RETRO_NFC_TAG_MIFARE_CLASSIC
               : ((nfc_hw_image_t*)hw_img)->type1
               ? RETRO_NFC_TAG_TYPE1 : RETRO_NFC_TAG_TYPE2;
         break;
#endif
      default:
         return false;
   }
   tag->serial = rd->serial;
   return true;
}

static bool RETRO_CALLCONV nfc_reader_commit(uint32_t serial,
      uint32_t offset, uint32_t len)
{
   nfc_reader_t *rd              = &nfc_reader_st;
   void *hw_img                  = NULL;
   enum nfc_reader_source source = nfc_reader_source(rd, &hw_img);
   uint32_t size                 = rd->size;

#ifdef HAVE_THREADS
   if (source == NFC_READER_SOURCE_HW)
      size = ((nfc_hw_image_t*)hw_img)->size;
#endif
   if (     source == NFC_READER_SOURCE_NONE
         || serial != rd->serial
         || !len
         || offset >= size
         || len > size - offset)
      return false;
#ifdef HAVE_THREADS
   if (source == NFC_READER_SOURCE_HW)
      return nfc_hw_commit(rd->hw, (nfc_hw_image_t*)hw_img, offset, len);
#endif
   rd->dirty = true;
   return true;
}

bool nfc_reader_get_interface(struct retro_nfc_interface *iface,
      bool (*held)(void))
{
   nfc_reader_t *rd = &nfc_reader_st;
   if (!iface || !iface->interface_version)
      return false;
   if (iface->interface_version > RETRO_NFC_INTERFACE_VERSION)
      iface->interface_version = RETRO_NFC_INTERFACE_VERSION;
   iface->get_tag           = nfc_reader_get_tag;
   iface->commit            = nfc_reader_commit;
   if (iface->interface_version >= 2)
   {
      iface->get_locked_tag = nfc_reader_get_locked_tag;
      iface->unlock         = nfc_reader_unlock;
   }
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
   rd->file_id++;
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

bool nfc_reader_hw_start(const nfc_transport_t *io)
{
#ifdef HAVE_THREADS
   nfc_reader_t *rd = &nfc_reader_st;
   nfc_hw_t *hw;
   sthread_t *thread;

   if (rd->hw)
      return true;
   if (!io || !(hw = (nfc_hw_t*)calloc(1, sizeof(*hw))))
      return false;
   if (!retro_spsc_init(&hw->writes, NFC_HW_WRITES_SIZE))
   {
      free(hw);
      return false;
   }
   if (     !retro_spsc_init(&hw->unlocks, 2 * NFC_HW_UNLOCK_SIZE)
         || !(hw->io_data = io->open()))
   {
      retro_spsc_free(&hw->writes);
      retro_spsc_free(&hw->unlocks);
      free(hw);
      return false;
   }
   hw->io   = io;
   hw->back = 2;
   retro_atomic_int_init(&hw->middle, 1);
   retro_atomic_int_init(&hw->state, 0);
   retro_atomic_int_init(&hw->stop, 0);
   retro_atomic_int_init(&hw->refs, 2);
   if (!(thread = sthread_create(nfc_hw_thread, hw)))
   {
      retro_atomic_int_init(&hw->refs, 1);
      nfc_hw_release(hw);
      return false;
   }
   sthread_detach(thread);
   rd->hw = hw;
   return true;
#else
   (void)io;
   return false;
#endif
}

void nfc_reader_hw_stop(void)
{
#ifdef HAVE_THREADS
   nfc_reader_t *rd = &nfc_reader_st;
   nfc_hw_t *hw     = rd->hw;
   if (!hw)
      return;
   /* The worker ends by itself: whichever of the two lets go last
    * frees what they share */
   rd->hw = NULL;
   retro_atomic_store_release_int(&hw->stop, 1);
   hw->io->wake(hw->io_data);
   nfc_hw_release(hw);
#endif
}

unsigned nfc_reader_flags(void)
{
   const nfc_reader_t *rd = &nfc_reader_st;
   unsigned flags         = 0;
   if (rd->requested)
      flags |= NFC_READER_FLAG_REQUESTED;
   if (rd->data)
      flags |= NFC_READER_FLAG_TAG;
#ifdef HAVE_THREADS
   if (rd->hw)
      flags |= NFC_READER_FLAG_HARDWARE;
#endif
   return flags;
}

void nfc_reader_deinit(void)
{
   nfc_reader_remove();
   nfc_reader_hw_stop();
   nfc_reader_st.held      = NULL;
   nfc_reader_st.requested = false;
}
