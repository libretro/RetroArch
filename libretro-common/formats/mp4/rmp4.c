/* rmp4 -- MP4 (ISO Base Media File Format) demuxer for libretro-common.
 *
 * A pure demuxer: it parses the ISO-BMFF box tree and hands out the
 * elementary-stream packets, without decoding.  See rmp4.h for the API.
 * The decoding glue lives next door: rmp4_audio.c (audio track to PCM)
 * and rmp4_video.c (video track to images).
 *
 * What it implements: progressive files whose sample tables live in
 * moov/trak/mdia/minf/stbl - the parser reads the boxes it needs (mvhd
 * for the movie timescale and duration, per-trak mdhd/hdlr for the
 * track timescale and kind, stsd for the codec and its setup data, and
 * the stts/ctts/stss/stsz/stsc/stco|co64 tables to place every sample)
 * - as well as fragmented files (moof/traf/trun with trex defaults),
 * streaming the samples out in file order either way.  Recognised
 * codecs: H.264, H.265, VP8, VP9, AV1, AC-3, AAC, Vorbis and Opus.
 *
 * The whole input is supplied up front and borrowed, not copied;
 * returned packet pointers alias into it.  Opus setup data is the one
 * exception: the dOps payload is repacked into an OpusHead held by the
 * demuxer (see rmp4.h).
 *
 * Edit lists expose an optional leading empty edit and one unity-rate
 * media edit for startup delay, trim and play length; callers apply them.
 *
 * What it does not implement: general edit timelines or non-unity edit
 * rates, encrypted streams or a timestamp-to-sample seek operation.
 * Playback seeks are implemented by rmp4_video.c and audio_transfer.c
 * using the timing tables and rmp4_select_track_sample. Samples are
 * delivered in file order. MP4 writing lives in rmp4_mux.c.
 *
 * SPDX-License-Identifier: MIT  (RetroArch libretro-common)
 */
#include <stdlib.h>
#include <string.h>

#include <formats/rmp4.h>
#include "../mpeg4/rspark.h"
#ifdef HAVE_RMPEG1
#include <formats/rmpeg1_ps.h>
#endif

/* A track's parse and its sample description's, once per track: kept
 * out of their callers so no one frame carries the whole movie parse */
#if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define RMP4_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define RMP4_NOINLINE __declspec(noinline)
#else
#define RMP4_NOINLINE
#endif

#define RMP4_MAX_TRACKS       8
/* Bound each track's parallel sample arrays to 64 MiB. */
#define RMP4_MAX_SAMPLES ((uint32_t)((64u * 1024u * 1024u) / \
      (sizeof(uint64_t) + sizeof(uint32_t) + sizeof(int64_t) + 1)))

/* Repacked OpusHead: 19-byte fixed part + up to 2 + 8 mapping bytes. */
#define RMP4_OPUS_HEAD_MAX    32
#define RMP4_OPUS_MAX_CH      8

/* ===== byte readers (all big-endian, as ISO-BMFF stores them) ===== */

static uint32_t rmp4_be16(const uint8_t *p)
{
   return ((uint32_t)p[0] << 8) | p[1];
}

static uint32_t rmp4_be32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8)  |  (uint32_t)p[3];
}

static uint64_t rmp4_be64(const uint8_t *p)
{
   return ((uint64_t)rmp4_be32(p) << 32) | rmp4_be32(p + 4);
}

/* ===== box walker ===== */

typedef struct
{
   const uint8_t *body;  /* first byte of the box payload            */
   uint64_t       size;  /* payload size                             */
   uint32_t       type;  /* fourcc                                   */
} rmp4_box;

/* Read the box starting at 'pos' inside [base, base+len). On success
 * fills *box, stores the offset of the following box in *next and
 * returns 1; returns 0 on truncation or a malformed header. */
static int rmp4_box_at(const uint8_t *base, uint64_t len, uint64_t pos,
      rmp4_box *box, uint64_t *next)
{
   uint64_t size, hdr = 8;
   if (pos + 8 > len)
      return 0;
   size      = rmp4_be32(base + pos);
   box->type = rmp4_be32(base + pos + 4);
   if (size == 1)
   {
      if (pos + 16 > len)
         return 0;
      size = rmp4_be64(base + pos + 8);
      hdr  = 16;
   }
   else if (size == 0)
      size = len - pos;                    /* extends to end of file   */
   if (size < hdr || size > len - pos)
      return 0;
   box->body = base + pos + hdr;
   box->size = size - hdr;
   *next     = pos + size;
   return 1;
}

/* Find the first child box of the given fourcc inside a parent payload.
 * Returns 1 and fills *out when found. */
static int rmp4_find_child(const uint8_t *body, uint64_t size,
      uint32_t fourcc, rmp4_box *out)
{
   uint64_t pos = 0, next;
   rmp4_box b;
   while (pos < size && rmp4_box_at(body, size, pos, &b, &next))
   {
      if (b.type == fourcc)
      {
         *out = b;
         return 1;
      }
      if (next <= pos)
         break;
      pos = next;
   }
   return 0;
}

#define RMP4_FOURCC(a,b,c,d) \
   (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) \
  | ((uint32_t)(c) << 8)  |  (uint32_t)(d))

/* ===== per-track state ===== */

typedef struct
{
   rmp4_track  pub;
   uint32_t    timescale;      /* mdhd media timescale               */
   uint64_t    empty_edit_ticks; /* leading empty edit, movie scale  */
   uint64_t    play_edit_ticks;
   int         play_edit_known;
   int         truncated;       /* samples extend beyond the file */
   /* Per-sample tables (parallel arrays, 'count' entries). */
   uint64_t   *off;
   uint32_t   *size;
   uint32_t   *duration;       /* text sample duration in media ticks */
   int64_t    *pts;            /* nanoseconds                        */
   uint8_t    *key;
   uint32_t    count;
   uint32_t    cap;            /* array capacity (fragment appends)  */
   uint32_t    cursor;
   /* Movie-fragment state: trex defaults and the running decode time. */
   uint32_t    trex_dur, trex_size, trex_flags;
   uint64_t    sample_ticks;   /* total decode time from stts */
   uint64_t    frag_dts;       /* ticks; tfdt resets it              */
   uint8_t    *codec_private_owned;
   uint8_t     opus_head[RMP4_OPUS_HEAD_MAX];
} rmp4_itrack;

struct rmp4_language
{
   const uint8_t *value;
   size_t length;
   enum rmp4_language_kind kind;
};

struct rmp4
{
   const uint8_t *buf;
   size_t         len;
   /* Bytes actually read into the buffer so far (== len for a fully
    * resident file); a partial reader raises it with rmp4_set_avail.
    * rmp4_read_packet returns RMP4_READ_AGAIN, consuming nothing, for
    * a sample whose bytes lie beyond it. */
   size_t         avail;
   rmp4_itrack    trk[RMP4_MAX_TRACKS];
   int            num_tracks;
   uint64_t       fragment_pos;
   size_t         fragment_need_lo, fragment_need_hi;
   int            fragmented;      /* an mvex box was present        */
   int            sample_error;
   uint64_t       media_max_end;   /* highest sample end delivered   */
   uint32_t       movie_timescale;
   uint64_t       movie_duration;   /* in movie timescale ticks       */
#ifdef HAVE_RMPEG1
   size_t ps_off, ps_len;
   uint8_t *ps_video;
   uint32_t *ps_pos;
#endif
   struct rmp4_language language[RMP4_MAX_TRACKS];
};

/* ticks (may be negative via ctts v1) -> nanoseconds, without overflow:
 * timescale fits 32 bits, so the remainder term stays below 2^62. */
static int64_t rmp4_ticks_to_ns(int64_t ticks, uint32_t timescale)
{
   uint64_t t, q, r;
   int      neg = 0;
   if (!timescale)
      return 0;
   if (ticks < 0)
   {
      neg = 1;
      t   = (uint64_t)(-ticks);
   }
   else
      t = (uint64_t)ticks;
   q = t / timescale;
   r = t % timescale;
   t = q * 1000000000u + (r * 1000000000u) / timescale;
   return neg ? -(int64_t)t : (int64_t)t;
}

/* ===== esds descriptor parsing (for mp4a and mp4v sample entries) ===== */

/* Expandable length: 1-4 bytes, 7 bits each, MSB is a continuation. */
static int rmp4_desc_len(const uint8_t *p, uint64_t avail,
      uint64_t *len, uint64_t *used)
{
   uint64_t v = 0, i;
   for (i = 0; i < 4 && i < avail; i++)
   {
      v = (v << 7) | (p[i] & 0x7F);
      if (!(p[i] & 0x80))
      {
         *len  = v;
         *used = i + 1;
         return 1;
      }
   }
   return 0;
}

/* Walk the esds payload (after the FullBox header) down to the
 * DecoderSpecificInfo. Returns the objectTypeIndication (0 on failure)
 * and, when present, the specific-info pointer/size. */
static unsigned rmp4_parse_esds(const uint8_t *p, uint64_t size,
      const uint8_t **dsi, uint64_t *dsi_size)
{
   uint64_t len, used, pos = 0;
   unsigned oti = 0;

   *dsi      = NULL;
   *dsi_size = 0;

   /* ES_Descriptor (tag 0x03) */
   if (pos >= size || p[pos] != 0x03)
      return 0;
   pos++;
   if (!rmp4_desc_len(p + pos, size - pos, &len, &used))
      return 0;
   pos += used;
   if (pos + 3 > size)
      return 0;
   pos += 2;                                 /* ES_ID                  */
   {
      uint8_t flags = p[pos++];
      if (flags & 0x80)                      /* streamDependenceFlag   */
         pos += 2;
      if (flags & 0x40)                      /* URL_Flag               */
      {
         if (pos >= size)
            return 0;
         pos += 1 + p[pos];
      }
      if (flags & 0x20)                      /* OCRstreamFlag          */
         pos += 2;
   }

   /* DecoderConfigDescriptor (tag 0x04) */
   if (pos >= size || p[pos] != 0x04)
      return 0;
   pos++;
   if (!rmp4_desc_len(p + pos, size - pos, &len, &used))
      return 0;
   pos += used;
   if (pos + 13 > size)
      return 0;
   oti  = p[pos];
   pos += 13;              /* OTI + streamType/buffer + bitrates      */

   /* DecoderSpecificInfo (tag 0x05), optional */
   if (pos < size && p[pos] == 0x05)
   {
      pos++;
      if (!rmp4_desc_len(p + pos, size - pos, &len, &used))
         return oti;
      pos += used;
      if (len && pos + len <= size)
      {
         *dsi      = p + pos;
         *dsi_size = len;
      }
   }
   return oti;
}

/* ===== stsd sample-entry parsing ===== */

/* Repack a dOps payload into the OpusHead layout ropus expects.
 * dOps: Version(1) OutputChannelCount(1) PreSkip(be16)
 *       InputSampleRate(be32) OutputGain(be16) ChannelMappingFamily(1)
 *       [StreamCount(1) CoupledCount(1) ChannelMapping(ch)]
 * OpusHead: "OpusHead" ver=1 ch preskip(le16) rate(le32) gain(le16)
 *       family [streams coupled mapping] */
static int rmp4_build_opus_head(rmp4_itrack *t,
      const uint8_t *d, uint64_t size)
{
   unsigned ch, family;
   uint8_t *h = t->opus_head;
   if (size < 11 || d[0] != 0)
      return 0;
   ch     = d[1];
   family = d[10];
   if (ch < 1 || ch > RMP4_OPUS_MAX_CH)
      return 0;
   memcpy(h, "OpusHead", 8);
   h[8]  = 1;
   h[9]  = (uint8_t)ch;
   h[10] = d[3];  h[11] = d[2];                    /* PreSkip -> LE    */
   h[12] = d[7];  h[13] = d[6];                    /* rate    -> LE    */
   h[14] = d[5];  h[15] = d[4];
   h[16] = d[9];  h[17] = d[8];                    /* gain    -> LE    */
   h[18] = (uint8_t)family;
   if (family == 0)
   {
      t->pub.codec_private_size = 19;
   }
   else
   {
      if (size < 13 + ch)
         return 0;
      h[19] = d[11];                               /* StreamCount      */
      h[20] = d[12];                               /* CoupledCount     */
      memcpy(h + 21, d + 13, ch);
      t->pub.codec_private_size = 21 + ch;
   }
   t->pub.codec_private = t->opus_head;
   return 1;
}

static void rmp4_store_fourcc(char *dst, size_t cap, uint32_t fourcc)
{
   if (cap < 5)
      return;
   dst[0] = (char)(fourcc >> 24);
   dst[1] = (char)(fourcc >> 16);
   dst[2] = (char)(fourcc >> 8);
   dst[3] = (char)fourcc;
   dst[4] = '\0';
}

/* First sample entry of the stsd box. Fills the codec fields of the
 * track.  Unknown codecs still record their fourcc so callers can see
 * what was skipped. */
static void rmp4_parse_mastering(const rmp4_box *box,
      video_mastering_display_t *out)
{
   static const unsigned order[8] = { 2, 3, 4, 5, 0, 1, 6, 7 };
   video_mastering_display_t m;
   unsigned i;
   if (box->size != 24)
      return;
   memset(&m, 0, sizeof(m));
   for (i = 0; i < 8; i++)
   {
      unsigned value = rmp4_be16(box->body + i * 2);
      if (value > 50000)
         return;
      m.chromaticity[order[i]] = (uint16_t)value;
   }
   m.luminance_max = rmp4_be32(box->body + 16);
   m.luminance_min = rmp4_be32(box->body + 20);
   if (m.luminance_min > m.luminance_max)
      return;
   m.present = VIDEO_MASTERING_DISPLAY_COMPLETE;
   *out = m;
}

static uint32_t rmp4_le32(const uint8_t *p)
{
   return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int rmp4_asf_config(rmp4_track *t, const uint8_t *p, size_t len)
{
   rmp4_box box;
   if (!rmp4_find_child(p, len, RMP4_FOURCC('A','S','F',' '), &box)
         || box.size < 8)
      return 0;
   t->asf_stream = rmp4_le32(box.body);
   t->asf_packet_size = rmp4_le32(box.body + 4);
   return t->asf_stream && t->asf_stream <= 127 && t->asf_packet_size >= 16;
}

/* QuickTime samples start at an ASF packet boundary and end at the
 * requested object. Consecutive samples may share earlier payloads. */
size_t rmp4_asf_object(const rmp4_track *t, const uint8_t *data,
      size_t size, uint8_t *out, size_t capacity)
{
   size_t filled = 0, total = 0;
   unsigned object = 0;
   if (!t || !data || !out || !t->asf_packet_size) return 0;
   while (size)
   {
      size_t len = size < t->asf_packet_size ? size : t->asf_packet_size;
      size_t pos, padding;
      unsigned multi, count;
      /* One-byte object number, four-byte offset, one-byte replicated
       * data length, no sequence number and one or two padding bytes. */
      if (len < 14 || data[0] != 0x82 || data[4] != 0x5d
            || ((data[3] & 0xfe) != 8 && (data[3] & 0xfe) != 16))
         return 0;
      multi = data[3] & 1;
      pos = (data[3] >> 3) + 11;
      padding = data[5] + (pos == 13 ? data[6] * 256u : 0);
      if (padding >= t->asf_packet_size) return 0;
      if (multi && (data[pos] >> 6) != 2) return 0;
      count = multi ? data[pos++] & 63 : 1;
      while (count-- && pos < len)
      {
         const uint8_t *p = data + pos;
         size_t offset, bytes, declared;
         if (len - pos < 15 || p[6] < 8 || p[6] > len - pos - 7) return 0;
         offset = rmp4_le32(p + 2);
         declared = rmp4_le32(p + 7);
         pos += 7 + p[6];
         if (multi)
         {
            if (len - pos < 2) return 0;
            bytes = data[pos] | (data[pos+1] << 8);
            pos += 2;
         }
         else
         {
            if (pos > t->asf_packet_size - padding) return 0;
            bytes = t->asf_packet_size - padding - pos;
         }
         if (bytes > len - pos) return 0;
         if ((p[0] & 127) == t->asf_stream)
         {
            if (!offset)
            {
               object = p[1];
               total = declared;
               filled = 0;
            }
            if (total)
            {
               if (object != p[1] || total != declared || offset != filled
                     || total > capacity || bytes > total - filled) return 0;
               memcpy(out + filled, data + pos, bytes);
               filled += bytes;
            }
         }
         pos += bytes;
      }
      data += len;
      size -= len;
   }
   return filled == total ? filled : 0;
}

static RMP4_NOINLINE void rmp4_parse_stsd(rmp4_itrack *t, const uint8_t *p, uint64_t size)
{
   uint64_t next;
   rmp4_box e;
   if (size < 8)
      return;
   /* FullBox header + entry_count, then the first sample entry. */
   if (!rmp4_box_at(p, size, 8, &e, &next))
      return;
   rmp4_store_fourcc(t->pub.codec_id, sizeof(t->pub.codec_id), e.type);

   if (t->pub.type == RMP4_TRACK_VIDEO)
   {
      /* VisualSampleEntry: 8 (reserved+dri) + 16 pre_defined/reserved,
       * width/height at 24/26, children after the 78-byte prefix. */
      if (e.size >= 28)
      {
         t->pub.width  = rmp4_be16(e.body + 24);
         t->pub.height = rmp4_be16(e.body + 26);
      }
      /* colr carries the colour description for any visual sample entry:
       * colour_type 'nclx' (ISO, with a full-range flag) or 'nclc' (QTFF)
       * followed by primaries, transfer and matrix as 16-bit values. */
      if (e.size > 78)
      {
         rmp4_box colr, hdr;
         if (rmp4_find_child(e.body + 78, e.size - 78,
               RMP4_FOURCC('m','d','c','v'), &hdr))
            rmp4_parse_mastering(&hdr, &t->pub.mastering);
         if (rmp4_find_child(e.body + 78, e.size - 78,
               RMP4_FOURCC('c','l','l','i'), &hdr) && hdr.size == 4)
         {
            t->pub.max_cll = rmp4_be16(hdr.body);
            t->pub.max_fall = rmp4_be16(hdr.body + 2);
         }
         if (rmp4_find_child(e.body + 78, e.size - 78,
               RMP4_FOURCC('c','o','l','r'), &colr) && colr.size >= 10)
         {
            uint32_t ct = rmp4_be32(colr.body);
            if (ct == RMP4_FOURCC('n','c','l','x')
                  || ct == RMP4_FOURCC('n','c','l','c'))
            {
               t->pub.color_description_present = 1;
               t->pub.color_primaries = rmp4_be16(colr.body + 4);
               t->pub.transfer_characteristics = rmp4_be16(colr.body + 6);
               t->pub.matrix_coefficients      = rmp4_be16(colr.body + 8);
               if (ct == RMP4_FOURCC('n','c','l','x') && colr.size >= 11)
               {
                  t->pub.range_present = 1;
                  t->pub.full_range = (colr.body[10] >> 7) & 1;
               }
            }
         }
      }
      switch (e.type)
      {
         case RMP4_FOURCC('v','p','0','8'):
         case RMP4_FOURCC('v','p','0','9'):
         {
            rmp4_box vpcc;
            t->pub.codec = e.type == RMP4_FOURCC('v','p','0','9')
                  ? RMP4_CODEC_VP9 : RMP4_CODEC_VP8;
            if (e.size > 78
                  && rmp4_find_child(e.body + 78, e.size - 78,
                     RMP4_FOURCC('v','p','c','C'), &vpcc))
            {
               t->pub.codec_private = vpcc.body;
               t->pub.codec_private_size = (size_t)vpcc.size;
            }
            break;
         }
         case RMP4_FOURCC('a','v','0','1'):
         {
            rmp4_box av1c;
            if (e.size > 78
                  && rmp4_find_child(e.body + 78, e.size - 78,
                     RMP4_FOURCC('a','v','1','C'), &av1c))
            {
               t->pub.codec = RMP4_CODEC_AV1;
               t->pub.codec_private = av1c.body;
               t->pub.codec_private_size = (size_t)av1c.size;
            }
            break;
         }
         case RMP4_FOURCC('a','v','c','1'):
         case RMP4_FOURCC('a','v','c','3'):
         {
            /* AVCSampleEntry embeds an avcC (AVCDecoderConfigurationRecord)
             * child after the 78-byte VisualSampleEntry prefix; surface it
             * as codec_private so the decoder gets the SPS/PPS and NAL
             * length size. */
            rmp4_box avcc;
            if (e.size > 78
                && rmp4_find_child(e.body + 78, e.size - 78,
                      RMP4_FOURCC('a','v','c','C'), &avcc))
            {
               t->pub.codec              = RMP4_CODEC_H264;
               t->pub.codec_private      = avcc.body;
               t->pub.codec_private_size = (size_t)avcc.size;
            }
            break;
         }
         case RMP4_FOURCC('m','j','p','a'):
         {
            rmp4_box field;
            if (e.size > 78 && !(t->pub.height & 1)
                  && rmp4_find_child(e.body + 78, e.size - 78,
                     RMP4_FOURCC('f','i','e','l'), &field)
                  && field.size >= 2 && field.body[0] == 2 && field.body[1] == 1)
               t->pub.codec = RMP4_CODEC_MJPA;
            break;
         }
         case RMP4_FOURCC('S','V','Q','1'):
            t->pub.codec = RMP4_CODEC_SVQ1;
            break;
         case RMP4_FOURCC('r','l','e',' '):
            if (e.size >= 78 && rmp4_be16(e.body + 74) == 16)
               t->pub.codec = RMP4_CODEC_QTRLE16;
            break;
         case RMP4_FOURCC('r','a','w',' '):
            /* QuickTime raw video uses the ImageDescription depth
             * to distinguish packed RGB from indexed pixels. */
            if (e.size >= 78 && rmp4_be16(e.body + 74) == 16)
               t->pub.codec = RMP4_CODEC_RGB555BE;
            break;
         case RMP4_FOURCC('W','M','V','3'):
         {
            rmp4_box strf;
            /* Some QuickTime writers pad the four-byte WMV3 sequence
             * header with a trailing zero inside the strf atom. */
            if (e.size > 78 && rmp4_find_child(e.body + 78, e.size - 78,
                     RMP4_FOURCC('s','t','r','f'), &strf)
                  && (strf.size == 44 || (strf.size == 45 && !strf.body[44]))
                  && !memcmp(strf.body + 16, "WMV3", 4)
                  && rmp4_asf_config(&t->pub, e.body + 78, e.size - 78))
            {
               t->pub.codec = RMP4_CODEC_WMV3;
               t->pub.codec_private = strf.body + 40;
               t->pub.codec_private_size = 4;
            }
            break;
         }
         case RMP4_FOURCC('2','v','u','y'):
            t->pub.codec = RMP4_CODEC_UYVY;
            break;
         case RMP4_FOURCC('m','p','4','v'):
         {
            /* MPEG-4 Visual or another MPEG video, or JPEG: the esds
             * says which; only route MPEG-1/2 to the MPEG decoder */
            rmp4_box esds;
            if (e.size > 78
                && rmp4_find_child(e.body + 78, e.size - 78,
                      RMP4_FOURCC('e','s','d','s'), &esds)
                && esds.size > 4)
            {
               const uint8_t *dsi;
               uint64_t       dsi_size;
               t->pub.object_type = rmp4_parse_esds(esds.body + 4,
                     esds.size - 4, &dsi, &dsi_size);
               if (t->pub.object_type == 0x6a
                     || (t->pub.object_type >= 0x60 && t->pub.object_type <= 0x65))
                  t->pub.codec = RMP4_CODEC_MPEG_VIDEO;
               else if (t->pub.object_type == 0x20)
                  t->pub.codec = RMP4_CODEC_MPEG4_VIDEO;
               if (dsi)
               {
                  t->pub.codec_private      = dsi;
                  t->pub.codec_private_size = (size_t)dsi_size;
               }
            }
            break;
         }
         case RMP4_FOURCC('h','v','c','1'):
         case RMP4_FOURCC('h','e','v','1'):
         {
            /* HEVCSampleEntry carries an hvcC
             * (HEVCDecoderConfigurationRecord) child at the same
             * 78-byte offset.  'hvc1' keeps all parameter sets in the
             * hvcC; 'hev1' may also repeat them in-band, which the
             * decoder accepts either way.  As with avcC the record
             * supplies the VPS/SPS/PPS and the NAL length size. */
            rmp4_box hvcc;
            if (e.size > 78
                && rmp4_find_child(e.body + 78, e.size - 78,
                      RMP4_FOURCC('h','v','c','C'), &hvcc))
            {
               t->pub.codec              = RMP4_CODEC_H265;
               t->pub.codec_private      = hvcc.body;
               t->pub.codec_private_size = (size_t)hvcc.size;
            }
            break;
         }
         default:
            break;
      }
   }
   else if (t->pub.type == RMP4_TRACK_AUDIO)
   {
      uint64_t child_off = 28;
      /* AudioSampleEntry: 8 (reserved+dri) + 8 reserved + channelcount
       * + samplesize + 4 + samplerate(16.16); children at 28.  A QTFF
       * version-1 entry inserts 16 extra bytes before the children. */
      if (e.size >= 28)
      {
         t->pub.channels    = rmp4_be16(e.body + 16);
         t->pub.sample_rate = rmp4_be32(e.body + 24) >> 16;
      }
      {
         rmp4_box probe;
         uint64_t pnext;
         if (!rmp4_box_at(e.body, e.size, child_off, &probe, &pnext)
             && e.size >= 10 && rmp4_be16(e.body + 8) == 1)
            child_off = 44;
      }
      if (e.type == RMP4_FOURCC('Q','D','M','2'))
      {
         rmp4_box wave, cfg;
         if (e.size > 44 && rmp4_be16(e.body + 8) == 1
               && t->pub.channels == 1 && t->pub.sample_rate == 22050
               && rmp4_be32(e.body + 28) == 2048
               && rmp4_find_child(e.body + 44, e.size - 44,
                  RMP4_FOURCC('w','a','v','e'), &wave)
               && rmp4_find_child(wave.body, wave.size,
                  RMP4_FOURCC('Q','D','C','A'), &cfg)
               && cfg.size >= 28 && rmp4_be32(cfg.body + 4) == 1
               && rmp4_be32(cfg.body + 8) == t->pub.sample_rate
               && rmp4_be32(cfg.body + 12) >= 16000
               && rmp4_be32(cfg.body + 16) == 2048
               && rmp4_be32(cfg.body + 20) == 128
               && rmp4_be32(cfg.body + 24) == rmp4_be32(e.body + 36)
               && rmp4_be32(cfg.body + 24) >= 6
               && rmp4_be32(cfg.body + 24) <= 65535)
         {
            t->pub.codec = RMP4_CODEC_QDM2;
            t->pub.codec_private = cfg.body;
            t->pub.codec_private_size = 28;
         }
         return;
      }
      if (e.type == RMP4_FOURCC('W','M','A','2') && e.size > 44
            && rmp4_be16(e.body + 8) == 1)
      {
         rmp4_box wave, fmt;
         if (rmp4_find_child(e.body + 44, e.size - 44,
                  RMP4_FOURCC('w','a','v','e'), &wave)
               && rmp4_find_child(wave.body, wave.size, e.type, &fmt)
               && fmt.size >= 18 && rmp4_asf_config(&t->pub, wave.body, wave.size))
         {
            t->pub.codec = RMP4_CODEC_WMA2;
            t->pub.codec_private = fmt.body;
            t->pub.codec_private_size = fmt.size;
         }
         return;
      }
      if (e.type == RMP4_FOURCC('a','l','a','w') && e.size >= 28
            && !rmp4_be16(e.body + 8) && t->pub.channels
            && t->pub.channels <= 2 && t->pub.sample_rate)
      {
         t->pub.codec = RMP4_CODEC_PCM;
         t->pub.pcm_bits = 8;
         t->pub.pcm_alaw = 1;
         return;
      }
      if (e.type == RMP4_FOURCC('s','o','w','t') && e.size >= 28
            && !rmp4_be16(e.body + 8) && rmp4_be16(e.body + 18) == 16
            && t->pub.channels && t->pub.channels <= 2 && t->pub.sample_rate)
      {
         t->pub.codec = RMP4_CODEC_PCM;
         t->pub.pcm_bits = 16;
         t->pub.pcm_big_endian = 0;
         return;
      }
      /* QuickTime v1 in24 keeps 16 in the legacy sample size field.
       * The wave/enda atom overrides the default big-endian order. */
      if (e.type == RMP4_FOURCC('i','n','2','4') && e.size >= 44
            && rmp4_be16(e.body + 8) == 1 && t->pub.channels
            && t->pub.channels <= 2 && t->pub.sample_rate
            && rmp4_be32(e.body + 28) == 1
            && rmp4_be32(e.body + 36) == 3 * t->pub.channels)
      {
         rmp4_box wave, enda;
         t->pub.codec = RMP4_CODEC_PCM;
         t->pub.pcm_bits = 24;
         t->pub.pcm_big_endian = 1;
         if (rmp4_find_child(e.body + 44, e.size - 44,
                  RMP4_FOURCC('w','a','v','e'), &wave)
               && rmp4_find_child(wave.body, wave.size,
                  RMP4_FOURCC('e','n','d','a'), &enda) && enda.size >= 2)
            t->pub.pcm_big_endian = !rmp4_be16(enda.body);
         return;
      }
      if (e.type == RMP4_FOURCC('a','c','-','3'))
      {
         rmp4_box dac3;
         if (child_off < e.size && rmp4_find_child(e.body + child_off,
                  e.size - child_off, RMP4_FOURCC('d','a','c','3'), &dac3)
               && dac3.size >= 3)
         {
            t->pub.codec = RMP4_CODEC_AC3;
            t->pub.codec_private = dac3.body;
            t->pub.codec_private_size = (size_t)dac3.size;
         }
      }
      else if (e.type == RMP4_FOURCC('O','p','u','s'))
      {
         rmp4_box dops;
         if (child_off < e.size
             && rmp4_find_child(e.body + child_off, e.size - child_off,
                   RMP4_FOURCC('d','O','p','s'), &dops)
             && rmp4_build_opus_head(t, dops.body, dops.size))
            t->pub.codec = RMP4_CODEC_OPUS;
      }
      else if (e.type == RMP4_FOURCC('m','p','4','a'))
      {
         rmp4_box esds, wave;
         /* QuickTime can wrap the elementary stream descriptor in wave. */
         if (child_off < e.size
             && (rmp4_find_child(e.body + child_off, e.size - child_off,
                      RMP4_FOURCC('e','s','d','s'), &esds)
                 || (rmp4_find_child(e.body + child_off, e.size - child_off,
                         RMP4_FOURCC('w','a','v','e'), &wave)
                     && rmp4_find_child(wave.body, wave.size,
                         RMP4_FOURCC('e','s','d','s'), &esds)))
             && esds.size > 4)
         {
            const uint8_t *dsi;
            uint64_t       dsi_size;
            /* skip the FullBox version/flags word */
            unsigned oti = rmp4_parse_esds(esds.body + 4, esds.size - 4,
                  &dsi, &dsi_size);
            t->pub.object_type = oti;
            if (oti == 0x69 || oti == 0x6b)
               t->pub.codec = RMP4_CODEC_MPEG_AUDIO;
            /* 0xDD is the (de-facto) Xiph Vorbis object type; its
             * DecoderSpecificInfo is the xiph-laced 3 headers, the
             * same layout WebM's CodecPrivate uses. */
            else if (oti == 0xDD && dsi && dsi_size > 3 && dsi[0] == 2)
            {
               t->pub.codec              = RMP4_CODEC_VORBIS;
               t->pub.codec_private      = dsi;
               t->pub.codec_private_size = (size_t)dsi_size;
            }
            /* 0x40 is MPEG-4 Audio (AAC signalled through the
             * AudioSpecificConfig); 0x66..0x68 are the MPEG-2 AAC
             * profiles some muxers still emit, whose DSI uses the
             * same layout. */
            else if ((oti == 0x40 || (oti >= 0x66 && oti <= 0x68))
                  && dsi && dsi_size >= 2)
            {
               t->pub.codec              = RMP4_CODEC_AAC;
               t->pub.codec_private      = dsi;
               t->pub.codec_private_size = (size_t)dsi_size;
            }
         }
      }
   }
}

/* ===== sample-table construction ===== */

typedef struct
{
   const uint8_t *stts;  uint64_t stts_size;
   const uint8_t *ctts;  uint64_t ctts_size;
   const uint8_t *stss;  uint64_t stss_size;
   const uint8_t *stsz;  uint64_t stsz_size;
   const uint8_t *stsc;  uint64_t stsc_size;
   const uint8_t *stco;  uint64_t stco_size;
   int            co64;
} rmp4_stbl;

/* Append one sample to a track's parallel arrays, growing them as
 * movie fragments arrive. Returns 0 on allocation or budget failure. */
static int rmp4_track_append(rmp4_itrack *t, uint64_t off, uint32_t size,
      int64_t pts_ns, uint32_t duration, uint8_t key)
{
   if (t->count >= RMP4_MAX_SAMPLES)
      return 0;
   if (t->count >= t->cap)
   {
      uint32_t  ncap = t->cap ? t->cap * 2 : 512;
      uint64_t *noff; uint32_t *nsize; int64_t *npts; uint8_t *nkey;
      if (ncap > RMP4_MAX_SAMPLES) ncap = RMP4_MAX_SAMPLES;
      noff  = (uint64_t*)realloc(t->off,  (size_t)ncap * sizeof(uint64_t));
      if (!noff)
         return 0;
      t->off  = noff;
      nsize = (uint32_t*)realloc(t->size, (size_t)ncap * sizeof(uint32_t));
      if (!nsize)
         return 0;
      t->size = nsize;
      if (t->pub.type == RMP4_TRACK_OTHER)
      {
         nsize = (uint32_t*)realloc(t->duration, (size_t)ncap * sizeof(uint32_t));
         if (!nsize)
            return 0;
         t->duration = nsize;
      }
      npts  = (int64_t*) realloc(t->pts,  (size_t)ncap * sizeof(int64_t));
      if (!npts)
         return 0;
      t->pts  = npts;
      nkey  = (uint8_t*) realloc(t->key,  (size_t)ncap);
      if (!nkey)
         return 0;
      t->key  = nkey;
      t->cap = ncap;
   }
   t->off[t->count]  = off;
   t->size[t->count] = size;
   if (t->duration)
      t->duration[t->count] = duration;
   t->pts[t->count]  = pts_ns;
   t->key[t->count]  = key;
   t->count++;
   return 1;
}

static int rmp4_build_samples(rmp4_itrack *t, const rmp4_stbl *s,
      uint64_t file_len)
{
   uint32_t count, uniform, i, remaining = 0;
   uint32_t nchunks;

   /* --- sizes (stsz) give the authoritative sample count --- */
   if (!s->stsz || s->stsz_size < 12)
      return 1;                      /* no samples (e.g. fragmented)   */
   uniform = rmp4_be32(s->stsz + 4);
   /* QuickTime PCM stsz can count sample frames instead of bytes. */
   if (uniform == 1 && t->pub.codec == RMP4_CODEC_PCM)
      uniform = t->pub.channels * (t->pub.pcm_bits / 8);
   count   = rmp4_be32(s->stsz + 8);
   /* QuickTime counts decoded samples in all three tables. Index
    * whole compressed packets and keep timestamps in media ticks. */
   if (t->pub.codec == RMP4_CODEC_QDM2)
   {
      if (uniform != 1 || count % 2048)
         return 0;
      count /= 2048;
      uniform = rmp4_be32(t->pub.codec_private + 24);
   }
   if (!count)
      return 1;
   /* A-law stores one byte per channel per frame. Index contiguous
    * chunks instead of allocating a sample record for every byte. */
   if (t->pub.pcm_alaw)
   {
      if (uniform != t->pub.channels || !s->stco || s->stco_size < 8 ||
            !s->stts || s->stts_size < 16 || rmp4_be32(s->stts + 4) != 1 ||
            rmp4_be32(s->stts + 8) != count || rmp4_be32(s->stts + 12) != 1)
         return 0;
      remaining = count;
      count = rmp4_be32(s->stco + 4);
      if (!count || count > remaining)
         return 0;
   }
   if (count > RMP4_MAX_SAMPLES)
      return 0;
   if (!uniform && s->stsz_size < 12 + (uint64_t)count * 4)
      return 0;

   t->off  = (uint64_t*)malloc((size_t)count * sizeof(uint64_t));
   t->size = (uint32_t*)malloc((size_t)count * sizeof(uint32_t));
   t->pts  = (int64_t*) malloc((size_t)count * sizeof(int64_t));
   t->key  = (uint8_t*) malloc((size_t)count);
   if (!t->off || !t->size || !t->pts || !t->key)
      return 0;
   if (t->pub.type == RMP4_TRACK_OTHER)
   {
      t->duration = (uint32_t*)calloc(count, sizeof(uint32_t));
      if (!t->duration)
         return 0;
   }
   t->cap = count;

   for (i = 0; i < count; i++)
      t->size[i] = uniform ? uniform : rmp4_be32(s->stsz + 12 + i * 4);

   /* --- offsets: walk chunks via stsc x stco/co64 --- */
   if (!s->stco || s->stco_size < 8 || !s->stsc || s->stsc_size < 8)
      return 0;
   nchunks = rmp4_be32(s->stco + 4);
   {
      uint32_t entsz = s->co64 ? 8 : 4;
      if (s->stco_size < 8 + (uint64_t)nchunks * entsz)
         return 0;
   }
   {
      uint32_t n_stsc = rmp4_be32(s->stsc + 4);
      uint32_t run, sample = 0;
      if (s->stsc_size < 8 + (uint64_t)n_stsc * 12)
         return 0;
      for (run = 0; run < n_stsc && sample < count; run++)
      {
         uint32_t first = rmp4_be32(s->stsc + 8 + run * 12);
         uint32_t per   = rmp4_be32(s->stsc + 8 + run * 12 + 4);
         uint32_t last  = (run + 1 < n_stsc)
               ? rmp4_be32(s->stsc + 8 + (run + 1) * 12) - 1
               : nchunks;
         uint32_t c;
         if (t->pub.codec == RMP4_CODEC_QDM2)
         {
            if (per % 2048) return 0;
            per /= 2048;
         }
         if (first < 1 || last > nchunks || first > last || !per)
            return 0;
         for (c = first; c <= last && sample < count; c++)
         {
            uint64_t off = s->co64
                  ? rmp4_be64(s->stco + 8 + (uint64_t)(c - 1) * 8)
                  : rmp4_be32(s->stco + 8 + (uint64_t)(c - 1) * 4);
            uint32_t k;
            if (t->pub.pcm_alaw)
            {
               if (per > remaining || per > UINT32_MAX / uniform || c != sample + 1)
                  return 0;
               remaining -= per;
               t->off[sample] = off;
               t->size[sample++] = per * uniform;
               continue;
            }
            for (k = 0; k < per && sample < count; k++)
            {
               t->off[sample] = off;
               off           += t->size[sample];
               sample++;
            }
         }
      }
      if (remaining) return 0;
      /* Every stored sample must have received an offset and must lie
       * inside the file; drop the tail past the first bad one. */
      for (i = 0; i < sample; i++)
         if (t->off[i] > file_len || t->size[i] > file_len - t->off[i])
            break;
      /* Limit stts to complete samples before accumulating duration.
       * file_len is the full file size, even for a windowed reader. */
      t->truncated = i < sample;
      t->count = count = i;
   }

   /* --- decode times (stts), then composition offsets (ctts) --- */
   {
      uint64_t dts = 0;
      uint32_t n_ent, e, filled = 0;
      if (!s->stts || s->stts_size < 8)
         return 0;
      n_ent = rmp4_be32(s->stts + 4);
      if (s->stts_size < 8 + (uint64_t)n_ent * 8)
         return 0;
      for (e = 0; e < n_ent && filled < count; e++)
      {
         uint32_t sc = rmp4_be32(s->stts + 8 + e * 8);
         uint32_t sd = rmp4_be32(s->stts + 8 + e * 8 + 4);
         if (t->pub.codec == RMP4_CODEC_QDM2)
         {
            if (sc % 2048 || sd > UINT32_MAX / 2048) return 0;
            sc /= 2048;
            sd *= 2048;
         }
         while (sc-- && filled < count)
         {
            if (t->duration)
               t->duration[filled] = sd;
            if (t->pub.pcm_alaw)
               sd = t->size[filled] / uniform;
            t->pts[filled++] = (int64_t)dts;
            dts             += sd;
         }
      }
      t->sample_ticks = dts;
      while (filled < count)
         t->pts[filled++] = (int64_t)dts;
   }
   if (s->ctts && s->ctts_size >= 8)
   {
      uint32_t n_ent   = rmp4_be32(s->ctts + 4);
      uint32_t e, idx  = 0;
      if (s->ctts_size >= 8 + (uint64_t)n_ent * 8)
      {
         for (e = 0; e < n_ent && idx < count; e++)
         {
            uint32_t sc  = rmp4_be32(s->ctts + 8 + e * 8);
            uint32_t off = rmp4_be32(s->ctts + 8 + e * 8 + 4);
            /* Legacy muxers also write negative offsets in version 0.
             * Treat the high bit as a sign, as established MOV players
             * do: interpreting -1 as UINT32_MAX destroys presentation
             * order and makes a nearby seek decode a large GOP prefix. */
            int64_t soff = off & 0x80000000U
                  ? (int64_t)off - ((int64_t)UINT32_MAX + 1) : (int64_t)off;
            while (sc-- && idx < count)
               t->pts[idx++] += soff;
         }
      }
   }
   for (i = 0; i < count; i++)
      t->pts[i] = rmp4_ticks_to_ns(t->pts[i], t->timescale);

   /* --- key frames (stss); absent means every sample syncs --- */
   if (s->stss && s->stss_size >= 8)
   {
      uint32_t n_ent = rmp4_be32(s->stss + 4);
      uint32_t e;
      memset(t->key, 0, count);
      if (s->stss_size >= 8 + (uint64_t)n_ent * 4)
         for (e = 0; e < n_ent; e++)
         {
            uint32_t sn = rmp4_be32(s->stss + 8 + e * 4);
            if (sn >= 1 && sn <= count)
               t->key[sn - 1] = 1;
         }
   }
   else
      memset(t->key, 1, count);

   return 1;
}

/* ===== moov parsing ===== */

/* Streaming may release the moov pages after parsing. Decoder restarts
 * still need these small configuration records, just as sample tables do. */
static int rmp4_keep_codec_private(rmp4_itrack *t)
{
   uint8_t *copy;
   if (!t->pub.codec_private || !t->pub.codec_private_size
         || t->pub.codec_private == t->opus_head)
      return 1;
   copy = (uint8_t*)malloc(t->pub.codec_private_size);
   if (!copy)
      return 0;
   memcpy(copy, t->pub.codec_private, t->pub.codec_private_size);
   t->codec_private_owned = copy;
   t->pub.codec_private = copy;
   return 1;
}

#ifdef HAVE_RMPEG1
/* VCD tracks may retain the sector EDC and the following sector's
 * sync/address bytes. An address can mimic a PES start code. Borrow
 * only the 2324 data bytes of each such sector. */
static int rmp4_ps_next(rmpeg1_ps_t *ps, const uint8_t *base, size_t len,
      size_t *pos, rmpeg1_ps_packet_t *pkt)
{
   while (!rmpeg1_ps_next(ps, pkt))
   {
      size_t n;
      if (*pos >= len)
         return 0;
      n = len - *pos;
      if (len >= 2356 && !memcmp(base + 2328,
               "\0\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\0", 12)
            && !memcmp(base + 2352, "\0\0\1\xba", 4) && n > 2324)
         n = 2324;
      rmpeg1_ps_reset(ps);
      if (!rmpeg1_ps_borrow(ps, base + *pos, n))
         return 0;
      *pos += n < len - *pos ? 2352 : n;
   }
   return 1;
}

/* Apple's MPEG handler stores a whole program stream in one m1s sample.
 * PES boundaries are unrelated to picture boundaries. Keep audio spans
 * in the source file for rmp3, and join video payloads before looking
 * for picture headers (a start code can straddle two packets). */
static int rmp4_index_ps(rmp4_t *m)
{
   static const unsigned rates[] = {0,24000,24,25,30000,30,50,60000,60};
   static const unsigned hz[] = {44100,48000,32000};
   rmp4_itrack *v = &m->trk[0], *a = &m->trk[1];
   rmpeg1_ps_t *ps;
   rmpeg1_ps_packet_t pkt;
   uint8_t *es;
   size_t pos = 0, i, used = 0, start = 0, prefix = SIZE_MAX;
   unsigned ticks = 1, vid = 0, aid = 0, key = 0;
   uint64_t audio_start = RMPEG1_PS_NO_PTS;
   int ok = 0, picture = 0;

   if (m->num_tracks || m->fragmented || !(ps = rmpeg1_ps_init(0)))
      return 0;
   es = m->ps_video = (uint8_t*)malloc(m->ps_len);
   if (!es)
      goto done;
   /* The wrapper's edit list and mdhd describe the original full
    * stream. Use the actual indexed sample clocks for both tracks. */
   v->timescale = 0;
   v->play_edit_known = 0;
   v->pub.media_skip = 0;
   v->pub.presentation_delay_ns = 0;
   v->pub.type = RMP4_TRACK_VIDEO;
   v->pub.codec = RMP4_CODEC_MPEG_VIDEO;
   v->pub.number = 1;
   v->pub.presentation_duration_ns = -1;
   memcpy(v->pub.codec_id, "m1s ", 5);
   a->pub.type = RMP4_TRACK_AUDIO;
   a->pub.codec = RMP4_CODEC_MPEG_AUDIO;
   a->pub.number = 2;
   a->pub.presentation_duration_ns = -1;
   memcpy(a->pub.codec_id, "m12a", 5);
   a->timescale = 90000;
   a->pub.index_end = m->ps_off + m->ps_len;
   while (rmp4_ps_next(ps, m->buf + m->ps_off, m->ps_len, &pos, &pkt))
   {
      if (!pkt.size)
         continue;
      if (pkt.type == RMPEG1_PS_VIDEO && (!vid || pkt.stream_id == vid))
      {
         vid = pkt.stream_id;
         if (pkt.size > m->ps_len - used)
            goto done;
         memcpy(es + used, pkt.data, pkt.size);
         used += pkt.size;
      }
      else if (pkt.type == RMPEG1_PS_AUDIO && (!aid || pkt.stream_id == aid))
      {
         if (!aid)
         {
            unsigned rate;
            if (pkt.size < 4 || pkt.data[0] != 255 ||
                  (pkt.data[1] & 0xfe) != 0xfc)
               continue;
            rate = (pkt.data[2] >> 2) & 3;
            if (rate == 3)
               continue;
            a->pub.sample_rate = hz[rate];
            a->pub.channels = pkt.data[3] >> 6 == 3 ? 1 : 2;
            aid = pkt.stream_id;
         }
         if (pkt.pts != RMPEG1_PS_NO_PTS)
         {
            if (audio_start == RMPEG1_PS_NO_PTS)
               audio_start = pkt.pts;
            a->sample_ticks = (pkt.pts - audio_start) & (((uint64_t)1 << 33) - 1);
         }
         if (!rmp4_track_append(a, pkt.data - m->buf, (uint32_t)pkt.size,
                  rmp4_ticks_to_ns(a->sample_ticks, 90000), 0, 1))
            goto done;
      }
   }

   for (i = 0; i + 6 <= used; i++)
   {
      uint8_t code;
      if (es[i] || es[i+1] || es[i+2] != 1)
         continue;
      code = es[i+3];
      if (code == 0xb3 || code == 0xb8)
      {
         if (prefix == SIZE_MAX)
            prefix = i;
         if (code == 0xb3 && !v->timescale && i + 8 <= used)
         {
            unsigned rate = es[i+7] & 15;
            if (!rate || rate > 8)
               goto done;
            v->timescale = rates[rate];
            ticks = v->timescale > 1000 ? 1001 : 1;
            v->pub.width = es[i+4] * 16 + (es[i+5] >> 4);
            v->pub.height = (es[i+5] & 15) * 256 + es[i+6];
         }
      }
      else if (!code && v->timescale)
      {
         size_t end = prefix == SIZE_MAX ? i : prefix;
         if (picture)
         {
            if (!rmp4_track_append(v, start, (uint32_t)(end-start),
                     rmp4_ticks_to_ns(v->sample_ticks, v->timescale), 0, key))
               goto done;
            v->sample_ticks += ticks;
         }
         start = end;
         prefix = SIZE_MAX;
         key = ((es[i+5] >> 3) & 7) == 1;
         picture = 1;
      }
   }
   /* In a cut stream only a subsequent picture proves the previous
    * one complete. Never send the dangling prefix to the decoder. */
   if (picture && !v->truncated)
   {
      if (!rmp4_track_append(v, start, (uint32_t)(used-start),
               rmp4_ticks_to_ns(v->sample_ticks, v->timescale), 0, key))
         goto done;
      v->sample_ticks += ticks;
   }
   if (!v->count || !v->pub.width || !v->pub.height)
      goto done;
   /* Translate picture starts back to file positions. The ordinary
    * sample-span and window APIs must continue to use file offsets. */
   m->ps_pos = (uint32_t*)malloc((v->count + 1) * sizeof(uint32_t));
   if (!m->ps_pos)
      goto done;
   rmpeg1_ps_reset(ps);
   pos = 0;
   i = 0;
   used = 0;
   while (i < v->count && rmp4_ps_next(ps, m->buf + m->ps_off, m->ps_len, &pos, &pkt))
   {
      if (pkt.stream_id != vid)
         continue;
      while (i < v->count && v->off[i] < used + pkt.size)
      {
         m->ps_pos[i] = (uint32_t)v->off[i];
         v->off[i] = (pkt.data - m->buf) + (v->off[i] - used);
         if (i)
            v->size[i-1] = (uint32_t)(v->off[i] - v->off[i-1]);
         i++;
      }
      used += pkt.size;
   }
   if (i != v->count)
      goto done;
   m->ps_pos[i] = m->ps_pos[i-1] + v->size[i-1];
   v->size[i-1] = (uint32_t)(m->ps_off + m->ps_len - v->off[i-1]);
   m->num_tracks = a->count ? 2 : 1;
   ok = 1;
done:
   rmpeg1_ps_free(ps);
   return ok;
}
#endif

static RMP4_NOINLINE void rmp4_parse_trak(rmp4_t *m, const uint8_t *body, uint64_t size)
{
   rmp4_box mdia, mdhd, hdlr, minf, stbl, b;
   rmp4_itrack *t;
   struct rmp4_language *language;
   rmp4_stbl tabs;
   uint64_t pos, next;

   if (m->num_tracks >= RMP4_MAX_TRACKS)
      return;
   if (!rmp4_find_child(body, size, RMP4_FOURCC('m','d','i','a'), &mdia))
      return;
   if (!rmp4_find_child(mdia.body, mdia.size,
         RMP4_FOURCC('m','d','h','d'), &mdhd))
      return;
   if (!rmp4_find_child(mdia.body, mdia.size,
         RMP4_FOURCC('h','d','l','r'), &hdlr))
      return;
   if (!rmp4_find_child(mdia.body, mdia.size,
         RMP4_FOURCC('m','i','n','f'), &minf))
      return;
   if (!rmp4_find_child(minf.body, minf.size,
         RMP4_FOURCC('s','t','b','l'), &stbl))
      return;

   t = &m->trk[m->num_tracks];
   memset(t, 0, sizeof(*t));
   language = &m->language[m->num_tracks];
   memset(language, 0, sizeof(*language));
   t->pub.presentation_duration_ns = -1;
   t->pub.number = m->num_tracks + 1;

   /* The common edit is a unity-rate priming trim, optionally after
    * one empty edit delaying this track in movie time. Keep ticks until
    * mvhd is known: moov children may arrive in either order. */
   if (rmp4_find_child(body, size, RMP4_FOURCC('e','d','t','s'), &b))
   {
      rmp4_box elst;
      if (rmp4_find_child(b.body, b.size,
            RMP4_FOURCC('e','l','s','t'), &elst) && elst.size >= 8)
      {
         unsigned version = elst.body[0];
         uint32_t count = rmp4_be32(elst.body + 4);
         size_t entry = version ? 20 : 12;
         if (version <= 1 && (count == 1 || count == 2)
               && elst.size >= 8 + count * entry)
         {
            const uint8_t *first = elst.body + 8;
            const uint8_t *last = first + (count - 1) * entry;
            uint64_t media = version ? rmp4_be64(last + 8) : rmp4_be32(last + 4);
            uint64_t empty = 0;
            uint64_t play = version ? rmp4_be64(last) : rmp4_be32(last);
            int valid = rmp4_be32(last + entry - 4) == 0x00010000u;
            if (count == 2)
            {
               uint64_t first_media = version ? rmp4_be64(first + 8) : rmp4_be32(first + 4);
               empty = version ? rmp4_be64(first) : rmp4_be32(first);
               if (first_media != (version ? (uint64_t)-1 : (uint64_t)0xffffffffu)
                     || rmp4_be32(first + entry - 4) != 0x00010000u)
                  valid = 0;
            }
            if ((version && (media >> 63 || empty >> 63 || play >> 63))
                  || (!version && media > 0x7fffffffu)) valid = 0;
            if (valid)
            {
               t->pub.media_skip = media;
               t->empty_edit_ticks = empty;
               t->play_edit_ticks = play;
               t->play_edit_known = 1;
            }
         }
      }
   }

   /* tkhd carries the official track_ID; go find it if present. */
   if (rmp4_find_child(body, size, RMP4_FOURCC('t','k','h','d'), &b)
       && b.size >= 4)
   {
      uint64_t idoff = (b.body[0] == 1) ? 20 : 12;
      if (b.size >= idoff + 4)
         t->pub.number = (int)rmp4_be32(b.body + idoff);
   }

   /* mdhd: media timescale (v0 at 12, v1 at 20). */
   if (mdhd.size >= 4)
   {
      uint64_t off = (mdhd.body[0] == 1) ? 20 : 12;
      if (mdhd.size >= off + 4)
         t->timescale = rmp4_be32(mdhd.body + off);
   }
   if (!t->timescale)
      return;
   if (mdhd.size >= 4 && mdhd.body[0] <= 1)
   {
      uint64_t off = mdhd.body[0] ? 32 : 20;
      if (mdhd.size >= off + 2)
      {
         language->value = mdhd.body + off;
         language->length = 2;
         language->kind = RMP4_LANGUAGE_MDHD;
      }
   }
   if (rmp4_find_child(mdia.body, mdia.size, RMP4_FOURCC('e','l','n','g'), &b)
         && b.size >= 4 && !rmp4_be32(b.body))
   {
      language->value = b.body + 4;
      language->length = (size_t)(b.size - 4);
      language->kind = RMP4_LANGUAGE_BCP47;
   }

   /* hdlr: handler_type at offset 8 of the payload. */
   if (hdlr.size >= 12)
   {
      uint32_t h = rmp4_be32(hdlr.body + 8);
      if (h == RMP4_FOURCC('v','i','d','e'))
         t->pub.type = RMP4_TRACK_VIDEO;
      else if (h == RMP4_FOURCC('s','o','u','n'))
         t->pub.type = RMP4_TRACK_AUDIO;
      else
         t->pub.type = RMP4_TRACK_OTHER;
   }
   else
      return;

   if (rmp4_find_child(stbl.body, stbl.size,
         RMP4_FOURCC('s','t','s','d'), &b))
      rmp4_parse_stsd(t, b.body, b.size);

   if (!memcmp(t->pub.codec_id, "QDM2", 4) && t->pub.codec != RMP4_CODEC_QDM2)
      return;

#ifdef HAVE_RMPEG1
   if (hdlr.size >= 12 && !memcmp(hdlr.body + 8, "MPEG", 4)
         && !memcmp(t->pub.codec_id, "m1s ", 4))
   {
      uint32_t declared;
      size_t off;
      if (!rmp4_find_child(stbl.body, stbl.size,
               RMP4_FOURCC('s','t','c','o'), &b) || b.size < 12
            || rmp4_be32(b.body + 4) != 1)
         return;
      off = rmp4_be32(b.body + 8);
      if (off >= m->len || !rmp4_find_child(stbl.body, stbl.size,
               RMP4_FOURCC('s','t','s','z'), &b) || b.size < 12
            || rmp4_be32(b.body + 8) != 1)
         return;
      declared = rmp4_be32(b.body + 4);
      if (!declared && b.size >= 16)
         declared = rmp4_be32(b.body + 12);
      m->ps_off = off;
      m->ps_len = declared > m->len - off ? m->len - off : declared;
      t->truncated = declared > m->ps_len;
      return;
   }
#endif

   /* Collect the sample tables. */
   memset(&tabs, 0, sizeof(tabs));
   pos = 0;
   while (pos < stbl.size && rmp4_box_at(stbl.body, stbl.size, pos, &b, &next))
   {
      switch (b.type)
      {
         case RMP4_FOURCC('s','t','t','s'):
            tabs.stts = b.body; tabs.stts_size = b.size; break;
         case RMP4_FOURCC('c','t','t','s'):
            tabs.ctts = b.body; tabs.ctts_size = b.size; break;
         case RMP4_FOURCC('s','t','s','s'):
            tabs.stss = b.body; tabs.stss_size = b.size; break;
         case RMP4_FOURCC('s','t','s','z'):
            tabs.stsz = b.body; tabs.stsz_size = b.size; break;
         case RMP4_FOURCC('s','t','s','c'):
            tabs.stsc = b.body; tabs.stsc_size = b.size; break;
         case RMP4_FOURCC('s','t','c','o'):
            tabs.stco = b.body; tabs.stco_size = b.size; tabs.co64 = 0;
            break;
         case RMP4_FOURCC('c','o','6','4'):
            tabs.stco = b.body; tabs.stco_size = b.size; tabs.co64 = 1;
            break;
         default:
            break;
      }
      if (next <= pos)
         break;
      pos = next;
   }

   if (!rmp4_build_samples(t, &tabs, (uint64_t)m->len)
         || !rmp4_keep_codec_private(t))
   {
      free(t->off);  t->off  = NULL;
      free(t->size); t->size = NULL;
      free(t->duration); t->duration = NULL;
      free(t->pts);  t->pts  = NULL;
      free(t->key);  t->key  = NULL;
      t->count = 0;
      return;
   }
   m->num_tracks++;
}

static int rmp4_parse_moov(rmp4_t *m, const uint8_t *body, uint64_t size)
{
   uint64_t pos = 0, next;
   rmp4_box b;
   rmp4_box mvex;
   int have_mvhd = 0;

   mvex.body = NULL; mvex.size = 0; mvex.type = 0;

   while (pos < size && rmp4_box_at(body, size, pos, &b, &next))
   {
      if (b.type == RMP4_FOURCC('m','v','h','d') && b.size >= 4)
      {
         if (b.body[0] == 1)
         {
            if (b.size >= 32)
            {
               m->movie_timescale = rmp4_be32(b.body + 20);
               m->movie_duration  = rmp4_be64(b.body + 24);
            }
         }
         else if (b.size >= 24)
         {
            m->movie_timescale = rmp4_be32(b.body + 12);
            m->movie_duration  = rmp4_be32(b.body + 16);
         }
         have_mvhd = 1;
      }
      else if (b.type == RMP4_FOURCC('t','r','a','k'))
         rmp4_parse_trak(m, b.body, b.size);
      else if (b.type == RMP4_FOURCC('m','v','e','x'))
         mvex = b;
      if (next <= pos)
         break;
      pos = next;
   }
   {
      int i;
      for (i = 0; i < m->num_tracks; i++)
      {
         unsigned part;
         for (part = 0; part < 2; part++)
         {
            uint64_t ticks = part ? m->trk[i].play_edit_ticks
               : m->trk[i].empty_edit_ticks;
            uint64_t seconds, fraction, limit = (~(uint64_t)0) >> 1;
            if (part ? !m->trk[i].play_edit_known : !ticks) continue;
            if (!m->movie_timescale) return 0;
            seconds = ticks / m->movie_timescale;
            fraction = (ticks % m->movie_timescale) * 1000000000u / m->movie_timescale;
            if (seconds > limit / 1000000000u) return 0;
            seconds *= 1000000000u;
            if (seconds > limit - fraction) return 0;
            if (part)
               m->trk[i].pub.presentation_duration_ns = (int64_t)(seconds + fraction);
            else
               m->trk[i].pub.presentation_delay_ns = (int64_t)(seconds + fraction);
         }
      }
   }
   /* mvex marks a fragmented movie; its trex boxes carry per-track
    * defaults the fragments inherit. Applied after the walk since box
    * order inside moov is free. */
   if (mvex.body)
   {
      uint64_t tp = 0, tn;
      rmp4_box tx;
      m->fragmented = 1;
      while (tp < mvex.size && rmp4_box_at(mvex.body, mvex.size, tp, &tx, &tn))
      {
         if (tx.type == RMP4_FOURCC('t','r','e','x') && tx.size >= 24)
         {
            uint32_t tid = rmp4_be32(tx.body + 4);
            int i;
            for (i = 0; i < m->num_tracks; i++)
               if (m->trk[i].pub.number == (int)tid)
               {
                  m->trk[i].trex_dur   = rmp4_be32(tx.body + 12);
                  m->trk[i].trex_size  = rmp4_be32(tx.body + 16);
                  m->trk[i].trex_flags = rmp4_be32(tx.body + 20);
                  break;
               }
         }
         if (tn <= tp)
            break;
         tp = tn;
      }
   }
   return have_mvhd || m->num_tracks > 0;
}

/* ===== movie fragments (moof/traf/trun, 14496-12 8.8) ===== */

/* One traf: tfhd picks the track and its defaults, tfdt (re)bases the
 * decode time, each trun appends a run of samples. */
static void rmp4_parse_traf(rmp4_t *m, const uint8_t *body, uint64_t size,
      uint64_t moof_pos)
{
   uint64_t pos = 0, next;
   rmp4_box b;
   rmp4_itrack *t = NULL;
   uint64_t base = moof_pos;      /* default-base-is-moof and legacy   */
   uint32_t dflt_dur = 0, dflt_size = 0, dflt_flags = 0;
   uint64_t doff = 0;
   int      have_doff = 0;

   while (pos < size && rmp4_box_at(body, size, pos, &b, &next))
   {
      if (b.type == RMP4_FOURCC('t','f','h','d') && b.size >= 8)
      {
         uint32_t f   = rmp4_be32(b.body) & 0xffffff;
         uint32_t tid = rmp4_be32(b.body + 4);
         uint64_t off = 8;
         int i;
         t = NULL;
         for (i = 0; i < m->num_tracks; i++)
            if (m->trk[i].pub.number == (int)tid)
            { t = &m->trk[i]; break; }
         if (!t)
            return;
         dflt_dur   = t->trex_dur;
         dflt_size  = t->trex_size;
         dflt_flags = t->trex_flags;
         if (f & 0x000001)              /* base-data-offset            */
         {
            if (b.size < off + 8) return;
            base = rmp4_be64(b.body + off); off += 8;
         }
         if (f & 0x000002) off += 4;    /* sample-description-index    */
         if (f & 0x000008)              /* default-sample-duration     */
         {
            if (b.size < off + 4) return;
            dflt_dur = rmp4_be32(b.body + off); off += 4;
         }
         if (f & 0x000010)              /* default-sample-size         */
         {
            if (b.size < off + 4) return;
            dflt_size = rmp4_be32(b.body + off); off += 4;
         }
         if (f & 0x000020)              /* default-sample-flags        */
         {
            if (b.size < off + 4) return;
            dflt_flags = rmp4_be32(b.body + off);
         }
      }
      else if (b.type == RMP4_FOURCC('t','f','d','t') && t && b.size >= 8)
      {
         if (b.body[0] == 1 && b.size >= 12)
            t->frag_dts = rmp4_be64(b.body + 4);
         else
            t->frag_dts = rmp4_be32(b.body + 4);
      }
      else if (b.type == RMP4_FOURCC('t','r','u','n') && t && b.size >= 8)
      {
         uint32_t f = rmp4_be32(b.body) & 0xffffff;
         int      v = b.body[0];
         uint32_t n = rmp4_be32(b.body + 4);
         uint64_t off = 8;
         uint32_t first_flags = 0;
         int      have_first = 0;
         uint32_t i;
         if (f & 0x000001)              /* data-offset (signed)        */
         {
            if (b.size < off + 4) return;
            doff = base + (uint64_t)(int64_t)(int32_t)rmp4_be32(b.body + off);
            off += 4;
            have_doff = 1;
         }
         else if (!have_doff)
         {
            doff = base;
            have_doff = 1;
         }
         if (f & 0x000004)              /* first-sample-flags          */
         {
            if (b.size < off + 4) return;
            first_flags = rmp4_be32(b.body + off); off += 4;
            have_first  = 1;
         }
         /* No per-sample fields: n samples of the default size. Of
          * no size, there is nothing to append, only their time to
          * pass - and n is the file's to choose, up to 2^32-1. */
         if (!(f & 0x000F00) && !dflt_size)
         {
            t->frag_dts += (uint64_t)n * dflt_dur;
            n            = 0;
         }
         for (i = 0; i < n; i++)
         {
            uint32_t dur = dflt_dur, sz = dflt_size, fl = dflt_flags;
            int32_t  cts = 0;
            int64_t  pts;
            if (f & 0x000100)
            {
               if (b.size < off + 4) return;
               dur = rmp4_be32(b.body + off); off += 4;
            }
            if (f & 0x000200)
            {
               if (b.size < off + 4) return;
               sz = rmp4_be32(b.body + off); off += 4;
            }
            if (f & 0x000400)
            {
               if (b.size < off + 4) return;
               fl = rmp4_be32(b.body + off); off += 4;
            }
            if (f & 0x000800)
            {
               if (b.size < off + 4) return;
               cts = (int32_t)rmp4_be32(b.body + off); off += 4;
               if (v == 0 && cts < 0)   /* v0 offsets are unsigned     */
                  cts = 0;
            }
            if (i == 0 && have_first)
               fl = first_flags;
            pts = rmp4_ticks_to_ns(
                  (int64_t)t->frag_dts + cts, t->timescale);
            if (sz)
            {
               /* A fragment can supply a 64-bit base offset. Check the
                * range before adding, or the end offset can wrap. */
               if (doff > (uint64_t)m->len
                     || sz > (uint64_t)m->len - doff)
                  return;
               if (!rmp4_track_append(t, doff, sz, pts, dur,
                        (uint8_t)!((fl >> 16) & 1)))
               {
                  m->sample_error = 1;
                  return;
               }
            }
            doff        += sz;
            t->frag_dts += dur;
         }
      }
      if (next <= pos)
         break;
      pos = next;
   }
}

static void rmp4_parse_moof(rmp4_t *m, const uint8_t *body, uint64_t size,
      uint64_t moof_pos)
{
   uint64_t pos = 0, next;
   rmp4_box b;
   while (pos < size && rmp4_box_at(body, size, pos, &b, &next))
   {
      if (b.type == RMP4_FOURCC('t','r','a','f'))
         rmp4_parse_traf(m, b.body, b.size, moof_pos);
      if (m->sample_error)
         return;
      if (next <= pos)
         break;
      pos = next;
   }
}

/* ===== public API ===== */

/* Index resident fragment headers without touching intervening media. */
static void rmp4_scan_fragments(rmp4_t *m)
{
   unsigned budget = 64;
   m->fragment_need_lo = m->fragment_need_hi = 0;
   while (m->fragment_pos < m->len && budget--)
   {
      uint64_t pos = m->fragment_pos, next;
      uint64_t header_end = pos + (m->len - pos < 16 ? m->len - pos : 16);
      rmp4_box b;
      if (header_end > m->avail)
      {
         m->fragment_need_lo = (size_t)pos;
         m->fragment_need_hi = (size_t)header_end;
         return;
      }
      if (!rmp4_box_at(m->buf, m->len, pos, &b, &next) || next <= pos)
      { m->sample_error = 1; return; }
      if (b.type == RMP4_FOURCC('m','o','o','f'))
      {
         if (next > m->avail)
         {
            m->fragment_need_lo = (size_t)pos;
            m->fragment_need_hi = (size_t)next;
            return;
         }
         rmp4_parse_moof(m, b.body, b.size, pos);
         if (m->sample_error) return;
      }
      m->fragment_pos = next;
   }
   if (m->fragment_pos < m->len)
   {
      m->fragment_need_lo = (size_t)m->fragment_pos;
      m->fragment_need_hi = m->fragment_need_lo +
         (m->len - m->fragment_need_lo < 16 ? m->len - m->fragment_need_lo : 16);
   }
}

/* FLV carries a timestamp and size on each tag. Reuse the sample
 * index for seeking and leave compressed data in the source buffer. */
static int rmp4_index_flv(rmp4_t *m)
{
   rmp4_itrack *v = &m->trk[0], *a = &m->trk[1];
   size_t pos = rmp4_be32(m->buf + 5);
   if (pos < 9 || pos > m->len - 4)
      return 0;
   pos += 4;
   v->pub.type = RMP4_TRACK_VIDEO;
   v->pub.codec = RMP4_CODEC_SPARK;
   v->pub.number = 1;
   memcpy(v->pub.codec_id, "FLV1", 5);
   a->pub.type = RMP4_TRACK_AUDIO;
   a->pub.codec = RMP4_CODEC_MPEG_AUDIO;
   a->pub.number = 2;
   memcpy(a->pub.codec_id, ".mp3", 5);
   a->pub.presentation_duration_ns = v->pub.presentation_duration_ns = -1;
   a->pub.index_end = m->len; /* Audio also needs the interleaved tag index. */
   a->timescale = v->timescale = 1000;
   while (m->len - pos >= 15)
   {
      const uint8_t *p = m->buf + pos;
      uint32_t len = rmp4_be32(p) & 0xffffff;
      uint32_t ms = (rmp4_be32(p + 4) >> 8) | ((uint32_t)p[7] << 24);
      rmp4_itrack *t = NULL;
      if (len > m->len - pos - 15)
         break;
      if (*p == 9 && len > 1 && (p[11] >> 4) != 5)
      {
         if ((p[11] & 15) != 2)
            return 0;
         if (!v->count && !rspark_size(p + 12, len - 1,
                  &v->pub.width, &v->pub.height))
            return 0;
         t = v;
      }
      else if (*p == 8 && len > 1 && (p[11] >> 4) == 2)
      {
         static const unsigned rates[] = {5512, 11025, 22050, 44100};
         a->pub.sample_rate = rates[(p[11] >> 2) & 3];
         a->pub.channels = 1 + (p[11] & 1);
         t = a;
      }
      if (t)
      {
         int64_t pts = (int64_t)ms * 1000000;
         if (t->count && pts < t->pts[t->count - 1])
            return 0;
         t->sample_ticks = (uint64_t)ms +
               (t->count ? ms - t->pts[t->count - 1] / 1000000 : 1);
         if (!rmp4_track_append(t, pos + 12, len - 1, pts, 0,
                  t == a || (p[11] >> 4) == 1))
            return 0;
      }
      pos += 15 + len;
   }
   m->num_tracks = a->count ? 2 : 1;
   return v->count != 0;
}

rmp4_t *rmp4_open_memory_avail(const uint8_t *data, size_t size,
      size_t avail, int *need_more, size_t *need_lo, size_t *need_hi)
{
   rmp4_t  *m;
   uint64_t pos = 0, next;
   rmp4_box b;
   int      seen_known = 0, have_moov = 0, hit_wall = 0;
   uint64_t want_lo = 0, want_hi = 0;

   if (need_more)
      *need_more = 0;
   if (need_lo)
      *need_lo = 0;
   if (need_hi)
      *need_hi = 0;
   if (avail > size)
      avail = size;
   if (!data || size < 16)
      return NULL;

   if (!(m = (rmp4_t*)calloc(1, sizeof(*m))))
      return NULL;
   m->buf   = data;
   m->len   = size;
   m->avail = avail;

   /* FLV has no separate packet directory. Wait for the complete
    * range before scanning interleaved tag headers. */
   if (avail >= 4 && !memcmp(data, "FLV\1", 4))
   {
      if (avail < size)
      {
         if (need_more) *need_more = 1;
         if (need_hi) *need_hi = size;
      }
      else if (rmp4_index_flv(m))
         return m;
      rmp4_close(m);
      return NULL;
   }

   /* The top-level walk dereferences only box headers; bodies are
    * skipped arithmetically, so an mdat crossing the available prefix
    * costs nothing to hop over and a trailing moov becomes reachable
    * exactly when its bytes arrive.  Box sizes are validated against
    * the full file length; only actual reads (headers, and the moov
    * body when parsed) are gated on the prefix. */
   while (pos < size)
   {
      /* Gate BEFORE parsing: the box header read below must lie
       * wholly within the available prefix (16 covers the largest
       * header; at worst this costs one extra retry near the wall,
       * never a read past it). */
      if (avail < size && pos + 16 > avail)
      {
         /* the walk needs exactly this header; reporting the range
          * lets a windowed caller commit it without reading the
          * skipped body bytes in between */
         want_lo = pos; want_hi = pos + 16;
         hit_wall = 1; break;
      }
      if (!rmp4_box_at(data, (uint64_t)size, pos, &b, &next))
         break;
      switch (b.type)
      {
         case RMP4_FOURCC('f','t','y','p'):
         case RMP4_FOURCC('m','d','a','t'):
         case RMP4_FOURCC('f','r','e','e'):
         case RMP4_FOURCC('s','k','i','p'):
         case RMP4_FOURCC('w','i','d','e'):
         case RMP4_FOURCC('m','o','o','f'):
            seen_known = 1;
            break;
         case RMP4_FOURCC('m','o','o','v'):
            seen_known = 1;
            if ((uint64_t)(b.body - data) + b.size > avail)
            {
               want_lo = (uint64_t)(b.body - data) - 16;
               want_hi = (uint64_t)(b.body - data) + b.size;
               hit_wall = 1; break;    /* moov body still arriving */
            }
            if (rmp4_parse_moov(m, b.body, b.size))
               have_moov = 1;
            break;
         default:
            break;
      }
      if (hit_wall || have_moov)
         break;
      if (next <= pos)
         break;
      pos = next;
   }

   if (!have_moov)
   {
      rmp4_close(m);
      if ((hit_wall || avail < size) && need_more)
      {
         *need_more = 1;
         if (hit_wall && want_hi > want_lo && want_hi <= (uint64_t)size)
         {
            if (need_lo)
               *need_lo = (size_t)want_lo;
            if (need_hi)
               *need_hi = (size_t)want_hi;
         }
      }
      return NULL;
   }
   if (!seen_known)
   {
      rmp4_close(m);
      return NULL;
   }

#ifdef HAVE_RMPEG1
   /* A trailing moov may be a sparse island above unread media.
    * Only index a PS following the movie header. */
   if (m->ps_len && !m->num_tracks)
   {
      size_t end = m->ps_off + m->ps_len;
      /* A program stream has no MOV picture index. Bound the work
       * and require its complete byte range before scanning packets. */
      if (m->ps_off < next || m->ps_len > 128u * 1024u * 1024u
            || end > avail || !rmp4_index_ps(m))
      {
         if (m->ps_off >= next && end > avail && m->ps_len <= 128u * 1024u * 1024u)
         {
            if (need_more) *need_more = 1;
            if (need_lo) *need_lo = m->ps_off;
            if (need_hi) *need_hi = end;
         }
         rmp4_close(m);
         return NULL;
      }
   }
#endif
   /* Fragmented movies keep their samples in moof boxes following the
    * (usually empty) moov; walk them now that the tracks and their
    * trex defaults exist. */
   if (m->fragmented)
   {
      do
      {
         rmp4_scan_fragments(m);
         if (m->sample_error) { rmp4_close(m); return NULL; }
      } while (avail == size && m->fragment_pos < size);
   }
   return m;
}

rmp4_t *rmp4_open_memory(const uint8_t *data, size_t size)
{
   return rmp4_open_memory_avail(data, size, size, NULL, NULL, NULL);
}

const int64_t *rmp4_track_pts(const rmp4_t *m, int track, uint32_t *count)
{
   if (!m || track < 0 || track >= m->num_tracks)
      return NULL;
   if (count)
      *count = m->trk[track].count;
   return m->trk[track].pts;
}

int rmp4_track_sample_key(const rmp4_t *m, int track, uint32_t sample)
{
   if (!m || track < 0 || track >= m->num_tracks
         || sample >= m->trk[track].count)
      return -1;
   return m->trk[track].key[sample] ? 1 : 0;
}

int rmp4_track_sample_span(const rmp4_t *m, int track, uint32_t sample,
      size_t *begin, size_t *end)
{
   const rmp4_itrack *t;
   if (!m || !begin || !end || track < 0 || track >= m->num_tracks)
      return 0;
   t = &m->trk[track];
   if (sample >= t->count || t->off[sample] > (uint64_t)m->len
         || t->size[sample] > (uint64_t)m->len - t->off[sample])
      return 0;
   *begin = (size_t)t->off[sample];
   *end   = *begin + t->size[sample];
   return 1;
}

int64_t rmp4_track_text_duration(const rmp4_t *m, int track, uint32_t sample)
{
   const rmp4_itrack *t;
   if (!m || track < 0 || track >= m->num_tracks)
      return -1;
   t = &m->trk[track];
   if (!t->duration || sample >= t->count)
      return -1;
   return rmp4_ticks_to_ns(t->duration[sample], t->timescale);
}

int rmp4_track_text_time(const rmp4_t *m, int track, uint32_t sample,
      int64_t *start, int64_t *end)
{
   const rmp4_itrack *t;
   int64_t duration, first, last, skip, delay;
   uint64_t seconds, fraction, limit = (~(uint64_t)0) >> 1;
   if (!start || !end || (duration = rmp4_track_text_duration(m, track, sample)) < 0)
      return 0;
   t = &m->trk[track];
   if (!t->timescale)
      return 0;
   seconds = t->pub.media_skip / t->timescale;
   fraction = (t->pub.media_skip % t->timescale) * 1000000000u / t->timescale;
   if (seconds > limit / 1000000000u
         || seconds * 1000000000u > limit - fraction)
      return 0;
   skip = (int64_t)(seconds * 1000000000u + fraction);
   first = t->pts[sample];
   if (first < -(int64_t)limit + skip
         || first > (int64_t)limit - duration)
      return 0;
   last = first + duration - skip;
   first -= skip;
   if (first < 0) first = 0;
   if (last < 0) last = 0;
   if (t->pub.presentation_duration_ns >= 0)
   {
      if (first > t->pub.presentation_duration_ns)
         first = t->pub.presentation_duration_ns;
      if (last > t->pub.presentation_duration_ns)
         last = t->pub.presentation_duration_ns;
   }
   delay = t->pub.presentation_delay_ns;
   if (delay < 0 || last > (int64_t)limit - delay)
      return 0;
   *start = first + delay;
   *end = last + delay;
   return 1;
}

int rmp4_select_track_sample(rmp4_t *m, int track, uint32_t sample)
{
   rmp4_itrack *t;
   int i;
   if (!m || track < 0 || track >= m->num_tracks)
      return 0;
   t = &m->trk[track];
   if (sample >= t->count || t->off[sample] > (uint64_t)m->len
         || t->size[sample] > (uint64_t)m->len - t->off[sample])
      return 0;
   for (i = 0; i < m->num_tracks; i++)
      m->trk[i].cursor = i == track ? sample : m->trk[i].count;
   m->media_max_end = t->off[sample];
   return 1;
}

void rmp4_set_avail(rmp4_t *m, size_t avail)
{
   if (!m)
      return;
   if (avail > m->len)
      avail = m->len;
   /* An exact store, not a raise.  "Bytes never un-arrive" was a
    * growing-buffer model; a windowed caller's bound is "readable
    * right now", and its bytes do un-arrive - the feeder decommits
    * behind the consumer and rewinds the window at a loop.  Refusing
    * to lower left the bound at its high-water mark, admitting reads
    * of pages the window had taken back: the bound would then wave
    * through a packet on unpopulated pages, and the decoder faulted
    * inside its bitstream reader.  A caller with a growth-only source
    * simply never lowers, so it loses nothing here. */
   m->avail = avail;
}

void rmp4_close(rmp4_t *m)
{
   int i;
   if (!m)
      return;
   for (i = 0; i < RMP4_MAX_TRACKS; i++)
   {
      free(m->trk[i].off);
      free(m->trk[i].size);
      free(m->trk[i].duration);
      free(m->trk[i].pts);
      free(m->trk[i].key);
      free(m->trk[i].codec_private_owned);
   }
#ifdef HAVE_RMPEG1
   free(m->ps_video);
   free(m->ps_pos);
#endif
   free(m);
}

int rmp4_index_complete(const rmp4_t *m)
{
   return m && (!m->fragmented || m->fragment_pos >= m->len);
}

int rmp4_num_tracks(const rmp4_t *m)
{
   return m ? m->num_tracks : 0;
}

size_t rmp4_media_floor(const rmp4_t *m)
{
   size_t lo = (size_t)-1;
   int i;
   if (!m)
      return 0;
   for (i = 0; i < m->num_tracks; i++)
      if (m->trk[i].count > 0 && (size_t)m->trk[i].off[0] < lo)
         lo = (size_t)m->trk[i].off[0];
   return lo == (size_t)-1 ? 0 : lo;
}

size_t rmp4_consumed(const rmp4_t *m)
{
   return m ? (size_t)m->media_max_end : 0;
}

const rmp4_track *rmp4_get_track(const rmp4_t *m, int index)
{
   if (!m || index < 0 || index >= m->num_tracks)
      return NULL;
   return &m->trk[index].pub;
}

const uint8_t *rmp4_get_track_language(const rmp4_t *m, int index,
      size_t *length, enum rmp4_language_kind *kind)
{
   const struct rmp4_language *language;
   if (length) *length = 0;
   if (kind) *kind = RMP4_LANGUAGE_NONE;
   if (!m || index < 0 || index >= m->num_tracks) return NULL;
   language = &m->language[index];
   if (length) *length = language->length;
   if (kind) *kind = language->kind;
   return language->value;
}

int64_t rmp4_duration_ns(const rmp4_t *m)
{
   int64_t duration = 0, declared;
   int i, truncated = 0;
   if (!m) return 0;
   if (!m->fragmented)
      for (i = 0; i < m->num_tracks; i++)
         if (m->trk[i].truncated && (m->trk[i].pub.type == RMP4_TRACK_VIDEO
                  || m->trk[i].pub.type == RMP4_TRACK_AUDIO))
            truncated = 1;
   if (m->movie_timescale && m->movie_duration
         && m->movie_duration <= (uint64_t)INT64_MAX)
   {
      duration = rmp4_ticks_to_ns((int64_t)m->movie_duration, m->movie_timescale);
      if (!truncated && (m->movie_duration > 1 || m->fragmented))
         return duration;
   }
   /* A cut movie may retain the original mvhd and edit list. Neither
    * can extend playback beyond the last complete media sample. */
   declared = duration;
   if (truncated)
      duration = 0;
   /* mp4creator can leave mvhd at one tick even for a full movie.
    * Recover the timeline from the longest audio/video sample table,
    * respecting edits and ignoring scene descriptor tracks. */
   for (i = 0; i < m->num_tracks; i++)
   {
      const rmp4_itrack *t = &m->trk[i];
      int64_t end;
      uint64_t ticks = m->fragmented ? t->frag_dts : t->sample_ticks;
      if (!t->timescale || ticks > (uint64_t)INT64_MAX) continue;
      if (truncated)
      {
         if (!t->count || ticks <= t->pub.media_skip)
            continue;
         ticks -= t->pub.media_skip;
      }
      end = rmp4_ticks_to_ns((int64_t)ticks, t->timescale);
      if (!m->fragmented)
      {
         if (t->pub.type != RMP4_TRACK_VIDEO && t->pub.type != RMP4_TRACK_AUDIO)
            continue;
         if (t->play_edit_known && (!truncated
                  || t->pub.presentation_duration_ns < end))
            end = t->pub.presentation_duration_ns;
         if (end < 0 || end > INT64_MAX - t->pub.presentation_delay_ns)
            continue;
         end += t->pub.presentation_delay_ns;
      }
      if (end > duration) duration = end;
   }
   if (truncated && m->movie_duration > 1 && declared > 0 && declared < duration)
      return declared;
   return duration;
}

void rmp4_rewind(rmp4_t *m)
{
   int i;
   uint64_t next = 0;
   int      have = 0;
   if (!m)
      return;
   for (i = 0; i < m->num_tracks; i++)
      m->trk[i].cursor = 0;
   /* rmp4_consumed is "the compressed frontier a feeder needs" - where
    * the next read lands.  Leaving media_max_end at its high-water
    * mark froze that frontier at the file end across a loop: the
    * feeder kept its window parked on the tail, the rewound decoder
    * walked the head into pages the window had decommitted behind
    * itself, and playback after the first lap degenerated into a
    * stutter-loop of however much stayed resident (audio and video
    * both - this is the byte_tell under each).  The frontier after a
    * rewind is the merged next sample offset, the same merge
    * rmp4_read_packet does. */
   for (i = 0; i < m->num_tracks; i++)
   {
      rmp4_itrack *t = &m->trk[i];
      if (!t->count)
         continue;
      if (!have || t->off[0] < next)
      {
         next = t->off[0];
         have = 1;
      }
   }
   m->media_max_end = have ? next : 0;
}

void rmp4_read_span(rmp4_t *m, size_t *lo, size_t *hi)
{
   uint64_t offset = 0;
   uint32_t size = 0;
   int i, found = 0;
   if (lo) *lo = 0;
   if (hi) *hi = 0;
   if (!m) return;
   for (i = 0; i < m->num_tracks; i++)
   {
      const rmp4_itrack *t = &m->trk[i];
      uint32_t c = t->cursor;
      if (c < t->count && (!found || t->off[c] < offset))
      {
         offset = t->off[c];
         size = t->size[c];
         found = 1;
      }
   }
   if (!found && m->fragmented && m->fragment_pos < m->len)
   {
      rmp4_scan_fragments(m);
      for (i = 0; i < m->num_tracks; i++)
         if (m->trk[i].cursor < m->trk[i].count)
         { rmp4_read_span(m, lo, hi); return; }
      if (lo) *lo = m->fragment_need_lo;
      if (hi) *hi = m->fragment_need_hi;
      return;
   }
   if (!found || offset > (uint64_t)m->len
         || size > (uint64_t)m->len - offset)
      return;
   if (lo) *lo = (size_t)offset;
   if (hi) *hi = (size_t)offset + size;
}

int rmp4_read_packet(rmp4_t *m, rmp4_packet *pkt)
{
   int      i, best = -1;
   uint64_t best_off = 0;

   if (!m || !pkt)
      return -1;

   /* Merge the per-track cursors by file offset: with ascending chunk
    * offsets (every real muxer) this reproduces file order, and it is
    * per-track decode order regardless. */
   for (i = 0; i < m->num_tracks; i++)
   {
      rmp4_itrack *t = &m->trk[i];
      if (t->cursor >= t->count)
         continue;
      if (best < 0 || t->off[t->cursor] < best_off)
      {
         best     = i;
         best_off = t->off[t->cursor];
      }
   }
   if (best < 0 && m->fragmented && m->fragment_pos < m->len)
   {
      size_t lo, hi;
      rmp4_read_span(m, &lo, &hi);
      if (m->sample_error) return -1;
      for (i = 0; i < m->num_tracks; i++)
         if (m->trk[i].cursor < m->trk[i].count)
            return rmp4_read_packet(m, pkt);
      return RMP4_READ_AGAIN;
   }
   if (best < 0)
      return 0;

   {
      rmp4_itrack *t = &m->trk[best];
      uint32_t     c = t->cursor;
      /* Reject a malformed sample table before forming a file pointer. */
      if (t->off[c] > (uint64_t)m->len
            || t->size[c] > (uint64_t)m->len - t->off[c])
         return -1;
      /* Sample bytes not yet in the buffer: consume nothing and let
       * the caller retry once more of the file has been read. */
      if (t->off[c] > (uint64_t)m->avail
            || t->size[c] > (uint64_t)m->avail - t->off[c])
         return RMP4_READ_AGAIN;
      t->cursor++;
      if (t->off[c] + t->size[c] > m->media_max_end)
         m->media_max_end  = t->off[c] + t->size[c];
      pkt->data            = m->buf + t->off[c];
      pkt->size            = t->size[c];
#ifdef HAVE_RMPEG1
      if (m->ps_video && best == 0)
      {
         pkt->data = m->ps_video + m->ps_pos[c];
         pkt->size = m->ps_pos[c+1] - m->ps_pos[c];
      }
#endif
      pkt->track           = best;
      pkt->timestamp       = t->pts[c];
      pkt->keyframe        = t->key[c];
      pkt->discard_padding = 0;
   }
   return 1;
}
