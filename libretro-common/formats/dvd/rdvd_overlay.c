/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/*
 * What it implements: timed DVD subpicture composition and menu-button
 * highlights, selection and command extraction.
 *
 * What it does not implement: DVD VM command execution, CSS decryption or text
 * subtitle layout.
 */
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_overlay.h>
#include "rdvd_spu_internal.h"

#define DVD_WIDTH 720
#define DVD_HEIGHT 576
#define DVD_INDEX_STRIDE ((DVD_WIDTH + 3) / 4)

typedef struct rdvd_overlay_display
{
   unsigned color[4], alpha[4], rect[4], field[2];
   const uint8_t *region_base;
   unsigned region, region_bytes;
   bool shown, forced, area, offsets;
} rdvd_overlay_display_t;

struct rdvd_overlay
{
   rdvd_spu_stream_t stream;
   uint8_t *current;
   rdvd_spu_packet_t unit;
   rdvd_overlay_display_t display;
   uint64_t epoch, now, pending_pts, hli_start, hli_end, select_end;
   size_t pending_bytes;
   unsigned next_control, selected, group, pending_delay, revision;
   uint32_t palette[16];
   rdvd_highlight_t hli;
   uint8_t pci[RDVD_PCI_BYTES - 1], command[8];
   uint8_t regions[RDVD_SPU_MAX_BYTES];
   uint8_t indices[DVD_HEIGHT][DVD_INDEX_STRIDE];
   bool enabled, have_unit, controls_done, have_hli, hli_live;
   bool activated, have_command, forced_done, failed, bitmap_valid;
};

static unsigned overlay_u16(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}

static uint64_t overlay_time(uint32_t pts, uint64_t now)
{
   uint32_t delta = pts - (uint32_t)now;
   if (delta <= 0x7fffffffu)
      return now + delta;
   delta = (uint32_t)(0u - delta);
   return now < delta ? 0 : now - delta;
}

static bool overlay_regions(const uint8_t *p, unsigned bytes)
{
   unsigned at = 0, previous_y = 0;
   bool first = true;
   while (at < bytes)
   {
      unsigned y0, y1, count, i, previous_x = 0;
      if (bytes - at < 4)
         return false;
      if (p[at] == 15 && p[at + 1] == 255 && p[at + 2] == 255 &&
          p[at + 3] == 255)
         return at + 4 == bytes;
      if (p[at] & 0xf0)
         return false;
      y0 = ((unsigned)p[at] << 8) | p[at + 1];
      y1 = ((unsigned)(p[at + 2] & 15) << 8) | p[at + 3];
      count = p[at + 2] >> 4;
      at += 4;
      if (!count || y0 > y1 || y1 >= DVD_HEIGHT ||
          (!first && y0 <= previous_y) || count > (bytes - at) / 6)
         return false;
      first = false;
      previous_y = y1;
      for (i = 0; i < count; i++, at += 6)
      {
         unsigned x = overlay_u16(p + at);
         if (x >= DVD_WIDTH || (i && x <= previous_x))
            return false;
         previous_x = x;
      }
   }
   return false;
}

/* Command 7 remains in retained unit storage. The existing scalar reader
 * handles all other commands, including their framing and value checks. */
static enum rdvd_spu_result overlay_event(rdvd_spu_control_t *control,
                                          rdvd_spu_event_t *event)
{
   unsigned count, at = control->cursor;
   const uint8_t *p = control->packet.data;
   if (control->stopped || at >= control->end || p[at] != 7)
      return rdvd_spu_control_next(control, event);
   if (control->end - at < 3)
      return RDVD_SPU_ERROR;
   count = overlay_u16(p + at + 1);
   if (count < 6 || count > control->end - at - 1 ||
       !overlay_regions(p + at + 3, count - 2))
      return RDVD_SPU_ERROR;
   memset(event, 0, sizeof(*event));
   event->command = 7;
   event->values[0] = at + 3;
   event->values[1] = count - 2;
   control->cursor = at + 1 + count;
   return RDVD_SPU_READY;
}

static bool overlay_validate(const rdvd_spu_packet_t *unit)
{
   unsigned offset = unit->control_offset, previous_delay = 0;
   for (;;)
   {
      rdvd_spu_control_t control;
      rdvd_spu_event_t event;
      enum rdvd_spu_result status;
      if (!rdvd_spu_control_begin(unit, offset, &control) ||
          control.delay < previous_delay)
         return false;
      previous_delay = control.delay;
      while ((status = overlay_event(&control, &event)) == RDVD_SPU_READY)
      {
         if (event.command == 5 &&
             (event.values[1] >= DVD_WIDTH || event.values[3] >= DVD_HEIGHT))
            return false;
      }
      if (status != RDVD_SPU_MORE)
         return false;
      if (control.next_offset == offset)
         return true;
      offset = control.next_offset;
   }
}

rdvd_overlay_t *rdvd_overlay_new(void)
{
   rdvd_overlay_t *o = (rdvd_overlay_t *)calloc(1, sizeof(*o));
   if (!o)
      return NULL;
   o->current = (uint8_t *)malloc(RDVD_SPU_MAX_BYTES);
   o->stream.buffer = (uint8_t *)malloc(RDVD_SPU_MAX_BYTES);
   if (!o->current || !o->stream.buffer)
   {
      rdvd_overlay_free(o);
      return NULL;
   }
   rdvd_overlay_reset(o, 0);
   return o;
}

void rdvd_overlay_free(rdvd_overlay_t *o)
{
   if (!o)
      return;
   free(o->current);
   free(o->stream.buffer);
   free(o);
}

void rdvd_overlay_reset(rdvd_overlay_t *o, uint64_t epoch)
{
   if (!o)
      return;
   rdvd_spu_stream_reset(&o->stream);
   memset(&o->unit, 0, sizeof(o->unit));
   memset(&o->display, 0, sizeof(o->display));
   memset(&o->hli, 0, sizeof(o->hli));
   memset(o->palette, 0, sizeof(o->palette));
   o->epoch = epoch;
   o->now = o->pending_pts = 0;
   o->pending_bytes = 0;
   o->next_control = o->selected = o->group = 0;
   o->have_unit = o->controls_done = o->have_hli = o->hli_live = false;
   o->activated = o->have_command = o->forced_done = o->failed = false;
   o->bitmap_valid = false;
   o->enabled = true;
   o->revision++;
}

void rdvd_overlay_stream_reset(rdvd_overlay_t *o)
{
   if (!o)
      return;
   rdvd_spu_stream_reset(&o->stream);
   memset(&o->unit, 0, sizeof(o->unit));
   memset(&o->display, 0, sizeof(o->display));
   o->pending_bytes = 0;
   o->next_control = 0;
   o->have_unit = o->controls_done = o->bitmap_valid = false;
   o->revision++;
}

void rdvd_overlay_palette(rdvd_overlay_t *o, const uint32_t palette[16])
{
   if (o && palette && memcmp(o->palette, palette, sizeof(o->palette)))
   {
      memcpy(o->palette, palette, sizeof(o->palette));
      o->revision++;
   }
}

void rdvd_overlay_subtitles(rdvd_overlay_t *o, bool enabled)
{
   if (o && o->enabled != enabled)
   {
      o->enabled = enabled;
      o->revision++;
   }
}

enum rdvd_overlay_result rdvd_overlay_feed(rdvd_overlay_t *o,
                                           const uint8_t *data, size_t size,
                                           uint64_t pts, uint64_t epoch,
                                           size_t *consumed)
{
   rdvd_spu_packet_t unit;
   enum rdvd_spu_result status;
   if (consumed)
      *consumed = 0;
   if (!o || !consumed || o->failed || epoch != o->epoch || (!data && size))
      return RDVD_OVERLAY_ERROR;
   if (o->pending_bytes)
      return RDVD_OVERLAY_BUSY;
   /* Region settings can survive a program change. Preserve them only
    * when their old slot is about to accept another packet. */
   if (size && o->display.region_base == o->stream.buffer)
   {
      memcpy(o->regions, o->stream.buffer + o->display.region,
             o->display.region_bytes);
      o->display.region_base = o->regions;
      o->display.region = 0;
   }
   status = rdvd_spu_stream_feed(&o->stream, data, size, pts, consumed, &unit);
   if (status == RDVD_SPU_MORE)
      return RDVD_OVERLAY_MORE;
   if (status != RDVD_SPU_READY || unit.pts == RDVD_SPU_NO_PTS ||
       (o->have_unit && unit.pts < o->unit.pts) || !overlay_validate(&unit))
      return RDVD_OVERLAY_ERROR;
   o->pending_delay = overlay_u16(unit.data + unit.control_offset);
   if (unit.pts > (uint64_t)-1 - (uint64_t)o->pending_delay * 1024)
      return RDVD_OVERLAY_ERROR;
   /* Fragments already occupy the pending slot. Only whole packets
    * borrow PES bytes. The busy check protects this slot until tick. */
   if (unit.data != o->stream.buffer)
      memcpy(o->stream.buffer, unit.data, unit.size);
   o->pending_bytes = unit.size;
   o->pending_pts = unit.pts;
   return RDVD_OVERLAY_READY;
}

static rdvd_packet_t overlay_packet(rdvd_overlay_t *o)
{
   rdvd_packet_t packet;
   memset(&packet, 0, sizeof(packet));
   packet.data = o->pci;
   packet.size = sizeof(o->pci);
   packet.kind = RDVD_PACKET_PCI;
   return packet;
}

bool rdvd_overlay_pci(rdvd_overlay_t *o, const rdvd_packet_t *packet,
                      uint64_t now, uint64_t epoch)
{
   rdvd_highlight_t h;
   uint64_t start, end, selection_end;
   unsigned group, button;
   if (!o || o->failed || epoch != o->epoch || now < o->now ||
       !rdvd_highlight_read(packet, &h))
      return false;
   if (!h.status)
   {
      if (o->have_hli || o->hli_live)
         o->revision++;
      o->have_hli = o->hli_live = o->have_command = false;
      o->selected = 0;
      return rdvd_overlay_tick(o, now, epoch);
   }
   if (h.status == 2)
      return o->have_hli && rdvd_overlay_tick(o, now, epoch);
   if (h.status == 3)
   {
      if (!o->have_hli)
         return false;
      for (button = 0; button < 36; button++)
         memcpy(o->pci + 142 + button * 18 + 10,
                packet->data + 142 + button * 18 + 10, 8);
      o->revision++;
      return rdvd_overlay_tick(o, now, epoch);
   }
   for (group = 0; group < h.groups; group++)
      for (button = 1; button <= h.buttons; button++)
      {
         rdvd_button_t b;
         if (!rdvd_button_read(packet, group, button, &b))
            return false;
      }
   start = overlay_time(h.start_pts, now);
   end = h.end_pts == 0xffffffffu ? (uint64_t)-1 : overlay_time(h.end_pts, now);
   selection_end = h.selection_end_pts == 0xffffffffu
                       ? (uint64_t)-1
                       : overlay_time(h.selection_end_pts, now);
   if (end < start || selection_end < start)
      return false;
   memcpy(o->pci, packet->data, sizeof(o->pci));
   o->hli = h;
   if (o->group >= h.groups)
      o->group = 0;
   o->hli_start = start;
   o->hli_end = end;
   o->select_end = selection_end;
   o->selected = h.forced_select                           ? h.forced_select
                 : o->selected && o->selected <= h.buttons ? o->selected
                 : h.buttons                               ? 1
                                                           : 0;
   o->have_hli = true;
   o->forced_done = o->activated = o->have_command = false;
   o->revision++;
   return rdvd_overlay_tick(o, now, epoch);
}

static bool overlay_bitmap(rdvd_overlay_t *o)
{
   rdvd_overlay_display_t *d = &o->display;
   unsigned field[2], width, y;
   if (!d->area || !d->offsets)
      return true;
   width = d->rect[1] - d->rect[0] + 1;
   field[0] = d->field[0];
   field[1] = d->field[1];
   for (y = d->rect[2]; y <= d->rect[3]; y++)
   {
      unsigned row = y - d->rect[2], parity = row & 1;
      if (!rdvd_spu_decode_packed_row(&o->unit, field[parity], width,
                                      o->indices[row], DVD_INDEX_STRIDE,
                                      &field[parity]))
         return false;
   }
   o->bitmap_valid = true;
   return true;
}

static bool overlay_controls(rdvd_overlay_t *o, uint64_t now)
{
   while (o->have_unit && !o->controls_done)
   {
      rdvd_spu_control_t control;
      rdvd_spu_event_t event;
      enum rdvd_spu_result status;
      unsigned offset = o->next_control;
      bool picture_changed = false;
      if (!rdvd_spu_control_begin(&o->unit, offset, &control))
         goto error;
      if (now - o->unit.pts < (uint64_t)control.delay * 1024)
         break;
      while ((status = overlay_event(&control, &event)) == RDVD_SPU_READY)
      {
         switch (event.command)
         {
         case 0:
            o->display.forced = o->display.shown = true;
            picture_changed = true;
            break;
         case 1:
            o->display.forced = false;
            o->display.shown = true;
            picture_changed = true;
            break;
         case 2:
            o->display.shown = false;
            break;
         case 3:
            memcpy(o->display.color, event.values, sizeof(event.values));
            break;
         case 4:
            memcpy(o->display.alpha, event.values, sizeof(event.values));
            break;
         case 5:
            memcpy(o->display.rect, event.values, sizeof(event.values));
            o->display.area = true;
            picture_changed = true;
            break;
         case 6:
            memcpy(o->display.field, event.values, 2 * sizeof(unsigned));
            o->display.offsets = true;
            picture_changed = true;
            break;
         case 7:
            o->display.region_base = o->unit.data;
            o->display.region = event.values[0];
            o->display.region_bytes = event.values[1];
            break;
         }
      }
      if (status != RDVD_SPU_MORE)
         goto error;
      if (picture_changed && !overlay_bitmap(o))
         goto error;
      o->revision++;
      o->controls_done = control.next_offset == offset;
      o->next_control = control.next_offset;
   }
   return true;
error:
   o->failed = true;
   return false;
}

bool rdvd_overlay_tick(rdvd_overlay_t *o, uint64_t now, uint64_t epoch)
{
   if (!o || o->failed || epoch != o->epoch || now < o->now)
      return false;
   o->now = now;
   if (o->pending_bytes && now >= o->pending_pts &&
       now - o->pending_pts >= (uint64_t)o->pending_delay * 1024)
   {
      uint8_t *old = o->current;
      if (!overlay_controls(o,
                            o->pending_pts + (uint64_t)o->pending_delay * 1024))
         return false;
      o->current = o->stream.buffer;
      o->stream.buffer = old;
      rdvd_spu_packet_read(o->current, o->pending_bytes, &o->unit);
      o->unit.pts = o->pending_pts;
      o->pending_bytes = 0;
      o->have_unit = true;
      o->controls_done = false;
      o->next_control = o->unit.control_offset;
      /* Retained bitmap/settings remain visible until a due command
       * replaces them; swapping input storage is not a display event. */
   }
   if (!overlay_controls(o, now))
      return false;
   {
      bool live = o->have_hli && now >= o->hli_start && now < o->hli_end;
      if (live != o->hli_live)
         o->revision++;
      o->hli_live = live;
   }
   if (o->hli_live && !o->forced_done)
   {
      o->forced_done = true;
      if (o->hli.forced_activate)
      {
         o->selected = o->hli.forced_activate;
         rdvd_overlay_activate(o);
      }
      else
      {
         rdvd_packet_t packet = overlay_packet(o);
         rdvd_button_t button;
         if (rdvd_button_read(&packet, o->group, o->selected, &button) &&
             button.auto_action)
            rdvd_overlay_activate(o);
      }
   }
   return true;
}

unsigned rdvd_overlay_selected(const rdvd_overlay_t *o)
{
   return o && o->hli_live ? o->selected : 0;
}

unsigned rdvd_overlay_revision(const rdvd_overlay_t *o)
{
   return o ? o->revision : 0;
}

bool rdvd_overlay_group(rdvd_overlay_t *o, unsigned group)
{
   if (!o || !o->have_hli || group >= o->hli.groups)
      return false;
   if (o->group != group || o->activated)
      o->revision++;
   o->group = group;
   o->activated = false;
   return true;
}

bool rdvd_overlay_activate(rdvd_overlay_t *o)
{
   rdvd_packet_t packet;
   rdvd_button_t button;
   if (!o || !o->hli_live || o->now >= o->select_end)
      return false;
   packet = overlay_packet(o);
   if (!rdvd_button_read(&packet, o->group, o->selected, &button))
      return false;
   memcpy(o->command, button.command, sizeof(o->command));
   if (!o->activated)
      o->revision++;
   o->have_command = o->activated = true;
   return true;
}

bool rdvd_overlay_select(rdvd_overlay_t *o, unsigned button)
{
   rdvd_packet_t packet;
   rdvd_button_t b;
   bool changed;
   if (!o || !o->hli_live || o->now >= o->select_end)
      return false;
   packet = overlay_packet(o);
   if (!rdvd_button_read(&packet, o->group, button, &b))
      return false;
   changed = o->selected != button;
   if (changed || o->activated)
      o->revision++;
   o->selected = button;
   o->activated = false;
   if (changed && b.auto_action)
      return rdvd_overlay_activate(o);
   return true;
}

bool rdvd_overlay_move(rdvd_overlay_t *o, enum rdvd_button_direction direction)
{
   rdvd_packet_t packet;
   unsigned button;
   if (!o)
      return false;
   packet = overlay_packet(o);
   return rdvd_button_neighbor(&packet, o->group, o->selected, direction,
                               &button) &&
          rdvd_overlay_select(o, button);
}

bool rdvd_overlay_point(rdvd_overlay_t *o, unsigned x, unsigned y)
{
   rdvd_packet_t packet;
   unsigned button;
   if (!o)
      return false;
   packet = overlay_packet(o);
   return rdvd_button_find(&packet, o->group, x, y, &button) &&
          rdvd_overlay_select(o, button);
}

bool rdvd_overlay_command(rdvd_overlay_t *o, uint8_t command[8])
{
   if (!o || !command || !o->have_command)
      return false;
   memcpy(command, o->command, 8);
   o->have_command = false;
   return true;
}

static unsigned overlay_clip(int value)
{
   return value < 0 ? 0 : value > 255 ? 255 : (unsigned)value;
}

static uint32_t overlay_rgb(uint32_t ycrcb)
{
   int y = (int)((ycrcb >> 16) & 255) - 16;
   int cr = (int)((ycrcb >> 8) & 255) - 128;
   int cb = (int)(ycrcb & 255) - 128;
   unsigned r = overlay_clip((298 * y + 409 * cr + 128) >> 8);
   unsigned g = overlay_clip((298 * y - 100 * cb - 208 * cr + 128) >> 8);
   unsigned b = overlay_clip((298 * y + 516 * cb + 128) >> 8);
   return (r << 16) | (g << 8) | b;
}

static uint32_t overlay_blend(uint32_t base, uint32_t color, unsigned alpha)
{
   unsigned shift;
   uint32_t result = base & 0xff000000u;
   for (shift = 0; shift < 24; shift += 8)
   {
      unsigned a = (base >> shift) & 255, b = (color >> shift) & 255;
      result |= ((a * (15 - alpha) + b * alpha + 7) / 15) << shift;
   }
   return result;
}

static const uint8_t *overlay_line(rdvd_overlay_t *o, unsigned y,
                                   unsigned *count)
{
   unsigned at = o->display.region;
   unsigned end = at + o->display.region_bytes;
   *count = 0;
   while (at < end)
   {
      const uint8_t *p = o->display.region_base + at;
      unsigned y0, y1, n;
      if (p[0] == 15 && p[1] == 255 && p[2] == 255 && p[3] == 255)
         break;
      y0 = ((unsigned)p[0] << 8) | p[1];
      y1 = ((unsigned)(p[2] & 15) << 8) | p[3];
      n = p[2] >> 4;
      if (y >= y0 && y <= y1)
      {
         *count = n;
         return p + 4;
      }
      at += 4 + 6 * n;
   }
   return NULL;
}

/* Copy only rows outside the composited area. Navigation slots
 * normally have tightly packed rows, including the no-overlay case. */
static void overlay_copy_rows(const uint32_t *base, size_t base_stride,
      uint32_t *output, size_t output_stride, unsigned width,
      unsigned first, unsigned end)
{
   unsigned y;
   if (first >= end)
      return;
   if (base_stride == width && output_stride == width)
      memcpy(output + first * output_stride, base + first * base_stride,
             (size_t)(end - first) * width * sizeof(uint32_t));
   else
      for (y = first; y < end; y++)
         memcpy(output + y * output_stride, base + y * base_stride,
                width * sizeof(uint32_t));
}

bool rdvd_overlay_render(rdvd_overlay_t *o, const uint32_t *base,
                         size_t base_stride, uint32_t *output,
                         size_t output_stride, unsigned width, unsigned height)
{
   rdvd_overlay_display_t *d;
   rdvd_button_t button;
   rdvd_button_color_t highlight;
   rdvd_packet_t packet;
   unsigned x, y, left, right, bottom;
   uint32_t rgb[16];
   uintptr_t base_address, output_address;
   size_t base_bytes, output_bytes;
   bool have_button = false;
   if (!o || o->failed || !base || !output || base == output || !width ||
       !height || width > DVD_WIDTH || height > DVD_HEIGHT ||
       base_stride < width || output_stride < width ||
       base_stride > (size_t)-1 / (sizeof(uint32_t) * height) ||
       output_stride > (size_t)-1 / (sizeof(uint32_t) * height))
      return false;
   base_bytes = ((height - 1) * base_stride + width) * sizeof(uint32_t);
   output_bytes = ((height - 1) * output_stride + width) * sizeof(uint32_t);
   base_address = (uintptr_t)base;
   output_address = (uintptr_t)output;
   if (base_address > (uintptr_t)-1 - base_bytes ||
       output_address > (uintptr_t)-1 - output_bytes ||
       (base_address < output_address + output_bytes &&
        output_address < base_address + base_bytes))
      return false;
   d = &o->display;
   if (!o->bitmap_valid || !d->shown || !d->area || !d->offsets ||
       (!o->enabled && !d->forced && !o->hli_live) ||
       d->rect[0] >= width || d->rect[2] >= height)
   {
      overlay_copy_rows(base, base_stride, output, output_stride, width, 0, height);
      return true;
   }
   /* DVD rectangles are inclusive. Clip once and write each output
    * pixel once, blending directly from the immutable base. */
   left = d->rect[0];
   right = d->rect[1] < width ? d->rect[1] + 1 : width;
   bottom = d->rect[3] < height ? d->rect[3] + 1 : height;
   overlay_copy_rows(base, base_stride, output, output_stride, width, 0, d->rect[2]);
   for (x = 0; x < 16; x++)
      rgb[x] = overlay_rgb(o->palette[x]);
   packet = overlay_packet(o);
   if (o->hli_live && rdvd_button_read(&packet, o->group, o->selected, &button))
      have_button = rdvd_button_color_read(&packet, button.color, o->activated,
                                           &highlight);
   for (y = d->rect[2]; y < bottom; y++)
   {
      unsigned count, segment = 0, color[4], alpha[4];
      const uint8_t *regions = overlay_line(o, y, &count);
      const uint8_t *indices = o->indices[y - d->rect[2]];
      const uint32_t *src = base + y * base_stride;
      uint32_t *dst = output + y * output_stride;
      if (left)
         memcpy(dst, src, left * sizeof(*dst));
      if (right < width)
         memcpy(dst + right, src + right, (width - right) * sizeof(*dst));
      memcpy(color, d->color, sizeof(color));
      memcpy(alpha, d->alpha, sizeof(alpha));
      for (x = left; x < right; x++)
      {
         unsigned index, selected_color, selected_alpha, i;
         while (segment < count && x >= overlay_u16(regions + 6 * segment))
         {
            unsigned c = overlay_u16(regions + 6 * segment + 2);
            unsigned a = overlay_u16(regions + 6 * segment + 4);
            for (i = 0; i < 4; i++)
            {
               color[i] = (c >> (4 * i)) & 15;
               alpha[i] = (a >> (4 * i)) & 15;
            }
            segment++;
         }
         index = (indices[(x - left) >> 2] >> (2 * ((x - left) & 3))) & 3;
         selected_color = color[index];
         selected_alpha = alpha[index];
         if (have_button && x >= button.x_start && x <= button.x_end &&
             y >= button.y_start && y <= button.y_end)
         {
            selected_color = highlight.indices[index];
            selected_alpha = highlight.alpha[index];
         }
         dst[x] = overlay_blend(src[x], rgb[selected_color], selected_alpha);
      }
   }
   overlay_copy_rows(base, base_stride, output, output_stride, width, bottom, height);
   return true;
}
