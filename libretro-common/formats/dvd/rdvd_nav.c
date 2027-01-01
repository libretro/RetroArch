/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/*
 * What it implements: DVD VM-driven program-chain/cell navigation, menu and
 * title controls, stream selection and navigation actions.
 *
 * What it does not implement: sector I/O, CSS decryption or media decoding; the
 * caller carries out the returned actions.
 */
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_nav.h>
#include <formats/rdvd_packet.h>

enum rdvd_nav_phase
{
   RDVD_NAV_PRE,
   RDVD_NAV_CELL,
   RDVD_NAV_CELL_COMMAND,
   RDVD_NAV_POST,
   RDVD_NAV_CELL_STILL,
   RDVD_NAV_PGC_STILL,
   RDVD_NAV_STOPPED,
   RDVD_NAV_FAILED
};
struct rdvd_nav_session
{
   rdvd_vm_t vm;
   rdvd_ifo_t vmg, vts;
   rdvd_nav_view_t view;
   rdvd_nav_location_t resume;
   rdvd_nav_config_t config;
   rdvd_nav_loader_t loader;
   void *opaque;
   uint64_t deadline, yielded_at;
   size_t pc;
   uint32_t vobu_uops, title_uops, position, resume_position;
   uint16_t resume_sprm[5];
   unsigned loaded_vts, menu_language, mode_remaining, shuffle_at;
   unsigned shuffle_count;
   unsigned resume_mode_remaining, resume_shuffle_at, resume_shuffle_count;
   uint8_t shuffle[255];
   uint8_t resume_shuffle[255];
   enum rdvd_nav_phase phase;
   bool route_pending, resume_valid, started, yielded;
   bool have_route, force_discontinuity;
   bool audio_explicit;
};

static unsigned rdvd_nav_u16(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}
static uint32_t rdvd_nav_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
          ((uint32_t)p[2] << 8) | p[3];
}
static unsigned rdvd_nav_random(rdvd_nav_session_t *n, unsigned limit)
{
   uint32_t value = n->vm.random_state;
   value ^= value << 13;
   value ^= value >> 17;
   value ^= value << 5;
   n->vm.random_state = value;
   return limit ? (unsigned)(((uint64_t)value * limit) >> 32) : 0;
}
static bool rdvd_nav_load(rdvd_nav_session_t *n, unsigned set)
{
   rdvd_ifo_t view;
   if (!set || set > n->vmg.title_sets)
      return false;
   if (n->loaded_vts == set)
      return true;
   /* No previous VTS view is touched after the loader can invalidate it. */
   memset(&n->vts, 0, sizeof(n->vts));
   if (n->view.location.domain == RDVD_NAV_TITLE ||
         n->view.location.domain == RDVD_NAV_VTS_MENU)
      memset(&n->view.pgc, 0, sizeof(n->view.pgc));
   if (!n->loader(n->opaque, set, &view) ||
       !rdvd_ifo_read(view.data, view.size, &n->vts) ||
       n->vts.kind != RDVD_IFO_VTS)
   {
      n->loaded_vts = 0;
      return false;
   }
   n->loaded_vts = set;
   return true;
}
static bool rdvd_nav_language(rdvd_nav_session_t *n, const rdvd_ifo_t *ifo,
                              rdvd_menu_language_t *language)
{
   rdvd_ifo_span_t span;
   rdvd_menu_table_t table;
   unsigned i;
   if (!rdvd_ifo_table_read(ifo, RDVD_IFO_MENU, &span) ||
       !rdvd_menu_table_read(span.data, span.size, &table))
      return false;
   if (rdvd_ifo_menu_language_find(ifo, n->vm.sprm[0], 0, &i) &&
       rdvd_menu_language_read(&table, i, language))
   {
      n->menu_language = i;
      return true;
   }
   n->menu_language = 0;
   return table.languages && rdvd_menu_language_read(&table, 0, language);
}
static bool rdvd_nav_global_title(rdvd_nav_session_t *n, unsigned set,
                                  unsigned local, unsigned *global)
{
   unsigned i;
   rdvd_title_t title;
   for (i = 1; i <= 99; i++)
   {
      if (!rdvd_ifo_title_read(&n->vmg, i, &title))
         break;
      if (title.title_set == set && title.local_title == local)
      {
         *global = i;
         return true;
      }
   }
   return false;
}
static unsigned rdvd_nav_program(const rdvd_pgc_t *pgc, unsigned cell)
{
   unsigned i;
   for (i = pgc->programs; i > 0; i--)
      if (cell >= pgc->data[pgc->offsets[1] + i - 1])
         return i;
   return 0;
}
static unsigned rdvd_nav_chapter(rdvd_nav_session_t *n)
{
   rdvd_title_t title;
   rdvd_chapter_t chapter;
   unsigned i, result = n->view.location.chapter, best = 0;
   if (n->view.location.domain != RDVD_NAV_TITLE ||
       !rdvd_ifo_title_read(&n->vmg, n->view.location.title, &title))
      return n->view.location.chapter;
   for (i = 1; i <= title.chapters && i <= 1023; i++)
   {
      if (!rdvd_ifo_chapter_read(&n->vts, title.local_title, i, &chapter))
         break;
      if (chapter.pgc_number == n->view.location.pgc &&
          chapter.first_cell <= n->view.location.cell
          && (chapter.first_cell > best
             || (chapter.first_cell == best && i == n->view.location.chapter)))
      {
         result = i;
         best = chapter.first_cell;
      }
   }
   return result;
}
static unsigned rdvd_nav_audio_kind(unsigned format)
{
   switch (format)
   {
   case 0:
      return RDVD_PACKET_AC3;
   case 4:
      return RDVD_PACKET_LPCM;
   case 6:
      return RDVD_PACKET_DTS;
   }
   return RDVD_NAV_AUDIO_UNSUPPORTED;
}
static bool rdvd_nav_refresh(rdvd_nav_session_t *n, bool choose)
{
   const rdvd_ifo_t *ifo = &n->view.ifo;
   const rdvd_pgc_t *pgc = &n->view.pgc;
   const uint8_t *attr;
   unsigned base = n->view.location.domain == RDVD_NAV_TITLE ? 0x200 : 0x100;
   unsigned count, i, selected = n->vm.sprm[1], fallback = 15, preferred = 15;
   bool fallback_supported = false, preferred_supported = false;
   uint32_t control;
   if (!pgc->data || pgc->size < 236 || ifo->size < base + 0x56)
      return false;
   n->view.prohibited =
       rdvd_nav_u32(pgc->data + 8) | n->vobu_uops | n->title_uops;
   for (i = 0; i < 16; i++)
      if (!rdvd_pgc_palette_read(pgc, i, &n->view.palette[i]))
         return false;
   count = rdvd_nav_u16(ifo->data + base + 2);
   if (count > 8)
      return false;
   if (choose && (!n->audio_explicit || (selected != 15 &&
            (selected >= count || !(pgc->data[12 + 2 * selected] & 128)))))
   {
      selected = 15;
      for (i = 0; i < count; i++)
      {
         unsigned kind;
         bool supported;
         if (!(pgc->data[12 + 2 * i] & 128))
            continue;
         attr = ifo->data + base + 4 + 8 * i;
         kind = rdvd_nav_audio_kind(attr[0] >> 5);
         supported = kind == RDVD_PACKET_AC3 || kind == RDVD_PACKET_LPCM
#ifdef HAVE_RDTS_DECODER
               || kind == RDVD_PACKET_DTS
#endif
               ;
         if (fallback == 15 || (!fallback_supported && supported))
         {
            fallback = i;
            fallback_supported = supported;
         }
         if (rdvd_nav_u16(attr + 2) == n->vm.sprm[16])
         {
            if (preferred == 15 || (!preferred_supported && supported))
            {
               preferred = i;
               preferred_supported = supported;
            }
         }
      }
      if (selected == 15)
         selected = preferred != 15 ? preferred : fallback;
      n->vm.sprm[1] = (uint16_t)selected;
   }
   n->view.audio_enabled = false;
   n->view.audio_kind = RDVD_PACKET_NONE;
   n->view.audio_index = 0;
   if (selected < count && (pgc->data[12 + 2 * selected] & 128))
   {
      n->view.audio_index = pgc->data[12 + 2 * selected] & 127;
      if (n->view.audio_index > 7)
         return false;
      n->view.audio_kind =
          rdvd_nav_audio_kind(ifo->data[base + 4 + 8 * selected] >> 5);
      n->view.audio_enabled = true;
   }
   count = rdvd_nav_u16(ifo->data + base + 0x54);
   if (count > 32)
      return false;
   selected = n->vm.sprm[2] & 63;
   n->view.subpicture_enabled = false;
   n->view.subpicture_available = false;
   n->view.subpicture_index = 0;
   if ((n->view.location.domain != RDVD_NAV_TITLE && selected >= 62) ||
       selected == 63)
   {
      selected = count;
      for (i = 0; i < count; i++)
         if (pgc->data[28 + 4 * i] & 128)
         {
            selected = i;
            break;
         }
   }
   if (selected < count)
   {
      unsigned mode = (n->vm.sprm[14] >> 8) & 3;
      unsigned field = mode == 1                           ? 3
                       : mode == 2                         ? 2
                       : ((ifo->data[base] >> 2) & 3) == 3 ? 1
                                                           : 0;
      control = rdvd_nav_u32(pgc->data + 28 + 4 * selected);
      n->view.subpicture_index = (control >> (24 - 8 * field)) & 31;
      n->view.subpicture_available = (control & 0x80000000u) != 0;
      n->view.subpicture_enabled = n->view.subpicture_available &&
                                   ((n->vm.sprm[2] & 64) != 0 ||
                                    n->view.location.domain != RDVD_NAV_TITLE);
   }
   n->view.angle = n->vm.sprm[3];
   n->view.button = n->vm.sprm[8] >> 10;
   return true;
}
static unsigned rdvd_nav_mode_program(rdvd_nav_session_t *n)
{
   unsigned count = n->view.pgc.programs;
   if (!(n->view.pgc.data[162] & 128))
      return 1 + rdvd_nav_random(n, count);
   if (n->shuffle_at == n->shuffle_count)
   {
      unsigned i;
      n->shuffle_count = count;
      n->shuffle_at = 0;
      for (i = 0; i < count; i++)
         n->shuffle[i] = (uint8_t)(i + 1);
      for (i = count; i > 1; i--)
      {
         unsigned pick = rdvd_nav_random(n, i);
         uint8_t value = n->shuffle[i - 1];
         n->shuffle[i - 1] = n->shuffle[pick];
         n->shuffle[pick] = value;
      }
   }
   return n->shuffle[n->shuffle_at++];
}
static bool rdvd_nav_cell_block(const rdvd_pgc_t *pgc, unsigned number,
      unsigned *first, unsigned *last)
{
   rdvd_cell_t cell;
   unsigned count;
   *first = *last = number;
   if (!rdvd_pgc_cell_read(pgc, number, &cell))
      return false;
   if (!cell.block_type)
      return !cell.block_mode;
   if (cell.block_type != 1)
      return false;
   while (cell.block_mode != 1)
   {
      if (*first <= 1 || !rdvd_pgc_cell_read(pgc, --*first, &cell)
            || cell.block_type != 1)
         return false;
   }
   for (count = 0; count < 9; count++)
   {
      *last = *first + count;
      if (!rdvd_pgc_cell_read(pgc, *last, &cell) || cell.block_type != 1
            || (count && cell.block_mode != 2 && cell.block_mode != 3))
         return false;
      if (count && cell.block_mode == 3)
         return true;
   }
   return false;
}
static bool rdvd_nav_set_cell(rdvd_nav_session_t *n, unsigned number)
{
   rdvd_cell_t cell;
   unsigned first, last;
   bool discontinuity;
   if (!rdvd_nav_cell_block(&n->view.pgc, number, &first, &last)
         || !rdvd_pgc_cell_read(&n->view.pgc, number, &cell))
      return false;
   if (cell.block_type == 1)
   {
      unsigned angle = n->vm.sprm[3] ? n->vm.sprm[3] : 1;
      if (angle > last - first + 1 ||
          !rdvd_pgc_cell_read(&n->view.pgc, first + angle - 1, &cell))
         return false;
      number = first + angle - 1;
   }
   else if (cell.block_type)
      return false;
   discontinuity = n->force_discontinuity || !n->have_route ||
                   cell.stc_discontinuity ||
                   (!cell.seamless &&
                    (n->view.location.last_sector == (uint32_t)-1 ||
                     n->view.location.last_sector + 1 != cell.first_sector));
   n->view.location.cell = number;
   n->view.location.program = rdvd_nav_program(&n->view.pgc, number);
   n->view.location.chapter = rdvd_nav_chapter(n);
   n->view.location.first_sector = cell.first_sector;
   n->view.location.last_sector = cell.last_sector;
   n->position = cell.first_sector;
   n->view.location.route_id++;
   if (discontinuity)
      n->view.location.epoch++;
   n->view.location.discontinuity = discontinuity;
   n->have_route = true;
   n->force_discontinuity = false;
   n->vobu_uops = 0;
   if (n->view.location.domain == RDVD_NAV_TITLE)
   {
      n->vm.sprm[4] = (uint16_t)n->view.location.title;
      n->vm.sprm[5] = (uint16_t)n->view.location.local_title;
      n->vm.sprm[6] = (uint16_t)n->view.location.pgc;
      n->vm.sprm[7] = (uint16_t)n->view.location.chapter;
   }
   n->route_pending = true;
   n->phase = RDVD_NAV_CELL;
   return n->view.location.program && rdvd_nav_refresh(n, false);
}
static bool rdvd_nav_enter_pgc(rdvd_nav_session_t *n, unsigned domain,
                               unsigned set, unsigned number, unsigned cell,
                               bool pre)
{
   rdvd_pgc_t pgc;
   rdvd_pgci_entry_t entry;
   rdvd_ifo_span_t span;
   rdvd_pgci_table_t table;
   rdvd_menu_language_t language;
   const rdvd_ifo_t *ifo = &n->vmg;
   if (domain == RDVD_NAV_TITLE || domain == RDVD_NAV_VTS_MENU)
   {
      if (!rdvd_nav_load(n, set))
         return false;
      ifo = &n->vts;
   }
   if (domain == RDVD_NAV_FIRST_PLAY)
   {
      if (!rdvd_ifo_first_play_read(&n->vmg, &pgc))
         return false;
   }
   else
   {
      if (!number)
         return false;
      if (domain == RDVD_NAV_TITLE)
      {
         if (!rdvd_ifo_table_read(ifo, RDVD_IFO_PGCIT, &span) ||
             !rdvd_pgci_table_read(span.data, span.size, &table))
            return false;
      }
      else
      {
         if (!rdvd_nav_language(n, ifo, &language))
            return false;
         table = language.chains;
      }
      if (!rdvd_pgci_entry_read(&table, number - 1, &entry))
         return false;
      pgc = entry.pgc;
   }
   n->view.pgc = pgc;
   if (pgc.command_counts[0] + pgc.command_counts[1] + pgc.command_counts[2] > 128
         || (pgc.data[162] && (!(pgc.data[162] & 127) || !pgc.programs)))
      return false;
   if (domain != n->view.location.domain || set != n->view.location.title_set)
      n->vm.sprm[9] = 0;
   n->view.ifo = *ifo;
   n->view.location.domain = domain;
   n->view.location.title_set = set;
   n->view.location.pgc = number;
   n->force_discontinuity = true;
   n->view.location.cell = cell ? cell : 1;
   n->view.location.program =
       pgc.cells ? rdvd_nav_program(&pgc, n->view.location.cell) : 0;
   if (domain == RDVD_NAV_TITLE)
   {
      n->view.location.chapter = rdvd_nav_chapter(n);
      n->vm.sprm[4] = (uint16_t)n->view.location.title;
      n->vm.sprm[5] = (uint16_t)n->view.location.local_title;
      n->vm.sprm[6] = (uint16_t)number;
      n->vm.sprm[7] = (uint16_t)n->view.location.chapter;
   }
   n->pc = 0;
   n->vobu_uops = n->title_uops = 0;
   n->view.chapter_count = 0;
   if (domain == RDVD_NAV_TITLE)
   {
      rdvd_title_t title;
      if (!rdvd_ifo_title_read(&n->vmg, n->view.location.title, &title)
            || title.chapters > 1023)
         return false;
      n->view.chapter_count = title.chapters;
      n->title_uops = title.playback_flags & 3;
   }
   n->mode_remaining = pgc.data[162] & 127;
   n->shuffle_at = n->shuffle_count = 0;
   if (n->mode_remaining && pgc.programs && pre)
   {
      unsigned program = rdvd_nav_mode_program(n);
      n->view.location.cell = pgc.data[pgc.offsets[1] + program - 1];
      n->view.location.program = program;
   }
   n->route_pending = false;
   n->yielded = false;
   n->phase = pre ? RDVD_NAV_PRE : RDVD_NAV_CELL;
   if (!rdvd_nav_refresh(n, true))
      return false;
   if (!pre && pgc.cells)
      return rdvd_nav_set_cell(n, n->view.location.cell);
   return true;
}
static bool rdvd_nav_enter_title(rdvd_nav_session_t *n, unsigned global,
                                 unsigned chapter, bool pre)
{
   rdvd_title_t title;
   rdvd_chapter_t target;
   if (!rdvd_ifo_title_read(&n->vmg, global, &title) || !chapter ||
       chapter > title.chapters || title.chapters > 1023 || !rdvd_nav_load(n, title.title_set) ||
       !rdvd_ifo_chapter_read(&n->vts, title.local_title, chapter, &target))
      return false;
   n->view.location.title = global;
   n->view.location.local_title = title.local_title;
   n->view.location.chapter = chapter;
   n->vm.sprm[9] = 0;
   return rdvd_nav_enter_pgc(n, RDVD_NAV_TITLE, title.title_set,
                             target.pgc_number, target.first_cell, pre);
}
static bool rdvd_nav_menu_number(rdvd_nav_session_t *n, unsigned domain,
      unsigned set, unsigned menu, unsigned *number)
{
   rdvd_menu_language_t language;
   const rdvd_ifo_t *ifo = &n->vmg;
   unsigned i;
   if (domain == RDVD_NAV_VTS_MENU)
   {
      if (!rdvd_nav_load(n, set))
         return false;
      ifo = &n->vts;
   }
   if (!rdvd_nav_language(n, ifo, &language))
      return false;
   for (i = 0; i < language.chains.entries; i++)
   {
      unsigned id = language.chains.data[8 + (size_t)i * 8];
      if ((id & 128) && (id & 15) == menu)
      {
         *number = i + 1;
         return true;
      }
   }
   return false;
}
static bool rdvd_nav_enter_menu(rdvd_nav_session_t *n, unsigned domain,
      unsigned set, unsigned menu, unsigned number)
{
   if (!number && !rdvd_nav_menu_number(n, domain, set, menu, &number))
      return false;
   return rdvd_nav_enter_pgc(n, domain, set, number, 0, true);
}

static void rdvd_nav_save_resume(rdvd_nav_session_t *n, unsigned cell)
{
   unsigned i;
   n->resume = n->view.location;
   n->resume_position = n->position;
   if (cell)
   {
      n->resume.cell = cell;
      n->resume_position = (uint32_t)-1;
   }
   for (i = 0; i < 5; i++)
      n->resume_sprm[i] = n->vm.sprm[4 + i];
   n->resume_valid = true;
   n->resume_mode_remaining = n->mode_remaining;
   n->resume_shuffle_at = n->shuffle_at;
   n->resume_shuffle_count = n->shuffle_count;
   if (n->shuffle_count)
      memcpy(n->resume_shuffle, n->shuffle, n->shuffle_count);
}
static bool rdvd_nav_restore_resume(rdvd_nav_session_t *n)
{
   unsigned i, epoch = n->view.location.epoch;
   unsigned route_id = n->view.location.route_id;
   rdvd_nav_location_t saved = n->resume;
   if (!n->resume_valid)
      return false;
   n->view.location = saved;
   n->view.location.epoch = epoch;
   n->view.location.route_id = route_id;
   if (!rdvd_nav_enter_pgc(n, RDVD_NAV_TITLE, saved.title_set, saved.pgc,
                           saved.cell, false))
      return false;
   if (n->resume_position != (uint32_t)-1 &&
       n->resume_position >= n->view.location.first_sector &&
       n->resume_position <= n->view.location.last_sector)
   {
      n->view.location.first_sector = n->resume_position;
      n->position = n->resume_position;
   }
   for (i = 0; i < 5; i++)
      n->vm.sprm[4 + i] = n->resume_sprm[i];
   n->vm.sprm[7] = (uint16_t)n->view.location.chapter;
   n->mode_remaining = n->resume_mode_remaining;
   n->shuffle_at = n->resume_shuffle_at;
   n->shuffle_count = n->resume_shuffle_count;
   if (n->shuffle_count)
      memcpy(n->shuffle, n->resume_shuffle, n->shuffle_count);
   return rdvd_nav_refresh(n, false);
}
static bool rdvd_nav_program_route(rdvd_nav_session_t *n, unsigned program)
{
   unsigned first, last;
   if (!rdvd_pgc_program_cells(&n->view.pgc, program, &first, &last))
      return false;
   n->yielded = false;
   return rdvd_nav_set_cell(n, first);
}
static bool rdvd_nav_link(rdvd_nav_session_t *n, const rdvd_vm_effect_t *e)
{
   unsigned domain = n->view.location.domain;
   unsigned set = n->view.location.title_set;
   unsigned target = e->target;
   unsigned first, last;
   if (e->kind == RDVD_VM_LINK_PGC)
      return domain != RDVD_NAV_FIRST_PLAY &&
             rdvd_nav_enter_pgc(n, domain, set, target, 0, true);
   if (e->kind == RDVD_VM_LINK_PTT)
   {
      rdvd_chapter_t chapter;
      if (domain != RDVD_NAV_TITLE ||
          !rdvd_ifo_chapter_read(&n->vts, n->view.location.local_title, target,
                                 &chapter))
         return false;
      if (chapter.pgc_number == n->view.location.pgc)
         return rdvd_nav_set_cell(n, chapter.first_cell);
      return rdvd_nav_enter_title(n, n->view.location.title, target, false);
   }
   if (e->kind == RDVD_VM_LINK_PROGRAM)
      return rdvd_nav_program_route(n, target);
   if (e->kind == RDVD_VM_LINK_CELL)
      return rdvd_nav_set_cell(n, target);
   if (e->kind != RDVD_VM_LINK_SUB)
      return false;
   switch (target)
   {
   case RDVD_VM_LINK_NONE:
      return true;
   case RDVD_VM_LINK_TOP_CELL:
      return rdvd_nav_set_cell(n, n->view.location.cell);
   case RDVD_VM_LINK_NEXT_CELL:
      if (!rdvd_nav_cell_block(&n->view.pgc, n->view.location.cell, &first, &last))
         return false;
      if (last < n->view.pgc.cells)
         return rdvd_nav_set_cell(n, last + 1);
      n->phase = RDVD_NAV_POST;
      n->route_pending = false;
      n->pc = 0;
      return true;
   case RDVD_VM_LINK_PREV_CELL:
      return rdvd_nav_cell_block(&n->view.pgc, n->view.location.cell,
            &first, &last) && first > 1
         && rdvd_nav_set_cell(n, first - 1);
   case RDVD_VM_LINK_TOP_PROGRAM:
      return rdvd_nav_program_route(n, n->view.location.program);
   case RDVD_VM_LINK_NEXT_PROGRAM:
      if (n->view.location.program < n->view.pgc.programs)
         return rdvd_nav_program_route(n, n->view.location.program + 1);
      n->phase = RDVD_NAV_POST;
      n->route_pending = false;
      n->pc = 0;
      return true;
   case RDVD_VM_LINK_PREV_PROGRAM:
      return n->view.location.program > 1 &&
             rdvd_nav_program_route(n, n->view.location.program - 1);
   case RDVD_VM_LINK_TOP_PGC:
      return rdvd_nav_enter_pgc(n, domain, set, n->view.location.pgc, 0, true);
   case RDVD_VM_LINK_NEXT_PGC:
      target = rdvd_nav_u16(n->view.pgc.data + 156);
      break;
   case RDVD_VM_LINK_PREV_PGC:
      target = rdvd_nav_u16(n->view.pgc.data + 158);
      break;
   case RDVD_VM_LINK_UP_PGC:
      target = rdvd_nav_u16(n->view.pgc.data + 160);
      break;
   case RDVD_VM_LINK_TAIL_PGC:
      n->phase = RDVD_NAV_POST;
      n->route_pending = false;
      n->pc = 0;
      return true;
   case RDVD_VM_LINK_RESUME:
      if (!rdvd_nav_restore_resume(n))
         return false;
      if (e->button)
         n->vm.sprm[8] = (uint16_t)(e->button << 10);
      return rdvd_nav_refresh(n, false);
   default:
      return false;
   }
   return target && domain != RDVD_NAV_FIRST_PLAY &&
          rdvd_nav_enter_pgc(n, domain, set, target, 0, true);
}
static bool rdvd_nav_session_transfer(rdvd_nav_session_t *n,
                                      const rdvd_vm_effect_t *e)
{
   unsigned domain = n->view.location.domain;
   unsigned set = n->view.location.title_set;
   unsigned global;
   n->yielded = false;
   if (e->kind == RDVD_VM_EFFECT_NONE)
      return rdvd_nav_refresh(n, false);
   if (e->kind == RDVD_VM_EXIT)
   {
      n->phase = RDVD_NAV_STOPPED;
      n->route_pending = false;
      return true;
   }
   if (e->kind >= RDVD_VM_LINK_SUB && e->kind <= RDVD_VM_LINK_CELL)
   {
      n->force_discontinuity = true;
      return rdvd_nav_link(n, e);
   }
   if (e->kind == RDVD_VM_JUMP_TITLE)
      return (domain == RDVD_NAV_FIRST_PLAY || domain == RDVD_NAV_VMGM) &&
             rdvd_nav_enter_title(n, e->title, 1, true);
   if (e->kind == RDVD_VM_JUMP_VTS_TITLE || e->kind == RDVD_VM_JUMP_VTS_PTT)
      return (domain == RDVD_NAV_VTS_MENU || domain == RDVD_NAV_TITLE) &&
             rdvd_nav_global_title(n, set, e->title, &global) &&
             rdvd_nav_enter_title(
                 n, global, e->kind == RDVD_VM_JUMP_VTS_PTT ? e->target : 1,
                 true);
   if (e->kind != RDVD_VM_JUMP_SS && e->kind != RDVD_VM_CALL_SS)
      return false;
   if (e->kind == RDVD_VM_CALL_SS)
   {
      if (domain != RDVD_NAV_TITLE)
         return false;
      rdvd_nav_save_resume(n, e->resume_cell);
   }
   else if (domain == RDVD_NAV_TITLE)
      return false;
   switch (e->system_space)
   {
   case RDVD_VM_SS_FIRST_PLAY:
      return domain != RDVD_NAV_FIRST_PLAY &&
             rdvd_nav_enter_pgc(n, RDVD_NAV_FIRST_PLAY, 0, 0, 0, true);
   case RDVD_VM_SS_VMGM_MENU:
      return rdvd_nav_enter_menu(n, RDVD_NAV_VMGM, 0, e->menu, 0);
   case RDVD_VM_SS_VTS_MENU:
      if (e->kind == RDVD_VM_JUMP_SS)
      {
         unsigned target_set = e->title_set ? e->title_set : set;
         if (!target_set)
            target_set = n->loaded_vts;
         if (domain == RDVD_NAV_VTS_MENU && set != target_set)
            return false;
         set = target_set;
         if (e->title)
         {
            if (!rdvd_nav_global_title(n, set, e->title, &global))
               return false;
            n->view.location.title = global;
            n->view.location.local_title = e->title;
            n->vm.sprm[4] = (uint16_t)global;
            n->vm.sprm[5] = (uint16_t)e->title;
         }
      }
      return rdvd_nav_enter_menu(n, RDVD_NAV_VTS_MENU, set, e->menu, 0);
   case RDVD_VM_SS_VMGM_PGC:
      return rdvd_nav_enter_menu(n, RDVD_NAV_VMGM, 0, 0, e->target);
   }
   return false;
}
static void rdvd_nav_still(rdvd_nav_session_t *n, unsigned seconds,
                           enum rdvd_nav_phase phase, uint64_t now)
{
   uint64_t duration = (uint64_t)seconds * 90000;
   n->phase = phase;
   n->force_discontinuity = true;
   n->deadline = seconds == 255 || now > (uint64_t)-1 - duration
                     ? (uint64_t)-1
                     : now + duration;
}
static bool rdvd_nav_advance_cell(rdvd_nav_session_t *n, uint64_t now)
{
   unsigned cell = n->view.location.cell;
   unsigned last_program_cell = 0, first;
   if (!rdvd_nav_cell_block(&n->view.pgc, cell, &first, &cell))
      return false;
   if (n->mode_remaining)
   {
      if (!rdvd_pgc_program_cells(&n->view.pgc, n->view.location.program,
                                  &first, &last_program_cell))
         return false;
      if (cell >= last_program_cell)
      {
         if (--n->mode_remaining)
         {
            n->force_discontinuity = true;
            return rdvd_nav_program_route(n, rdvd_nav_mode_program(n));
         }
         cell = n->view.pgc.cells;
      }
   }
   if (cell < n->view.pgc.cells)
      return rdvd_nav_set_cell(n, cell + 1);
   n->pc = 0;
   if (n->view.pgc.data[163])
      rdvd_nav_still(n, n->view.pgc.data[163], RDVD_NAV_PGC_STILL, now);
   else
      n->phase = RDVD_NAV_POST;
   return true;
}

rdvd_nav_session_t *rdvd_nav_new(rdvd_nav_loader_t loader, void *opaque,
                                 const rdvd_nav_config_t *config)
{
   rdvd_nav_session_t *n;
   if (!loader)
      return NULL;
   n = (rdvd_nav_session_t *)calloc(1, sizeof(*n));
   if (!n)
      return NULL;
   n->loader = loader;
   n->opaque = opaque;
   if (config)
      n->config = *config;
   else
   {
      n->config.menu_language = 0x656e;
      n->config.audio_language = n->config.subpicture_language = 0xffff;
      n->config.parental_level = 15;
      n->config.region_mask = 0xff;
      n->config.audio_capabilities = 0x4080;
   }
   n->phase = RDVD_NAV_STOPPED;
   return n;
}
void rdvd_nav_free(rdvd_nav_session_t *n)
{
   free(n);
}
bool rdvd_nav_start(rdvd_nav_session_t *n, uint64_t now)
{
   rdvd_ifo_t vmg;
   (void)now;
   if (!n || !n->loader(n->opaque, 0, &vmg) ||
       !rdvd_ifo_read(vmg.data, vmg.size, &n->vmg) ||
       n->vmg.kind != RDVD_IFO_VMG)
      return false;
   rdvd_vm_init(&n->vm, n->config.random_seed);
   n->vm.sprm[0] = (uint16_t)n->config.menu_language;
   n->vm.sprm[12] = (uint16_t)n->config.parental_country;
   n->vm.sprm[13] = (uint16_t)n->config.parental_level;
   n->vm.sprm[14] = (uint16_t)n->config.video_mode;
   n->vm.sprm[15] = (uint16_t)n->config.audio_capabilities;
   n->vm.sprm[16] = (uint16_t)n->config.audio_language;
   n->vm.sprm[18] = (uint16_t)n->config.subpicture_language;
   n->vm.sprm[20] = (uint16_t)n->config.region_mask;
   n->resume_valid = n->yielded = n->route_pending = false;
   n->audio_explicit = false;
   n->have_route = false;
   n->force_discontinuity = true;
   n->loaded_vts = 0;
   memset(&n->vts, 0, sizeof(n->vts));
   n->started = true;
   memset(&n->view, 0, sizeof(n->view));
   if (n->vmg.first_play)
   {
      if (rdvd_nav_enter_pgc(n, RDVD_NAV_FIRST_PLAY, 0, 0, 0, true))
         return true;
   }
   else if (rdvd_nav_enter_menu(n, RDVD_NAV_VMGM, 0, RDVD_MENU_TITLE, 0) ||
            rdvd_nav_enter_title(n, 1, 1, true))
      return true;
   n->phase = RDVD_NAV_FAILED;
   return false;
}

enum rdvd_nav_action_kind rdvd_nav_service(rdvd_nav_session_t *n, uint64_t now,
                                           rdvd_nav_action_t *action)
{
   unsigned budget = 128;
   enum rdvd_nav_action_kind result = RDVD_NAV_WAIT;
   if (!action)
      return RDVD_NAV_ERROR;
   memset(action, 0, sizeof(*action));
   if (!n || !n->started)
      return action->kind = RDVD_NAV_ERROR;
   if (n->yielded && n->yielded_at == now)
      goto done;
   n->yielded = false;
   while (budget--)
   {
      rdvd_vm_effect_t effect;
      enum rdvd_vm_result status;
      enum rdvd_pgc_command_kind kind;
      const uint8_t *commands;
      const uint8_t *executed = NULL;
      unsigned count;
      uint16_t timer;
      if (n->phase == RDVD_NAV_FAILED || n->phase == RDVD_NAV_STOPPED)
      {
         result = n->phase == RDVD_NAV_FAILED ? RDVD_NAV_ERROR : RDVD_NAV_STOP;
         break;
      }
      if (n->vm.sprm[9] && n->vm.sprm[10] &&
          rdvd_vm_register(&n->vm, 0x89, now, &timer) && !timer)
      {
         unsigned target = n->vm.sprm[10];
         n->vm.sprm[9] = 0;
         if (!rdvd_nav_enter_pgc(n, n->view.location.domain,
                                 n->view.location.title_set, target, 0, true))
            goto error;
         continue;
      }
      if (n->phase == RDVD_NAV_CELL_STILL || n->phase == RDVD_NAV_PGC_STILL)
      {
         if (n->deadline == (uint64_t)-1 || now < n->deadline)
         {
            result = RDVD_NAV_STILL;
            break;
         }
         n->phase = n->phase == RDVD_NAV_CELL_STILL ? RDVD_NAV_CELL_COMMAND
                                                    : RDVD_NAV_POST;
         n->pc = 0;
      }
      if (n->phase == RDVD_NAV_CELL)
      {
         if (n->route_pending)
         {
            n->route_pending = false;
            result = RDVD_NAV_ROUTE;
         }
         break;
      }
      kind = n->phase == RDVD_NAV_PRE    ? RDVD_PGC_PRE
             : n->phase == RDVD_NAV_POST ? RDVD_PGC_POST
                                         : RDVD_PGC_CELL;
      count = n->view.pgc.command_counts[kind];
      if (kind == RDVD_PGC_CELL)
      {
         rdvd_cell_t cell;
         if (!rdvd_pgc_cell_read(&n->view.pgc, n->view.location.cell, &cell))
            goto error;
         if (cell.command_number && !n->pc)
         {
            if (!rdvd_pgc_command_read(&n->view.pgc, kind,
                                       cell.command_number - 1, &commands))
               goto error;
            status = rdvd_vm_run(&n->vm, commands, 1, &n->pc, 1, now, &effect);
            executed = commands;
         }
         else
            status = RDVD_VM_END;
      }
      else if (n->pc < count)
      {
         if (!rdvd_pgc_command_read(&n->view.pgc, kind, 0, &commands))
            goto error;
         executed = commands + n->pc * 8;
         status = rdvd_vm_run(&n->vm, commands, count, &n->pc, 1, now, &effect);
      }
      else
         status = RDVD_VM_END;
      if (status == RDVD_VM_INVALID)
         goto error;
      if (executed && (effect.changed & RDVD_VM_CHANGED_STREAMS)
            && (executed[0] >> 5) == 2 && (executed[0] & 15) == 1
            && (executed[3] & 128))
         n->audio_explicit = true;
      if (status == RDVD_VM_TRANSFER)
      {
         if (!rdvd_nav_session_transfer(n, &effect))
            goto error;
         continue;
      }
      if (!rdvd_nav_refresh(n, false))
         goto error;
      if (status == RDVD_VM_YIELD)
         continue;
      n->pc = 0;
      if (n->phase == RDVD_NAV_PRE)
      {
         if (n->view.pgc.cells)
         {
            if (!rdvd_nav_set_cell(n, n->view.location.cell))
               goto error;
         }
         else
            n->phase = RDVD_NAV_POST;
      }
      else if (n->phase == RDVD_NAV_CELL_COMMAND)
      {
         if (!rdvd_nav_advance_cell(n, now))
            goto error;
      }
      else
      {
         unsigned target = rdvd_nav_u16(n->view.pgc.data + 156);
         if (!target)
            n->phase = RDVD_NAV_STOPPED;
         else if (!rdvd_nav_enter_pgc(n, n->view.location.domain,
                                      n->view.location.title_set, target, 0,
                                      true))
            goto error;
      }
   }
   if (budget == (unsigned)-1)
   {
      n->yielded = true;
      n->yielded_at = now;
   }
done:
   action->location = n->view.location;
   action->deadline = result == RDVD_NAV_STILL ? n->deadline : 0;
   action->kind = result;
   return result;
error:
   n->phase = RDVD_NAV_FAILED;
   result = RDVD_NAV_ERROR;
   goto done;
}

bool rdvd_nav_cell_end(rdvd_nav_session_t *n, uint64_t now)
{
   rdvd_cell_t cell;
   if (!n || n->phase != RDVD_NAV_CELL || n->route_pending ||
       !rdvd_pgc_cell_read(&n->view.pgc, n->view.location.cell, &cell))
      return false;
   n->pc = 0;
   n->yielded = false;
   if (cell.still_time)
      rdvd_nav_still(n, cell.still_time, RDVD_NAV_CELL_STILL, now);
   else
      n->phase = RDVD_NAV_CELL_COMMAND;
   return true;
}
bool rdvd_nav_continue(rdvd_nav_session_t *n, rdvd_nav_action_t *action)
{
   rdvd_cell_t cell;
   unsigned first, last, target;
   if (!action)
      return false;
   memset(action, 0, sizeof(*action));
   if (!n || n->phase != RDVD_NAV_CELL || n->route_pending
         || n->force_discontinuity || n->mode_remaining
         || !rdvd_pgc_cell_read(&n->view.pgc, n->view.location.cell, &cell)
         || cell.still_time || cell.command_number
         || !rdvd_nav_cell_block(&n->view.pgc, n->view.location.cell,
            &first, &last) || last == n->view.pgc.cells)
      return false;
   target = last + 1;
   if (!rdvd_nav_cell_block(&n->view.pgc, target, &first, &last))
      return false;
   if (first != last)
   {
      unsigned angle = n->vm.sprm[3] ? n->vm.sprm[3] : 1;
      if (angle > last - first + 1)
         return false;
      target = first + angle - 1;
   }
   if (!rdvd_pgc_cell_read(&n->view.pgc, target, &cell)
         || cell.stc_discontinuity || (!cell.seamless
            && (n->view.location.last_sector == (uint32_t)-1
               || n->view.location.last_sector + 1 != cell.first_sector)))
      return false;
   if (!rdvd_nav_set_cell(n, target))
      return false;
   n->route_pending = false;
   action->location = n->view.location;
   action->kind = RDVD_NAV_ROUTE;
   return true;
}
bool rdvd_nav_seek(rdvd_nav_session_t *n, unsigned number, uint32_t sector)
{
   rdvd_cell_t cell;
   uint64_t start, total;
   if (!n || !n->started || n->view.location.domain != RDVD_NAV_TITLE ||
       n->phase == RDVD_NAV_FAILED || n->phase == RDVD_NAV_STOPPED ||
       n->mode_remaining || (n->view.prohibited & (1u << 5)) ||
       !rdvd_pgc_timing(&n->view.pgc, number, &start, &total) ||
       !rdvd_pgc_cell_read(&n->view.pgc, number, &cell) || cell.interleaved ||
       sector < cell.first_sector || sector > cell.last_vobu_start)
      return false;
   n->force_discontinuity = true;
   if (!rdvd_nav_set_cell(n, number)) return false;
   n->view.location.first_sector = n->position = sector;
   n->yielded = false;
   n->pc = 0;
   return true;
}

bool rdvd_nav_control(rdvd_nav_session_t *n, enum rdvd_nav_control command,
                      unsigned value, uint64_t now)
{
   unsigned prohibited, global, set, target;
   rdvd_title_t title;
   bool success = false;
   (void)now;
   if (!n || !n->started || n->phase == RDVD_NAV_FAILED ||
       n->phase == RDVD_NAV_STOPPED)
      return false;
   switch (command)
   {
   case RDVD_NAV_TITLE_MENU:
      prohibited = 10;
      break;
   case RDVD_NAV_ROOT_MENU:
      prohibited = 11;
      break;
   case RDVD_NAV_RESUME:
      prohibited = 16;
      break;
   case RDVD_NAV_SELECT_CHAPTER:
      prohibited = 5;
      break;
   case RDVD_NAV_NEXT_CHAPTER:
      prohibited = 7;
      break;
   case RDVD_NAV_PREV_CHAPTER:
      prohibited = 6;
      break;
   case RDVD_NAV_NEXT_TITLE:
   case RDVD_NAV_PREV_TITLE:
      prohibited = 2;
      break;
   case RDVD_NAV_STILL_OFF:
      prohibited = 18;
      break;
   case RDVD_NAV_AUDIO:
      prohibited = 20;
      break;
   case RDVD_NAV_SUBPICTURE:
      prohibited = 21;
      break;
   case RDVD_NAV_ANGLE:
      prohibited = 22;
      break;
   case RDVD_NAV_SELECT_BUTTON:
   case RDVD_NAV_ACTIVATE_BUTTON:
      prohibited = 17;
      break;
   default:
      return false;
   }
   if (n->view.prohibited & (1u << prohibited))
      return false;
   switch (command)
   {
   case RDVD_NAV_TITLE_MENU:
      if (!rdvd_nav_menu_number(n, RDVD_NAV_VMGM, 0, RDVD_MENU_TITLE, &target))
         return false;
      if (n->view.location.domain == RDVD_NAV_TITLE)
         rdvd_nav_save_resume(n, 0);
      success = rdvd_nav_enter_pgc(n, RDVD_NAV_VMGM, 0, target, 0, true);
      break;
   case RDVD_NAV_ROOT_MENU:
      set = n->view.location.title_set;
      if (!set && !rdvd_ifo_title_read(
              &n->vmg, n->view.location.title ? n->view.location.title : 1,
              &title))
         return false;
      if (!set)
         set = title.title_set;
      if (!rdvd_nav_menu_number(n, RDVD_NAV_VTS_MENU, set, RDVD_MENU_ROOT, &target))
         return false;
      if (n->view.location.domain == RDVD_NAV_TITLE)
         rdvd_nav_save_resume(n, 0);
      success = rdvd_nav_enter_pgc(n, RDVD_NAV_VTS_MENU, set, target, 0, true);
      break;
   case RDVD_NAV_RESUME:
      if (!n->resume_valid)
         return false;
      success = rdvd_nav_restore_resume(n);
      break;
   case RDVD_NAV_SELECT_CHAPTER:
   case RDVD_NAV_NEXT_CHAPTER:
   case RDVD_NAV_PREV_CHAPTER:
      if (n->view.location.domain != RDVD_NAV_TITLE ||
          !rdvd_ifo_title_read(&n->vmg, n->view.location.title, &title) ||
          (n->view.prohibited & (1u << 1)))
         return false;
      global = n->view.location.chapter;
      if (command == RDVD_NAV_SELECT_CHAPTER)
      {
         if (!value || value > title.chapters)
            return false;
         global = value;
      }
      else if (command == RDVD_NAV_NEXT_CHAPTER)
      {
         if (global >= title.chapters)
            return false;
         global++;
      }
      else if (global > 1)
         global--;
      else
         return false;
      success = rdvd_nav_enter_title(n, n->view.location.title, global, true);
      break;
   case RDVD_NAV_NEXT_TITLE:
   case RDVD_NAV_PREV_TITLE:
      global = n->view.location.title;
      if (command == RDVD_NAV_NEXT_TITLE)
         global++;
      else if (global > 1)
         global--;
      else
         return false;
      if (!rdvd_ifo_title_read(&n->vmg, global, &title))
         return false;
      memset(n->vm.gprm, 0, sizeof(n->vm.gprm));
      memset(n->vm.counter_ticks, 0, sizeof(n->vm.counter_ticks));
      n->vm.counter_mask = 0;
      success = rdvd_nav_enter_title(n, global, 1, true);
      break;
   case RDVD_NAV_STILL_OFF:
      if (n->phase != RDVD_NAV_CELL_STILL && n->phase != RDVD_NAV_PGC_STILL)
         return false;
      n->phase = n->phase == RDVD_NAV_CELL_STILL ? RDVD_NAV_CELL_COMMAND
                                                 : RDVD_NAV_POST;
      n->pc = 0;
      success = true;
      break;
   case RDVD_NAV_AUDIO:
      if (value > 7 && value != 15)
         return false;
      target = n->view.location.domain == RDVD_NAV_TITLE ? 0x200 : 0x100;
      if (value != 15 && (value >= rdvd_nav_u16(n->view.ifo.data + target + 2)
               || !(n->view.pgc.data[12 + 2 * value] & 128)))
         return false;
      n->vm.sprm[1] = (uint16_t)value;
      n->audio_explicit = true;
      success = rdvd_nav_refresh(n, false);
      break;
   case RDVD_NAV_SUBPICTURE:
      if (value > 127 || ((value & 63) > 31 && (value & 63) < 62))
         return false;
      n->vm.sprm[2] = (uint16_t)value;
      success = rdvd_nav_refresh(n, false);
      break;
   case RDVD_NAV_ANGLE:
      if (!value || value > 9)
         return false;
      if (rdvd_ifo_title_read(&n->vmg, n->view.location.title, &title) &&
          value > title.angles)
         return false;
      n->vm.sprm[3] = (uint16_t)value;
      if (n->view.location.domain == RDVD_NAV_TITLE)
      {
         n->force_discontinuity = true;
         success = rdvd_nav_set_cell(n, n->view.location.cell);
      }
      else
         success = rdvd_nav_refresh(n, false);
      break;
   case RDVD_NAV_SELECT_BUTTON:
      if (value > 36)
         return false;
      n->vm.sprm[8] = (uint16_t)(value << 10);
      success = rdvd_nav_refresh(n, false);
      break;
   case RDVD_NAV_ACTIVATE_BUTTON:
      return value > 0 && value <= 36;
   }
   if (!success)
      n->phase = RDVD_NAV_FAILED;
   else
      n->yielded = false;
   return success;
}
bool rdvd_nav_button_command(rdvd_nav_session_t *n, const uint8_t command[8],
                             uint64_t now)
{
   rdvd_vm_effect_t effect;
   enum rdvd_vm_result result;
   if (!n || !command || !n->started || n->phase == RDVD_NAV_FAILED ||
       n->phase == RDVD_NAV_STOPPED || (n->view.prohibited & (1u << 17)))
      return false;
   if ((command[0] >> 5) == 0 &&
       ((command[1] & 15) == 1 || (command[1] & 15) == 3))
      return false;
   result = rdvd_vm_execute(&n->vm, command, now, &effect);
   if (result == RDVD_VM_INVALID || result == RDVD_VM_GOTO)
      return false;
   n->yielded = false;
   if ((effect.changed & RDVD_VM_CHANGED_STREAMS) && (command[0] >> 5) == 2
         && (command[0] & 15) == 1 && (command[3] & 128))
      n->audio_explicit = true;
   if (result == RDVD_VM_TRANSFER && !rdvd_nav_session_transfer(n, &effect))
   {
      n->phase = RDVD_NAV_FAILED;
      return false;
   }
   return rdvd_nav_refresh(n, false);
}
void rdvd_nav_vobu_uops(rdvd_nav_session_t *n, uint32_t mask)
{
   if (!n)
      return;
   n->vobu_uops = mask;
   if (n->view.pgc.data)
      rdvd_nav_refresh(n, false);
}
bool rdvd_nav_position(rdvd_nav_session_t *n, uint32_t sector)
{
   if (!n || sector < n->view.location.first_sector ||
       sector > n->view.location.last_sector)
      return false;
   n->position = sector;
   return true;
}
const rdvd_nav_view_t *rdvd_nav_view(const rdvd_nav_session_t *n)
{
   return n && n->started && n->phase != RDVD_NAV_FAILED ? &n->view : NULL;
}
const rdvd_vm_t *rdvd_nav_registers(const rdvd_nav_session_t *n)
{
   return n ? &n->vm : NULL;
}
