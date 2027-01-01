/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_nav.h>
#include <formats/rdvd_packet.h>

static uint8_t vmg[8192], sets[2][8192], loaded[8192];
static unsigned failures, loads[3];
#define CHECK(c)                                                               \
   do                                                                          \
   {                                                                           \
      if (!(c))                                                                \
      {                                                                        \
         fprintf(stderr, "line %u: %s\n", (unsigned)__LINE__, #c);             \
         failures++;                                                           \
      }                                                                        \
   } while (0)
static const uint8_t jump_vmg[8] = {0x30, 6, 0, 0, 0, 0x42, 0, 0};
static const uint8_t jump_vts[8] = {0x30, 6, 0, 1, 1, 0x83, 0, 0};
static const uint8_t jump_vts2[8] = {0x30, 6, 0, 1, 2, 0x83, 0, 0};
static const uint8_t jump_chapter[8] = {0x30, 5, 0, 2, 0, 1, 0, 0};
static const uint8_t jump_title[8] = {0x30, 2, 0, 0, 0, 1, 0, 0};
static const uint8_t resume[8] = {0x20, 1, 0, 0, 0, 0, 0, 16};
static const uint8_t select_button[8] = {0x56, 0, 0, 0, 4, 0, 0, 0};
static const uint8_t pre[8] = {0x71, 0, 0, 0, 0, 1, 0, 0};
static const uint8_t post[8] = {0x71, 0, 0, 0, 0, 99, 0, 0};
static const uint8_t cell_command[8] = {0x73, 0, 0, 0, 0, 1, 0, 0};

static void put16(uint8_t *p, unsigned value)
{
   p[0] = (uint8_t)(value >> 8);
   p[1] = (uint8_t)value;
}
static void put32(uint8_t *p, uint32_t value)
{
   p[0] = (uint8_t)(value >> 24);
   p[1] = (uint8_t)(value >> 16);
   p[2] = (uint8_t)(value >> 8);
   p[3] = (uint8_t)value;
}
static void header(uint8_t *p, bool title_set)
{
   memset(p, 0, 8192);
   memcpy(p, title_set ? "DVDVIDEO-VTS" : "DVDVIDEO-VMG", 12);
   put32(p + 0x1c, 3);
   put32(p + 0x80, 1023);
   put16(p + 0x3e, 2);
   put32(p + (title_set ? 0xc8 : 0xc4), 1);
   put32(p + (title_set ? 0xcc : 0xc8), 2);
   if (title_set)
      put32(p + 0xd0, 3);
   put16(p + 0x102, 1);
   put16(p + 0x154, 1);
   if (title_set)
   {
      put16(p + 0x202, 1);
      put16(p + 0x254, 1);
   }
}
static size_t pgc(uint8_t *p, unsigned cells, bool menu, const uint8_t *before,
                  const uint8_t *after, const uint8_t *cell)
{
   unsigned i, offset, table;
   memset(p, 0, 512);
   p[2] = p[3] = (uint8_t)cells;
   p[12] = 128;
   put32(p + 28, 0x80000000u);
   put32(p + 164, 0x108080);
   put32(p + 168, 0xeb8080);
   offset = 236;
   if (cells)
   {
      put16(p + 230, offset);
      for (i = 0; i < cells; i++)
         p[offset + i] = (uint8_t)(i + 1);
      offset += cells;
      put16(p + 232, offset);
      for (i = 0; i < cells; i++)
      {
         uint8_t *play = p + offset + i * 24;
         unsigned sector = menu ? 0 : (i + 1) * 10;
         put32(play + 8, sector);
         put32(play + 16, sector);
         put32(play + 20, sector + (menu ? 0 : 1));
         if (menu)
            play[2] = 255;
         if (cell && !i)
            play[3] = 1;
      }
      offset += cells * 24;
      put16(p + 234, offset);
      for (i = 0; i < cells; i++)
      {
         put16(p + offset + 4 * i, 1);
         p[offset + 4 * i + 3] = (uint8_t)(i + 1);
      }
      offset += cells * 4;
   }
   if (!before && !after && !cell)
      return offset;
   put16(p + 228, offset);
   table = offset;
   offset += 8;
   put16(p + table, before ? 1 : 0);
   put16(p + table + 2, after ? 1 : 0);
   put16(p + table + 4, cell ? 1 : 0);
   if (before)
   {
      memcpy(p + offset, before, 8);
      offset += 8;
   }
   if (after)
   {
      memcpy(p + offset, after, 8);
      offset += 8;
   }
   if (cell)
   {
      memcpy(p + offset, cell, 8);
      offset += 8;
   }
   put16(p + table + 6, offset - table - 1);
   return offset;
}
static uint8_t *menu_fixture(uint8_t *p, unsigned menu)
{
   size_t size;
   put16(p, 1);
   put16(p + 8, 0x656e);
   p[11] = 0xf8;
   put32(p + 12, 16);
   put16(p + 16, 1);
   p[24] = (uint8_t)(128 | menu);
   put32(p + 28, 16);
   size = pgc(p + 32, 1, true, select_button, NULL, NULL);
   put32(p + 20, (uint32_t)(16 + size - 1));
   put32(p + 4, (uint32_t)(32 + size - 1));
   return p + 32;
}
static void fixtures(void)
{
   unsigned i;
   size_t size;
   header(vmg, false);
   put32(vmg + 0x84, 512);
   pgc(vmg + 512, 0, false, jump_vmg, NULL, NULL);
   put16(vmg + 2048, 2);
   put32(vmg + 2052, 31);
   for (i = 0; i < 2; i++)
   {
      uint8_t *title = vmg + 2056 + i * 12;
      title[1] = 1;
      put16(title + 2, 2);
      title[6] = (uint8_t)(i + 1);
      title[7] = 1;
      header(sets[i], true);
      put16(sets[i] + 2048, 1);
      put32(sets[i] + 2052, 19);
      put32(sets[i] + 2056, 12);
      put16(sets[i] + 2060, 1);
      put16(sets[i] + 2062, 1);
      put16(sets[i] + 2064, 1);
      put16(sets[i] + 2066, 2);
      put16(sets[i] + 4096, 1);
      put32(sets[i] + 4108, 16);
      size = pgc(sets[i] + 4112, 2, false, pre, post, cell_command);
      put32(sets[i] + 4100, (uint32_t)(16 + size - 1));
      menu_fixture(sets[i] + 6144, RDVD_MENU_ROOT);
   }
   menu_fixture(vmg + 4096, RDVD_MENU_TITLE);
   memset(loads, 0, sizeof(loads));
}
static bool loader(void *opaque, unsigned set, rdvd_ifo_t *out)
{
   (void)opaque;
   if (set > 2)
      return false;
   loads[set]++;
   if (!set)
      return rdvd_ifo_read(vmg, sizeof(vmg), out);
   memset(loaded, 0xaa, sizeof(loaded));
   memcpy(loaded, sets[set - 1], sizeof(loaded));
   return rdvd_ifo_read(loaded, sizeof(loaded), out);
}
static rdvd_nav_session_t *start(void)
{
   rdvd_nav_session_t *n = rdvd_nav_new(loader, NULL, NULL);
   CHECK(n != NULL);
   if (n)
      CHECK(rdvd_nav_start(n, 0));
   return n;
}
static void journey(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   const rdvd_nav_view_t *view;
   fixtures();
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_VMGM);
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_WAIT);
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 100000000, &a) == RDVD_NAV_STILL &&
         a.deadline == (uint64_t)-1);
   CHECK(rdvd_nav_button_command(n, jump_vts, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_VTS_MENU && a.location.title_set == 1);
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STILL);
   CHECK(rdvd_nav_button_command(n, jump_chapter, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_TITLE && a.location.chapter == 2 &&
         a.location.first_sector == 20);
   view = rdvd_nav_view(n);
   CHECK(view && view->audio_enabled && view->audio_kind == RDVD_PACKET_AC3 &&
         view->palette[1] == 0xeb8080);
   CHECK(rdvd_nav_position(n, 21));
   CHECK(rdvd_nav_control(n, RDVD_NAV_TITLE_MENU, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_VMGM);
   CHECK(rdvd_nav_button_command(n, jump_vts2, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.title_set == 2 && a.location.domain == RDVD_NAV_VTS_MENU);
   CHECK(rdvd_nav_button_command(n, resume, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.title_set == 1 && a.location.domain == RDVD_NAV_TITLE &&
         a.location.first_sector == 21);
   CHECK(loads[1] == 2 && loads[2] == 1);
   CHECK(rdvd_nav_registers(n)->sprm[4] == 1 &&
         rdvd_nav_registers(n)->sprm[7] == 2);
   CHECK(rdvd_nav_control(n, RDVD_NAV_PREV_CHAPTER, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.chapter == 1);
   CHECK(rdvd_nav_registers(n)->gprm[0] == 1);
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.chapter == 2);
   CHECK(rdvd_nav_registers(n)->gprm[0] == 2);
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STOP);
   CHECK(rdvd_nav_registers(n)->gprm[0] == 99);
   rdvd_nav_free(n);
}
static void operations(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   fixtures();
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   rdvd_nav_vobu_uops(n, 1u << 17);
   CHECK(!rdvd_nav_control(n, RDVD_NAV_SELECT_BUTTON, 2, 0));
   CHECK(!rdvd_nav_button_command(n, jump_vts, 0));
   rdvd_nav_vobu_uops(n, 0);
   CHECK(rdvd_nav_control(n, RDVD_NAV_SELECT_BUTTON, 2, 0));
   CHECK(rdvd_nav_view(n)->button == 2);
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STILL);
   rdvd_nav_vobu_uops(n, 1u << 18);
   CHECK(!rdvd_nav_control(n, RDVD_NAV_STILL_OFF, 0, 0));
   rdvd_nav_vobu_uops(n, 0);
   CHECK(rdvd_nav_control(n, RDVD_NAV_STILL_OFF, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STOP);
   rdvd_nav_free(n);
   fixtures();
   menu_fixture(vmg + 4096, RDVD_MENU_TITLE)[237 + 2] = 2;
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(rdvd_nav_cell_end(n, 100));
   CHECK(rdvd_nav_service(n, 180099, &a) == RDVD_NAV_STILL);
   CHECK(rdvd_nav_service(n, 180100, &a) == RDVD_NAV_STOP);
   rdvd_nav_free(n);
}
static void modes(void)
{
   unsigned mode;
   for (mode = 0; mode < 2; mode++)
   {
      rdvd_nav_session_t *n;
      rdvd_nav_action_t a;
      unsigned first;
      fixtures();
      memcpy(vmg + 512 + 244, jump_title, 8);
      sets[0][4112 + 162] = (uint8_t)(mode ? 0x82 : 2);
      n = start();
      if (!n)
         return;
      CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
      first = a.location.program;
      CHECK(first >= 1 && first <= 2);
      CHECK(rdvd_nav_cell_end(n, 0));
      CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
      if (mode)
         CHECK(a.location.program != first);
      if (mode)
      {
         unsigned saved = a.location.program;
         CHECK(rdvd_nav_control(n, RDVD_NAV_ROOT_MENU, 0, 0));
         CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
         CHECK(rdvd_nav_control(n, RDVD_NAV_RESUME, 0, 0));
         CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.program == saved);
      }
      CHECK(rdvd_nav_cell_end(n, 0));
      CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STOP);
      rdvd_nav_free(n);
   }
}
static void looping(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   uint16_t before;
   static const uint8_t loop[] = {0, 1, 0, 0, 0, 0, 0, 1};
   fixtures();
   put16(vmg + 512 + 236, 2);
   memcpy(vmg + 512 + 244, cell_command, 8);
   memcpy(vmg + 512 + 252, loop, 8);
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_WAIT);
   before = rdvd_nav_registers(n)->gprm[0];
   CHECK(before > 0);
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_WAIT &&
         rdvd_nav_registers(n)->gprm[0] == before);
   CHECK(rdvd_nav_service(n, 1, &a) == RDVD_NAV_WAIT &&
         rdvd_nav_registers(n)->gprm[0] > before);
   rdvd_nav_free(n);
}
static void continuation_and_missing_menu(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   unsigned epoch;
   fixtures();
   memcpy(vmg + 512 + 244, jump_title, 8);
   sets[0][4112 + 238 + 3] = 0;
   put32(sets[0] + 4112 + 238 + 24 + 8, 12);
   put32(sets[0] + 4112 + 238 + 24 + 16, 12);
   put32(sets[0] + 4112 + 238 + 24 + 20, 13);
   put32(vmg + 0xc8, 0); put32(sets[0] + 0xd0, 0);
   n = start(); if (!n) return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   epoch = a.location.epoch;
   CHECK(!rdvd_nav_control(n, RDVD_NAV_TITLE_MENU, 0, 0));
   CHECK(!rdvd_nav_control(n, RDVD_NAV_ROOT_MENU, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_WAIT);
   CHECK(rdvd_nav_continue(n, &a) && a.location.cell == 2 && !a.location.discontinuity && a.location.epoch == epoch);
   CHECK(!rdvd_nav_continue(n, &a));
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STOP);
   rdvd_nav_free(n);
   fixtures(); put32(sets[0] + 0xd0, 0);
   n = start(); if (!n) return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(!rdvd_nav_control(n, RDVD_NAV_ROOT_MENU, 0, 0));
   CHECK(rdvd_nav_view(n) && rdvd_nav_view(n)->pgc.data);
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_WAIT);
   rdvd_nav_free(n);
}
static void resume_override(void)
{
   static const uint8_t call[8] = {0x30, 8, 0, 0, 2, 0x83, 0, 0};
   static const uint8_t rsm[8] = {0x20, 1, 0, 0, 0, 0, 12, 16};
   static const uint8_t current_menu[8] = {0x30, 6, 0, 1, 0, 0x83, 0, 0};
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   fixtures(); memcpy(vmg + 512 + 244, jump_title, 8);
   n = start(); if (!n) return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(rdvd_nav_button_command(n, call, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.domain == RDVD_NAV_VTS_MENU);
   CHECK(rdvd_nav_button_command(n, current_menu, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.title_set == 1);
   CHECK(rdvd_nav_button_command(n, rsm, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.cell == 2 && a.location.chapter == 2);
   CHECK(rdvd_nav_registers(n)->sprm[7] == 2 && rdvd_nav_view(n)->button == 3);
   rdvd_nav_free(n);
}
static void preferred_audio(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   rdvd_nav_config_t config;
   fixtures();
   put16(sets[0] + 0x202, 3);
   sets[0][0x204] = 6 << 5; put16(sets[0] + 0x206, 0x656e);
   sets[0][0x20c] = 0; put16(sets[0] + 0x20e, 0x656e);
   sets[0][0x214] = 4 << 5; put16(sets[0] + 0x216, 0x6672);
   sets[0][4112 + 14] = 0x81; sets[0][4112 + 16] = 0x82;
   memset(&config, 0, sizeof(config));
   config.menu_language = config.audio_language = 0x656e;
   n = rdvd_nav_new(loader, NULL, &config);
   CHECK(n && rdvd_nav_start(n, 0)); if (!n) return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(rdvd_nav_button_command(n, jump_title, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
#ifdef HAVE_RDTS_DECODER
   CHECK(rdvd_nav_view(n)->audio_kind == RDVD_PACKET_DTS && rdvd_nav_view(n)->audio_index == 0);
#else
   CHECK(rdvd_nav_view(n)->audio_kind == RDVD_PACKET_AC3 && rdvd_nav_view(n)->audio_index == 1);
#endif
   CHECK(!rdvd_nav_control(n, RDVD_NAV_AUDIO, 7, 0));
#ifdef HAVE_RDTS_DECODER
   CHECK(rdvd_nav_view(n)->audio_index == 0);
#else
   CHECK(rdvd_nav_view(n)->audio_index == 1);
#endif
   CHECK(rdvd_nav_control(n, RDVD_NAV_AUDIO, 15, 0));
   CHECK(rdvd_nav_control(n, RDVD_NAV_ROOT_MENU, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(rdvd_nav_button_command(n, jump_chapter, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(!rdvd_nav_view(n)->audio_enabled);
   rdvd_nav_free(n);
}
static void angle_links(void)
{
   static const uint8_t next[8] = {0x20, 1, 0, 0, 0, 0, 0, 2};
   static const uint8_t previous[8] = {0x20, 1, 0, 0, 0, 0, 0, 3};
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   size_t size;
   uint8_t *p;
   fixtures(); memcpy(vmg + 512 + 244, jump_title, 8);
   vmg[2057] = 2;
   p = sets[0] + 4112;
   size = pgc(p, 3, false, pre, post, NULL);
   p[2] = 2;
   p[239 + 24] = 0x50; p[239 + 48] = 0xd0;
   put32(sets[0] + 4100, (uint32_t)(16 + size - 1));
   n = start(); if (!n) return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(rdvd_nav_control(n, RDVD_NAV_ANGLE, 2, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(rdvd_nav_button_command(n, next, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.cell == 3);
   CHECK(rdvd_nav_button_command(n, previous, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.cell == 1);
   CHECK(rdvd_nav_button_command(n, next, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.cell == 3);
   CHECK(rdvd_nav_button_command(n, next, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STOP);
   rdvd_nav_free(n);
   fixtures(); memcpy(vmg + 512 + 244, jump_title, 8);
   sets[0][4112 + 238] = 0x90; sets[0][4112 + 238 + 24] = 0xd0;
   n = start(); if (!n) return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ERROR);
   rdvd_nav_free(n);
}
static void continuous(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   unsigned epoch, route;
   fixtures();
   memcpy(vmg + 512 + 244, jump_title, 8);
   /* Two physically adjacent cells without STC discontinuity. */
   put32(sets[0] + 4112 + 238 + 24 + 8, 12);
   put32(sets[0] + 4112 + 238 + 24 + 16, 12);
   put32(sets[0] + 4112 + 238 + 24 + 20, 13);
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.discontinuity);
   epoch = a.location.epoch;
   route = a.location.route_id;
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         !a.location.discontinuity && a.location.epoch == epoch &&
         a.location.route_id == route + 1);
   CHECK(rdvd_nav_control(n, RDVD_NAV_PREV_CHAPTER, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.discontinuity && a.location.epoch == epoch + 1);
   CHECK(rdvd_nav_view(n)->chapter_count == 2);
   CHECK(!rdvd_nav_control(n, RDVD_NAV_SELECT_CHAPTER, 0, 0));
   CHECK(!rdvd_nav_control(n, RDVD_NAV_SELECT_CHAPTER, 3, 0));
   rdvd_nav_vobu_uops(n, 1u << 5);
   CHECK(!rdvd_nav_control(n, RDVD_NAV_SELECT_CHAPTER, 2, 0));
   rdvd_nav_vobu_uops(n, 1u << 1);
   CHECK(!rdvd_nav_control(n, RDVD_NAV_SELECT_CHAPTER, 2, 0));
   rdvd_nav_vobu_uops(n, 0);
   CHECK(rdvd_nav_control(n, RDVD_NAV_SELECT_CHAPTER, 2, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.chapter == 2 && a.location.discontinuity);
   rdvd_nav_free(n);
}
static void timer_and_streams(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   unsigned epoch;
   static const uint8_t timer[8] = {0x52, 0, 0, 1, 0, 1, 0, 0};
   fixtures();
   memcpy(vmg + 512 + 244, jump_title, 8);
   memcpy(sets[0] + 4112 + 302, timer, 8);
   sets[0][4112 + 12] = 0x83;
   sets[0][0x204] = 4 << 5;
   put16(sets[0] + 0x254, 2);
   put32(sets[0] + 4112 + 28 + 4, 0x85060708u);
   sets[0][0x200] = 3 << 2;
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   epoch = a.location.epoch;
   CHECK(rdvd_nav_view(n)->audio_kind == RDVD_PACKET_LPCM &&
         rdvd_nav_view(n)->audio_index == 3);
   CHECK(rdvd_nav_control(n, RDVD_NAV_SUBPICTURE, 65, 0));
   CHECK(rdvd_nav_view(n)->subpicture_available);
   CHECK(rdvd_nav_view(n)->subpicture_enabled &&
         rdvd_nav_view(n)->subpicture_index == 6);
   CHECK(rdvd_nav_control(n, RDVD_NAV_SUBPICTURE, 1, 0));
   CHECK(rdvd_nav_view(n)->subpicture_available &&
         !rdvd_nav_view(n)->subpicture_enabled);
   CHECK(rdvd_nav_control(n, RDVD_NAV_SUBPICTURE, 63, 0));
   CHECK(rdvd_nav_view(n)->subpicture_available &&
         !rdvd_nav_view(n)->subpicture_enabled);
   CHECK(rdvd_nav_control(n, RDVD_NAV_AUDIO, 15, 0));
   CHECK(!rdvd_nav_view(n)->audio_enabled);
   CHECK(rdvd_nav_control(n, RDVD_NAV_AUDIO, 0, 0));
   CHECK(rdvd_nav_view(n)->audio_enabled && rdvd_nav_view(n)->audio_index == 3);
   CHECK(rdvd_nav_service(n, 89999, &a) == RDVD_NAV_WAIT);
   CHECK(rdvd_nav_service(n, 90000, &a) == RDVD_NAV_ROUTE &&
         a.location.epoch == epoch + 1);
   rdvd_nav_free(n);
}
static void angles_and_errors(void)
{
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   uint8_t *p;
   fixtures();
   memcpy(vmg + 512 + 244, jump_title, 8);
   vmg[2056 + 1] = 2;
   put16(vmg + 2056 + 2, 1);
   p = sets[0] + 4112;
   p[2] = 1;
   p[238] = 0x50;
   p[238 + 24] = 0xd0;
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.cell == 1);
   CHECK(rdvd_nav_control(n, RDVD_NAV_ANGLE, 2, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE && a.location.cell == 2 &&
         a.location.first_sector == 20);
   CHECK(!rdvd_nav_control(n, RDVD_NAV_ANGLE, 3, 0));
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_STOP);
   rdvd_nav_free(n);
   fixtures();
   vmg[512 + 244] = 0xe0;
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ERROR);
   CHECK(!rdvd_nav_view(n));
   rdvd_nav_free(n);
   fixtures();
   memcpy(vmg + 512 + 244, jump_title, 8);
   n = start();
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE);
   CHECK(!rdvd_nav_button_command(n, jump_vmg, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ERROR);
   rdvd_nav_free(n);
}
typedef struct fixture_files
{
   const char *directory;
   uint8_t *vmg, *vts;
   size_t vmg_size, vts_size;
} fixture_files_t;
static bool file_loader(void *opaque, unsigned set, rdvd_ifo_t *out)
{
   fixture_files_t *files = (fixture_files_t *)opaque;
   char path[1024], name[13];
   uint8_t **data = set ? &files->vts : &files->vmg;
   size_t *size = set ? &files->vts_size : &files->vmg_size;
   FILE *file;
   long length;
   if (!set && *data)
      return rdvd_ifo_read(*data, *size, out);
   if (strlen(files->directory) > 900 ||
       !rdvd_file_name(set, 0, RDVD_FILE_IFO, name, sizeof(name)))
      return false;
   strcpy(path, files->directory);
   strcat(path, "/");
   strcat(path, name);
   file = fopen(path, "rb");
   if (!file)
      return false;
   if (fseek(file, 0, SEEK_END) || (length = ftell(file)) <= 0 ||
       length > 4 * 1024 * 1024 || fseek(file, 0, SEEK_SET))
   {
      fclose(file);
      return false;
   }
   free(*data);
   *data = (uint8_t *)malloc((size_t)length);
   *size = 0;
   if (!*data)
   {
      fclose(file);
      return false;
   }
   *size = fread(*data, 1, (size_t)length, file);
   fclose(file);
   return *size == (size_t)length && rdvd_ifo_read(*data, *size, out);
}
static void authored(const char *directory)
{
   fixture_files_t files;
   rdvd_nav_session_t *n;
   rdvd_nav_action_t a;
   memset(&files, 0, sizeof(files));
   files.directory = directory;
   n = rdvd_nav_new(file_loader, &files, NULL);
   CHECK(n && rdvd_nav_start(n, 0));
   if (!n)
      return;
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_VMGM);
   CHECK(rdvd_nav_cell_end(n, 0));
   CHECK(rdvd_nav_service(n, 9000000, &a) == RDVD_NAV_STILL);
   CHECK(rdvd_nav_button_command(n, jump_title, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_TITLE);
   CHECK(rdvd_nav_control(n, RDVD_NAV_ROOT_MENU, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_VTS_MENU);
   CHECK(rdvd_nav_button_command(n, jump_chapter, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_TITLE && a.location.chapter == 2);
   CHECK(rdvd_nav_control(n, RDVD_NAV_ROOT_MENU, 0, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_VTS_MENU);
   CHECK(rdvd_nav_button_command(n, resume, 0));
   CHECK(rdvd_nav_service(n, 0, &a) == RDVD_NAV_ROUTE &&
         a.location.domain == RDVD_NAV_TITLE && a.location.chapter == 2);
   rdvd_nav_free(n);
   free(files.vmg);
   free(files.vts);
}
int main(int argc, char **argv)
{
   journey();
   operations();
   modes();
   looping();
   continuous();
   continuation_and_missing_menu();
   resume_override();
   preferred_audio();
   angle_links();
   timer_and_streams();
   angles_and_errors();
   if (argc > 1)
      authored(argv[1]);
   printf("DVD navigation: %u failures\n", failures);
   return failures ? 1 : 0;
}
