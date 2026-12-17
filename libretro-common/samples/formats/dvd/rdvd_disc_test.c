/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <streams/rdvd_disc.h>

static unsigned failures;
static uint8_t bytes[8192], payload[4096], output[4096];
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)
static void write_file(const char *name, const void *data, size_t size)
{
   FILE *f = fopen(name, "wb");
   CHECK(f != NULL);
   if (!f)
      return;
   CHECK(fwrite(data, 1, size, f) == size);
   CHECK(!fclose(f));
}
static void management(int vts)
{
   memset(bytes, 0, sizeof(bytes));
   memcpy(bytes, vts ? "DVDVIDEO-VTS" : "DVDVIDEO-VMG", 12);
   bytes[0x1f] = 3;
   bytes[0x82] = 3;
   bytes[0x83] = 0xff;
   bytes[0x3f] = 1;
   bytes[vts ? 0xcb : 0xc7] = 1;
   bytes[vts ? 0xcf : 0xcb] = 2;
}
static void fixtures(void)
{
   uint8_t *t, *pgc;
   unsigned i;
   management(0);
   bytes[0x3f] = 2;
   t = bytes + 2048;
   t[1] = 1;
   t[7] = 19;
   t[9] = 1;
   t[11] = 2;
   t[14] = t[15] = 1;
   /* Deliberately use the backup management file. */
   write_file("VIDEO_TS.IFO", "bad", 3);
   write_file("VIDEO_TS.BUP", bytes, sizeof(bytes));
   management(1);
   t = bytes + 2048;
   t[1] = 1;
   t[7] = 19;
   t[11] = 12;
   t[13] = 1;
   t[15] = 1;
   t[17] = 1;
   t[19] = 2;
   t = bytes + 4096;
   t[1] = 1;
   t[6] = 1;
   t[7] = 0x35;
   t[15] = 16;
   pgc = t + 16;
   bytes[0x203] = 2;
   bytes[0x204] = 6 << 5; /* DTS logical track 0. */
   bytes[0x20c] = 0;      /* AC3 logical track 1. */
   pgc[12] = 0x80;
   pgc[14] = 0x83; /* Physical AC3 stream 3. */
   pgc[2] = pgc[3] = 2;
   pgc[230] = 0;
   pgc[231] = 236;
   pgc[232] = 0;
   pgc[233] = 238;
   pgc[234] = 1;
   pgc[235] = 30;
   pgc[236] = 1;
   pgc[237] = 2;
   /* Cell 1 is sector 0, cell 2 sector 2, forcing a discontinuity. */
   pgc[238 + 24 + 11] = 2;
   pgc[238 + 24 + 19] = 2;
   pgc[238 + 24 + 23] = 2;
   pgc[287] = pgc[289] = pgc[291] = pgc[293] = 1;
   write_file("VTS_01_0.IFO", bytes, sizeof(bytes));
   bytes[0x21] = 2;
   write_file("VTS_02_0.IFO", bytes, sizeof(bytes));
   for (i = 0; i < sizeof(payload); i++)
      payload[i] = (uint8_t)(i * 13 + 7);
   write_file("VTS_01_1.VOB", payload, sizeof(payload));
   write_file("VTS_01_2.VOB", payload, 2048);
   write_file("VIDEO_TS.VOB", payload, 2048);
   write_file("VTS_01_0.VOB", payload + 2048, 2048);
}
static void source(void)
{
   rdvd_disc_t *d;
   const rdvd_disc_info_t *info;
   d = rdvd_disc_open("VIDEO_TS.IFO", 1, 1);
   CHECK(d != NULL);
   if (!d)
      return;
   info = rdvd_disc_info(d);
   CHECK(info && info->titles == 1 && info->chapters == 2 &&
         info->chapter == 1);
#ifdef HAVE_RDTS_DECODER
   CHECK(info && info->audio_known && info->audio_kind == RDVD_PACKET_DTS &&
         info->audio_index == 0);
#else
   CHECK(info && info->audio_known && info->audio_kind == RDVD_PACKET_AC3 &&
         info->audio_index == 3);
#endif
   CHECK(rdvd_disc_read(d, output, 0) == 0);
   CHECK(rdvd_disc_read(d, output, 1000) == 1000);
   CHECK(!memcmp(output, payload, 1000));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 1048);
   CHECK(!memcmp(output, payload + 1000, 1048));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == -2);
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 2048);
   CHECK(!memcmp(output, payload, 2048));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 0);
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 0);
   CHECK(rdvd_disc_select(d, 1, 2));
   CHECK(rdvd_disc_info(d)->chapter == 2);
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 2048);
   CHECK(!rdvd_disc_select(d, 2, 1));
   CHECK(!rdvd_disc_info(d));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == -1);
   rdvd_disc_close(d);
   CHECK(!rdvd_disc_open("VIDEO_TS.IFO", 1, 3));
   CHECK(!rdvd_disc_open("VIDEO_TS.IFO", 0, 1));
   d = rdvd_disc_open("VTS_01_1.VOB", 1, 1);
   CHECK(d != NULL);
   if (d)
   {
      CHECK(rdvd_disc_read(d, output, sizeof(output)) == sizeof(output));
      CHECK(!memcmp(output, payload, sizeof(output)));
      CHECK(rdvd_disc_read(d, output, sizeof(output)) == 0);
      rdvd_disc_close(d);
   }
   CHECK(!rdvd_disc_open("VTS_01_1.VOB", 2, 1));
   rdvd_disc_close(NULL);
}
static bool cancel_read(void *opaque)
{
   return *(bool *)opaque;
}
static void navigation(void)
{
   rdvd_disc_t *d = rdvd_disc_open_navigation("VIDEO_TS.IFO");
   rdvd_ifo_t vmg, vts, same;
   rdvd_nav_location_t location;
   bool cancel = false;
   CHECK(d != NULL);
   if (!d)
      return;
   CHECK(rdvd_disc_info(d)->navavailable && !rdvd_disc_info(d)->raw &&
         !rdvd_disc_info(d)->physical);
   CHECK(!rdvd_disc_info(d)->title && !rdvd_disc_info(d)->chapter);
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 0);
   CHECK(rdvd_disc_ifo_view(d, 0, &vmg));
   CHECK(rdvd_disc_ifo_view(d, 1, &vts));
   CHECK(rdvd_disc_ifo_view(d, 1, &same) && same.data == vts.data);
   memset(&location, 0, sizeof(location));
   location.domain = RDVD_NAV_VMGM;
   CHECK(rdvd_disc_route(d, &location));
   CHECK(rdvd_disc_read(d, output, 1000) == 1000 &&
         !memcmp(output, payload, 1000));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 1048 &&
         !memcmp(output, payload + 1000, 1048));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 0);
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 0);
   CHECK(rdvd_disc_ifo_view(d, 1, &same) && same.data == vts.data);
   CHECK(rdvd_disc_ifo_view(d, 0, &same) && same.data == vmg.data);
   CHECK(vts.data[0] == 'D'); /* VMGM routing did not retire the VTS view. */
   CHECK(rdvd_disc_ifo_view(d, 2, &vts) && vts.version == 2);
   CHECK(rdvd_disc_ifo_view(d, 0, &same) && same.data == vmg.data);
   CHECK(vts.data[0x21] == 2);
   CHECK(rdvd_disc_ifo_view(d, 1, &vts) && !vts.version);
   location.domain = RDVD_NAV_TITLE;
   location.title_set = location.title = location.chapter = 1;
   location.first_sector = 1;
   location.last_sector = 2;
   CHECK(rdvd_disc_route(d, &location));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 2048 &&
         !memcmp(output, payload + 2048, 2048));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 2048 &&
         !memcmp(output, payload, 2048));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 0);
   CHECK(rdvd_disc_info(d)->chapter ==
         1); /* Explicit route never advances chapters. */
   location.domain = RDVD_NAV_VTS_MENU;
   location.first_sector = location.last_sector = 0;
   CHECK(rdvd_disc_route(d, &location));
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 2048 &&
         !memcmp(output, payload + 2048, 2048));
   CHECK(rdvd_disc_route(d, &location));
   rdvd_disc_set_cancel(d, cancel_read, &cancel);
   cancel = true;
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == -1);
   CHECK(rdvd_disc_error(d) == RDVD_DISC_ERROR_CANCELLED);
   rdvd_disc_close(d);
   d = rdvd_disc_open_navigation("VIDEO_TS.IFO");
   CHECK(d != NULL);
   if (d)
   {
      location.first_sector = 1;
      location.last_sector = 0;
      CHECK(!rdvd_disc_route(d, &location));
      CHECK(rdvd_disc_error(d) == RDVD_DISC_ERROR_METADATA);
      rdvd_disc_close(d);
   }
   CHECK(rename("VTS_01_1.VOB", "saved.vob") == 0);
   d = rdvd_disc_open_navigation("VIDEO_TS.IFO");
   CHECK(d != NULL); /* No implicit title opening during navigation setup. */
   rdvd_disc_close(d);
   CHECK(rename("saved.vob", "VTS_01_1.VOB") == 0);
   d = rdvd_disc_open_navigation("VTS_01_1.VOB");
   CHECK(d && rdvd_disc_info(d)->raw && !rdvd_disc_info(d)->navavailable);
   rdvd_disc_close(d);
}

static unsigned key_calls;
static bool image_key(void *opaque, const char *name, uint32_t lba,
                      bool absolute, uint8_t key[5])
{
   static const uint8_t supplied[5] = {1, 2, 3, 4, 5};
   (void)opaque;
   CHECK(!strcmp(name, "ENCRYPTED.VOB") && lba == 0 && !absolute);
   key_calls++;
   memcpy(key, supplied, 5);
   return true;
}
static void encrypted(void)
{
   static uint8_t ciphertext[2048], expected[2048];
   static const uint8_t key[5] = {1, 2, 3, 4, 5};
   rdvd_disc_t *d;
   unsigned i;
   for (i = 0; i < sizeof(ciphertext); i++)
      ciphertext[i] = (uint8_t)(i * 29 + 17);
   ciphertext[0] = ciphertext[1] = 0;
   ciphertext[2] = 1;
   ciphertext[3] = 0xba;
   ciphertext[4] = 0x44;
   ciphertext[13] &= 0xf8;
   ciphertext[14] = ciphertext[15] = 0;
   ciphertext[16] = 1;
   ciphertext[17] = 0xe0;
   ciphertext[18] = 7;
   ciphertext[19] = 0xec;
   ciphertext[20] = 0xa0;
   ciphertext[21] = ciphertext[22] = 0;
   write_file("ENCRYPTED.VOB", ciphertext, sizeof(ciphertext));
   memcpy(expected, ciphertext, sizeof(expected));
   CHECK(rdvd_css_unscramble(expected, key));
   d = rdvd_disc_open_navigation("ENCRYPTED.VOB");
   CHECK(d != NULL);
   if (!d)
      return;
   memset(output, 0xa5, sizeof(output));
   CHECK(rdvd_disc_read(d, output, 1) == -1);
   CHECK(rdvd_disc_error(d) == RDVD_DISC_ERROR_CSS && output[0] == 0xa5);
   rdvd_disc_set_key_provider(d, image_key, NULL);
   key_calls = 0;
   for (i = 0; i < sizeof(expected); i++)
      CHECK(rdvd_disc_read(d, output + i, 1) == 1);
   CHECK(key_calls == 1 && !memcmp(output, expected, sizeof(expected)));
   CHECK(rdvd_disc_read(d, output, 1) == 0);
   rdvd_disc_close(d);
   d = rdvd_disc_open_navigation("ENCRYPTED.VOB");
   CHECK(d != NULL);
   if (!d)
      return;
   rdvd_disc_set_key_provider(d, image_key, NULL);
   CHECK(rdvd_disc_read(d, output, sizeof(output)) == 2048);
   CHECK(!memcmp(output, expected, sizeof(expected)));
   rdvd_disc_close(d);
   remove("ENCRYPTED.VOB");
}
static void clear_system_header(void)
{
   static uint8_t sector[2048];
   static const uint8_t header[32] = {
       0,    0,    1,    0xba, 0x44, 0,    4,    0,    4,    1,    0x43,
       0x3b, 0x7b, 0xf8, 0,    0,    1,    0xbb, 0,    0x12, 0xa1, 0x9d,
       0xbd, 4,    0xe1, 0x7f, 0xb9, 0xe0, 0xe6, 0xb8, 0xc0, 0x20};
   rdvd_disc_t *d;
   memset(sector, 0, sizeof(sector));
   memcpy(sector, header, sizeof(header));
   write_file("SYSTEM.VOB", sector, sizeof(sector));
   d = rdvd_disc_open_navigation("SYSTEM.VOB");
   CHECK(d != NULL);
   if (d)
   {
      CHECK(rdvd_disc_read(d, output, 1000) == 1000);
      CHECK(!memcmp(output, sector, 1000));
      CHECK(rdvd_disc_read(d, output + 1000, 1048) == 1048);
      CHECK(!memcmp(output, sector, sizeof(sector)));
      CHECK(rdvd_disc_error(d) == RDVD_DISC_ERROR_NONE);
      rdvd_disc_close(d);
   }
   remove("SYSTEM.VOB");
}

static void authored(const char *path)
{
   rdvd_disc_t *d = rdvd_disc_open_navigation(path);
   rdvd_ifo_t vmg, vts, retained;
   rdvd_pgci_entry_t menu;
   rdvd_chapter_t chapter;
   rdvd_cell_t cell;
   rdvd_nav_location_t location;
   CHECK(d != NULL);
   if (!d)
      return;
   CHECK(rdvd_disc_info(d)->navavailable && !rdvd_disc_info(d)->title);
   CHECK(rdvd_disc_ifo_view(d, 1, &vts));
   CHECK(rdvd_disc_ifo_view(d, 0, &vmg));
   CHECK(rdvd_ifo_menu_read(&vmg, 0, RDVD_MENU_TITLE, &menu));
   CHECK(rdvd_pgc_cell_read(&menu.pgc, 1, &cell));
   memset(&location, 0, sizeof(location));
   location.domain = RDVD_NAV_VMGM;
   location.first_sector = cell.first_sector;
   location.last_sector = cell.last_sector;
   CHECK(rdvd_disc_route(d, &location));
   CHECK(rdvd_disc_read(d, output, 128) == 128);
   CHECK(!output[0] && !output[1] && output[2] == 1 && output[3] == 0xba);
   CHECK(rdvd_disc_ifo_view(d, 1, &retained) && retained.data == vts.data);
   CHECK(rdvd_ifo_menu_read(&vts, 0, RDVD_MENU_ROOT, &menu));
   CHECK(rdvd_pgc_cell_read(&menu.pgc, 1, &cell));
   location.domain = RDVD_NAV_VTS_MENU;
   location.title_set = 1;
   location.first_sector = cell.first_sector;
   location.last_sector = cell.last_sector;
   CHECK(rdvd_disc_route(d, &location));
   CHECK(rdvd_disc_read(d, output, 128) == 128 && output[3] == 0xba);
   CHECK(rdvd_ifo_chapter_read(&vts, 1, 2, &chapter));
   CHECK(rdvd_pgc_cell_read(&chapter.pgc, chapter.first_cell, &cell));
   location.domain = RDVD_NAV_TITLE;
   location.chapter = 2;
   location.title = location.local_title = 1;
   location.first_sector = cell.first_sector;
   location.last_sector = cell.last_sector;
   CHECK(rdvd_disc_route(d, &location));
   CHECK(rdvd_disc_read(d, output, 128) == 128 && output[3] == 0xba);
   rdvd_disc_close(d);
}
int main(int argc, char **argv)
{
   /* Run from a fresh temporary directory: fixtures use DVD filenames. */
   fixtures();
   source();
   navigation();
   encrypted();
   clear_system_header();
   if (argc > 1)
      authored(argv[1]);
   remove("VIDEO_TS.IFO");
   remove("VIDEO_TS.BUP");
   remove("VTS_01_0.IFO");
   remove("VTS_02_0.IFO");
   remove("VTS_01_1.VOB");
   remove("VTS_01_2.VOB");
   remove("VIDEO_TS.VOB");
   remove("VTS_01_0.VOB");
   printf("DVD title source: %u failures\n", failures);
   return failures ? 1 : 0;
}
