/* Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT */
/*
 * What it implements: bounded verification of a candidate CSS title key
 * using decrypted sectors and MPEG video reconstruction.
 *
 * What it does not implement: key discovery, drive authentication or general
 * playback; reads and cancellation come from the caller.
 */
#include <stdlib.h>
#ifdef RDVD_CSS_DISC_TEST_TRACE
#include <stdio.h>
#endif
#include <string.h>
#include <formats/rdvd_keycheck.h>
#include <formats/rdvd_css.h>
#include <formats/rmpeg1_ps.h>
#include <formats/rmpeg1_video.h>

struct rdvd_keycheck
{
   rmpeg1_ps_t *ps;
   rmpeg1_video_t *video;
   uint8_t sector[2048];
   uint32_t errors, skipped, complete_i;
};

rdvd_keycheck_t *rdvd_keycheck_new(void)
{
   rdvd_keycheck_t *c = (rdvd_keycheck_t*)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->ps = rmpeg1_ps_init(0);
   c->video = rmpeg1_video_init();
   if (!c->ps || !c->video)
   {
      rdvd_keycheck_free(c);
      return NULL;
   }
   return c;
}

void rdvd_keycheck_free(rdvd_keycheck_t *c)
{
   if (!c)
      return;
   rmpeg1_ps_free(c->ps);
   rmpeg1_video_free(c->video);
   memset(c, 0, sizeof(*c));
   free(c);
}

void rdvd_keycheck_reset(rdvd_keycheck_t *c)
{
   if (!c)
      return;
   rmpeg1_ps_reset(c->ps);
   rmpeg1_video_reset(c->video);
   memset(c->sector, 0, sizeof(c->sector));
   c->errors = rmpeg1_video_errors(c->video);
   c->skipped = rmpeg1_video_skipped(c->video);
   c->complete_i = rmpeg1_video_protected_i(c->video);
}

static bool rdvd_keycheck_geometry(rmpeg1_video_t *v)
{
   unsigned w = rmpeg1_video_width(v);
   unsigned h = rmpeg1_video_height(v);
   unsigned n, d;
   rmpeg1_video_framerate(v, &n, &d);
   if (!(w == 720 || w == 704 || w == 352))
      return false;
   if (n == 25 && d == 1)
      return h == 576 || (w == 352 && h == 288);
   if (n == 30000 && d == 1001)
      return h == 480 || (w == 352 && h == 240);
   /* Film-rate MPEG-2 with DVD repeat-first-field signalling. */
   if (n == 24000 && d == 1001)
      return h == 480;
   return false;
}

static bool rdvd_keycheck_drain(rdvd_keycheck_t *c)
{
   rmpeg1_video_frame_t frame;
   while (rmpeg1_video_decode(c->video, &frame))
      if (!rdvd_keycheck_geometry(c->video))
         return false;
   return rmpeg1_video_errors(c->video) == c->errors
         && rmpeg1_video_skipped(c->video) == c->skipped;
}

enum rdvd_keycheck_result rdvd_keycheck_verify(rdvd_keycheck_t *c,
      rdvd_keycheck_read_t read, void *opaque, const uint8_t key[5],
      uint32_t first, unsigned count, rdvd_keycheck_cancel_t cancel,
      void *cancel_opaque)
{
   unsigned i;
   bool encrypted_video = false;
   bool sequence = false;
   uint32_t prefix = 0xffffffffU;
   uint64_t es_at = 0;
#ifdef RDVD_CSS_DISC_TEST_TRACE
   uint32_t complete_before;
#endif
   enum rdvd_keycheck_result result = RDVD_KEYCHECK_INVALID;
   if (!c || !read || !key || !count || count > 256
         || first > UINT32_MAX - (count - 1))
      return result;
   rdvd_keycheck_reset(c);
#ifdef RDVD_CSS_DISC_TEST_TRACE
   complete_before = rmpeg1_video_complete_i(c->video);
#endif
   for (i = 0; i < count; i++)
   {
      bool encrypted;
      rmpeg1_ps_packet_t packet;
      if (cancel && cancel(cancel_opaque))
      {
         result = RDVD_KEYCHECK_CANCELLED;
         goto done;
      }
      if (!read(opaque, first + i, c->sector))
      {
         result = RDVD_KEYCHECK_IO;
         goto done;
      }
      encrypted = rdvd_css_sector_encrypted(c->sector);
      if (encrypted)
      {
         if (c->sector[17] >= 0xe0 && c->sector[17] <= 0xef)
            encrypted_video = true;
         if (!rdvd_css_unscramble(c->sector, key))
            goto done;
      }
      if (rmpeg1_ps_write(c->ps, c->sector, sizeof(c->sector))
            != sizeof(c->sector))
         goto done;
      while (rmpeg1_ps_next(c->ps, &packet))
      {
         size_t at = 0;
         if (cancel && cancel(cancel_opaque))
         {
            result = RDVD_KEYCHECK_CANCELLED;
            goto done;
         }
         if (packet.scrambling)
            goto done;
         if (packet.type != RMPEG1_PS_VIDEO)
            continue;
         if (packet.index)
            goto done;
         if (encrypted)
         {
            size_t skip;
            /* Standard DVD CSS PES layout: bytes128 onward are protected,
             * but the clear PES header and any preceding ES are not proof. */
            size_t pes = ((size_t)c->sector[18] << 8) | c->sector[19];
            if (c->sector[17] != packet.stream_id || pes < 3U + c->sector[22]
                  || pes > 2028 || packet.size != pes - 3U - c->sector[22])
               goto done;
            skip = 23U + c->sector[22];
            skip = skip < 128 ? 128 - skip : 0;
            if (skip < packet.size && !rmpeg1_video_protect(c->video,
                     es_at + skip, es_at + packet.size))
               goto done;
         }
         es_at += packet.size;
         while (at < packet.size)
         {
            size_t end = at;
            /* Stop at the real following picture prefix, before its header
             * can skip an open-GOP B picture needing an earlier reference.
             * Prefix state spans PES packets; no sentinel bytes are made. */
            do
            {
               prefix = (prefix << 8) | packet.data[end++];
               if (prefix == 0x000001b3U)
                  sequence = true;
            } while (end < packet.size && prefix != 0x00000100U);
            while (at < end)
            {
               size_t took = rmpeg1_video_write(c->video,
                     packet.data + at, end - at);
               at += took;
               if (!rdvd_keycheck_drain(c) || (!took && at < end))
                  goto done;
               if (encrypted_video && sequence
                     && !rmpeg1_ps_resyncs(c->ps)
                     && rdvd_keycheck_geometry(c->video)
                     && rmpeg1_video_protected_i(c->video) != c->complete_i)
               {
                  result = RDVD_KEYCHECK_VALID;
                  goto done;
               }
            }
         }
      }
      /* DVD packs begin on sector boundaries. Resynchronisation indicates
       * damaged PES lengths/start codes, rather than a key proof. */
      if (rmpeg1_ps_resyncs(c->ps))
         goto done;
   }

done:
#ifdef RDVD_CSS_DISC_TEST_TRACE
   if (result == RDVD_KEYCHECK_INVALID)
      fprintf(stderr, "CSS keycheck INVALID LBA %lu count %u read %u seq %u "
            "geometry %ux%u legal %u errors %lu skipped %lu I %lu protectedI %lu "
            "cipherVideo %u\n", (unsigned long)first, count, i < count ? i + 1 : i,
            sequence ? 1U : 0U, rmpeg1_video_width(c->video),
            rmpeg1_video_height(c->video), rdvd_keycheck_geometry(c->video) ? 1U : 0U,
            (unsigned long)(rmpeg1_video_errors(c->video) - c->errors),
            (unsigned long)(rmpeg1_video_skipped(c->video) - c->skipped),
            (unsigned long)(rmpeg1_video_complete_i(c->video) - complete_before),
            (unsigned long)(rmpeg1_video_protected_i(c->video) - c->complete_i),
            encrypted_video ? 1U : 0U);
#endif
   /* Drop input/parser state; reusable private plane allocations remain. */
   rdvd_keycheck_reset(c);
   return result;
}
