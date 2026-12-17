/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/*
 * What it implements: program-stream decoding to MPEG-1/2 video and selected
 * AC-3/LPCM audio and optional DTS core audio, with navigation and subpicture packet delivery.
 *
 * What it does not implement: DTS-HD extension synthesis, CSS decryption or disc navigation;
 * input program-stream bytes must already be decrypted.
 */
#include <stdlib.h>
#include <string.h>
#include <formats/rdvd_decoder.h>
#include <formats/rdvd_demux.h>
#include <formats/rdvd_ac3.h>
#ifdef HAVE_RDTS_DECODER
#include <formats/rdvd_dts.h>
#endif
#include <formats/rdvd_lpcm.h>

enum rdvd_decode_pending
{
   RDVD_PENDING_NONE,
   RDVD_PENDING_VIDEO,
   RDVD_PENDING_AC3,
   RDVD_PENDING_LPCM,
   RDVD_PENDING_DTS
};
struct rdvd_decoder
{
   rmpeg1_ps_t *ps;
   rmpeg1_video_t *video;
   rac3_decoder_t *audio;
   rdvd_demux_t demux;
   rdvd_ac3_t ac3;
#ifdef HAVE_RDTS_DECODER
   rdts_decoder_t *dts_decoder;
   rdvd_dts_t dts;
#endif
   rdvd_lpcm_t lpcm;
   const uint8_t *video_data;
   size_t video_left;
   uint64_t video_tag;
   uint64_t audio_pts, audio_remainder;
   uint64_t anchor_pts;
   size_t anchor_bytes;
   unsigned video_index, audio_index, audio_kind;
   enum rdvd_decode_pending pending;
   bool drained, eof, flushed, failed, encrypted;
   bool anchor_pending;
   bool unsupported;
   bool audio_selected;
   bool video_tag_pending, video_written, video_terminal_drained;
   bool subpicture_enabled;
   unsigned subpicture_index;
   enum rdvd_packet_kind selected_kind;
#ifdef HAVE_RDTS_DECODER
   uint8_t assembly[RDVD_DTS_BUFFER_BYTES];
   float pcm[4096 * 6];
#else
   uint8_t assembly[RDVD_AC3_BUFFER_BYTES];
   float pcm[1536 * 8];
#endif
};

void rdvd_decoder_free(rdvd_decoder_t *d)
{
   if (!d)
      return;
   rmpeg1_ps_free(d->ps);
   rmpeg1_video_free(d->video);
   rac3_decoder_free(d->audio);
#ifdef HAVE_RDTS_DECODER
   rdts_decoder_free(d->dts_decoder);
#endif
   free(d);
}

void rdvd_decoder_reset(rdvd_decoder_t *d)
{
   if (!d)
      return;
   rdvd_demux_reset(&d->demux);
   rmpeg1_video_reset(d->video);
   rac3_decoder_reset(d->audio);
   rdvd_ac3_reset(&d->ac3);
#ifdef HAVE_RDTS_DECODER
   if (d->dts_decoder)
      rdts_decoder_reset(d->dts_decoder);
   rdvd_dts_reset(&d->dts);
#endif
   rdvd_lpcm_reset(&d->lpcm);
   d->video_data = NULL;
   d->video_left = 0;
   d->video_tag_pending = d->video_written = d->video_terminal_drained = false;
   d->audio_pts = RMPEG1_PS_NO_PTS;
   d->audio_remainder = 0;
   d->anchor_pending = false;
   d->unsupported = false;
   d->audio_kind = 0;
   d->pending = RDVD_PENDING_NONE;
   d->drained = true;
   d->eof = d->flushed = d->failed = d->encrypted = false;
}

rdvd_decoder_t *rdvd_decoder_new(unsigned video_index, unsigned audio_index)
{
   rdvd_decoder_t *d;
   if (video_index > 15 || audio_index > 7)
      return NULL;
   d = (rdvd_decoder_t *)calloc(1, sizeof(*d));
   if (!d)
      return NULL;
   d->ps = rmpeg1_ps_init(0);
   d->video = rmpeg1_video_init();
   d->audio = rac3_decoder_new();
#ifdef HAVE_RDTS_DECODER
   d->dts_decoder = rdts_decoder_new();
#endif
   if (!d->ps || !d->video || !d->audio || !rdvd_demux_init(&d->demux, d->ps) ||
       !rdvd_ac3_init(&d->ac3, audio_index, d->assembly, sizeof(d->assembly)) ||
       !rdvd_lpcm_init(&d->lpcm, audio_index)
#ifdef HAVE_RDTS_DECODER
       || !d->dts_decoder
       || !rdvd_dts_init(&d->dts, audio_index, d->assembly, sizeof(d->assembly))
#endif
       )
   {
      rdvd_decoder_free(d);
      return NULL;
   }
   d->video_index = video_index;
   d->audio_index = audio_index;
   rdvd_decoder_reset(d);
   return d;
}

bool rdvd_decoder_feed(rdvd_decoder_t *d, const uint8_t *data, size_t size)
{
   if (!d || d->eof || d->failed || (!data && size))
      return false;
   if (!size)
      return true;
   if (!d->drained || !rdvd_demux_feed(&d->demux, data, size))
      return false;
   d->drained = false;
   return true;
}
bool rdvd_decoder_select_audio(rdvd_decoder_t *d, enum rdvd_packet_kind kind,
                               unsigned index)
{
   if (!d || index > 7 ||
       (kind != RDVD_PACKET_NONE && kind != RDVD_PACKET_AC3 &&
        kind != RDVD_PACKET_LPCM
#ifdef HAVE_RDTS_DECODER
        && kind != RDVD_PACKET_DTS
#endif
        ))
      return false;
   rdvd_decoder_reset(d);
   return rdvd_decoder_audio_stream(d, kind, index);
}
bool rdvd_decoder_audio_stream(rdvd_decoder_t *d, enum rdvd_packet_kind kind,
                               unsigned index)
{
   if (!d || d->failed || index > 7 ||
       (kind != RDVD_PACKET_NONE && kind != RDVD_PACKET_AC3 &&
        kind != RDVD_PACKET_LPCM
#ifdef HAVE_RDTS_DECODER
        && kind != RDVD_PACKET_DTS
#endif
        ))
      return false;
   rac3_decoder_reset(d->audio);
   rdvd_ac3_reset(&d->ac3);
#ifdef HAVE_RDTS_DECODER
   if (d->dts_decoder)
      rdts_decoder_reset(d->dts_decoder);
   rdvd_dts_reset(&d->dts);
#endif
   rdvd_lpcm_reset(&d->lpcm);
   if (d->pending == RDVD_PENDING_AC3 || d->pending == RDVD_PENDING_LPCM ||
       d->pending == RDVD_PENDING_DTS)
      d->pending = RDVD_PENDING_NONE;
   d->audio_pts = RMPEG1_PS_NO_PTS;
   d->audio_remainder = 0;
   d->anchor_pending = false;
   d->unsupported = false;
   d->audio_kind = 0;
   d->audio_selected = true;
   d->selected_kind = kind;
   d->audio_index = d->ac3.index = d->lpcm.index = index;
#ifdef HAVE_RDTS_DECODER
   d->dts.index = index;
#endif
   return true;
}
bool rdvd_decoder_select_subpicture(rdvd_decoder_t *d, unsigned index,
                                    bool enabled)
{
   if (!d || index > 31)
      return false;
   d->subpicture_index = index;
   d->subpicture_enabled = enabled;
   return true;
}

void rdvd_decoder_flush(rdvd_decoder_t *d)
{
   if (d)
      d->eof = true;
}

static enum rdvd_decode_result rdvd_decoded_video(rdvd_decoder_t *d,
                                                  rdvd_decoded_t *out)
{
   out->pts = out->video.tag;
   rmpeg1_video_framerate(d->video, &out->rate_num, &out->rate_den);
   out->aspect_code = rmpeg1_video_aspect_code(d->video);
   return RDVD_DECODE_VIDEO;
}

static enum rdvd_decode_result rdvd_decoded_audio(rdvd_decoder_t *d,
                                                  rdvd_decoded_t *out)
{
   out->pcm = d->pcm;
   out->pts = d->audio_pts;
   if (d->audio_pts != RMPEG1_PS_NO_PTS)
   {
      uint64_t ticks = d->audio_remainder + (uint64_t)out->frames * 90000;
      d->audio_pts = (d->audio_pts + ticks / out->sample_rate) &
                     (((uint64_t)0x1fffffffu << 4) | 15u);
      d->audio_remainder = ticks % out->sample_rate;
   }
   return RDVD_DECODE_AUDIO;
}

static void rdvd_audio_anchor(rdvd_decoder_t *d, size_t used)
{
   if (d->anchor_pending && !d->anchor_bytes && !used)
   {
      d->audio_pts = d->anchor_pts;
      d->audio_remainder = 0;
      d->anchor_pending = false;
   }
}

static bool rdvd_audio_advance(rdvd_decoder_t *d, size_t consumed)
{
   if (!d->anchor_pending)
      return true;
   if (consumed > d->anchor_bytes)
      return false;
   d->anchor_bytes -= consumed;
   return true;
}

enum rdvd_decode_result rdvd_decoder_poll(rdvd_decoder_t *d,
                                          rdvd_decoded_t *out, bool want_video)
{
   rdvd_demux_packet_t packet;
   if (!out)
      return RDVD_DECODE_ERROR;
   memset(out, 0, sizeof(*out));
   out->pts = RMPEG1_PS_NO_PTS;
   if (!d || d->failed)
      return d && d->encrypted     ? RDVD_DECODE_ENCRYPTED
             : d && d->unsupported ? RDVD_DECODE_UNSUPPORTED
                                   : RDVD_DECODE_ERROR;
   for (;;)
   {
      if (want_video)
      {
         if (rmpeg1_video_decode(d->video, &out->video))
            return rdvd_decoded_video(d, out);
         if (d->flushed)
            d->video_terminal_drained = true;
      }
      if (d->pending == RDVD_PENDING_VIDEO)
      {
         if (d->video_tag_pending)
         {
            if (!rmpeg1_video_try_set_tag(d->video, d->video_tag))
            {
               if (want_video)
                  goto error;
               return RDVD_DECODE_NEED_VIDEO;
            }
            d->video_tag_pending = false;
         }
         if (d->video_left)
         {
            size_t n =
                rmpeg1_video_write(d->video, d->video_data, d->video_left);
            if (!n)
            {
               if (want_video)
                  goto error;
               return RDVD_DECODE_NEED_VIDEO;
            }
            d->video_data += n;
            d->video_left -= n;
            d->video_written = true;
            continue;
         }
         d->pending = RDVD_PENDING_NONE;
      }
      if (d->pending == RDVD_PENDING_AC3)
      {
         rdvd_ac3_frame_t frame;
         enum rdvd_ac3_result status;
         size_t before = d->ac3.remaining;
         rdvd_audio_anchor(d, d->ac3.used);
         status = rdvd_ac3_next(&d->ac3, &frame);
         if (status == RDVD_AC3_ERROR)
            goto error;
         if (!rdvd_audio_advance(d, before - d->ac3.remaining))
            goto error;
         if (status == RDVD_AC3_FRAME)
         {
            rac3_frame_info_t info;
            out->frames = rac3_decode_frame(d->audio, frame.data, frame.size,
                                            d->pcm, &info);
            if (!out->frames)
               goto error;
            out->sample_rate = info.sample_rate;
            out->channels = info.channels;
            out->layout = info.layout;
            return rdvd_decoded_audio(d, out);
         }
         d->pending = RDVD_PENDING_NONE;
      }
#ifdef HAVE_RDTS_DECODER
      if (d->pending == RDVD_PENDING_DTS)
      {
         rdvd_dts_frame_t frame;
         enum rdvd_dts_result status;
         size_t before = d->dts.remaining;
         rdvd_audio_anchor(d, d->dts.used);
         status = rdvd_dts_next(&d->dts, &frame);
         if (status == RDVD_DTS_ERROR)
            goto error;
         if (!rdvd_audio_advance(d, before - d->dts.remaining))
            goto error;
         if (status == RDVD_DTS_FRAME)
         {
            rdts_frame_info_t info;
            out->frames = rdts_decode_frame(d->dts_decoder, frame.data, frame.size,
                                            d->pcm, &info);
            if (!out->frames)
               goto error;
            out->sample_rate = info.sample_rate;
            out->channels = info.channels;
            out->layout = info.layout;
            return rdvd_decoded_audio(d, out);
         }
         d->pending = RDVD_PENDING_NONE;
      }
#endif
      if (d->pending == RDVD_PENDING_LPCM)
      {
         rdvd_lpcm_block_t block;
         enum rdvd_lpcm_result status;
         size_t before = d->lpcm.remaining, limit = 1536;
         rdvd_audio_anchor(d, d->lpcm.used);
         if (d->anchor_pending && d->anchor_bytes && !d->lpcm.used)
         {
            size_t frames =
                d->anchor_bytes / d->lpcm.block_bytes * d->lpcm.block_frames;
            if (frames < limit)
               limit = frames;
         }
         status = rdvd_lpcm_next(&d->lpcm, limit, &block);
         if (status == RDVD_LPCM_ERROR)
            goto error;
         if (!rdvd_audio_advance(d, before - d->lpcm.remaining))
            goto error;
         if (status == RDVD_LPCM_BLOCK)
         {
            out->frames = rlpcm_decode_f32(&block.format, block.data,
                                           block.size, d->pcm, block.frames);
            if (out->frames != block.frames)
               goto error;
            out->sample_rate = block.format.sample_rate;
            out->channels = block.format.channels;
            out->layout = block.format.layout;
            return rdvd_decoded_audio(d, out);
         }
         d->pending = RDVD_PENDING_NONE;
      }
      if (!rdvd_demux_next(&d->demux, &packet))
      {
         d->drained = true;
         if (!d->eof)
            return RDVD_DECODE_MORE;
         if (d->unsupported && !d->audio_kind)
            goto error;
         if (d->ac3.used || d->lpcm.used
#ifdef HAVE_RDTS_DECODER
             || d->dts.used
#endif
             )
            goto error;
         if (!d->flushed)
         {
            rmpeg1_video_flush(d->video);
            d->flushed = true;
         }
         if (!want_video)
            return d->video_written && !d->video_terminal_drained
                       ? RDVD_DECODE_NEED_VIDEO
                       : RDVD_DECODE_END;
         if (rmpeg1_video_decode(d->video, &out->video))
            return rdvd_decoded_video(d, out);
         d->video_terminal_drained = true;
         return RDVD_DECODE_END;
      }
      if (packet.pes.scrambling)
      {
         d->encrypted = true;
         goto error;
      }
      if (!d->audio_selected && !d->audio_kind &&
          ((packet.pes.type == RMPEG1_PS_AUDIO &&
            packet.pes.index == d->audio_index)
#ifndef HAVE_RDTS_DECODER
           || (packet.dvd_valid && packet.dvd.kind == RDVD_PACKET_DTS &&
            packet.dvd.index == d->audio_index)
#endif
            ))
      {
         d->unsupported = true;
      }
      if (packet.pes.type == RMPEG1_PS_VIDEO &&
          packet.pes.index == d->video_index)
      {
         d->video_tag = packet.pes.pts;
         d->video_tag_pending = true;
         d->video_data = packet.pes.data;
         d->video_left = packet.pes.size;
         d->pending = RDVD_PENDING_VIDEO;
      }
      else if (packet.dvd_valid && packet.dvd.index == d->audio_index &&
               (!d->audio_selected || packet.dvd.kind == d->selected_kind) &&
               (packet.dvd.kind == RDVD_PACKET_AC3 ||
                packet.dvd.kind == RDVD_PACKET_LPCM
#ifdef HAVE_RDTS_DECODER
                || packet.dvd.kind == RDVD_PACKET_DTS
#endif
                ) &&
               (!d->audio_kind || d->audio_kind == (unsigned)packet.dvd.kind))
      {
         if (!d->audio_kind)
         {
            d->audio_kind = packet.dvd.kind;
            d->unsupported = false;
         }
         d->anchor_pending = false;
         if (packet.pes.pts != RMPEG1_PS_NO_PTS && packet.dvd.first_access_unit)
         {
            unsigned origin = packet.dvd.kind == RDVD_PACKET_LPCM ? 4 : 1;
            bool synchronized = packet.dvd.kind == RDVD_PACKET_AC3
                                    ? d->ac3.synchronized
                                    : d->lpcm.synchronized;
#ifdef HAVE_RDTS_DECODER
            if (packet.dvd.kind == RDVD_PACKET_DTS)
               synchronized = d->dts.synchronized;
#endif
            if (packet.dvd.first_access_unit < origin)
               goto error;
            d->anchor_bytes = packet.dvd.first_access_unit - origin;
            if (d->anchor_bytes > packet.dvd.size)
               goto error;
            if (!synchronized)
               d->anchor_bytes = 0;
            d->anchor_pts = packet.pes.pts;
            d->anchor_pending = true;
            /* Some muxers timestamp the continuation of a packed 20/24-bit
             * group. It cannot be split at that byte; keep the sample clock
             * until an anchor falls on a complete group boundary. */
            if (packet.dvd.kind == RDVD_PACKET_LPCM && synchronized &&
                (d->lpcm.used + d->anchor_bytes) % d->lpcm.block_bytes)
               d->anchor_pending = false;
         }
         if (packet.dvd.kind == RDVD_PACKET_AC3)
         {
            if (!rdvd_ac3_feed(&d->ac3, &packet.dvd))
               goto error;
            d->pending = RDVD_PENDING_AC3;
         }
#ifdef HAVE_RDTS_DECODER
         else if (packet.dvd.kind == RDVD_PACKET_DTS)
         {
            if (!rdvd_dts_feed(&d->dts, &packet.dvd))
               goto error;
            d->pending = RDVD_PENDING_DTS;
         }
#endif
         else
         {
            if (!rdvd_lpcm_feed(&d->lpcm, &packet.dvd))
               goto error;
            d->pending = RDVD_PENDING_LPCM;
         }
      }
      else if (packet.dvd_valid && (packet.dvd.kind == RDVD_PACKET_PCI ||
                                    packet.dvd.kind == RDVD_PACKET_DSI))
      {
         out->nav = packet.dvd;
         out->pts = packet.pes.pts;
         return RDVD_DECODE_NAV;
      }
      else if (packet.dvd_valid && packet.dvd.kind == RDVD_PACKET_SUBPICTURE &&
               d->subpicture_enabled && packet.dvd.index == d->subpicture_index)
      {
         out->subpicture = packet.dvd;
         out->pts = packet.pes.pts;
         return RDVD_DECODE_SUBPICTURE;
      }
   }
error:
   d->failed = true;
   memset(out, 0, sizeof(*out));
   out->pts = RMPEG1_PS_NO_PTS;
   return d->encrypted     ? RDVD_DECODE_ENCRYPTED
          : d->unsupported ? RDVD_DECODE_UNSUPPORTED
                           : RDVD_DECODE_ERROR;
}

enum rdvd_decode_result rdvd_decoder_next(rdvd_decoder_t *d,
                                          rdvd_decoded_t *out)
{
   return rdvd_decoder_poll(d, out, true);
}
