/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include <formats/rdvd_overlay.h>

static unsigned failures;
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)
static uint8_t bytes[128], pci[RDVD_PCI_BYTES - 1];
static uint32_t base[8 * 4], output[8 * 4];
static const uint32_t palette[16] = {0x00108080, 0x00eb8080, 0x00108080,
                                     0x007e8080};

static void u16(uint8_t *p, unsigned value)
{
   p[0] = (uint8_t)(value >> 8);
   p[1] = (uint8_t)value;
}
static void u32(uint8_t *p, uint32_t value)
{
   p[0] = (uint8_t)(value >> 24);
   p[1] = (uint8_t)(value >> 16);
   p[2] = (uint8_t)(value >> 8);
   p[3] = (uint8_t)value;
}
static size_t spu(bool regions, bool forced)
{
   unsigned at = 6, next;
   memset(bytes, 0, sizeof(bytes));
   bytes[3] = 6;
   bytes[4] = 0x90; /* Top field: two index-1 pixels. */
   bytes[5] = 0xa0; /* Bottom field: two index-2 pixels. */
   u16(bytes + at, 1);
   at += 4;
   bytes[at++] = forced ? 0 : 1;
   bytes[at++] = 3;
   bytes[at++] = 0x32;
   bytes[at++] = 0x10;
   bytes[at++] = 4;
   bytes[at++] = 0xff;
   bytes[at++] = 0xff;
   bytes[at++] = 5;
   bytes[at++] = 0;
   bytes[at++] = 0x10;
   bytes[at++] = 2;
   bytes[at++] = 0;
   bytes[at++] = 0x10;
   bytes[at++] = 2;
   bytes[at++] = 6;
   bytes[at++] = 0;
   bytes[at++] = 4;
   bytes[at++] = 0;
   bytes[at++] = 5;
   if (regions)
   {
      bytes[at++] = 7;
      bytes[at++] = 0;
      bytes[at++] = 16;
      bytes[at++] = 0;
      bytes[at++] = 1;
      bytes[at++] = 0x10;
      bytes[at++] = 2;
      bytes[at++] = 0;
      bytes[at++] = 2;
      bytes[at++] = 0x31;
      bytes[at++] = 0x20;
      bytes[at++] = 0x88;
      bytes[at++] = 0x88;
      bytes[at++] = 15;
      bytes[at++] = 255;
      bytes[at++] = 255;
      bytes[at++] = 255;
   }
   bytes[at++] = 255;
   next = at;
   u16(bytes + 8, next);
   u16(bytes + at, 2);
   u16(bytes + at + 2, at);
   at += 4;
   bytes[at++] = 2;
   bytes[at++] = 255;
   u16(bytes, at);
   return at;
}
static rdvd_packet_t hli(void)
{
   rdvd_packet_t p;
   unsigned i;
   memset(pci, 0, sizeof(pci));
   pci[97] = 1;
   u32(pci + 98, 2024);
   u32(pci + 102, 3000);
   u32(pci + 106, 2900);
   pci[110] = 0x10;
   pci[113] = pci[114] = 2;
   pci[116] = 1;
   u32(pci + 118, 0x3333ffffu);
   u32(pci + 122, 0x1111ffffu);
   for (i = 0; i < 2; i++)
   {
      uint8_t *b = pci + 142 + i * 18;
      unsigned x = i + 1;
      u32(b, (1u << 30) | (x << 20) | (x << 8));
      b[3] = 0;
      b[4] = 0x10;
      b[5] = 2;
      b[6] = 1;
      b[7] = 2;
      b[8] = 1;
      b[9] = 2;
      b[10] = 0x30;
      b[11] = 2;
      b[15] = (uint8_t)(i + 1);
   }
   memset(&p, 0, sizeof(p));
   p.kind = RDVD_PACKET_PCI;
   p.data = pci;
   p.size = sizeof(pci);
   return p;
}
static rdvd_overlay_t *setup(void)
{
   rdvd_overlay_t *o = rdvd_overlay_new();
   unsigned i;
   CHECK(o != NULL);
   if (!o)
      return NULL;
   rdvd_overlay_reset(o, 7);
   rdvd_overlay_palette(o, palette);
   for (i = 0; i < sizeof(base) / sizeof(base[0]); i++)
      base[i] = 0xa5102030u + ((i % 8 == 1 || i % 8 == 2) ? 0 : (unsigned)i);
   return o;
}
static void render(rdvd_overlay_t *o)
{
   uint32_t padded[4 * 11], source[4 * 9];
   unsigned w, h, x, y;
   CHECK(rdvd_overlay_render(o, base, 8, output, 8, 8, 4));
   CHECK(base[9] == 0xa5102030u && base[10] == 0xa5102030u);
   CHECK(output[0] == base[0] && output[31] == base[31]);
   /* Clip at every edge of the fixture and leave row padding intact. */
   for (y = 0; y < 4; y++)
      memcpy(source + 9 * y, base + 8 * y, 8 * sizeof(*source));
   for (h = 1; h <= 4; h++)
      for (w = 1; w <= 8; w++)
      {
         memset(padded, 0xcc, sizeof(padded));
         CHECK(rdvd_overlay_render(o, source, 9, padded, 11, w, h));
         for (y = 0; y < 4; y++)
            for (x = 0; x < 11; x++)
               CHECK(padded[11 * y + x] ==
                     (x < w && y < h ? output[8 * y + x] : 0xccccccccu));
      }
}
static void test_timing(void)
{
   rdvd_overlay_t *o = setup();
   unsigned revision;
   size_t n, count = spu(false, false);
   if (!o)
      return;
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 7, &n) ==
             RDVD_OVERLAY_READY &&
         n == count);
   memset(bytes, 0xcc,
          sizeof(bytes)); /* Retained SPU must survive PES reuse. */
   CHECK(rdvd_overlay_feed(o, bytes, 1, 2000, 7, &n) == RDVD_OVERLAY_BUSY &&
         !n);
   CHECK(rdvd_overlay_tick(o, 2023, 7));
   render(o);
   CHECK(output[9] == base[9]);
   CHECK(rdvd_overlay_tick(o, 2024, 7));
   revision = rdvd_overlay_revision(o);
   CHECK(rdvd_overlay_tick(o, 2025, 7) && rdvd_overlay_revision(o) == revision);
   rdvd_overlay_palette(o, palette);
   CHECK(rdvd_overlay_revision(o) == revision);
   render(o);
   CHECK(output[9] == 0xa5ffffffu && output[10] == 0xa5ffffffu);
   CHECK(output[17] == 0xa5000000u && output[18] == 0xa5000000u);
   render(o);
   CHECK(output[9] == 0xa5ffffffu); /* No new video or compounded alpha. */
   rdvd_overlay_subtitles(o, false);
   CHECK(rdvd_overlay_revision(o) != revision);
   render(o);
   CHECK(output[9] == base[9]);
   rdvd_overlay_subtitles(o, true);
   CHECK(rdvd_overlay_tick(o, 3047, 7));
   render(o);
   CHECK(output[9] == 0xa5ffffffu);
   CHECK(rdvd_overlay_tick(o, 3048, 7));
   render(o);
   CHECK(output[9] == base[9]);
   CHECK(!rdvd_overlay_tick(o, 1000, 7));
   CHECK(!rdvd_overlay_tick(o, 4000, 6));
   CHECK(!rdvd_overlay_render(o, base, 8, base, 8, 8, 4));
   CHECK(!rdvd_overlay_render(o, base, 8, base + 1, 8, 7, 3));
   rdvd_overlay_free(o);
}
static void test_regions(void)
{
   rdvd_overlay_t *o = setup();
   size_t n, count = spu(true, true), i;
   if (!o)
      return;
   for (i = 0; i < count; i++)
      CHECK(rdvd_overlay_feed(o, bytes + i, 1, 1000 + i, 7, &n) ==
                (i + 1 == count ? RDVD_OVERLAY_READY : RDVD_OVERLAY_MORE) &&
            n == 1);
   CHECK(rdvd_overlay_tick(o, 2024, 7));
   rdvd_overlay_subtitles(o, false);
   render(o);
   CHECK(output[9] == 0xa5ffffffu && output[17] == 0xa5000000u);
   CHECK(output[10] == 0xa5070f16u && output[18] == 0xa58f979eu);
   render(o);
   CHECK(output[18] == 0xa58f979eu);
   /* The second unit inherits the first unit's color regions. A third
    * unit overwrites the first slot before its own settings are due. */
   count = spu(false, true);
   CHECK(rdvd_overlay_feed(o, bytes, count, 3000, 7, &n) == RDVD_OVERLAY_READY);
   CHECK(rdvd_overlay_tick(o, 4024, 7));
   render(o);
   CHECK(output[10] == 0xa5070f16u && output[18] == 0xa58f979eu);
   count = spu(true, true);
   bytes[count - 13] = 0;
   bytes[count - 12] = 0;
   CHECK(rdvd_overlay_feed(o, bytes, count, 5000, 7, &n) == RDVD_OVERLAY_READY);
   render(o);
   CHECK(output[10] == 0xa5070f16u && output[18] == 0xa58f979eu);
   CHECK(rdvd_overlay_tick(o, 6024, 7));
   render(o);
   CHECK(output[10] == base[10] && output[18] == base[18]);
   rdvd_overlay_free(o);
}
static void test_highlights(void)
{
   rdvd_overlay_t *o = setup();
   rdvd_packet_t p = hli();
   uint8_t command[8];
   size_t n, count = spu(false, false);
   if (!o)
      return;
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 7, &n) == RDVD_OVERLAY_READY);
   CHECK(rdvd_overlay_pci(o, &p, 2000, 7));
   CHECK(!rdvd_overlay_selected(o));
   memset(pci, 0xff, sizeof(pci));
   CHECK(rdvd_overlay_tick(o, 2024, 7));
   CHECK(rdvd_overlay_selected(o) == 1);
   render(o);
   CHECK(output[9] == 0xa5808080u && output[10] == 0xa5ffffffu);
   CHECK(rdvd_overlay_move(o, RDVD_BUTTON_DOWN));
   CHECK(rdvd_overlay_selected(o) == 2);
   CHECK(rdvd_overlay_activate(o));
   rdvd_overlay_stream_reset(o);
   CHECK(rdvd_overlay_selected(o) == 2);
   render(o); CHECK(output[10] == base[10]);
   CHECK(rdvd_overlay_command(o, command) && command[0] == 0x30 &&
         command[5] == 2);
   CHECK(!rdvd_overlay_command(o, command));
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 7, &n) == RDVD_OVERLAY_READY);
   CHECK(rdvd_overlay_tick(o, 2024, 7));
   render(o);
   CHECK(output[10] == 0xa5ffffffu && output[18] == 0xa5ffffffu);
   memset(pci, 0, sizeof(pci));
   pci[97] = 2;
   CHECK(rdvd_overlay_pci(o, &p, 2100, 7));
   CHECK(rdvd_overlay_selected(o) == 2);
   pci[97] = 3;
   pci[142 + 18 + 10] = 0x55;
   CHECK(rdvd_overlay_pci(o, &p, 2100, 7));
   CHECK(rdvd_overlay_activate(o));
   CHECK(rdvd_overlay_command(o, command) && command[0] == 0x55);
   CHECK(rdvd_overlay_point(o, 1, 1) && rdvd_overlay_selected(o) == 1);
   CHECK(!rdvd_overlay_point(o, 0, 0));
   CHECK(rdvd_overlay_tick(o, 2900, 7));
   CHECK(!rdvd_overlay_activate(o) && !rdvd_overlay_move(o, RDVD_BUTTON_DOWN));
   CHECK(rdvd_overlay_tick(o, 3000, 7) && !rdvd_overlay_selected(o));
   p = hli();
   pci[117] = 2;
   CHECK(rdvd_overlay_pci(o, &p, 3000, 7));
   CHECK(!rdvd_overlay_command(o, command)); /* Expired forced action. */
   rdvd_overlay_reset(o, 8);
   rdvd_overlay_palette(o, palette);
   CHECK(rdvd_overlay_pci(o, &p, 2024, 8));
   CHECK(rdvd_overlay_command(o, command) && command[5] == 2);
   CHECK(rdvd_overlay_tick(o, 2100, 8) && !rdvd_overlay_command(o, command));
   pci[97] = 0;
   CHECK(rdvd_overlay_pci(o, &p, 2100, 8));
   CHECK(!rdvd_overlay_selected(o));
   rdvd_overlay_free(o);
}
static void test_replacement(void)
{
   rdvd_overlay_t *o = setup();
   size_t n, count = spu(false, false);
   if (!o)
      return;
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 7, &n) == RDVD_OVERLAY_READY);
   CHECK(rdvd_overlay_tick(o, 2024, 7));
   render(o);
   CHECK(output[9] == 0xa5ffffffu);
   count = spu(false, false);
   bytes[4] = 0xa0;
   bytes[5] = 0x90;
   /* Assemble a replacement while the first unit still has a stop
    * command pending. The caller can reuse each fragment at once. */
   CHECK(rdvd_overlay_feed(o, bytes, 1, 2500, 7, &n) == RDVD_OVERLAY_MORE && n == 1);
   bytes[0] = 0xcc;
   CHECK(rdvd_overlay_feed(o, bytes + 1, count - 1, 2600, 7, &n) ==
         RDVD_OVERLAY_READY && n == count - 1);
   memset(bytes, 0xcc, count);
   CHECK(rdvd_overlay_feed(o, bytes, 1, 2700, 7, &n) == RDVD_OVERLAY_BUSY && !n);
   CHECK(rdvd_overlay_tick(o, 2500, 7));
   render(o);
   CHECK(output[9] == 0xa5ffffffu); /* New packet is not its display start. */
   CHECK(rdvd_overlay_tick(o, 3048, 7));
   render(o);
   CHECK(output[9] == base[9]); /* Old stop survives future-unit arrival. */
   CHECK(rdvd_overlay_tick(o, 3524, 7));
   render(o);
   CHECK(output[9] == 0xa5000000u && output[17] == 0xa5ffffffu);
   count = spu(false, false);
   rdvd_overlay_reset(o, 9);
   rdvd_overlay_palette(o, palette);
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 9, &n) == RDVD_OVERLAY_READY);
   CHECK(rdvd_overlay_tick(o, 2024, 9));
   bytes[4] =
       0; /* Invalid top-field RLE must fail during tick, not presentation. */
   rdvd_overlay_reset(o, 10);
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 10, &n) ==
         RDVD_OVERLAY_READY);
   CHECK(!rdvd_overlay_tick(o, 2024, 10));
   rdvd_overlay_free(o);
}
static void test_auto_and_groups(void)
{
   rdvd_overlay_t *o = setup();
   rdvd_packet_t p = hli();
   uint8_t command[8];
   if (!o)
      return;
   pci[142 + 18 + 3] |= 0x40; /* Auto-action when selecting button 2. */
   CHECK(rdvd_overlay_pci(o, &p, 2024, 7));
   CHECK(!rdvd_overlay_command(o, command));
   CHECK(rdvd_overlay_move(o, RDVD_BUTTON_DOWN));
   CHECK(rdvd_overlay_command(o, command) && command[5] == 2);
   CHECK(rdvd_overlay_move(o, RDVD_BUTTON_DOWN));
   CHECK(!rdvd_overlay_command(
       o, command)); /* Staying selected does not repeat it. */
   p = hli();
   pci[110] = 0x20;
   memcpy(pci + 142 + 18 * 18, pci + 142, 36);
   pci[142 + 18 * 18 + 15] = 9;
   CHECK(rdvd_overlay_pci(o, &p, 2100, 7));
   CHECK(rdvd_overlay_group(o, 1));
   CHECK(!rdvd_overlay_group(o, 2));
   CHECK(rdvd_overlay_select(o, 1) && rdvd_overlay_activate(o));
   CHECK(rdvd_overlay_command(o, command) && command[5] == 9);
   rdvd_overlay_free(o);
}
static void test_bad(void)
{
   rdvd_overlay_t *o = setup();
   size_t n, count = spu(true, false);
   unsigned i;
   if (!o)
      return;
   for (i = 0; i < count; i++)
   {
      uint8_t saved = bytes[i];
      bytes[i] ^= 0x80;
      rdvd_overlay_feed(o, bytes, count, 1000, 7, &n);
      rdvd_overlay_reset(o, 7);
      bytes[i] = saved;
   }
   count = spu(true, false);
   bytes[count - 11] = 0; /* Damage mandatory regional terminator. */
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 7, &n) == RDVD_OVERLAY_ERROR);
   rdvd_overlay_reset(o, 8);
   CHECK(rdvd_overlay_feed(o, bytes, count, 1000, 7, &n) ==
             RDVD_OVERLAY_ERROR &&
         !n);
   rdvd_overlay_free(o);
}
int main(void)
{
   test_timing();
   test_regions();
   test_highlights();
   test_bad();
   test_replacement();
   test_auto_and_groups();
   printf("DVD overlay: %u failures\n", failures);
   return failures ? 1 : 0;
}
