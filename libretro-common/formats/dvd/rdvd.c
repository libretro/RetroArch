/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/*
 * What it implements: DVD program-stream/private-packet handling,
 * LPCM/AC-3 packet assembly and optional DTS core assembly, SPU parsing,
 * IFO navigation tables and VOB source ranges.
 *
 * What it does not implement: disc authoring. VM command execution and
 * CSS decryption are separate helpers in rdvd_vm.c and rdvd_css.c.
 */

#include <stdlib.h>
#include <string.h>

#include <formats/rdvd_lpcm.h>
#include <formats/rdvd_ac3.h>
#ifdef HAVE_RDTS_DECODER
#include <formats/rdvd_dts.h>
#endif
#include <formats/rdvd_demux.h>
#include <formats/rdvd_packet.h>
#include <formats/rdvd_spu.h>
#include <formats/rdvd_ifo.h>
#include <formats/rdvd_source.h>

/* Every enabled piece builds by default. DTS requires HAVE_RDTS_DECODER.
 * A test that wants only some defines
 * RDVD_ONLY and an RDVD_WITH_<piece> per piece wanted, of LPCM, AC3,
 * DTS, DEMUX, PACKET, SPU, IFO and SOURCE. */

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_SPU)
#include "rdvd_spu_internal.h"
#endif

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_LPCM)
bool rdvd_lpcm_init(rdvd_lpcm_t *audio, unsigned index)
{
   if (!audio) return false;
   memset(audio, 0, sizeof(*audio));
   if (index > 7) return false;
   audio->index = index;
   return true;
}

void rdvd_lpcm_reset(rdvd_lpcm_t *audio)
{
   unsigned index;
   if (!audio) return;
   index = audio->index;
   memset(audio, 0, sizeof(*audio));
   audio->index = index;
}

bool rdvd_lpcm_feed(rdvd_lpcm_t *audio, const rdvd_packet_t *packet)
{
   rlpcm_format_t format;
   size_t bytes, offset = 0;
   unsigned frames;
   if (!audio || !packet || audio->borrowing || audio->index > 7
         || packet->kind != RDVD_PACKET_LPCM || packet->index != audio->index
         || (!packet->data && packet->size)
         || (packet->sample_rate != 48000 && packet->sample_rate != 96000))
      return false;
   memset(&format, 0, sizeof(format));
   format.bits = packet->sample_bits;
   format.channels = packet->channels;
   format.sample_rate = packet->sample_rate;
   format.big_endian = true;
   if (rlpcm_parse_format(RLPCM_KIND_RAW, NULL, 0, &format) != RLPCM_OK)
      return false;
   format.kind = RLPCM_KIND_DVD;
   if (!rlpcm_dvd_block_shape(&format, &bytes, &frames)) return false;
   if (audio->configured && (audio->format.bits != format.bits
         || audio->format.channels != format.channels
         || audio->format.sample_rate != format.sample_rate))
      return false;
   if (!audio->synchronized)
   {
      if (!packet->first_access_unit) return true;
      if (packet->first_access_unit < 4) return false;
      offset = packet->first_access_unit - 4;
      if (offset > packet->size) return false;
   }
   audio->format = format;
   audio->block_bytes = bytes;
   audio->block_frames = frames;
   audio->configured = audio->synchronized = true;
   audio->input = packet->data ? packet->data + offset : NULL;
   audio->remaining = packet->size - offset;
   audio->borrowing = true;
   return true;
}

enum rdvd_lpcm_result rdvd_lpcm_next(rdvd_lpcm_t *audio,
      size_t max_frames, rdvd_lpcm_block_t *out)
{
   size_t blocks, take;
   if (out) memset(out, 0, sizeof(*out));
   if (!audio || !out) return RDVD_LPCM_ERROR;
   if (!audio->borrowing) return RDVD_LPCM_MORE;
   if (max_frames < audio->block_frames) return RDVD_LPCM_ERROR;
   if (!audio->remaining)
   {
      audio->input = NULL;
      audio->borrowing = false;
      return RDVD_LPCM_MORE;
   }
   if (audio->used)
   {
      take = audio->block_bytes - audio->used;
      if (take > audio->remaining) take = audio->remaining;
      memcpy(audio->buffer + audio->used, audio->input, take);
      audio->used += take;
      audio->input += take;
      audio->remaining -= take;
      if (audio->used == audio->block_bytes)
      {
         out->data = audio->buffer;
         out->size = audio->block_bytes;
         out->frames = audio->block_frames;
         out->format = audio->format;
         audio->used = 0;
         return RDVD_LPCM_BLOCK;
      }
   }
   else if (audio->remaining >= audio->block_bytes)
   {
      blocks = audio->remaining / audio->block_bytes;
      if (blocks > max_frames / audio->block_frames)
         blocks = max_frames / audio->block_frames;
      out->data = audio->input;
      out->size = blocks * audio->block_bytes;
      out->frames = blocks * audio->block_frames;
      out->format = audio->format;
      audio->input += out->size;
      audio->remaining -= out->size;
      return RDVD_LPCM_BLOCK;
   }
   else
   {
      memcpy(audio->buffer, audio->input, audio->remaining);
      audio->used = audio->remaining;
      audio->remaining = 0;
   }
   audio->input = NULL;
   audio->borrowing = false;
   return RDVD_LPCM_MORE;
}
#endif

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_AC3)
bool rdvd_ac3_init(rdvd_ac3_t *audio, unsigned index,
      uint8_t *buffer, size_t capacity)
{
   if (!audio)
      return false;
   memset(audio, 0, sizeof(*audio));
   if (!buffer || capacity < RDVD_AC3_BUFFER_BYTES || index > 7)
      return false;
   audio->buffer = buffer;
   audio->index = index;
   return true;
}

void rdvd_ac3_reset(rdvd_ac3_t *audio)
{
   if (!audio)
      return;
   audio->input = NULL;
   audio->remaining = audio->used = 0;
   audio->synchronized = audio->borrowing = audio->failed = false;
}

bool rdvd_ac3_feed(rdvd_ac3_t *audio, const rdvd_packet_t *packet)
{
   size_t offset = 0;
   if (!audio || !audio->buffer || audio->failed || audio->borrowing
         || !packet || packet->kind != RDVD_PACKET_AC3
         || packet->index != audio->index || (!packet->data && packet->size))
      return false;
   if (!audio->synchronized)
   {
      if (!packet->frame_count)
         return true;
      if (!packet->first_access_unit)
         return false;
      offset = packet->first_access_unit - 1;
      if (offset > packet->size)
         return false;
      audio->synchronized = true;
   }
   audio->input = packet->data ? packet->data + offset : NULL;
   audio->remaining = packet->size - offset;
   audio->borrowing = true;
   return true;
}

static enum rdvd_ac3_result rdvd_ac3_fail(rdvd_ac3_t *audio)
{
   audio->failed = true;
   audio->borrowing = false;
   audio->input = NULL;
   audio->remaining = audio->used = 0;
   return RDVD_AC3_ERROR;
}

enum rdvd_ac3_result rdvd_ac3_next(rdvd_ac3_t *audio,
      rdvd_ac3_frame_t *frame)
{
   rac3_frame_info_t info;
   const uint8_t *data;
   size_t available, take;
   enum rac3_status status;
   if (frame)
      memset(frame, 0, sizeof(*frame));
   if (!audio || !audio->buffer || !frame)
      return RDVD_AC3_ERROR;
   if (audio->failed)
      return RDVD_AC3_ERROR;
   if (!audio->borrowing)
      return RDVD_AC3_MORE;
   if (!audio->remaining)
   {
      audio->borrowing = false;
      audio->input = NULL;
      return RDVD_AC3_MORE;
   }
   if (audio->used && audio->used < 8)
   {
      take = 8 - audio->used;
      if (take > audio->remaining)
         take = audio->remaining;
      memcpy(audio->buffer + audio->used, audio->input, take);
      audio->used += take;
      audio->input += take;
      audio->remaining -= take;
   }
   data = audio->used ? audio->buffer : audio->input;
   available = audio->used ? audio->used : audio->remaining;
   status = rac3_parse_frame_info(data, available, &info);
   if (status == RAC3_NEED_MORE)
   {
      if (!audio->used)
      {
         memcpy(audio->buffer, audio->input, audio->remaining);
         audio->used = audio->remaining;
         audio->remaining = 0;
      }
      audio->borrowing = false;
      audio->input = NULL;
      return RDVD_AC3_MORE;
   }
   if (status != RAC3_OK || info.kind != RAC3_KIND_AC3
         || info.frame_bytes > RDVD_AC3_BUFFER_BYTES || !info.frame_bytes)
      return rdvd_ac3_fail(audio);
   if (audio->used)
   {
      if (audio->used > info.frame_bytes)
         return rdvd_ac3_fail(audio);
      take = info.frame_bytes - audio->used;
      if (take > audio->remaining)
         take = audio->remaining;
      memcpy(audio->buffer + audio->used, audio->input, take);
      audio->used += take;
      audio->input += take;
      audio->remaining -= take;
      if (audio->used < info.frame_bytes)
      {
         audio->borrowing = false;
         audio->input = NULL;
         return RDVD_AC3_MORE;
      }
      frame->data = audio->buffer;
      audio->used = 0;
   }
   else if (audio->remaining < info.frame_bytes)
   {
      memcpy(audio->buffer, audio->input, audio->remaining);
      audio->used = audio->remaining;
      audio->remaining = 0;
      audio->input = NULL;
      audio->borrowing = false;
      return RDVD_AC3_MORE;
   }
   else
   {
      frame->data = audio->input;
      audio->input += info.frame_bytes;
      audio->remaining -= info.frame_bytes;
   }
   frame->size = info.frame_bytes;
   frame->info = info;
   return RDVD_AC3_FRAME;
}
#endif

#if defined(HAVE_RDTS_DECODER) && (!defined(RDVD_ONLY) || defined(RDVD_WITH_DTS))
bool rdvd_dts_init(rdvd_dts_t *audio, unsigned index,
      uint8_t *buffer, size_t capacity)
{
   if (!audio)
      return false;
   memset(audio, 0, sizeof(*audio));
   if (!buffer || capacity < RDVD_DTS_BUFFER_BYTES || index > 7)
      return false;
   audio->buffer = buffer;
   audio->index = index;
   return true;
}

void rdvd_dts_reset(rdvd_dts_t *audio)
{
   if (!audio)
      return;
   audio->input = NULL;
   audio->remaining = audio->used = 0;
   audio->synchronized = audio->borrowing = audio->failed = false;
}

bool rdvd_dts_feed(rdvd_dts_t *audio, const rdvd_packet_t *packet)
{
   size_t offset = 0;
   if (!audio || !audio->buffer || audio->failed || audio->borrowing
         || !packet || packet->kind != RDVD_PACKET_DTS
         || packet->index != audio->index || (!packet->data && packet->size))
      return false;
   if (!audio->synchronized)
   {
      if (!packet->frame_count)
         return true;
      if (!packet->first_access_unit)
         return false;
      offset = packet->first_access_unit - 1;
      if (offset > packet->size)
         return false;
      audio->synchronized = true;
   }
   audio->input = packet->data ? packet->data + offset : NULL;
   audio->remaining = packet->size - offset;
   audio->borrowing = true;
   return true;
}

static enum rdvd_dts_result rdvd_dts_fail(rdvd_dts_t *audio)
{
   audio->failed = true;
   audio->borrowing = false;
   audio->input = NULL;
   audio->remaining = audio->used = 0;
   return RDVD_DTS_ERROR;
}

enum rdvd_dts_result rdvd_dts_next(rdvd_dts_t *audio,
      rdvd_dts_frame_t *frame)
{
   rdts_frame_info_t info;
   const uint8_t *data;
   size_t available, take;
   enum rdts_status status;
   if (frame)
      memset(frame, 0, sizeof(*frame));
   if (!audio || !audio->buffer || !frame)
      return RDVD_DTS_ERROR;
   if (audio->failed)
      return RDVD_DTS_ERROR;
   if (!audio->borrowing)
      return RDVD_DTS_MORE;
   if (!audio->remaining)
   {
      audio->borrowing = false;
      audio->input = NULL;
      return RDVD_DTS_MORE;
   }
   if (audio->used && audio->used < 16)
   {
      take = 16 - audio->used;
      if (take > audio->remaining)
         take = audio->remaining;
      memcpy(audio->buffer + audio->used, audio->input, take);
      audio->used += take;
      audio->input += take;
      audio->remaining -= take;
   }
   data = audio->used ? audio->buffer : audio->input;
   available = audio->used ? audio->used : audio->remaining;
   status = rdts_parse_frame_info(data, available, &info);
   if (status == RDTS_NEED_MORE)
   {
      if (!audio->used)
      {
         memcpy(audio->buffer, audio->input, audio->remaining);
         audio->used = audio->remaining;
         audio->remaining = 0;
      }
      audio->borrowing = false;
      audio->input = NULL;
      return RDVD_DTS_MORE;
   }
   if (status != RDTS_OK || info.kind != RDTS_KIND_CORE
         || info.frame_bytes > RDVD_DTS_BUFFER_BYTES || !info.frame_bytes)
      return rdvd_dts_fail(audio);
   if (audio->used)
   {
      if (audio->used > info.frame_bytes)
         return rdvd_dts_fail(audio);
      take = info.frame_bytes - audio->used;
      if (take > audio->remaining)
         take = audio->remaining;
      memcpy(audio->buffer + audio->used, audio->input, take);
      audio->used += take;
      audio->input += take;
      audio->remaining -= take;
      if (audio->used < info.frame_bytes)
      {
         audio->borrowing = false;
         audio->input = NULL;
         return RDVD_DTS_MORE;
      }
      frame->data = audio->buffer;
      audio->used = 0;
   }
   else if (audio->remaining < info.frame_bytes)
   {
      memcpy(audio->buffer, audio->input, audio->remaining);
      audio->used = audio->remaining;
      audio->remaining = 0;
      audio->input = NULL;
      audio->borrowing = false;
      return RDVD_DTS_MORE;
   }
   else
   {
      frame->data = audio->input;
      audio->input += info.frame_bytes;
      audio->remaining -= info.frame_bytes;
   }
   frame->size = info.frame_bytes;
   frame->info = info;
   return RDVD_DTS_FRAME;
}
#endif

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_DEMUX)
bool rdvd_demux_init(rdvd_demux_t *demux, rmpeg1_ps_t *ps)
{
   if (!demux) return false;
   memset(demux, 0, sizeof(*demux));
   if (!ps) return false;
   demux->ps = ps;
   rmpeg1_ps_reset(ps);
   return true;
}
bool rdvd_demux_feed(rdvd_demux_t *demux, const uint8_t *data, size_t size)
{
   if (!demux || !demux->ps || demux->borrowing || !data || !size
         || rmpeg1_ps_borrow(demux->ps, data, size) != size) return false;
   demux->borrowing = true;
   return true;
}
bool rdvd_demux_next(rdvd_demux_t *demux, rdvd_demux_packet_t *out)
{
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!demux || !demux->ps) return false;
   if (!rmpeg1_ps_next(demux->ps, &out->pes))
   {
      demux->borrowing = false;
      return false;
   }
   out->dvd_valid = rdvd_packet_read(out->pes.stream_id, out->pes.data, out->pes.size, &out->dvd);
   return true;
}
void rdvd_demux_reset(rdvd_demux_t *demux)
{
   if (!demux || !demux->ps) return;
   rmpeg1_ps_reset(demux->ps);
   demux->borrowing = false;
}
#endif

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_PACKET)
bool rdvd_packet_read(uint8_t stream_id, const uint8_t *data, size_t size,
      rdvd_packet_t *out)
{
   rdvd_packet_t view;
   size_t header;
   unsigned id;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!data || !size)
      return false;
   memset(&view, 0, sizeof(view));
   id = data[0];
   if (stream_id == 0xbf)
   {
      if (id == 0 && size == RDVD_PCI_BYTES)
         view.kind = RDVD_PACKET_PCI;
      else if (id == 1 && size == RDVD_DSI_BYTES)
         view.kind = RDVD_PACKET_DSI;
      else
         return false;
      header = 1;
   }
   else if (stream_id != 0xbd)
      return false;
   else if (id >= 0x20 && id <= 0x3f)
   {
      view.kind = RDVD_PACKET_SUBPICTURE;
      view.index = id - 0x20;
      header = 1;
   }
   else if (id >= 0x80 && id <= 0x8f)
   {
      view.kind = id < 0x88 ? RDVD_PACKET_AC3 : RDVD_PACKET_DTS;
      view.index = id & 7;
      header = 4;
   }
   else if (id >= 0xa0 && id <= 0xa7)
   {
      view.kind = RDVD_PACKET_LPCM;
      view.index = id & 7;
      header = 7;
   }
   else
      return false;
   if (size < header)
      return false;
   if (view.kind == RDVD_PACKET_LPCM)
   {
      unsigned depth = data[5] >> 6;
      unsigned rate = (data[5] >> 4) & 3;
      if (depth == 3 || rate > 1)
         return false;
      view.sample_bits = 16 + 4 * depth;
      view.sample_rate = rate ? 96000 : 48000;
      view.channels = 1 + (data[5] & 7);
   }
   if (header >= 4)
   {
      view.frame_count = data[1];
      /* Retain the DVD pointer verbatim, not as a validated data offset. */
      view.first_access_unit = ((unsigned)data[2] << 8) | data[3];
   }
   view.data = data + header;
   view.size = size - header;
   *out = view;
   return true;
}

static uint32_t rdvd_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
      | ((uint32_t)p[2] << 8) | p[3];
}

bool rdvd_nav_read(const rdvd_packet_t *packet, rdvd_nav_t *out)
{
   rdvd_nav_t nav;
   const uint8_t *p;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!packet || !packet->data)
      return false;
   memset(&nav, 0, sizeof(nav));
   p = packet->data;
   if (packet->kind == RDVD_PACKET_PCI && packet->size == RDVD_PCI_BYTES - 1)
   {
      nav.sector = rdvd_u32(p);
      nav.start_pts = rdvd_u32(p + 12);
      nav.end_pts = rdvd_u32(p + 16);
   }
   else if (packet->kind == RDVD_PACKET_DSI && packet->size == RDVD_DSI_BYTES - 1)
   {
      nav.scr = rdvd_u32(p);
      nav.sector = rdvd_u32(p + 4);
      nav.end_sector_offset = rdvd_u32(p + 8);
      nav.vob_id = ((unsigned)p[24] << 8) | p[25];
      nav.cell_id = p[27];
   }
   else
      return false;
   nav.kind = packet->kind;
   *out = nav;
   return true;
}

bool rdvd_highlight_read(const rdvd_packet_t *packet, rdvd_highlight_t *out)
{
   rdvd_highlight_t h;
   const uint8_t *p;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!packet || !packet->data || packet->kind != RDVD_PACKET_PCI
         || packet->size != RDVD_PCI_BYTES - 1)
      return false;
   memset(&h, 0, sizeof(h));
   p = packet->data + 96;
   h.status = p[1] & 3;
   if (!h.status)
      return true;
   h.start_pts = rdvd_u32(p + 2);
   h.end_pts = rdvd_u32(p + 6);
   h.selection_end_pts = rdvd_u32(p + 10);
   h.groups = (p[14] >> 4) & 3;
   h.display_types[0] = p[14] & 7;
   h.display_types[1] = (p[15] >> 4) & 7;
   h.display_types[2] = p[15] & 7;
   h.button_offset = p[16];
   h.buttons = p[17] & 63;
   h.selectable_buttons = p[18] & 63;
   h.forced_select = p[20] & 63;
   h.forced_activate = p[21] & 63;
   if ((h.buttons && (!h.groups || h.buttons > 36 / h.groups))
         || h.selectable_buttons > h.buttons || h.forced_select > h.buttons
         || h.forced_activate > h.buttons)
      return false;
   *out = h;
   return true;
}

bool rdvd_button_read(const rdvd_packet_t *packet, unsigned group,
      unsigned number, rdvd_button_t *out)
{
   rdvd_highlight_t h;
   rdvd_button_t b;
   const uint8_t *p;
   uint32_t x, y;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!rdvd_highlight_read(packet, &h) || !h.status || group >= h.groups
         || !number || number > h.buttons)
      return false;
   p = packet->data + 142 + (group * (36 / h.groups) + number - 1) * 18;
   memset(&b, 0, sizeof(b));
   x = ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
   y = ((uint32_t)p[3] << 16) | ((uint32_t)p[4] << 8) | p[5];
   b.color = x >> 22;
   b.x_start = (x >> 12) & 1023;
   b.x_end = x & 1023;
   b.auto_action = y >> 22;
   b.y_start = (y >> 12) & 1023;
   b.y_end = y & 1023;
   b.up = p[6] & 63;
   b.down = p[7] & 63;
   b.left = p[8] & 63;
   b.right = p[9] & 63;
   if (b.x_start > b.x_end || b.y_start > b.y_end || b.auto_action > 1
         || b.up > h.buttons || b.down > h.buttons
         || b.left > h.buttons || b.right > h.buttons)
      return false;
   b.command = p + 10;
   *out = b;
   return true;
}

bool rdvd_button_color_read(const rdvd_packet_t *packet, unsigned color,
      bool activated, rdvd_button_color_t *out)
{
   rdvd_highlight_t h;
   uint32_t word;
   unsigned i;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!color || color > 3 || !rdvd_highlight_read(packet, &h)
         || !h.status || !h.buttons)
      return false;
   word = rdvd_u32(packet->data + 118 + (color - 1) * 8 + (activated ? 4 : 0));
   for (i = 0; i < 4; i++)
   {
      out->indices[i] = (uint8_t)((word >> (16 + 4 * i)) & 15);
      out->alpha[i] = (uint8_t)((word >> (4 * i)) & 15);
   }
   return true;
}

bool rdvd_button_neighbor(const rdvd_packet_t *packet, unsigned group,
      unsigned number, enum rdvd_button_direction direction, unsigned *out_number)
{
   rdvd_button_t b;
   unsigned target;
   if (!out_number)
      return false;
   *out_number = 0;
   if (!rdvd_button_read(packet, group, number, &b))
      return false;
   switch (direction)
   {
      case RDVD_BUTTON_UP:    target = b.up; break;
      case RDVD_BUTTON_DOWN:  target = b.down; break;
      case RDVD_BUTTON_LEFT:  target = b.left; break;
      case RDVD_BUTTON_RIGHT: target = b.right; break;
      default: return false;
   }
   if (!target)
      target = number;
   if (!rdvd_button_read(packet, group, target, &b))
      return false;
   *out_number = target;
   return true;
}

bool rdvd_button_find(const rdvd_packet_t *packet, unsigned group,
      unsigned x, unsigned y, unsigned *out_number)
{
   rdvd_highlight_t h;
   rdvd_button_t b;
   unsigned number;
   if (!out_number)
      return false;
   *out_number = 0;
   if (x > 1023 || y > 1023 || !rdvd_highlight_read(packet, &h)
         || !h.status || group >= h.groups)
      return false;
   for (number = 1; number <= h.buttons; number++)
   {
      if (!rdvd_button_read(packet, group, number, &b))
         return false;
      if (x >= b.x_start && x <= b.x_end && y >= b.y_start && y <= b.y_end)
      {
         *out_number = number;
         return true;
      }
   }
   return false;
}
#endif

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_SPU)

static unsigned rdvd_spu_u16(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}

bool rdvd_spu_packet_read(const uint8_t *data, size_t size, rdvd_spu_packet_t *out)
{
   unsigned control;
   if (!out)
      return false;
   memset(out, 0, sizeof(*out));
   if (!data || size < 9 || size > RDVD_SPU_MAX_BYTES || rdvd_spu_u16(data) != size)
      return false;
   control = rdvd_spu_u16(data + 2);
   if (control < 4 || control > size - 5)
      return false;
   out->data = data;
   out->size = size;
   out->pts = RDVD_SPU_NO_PTS;
   out->control_offset = control;
   return true;
}

rdvd_spu_stream_t *rdvd_spu_stream_new(void)
{
   return (rdvd_spu_stream_t*)calloc(1, sizeof(rdvd_spu_stream_t));
}

void rdvd_spu_stream_free(rdvd_spu_stream_t *stream)
{
   if (!stream) return;
   free(stream->buffer);
   free(stream);
}

void rdvd_spu_stream_reset(rdvd_spu_stream_t *stream)
{
   if (!stream) return;
   stream->have = stream->expected = 0;
   stream->pts = RDVD_SPU_NO_PTS;
}

enum rdvd_spu_result rdvd_spu_stream_feed(rdvd_spu_stream_t *stream,
      const uint8_t *data, size_t size, uint64_t pts, size_t *consumed,
      rdvd_spu_packet_t *out)
{
   size_t n;
   if (consumed) *consumed = 0;
   if (out) memset(out, 0, sizeof(*out));
   if (!stream || !consumed || !out || (!data && size))
   {
      rdvd_spu_stream_reset(stream);
      return RDVD_SPU_ERROR;
   }
   if (!size)
      return RDVD_SPU_MORE;
   if (!stream->have)
   {
      stream->pts = pts;
      if (size >= 2)
      {
         n = rdvd_spu_u16(data);
         if (n < 9) goto error;
         if (size >= n)
         {
            if (!rdvd_spu_packet_read(data, n, out)) goto error;
            out->pts = pts;
            *consumed = n;
            return RDVD_SPU_READY;
         }
      }
   }
   if (!stream->buffer)
   {
      stream->buffer = (uint8_t*)malloc(RDVD_SPU_MAX_BYTES);
      if (!stream->buffer) goto error;
   }
   if (stream->have < 2)
   {
      n = 2 - stream->have;
      if (n > size) n = size;
      memcpy(stream->buffer + stream->have, data, n);
      stream->have += n;
      *consumed = n;
      if (stream->have < 2) return RDVD_SPU_MORE;
      stream->expected = rdvd_spu_u16(stream->buffer);
      if (stream->expected < 9) goto error;
   }
   n = stream->expected - stream->have;
   if (n > size - *consumed) n = size - *consumed;
   memcpy(stream->buffer + stream->have, data + *consumed, n);
   stream->have += n;
   *consumed += n;
   if (stream->have != stream->expected) return RDVD_SPU_MORE;
   if (!rdvd_spu_packet_read(stream->buffer, stream->expected, out)) goto error;
   out->pts = stream->pts;
   stream->have = stream->expected = 0;
   return RDVD_SPU_READY;
error:
   rdvd_spu_stream_reset(stream);
   return RDVD_SPU_ERROR;
}

bool rdvd_spu_control_begin(const rdvd_spu_packet_t *packet, unsigned offset,
      rdvd_spu_control_t *out)
{
   rdvd_spu_packet_t canonical;
   unsigned next;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!packet || !rdvd_spu_packet_read(packet->data, packet->size, &canonical))
      return false;
   if (!offset) offset = canonical.control_offset;
   if (offset < canonical.control_offset || offset > canonical.size - 5)
      return false;
   next = rdvd_spu_u16(canonical.data + offset + 2);
   if (next < offset || next > canonical.size - 5
         || (next != offset && next < offset + 5))
      return false;
   out->packet = canonical;
   out->packet.pts = packet->pts;
   out->cursor = offset + 4;
   out->end = next == offset ? (unsigned)canonical.size : next;
   out->delay = rdvd_spu_u16(canonical.data + offset);
   out->next_offset = next;
   return true;
}

enum rdvd_spu_result rdvd_spu_control_next(rdvd_spu_control_t *control,
      rdvd_spu_event_t *out)
{
   rdvd_spu_event_t event;
   const uint8_t *p;
   unsigned args = 0, i, command;
   if (out) memset(out, 0, sizeof(*out));
   if (!control || !out || !control->packet.data)
   {
      if (control) control->stopped = true;
      return RDVD_SPU_ERROR;
   }
   if (control->stopped) return RDVD_SPU_MORE;
   if (control->cursor < control->packet.control_offset + 4
         || control->cursor >= control->end || control->end > control->packet.size)
      goto error;
   command = control->packet.data[control->cursor++];
   if (command == 0xff)
   {
      control->stopped = true;
      return RDVD_SPU_MORE;
   }
   if (command > 6)
   {
      control->stopped = true;
      return RDVD_SPU_UNSUPPORTED;
   }
   if (command == 3 || command == 4) args = 2;
   if (command == 5) args = 6;
   if (command == 6) args = 4;
   if (args > control->end - control->cursor) goto error;
   p = control->packet.data + control->cursor;
   memset(&event, 0, sizeof(event));
   event.command = command;
   if (command == 3 || command == 4)
   {
      unsigned word = rdvd_spu_u16(p);
      for (i = 0; i < 4; i++) event.values[i] = (word >> (4 * i)) & 15;
   }
   if (command == 5)
   {
      event.values[0] = ((unsigned)p[0] << 4) | (p[1] >> 4);
      event.values[1] = ((unsigned)(p[1] & 15) << 8) | p[2];
      event.values[2] = ((unsigned)p[3] << 4) | (p[4] >> 4);
      event.values[3] = ((unsigned)(p[4] & 15) << 8) | p[5];
      if (event.values[0] > event.values[1] || event.values[2] > event.values[3]) goto error;
   }
   if (command == 6)
      for (i = 0; i < 2; i++)
      {
         event.values[i] = rdvd_spu_u16(p + 2 * i);
         if (event.values[i] < 4 || event.values[i] >= control->packet.control_offset) goto error;
      }
   control->cursor += args;
   *out = event;
   return RDVD_SPU_READY;
error:
   control->stopped = true;
   return RDVD_SPU_ERROR;
}

static bool rdvd_spu_row(const rdvd_spu_packet_t *packet, unsigned start,
      unsigned width, uint8_t *output, size_t capacity, unsigned *next, bool packed)
{
   static const unsigned thresholds[4] = {1, 4, 16, 64};
   rdvd_spu_packet_t p;
   unsigned nibble, written = 0;
   if (next) *next = 0;
   if (!packet || !output || !next || !width || width > 4096
         || capacity < (packed ? (width + 3) / 4 : width)
         || !rdvd_spu_packet_read(packet->data, packet->size, &p)
         || start < 4 || start >= p.control_offset)
      return false;
   nibble = start * 2;
   while (written < width)
   {
      unsigned code = 0, step, run;
      for (step = 0; step < 4 && code < thresholds[step]; step++)
      {
         unsigned value;
         if (nibble / 2 >= p.control_offset) return false;
         value = p.data[nibble / 2];
         value = nibble & 1 ? value & 15 : value >> 4;
         nibble++;
         code = (code << 4) | value;
      }
      run = code >> 2;
      if (!run) run = width - written;
      if (run > width - written) return false;
      if (packed)
      {
         unsigned color = code & 3;
         /* Finish a partially written byte, fill whole bytes, then
          * initialise the next partial byte with zeroed high pairs. */
         while (run && (written & 3))
         {
            output[written >> 2] |= (uint8_t)(color << (2 * (written & 3)));
            written++;
            run--;
         }
         if (run >= 4)
         {
            memset(output + (written >> 2), (int)(color * 0x55), run >> 2);
            written += run & ~3u;
            run &= 3;
         }
         if (run)
            output[written >> 2] = (uint8_t)((color * 0x55) & ((1u << (2 * run)) - 1));
      }
      else
         memset(output + written, (int)(code & 3), run);
      written += run;
   }
   *next = (nibble + 1) / 2;
   return true;
}

bool rdvd_spu_decode_row(const rdvd_spu_packet_t *packet, unsigned start,
      unsigned width, uint8_t *output, size_t capacity, unsigned *next)
{
   return rdvd_spu_row(packet, start, width, output, capacity, next, false);
}

bool rdvd_spu_decode_packed_row(const rdvd_spu_packet_t *packet, unsigned start,
      unsigned width, uint8_t *output, size_t capacity, unsigned *next)
{
   return rdvd_spu_row(packet, start, width, output, capacity, next, true);
}
#endif

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_IFO)
static unsigned rdvd_ifo_u16(const uint8_t *p)
{
   return ((unsigned)p[0] << 8) | p[1];
}

static uint32_t rdvd_ifo_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
      | ((uint32_t)p[2] << 8) | p[3];
}

bool rdvd_pgc_read(const uint8_t *data, size_t size, rdvd_pgc_t *out)
{
   rdvd_pgc_t p;
   size_t lengths[4], ends[4];
   unsigned i, j, previous = 0;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!data || size < 236) return false;
   memset(&p, 0, sizeof(p));
   p.programs = data[2]; p.cells = data[3];
   if (p.programs > p.cells || (!p.programs && p.cells)) return false;
   for (i = 0; i < 4; i++) p.offsets[i] = rdvd_ifo_u16(data + 228 + 2 * i);
   lengths[0] = 0; lengths[1] = p.programs;
   lengths[2] = p.cells * 24; lengths[3] = p.cells * 4;
   if (p.offsets[0])
   {
      const uint8_t *table;
      if (p.offsets[0] < 236 || p.offsets[0] > size || size - p.offsets[0] < 8)
         return false;
      table = data + p.offsets[0];
      for (i = 0; i < 3; i++) p.command_counts[i] = rdvd_ifo_u16(table + 2 * i);
      lengths[0] = 8 + (size_t)(p.command_counts[0] + p.command_counts[1]
            + p.command_counts[2]) * 8;
   }
   for (i = 0; i < 4; i++)
   {
      ends[i] = 0;
      if (!lengths[i]) continue;
      if (p.offsets[i] < 236 || p.offsets[i] > size || lengths[i] > size - p.offsets[i])
         return false;
      ends[i] = p.offsets[i] + lengths[i];
   }
   for (i = 0; i < 4; i++)
      for (j = i + 1; j < 4; j++)
         if (lengths[i] && lengths[j] && p.offsets[i] < ends[j] && p.offsets[j] < ends[i])
            return false;
   for (i = 0; i < p.programs; i++)
   {
      unsigned start = data[p.offsets[1] + i];
      if (start <= previous || start > p.cells) return false;
      previous = start;
   }
   p.data = data; p.size = size;
   *out = p;
   return true;
}

static bool rdvd_pgc_validate(const rdvd_pgc_t *pgc, rdvd_pgc_t *out)
{
   return pgc && rdvd_pgc_read(pgc->data, pgc->size, out);
}

bool rdvd_pgc_program_cells(const rdvd_pgc_t *pgc, unsigned number,
      unsigned *first, unsigned *last)
{
   rdvd_pgc_t p;
   if (first) *first = 0;
   if (last) *last = 0;
   if (!first || !last || !rdvd_pgc_validate(pgc, &p) || !number || number > p.programs)
      return false;
   *first = p.data[p.offsets[1] + number - 1];
   *last = number == p.programs ? p.cells : (unsigned)p.data[p.offsets[1] + number] - 1;
   return true;
}

bool rdvd_time_read(const uint8_t time[4], uint64_t *ticks)
{
   unsigned i, values[4], code;
   if (!ticks) return false;
   *ticks = 0;
   if (!time) return false;
   for (i = 0; i < 4; i++)
   {
      unsigned v = i == 3 ? time[i] & 63 : time[i];
      if ((v & 15) > 9 || (v >> 4) > 9) return false;
      values[i] = (v >> 4) * 10 + (v & 15);
   }
   code = time[3] >> 6;
   if (values[1] > 59 || values[2] > 59 || code == 2
         || (!code && values[3])
         || (code == 1 && values[3] >= 25)
         || (code == 3 && values[3] >= 30)) return false;
   *ticks = ((uint64_t)values[0] * 3600 + values[1] * 60 + values[2]) * 90000
      + (uint64_t)values[3] * (code == 1 ? 3600 : 3003);
   return true;
}

bool rdvd_pgc_timing(const rdvd_pgc_t *pgc, unsigned cell,
      uint64_t *start, uint64_t *duration)
{
   rdvd_pgc_t p;
   unsigned i;
   uint64_t offset = 0, total;
   if (start) *start = 0;
   if (duration) *duration = 0;
   if (!start || !duration || !rdvd_pgc_validate(pgc, &p)
         || !cell || cell > p.cells || !rdvd_time_read(p.data + 4, &total))
      return false;
   for (i = 0; i < cell; i++)
   {
      uint64_t length;
      const uint8_t *play = p.data + p.offsets[2] + i * 24;
      if ((play[0] & 0x30) || !rdvd_time_read(play + 4, &length)) return false;
      if (i + 1 < cell) offset += length;
   }
   if (offset > total) return false;
   *start = offset;
   *duration = total;
   return true;
}

bool rdvd_pgc_cell_read(const rdvd_pgc_t *pgc, unsigned number, rdvd_cell_t *out)
{
   rdvd_pgc_t p;
   rdvd_cell_t c;
   const uint8_t *play, *position;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!rdvd_pgc_validate(pgc, &p) || !number || number > p.cells) return false;
   play = p.data + p.offsets[2] + (number - 1) * 24;
   position = p.data + p.offsets[3] + (number - 1) * 4;
   memset(&c, 0, sizeof(c));
   c.first_sector = rdvd_ifo_u32(play + 8);
   c.first_ilvu_end = rdvd_ifo_u32(play + 12);
   c.last_vobu_start = rdvd_ifo_u32(play + 16);
   c.last_sector = rdvd_ifo_u32(play + 20);
   c.vob_id = rdvd_ifo_u16(position);
   c.cell_id = position[3];
   c.still_time = play[2]; c.command_number = play[3];
   c.block_mode = play[0] >> 6; c.block_type = (play[0] >> 4) & 3;
   c.seamless = (play[0] & 8) != 0;
   c.interleaved = (play[0] & 4) != 0;
   c.stc_discontinuity = (play[0] & 2) != 0;
   if (!c.vob_id || !c.cell_id || c.first_sector > c.last_sector
         || c.last_vobu_start < c.first_sector || c.last_vobu_start > c.last_sector
         || (c.interleaved && (c.first_ilvu_end < c.first_sector || c.first_ilvu_end > c.last_sector))
         || c.command_number > p.command_counts[2])
      return false;
   *out = c;
   return true;
}

bool rdvd_pgc_command_read(const rdvd_pgc_t *pgc, enum rdvd_pgc_command_kind kind,
      unsigned index, const uint8_t **out)
{
   rdvd_pgc_t p;
   unsigned base;
   if (!out) return false;
   *out = NULL;
   if (!rdvd_pgc_validate(pgc, &p)) return false;
   switch (kind)
   {
      case RDVD_PGC_PRE: base = 0; break;
      case RDVD_PGC_POST: base = p.command_counts[0]; break;
      case RDVD_PGC_CELL: base = p.command_counts[0] + p.command_counts[1]; break;
      default: return false;
   }
   if (index >= p.command_counts[kind]) return false;
   *out = p.data + p.offsets[0] + 8 + (size_t)(base + index) * 8;
   return true;
}

bool rdvd_pgc_palette_read(const rdvd_pgc_t *pgc, unsigned index, uint32_t *out)
{
   rdvd_pgc_t p;
   if (!out) return false;
   *out = 0;
   if (index >= 16 || !rdvd_pgc_validate(pgc, &p)) return false;
   *out = rdvd_ifo_u32(p.data + 164 + 4 * index);
   return true;
}

bool rdvd_pgci_table_read(const uint8_t *data, size_t size, rdvd_pgci_table_t *out)
{
   size_t total, header;
   uint32_t last;
   unsigned count, i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!data || size < 8) return false;
   last = rdvd_ifo_u32(data + 4);
   if (last == UINT32_MAX) return false;
   total = (size_t)last + 1;
   if (total < 8 || total > size) return false;
   count = rdvd_ifo_u16(data);
   if (count > (total - 8) / 8) return false;
   header = 8 + (size_t)count * 8;
   for (i = 0; i < count; i++)
   {
      uint32_t start = rdvd_ifo_u32(data + 8 + (size_t)i * 8 + 4);
      if (total < 236 || start < header || start > total - 236) return false;
   }
   out->data = data; out->size = total; out->entries = count;
   return true;
}

bool rdvd_pgci_entry_read(const rdvd_pgci_table_t *table, unsigned index,
      rdvd_pgci_entry_t *out)
{
   rdvd_pgci_table_t t;
   rdvd_pgci_entry_t entry;
   const uint8_t *record;
   size_t start, end;
   unsigned i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!table || !rdvd_pgci_table_read(table->data, table->size, &t) || index >= t.entries)
      return false;
   record = t.data + 8 + (size_t)index * 8;
   start = rdvd_ifo_u32(record + 4); end = t.size;
   for (i = 0; i < t.entries; i++)
   {
      size_t candidate = rdvd_ifo_u32(t.data + 8 + (size_t)i * 8 + 4);
      if (candidate > start && candidate < end) end = candidate;
   }
   memset(&entry, 0, sizeof(entry));
   if (!rdvd_pgc_read(t.data + start, end - start, &entry.pgc)) return false;
   entry.entry_id = record[0];
   entry.block_mode = record[1] >> 6;
   entry.block_type = (record[1] >> 4) & 3;
   entry.parental_mask = rdvd_ifo_u16(record + 2);
   *out = entry;
   return true;
}

bool rdvd_ifo_read(const uint8_t *data, size_t size, rdvd_ifo_t *out)
{
   rdvd_ifo_t f;
   uint64_t extent;
   uint32_t management_last;
   unsigned base, i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!data || size < 2048) return false;
   memset(&f, 0, sizeof(f));
   if (!memcmp(data, "DVDVIDEO-VMG", 12))
   {
      f.kind = RDVD_IFO_VMG; f.table_count = 7; base = 0xc4;
      f.title_sets = rdvd_ifo_u16(data + 0x3e);
      if (!f.title_sets || f.title_sets > 99) return false;
      f.first_play = rdvd_ifo_u32(data + 0x84);
   }
   else if (!memcmp(data, "DVDVIDEO-VTS", 12))
   {
      f.kind = RDVD_IFO_VTS; f.table_count = 8; base = 0xc8;
      f.title_vob_sector = rdvd_ifo_u32(data + 0xc4);
   }
   else return false;
   extent = ((uint64_t)rdvd_ifo_u32(data + 0x1c) + 1) * 2048;
   if (extent > size || extent > SIZE_MAX) return false;
   f.size = (size_t)extent;
   management_last = rdvd_ifo_u32(data + 0x80);
   if (management_last < 255 || management_last >= f.size) return false;
   if (f.first_play && (f.first_play < 512 || f.first_play > f.size - 236)) return false;
   for (i = 0; i < f.table_count; i++)
   {
      uint64_t offset = (uint64_t)rdvd_ifo_u32(data + base + i * 4) * 2048;
      if (offset && (offset > f.size || f.size - (size_t)offset < 8)) return false;
      f.tables[i] = (size_t)offset;
   }
   f.menu_vob_sector = rdvd_ifo_u32(data + 0xc0);
   f.version = data[0x21]; f.data = data;
   *out = f;
   return true;
}

bool rdvd_ifo_table_read(const rdvd_ifo_t *ifo, enum rdvd_ifo_table_kind kind,
      rdvd_ifo_span_t *out)
{
   rdvd_ifo_t f;
   size_t start, end;
   unsigned index, i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!ifo || !rdvd_ifo_read(ifo->data, ifo->size, &f)) return false;
   switch (kind)
   {
      case RDVD_IFO_TITLES: index = 0; break;
      case RDVD_IFO_PGCIT:
         if (f.kind != RDVD_IFO_VTS) return false;
         index = 1; break;
      case RDVD_IFO_MENU: index = f.kind == RDVD_IFO_VMG ? 1 : 2; break;
      case RDVD_IFO_MENU_CELLS: index = f.kind == RDVD_IFO_VMG ? 5 : 4; break;
      case RDVD_IFO_MENU_VOBUS: index = f.kind == RDVD_IFO_VMG ? 6 : 5; break;
      case RDVD_IFO_TITLE_CELLS:
         if (f.kind != RDVD_IFO_VTS) return false;
         index = 6; break;
      case RDVD_IFO_TITLE_VOBUS:
         if (f.kind != RDVD_IFO_VTS) return false;
         index = 7; break;
      default: return false;
   }
   start = f.tables[index]; end = f.size;
   if (!start) return false;
   for (i = 0; i < f.table_count; i++)
      if (f.tables[i] > start && f.tables[i] < end) end = f.tables[i];
   out->data = f.data + start; out->size = end - start;
   return true;
}

bool rdvd_ifo_title_read(const rdvd_ifo_t *ifo, unsigned number,
      rdvd_title_t *out)
{
   rdvd_ifo_t f;
   rdvd_ifo_span_t span;
   rdvd_title_t title;
   const uint8_t *record;
   uint32_t last;
   size_t total;
   unsigned count;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!ifo || !rdvd_ifo_read(ifo->data, ifo->size, &f)
         || f.kind != RDVD_IFO_VMG
         || !rdvd_ifo_table_read(&f, RDVD_IFO_TITLES, &span)) return false;
   last = rdvd_ifo_u32(span.data + 4);
   if (last == UINT32_MAX) return false;
   total = (size_t)last + 1;
   count = rdvd_ifo_u16(span.data);
   if (total < 8 || total > span.size || count > (total - 8) / 12
         || !number || number > count) return false;
   record = span.data + 8 + (size_t)(number - 1) * 12;
   memset(&title, 0, sizeof(title));
   title.playback_flags = record[0]; title.angles = record[1];
   title.chapters = rdvd_ifo_u16(record + 2);
   title.parental_id = rdvd_ifo_u16(record + 4);
   title.title_set = record[6]; title.local_title = record[7];
   title.title_set_sector = rdvd_ifo_u32(record + 8);
   if (!title.angles || title.angles > 9 || !title.title_set
         || title.title_set > f.title_sets || !title.local_title
         || title.local_title > 99) return false;
   *out = title;
   return true;
}

bool rdvd_ifo_first_play_read(const rdvd_ifo_t *ifo, rdvd_pgc_t *out)
{
   rdvd_ifo_t f;
   size_t end;
   unsigned i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!ifo || !rdvd_ifo_read(ifo->data, ifo->size, &f)
         || f.kind != RDVD_IFO_VMG || !f.first_play) return false;
   end = f.size;
   for (i = 0; i < f.table_count; i++)
   {
      if (f.tables[i] == f.first_play) return false;
      if (f.tables[i] > f.first_play && f.tables[i] < end) end = f.tables[i];
   }
   return rdvd_pgc_read(f.data + f.first_play, end - f.first_play, out);
}

bool rdvd_ifo_chapter_read(const rdvd_ifo_t *ifo, unsigned title,
      unsigned chapter, rdvd_chapter_t *out)
{
   rdvd_ifo_t f;
   rdvd_ifo_span_t span, chains;
   rdvd_pgci_table_t table;
   rdvd_pgci_entry_t entry;
   rdvd_chapter_t result;
   size_t total, header, start, end;
   uint32_t last;
   unsigned count, i;
   const uint8_t *record;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!ifo || !rdvd_ifo_read(ifo->data, ifo->size, &f)
         || f.kind != RDVD_IFO_VTS || !title || !chapter
         || !rdvd_ifo_table_read(&f, RDVD_IFO_TITLES, &span)) return false;
   last = rdvd_ifo_u32(span.data + 4);
   if (last == UINT32_MAX) return false;
   total = (size_t)last + 1;
   count = rdvd_ifo_u16(span.data);
   if (total < 8 || total > span.size || count > (total - 8) / 4
         || title > count) return false;
   header = 8 + (size_t)count * 4;
   start = rdvd_ifo_u32(span.data + 8 + (size_t)(title - 1) * 4);
   end = total;
   for (i = 0; i < count; i++)
   {
      size_t candidate = rdvd_ifo_u32(span.data + 8 + (size_t)i * 4);
      if (candidate < header || candidate > total) return false;
      if (candidate > start && candidate < end) end = candidate;
   }
   if ((end - start) % 4 || chapter > (end - start) / 4) return false;
   record = span.data + start + (size_t)(chapter - 1) * 4;
   memset(&result, 0, sizeof(result));
   result.pgc_number = rdvd_ifo_u16(record);
   result.program_number = rdvd_ifo_u16(record + 2);
   if (!result.pgc_number || !result.program_number
         || !rdvd_ifo_table_read(&f, RDVD_IFO_PGCIT, &chains)
         || !rdvd_pgci_table_read(chains.data, chains.size, &table)
         || !rdvd_pgci_entry_read(&table, result.pgc_number - 1, &entry)
         || !rdvd_pgc_program_cells(&entry.pgc, result.program_number,
               &result.first_cell, &result.last_cell)) return false;
   result.pgc = entry.pgc;
   *out = result;
   return true;
}

bool rdvd_menu_table_read(const uint8_t *data, size_t size,
      rdvd_menu_table_t *out)
{
   uint32_t last;
   size_t total, header;
   unsigned count, i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!data || size < 8) return false;
   last = rdvd_ifo_u32(data + 4);
   if (last == UINT32_MAX) return false;
   total = (size_t)last + 1;
   if (total < 8 || total > size) return false;
   count = rdvd_ifo_u16(data);
   if (count > (total - 8) / 8) return false;
   header = 8 + (size_t)count * 8;
   for (i = 0; i < count; i++)
   {
      size_t start = rdvd_ifo_u32(data + 12 + (size_t)i * 8);
      if (start < header || start > total - 8) return false;
   }
   out->data = data; out->size = total; out->languages = count;
   return true;
}

bool rdvd_menu_language_read(const rdvd_menu_table_t *table, unsigned index,
      rdvd_menu_language_t *out)
{
   rdvd_menu_table_t t;
   rdvd_menu_language_t language;
   const uint8_t *record;
   size_t start, end;
   unsigned i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!table || !rdvd_menu_table_read(table->data, table->size, &t)
         || index >= t.languages) return false;
   record = t.data + 8 + (size_t)index * 8;
   start = rdvd_ifo_u32(record + 4); end = t.size;
   for (i = 0; i < t.languages; i++)
   {
      size_t candidate = rdvd_ifo_u32(t.data + 12 + (size_t)i * 8);
      if (candidate > start && candidate < end) end = candidate;
   }
   memset(&language, 0, sizeof(language));
   if (!rdvd_pgci_table_read(t.data + start, end - start, &language.chains))
      return false;
   language.language_code = rdvd_ifo_u16(record);
   language.extension = record[2]; language.menu_flags = record[3];
   *out = language;
   return true;
}

bool rdvd_ifo_menu_read(const rdvd_ifo_t *ifo, unsigned language_index,
      enum rdvd_menu_id menu, rdvd_pgci_entry_t *out)
{
   rdvd_ifo_t f;
   rdvd_ifo_span_t span;
   rdvd_menu_table_t table;
   rdvd_menu_language_t language;
   unsigned i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!ifo || !rdvd_ifo_read(ifo->data, ifo->size, &f)) return false;
   if ((f.kind == RDVD_IFO_VMG && menu != RDVD_MENU_TITLE)
         || (f.kind == RDVD_IFO_VTS
            && (menu < RDVD_MENU_ROOT || menu > RDVD_MENU_CHAPTER))) return false;
   if (!rdvd_ifo_table_read(&f, RDVD_IFO_MENU, &span)
         || !rdvd_menu_table_read(span.data, span.size, &table)
         || !rdvd_menu_language_read(&table, language_index, &language)) return false;
   for (i = 0; i < language.chains.entries; i++)
   {
      unsigned id = language.chains.data[8 + (size_t)i * 8];
      if ((id & 0x80) && (id & 15) == (unsigned)menu)
         return rdvd_pgci_entry_read(&language.chains, i, out);
   }
   return false;
}

bool rdvd_ifo_select(const uint8_t *primary, size_t primary_size,
      const uint8_t *backup, size_t backup_size, enum rdvd_ifo_kind kind,
      rdvd_ifo_t *out, bool *used_backup)
{
   rdvd_ifo_t selected;
   if (used_backup) *used_backup = false;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (kind != RDVD_IFO_VMG && kind != RDVD_IFO_VTS) return false;
   if (rdvd_ifo_read(primary, primary_size, &selected) && selected.kind == kind)
   {
      *out = selected;
      return true;
   }
   if (!rdvd_ifo_read(backup, backup_size, &selected) || selected.kind != kind)
      return false;
   *out = selected;
   if (used_backup) *used_backup = true;
   return true;
}

bool rdvd_ifo_menu_language_find(const rdvd_ifo_t *ifo, unsigned code,
      unsigned extension, unsigned *index)
{
   rdvd_ifo_span_t span;
   rdvd_menu_table_t table;
   rdvd_menu_language_t language;
   unsigned i;
   if (!index) return false;
   *index = 0;
   if (code > 65535 || extension > 255
         || !rdvd_ifo_table_read(ifo, RDVD_IFO_MENU, &span)
         || !rdvd_menu_table_read(span.data, span.size, &table)) return false;
   for (i = 0; i < table.languages; i++)
   {
      const uint8_t *record = table.data + 8 + (size_t)i * 8;
      if (rdvd_ifo_u16(record) == code && record[2] == extension)
      {
         if (!rdvd_menu_language_read(&table, i, &language)) return false;
         *index = i;
         return true;
      }
   }
   return false;
}

bool rdvd_file_name(unsigned title_set, unsigned segment,
      enum rdvd_file_kind kind, char *out, size_t capacity)
{
   char name[13];
   const char *extension;
   if (!out || !capacity) return false;
   *out = '\0';
   if (capacity < sizeof(name) || title_set > 99 || segment > 9
         || (!title_set && segment)) return false;
   switch (kind)
   {
      case RDVD_FILE_IFO: extension = "IFO"; break;
      case RDVD_FILE_BUP: extension = "BUP"; break;
      case RDVD_FILE_VOB: extension = "VOB"; break;
      default: return false;
   }
   if (kind != RDVD_FILE_VOB && segment) return false;
   memcpy(name, title_set ? "VTS_00_0.IFO" : "VIDEO_TS.IFO", sizeof(name));
   if (title_set)
   {
      name[4] = (char)('0' + title_set / 10);
      name[5] = (char)('0' + title_set % 10);
      name[7] = (char)('0' + segment);
   }
   memcpy(name + 9, extension, 3);
   memcpy(out, name, sizeof(name));
   return true;
}

bool rdvd_vob_map_read(const uint64_t *sizes, unsigned count,
      rdvd_vob_map_t *out)
{
   uint64_t total = 0;
   unsigned i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!sizes || !count || count > 9) return false;
   for (i = 0; i < count; i++)
   {
      if (!sizes[i] || sizes[i] % 2048 || sizes[i] > UINT64_MAX - total)
         return false;
      total += sizes[i];
   }
   out->sizes = sizes; out->total_bytes = total; out->segments = count;
   return true;
}

bool rdvd_vob_span_read(const rdvd_vob_map_t *map, uint64_t offset,
      uint64_t bytes, rdvd_vob_span_t *out)
{
   rdvd_vob_map_t validated;
   unsigned i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!map || !bytes
         || !rdvd_vob_map_read(map->sizes, map->segments, &validated)
         || offset >= validated.total_bytes) return false;
   for (i = 0; i < validated.segments; i++)
   {
      uint64_t size = validated.sizes[i];
      if (offset < size)
      {
         uint64_t remaining = size - offset;
         out->segment = i + 1; out->file_offset = offset;
         out->bytes = bytes < remaining ? bytes : remaining;
         return true;
      }
      offset -= size;
   }
   return false;
}

bool rdvd_vob_cell_range(const rdvd_vob_map_t *map, const rdvd_pgc_t *pgc,
      unsigned cell_number, rdvd_vob_range_t *out)
{
   rdvd_vob_map_t validated;
   rdvd_cell_t cell;
   uint64_t start, end;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!map || !rdvd_vob_map_read(map->sizes, map->segments, &validated)
         || !rdvd_pgc_cell_read(pgc, cell_number, &cell)) return false;
   start = (uint64_t)cell.first_sector * 2048;
   end = ((uint64_t)cell.last_sector + 1) * 2048;
   if (end > validated.total_bytes) return false;
   out->offset = start; out->bytes = end - start;
   return true;
}

bool rdvd_cell_table_read(const uint8_t *data, size_t size,
      rdvd_cell_table_t *out)
{
   uint32_t last;
   size_t total;
   unsigned count, i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!data || size < 8) return false;
   last = rdvd_ifo_u32(data + 4);
   if (last == UINT32_MAX) return false;
   total = (size_t)last + 1;
   if (total < 8 || total > size || (total - 8) % 12) return false;
   count = (unsigned)((total - 8) / 12);
   if (count && !rdvd_ifo_u16(data)) return false;
   for (i = 0; i < count; i++)
   {
      const uint8_t *record = data + 8 + (size_t)i * 12;
      if (!rdvd_ifo_u16(record) || !record[2]
            || rdvd_ifo_u32(record + 4) > rdvd_ifo_u32(record + 8)) return false;
   }
   out->data = data; out->size = total;
   out->entries = count; out->vobs = rdvd_ifo_u16(data);
   return true;
}

bool rdvd_cell_address_read(const rdvd_cell_table_t *table, unsigned index,
      rdvd_cell_address_t *out)
{
   rdvd_cell_table_t validated;
   const uint8_t *record;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!table || !rdvd_cell_table_read(table->data, table->size, &validated)
         || index >= validated.entries) return false;
   record = validated.data + 8 + (size_t)index * 12;
   out->vob_id = rdvd_ifo_u16(record); out->cell_id = record[2];
   out->first_sector = rdvd_ifo_u32(record + 4);
   out->last_sector = rdvd_ifo_u32(record + 8);
   return true;
}

bool rdvd_vobu_map_read(const uint8_t *data, size_t size, rdvd_vobu_map_t *out)
{
   uint32_t last, previous = 0;
   size_t total;
   unsigned count, i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!data || size < 4) return false;
   last = rdvd_ifo_u32(data);
   if (last == UINT32_MAX) return false;
   total = (size_t)last + 1;
   if (total < 4 || total > size || (total - 4) % 4) return false;
   count = (unsigned)((total - 4) / 4);
   for (i = 0; i < count; i++)
   {
      uint32_t sector = rdvd_ifo_u32(data + 4 + (size_t)i * 4);
      if (i && sector <= previous) return false;
      previous = sector;
   }
   out->data = data; out->size = total; out->entries = count;
   return true;
}

bool rdvd_vobu_find(const rdvd_vobu_map_t *map, uint32_t target,
      uint32_t *sector, unsigned *index)
{
   rdvd_vobu_map_t validated;
   unsigned low = 0, high;
   if (sector) *sector = 0;
   if (index) *index = 0;
   if (!sector || !index || !map
         || !rdvd_vobu_map_read(map->data, map->size, &validated)) return false;
   high = validated.entries;
   while (low < high)
   {
      unsigned middle = low + (high - low) / 2;
      uint32_t value = rdvd_ifo_u32(validated.data + 4 + (size_t)middle * 4);
      if (value <= target) low = middle + 1;
      else high = middle;
   }
   if (!low) return false;
   *index = low - 1;
   *sector = rdvd_ifo_u32(validated.data + 4 + (size_t)*index * 4);
   return true;
}

bool rdvd_cell_address_find(const rdvd_cell_table_t *table, unsigned vob_id,
      unsigned cell_id, rdvd_cell_address_t *out)
{
   rdvd_cell_table_t validated;
   const uint8_t *found = NULL;
   unsigned i;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!vob_id || vob_id > 65535 || !cell_id || cell_id > 255 || !table
         || !rdvd_cell_table_read(table->data, table->size, &validated)) return false;
   for (i = 0; i < validated.entries; i++)
   {
      const uint8_t *record = validated.data + 8 + (size_t)i * 12;
      if (rdvd_ifo_u16(record) == vob_id && record[2] == cell_id)
      {
         if (found) return false;
         found = record;
      }
   }
   if (!found) return false;
   out->vob_id = vob_id; out->cell_id = cell_id;
   out->first_sector = rdvd_ifo_u32(found + 4);
   out->last_sector = rdvd_ifo_u32(found + 8);
   return true;
}

bool rdvd_vobu_find_in_cell(const rdvd_vobu_map_t *map, uint32_t target,
      uint32_t first, uint32_t last, uint32_t *sector, unsigned *index)
{
   uint32_t found;
   unsigned position;
   if (sector) *sector = 0;
   if (index) *index = 0;
   if (!sector || !index || first > last || target < first || target > last
         || !rdvd_vobu_find(map, target, &found, &position) || found < first)
      return false;
   *sector = found; *index = position;
   return true;
}

bool rdvd_ifo_title_target(const rdvd_ifo_t *ifo, const rdvd_vob_map_t *source,
      unsigned title, unsigned chapter, unsigned cell_number, uint32_t target,
      rdvd_title_target_t *out)
{
   rdvd_chapter_t position;
   rdvd_title_target_t result;
   rdvd_vob_range_t range;
   rdvd_ifo_span_t span;
   rdvd_cell_table_t cells;
   rdvd_cell_address_t address;
   rdvd_vobu_map_t vobus;
   unsigned index;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   memset(&result, 0, sizeof(result));
   if (!rdvd_ifo_chapter_read(ifo, title, chapter, &position)
         || cell_number < position.first_cell || cell_number > position.last_cell
         || !rdvd_pgc_cell_read(&position.pgc, cell_number, &result.cell)
         || result.cell.interleaved || result.cell.block_type
         || !rdvd_vob_cell_range(source, &position.pgc, cell_number, &range)
         || !rdvd_ifo_table_read(ifo, RDVD_IFO_TITLE_CELLS, &span)
         || !rdvd_cell_table_read(span.data, span.size, &cells)
         || !rdvd_cell_address_find(&cells, result.cell.vob_id, result.cell.cell_id, &address)
         || result.cell.first_sector < address.first_sector
         || result.cell.last_sector > address.last_sector
         || !rdvd_ifo_table_read(ifo, RDVD_IFO_TITLE_VOBUS, &span)
         || !rdvd_vobu_map_read(span.data, span.size, &vobus)
         || !rdvd_vobu_find_in_cell(&vobus, target, result.cell.first_sector,
               result.cell.last_sector, &result.nav_sector, &index)) return false;
   result.remaining.offset = (uint64_t)result.nav_sector * 2048;
   result.remaining.bytes = range.offset + range.bytes - result.remaining.offset;
   if (!rdvd_vob_span_read(source, result.remaining.offset,
            result.remaining.bytes, &result.span)) return false;
   *out = result;
   return true;
}
#endif

#if !defined(RDVD_ONLY) || defined(RDVD_WITH_SOURCE)
bool rdvd_source_init(rdvd_source_t *source, const rdvd_vob_map_t *map,
      uint64_t offset, uint64_t bytes)
{
   rdvd_vob_map_t validated;
   if (!source) return false;
   memset(source, 0, sizeof(*source));
   source->failed = true;
   if (!map || !rdvd_vob_map_read(map->sizes, map->segments, &validated)
         || offset > validated.total_bytes || bytes > validated.total_bytes - offset)
      return false;
   source->map = validated; source->offset = offset; source->remaining = bytes;
   source->failed = false;
   return true;
}

bool rdvd_source_prepare(rdvd_source_t *source, void *destination,
      size_t capacity, rdvd_source_request_t *out)
{
   rdvd_vob_span_t span;
   uint64_t bytes;
   if (!out) return false;
   memset(out, 0, sizeof(*out));
   if (!source || !destination || !capacity || source->pending
         || source->failed || source->cancelled || !source->remaining) return false;
   bytes = source->remaining < capacity ? source->remaining : capacity;
   if (bytes > INT64_MAX) bytes = INT64_MAX;
   if (source->ticket == UINT64_MAX
         || !rdvd_vob_span_read(&source->map, source->offset, bytes, &span))
   {
      source->failed = true;
      return false;
   }
   source->ticket++;
   source->pending_bytes = (size_t)span.bytes; source->pending = true;
   out->destination = destination; out->file_offset = span.file_offset;
   out->ticket = source->ticket; out->bytes = source->pending_bytes;
   out->segment = span.segment;
   return true;
}

bool rdvd_source_complete(rdvd_source_t *source, uint64_t ticket, int64_t bytes)
{
   size_t requested;
   if (!source || !source->pending || ticket != source->ticket) return false;
   requested = source->pending_bytes;
   if (source->pending_backend && source->pending_backend->owner == source)
      source->pending_backend->owner = NULL;
   source->pending = false; source->pending_bytes = 0;
   source->pending_backend = NULL;
   if (source->cancelled) return true;
   if (bytes <= 0 || (uint64_t)bytes > requested)
   {
      source->failed = true;
      return true;
   }
   source->offset += (uint64_t)bytes;
   source->remaining -= (uint64_t)bytes;
   source->completed += (uint64_t)bytes;
   return true;
}

void rdvd_source_cancel(rdvd_source_t *source)
{
   if (source) source->cancelled = true;
}

bool rdvd_source_init_title(rdvd_source_t *source, const rdvd_ifo_t *ifo,
      const rdvd_vob_map_t *map, unsigned title, unsigned chapter,
      unsigned cell_number, uint32_t target)
{
   rdvd_title_target_t resolved;
   if (!source) return false;
   memset(source, 0, sizeof(*source));
   source->failed = true;
   if (!rdvd_ifo_title_target(ifo, map, title, chapter, cell_number, target, &resolved))
      return false;
   return rdvd_source_init(source, map, resolved.remaining.offset, resolved.remaining.bytes);
}

bool rdvd_source_backend_init(rdvd_source_backend_t *backend,
      const rdvd_backend_ops_t *ops, void *context, void *const *files,
      const uint64_t *sizes, unsigned count)
{
   rdvd_vob_map_t map;
   unsigned i;
   if (!backend) return false;
   memset(backend, 0, sizeof(*backend));
   if (!ops || !ops->submit || !ops->poll || !files
         || !rdvd_vob_map_read(sizes, count, &map)) return false;
   for (i = 0; i < count; i++)
      if (!files[i]) return false;
   backend->ops = *ops; backend->context = context;
   backend->files = files; backend->map = map;
   return true;
}

bool rdvd_source_submit(rdvd_source_t *source, rdvd_source_backend_t *backend,
      void *destination, size_t capacity)
{
   rdvd_source_request_t request;
   unsigned i;
   if (!source || !backend || backend->owner || !backend->ops.submit || !backend->ops.poll
         || !backend->files || source->map.sizes != backend->map.sizes
         || source->map.segments != backend->map.segments) return false;
   for (i = 0; i < source->map.segments; i++)
      if (!backend->files[i]) return false;
   if (!rdvd_source_prepare(source, destination, capacity, &request)) return false;
   source->pending_backend = backend; backend->owner = source;
   if (!backend->ops.submit(backend->context, backend->files[request.segment - 1],
            request.file_offset, request.destination, request.bytes, request.ticket))
   {
      rdvd_source_complete(source, request.ticket, -1);
      return false;
   }
   return true;
}

bool rdvd_source_poll(rdvd_source_t *source, rdvd_source_backend_t *backend)
{
   uint64_t ticket = 0;
   int64_t bytes = 0;
   enum rdvd_backend_status status;
   if (!source || !backend || !source->pending || source->pending_backend != backend
         || backend->owner != source || !backend->ops.poll) return false;
   status = backend->ops.poll(backend->context, &ticket, &bytes);
   if (status == RDVD_BACKEND_PENDING) return false;
   if (status != RDVD_BACKEND_COMPLETE && status != RDVD_BACKEND_ERROR)
   {
      source->failed = true;
      return false;
   }
   return rdvd_source_complete(source, ticket, status == RDVD_BACKEND_ERROR ? -1 : bytes);
}
#endif
