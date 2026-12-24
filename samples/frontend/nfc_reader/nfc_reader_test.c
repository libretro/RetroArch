/* The reader RETRO_ENVIRONMENT_GET_NFC_INTERFACE hands a core
 * (nfc/nfc_reader.c): negotiation, which file sizes are tags, the lent
 * memory and its serial, the ranges commit takes, what reaches the file
 * and when, and the reader held empty.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <streams/file_stream.h>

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
      CHECK(nfc->interface_version == RETRO_NFC_INTERFACE_VERSION,
            "asked %u, got %u", asked[i], nfc->interface_version);
      CHECK(nfc->get_tag && nfc->commit, "asked %u, not filled", asked[i]);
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

int main(void)
{
   struct retro_nfc_interface nfc;

   test_negotiation(&nfc);
   test_sizes(&nfc);
   test_serial(&nfc);
   test_commit(&nfc);
   test_held(&nfc);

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
