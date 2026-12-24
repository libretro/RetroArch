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
#define NFC_HW_TAG_MAX     924  /* NTAG216 */
#define NFC_HW_PAGE        4
#define NFC_HW_FAST_PAGES  16   /* pages a FAST_READ asks for */
#define NFC_HW_DIRTY       4    /* in nfc_hw::middle: not taken yet */
#define NFC_HW_WRITE_SIZE  8    /* generation, page, the page's bytes */
/* Every page of the largest tag, once */
#define NFC_HW_WRITES_SIZE 2048

typedef struct nfc_hw_image
{
   uint32_t gen;
   uint32_t size;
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
   retro_atomic_int_t middle;    /* image index | NFC_HW_DIRTY */
   retro_atomic_int_t state;     /* generation << 1 | tag present */
   retro_atomic_int_t stop;
   retro_atomic_int_t refs;      /* main thread and worker */
   /* Worker */
   uint32_t gen;
   unsigned back;
   uint8_t uid[7];
   uint8_t slow_uid[7];          /* its FAST_READ failed */
   bool present;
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
   free(hw);
}

/* The pages a core may store to: not the UID, lock and capability pages
 * at the start, nor the lock and configuration pages an NTAG21x ends
 * with. A wrong byte there locks a tag for good. */
static bool nfc_hw_page_writable(uint32_t size, uint32_t page)
{
   uint32_t pages = size / NFC_HW_PAGE;
   if (size == 180 || size == 540 || size == 924)
      pages -= 5;
   return page >= 4 && page < pages;
}

/* Worker: the connected tag's memory into @img, false if the tag did
 * not answer throughout. */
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
   img->size = 540;
   if (head[12] == 0xE1)
   {
      switch (head[14])
      {
         case 0x06:
            img->size = 64;
            break;
         case 0x12:
            img->size = 180;
            break;
         case 0x6D:
            img->size = 924;
            break;
         default:
            break;
      }
   }
   pages = img->size / NFC_HW_PAGE;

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

/* Worker: the pages the core committed, to the tag in the field when
 * @store and they were committed to it; the others are dropped. */
static void nfc_hw_writes(nfc_hw_t *hw, bool store)
{
   uint8_t rec[NFC_HW_WRITE_SIZE];
   uint8_t cmd[6];
   uint8_t back[16];
   bool connected = false;

   while (retro_spsc_read(&hw->writes, rec, sizeof(rec)) == sizeof(rec))
   {
      if (     !store
            || rec[0] != (uint8_t)(hw->gen & 0xff)
            || rec[1] != (uint8_t)((hw->gen >> 8) & 0xff))
         continue;
      if (!connected && !(connected = hw->io->connect(hw->io_data)))
      {
         store = false;
         continue;
      }
      cmd[0] = 0xA2; /* WRITE: one page */
      cmd[1] = rec[2];
      memcpy(cmd + 2, rec + 4, NFC_HW_PAGE);
      /* Readers differ in whether the tag's acknowledgement gets here:
       * the page read back decides */
      hw->io->transceive(hw->io_data, cmd, sizeof(cmd), back, sizeof(back));
      cmd[0] = 0x30;
      if (     hw->io->transceive(hw->io_data, cmd, 2, back, sizeof(back))
               != (int)sizeof(back)
            || memcmp(back, rec + 4, NFC_HW_PAGE))
      {
         RARCH_WARN("[NFC] Page %u was not written.\n", (unsigned)rec[2]);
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
      int found        = hw->io->detect(hw->io_data, uid, &uid_len);
      /* Type 2 tags have a UID of 7 bytes */
      bool tag         = found > 0 && uid_len == 7;

      /* Woken: for the stop above, or for pages to write */
      if (found < 0)
         continue;

      if (tag)
      {
         if (hw->slow && memcmp(uid, hw->slow_uid, 7))
            hw->slow = false;
         if (hw->present && !memcmp(uid, hw->uid, 7))
            nfc_hw_writes(hw, true);
         else
         {
            nfc_hw_image_t *img = &hw->image[hw->back];
            memcpy(hw->uid, uid, 7);
            tag = hw->io->connect(hw->io_data);
            if (tag)
            {
               tag = nfc_hw_read(hw, img);
               hw->io->disconnect(hw->io_data);
            }
            if (tag)
            {
               if (!++hw->gen)
                  hw->gen = 1;
               img->gen    = hw->gen;
               hw->back    = (unsigned)retro_atomic_exchange_int(
                     &hw->middle, (int)(hw->back | NFC_HW_DIRTY)) & 3;
               hw->present = true;
               retro_atomic_store_release_int(&hw->state,
                     (int)((hw->gen << 1) | 1));
            }
         }
      }
      if (!tag)
      {
         if (hw->present)
         {
            hw->present = false;
            retro_atomic_store_release_int(&hw->state, (int)(hw->gen << 1));
         }
         nfc_hw_writes(hw, false);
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
   uint32_t first = offset / NFC_HW_PAGE;
   uint32_t last  = (offset + len - 1) / NFC_HW_PAGE;
   uint32_t page;
   uint32_t count = 0;

   for (page = first; page <= last; page++)
      if (nfc_hw_page_writable(img->size, page))
         count++;
   if (retro_spsc_write_avail(&hw->writes) < count * NFC_HW_WRITE_SIZE)
      return false;

   for (page = first; page <= last; page++)
   {
      uint8_t rec[NFC_HW_WRITE_SIZE];
      if (!nfc_hw_page_writable(img->size, page))
         continue;
      rec[0] = (uint8_t)(img->gen & 0xff);
      rec[1] = (uint8_t)((img->gen >> 8) & 0xff);
      rec[2] = (uint8_t)page;
      rec[3] = 0;
      memcpy(rec + 4, img->data + page * NFC_HW_PAGE, NFC_HW_PAGE);
      retro_spsc_write(&hw->writes, rec, sizeof(rec));
   }
   if (count)
      hw->io->wake(hw->io_data);
   return true;
}
#endif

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
         if (img)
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
         tag->type = RETRO_NFC_TAG_TYPE2;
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
   if (!(hw->io_data = io->open()))
   {
      retro_spsc_free(&hw->writes);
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
