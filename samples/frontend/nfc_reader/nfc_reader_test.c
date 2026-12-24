/* The reader RETRO_ENVIRONMENT_GET_NFC_INTERFACE hands a core
 * (nfc/nfc_reader.c): negotiation, which file sizes are tags, the lent
 * memory and its serial, the ranges commit takes, what reaches the file
 * and when, and the reader held empty. Then a physical reader, scripted:
 * the worker is let through one look at a time, so every check is of a
 * state that cannot move. Its MIFARE Classic waits for the core's keys.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <streams/file_stream.h>
#include <rthreads/rthreads.h>

#include "nfc/nfc_reader.h"

#define TAG_PATH "nfc_reader_test.tmp"

static unsigned failures = 0;
static bool held_now     = false;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

void RARCH_WARN(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

static bool held(void) { return held_now; }

static void write_tag(unsigned size, uint8_t fill)
{
   uint8_t buf[5000];
   memset(buf, fill, sizeof(buf));
   if (!filestream_write_file(TAG_PATH, buf, size))
   {
      fprintf(stderr, "cannot write %s\n", TAG_PATH);
      exit(2);
   }
}

static unsigned read_tag(uint8_t *buf, unsigned cap)
{
   int64_t len = 0;
   void *data  = NULL;
   if (!filestream_read_file(TAG_PATH, &data, &len) || len > (int64_t)cap)
   {
      free(data);
      return 0;
   }
   memcpy(buf, data, (size_t)len);
   free(data);
   return (unsigned)len;
}

static void test_negotiation(struct retro_nfc_interface *nfc)
{
   static const unsigned asked[] = { 1, 2, 7 };
   unsigned i;

   CHECK(!nfc_reader_get_interface(NULL, held), "NULL data accepted");

   memset(nfc, 0, sizeof(*nfc));
   CHECK(!nfc_reader_get_interface(nfc, held), "version 0 accepted");
   CHECK(!nfc->get_tag && !nfc->commit, "version 0 filled");
   CHECK(!(nfc_reader_flags() & NFC_READER_FLAG_REQUESTED),
         "refused request recorded");

   for (i = 0; i < sizeof(asked) / sizeof(asked[0]); i++)
   {
      memset(nfc, 0, sizeof(*nfc));
      nfc->interface_version = asked[i];
      CHECK(nfc_reader_get_interface(nfc, held), "version %u refused",
            asked[i]);
      CHECK(nfc->interface_version == (asked[i] < RETRO_NFC_INTERFACE_VERSION
               ? asked[i] : RETRO_NFC_INTERFACE_VERSION),
            "asked %u, got %u", asked[i], nfc->interface_version);
      CHECK(nfc->get_tag && nfc->commit, "asked %u, not filled", asked[i]);
      /* A core built for version 1 has no room for what 2 adds */
      CHECK((asked[i] >= 2) == (nfc->get_locked_tag && nfc->unlock),
            "asked %u: version 2 members", asked[i]);
   }
   CHECK(nfc_reader_flags() == NFC_READER_FLAG_REQUESTED,
         "flags %u after the request", nfc_reader_flags());
}

static void test_sizes(const struct retro_nfc_interface *nfc)
{
   static const struct
   {
      unsigned file_size;
      unsigned tag_size;
      enum retro_nfc_tag_type type;
   } sizes[] = {
      {   64,   64, RETRO_NFC_TAG_TYPE2 },
      {  180,  180, RETRO_NFC_TAG_TYPE2 },
      {  532,  540, RETRO_NFC_TAG_TYPE2 },
      {  540,  540, RETRO_NFC_TAG_TYPE2 },
      {  572,  540, RETRO_NFC_TAG_TYPE2 },
      {  924,  924, RETRO_NFC_TAG_TYPE2 },
      {  512,  512, RETRO_NFC_TAG_TYPE1 },
      {  320,  320, RETRO_NFC_TAG_MIFARE_CLASSIC },
      { 1024, 1024, RETRO_NFC_TAG_MIFARE_CLASSIC },
      { 4096, 4096, RETRO_NFC_TAG_MIFARE_CLASSIC },
      {    1,    0, RETRO_NFC_TAG_UNKNOWN },
      {  539,    0, RETRO_NFC_TAG_UNKNOWN },
      {  541,    0, RETRO_NFC_TAG_UNKNOWN },
      { 4097,    0, RETRO_NFC_TAG_UNKNOWN },
      { 5000,    0, RETRO_NFC_TAG_UNKNOWN }
   };
   struct retro_nfc_tag tag;
   unsigned i;

   for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
   {
      write_tag(sizes[i].file_size, 0x5a);
      memset(&tag, 0, sizeof(tag));
      if (!sizes[i].tag_size)
      {
         CHECK(!nfc_reader_place(TAG_PATH), "%u bytes taken as a tag",
               sizes[i].file_size);
         CHECK(!nfc->get_tag(&tag), "%u bytes on the reader",
               sizes[i].file_size);
         continue;
      }
      CHECK(nfc_reader_place(TAG_PATH), "%u bytes refused",
            sizes[i].file_size);
      CHECK(nfc->get_tag(&tag), "%u bytes: reader empty",
            sizes[i].file_size);
      CHECK(tag.size == sizes[i].tag_size && tag.type == sizes[i].type,
            "%u bytes: size %u type %d", sizes[i].file_size,
            (unsigned)tag.size, (int)tag.type);
      if (tag.data && tag.size == 540 && sizes[i].file_size == 532)
         CHECK(tag.data[531] == 0x5a && tag.data[532] == 0
               && tag.data[539] == 0, "532 bytes: tail not zero");
      nfc_reader_remove();
   }

   CHECK(!nfc_reader_place(NULL) && !nfc_reader_place("")
         && !nfc_reader_place("nfc_reader_test.absent"),
         "a tag from no file");
   CHECK(!nfc->get_tag(NULL), "NULL tag filled");
}

static void test_serial(const struct retro_nfc_interface *nfc)
{
   struct retro_nfc_tag a;
   struct retro_nfc_tag b;

   write_tag(540, 0x11);
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   CHECK(nfc_reader_place(TAG_PATH) && nfc->get_tag(&a), "no first tag");
   CHECK(nfc_reader_flags()
         == (NFC_READER_FLAG_REQUESTED | NFC_READER_FLAG_TAG),
         "flags %u with a tag", nfc_reader_flags());
   CHECK(a.serial != 0, "serial 0");
   CHECK(nfc->get_tag(&b) && b.serial == a.serial && b.data == a.data,
         "a second read differs");

   /* The same file again is another arrival */
   CHECK(nfc_reader_place(TAG_PATH) && nfc->get_tag(&b), "no second tag");
   CHECK(b.serial != 0 && b.serial != a.serial, "serial kept: %u",
         (unsigned)b.serial);
   CHECK(!nfc->commit(a.serial, 0, 4), "commit to the tag that left");

   /* A file that is no tag leaves the reader as it was */
   write_tag(541, 0x22);
   CHECK(!nfc_reader_place(TAG_PATH), "541 bytes taken");
   CHECK(nfc->get_tag(&a) && a.serial == b.serial,
         "a refused file moved the tag");

   nfc_reader_remove();
   CHECK(!nfc->get_tag(&a), "tag after remove");
   CHECK(!nfc->commit(b.serial, 0, 4), "commit after remove");
   CHECK(nfc_reader_flags() == NFC_READER_FLAG_REQUESTED,
         "flags %u after remove", nfc_reader_flags());
}

static void test_commit(const struct retro_nfc_interface *nfc)
{
   static const struct
   {
      uint32_t offset;
      uint32_t len;
      bool ok;
   } ranges[] = {
      {   0,   1, true  },
      {   0, 540, true  },
      { 539,   1, true  },
      { 536,   4, true  },
      {   0,   0, false },
      { 540,   1, false },
      { 539,   2, false },
      {   0, 541, false },
      {   8, 0xfffffffcu, false },
      { 0xffffffffu, 1, false },
      { 0xffffffffu, 0xffffffffu, false }
   };
   struct retro_nfc_tag tag;
   uint8_t buf[600];
   unsigned i;

   write_tag(540, 0x33);
   memset(&tag, 0, sizeof(tag));
   if (!nfc_reader_place(TAG_PATH) || !nfc->get_tag(&tag))
   {
      CHECK(0, "no tag");
      return;
   }

   for (i = 0; i < sizeof(ranges) / sizeof(ranges[0]); i++)
   {
      /* A refused range leaves nothing to store */
      nfc_reader_place(TAG_PATH);
      nfc->get_tag(&tag);
      tag.data[0] = 0x44;
      CHECK(nfc->commit(tag.serial, ranges[i].offset, ranges[i].len)
            == ranges[i].ok, "range %u+%u", (unsigned)ranges[i].offset,
            (unsigned)ranges[i].len);
      CHECK(read_tag(buf, sizeof(buf)) == 540 && buf[0] == 0x33,
            "range %u: stored before the tag left", i);
      nfc_reader_remove();
      CHECK(read_tag(buf, sizeof(buf)) == 540
            && buf[0] == (ranges[i].ok ? 0x44 : 0x33)
            && buf[1] == 0x33,
            "range %u+%u: file byte %02x", (unsigned)ranges[i].offset,
            (unsigned)ranges[i].len, buf[0]);
      write_tag(540, 0x33);
   }

   /* Placing the file that is on the reader stores it first */
   nfc_reader_place(TAG_PATH);
   nfc->get_tag(&tag);
   tag.data[100] = 0x55;
   CHECK(nfc->commit(tag.serial, 100, 1), "commit refused");
   CHECK(nfc_reader_place(TAG_PATH) && nfc->get_tag(&tag)
         && tag.data[100] == 0x55, "the tag's own file read back stale");

   /* A file keeps its own length */
   write_tag(572, 0x66);
   nfc_reader_place(TAG_PATH);
   nfc->get_tag(&tag);
   tag.data[539] = 0x77;
   CHECK(nfc->commit(tag.serial, 539, 1), "commit refused");
   nfc_reader_deinit();
   CHECK(read_tag(buf, sizeof(buf)) == 572 && buf[539] == 0x77
         && buf[540] == 0x66 && buf[571] == 0x66, "572 bytes not kept");
   CHECK(nfc_reader_flags() == 0, "flags %u after deinit",
         nfc_reader_flags());
}

static void test_held(struct retro_nfc_interface *nfc)
{
   struct retro_nfc_tag tag;
   uint8_t buf[600];

   nfc->interface_version = RETRO_NFC_INTERFACE_VERSION;
   nfc_reader_get_interface(nfc, held);
   write_tag(540, 0x01);
   memset(&tag, 0, sizeof(tag));
   CHECK(nfc_reader_place(TAG_PATH) && nfc->get_tag(&tag), "no tag");

   held_now = true;
   CHECK(!nfc->get_tag(&tag), "tag while held");
   CHECK(!nfc->commit(tag.serial, 0, 1), "commit while held");
   held_now = false;
   CHECK(nfc->get_tag(&tag), "no tag once released");

   nfc_reader_deinit();
   CHECK(read_tag(buf, sizeof(buf)) == 540 && buf[0] == 0x01,
         "stored without a commit");

   /* No held callback at all */
   nfc->interface_version = RETRO_NFC_INTERFACE_VERSION;
   nfc_reader_get_interface(nfc, NULL);
   CHECK(nfc_reader_place(TAG_PATH) && nfc->get_tag(&tag)
         && nfc->commit(tag.serial, 0, 1), "no tag without held");
   nfc_reader_deinit();
}

/* A reader the test scripts. The worker's look for a tag waits until
 * step() lets one more through, and step() returns once that look has
 * reached its idle wait. */
static struct
{
   slock_t *lock;
   scond_t *cond;
   unsigned allowed;
   unsigned started;
   unsigned idled;
   unsigned connects;
   unsigned size;
   unsigned uid_len;
   bool woken;
   bool closed;
   bool in_field;
   bool no_fast;
   bool halted;
   bool type1;
   bool no_rseg;
   unsigned rsegs;
   uint8_t sak;
   uint8_t keys[40][7];
   uint8_t mem[4096];
} fake;

static void *fake_open(void) { return &fake; }

static void fake_close(void *io)
{
   slock_lock(fake.lock);
   fake.closed = true;
   scond_broadcast(fake.cond);
   slock_unlock(fake.lock);
}

static int fake_detect(void *io, uint8_t *uid, unsigned *uid_len,
      uint8_t *sak)
{
   int found;
   slock_lock(fake.lock);
   while (fake.started >= fake.allowed && !fake.woken)
      scond_wait(fake.cond, fake.lock);
   if (fake.started >= fake.allowed)
   {
      fake.woken = false;
      slock_unlock(fake.lock);
      return -1;
   }
   fake.woken = false;
   fake.started++;
   found    = fake.in_field ? (fake.type1 ? 2 : 1) : 0;
   *uid_len = fake.uid_len;
   *sak     = fake.sak;
   if (fake.sak || fake.type1)
      memcpy(uid, fake.mem, 4);
   else
   {
      memcpy(uid, fake.mem, 3);
      memcpy(uid + 3, fake.mem + 4, 4);
   }
   slock_unlock(fake.lock);
   return found;
}

static bool fake_connect(void *io)
{
   fake.connects++;
   fake.halted = false;
   return fake.in_field;
}

static void fake_disconnect(void *io) { }

static int fake_transceive(void *io, const uint8_t *tx, unsigned tx_len,
      uint8_t *rx, unsigned rx_cap)
{
   unsigned i;
   if (fake.type1)
   {
      /* A Topaz 512: every command but RID names the tag by its UID,
       * and every reply starts with the address asked */
      if (!fake.in_field)
         return -1;
      if (tx_len == 7 && tx[0] == 0x78 && rx_cap >= 6)
      {
         rx[0] = 0x12;
         rx[1] = 0x4C;
         memcpy(rx + 2, fake.mem, 4);
         return 6;
      }
      if (tx_len != 14 || memcmp(tx + 10, fake.mem, 4))
         return -1;
      rx[0] = tx[1];
      switch (tx[0])
      {
         case 0x10:
            if (fake.no_rseg || (tx[1] & 0x0f) || tx[1] > 0x30 || rx_cap < 129)
               return -1;
            fake.rsegs++;
            memcpy(rx + 1, fake.mem + (tx[1] >> 4) * 128u, 128);
            return 129;
         case 0x02:
            if (tx[1] >= 64 || rx_cap < 9)
               return -1;
            memcpy(rx + 1, fake.mem + tx[1] * 8u, 8);
            return 9;
         case 0x54:
            /* This reader stores to any block */
            if (tx[1] >= 64 || rx_cap < 9)
               return -1;
            memcpy(fake.mem + tx[1] * 8u, tx + 2, 8);
            memcpy(rx + 1, tx + 2, 8);
            return 9;
         default:
            return -1;
      }
   }
   if (fake.halted || !fake.in_field || tx_len < 2 || tx[1] * 4u >= fake.size)
      return -1;
   switch (tx[0])
   {
      case 0x30:
         if (rx_cap < 16)
            return -1;
         for (i = 0; i < 16; i++)
            rx[i] = fake.mem[(tx[1] * 4u + i) % fake.size];
         return 16;
      case 0x3A:
         if (     fake.no_fast || tx_len < 3 || tx[2] < tx[1]
               || (tx[2] + 1u) * 4u > fake.size
               || rx_cap < (tx[2] - tx[1] + 1u) * 4u)
         {
            fake.halted = true;
            return -1;
         }
         memcpy(rx, fake.mem + tx[1] * 4u, (tx[2] - tx[1] + 1u) * 4u);
         return (int)((tx[2] - tx[1] + 1u) * 4u);
      case 0xA2:
         /* This reader stores to any page and keeps the tag's
          * acknowledgement to itself */
         if (tx_len < 6)
            return -1;
         memcpy(fake.mem + tx[1] * 4u, tx + 2, 4);
         return 0;
      default:
         break;
   }
   fake.halted = true;
   return -1;
}

#define FAKE_SECTOR(b)  ((b) < 128 ? (b) / 4 : 32 + ((b) - 128) / 16)
#define FAKE_TRAILER(b) ((b) < 128 ? ((b) & 3) == 3 : (((b) - 128) & 15) == 15)

static bool fake_mifare_auth(unsigned block, const uint8_t *key)
{
   if (     fake.halted || !fake.in_field || !fake.sak
         || block * 16 >= fake.size
         || memcmp(key, fake.keys[FAKE_SECTOR(block)], 7))
   {
      fake.halted = true;
      return false;
   }
   return true;
}

static bool fake_mifare_read(void *io, unsigned block, const uint8_t *key,
      uint8_t *data)
{
   if (!fake_mifare_auth(block, key))
      return false;
   memcpy(data, fake.mem + block * 16, 16);
   /* A tag keeps key A to itself */
   if (FAKE_TRAILER(block))
      memset(data, 0, 6);
   return true;
}

/* This reader stores to any block */
static bool fake_mifare_write(void *io, unsigned block, const uint8_t *key,
      const uint8_t *data)
{
   if (!fake_mifare_auth(block, key))
      return false;
   memcpy(fake.mem + block * 16, data, 16);
   return true;
}

static void fake_idle(void *io)
{
   slock_lock(fake.lock);
   fake.idled = fake.started;
   scond_broadcast(fake.cond);
   slock_unlock(fake.lock);
}

static void fake_wake(void *io)
{
   slock_lock(fake.lock);
   fake.woken = true;
   scond_broadcast(fake.cond);
   slock_unlock(fake.lock);
}

static const nfc_transport_t fake_io = {
   fake_open, fake_close, fake_detect, fake_connect, fake_disconnect,
   fake_transceive, fake_mifare_read, fake_mifare_write, fake_idle,
   fake_wake
};

static void step(void)
{
   slock_lock(fake.lock);
   fake.allowed++;
   scond_broadcast(fake.cond);
   while (fake.idled < fake.allowed)
      scond_wait(fake.cond, fake.lock);
   slock_unlock(fake.lock);
}

/* A tag of @size bytes in the field, each byte its page number but for
 * the UID's last byte and the capability container given */
static void fake_tag(unsigned size, uint8_t uid_last, uint8_t cc0,
      uint8_t cc2)
{
   unsigned i;
   slock_lock(fake.lock);
   for (i = 0; i < sizeof(fake.mem); i++)
      fake.mem[i] = (uint8_t)(i / 4);
   fake.mem[7]   = uid_last;
   fake.mem[12]  = cc0;
   fake.mem[14]  = cc2;
   fake.size     = size;
   fake.uid_len  = 7;
   fake.sak      = 0;
   fake.type1    = false;
   fake.in_field = true;
   slock_unlock(fake.lock);
}

/* A Topaz 512 in the field: each byte its block number but for the
 * UID's first byte given */
static void fake_type1(uint8_t uid_first)
{
   unsigned i;
   slock_lock(fake.lock);
   for (i = 0; i < 512; i++)
      fake.mem[i] = (uint8_t)(i / 8);
   fake.mem[0]   = uid_first;
   fake.size     = 512;
   fake.uid_len  = 4;
   fake.sak      = 0;
   fake.type1    = true;
   fake.in_field = true;
   slock_unlock(fake.lock);
}

/* A MIFARE Classic 1K in the field: each byte its block number, key A
 * of sector n six bytes of 0xA0 + n in its trailer */
static void fake_classic(struct retro_nfc_mifare_key *keys)
{
   unsigned i;
   slock_lock(fake.lock);
   for (i = 0; i < 1024; i++)
      fake.mem[i] = (uint8_t)(i / 16);
   for (i = 0; i < 16; i++)
   {
      memset(fake.keys[i], 0xA0 + i, 6);
      fake.keys[i][6] = 0;
      memcpy(fake.mem + i * 64 + 48, fake.keys[i], 6);
      memset(keys[i].key, 0xA0 + i, 6);
      keys[i].type = RETRO_NFC_MIFARE_KEY_A;
   }
   fake.mem[0]   = 0xC1;
   fake.size     = 1024;
   fake.uid_len  = 4;
   fake.sak      = 0x08;
   fake.type1    = false;
   fake.in_field = true;
   slock_unlock(fake.lock);
}

static void fake_field(bool in_field)
{
   slock_lock(fake.lock);
   fake.in_field = in_field;
   slock_unlock(fake.lock);
}

static void test_hardware(struct retro_nfc_interface *nfc)
{
   struct retro_nfc_tag tag;
   struct retro_nfc_tag other;
   uint32_t serial;
   unsigned connects;
   unsigned i;

   memset(&fake, 0, sizeof(fake));
   fake.lock = slock_new();
   fake.cond = scond_new();
   memset(&tag, 0, sizeof(tag));
   memset(&other, 0, sizeof(other));
   nfc->interface_version = RETRO_NFC_INTERFACE_VERSION;
   nfc_reader_get_interface(nfc, held);

   CHECK(!nfc_reader_hw_start(NULL), "a reader from nothing");
   CHECK(nfc_reader_hw_start(&fake_io) && nfc_reader_hw_start(&fake_io),
         "reader not started");
   CHECK(nfc_reader_flags()
         == (NFC_READER_FLAG_REQUESTED | NFC_READER_FLAG_HARDWARE),
         "flags %u with a reader", nfc_reader_flags());
   step();
   CHECK(!nfc->get_tag(&tag), "a tag from an empty field");

   /* A figure: no capability container, taken for an NTAG215 */
   fake_tag(540, 0x01, 0xF1, 0xFF);
   CHECK(!nfc->get_tag(&tag), "a tag before the reader looked");
   step();
   CHECK(nfc->get_tag(&tag) && tag.size == 540
         && tag.type == RETRO_NFC_TAG_TYPE2 && tag.serial != 0,
         "no figure: size %u", (unsigned)tag.size);
   CHECK(tag.data && !memcmp(tag.data, fake.mem, 540), "figure misread");
   serial   = tag.serial;
   connects = fake.connects;

   /* Still there: not read again, the same tag to the core */
   step();
   step();
   CHECK(nfc->get_tag(&other) && other.serial == serial
         && other.data == tag.data, "a tag that stayed changed");
   CHECK(fake.connects == connects, "a tag that stayed was read again");

   /* Pages a core may store to reach the tag, the others never do */
   for (i = 0; i < 540; i++)
      tag.data[i] = 0xAA;
   CHECK(nfc->commit(serial, 0, 540), "commit refused");
   CHECK(!nfc->commit(serial, 0, 541) && !nfc->commit(serial + 1, 16, 4),
         "a commit that fits no tag");
   step();
   for (i = 0; i < 540; i++)
   {
      bool user = i >= 16 && i < 520;
      if (fake.mem[i] != (user ? 0xAA : (uint8_t)(i / 4))
            && i != 7 && i != 12 && i != 14)
      {
         CHECK(0, "byte %u is %02x after the commit", i, fake.mem[i]);
         break;
      }
   }
   CHECK(fake.mem[7] == 0x01 && fake.mem[12] == 0xF1, "UID or CC written");

   /* Off the reader */
   fake_field(false);
   step();
   CHECK(!nfc->get_tag(&other), "a tag that left");
   CHECK(!nfc->commit(serial, 16, 4), "commit to a tag that left");

   /* Another tag, sized by its capability container */
   fake_tag(180, 0x02, 0xE1, 0x12);
   step();
   CHECK(nfc->get_tag(&tag) && tag.size == 180 && tag.serial != serial,
         "no NTAG213: size %u", (unsigned)tag.size);
   CHECK(tag.data[160] == 40 && tag.data[179] == 44, "NTAG213 misread");
   serial = tag.serial;

   /* What was committed to a tag does not go to the one after it */
   tag.data[20] = 0xBB;
   CHECK(nfc->commit(serial, 20, 1), "commit refused");
   fake_tag(924, 0x03, 0xE1, 0x6D);
   step();
   step();
   CHECK(nfc->get_tag(&tag) && tag.size == 924 && tag.serial != serial,
         "no NTAG216: size %u", (unsigned)tag.size);
   CHECK(fake.mem[20] == 5, "a page went to the wrong tag");
   CHECK(tag.data[923] == 230, "NTAG216 misread");

   /* A tag without FAST_READ takes a second look, with READ */
   fake_field(false);
   step();
   fake.no_fast = true;
   fake_tag(64, 0x04, 0xE1, 0x06);
   step();
   CHECK(!nfc->get_tag(&tag), "a tag read with a command it refused");
   step();
   CHECK(nfc->get_tag(&tag) && tag.size == 64 && tag.data[63] == 15,
         "no tag read with READ: size %u", (unsigned)tag.size);
   tag.data[60] = 0xCC;
   CHECK(nfc->commit(tag.serial, 60, 4), "commit refused");
   step();
   CHECK(fake.mem[60] == 0xCC, "last page not written");
   fake.no_fast = false;
   serial       = tag.serial;

   /* A tag file placed comes before the tag in the field */
   write_tag(540, 0x77);
   CHECK(nfc_reader_place(TAG_PATH) && nfc->get_tag(&other)
         && other.size == 540 && other.data[0] == 0x77
         && other.serial != serial, "the tag file not served");
   nfc_reader_remove();
   CHECK(nfc->get_tag(&tag) && tag.size == 64
         && tag.serial != other.serial && tag.serial != serial,
         "the tag in the field not back");

   /* Held, and a UID that is no Type 2 tag's */
   held_now = true;
   CHECK(!nfc->get_tag(&tag), "tag while held");
   held_now = false;
   slock_lock(fake.lock);
   fake.sak = 0x20; /* ISO 14443-4: neither kind served */
   slock_unlock(fake.lock);
   step();
   CHECK(!nfc->get_tag(&tag), "a tag that is neither kind");

   /* A MIFARE Classic waits for its keys */
   {
      struct retro_nfc_mifare_key keys[16];
      struct retro_nfc_locked_tag locked;
      uint8_t before[1024];

      memset(&locked, 0, sizeof(locked));
      CHECK(!nfc->get_locked_tag(&locked), "a locked tag from nothing");
      fake_classic(keys);
      step();
      CHECK(!nfc->get_tag(&tag), "a MIFARE Classic read without keys");
      CHECK(nfc->get_locked_tag(&locked) && locked.id != 0
            && locked.size == 1024
            && locked.type == RETRO_NFC_TAG_MIFARE_CLASSIC
            && locked.uid_len == 4 && locked.uid[0] == 0xC1,
            "no locked tag: size %u", (unsigned)locked.size);
      CHECK(!nfc->unlock(locked.id + 1, keys, 16)
            && !nfc->unlock(locked.id, keys, 5)
            && !nfc->unlock(locked.id, NULL, 16),
            "an unlock that fits no tag");

      /* One wrong key: it goes on waiting */
      keys[3].key[0] ^= 0xff;
      CHECK(nfc->unlock(locked.id, keys, 16), "unlock refused");
      step();
      CHECK(!nfc->get_tag(&tag) && nfc->get_locked_tag(&locked),
            "a tag read with a wrong key");
      keys[3].key[0] ^= 0xff;

      /* Held, and a tag file placed: no tag waits */
      held_now = true;
      CHECK(!nfc->get_locked_tag(&locked), "locked tag while held");
      held_now = false;
      CHECK(nfc->get_locked_tag(&locked), "no locked tag once released");

      CHECK(nfc->unlock(locked.id, keys, 16), "unlock refused");
      step();
      step();
      CHECK(!nfc->get_locked_tag(&locked), "a tag read still waits");
      CHECK(nfc->get_tag(&tag) && tag.size == 1024
            && tag.type == RETRO_NFC_TAG_MIFARE_CLASSIC,
            "no MIFARE Classic: size %u", (unsigned)tag.size);
      /* As a dump has it, key A included */
      CHECK(tag.data && !memcmp(tag.data, fake.mem, 1024),
            "MIFARE Classic misread");

      /* Blocks a core may store to reach the tag, the others never do */
      memcpy(before, fake.mem, sizeof(before));
      for (i = 0; i < 1024; i++)
         tag.data[i] = 0xEE;
      CHECK(nfc->commit(tag.serial, 0, 1024), "commit refused");
      step();
      for (i = 0; i < 1024; i++)
      {
         bool kept = i < 16 || (i & 63) >= 48;
         if (fake.mem[i] != (kept ? before[i] : 0xEE))
         {
            CHECK(0, "byte %u is %02x after the commit", i, fake.mem[i]);
            break;
         }
      }
      fake_field(false);
      step();
      CHECK(!nfc->get_tag(&tag) && !nfc->get_locked_tag(&locked),
            "a MIFARE Classic that left");
   }

   /* A Type 1 tag: read a segment at a time, stored a block at a time */
   {
      uint8_t before[512];
      unsigned rsegs = fake.rsegs;

      fake_type1(0xD1);
      step();
      CHECK(nfc->get_tag(&tag) && tag.size == 512
            && tag.type == RETRO_NFC_TAG_TYPE1,
            "no Type 1 tag: size %u", (unsigned)tag.size);
      CHECK(tag.data && !memcmp(tag.data, fake.mem, 512),
            "Type 1 tag misread");
      CHECK(fake.rsegs == rsegs + 4, "%u segments read",
            fake.rsegs - rsegs);
      serial = tag.serial;

      /* Blocks a core may store to reach the tag, the others never do */
      memcpy(before, fake.mem, sizeof(before));
      for (i = 0; i < 512; i++)
         tag.data[i] = 0xDD;
      CHECK(nfc->commit(serial, 0, 512) && !nfc->commit(serial, 0, 513),
            "Type 1 commit");
      step();
      for (i = 0; i < 512; i++)
      {
         bool kept = i < 8 || (i >= 0x68 && i < 0x80);
         if (fake.mem[i] != (kept ? before[i] : 0xDD))
         {
            CHECK(0, "byte %u is %02x after the commit", i, fake.mem[i]);
            break;
         }
      }
      /* One byte takes its block with it and no more */
      memcpy(before, fake.mem, sizeof(before));
      memset(tag.data + 0x100, 0x99, 24);
      CHECK(nfc->commit(serial, 0x10b, 1), "commit refused");
      step();
      CHECK(!memcmp(fake.mem + 0x100, before + 0x100, 8)
            && fake.mem[0x108] == 0x99 && fake.mem[0x10f] == 0x99
            && !memcmp(fake.mem + 0x110, before + 0x110, 8),
            "a block that was not committed was written");

      /* A reader that passes no RSEG on takes a second look, with
       * READ8 */
      fake_field(false);
      step();
      fake.no_rseg = true;
      fake_type1(0xD2);
      step();
      CHECK(!nfc->get_tag(&tag), "a tag read with a command refused");
      step();
      CHECK(nfc->get_tag(&tag) && tag.size == 512
            && tag.type == RETRO_NFC_TAG_TYPE1 && tag.serial != serial
            && !memcmp(tag.data, fake.mem, 512),
            "no Type 1 tag read with READ8");
      fake.no_rseg = false;
      fake_field(false);
      step();
      CHECK(!nfc->get_tag(&tag), "a Type 1 tag that left");
   }

   /* The worker ends without being waited for; the wait here is the
    * test's, for the leak check */
   nfc_reader_deinit();
   CHECK(nfc_reader_flags() == 0, "flags %u after deinit", nfc_reader_flags());
   slock_lock(fake.lock);
   while (!fake.closed)
      scond_wait(fake.cond, fake.lock);
   slock_unlock(fake.lock);
   scond_free(fake.cond);
   slock_free(fake.lock);
}

int main(void)
{
   struct retro_nfc_interface nfc;

   test_negotiation(&nfc);
   test_sizes(&nfc);
   test_serial(&nfc);
   test_commit(&nfc);
   test_held(&nfc);
   test_hardware(&nfc);

   filestream_delete(TAG_PATH);
   filestream_delete(TAG_PATH ".tmp");
   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   printf("nfc_reader_test: ok\n");
   return 0;
}
