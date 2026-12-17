/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rpng_apng.c).
 * ---------------------------------------------------------------------------------------
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* APNG (Animated PNG) streaming decoder.
 *
 * A companion to rpng.c that reads an animated PNG's control chunks
 * (acTL / fcTL / fdAT) and emits composited RGBA frames one at a time,
 * mirroring the rwebp_anim_stream / video-stream contract so the shared
 * image_transfer animation surface can drive it.  Memory use is
 * independent of the frame count: a single persistent canvas is kept
 * and each frame is blended onto it. Restore-to-previous frames keep
 * one packed backup sized to the largest such rectangle encountered.
 *
 * Each APNG frame is decoded by synthesising a minimal standalone PNG -
 * the file's own IHDR (with the frame's fcTL sub-dimensions), PLTE and
 * tRNS, an empty IDAT and IEND, with the frame's IDAT/fdAT payloads
 * handed to rpng as spans where they lie in the file - and running it
 * through the ordinary rpng decode path.  That reuses all of
 * rpng's inflate/unfilter/colour handling instead of duplicating it;
 * the only APNG-specific logic here is chunk indexing and the
 * dispose/blend compositing rules from the APNG specification.
 *
 * A still (non-animated) PNG has no acTL and decodes as its single IDAT
 * image through rpng.c as before; this module is engaged only when acTL
 * is present.
 */

/*
 * What it implements: APNG frame streaming and canvas composition using
 * PNG frame decoding, blend and disposal operations.
 *
 * What it does not implement: APNG encoding or MNG/JNG playback.
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <retro_inline.h>
#include <boolean.h>
#include <formats/image.h>
#include <formats/rpng.h>
#include <formats/image_cms.h>

#include "rpng_internal.h"

/* APNG dispose_op / blend_op (from the spec). */
enum apng_dispose
{
   APNG_DISPOSE_NONE       = 0,  /* leave the frame region as-is       */
   APNG_DISPOSE_BACKGROUND = 1,  /* clear the frame region to 0        */
   APNG_DISPOSE_PREVIOUS   = 2   /* restore the region to pre-frame    */
};

enum apng_blend
{
   APNG_BLEND_SOURCE = 0,        /* overwrite the region               */
   APNG_BLEND_OVER   = 1         /* alpha-composite onto the region    */
};

/* One animation frame: its fcTL geometry/timing plus the byte range of
 * its data chunks (IDAT for the default image when it is also the first
 * frame, otherwise fdAT).  data_off/data_len describe the concatenated
 * *payloads* to re-tag as a single IDAT stream. */
struct apng_frame
{
   uint32_t width, height;   /* fcTL frame dimensions           */
   uint32_t x_off, y_off;    /* fcTL frame position on canvas   */
   uint16_t delay_num;       /* fcTL delay numerator            */
   uint16_t delay_den;       /* fcTL delay denominator (0 => 100) */
   uint8_t  dispose;         /* enum apng_dispose               */
   uint8_t  blend;           /* enum apng_blend                 */
   /* Each frame may carry several IDAT/fdAT chunks; store their
    * individual (payload offset, payload length) so the synthesised
    * PNG concatenates exactly the compressed bytes with no chunk
    * framing or fdAT sequence numbers. */
   struct rpng_ext_span *parts;
   int      num_parts;
   /* Byte span of the frame's data chunks, first chunk header to the
    * last chunk's CRC end: what must be resident to decode it. */
   size_t   data_start, data_end;
};

struct rpng_apng_stream
{
   const uint8_t *buf;       /* borrowed; must outlive the stream */
   size_t         len;

   /* Bytes 8..(ihdr_end): the file signature and IHDR chunk, copied
    * verbatim into each synthesised per-frame PNG (with the width/height
    * fields overwritten to the frame's sub-dimensions). */
   const uint8_t *ihdr;      /* points at the IHDR length field   */
   size_t         ihdr_total; /* signature(8) + IHDR chunk bytes  */

   /* PLTE/tRNS, if present, must be replayed into every frame PNG for
    * palette images; store their full-chunk byte ranges. */
   size_t         plte_off, plte_len;   /* 0 len => absent */
   size_t         trns_off, trns_len;
   /* The file's colour space to sRGB, made once from its own chunks
    * and lent to every frame's decode; NULL: nothing to change */
   image_cms_t   *cms;

   struct apng_frame *frames;
   int       num_frames;
   int       loop_count;     /* acTL num_plays; 0 = infinite       */
   int       canvas_w, canvas_h;

   int       cursor;         /* next frame index to emit           */
   int       emitted;        /* frames emitted since open/rewind   */

   uint32_t *canvas;         /* persistent RGBA canvas             */
   uint32_t *out;            /* caller-owned independent frame     */
   size_t    out_stride;     /* caller's row stride, in pixels     */
   /* Lazy disposal: remember the previous frame's rectangle and its
    * dispose op so the region can be cleared/restored when the next
    * frame is prepared, without a second full canvas except when
    * DISPOSE_PREVIOUS demands it. */
   size_t    prev_capacity;  /* pixels in prev_save                */
   uint32_t *prev_save;      /* saved region for DISPOSE_PREVIOUS  */
   /* Cache global chunks once. Only frame dimensions change. */
   uint8_t  *synth;
   size_t    synth_cap;
   /* The decoder's buffers - inflate ring, scanlines, Adam7 pass, the
    * frame's pixels - handed back after each frame for the next to
    * take, so a playing animation stops allocating once every size it
    * needs has been seen. */
   struct rpng_pool pool;

   /* Progressive indexing over a still-arriving buffer.  avail is the
    * resident byte count (== len once the read completes); scan_pos is
    * where the chunk walk stopped, so raising avail resumes from there
    * instead of re-walking. Data headers can describe spans extending
    * beyond avail. Only the resident part is fed to the inflater. */
   size_t    avail;
   size_t    scan_pos;
   int       indexed;      /* frames with data headers               */
   int       scan_frame;   /* fcTL index the walk is currently on;
                              persisted because the walk can stop
                              between a frame's fcTL and its data     */
   int       index_done;
   bool      failed, waiting;
   rpng_t   *pending;
   void     *pixels;
   int       part, pending_argb;
   size_t    pos, consumed;
   int       prev_x, prev_y, prev_w, prev_h;
   uint8_t   prev_dispose;
   int       have_prev;

   int       emit_argb;      /* 0 = R,G,B,A memory order; 1 = ARGB */
   int       independent;    /* 0 unknown, 1 independent, -1 dependent */
};

static INLINE uint32_t apng_be32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}
static INLINE uint16_t apng_be16(const uint8_t *p)
{
   return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static INLINE void apng_wr32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static uint8_t *apng_build_frame_png(rpng_apng_stream_t *s,
      const struct apng_frame *f);

static void apng_cancel(rpng_apng_stream_t *s)
{
   if (s->pending)
      rpng_free(s->pending);
   free(s->pixels);
   s->pending = NULL;
   s->pixels  = NULL;
   s->waiting = false;
   s->part    = 0;
   s->pos     = 0;
}

void rpng_apng_stream_close(rpng_apng_stream_t *s)
{
   int i;
   if (!s)
      return;
   apng_cancel(s);
   if (s->frames)
   {
      for (i = 0; i < s->num_frames; i++)
         free(s->frames[i].parts);
      free(s->frames);
   }
   free(s->canvas);
   free(s->prev_save);
   free(s->synth);
   image_cms_free(s->cms);
   rpng_pool_release(&s->pool);
   free(s);
}

/* Detect whether a buffer is an APNG (has an acTL chunk before the
 * first IDAT).  Cheap scan, no allocation - lets the caller pick the
 * animation path only for real APNGs and fall back to the still
 * decoder otherwise.
 *
 * 'need_more' (may be NULL) distinguishes a conclusive "no" from "the
 * answer is not in these bytes yet": a caller probing a short header
 * prefix sets it and reads further only when it is set, instead of
 * mistaking a truncated prefix for a still PNG. */
bool rpng_is_apng_ex(const uint8_t *buf, size_t len, int *need_more)
{
   size_t p = 8;
   if (need_more)
      *need_more = 0;
   if (!buf || len < 8)
   {
      if (need_more && len < 8)
         *need_more = 1;
      return false;
   }
   if (memcmp(buf, png_magic, 8) != 0)
      return false;   /* not a PNG at all: conclusive */
   for (;;)
   {
      uint32_t clen;
      const uint8_t *typ;
      if (p + 8 > len)
      {
         if (need_more)
            *need_more = 1;   /* chunk header not resident */
         return false;
      }
      clen = apng_be32(buf + p);
      typ  = buf + p + 4;
      if (!memcmp(typ, "acTL", 4))
         return true;
      if (!memcmp(typ, "IDAT", 4))
         return false;   /* acTL must precede IDAT: conclusive "no" */
      if (!memcmp(typ, "IEND", 4))
         return false;   /* end of file, no acTL: conclusive */
      /* Skip this chunk; if it runs past the resident bytes the answer
       * is still ahead. */
      if (clen > len - p - 8)
      {
         if (need_more)
            *need_more = 1;
         return false;
      }
      p += (size_t)clen + 12;
   }
}

bool rpng_is_apng(const uint8_t *buf, size_t len)
{
   return rpng_is_apng_ex(buf, len, NULL);
}

/* acTL and fcTL are ignored by the still decoder but have payloads
 * the animation index needs. fdAT and IDAT are indexed by offset. */
static bool apng_header_only(const uint8_t *chunk)
{
   const uint8_t *type = chunk + 4;
   return !memcmp(type, "IDAT", 4) || (rpng_chunk_ignored(chunk)
         && memcmp(type, "acTL", 4) && memcmp(type, "fcTL", 4));
}

/* Index the file: capture IHDR, optional PLTE/tRNS, acTL, and every
 * fcTL and its following IDAT/fdAT run.  Returns false on malformed or
 * non-APNG input. */
/* Walk chunks from the last stop up to the resident frontier, filling
 * in whatever frames have arrived.  Called once for a whole-buffer open
 * and again from rpng_apng_stream_set_avail as the read progresses.
 * Returns false only on malformed input - an incomplete index is not an
 * error, it just leaves s->indexed short of s->num_frames. */
static bool apng_index(rpng_apng_stream_t *s)
{
   size_t p = s->scan_pos ? s->scan_pos : 8;
   int cur_frame = s->scan_pos ? s->scan_frame : -1;
   int frame_cap = s->num_frames;
   uint32_t ihdr_w = (uint32_t)s->canvas_w;
   uint32_t ihdr_h = (uint32_t)s->canvas_h;

   if (s->index_done)
      return true;
   if (s->len < 8 || (!s->scan_pos && memcmp(s->buf, png_magic, 8)))
      return false;

   while (p <= s->avail && s->avail - p >= 12)
   {
      uint32_t clen = apng_be32(s->buf + p);
      const uint8_t *typ = s->buf + p + 4;
      const uint8_t *pay = s->buf + p + 8;
      size_t chunk_total;

      /* Not all here yet: stop and resume when more arrives.  Only a
       * chunk that cannot fit even in the complete file is malformed. */
      if (clen > s->len - p - 12)
         return false;
      chunk_total = (size_t)clen + 12;
      if (p + chunk_total > s->avail && !apng_header_only(s->buf + p))
         break;

      if (!memcmp(typ, "IHDR", 4))
      {
         /* Keep the canvas fixed for all subsequent frame bounds checks. */
         if (clen != 13 || s->ihdr || p != 8)
            return false;
         s->ihdr       = s->buf + p;      /* at the length field */
         s->ihdr_total = 8 + chunk_total; /* signature + IHDR    */
         ihdr_w        = apng_be32(pay + 0);
         ihdr_h        = apng_be32(pay + 4);
         /* Cap the canvas the same way rpng caps a still image
          * (0x4000 per side).  These are attacker-controlled 32-bit
          * fields and the canvas is allocated from them, so without a
          * cap a malformed file asks for tens of gigabytes; the
          * multiply below would also overflow size_t on 32-bit. */
         if (   ihdr_w == 0 || ihdr_h == 0
             || ihdr_w > 0x4000u || ihdr_h > 0x4000u)
            return false;
         s->canvas_w   = (int)ihdr_w;
         s->canvas_h   = (int)ihdr_h;
      }
      else if (!memcmp(typ, "PLTE", 4))
      {
         s->plte_off = p;
         s->plte_len = chunk_total;
      }
      else if (!memcmp(typ, "tRNS", 4))
      {
         s->trns_off = p;
         s->trns_len = chunk_total;
      }
      else if (!memcmp(typ, "acTL", 4))
      {
         if (clen != 8 || !s->ihdr || s->frames)
            return false;
         s->num_frames = (int)apng_be32(pay + 0);
         s->loop_count = (int)apng_be32(pay + 4);
         if (s->num_frames <= 0 || s->num_frames > 100000)
            return false;
         s->frames = (struct apng_frame*)calloc(
               (size_t)s->num_frames, sizeof(*s->frames));
         if (!s->frames)
            return false;
         frame_cap = s->num_frames;
      }
      else if (!memcmp(typ, "fcTL", 4))
      {
         struct apng_frame *f;
         if (clen != 26 || !s->frames)
            return false;
         cur_frame++;
         if (cur_frame >= frame_cap)
            return false;   /* more fcTL than acTL declared */
         f = &s->frames[cur_frame];
         f->width     = apng_be32(pay + 4);
         f->height    = apng_be32(pay + 8);
         f->x_off     = apng_be32(pay + 12);
         f->y_off     = apng_be32(pay + 16);
         f->delay_num = apng_be16(pay + 20);
         f->delay_den = apng_be16(pay + 22);
         f->dispose   = pay[24];
         f->blend     = pay[25];
         /* Compare against the remaining canvas space to avoid
          * overflowing when adding a frame offset and dimension. */
         if (f->width == 0 || f->height == 0
               || f->width > ihdr_w || f->height > ihdr_h
               || f->x_off > ihdr_w - f->width
               || f->y_off > ihdr_h - f->height)
            return false;
      }
      else if (!memcmp(typ, "IDAT", 4))
      {
         /* The default image.  It belongs to frame 0 only when a fcTL
          * precedes it (APNG allows an IDAT that is NOT part of the
          * animation, in which case frame 0's data is the first fdAT).
          * If cur_frame == 0 here, this IDAT is frame 0's data. */
         if (cur_frame == 0)
         {
            struct apng_frame *f = &s->frames[0];
            struct rpng_ext_span *np = (struct rpng_ext_span*)realloc(f->parts,
                  sizeof(*f->parts) * (size_t)(f->num_parts + 1));
            if (!np)
               return false;
            f->parts = np;
            f->parts[f->num_parts].off = (size_t)(pay - s->buf);
            f->parts[f->num_parts].len = clen;
            if (f->num_parts == 0)
               f->data_start = p;
            f->data_end = p + chunk_total;
            f->num_parts++;
         }
         /* else: non-animated default image, skipped for animation */
      }
      else if (!memcmp(typ, "fdAT", 4))
      {
         /* fdAT: 4-byte sequence number, then IDAT-equivalent bytes. */
         struct apng_frame *f;
         if (clen < 4 || cur_frame < 0)
            return false;
         f = &s->frames[cur_frame];
         {
            struct rpng_ext_span *np = (struct rpng_ext_span*)realloc(f->parts,
                  sizeof(*f->parts) * (size_t)(f->num_parts + 1));
            if (!np)
               return false;
            f->parts = np;
            /* Skip the 4-byte sequence number; the rest is data. */
            f->parts[f->num_parts].off = (size_t)(pay - s->buf) + 4;
            f->parts[f->num_parts].len = clen - 4;
            if (f->num_parts == 0)
               f->data_start = p;
            f->data_end = p + chunk_total;
            f->num_parts++;
         }
      }
      else if (!memcmp(typ, "IEND", 4))
      {
         s->index_done = 1;
         p += chunk_total;
         break;
      }

      p += chunk_total;
      /* A frame is usable once its fcTL and at least one data chunk are
       * in; the next fcTL (or IEND) proves no more data chunks follow
       * the previous frame. */
      if (cur_frame >= 0 && s->frames && s->frames[cur_frame].num_parts > 0)
         s->indexed = cur_frame + 1;
   }
   s->scan_pos   = p;
   s->scan_frame = cur_frame;

   /* IHDR and acTL must be present to have a usable stream at all; the
    * frame index may still be partial (s->indexed < s->num_frames) when
    * the read is in flight. */
   if (!s->ihdr || !s->frames)
      return false;
   if (s->index_done && s->indexed != s->num_frames)
      return false;   /* file ended with fewer frames than acTL declared */
   if (s->index_done && !s->independent)
   {
      int i;
      s->independent = 1;
      for (i = 0; i < s->num_frames; i++)
      {
         const struct apng_frame *f = &s->frames[i];
         if (f->x_off || f->y_off || f->width != (unsigned)s->canvas_w
               || f->height != (unsigned)s->canvas_h
               || f->blend != APNG_BLEND_SOURCE
               || f->dispose == APNG_DISPOSE_PREVIOUS)
         {
            s->independent = -1;
            break;
         }
      }
   }
   return true;
}

rpng_apng_stream_t *rpng_apng_stream_open(const uint8_t *buf, size_t len)
{
   rpng_apng_stream_t *s;
   if (!rpng_is_apng(buf, len))
      return NULL;
   s = (rpng_apng_stream_t*)calloc(1, sizeof(*s));
   if (!s)
      return NULL;
   s->buf        = buf;
   s->len        = len;
   s->avail      = len;   /* whole buffer resident */
   s->loop_count = 0;
   if (!apng_index(s))
   {
      rpng_apng_stream_close(s);
      return NULL;
   }
   s->cms = rpng_cms_from_png(buf, len);
   /* Cache borrowed header and palette bytes before prefix retirement. */
   if (!apng_build_frame_png(s, s->frames))
   {
      rpng_apng_stream_close(s);
      return NULL;
   }
   return s;
}

/* Progressive open over a partially-resident buffer.  Succeeds as soon
 * as the signature, IHDR and acTL are in and at least one frame is
 * fully described; the rest of the index fills in through
 * rpng_apng_stream_set_avail as the read advances.  Returns NULL with
 * *need_more set when the header is not resident yet (retry on a larger
 * prefix), NULL with it clear when the data is not an APNG at all. */
rpng_apng_stream_t *rpng_apng_stream_open_avail(const uint8_t *buf,
      size_t len, size_t avail, int *need_more)
{
   rpng_apng_stream_t *s;
   int nm = 0;
   if (need_more)
      *need_more = 0;
   if (avail > len)
      avail = len;
   if (!rpng_is_apng_ex(buf, avail, &nm))
   {
      if (nm && need_more)
         *need_more = 1;
      return NULL;
   }
   if (!(s = (rpng_apng_stream_t*)calloc(1, sizeof(*s))))
      return NULL;
   s->buf   = buf;
   s->len   = len;
   s->avail = avail;
   if (!apng_index(s))
   {
      /* apng_index fails both for malformed input and for a prefix
       * that has not reached IHDR/acTL yet.  Only the latter is worth
       * retrying: it is distinguishable because the walk stopped short
       * of the resident frontier with the file still incomplete. */
      int retry = (avail < len);
      rpng_apng_stream_close(s);
      if (retry && need_more)
         *need_more = 1;
      return NULL;
   }
   /* Need the geometry and at least one decodable frame to start. */
   if (s->canvas_w <= 0 || s->canvas_h <= 0 || s->indexed < 1)
   {
      int retry = (avail < len);
      rpng_apng_stream_close(s);
      if (retry && need_more)
         *need_more = 1;
      return NULL;
   }
   /* Its colour chunks precede the first frame's data, here by now */
   s->cms = rpng_cms_from_png(buf, avail);
   /* Cache borrowed header and palette bytes before prefix retirement. */
   if (!apng_build_frame_png(s, s->frames))
   {
      rpng_apng_stream_close(s);
      return NULL;
   }
   return s;
}

/* Keep the headers available for the ordinary index and CMS walks.
 * Stop at the first animated data header so no unread image payload
 * is ever advertised as resident. */
rpng_apng_stream_t *rpng_apng_stream_open_window(const uint8_t *buf,
      size_t len, size_t prefix, rpng_apng_ensure_t ensure, void *user)
{
   size_t p = 8;
   bool animated = false, frame = false;
   if (!buf || !ensure || prefix < 8 || prefix > len || memcmp(buf, png_magic, 8))
      return NULL;
   while (len - p >= 12)
   {
      const uint8_t *type = buf + p + 4;
      size_t end;
      uint32_t size;
      if (p + 12 > prefix && !ensure(user, p, p + 12))
         return NULL;
      size = apng_be32(buf + p);
      if (size > len - p - 12) return NULL;
      end = p + 12 + size;
      if (!memcmp(type, "acTL", 4)) animated = true;
      if (!memcmp(type, "fcTL", 4)) frame = true;
      if (!memcmp(type, "IEND", 4)) return NULL;
      if (!memcmp(type, "IDAT", 4) || !memcmp(type, "fdAT", 4))
      {
         if (!animated) return NULL;
         if (frame)
            return rpng_apng_stream_open_avail(buf, len, p + 12, NULL);
      }
      if (end > prefix && !apng_header_only(buf + p)
            && !ensure(user, p, end))
         return NULL;
      p = end;
   }
   return NULL;
}

/* Declare how many leading bytes are readable.  An exact store, not a
 * raise: a windowing feeder takes pages back behind the decoder and
 * rewinds its window at a loop, so the bound must be allowed to fall or
 * next() would decode a frame off pages that are no longer there.  The
 * index (chunk offsets) survives a lowered bound; only decoding checks
 * against it.  A raise resumes the chunk walk so frames that have since
 * arrived become playable. */
void rpng_apng_stream_set_avail(rpng_apng_stream_t *s, size_t avail)
{
   size_t was;
   if (!s)
      return;
   if (avail > s->len)
      avail = s->len;
   was      = s->avail;
   s->avail = avail;
   if (avail > was && !s->failed && !apng_index(s))
      s->failed = true;
}

size_t rpng_apng_stream_media_floor(const rpng_apng_stream_t *s)
{
   if (!s || s->indexed < 1)
      return 0;
   return s->frames[0].data_start;
}

size_t rpng_apng_stream_consumed(const rpng_apng_stream_t *s)
{
   if (!s)
      return 0;
   if (s->pending)
      return s->consumed;
   if (s->cursor < s->indexed)
      return s->frames[s->cursor].data_start;
   if (s->index_done)
      return s->len;
   return s->scan_pos < s->avail ? s->scan_pos : s->avail;
}

/* The index can jump past an ignored body. Keep consumed bounded by
 * the readable prefix for sequential readers, but let a seekable feeder
 * go straight to the next required header or compressed slice. */
size_t rpng_apng_stream_feed_frontier(const rpng_apng_stream_t *s)
{
   if (s && !s->index_done && s->cursor >= s->indexed)
      return s->scan_pos;
   if (s && s->pending)
   {
      const struct apng_frame *f = &s->frames[s->cursor];
      if (s->part < f->num_parts)
         return f->parts[s->part].off + s->pos;
      if (!s->index_done && s->scan_frame == s->cursor)
         return s->scan_pos;
   }
   return rpng_apng_stream_consumed(s);
}

void rpng_apng_stream_next_span(const rpng_apng_stream_t *s,
      size_t *lo, size_t *hi)
{
   if (lo)
      *lo = 0;
   if (hi)
      *hi = 0;
   if (!s || s->cursor >= s->indexed)
      return;
   if (lo)
      *lo = rpng_apng_stream_consumed(s);
   if (hi)
      *hi = s->frames[s->cursor].data_end;
}

void rpng_apng_stream_get_info(const rpng_apng_stream_t *s,
      unsigned *width, unsigned *height, int *num_frames, int *loop_count)
{
   if (!s)
      return;
   if (width)      *width      = (unsigned)s->canvas_w;
   if (height)     *height     = (unsigned)s->canvas_h;
   if (num_frames) *num_frames = s->num_frames;
   if (loop_count) *loop_count = s->loop_count;
}

/* The PNG frame f decodes as, less its image data: signature, IHDR
 * (with the frame's sub-dimensions), PLTE/tRNS copied verbatim, an
 * empty IDAT and IEND.  The data itself - the frame's IDAT/fdAT
 * payloads - is handed to rpng where it lies in the file
 * (rpng_add_idat_spans), so it is never copied: this used to append
 * every frame's compressed bytes here as one IDAT.  Built in the
 * stream's reusable scratch; returns it, or NULL. */
static uint8_t *apng_build_frame_png(rpng_apng_stream_t *s,
      const struct apng_frame *f)
{
   size_t total, pos;
   uint8_t *o;

   if (s->synth)
   {
      apng_wr32(s->synth + 16, f->width);
      apng_wr32(s->synth + 20, f->height);
      return s->synth;
   }
   total  = 8;                             /* signature            */
   total += s->ihdr_total - 8;             /* IHDR chunk           */
   if (s->plte_len) total += s->plte_len;
   if (s->trns_len) total += s->trns_len;
   total += 12;                            /* empty IDAT chunk     */
   total += 12;                            /* IEND chunk           */

   if (total > s->synth_cap)
   {
      uint8_t *ns = (uint8_t*)realloc(s->synth, total);
      if (!ns)
         return NULL;
      s->synth     = ns;
      s->synth_cap = total;
   }
   o   = s->synth;
   pos = 0;

   /* signature + IHDR, then patch IHDR width/height to the frame's. */
   memcpy(o, png_magic, 8);
   pos = 8;
   memcpy(o + pos, s->ihdr, s->ihdr_total - 8);
   /* IHDR data begins at (chunk start + 8); width/height are its first
    * 8 bytes. The IHDR chunk here starts at o+8. */
   apng_wr32(o + pos + 8 + 0, f->width);
   apng_wr32(o + pos + 8 + 4, f->height);
   /* The chunk CRCs are left zero: this PNG goes to rpng and nowhere
    * else, and rpng does not check them. */
   apng_wr32(o + pos + 8 + 13, 0);
   pos += s->ihdr_total - 8;

   if (s->plte_len)
   {
      memcpy(o + pos, s->buf + s->plte_off, s->plte_len);
      pos += s->plte_len;
   }
   if (s->trns_len)
   {
      memcpy(o + pos, s->buf + s->trns_off, s->trns_len);
      pos += s->trns_len;
   }

   /* An empty IDAT, which PNG allows: it puts the image data where the
    * chunk order wants it, the payloads coming in as spans. */
   apng_wr32(o + pos, 0);
   memcpy(o + pos + 4, "IDAT", 4);
   apng_wr32(o + pos + 8, 0);
   pos += 12;

   /* IEND */
   apng_wr32(o + pos, 0);
   memcpy(o + pos + 4, "IEND", 4);
   apng_wr32(o + pos + 8, 0);
   pos += 12;

   return o;
}

static rpng_t *apng_begin(rpng_apng_stream_t *s, const struct apng_frame *f)
{
   uint8_t *png = apng_build_frame_png(s, f);
   rpng_t *r;
   if (!png)
      return NULL;
   r = rpng_alloc();
   rpng_set_pool(r, &s->pool);
   if (!r || !rpng_set_buf_ptr(r, png, s->synth_cap) || !rpng_start(r))
   {
      if (r) rpng_free(r);
      return NULL;   /* png is the stream's reusable scratch: not freed */
   }
   while (rpng_iterate_image(r)) ;
   rpng_lend_cms(r, s->cms);
   return r;
}

/* Keep the displayed canvas intact across waits, including disposal. */
static int apng_resume(rpng_apng_stream_t *s, const struct apng_frame *f,
      bool complete)
{
   if (!s->pending)
   {
      if (!(s->pending = apng_begin(s, f)))
         return IMAGE_PROCESS_ERROR;
      s->pending_argb = s->emit_argb;
      s->consumed = f->data_start;
   }
   while (s->part < f->num_parts)
   {
      const struct rpng_ext_span *span = &f->parts[s->part];
      size_t off = span->off + s->pos;
      size_t n = span->len - s->pos;
      if (n)
      {
         int ret;
         if (off >= s->avail)
            break;
         if (n > s->avail - off)
            n = s->avail - off;
         ret = rpng_process_slice(s->pending, s->buf, off, (uint32_t)n,
               false, &s->pixels, !s->pending_argb);
         if (ret != IMAGE_PROCESS_WAIT && ret != IMAGE_PROCESS_END)
            return IMAGE_PROCESS_ERROR;
         s->consumed = off + n;
         s->pos += n;
      }
      if (s->pos < span->len)
         break;
      s->part++;
      s->pos = 0;
   }
   /* A complete pixel stream can be published at the current chunk
    * boundary without waiting for the following fcTL or IEND. */
   if (!complete && s->avail >= f->data_end && s->pixels)
      return rpng_process_slice(s->pending, s->buf, 0, 0, false,
            &s->pixels, !s->pending_argb);
   if (!complete)
      return s->avail < s->len ? IMAGE_PROCESS_WAIT : IMAGE_PROCESS_ERROR;
   return rpng_process_slice(s->pending, s->buf, 0, 0, true,
         &s->pixels, !s->pending_argb);
}

/* SOURCE frames decode into their canvas rectangle; OVER needs a separate
 * sub-image because its destination pixels are inputs to compositing. */
static uint32_t *apng_decode_frame(rpng_apng_stream_t *s,
      const struct apng_frame *f, unsigned *fw, unsigned *fh)
{
   rpng_t *r = apng_begin(s, f);
   size_t png_len = s->synth_cap;
   uint32_t *data = NULL;
   int ret;
   bool direct = f->blend == APNG_BLEND_SOURCE;
   if (!r)
      return NULL;
   if (!rpng_add_idat_spans(r, s->buf, f->parts, f->num_parts))
   {
      rpng_free(r);
      return NULL;
   }
   if (direct && !rpng_set_output(r,
            s->out ? s->out
               : s->canvas + (size_t)f->y_off * s->canvas_w + f->x_off,
            s->out ? s->out_stride : (size_t)s->canvas_w))
   {
      rpng_free(r);
      return NULL;
   }
   /* Channel order: the animation contract's default (emit_argb == 0)
    * is memory R,G,B,A, which rpng produces with supports_rgba = true
    * (ABGR32 word on LE).  emit_argb == 1 wants ARGB words (BGRA
    * memory), rpng's supports_rgba = false.  So pass the inverse. */
   do { ret = rpng_process_image(r, (void**)&data, png_len,
              fw, fh, s->emit_argb ? false : true); }
   while (ret == IMAGE_PROCESS_NEXT);
   rpng_free(r);
   if (ret != IMAGE_PROCESS_END)
   {
      if (!direct)
         rpng_pool_give(&s->pool, RPNG_POOL_OUT, data,
               (size_t)f->width * f->height * sizeof(uint32_t));
      return NULL;
   }
   return data;
}

/* Restore/clear a horizontal part of one previous-frame row. The saved
 * rectangle is tightly packed even when its canvas destination is not. */
static void apng_dispose_span(rpng_apng_stream_t *s, int row, int x, int width)
{
   uint32_t *dst;
   if (width <= 0)
      return;
   dst = s->canvas + (size_t)(s->prev_y + row) * s->canvas_w
      + s->prev_x + x;
   if (s->prev_dispose == APNG_DISPOSE_BACKGROUND)
      memset(dst, 0, (size_t)width * sizeof(uint32_t));
   else if (s->prev_save)
      memcpy(dst, s->prev_save + (size_t)row * s->prev_w + x,
            (size_t)width * sizeof(uint32_t));
}

/* Apply disposal only where the next frame still needs the pixels.
 * NULL asks for the complete disposal (also used by the test reference). */
static void apng_apply_prev_dispose(rpng_apng_stream_t *s,
      const struct apng_frame *next)
{
   int y, left = 0, right = 0;
   if (!s->have_prev || (s->prev_dispose != APNG_DISPOSE_BACKGROUND
         && s->prev_dispose != APNG_DISPOSE_PREVIOUS))
      return;
   /* PREVIOUS needs the disposed pixels for its saved baseline; OVER
    * reads the destination. Only SOURCE can discard overwritten bytes. */
   if (next && next->blend == APNG_BLEND_SOURCE
         && next->dispose != APNG_DISPOSE_PREVIOUS)
   {
      left = (int)next->x_off - s->prev_x;
      right = left + (int)next->width;
      if (left < 0) left = 0;
      if (right > s->prev_w) right = s->prev_w;
      if (left == 0 && right == s->prev_w
            && next->y_off <= (unsigned)s->prev_y
            && next->y_off + next->height >= (unsigned)(s->prev_y + s->prev_h))
         return;
   }
   for (y = 0; y < s->prev_h; y++)
   {
      if (right > left && next
            && (unsigned)(s->prev_y + y) >= next->y_off
            && (unsigned)(s->prev_y + y) < next->y_off + next->height)
      {
         apng_dispose_span(s, y, 0, left);
         apng_dispose_span(s, y, right, s->prev_w - right);
      }
      else
         apng_dispose_span(s, y, 0, s->prev_w);
   }
}

/* Composite a decoded frame sub-image onto the canvas at its offset. */
static void apng_composite(rpng_apng_stream_t *s,
      const struct apng_frame *f, const uint32_t *frame)
{
   unsigned x, y;
   for (y = 0; y < f->height; y++)
   {
      uint32_t *dst = s->canvas
         + (size_t)(f->y_off + y) * s->canvas_w + f->x_off;
      const uint32_t *src = frame + (size_t)y * f->width;
      if (f->blend == APNG_BLEND_SOURCE)
      {
         memcpy(dst, src, (size_t)f->width * sizeof(uint32_t));
      }
      else /* APNG_BLEND_OVER: alpha-composite src over dst */
      {
         for (x = 0; x < f->width; x++)
         {
            uint32_t sp = src[x];
            unsigned sa = s->emit_argb ? (sp >> 24)
                                       : (sp >> 24); /* A is top byte both orders */
            if (sa == 255)
               dst[x] = sp;
            else if (sa != 0)
            {
               uint32_t dp = dst[x];
               unsigned ia = 255 - sa;
               /* Per-channel over; channel positions are identical for
                * the arithmetic since we operate on all four bytes. */
               unsigned s0 =  sp        & 0xFF, d0 =  dp        & 0xFF;
               unsigned s1 = (sp >> 8)  & 0xFF, d1 = (dp >> 8)  & 0xFF;
               unsigned s2 = (sp >> 16) & 0xFF, d2 = (dp >> 16) & 0xFF;
               unsigned s3 = (sp >> 24) & 0xFF, d3 = (dp >> 24) & 0xFF;
               unsigned o0 = (s0 * sa + d0 * ia + 127) / 255;
               unsigned o1 = (s1 * sa + d1 * ia + 127) / 255;
               unsigned o2 = (s2 * sa + d2 * ia + 127) / 255;
               unsigned o3 = s3 + (d3 * ia + 127) / 255;
               if (o3 > 255) o3 = 255;
               dst[x] = o0 | (o1 << 8) | (o2 << 16) | (o3 << 24);
            }
            /* sa == 0: fully transparent source, leave dst. */
         }
      }
   }
}

static void apng_swap_rb(uint32_t *px, size_t n);

const uint32_t *rpng_apng_stream_next(rpng_apng_stream_t *s,
      int *duration_ms)
{
   const struct apng_frame *f;
   uint32_t *frame;
   unsigned fw = 0, fh = 0;

   bool complete, replace;
   if (!s)
      return NULL;
   s->waiting = false;
   if (s->failed || s->cursor >= s->num_frames)
      return NULL;
   if (s->cursor >= s->indexed)
   {
      s->waiting = !s->index_done && s->avail < s->len;
      return NULL;
   }

   f = &s->frames[s->cursor];
   complete = f->data_end <= s->avail &&
         (s->index_done || s->scan_frame > s->cursor || s->avail == s->len);
   if (s->pending || !complete)
   {
      int ret = apng_resume(s, f, complete);
      if (ret != IMAGE_PROCESS_END)
      {
         s->waiting = ret == IMAGE_PROCESS_WAIT;
         s->failed = !s->waiting;
         return NULL;
      }
   }

   replace = s->pending && !s->out && f->blend == APNG_BLEND_SOURCE
         && f->width == (unsigned)s->canvas_w
         && f->height == (unsigned)s->canvas_h;
   if (!s->out && !(replace && f->dispose != APNG_DISPOSE_PREVIOUS))
   {
      if (!s->canvas)
         s->canvas = (uint32_t*)calloc(
               (size_t)s->canvas_w * s->canvas_h, sizeof(uint32_t));
      if (!s->canvas)
         return NULL;
      if (f->dispose == APNG_DISPOSE_PREVIOUS)
      {
         size_t pixels = (size_t)f->width * f->height;
         int reuse = s->have_prev && s->prev_dispose == APNG_DISPOSE_PREVIOUS
               && s->prev_x == (int)f->x_off && s->prev_y == (int)f->y_off
               && s->prev_w == (int)f->width && s->prev_h == (int)f->height;
         /* Preserve the preceding snapshot until disposal has run.
          * Frame dimensions were checked against the canvas at index time. */
         if (pixels > s->prev_capacity)
         {
            uint32_t *saved = (uint32_t*)realloc(s->prev_save,
                  pixels * sizeof(uint32_t));
            if (!saved)
               return NULL;
            s->prev_save = saved;
            s->prev_capacity = pixels;
         }
         /* Matching PREVIOUS frames share the same baseline. SOURCE
          * overwrites every target pixel; OVER still needs it restored. */
         if (!reuse || f->blend != APNG_BLEND_SOURCE)
            apng_apply_prev_dispose(s, f);
         if (!reuse)
         {
            unsigned y;
            for (y = 0; y < f->height; y++)
               memcpy(s->prev_save + (size_t)y * f->width,
                     s->canvas + (size_t)(f->y_off + y) * s->canvas_w
                     + f->x_off, (size_t)f->width * sizeof(uint32_t));
         }
      }
      else
         apng_apply_prev_dispose(s, f);
   }

   if (s->pending)
   {
      size_t count = (size_t)f->width * f->height;
      frame = (uint32_t*)s->pixels;
      if (s->pending_argb != s->emit_argb)
         apng_swap_rb(frame, count);
      s->pixels = NULL;
      apng_cancel(s);
      if (s->out)
      {
         unsigned y;
         for (y = 0; y < f->height; y++)
            memcpy(s->out + (size_t)y * s->out_stride,
                  frame + (size_t)y * f->width, f->width * sizeof(*frame));
      }
      else if (replace)
      {
         uint32_t *old = s->canvas;
         s->canvas = frame;
         frame = old;
      }
      else
         apng_composite(s, f, frame);
      rpng_pool_give(&s->pool, RPNG_POOL_OUT, frame, count * sizeof(*frame));
   }
   else
   {
      frame = apng_decode_frame(s, f, &fw, &fh);
      if (!frame || fw != f->width || fh != f->height)
      {
         if (f->blend != APNG_BLEND_SOURCE)
            rpng_pool_give(&s->pool, RPNG_POOL_OUT, frame,
                  (size_t)fw * fh * sizeof(uint32_t));
         return NULL;
      }

      if (f->blend != APNG_BLEND_SOURCE)
      {
         apng_composite(s, f, frame);
         rpng_pool_give(&s->pool, RPNG_POOL_OUT, frame,
               (size_t)fw * fh * sizeof(uint32_t));
      }
   }

   /* Record disposal state for the next call. */
   s->prev_x       = (int)f->x_off;
   s->prev_y       = (int)f->y_off;
   s->prev_w       = (int)f->width;
   s->prev_h       = (int)f->height;
   s->prev_dispose = f->dispose;
   s->have_prev    = 1;

   if (duration_ms)
   {
      unsigned den = f->delay_den ? f->delay_den : 100;
      *duration_ms = (int)((unsigned)f->delay_num * 1000u / den);
   }

   s->cursor++;
   s->emitted++;
   return s->out ? s->out : s->canvas;
}

static void apng_swap_rb(uint32_t *px, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
      uint32_t v = px[i];
      px[i] = (v & 0xFF00FF00u) | ((v & 0xFFu) << 16) | ((v >> 16) & 0xFFu);
   }
}

bool rpng_apng_stream_set_argb(rpng_apng_stream_t *s, int argb)
{
   int want;
   if (!s)
      return false;
   want = argb ? 1 : 0;
   /* The order already being emitted is trivially honoured.  This
    * used to answer false to ANY ask after the first frame - including
    * the repeat ask for the same order - and the raster menu's worker
    * asks per frame and swizzles on false: every APNG frame but the
    * first came out with R and B swapped, after a full-canvas pass it
    * did not need. */
   if (want == s->emit_argb)
      return true;
   /* A real switch: the order is a property of the persistent canvas
    * (frames blend onto it), so convert it in place once, at this
    * frame boundary, as rwebp does - and the region saved for a
    * pending DISPOSE_PREVIOUS with it, since that is copied back onto
    * the canvas before the next frame.  Compositing itself is
    * order-agnostic (alpha is the top byte either way).  Before any
    * frame the canvas is all zeros and the flag just flips. */
   if (s->emitted > 0 && s->canvas)
   {
      apng_swap_rb(s->canvas, (size_t)s->canvas_w * (size_t)s->canvas_h);
      if (s->have_prev && s->prev_save
            && s->prev_dispose == APNG_DISPOSE_PREVIOUS)
         apng_swap_rb(s->prev_save, (size_t)s->prev_w * (size_t)s->prev_h);
   }
   s->emit_argb = want;
   return true;
}

bool rpng_apng_stream_set_output_stride(rpng_apng_stream_t *s,
      uint32_t *out, unsigned stride)
{
   if (!s || (out && (s->independent != 1
            || (stride && stride < (unsigned)s->canvas_w))))
      return false;
   s->out = out;
   s->out_stride = stride ? stride : (unsigned)s->canvas_w;
   return true;
}

void rpng_apng_stream_rewind(rpng_apng_stream_t *s)
{
   if (!s)
      return;
   apng_cancel(s);
   s->cursor   = 0;
   s->have_prev = 0;
   if (s->canvas)
      memset(s->canvas, 0,
            (size_t)s->canvas_w * (size_t)s->canvas_h * sizeof(uint32_t));
}

bool rpng_apng_stream_waiting(const rpng_apng_stream_t *s)
{
   return s && s->waiting;
}
