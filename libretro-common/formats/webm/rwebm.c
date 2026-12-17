/* rwebm -- WebM (Matroska subset) demuxer for libretro-common.
 *
 * A pure demuxer: it parses the EBML/Matroska container and hands out the
 * elementary-stream packets, without decoding.  See rwebm.h for the API.
 * The decoding glue lives next door: rwebm_audio.c (audio track to PCM)
 * and rwebm_video.c (video track to images).
 *
 * What it implements: VP8/VP9/AV1/H.264/H.265 video and
 * Vorbis/Opus/AAC/FLAC/DTS audio track recognition,
 * SimpleBlock/BlockGroup lacing, and a Segment/Cluster/Block layout.  The
 * parser reads the elements it needs (EBML head just far enough to accept
 * the stream, Segment > Info for the timestamp scale and duration,
 * Segment > Tracks for the track table) and then streams SimpleBlocks and
 * Block(Group)s out of the clusters in file order. Raw CodecID, private
 * data, BlockDuration and BlockAdditions are also exposed for text subtitle
 * tracks; RetroArch tasks/task_subtitle.c loads SSA/ASS, S_TEXT/UTF8 and
 * S_TEXT/WEBVTT, including cue timing and WebVTT metadata.
 *
 * The whole input is supplied up front and borrowed, not copied; returned
 * packet pointers alias into it.
 *
 * Seeking is by the container's own Cues index, when it carries one:
 * rwebm_seek_time_ns repositions the walk to the indexed cluster at or
 * before a timestamp.  A file muxed without Cues, or one whose index
 * lies past a partial read's wall, delivers packets in file order only.
 *
 * SeekHead may name a bounded Cues span for the input owner to admit.
 * What it does not implement: chapters,
 * tags, subtitle rendering, and encrypted streams. Unrecognised
 * codecs retain their raw CodecID so callers can skip their packets.
 *
 * SPDX-License-Identifier: MIT  (RetroArch libretro-common)
 */
#include <stdlib.h>
#include <string.h>

#include <formats/rwebm.h>

/* ===== EBML primitives ===== */

/* Matroska element IDs (the ones we act on). */
#define ID_VOID            0xECu
#define ID_EBML            0x1A45DFA3u
#define ID_SEGMENT         0x18538067u
#define ID_INFO            0x1549A966u
#define ID_SEEKHEAD        0x114D9B74u
#define ID_SEEK            0x4DBBu
#define ID_SEEKID          0x53ABu
#define ID_SEEKPOSITION    0x53ACu
#define ID_CUETRACK        0xF7u
#define ID_TIMESTAMPSCALE  0x2AD7B1u
#define ID_DURATION        0x4489u
#define ID_TRACKS          0x1654AE6Bu
#define ID_TRACKENTRY      0xAEu
#define ID_TRACKNUMBER     0xD7u
#define ID_TRACKTYPE       0x83u
#define ID_CODECID         0x86u
#define ID_CODECPRIVATE    0x63A2u
#define ID_LANGUAGE        0x22B59Cu
#define ID_LANGUAGEBCP47   0x22B59Du
#define ID_CODECDELAY      0x56AAu
#define ID_DEFAULTDURATION 0x23E383u
#define ID_VIDEO           0xE0u
#define ID_PIXELWIDTH      0xB0u
#define ID_PIXELHEIGHT     0xBAu
#define ID_COLOUR          0x55B0u
#define ID_MATRIXCOEFF     0x55B1u
#define ID_CHROMASITINGHORZ 0x55B7u
#define ID_CHROMASITINGVERT 0x55B8u
#define ID_COLOURRANGE     0x55B9u
#define ID_TRANSFERCHAR    0x55BAu
#define ID_PRIMARIES       0x55BBu
#define ID_MAXCLL          0x55BCu
#define ID_MAXFALL         0x55BDu
#define ID_AUDIO           0xE1u
#define ID_SAMPLINGFREQ    0xB5u
#define ID_CHANNELS        0x9Fu
#define ID_ATTACHMENTS     0x1941A469u
#define ID_ATTACHEDFILE    0x61A7u
#define ID_FILENAME        0x466Eu
#define ID_FILEDATA        0x465Cu
#define ID_CLUSTER         0x1F43B675u
#define ID_TIMESTAMP       0xE7u
#define ID_SIMPLEBLOCK     0xA3u
#define ID_BLOCKGROUP      0xA0u
#define ID_BLOCK           0xA1u
#define ID_BLOCKDURATION   0x9Bu
#define ID_BLOCKADDITIONS  0x75A1u
#define ID_DISCARDPADDING  0x75A2u
#define ID_REFERENCEBLOCK  0xFBu
#define ID_CUES            0x1C53BB6Bu
#define ID_CUEPOINT        0xBBu
#define ID_CUETIME         0xB3u
#define ID_CUETRACKPOS     0xB7u
#define ID_CUECLUSTERPOS   0xF1u

#define TRACKTYPE_VIDEO    1
#define TRACKTYPE_AUDIO    2

#define RWEBM_MAX_TRACKS   8

typedef struct
{
   const uint8_t *p;   /* cursor                  */
   const uint8_t *end; /* one past the last byte  */
} ebml_reader;

/* Read an EBML element ID (keeps the length-descriptor bits, per the ID
 * encoding). Returns 0 and does not advance on truncation. */
static uint32_t ebml_read_id(ebml_reader *r)
{
   uint8_t  first;
   int      len, i;
   uint32_t v;
   if (r->p >= r->end)
      return 0;
   first = *r->p;
   len   = 1;
   {
      uint8_t m = 0x80;
      while (len <= 4 && !(first & m)) { m >>= 1; len++; }
   }
   if (len > 4 || r->p + len > r->end)
      return 0;
   v = 0;
   for (i = 0; i < len; i++)
      v = (v << 8) | r->p[i];
   r->p += len;
   return v;
}

/* Read an EBML variable-length integer (the data size / unsigned value).
 * When strip_marker is set the length-descriptor bit is masked off (as for
 * sizes and most values); leave it clear only if a raw form is needed.
 * Returns the value; *ok is 0 on truncation. Advances the cursor. */
static uint64_t ebml_read_vint(ebml_reader *r, int strip_marker, int *ok)
{
   uint8_t  first;
   int      len, i;
   uint64_t v;
   *ok = 0;
   if (r->p >= r->end)
      return 0;
   first = *r->p;
   len   = 1;
   {
      uint8_t m = 0x80;
      while (len <= 8 && !(first & m)) { m >>= 1; len++; }
      if (len > 8 || r->p + len > r->end)
         return 0;
      v = strip_marker ? (uint64_t)(first & (m - 1)) : first;
   }
   for (i = 1; i < len; i++)
      v = (v << 8) | r->p[i];
   r->p += len;
   *ok = 1;
   return v;
}

/* Read a big-endian unsigned of 'n' bytes (Matroska uint element). */
static uint64_t be_uint(const uint8_t *p, size_t n)
{
   uint64_t v = 0;
   size_t   i;
   for (i = 0; i < n; i++)
      v = (v << 8) | p[i];
   return v;
}

/* Signed big-endian integer element payload (sign-extended). */
/* Multiply a tick count by the ns-per-tick scale, saturating instead of
 * overflowing on corrupt input (timestamps are informational). */
static int64_t webm_scale_ts(int64_t ticks, int64_t scale)
{
   if (ticks == 0 || scale == 0)
      return 0;
   if (ticks > 0 && ticks > INT64_MAX / scale)
      return INT64_MAX;
   if (ticks < 0 && ticks < INT64_MIN / scale)
      return INT64_MIN;
   return ticks * scale;
}

static int64_t ebml_sint(const uint8_t *p, size_t n)
{
   uint64_t v = be_uint(p, n);
   int shift  = (int)(64 - 8 * n);
   return ((int64_t)(v << shift)) >> shift;
}

/* Read a big-endian IEEE float/double (Matroska float element). */
static double be_float(const uint8_t *p, size_t n)
{
   if (n == 4)
   {
      uint32_t u = (uint32_t)be_uint(p, 4);
      float    f;
      memcpy(&f, &u, 4);
      return (double)f;
   }
   if (n == 8)
   {
      uint64_t u = be_uint(p, 8);
      double   d;
      memcpy(&d, &u, 8);
      return d;
   }
   return 0.0;
}

/* Matroska float elements are parsed straight from the file, so a
 * malformed stream can carry a NaN, an infinity, or a finite value far
 * outside any integer's range.  Converting such a double to an integer
 * type is undefined behaviour in C (and in practice yields a garbage,
 * often negative, value the caller would then trust as a rate or a
 * duration).  Clamp to the destination range first; NaN maps to 0. */
static double be_double_clamp(double v, double lo, double hi)
{
   if (!(v == v))   /* NaN */
      return 0.0;
   if (v < lo)
      return lo;
   if (v > hi)
      return hi;
   return v;
}

static void rwebm_parse_mastering(const uint8_t *body, size_t size,
      video_mastering_display_t *out)
{
   video_mastering_display_t m;
   ebml_reader r;
   memset(&m, 0, sizeof(m));
   r.p = body;
   r.end = body + size;
   while (r.p < r.end)
   {
      int ok;
      uint32_t id = ebml_read_id(&r);
      uint64_t n = ebml_read_vint(&r, 1, &ok);
      const uint8_t *p = r.p;
      if (!id || !ok || n > (uint64_t)(r.end - p))
         return;
      if (id >= 0x55d1u && id <= 0x55dau)
      {
         unsigned index = id - 0x55d1u;
         double value;
         if ((n != 4 && n != 8) || (m.present & (1u << index)))
            return;
         value = be_float(p, (size_t)n);
         if (!(value >= 0.0 && value <= (index < 8 ? 1.0 : 429496.7295)))
            return;
         if (index < 8)
            m.chromaticity[index] = (uint16_t)(value * 50000.0 + 0.5);
         else
         {
            double scaled = value * 10000.0;
            uint32_t level = scaled >= 4294967295.0
               ? UINT32_MAX : (uint32_t)(scaled + 0.5);
            if (index == 8)
               m.luminance_max = level;
            else
               m.luminance_min = level;
         }
         m.present |= 1u << index;
      }
      r.p = p + (size_t)n;
   }
   if ((m.present & 0x300u) == 0x300u && m.luminance_min > m.luminance_max)
      return;
   *out = m;
}


/* ===== Demuxer state ===== */

struct rwebm_cue
{
   int64_t  time_ticks;    /* CueTime, in timestamp_scale ticks         */
   uint64_t cluster_pos;   /* CueClusterPosition, from seg_body         */
};

struct rwebm_language
{
   const char *text;
   size_t length;
   enum rwebm_language_kind kind;
};

struct rwebm
{
   const uint8_t *data;
   size_t         size;
   size_t         attachments, attachments_end;
   rwebm_track    tracks[RWEBM_MAX_TRACKS];
   int            num_tracks;
   int64_t        timestamp_scale;  /* ns per tick; default 1000000        */
   double         duration_ticks;   /* raw Duration element (scaled later) */
   const uint8_t *clusters_begin;   /* first byte after Tracks (first data)*/
   const uint8_t *seg_body;         /* Segment data start: CuePositions'
                                     * origin, per the Matroska spec      */
   const uint8_t *segment_end;
   /* Cues, when the file carries them and the parse reached them.  A
    * seek index: timestamp -> the cluster holding it.  Sorted by time
    * as Matroska requires, and used by bisection.  NULL when absent -
    * a file muxed without Cues, or a partial read whose wall stopped
    * the header walk before them (they are usually written last). */
   struct rwebm_cue *cues;
   int            num_cues;
   size_t         cues_at;
   int            cues_loaded;
   /* End of the bytes that have actually been read into the buffer.
    * Equal to segment_end for a fully-resident file; a partial reader
    * raises it with rwebm_set_avail as bytes arrive.  The packet walk
    * never parses past it: an element that would cross it yields
    * RWEBM_READ_AGAIN without consuming anything. */
   const uint8_t *avail_end;
   /* Packet-read cursor. */
   const uint8_t *cur;              /* walk position inside the segment    */
   const uint8_t *pending_additions;
   size_t pending_additions_size;
   size_t         need_hi;          /* blocked element end, or zero         */
   rwebm_inert_range_cb_t inert_cb;
   void *inert_user;
   int64_t        cluster_ts;       /* current cluster timestamp (ticks)   */
   /* Lacing: a SimpleBlock may carry several frames; we emit them one at a
    * time, so remember where we are within a block. */
   int64_t pending_duration;
   int64_t pending_discard;         /* DiscardPadding for the next Block   */
   int64_t lace_discard;            /* padding owed by the laced block     */
   int64_t lace_duration;
   const uint8_t *lace_data;        /* payload after the block header      */
   const uint32_t *lace_sizes;      /* not used (see note); kept simple    */
   int            lace_count;
   int            lace_index;
   uint32_t       lace_frame[256];  /* per-frame sizes when laced          */
   const uint8_t *lace_frame_ptr[256];
   int            lace_track;
   int64_t        lace_ts;
   int            lace_keyframe;
   int            pending_reference;
   struct rwebm_language languages[RWEBM_MAX_TRACKS];
};

static const uint8_t *rwebm_rebase_pointer(const uint8_t *p,
      const uint8_t *old, const uint8_t *base, size_t size)
{
   if (!p || (uintptr_t)p < (uintptr_t)old
         || (uintptr_t)p - (uintptr_t)old > size) return p;
   return base + ((uintptr_t)p - (uintptr_t)old);
}

bool rwebm_set_buffer(rwebm_t *w, const uint8_t *data, size_t size)
{
   const uint8_t *old;
   int i;
   if (!w || !data || size != w->size) return false;
   if (w->data == data) return true;
   old = w->data;
   w->clusters_begin = rwebm_rebase_pointer(w->clusters_begin, old, data, size);
   w->seg_body = rwebm_rebase_pointer(w->seg_body, old, data, size);
   w->segment_end = rwebm_rebase_pointer(w->segment_end, old, data, size);
   w->avail_end = rwebm_rebase_pointer(w->avail_end, old, data, size);
   w->cur = rwebm_rebase_pointer(w->cur, old, data, size);
   w->pending_additions = rwebm_rebase_pointer(w->pending_additions, old, data, size);
   w->lace_data = rwebm_rebase_pointer(w->lace_data, old, data, size);
   for (i = 0; i < 256; i++)
      w->lace_frame_ptr[i] = rwebm_rebase_pointer(w->lace_frame_ptr[i], old, data, size);
   for (i = 0; i < w->num_tracks; i++)
   {
      w->tracks[i].codec_private = rwebm_rebase_pointer(w->tracks[i].codec_private, old, data, size);
      w->languages[i].text = (const char*)rwebm_rebase_pointer(
            (const uint8_t*)w->languages[i].text, old, data, size);
   }
   w->data = data;
   return true;
}

/* Positive TrackNumber selects its positions, including when another
 * track precedes it in the same CuePoint. Zero retains the legacy first
 * position. Damaged optional points do not prevent sequential playback. */
static void parse_cues(rwebm_t *w, const uint8_t *p, const uint8_t *end, int track)
{
   ebml_reader r;
   int         cap = 0;
   r.p = p; r.end = end;
   while (r.p < r.end)
   {
      int      ok;
      uint32_t id   = ebml_read_id(&r);
      uint64_t sz   = ebml_read_vint(&r, 1, &ok);
      const uint8_t *body = r.p;
      if (!id || !ok || sz > (uint64_t)(r.end - body))
         break;
      if (id == ID_CUEPOINT)
      {
         ebml_reader c;
         int64_t     t     = -1;
         uint64_t    pos   = 0;
         int         havep = 0;
         c.p = body; c.end = body + sz;
         while (c.p < c.end)
         {
            int      cok;
            uint32_t cid  = ebml_read_id(&c);
            uint64_t csz  = ebml_read_vint(&c, 1, &cok);
            const uint8_t *cbody = c.p;
            if (!cid || !cok || csz > (uint64_t)(c.end - cbody))
               break;
            if (cid == ID_CUETIME)
               t = (int64_t)be_uint(cbody, (size_t)csz);
            else if (cid == ID_CUETRACKPOS && !havep)
            {
               ebml_reader q;
               uint64_t cue_track = 0, cue_pos = 0;
               int cue_have_pos = 0;
               q.p = cbody; q.end = cbody + csz;
               while (q.p < q.end)
               {
                  int      qok;
                  uint32_t qid  = ebml_read_id(&q);
                  uint64_t qsz  = ebml_read_vint(&q, 1, &qok);
                  const uint8_t *qbody = q.p;
                  if (!qid || !qok || qsz > (uint64_t)(q.end - qbody))
                     break;
                  if (qid == ID_CUECLUSTERPOS)
                  {
                     cue_pos = be_uint(qbody, (size_t)qsz);
                     cue_have_pos = 1;
                  }
                  else if (qid == ID_CUETRACK)
                     cue_track = be_uint(qbody, (size_t)qsz);
                  q.p = qbody + qsz;
               }
               if (cue_have_pos && (!track || cue_track == (uint64_t)track))
               {
                  pos = cue_pos;
                  havep = 1;
               }
            }
            c.p = cbody + csz;
         }
         /* A point is only useful with both halves, and the cluster it
          * names has to be inside the segment. */
         if (t >= 0 && havep && pos < (uint64_t)(w->segment_end - w->seg_body))
         {
            if (w->num_cues >= cap)
            {
               int   ncap = cap ? cap * 2 : 64;
               void *nb;
               if (ncap <= w->num_cues)
                  ncap = w->num_cues + 1;
               nb = realloc(w->cues, (size_t)ncap * sizeof(*w->cues));
               if (!nb)
                  return;
               w->cues = (struct rwebm_cue*)nb;
               cap     = ncap;
            }
            /* Matroska requires CuePoints in ascending CueTime; keep
             * only what is actually ascending, so the bisection below
             * cannot be misled by a muxer that did not. */
            if (!w->num_cues
                  || t > w->cues[w->num_cues - 1].time_ticks)
            {
               w->cues[w->num_cues].time_ticks  = t;
               w->cues[w->num_cues].cluster_pos = pos;
               w->num_cues++;
            }
         }
      }
      r.p = body + sz;
   }
}


static enum rwebm_codec codec_from_id(const char *id)
{
   if (!strcmp(id, "V_VP8"))    return RWEBM_CODEC_VP8;
   if (!strcmp(id, "V_VP9"))    return RWEBM_CODEC_VP9;
   if (!strcmp(id, "V_AV1"))    return RWEBM_CODEC_AV1;
   if (!strcmp(id, "A_VORBIS")) return RWEBM_CODEC_VORBIS;
   if (!strcmp(id, "A_OPUS"))   return RWEBM_CODEC_OPUS;
   if (!strcmp(id, "V_MPEG4/ISO/AVC")) return RWEBM_CODEC_H264;
   if (!strcmp(id, "V_MPEGH/ISO/HEVC")) return RWEBM_CODEC_H265;
   /* A_AAC with a profile suffix (e.g. A_AAC/MPEG4/LC) appears in older
    * muxes; the CodecPrivate AudioSpecificConfig is authoritative
    * either way. */
   if (!strncmp(id, "A_AAC", 5)) return RWEBM_CODEC_AAC;
   if (!strcmp(id, "A_FLAC"))    return RWEBM_CODEC_FLAC;
   if (!strcmp(id, "A_DTS"))     return RWEBM_CODEC_DTS;
   return RWEBM_CODEC_UNKNOWN;
}

/* Parse the Video/Audio sub-element's fields into an existing track. */
static void parse_track_av(const uint8_t *p, const uint8_t *end,
      rwebm_track *trk)
{
   ebml_reader r;
   r.p = p; r.end = end;
   while (r.p < r.end)
   {
      int      ok;
      uint32_t id  = ebml_read_id(&r);
      uint64_t sz  = ebml_read_vint(&r, 1, &ok);
      const uint8_t *body = r.p;
      if (!id || !ok || body + sz > r.end)
         return;
      switch (id)
      {
         case ID_PIXELWIDTH:
            trk->width       = (unsigned)be_uint(body, (size_t)sz);
            break;
         case ID_PIXELHEIGHT:
            trk->height      = (unsigned)be_uint(body, (size_t)sz);
            break;
         case ID_SAMPLINGFREQ:
            /* Clamp before the cast: an out-of-range float is UB to
             * convert, and no real sampling frequency approaches
             * UINT_MAX. */
            trk->sample_rate = (unsigned)(be_double_clamp(
                  be_float(body, (size_t)sz), 0.0, 4294967295.0) + 0.5);
            break;
         case ID_CHANNELS:
            trk->channels    = (unsigned)be_uint(body, (size_t)sz);
            break;
         case ID_COLOUR:
         {
            /* Colour master element: pick out the code points we use */
            ebml_reader cr;
            cr.p = body; cr.end = body + sz;
            while (cr.p < cr.end)
            {
               int       cok;
               uint32_t  cid   = ebml_read_id(&cr);
               uint64_t  csz   = ebml_read_vint(&cr, 1, &cok);
               const uint8_t *cb = cr.p;
               if (!cid || !cok || csz > (uint64_t)(cr.end - cb))
                  break;
               switch (cid)
               {
                  case ID_MATRIXCOEFF:
                     trk->matrix_coefficients     = (unsigned)be_uint(cb, (size_t)csz);
                     break;
                  case ID_CHROMASITINGHORZ:
                  case ID_CHROMASITINGVERT:
                  {
                     uint64_t value = csz <= 8
                           ? be_uint(cb, (size_t)csz) : 3;
                     unsigned siting = value <= 2 ? (unsigned)value : 3;
                     if (cid == ID_CHROMASITINGHORZ)
                        trk->chroma_siting_horz = siting;
                     else
                        trk->chroma_siting_vert = siting;
                     break;
                  }
                  case ID_COLOURRANGE:
                     trk->colour_range            = (unsigned)be_uint(cb, (size_t)csz);
                     break;
                  case ID_TRANSFERCHAR:
                     trk->transfer_characteristics = (unsigned)be_uint(cb, (size_t)csz);
                     break;
                  case ID_PRIMARIES:
                     trk->primaries               = (unsigned)be_uint(cb, (size_t)csz);
                     break;
                  case 0x55d0u:
                     rwebm_parse_mastering(cb, (size_t)csz, &trk->mastering);
                     break;
                  case ID_MAXCLL:
                     trk->max_cll                 = (unsigned)be_uint(cb, (size_t)csz);
                     break;
                  case ID_MAXFALL:
                     trk->max_fall                = (unsigned)be_uint(cb, (size_t)csz);
                     break;
                  default:
                     break;
               }
               cr.p = cb + csz;
            }
            break;
         }
         default:
            break;
      }
      r.p = body + sz;
   }
}

/* Parse one TrackEntry into 'trk'. Range is [p,end). */
static void parse_track_entry(const uint8_t *p, const uint8_t *end,
      rwebm_track *trk, struct rwebm_language *language)
{
   ebml_reader r;
   r.p = p; r.end = end;
   memset(trk, 0, sizeof(*trk));
   language->text = "eng";
   language->length = 3;
   language->kind = RWEBM_LANGUAGE_LEGACY;
   while (r.p < r.end)
   {
      int      ok;
      uint32_t id  = ebml_read_id(&r);
      uint64_t sz  = ebml_read_vint(&r, 1, &ok);
      const uint8_t *body = r.p;
      if (!id || !ok || body + sz > r.end)
         return;
      switch (id)
      {
         case ID_TRACKNUMBER:
            trk->number = (int)be_uint(body, (size_t)sz);
            break;
         case ID_TRACKTYPE:
         {
            uint64_t t = be_uint(body, (size_t)sz);
            trk->type  = (t == TRACKTYPE_VIDEO) ? RWEBM_TRACK_VIDEO
                       : (t == TRACKTYPE_AUDIO) ? RWEBM_TRACK_AUDIO
                       : RWEBM_TRACK_OTHER;
            break;
         }
         case ID_CODECID:
         {
            size_t n = (size_t)sz;
            if (n >= sizeof(trk->codec_id))
               n = sizeof(trk->codec_id) - 1;
            memcpy(trk->codec_id, body, n);
            trk->codec_id[n] = '\0';
            trk->codec       = codec_from_id(trk->codec_id);
            break;
         }
         case ID_LANGUAGE:
            if (language->kind == RWEBM_LANGUAGE_BCP47)
               break;
            language->text = (const char*)body;
            language->length = (size_t)sz;
            language->kind = RWEBM_LANGUAGE_LEGACY;
            break;
         case ID_LANGUAGEBCP47:
            language->text = (const char*)body;
            language->length = (size_t)sz;
            language->kind = RWEBM_LANGUAGE_BCP47;
            break;
         case ID_CODECPRIVATE:
            trk->codec_private      = body;
            trk->codec_private_size = (size_t)sz;
            break;
         case ID_DEFAULTDURATION:
            trk->default_duration_ns = be_uint(body, (size_t)sz);
            break;
         case ID_CODECDELAY:
            /* nanoseconds of decoded output to drop from the stream
             * start (the encoder delay; AAC priming in mkv muxes) */
            trk->codec_delay_ns = be_uint(body, (size_t)sz);
            break;
         case ID_VIDEO:
         case ID_AUDIO:
            parse_track_av(body, body + sz, trk);
            break;
         default:
            break;
      }
      r.p = body + sz;
   }
}

int64_t rwebm_duration_ns(const rwebm_t *webm)
{
   double ns;
   if (!webm || webm->duration_ticks <= 0.0)
      return 0;
   /* duration_ticks is a file-supplied float; the scaled product can
    * exceed int64_t (or be NaN/inf), which is UB to convert.  Clamp to
    * the int64 range - a saturated duration is harmless, an undefined
    * conversion is not. */
   ns = be_double_clamp(
         webm->duration_ticks * (double)webm->timestamp_scale,
         0.0, 9223372036854775807.0);
   return (int64_t)ns;
}

int rwebm_num_tracks(const rwebm_t *webm)
{
   return webm ? webm->num_tracks : 0;
}

size_t rwebm_media_floor(const rwebm_t *m)
{
   if (!m || !m->clusters_begin)
      return 0;
   return (size_t)(m->clusters_begin - m->data);
}

size_t rwebm_tell(const rwebm_t *m)
{
   if (!m || !m->cur)
      return 0;
   return (size_t)(m->cur - m->data);
}

size_t rwebm_consumed(const rwebm_t *m)
{
   const uint8_t *next;
   if (!m || !m->cur) return 0;
   next = m->cur;
   if (m->pending_additions && m->pending_additions < next)
      next = m->pending_additions;
   if (m->lace_index < m->lace_count && m->lace_frame_ptr[m->lace_index] < next)
      next = m->lace_frame_ptr[m->lace_index];
   return (size_t)(next - m->data);
}

const rwebm_track *rwebm_get_track(const rwebm_t *webm, int index)
{
   if (!webm || index < 0 || index >= webm->num_tracks)
      return NULL;
   return &webm->tracks[index];
}

const char *rwebm_get_track_language(const rwebm_t *webm, int index,
      size_t *length, enum rwebm_language_kind *kind)
{
   const struct rwebm_language *language;
   if (length) *length = 0;
   if (kind) *kind = RWEBM_LANGUAGE_NONE;
   if (!webm || index < 0 || index >= webm->num_tracks)
      return NULL;
   language = &webm->languages[index];
   if (length) *length = language->length;
   if (kind) *kind = language->kind;
   return language->text;
}

void rwebm_close(rwebm_t *webm)
{
   if (webm)
      free(webm->cues);
   free(webm);
}

rwebm_t *rwebm_cursor_clone(const rwebm_t *source)
{
   rwebm_t *copy;
   if (!source || !(copy = (rwebm_t*)malloc(sizeof(*copy)))) return NULL;
   memcpy(copy, source, sizeof(*copy));
   copy->cues = NULL;
   copy->num_cues = 0;
   return copy;
}

void rwebm_cursor_copy(rwebm_t *destination, const rwebm_t *source)
{
   struct rwebm_cue *cues;
   int count;
   if (!destination || !source || destination == source) return;
   cues = destination->cues;
   count = destination->num_cues;
   if (destination->data != source->data)
   {
      free(cues); cues = NULL; count = 0;
   }
   memcpy(destination, source, sizeof(*destination));
   destination->cues = cues;
   destination->num_cues = count;
}

int rwebm_num_cues(const rwebm_t *webm)
{
   return webm ? webm->num_cues : 0;
}

static int webm_cue_index(const rwebm_t *webm, int64_t ns)
{
   int64_t ticks;
   int     lo, hi, best;
   if (!webm || webm->num_cues <= 0 || !webm->timestamp_scale)
      return -1;
   if (ns < 0)
      ns = 0;
   ticks = ns / webm->timestamp_scale;
   /* The cue at or before the target: a seek must land on or ahead of
    * a cluster boundary that precedes what was asked for, never past
    * it, or the frames between would be lost.  Bisect - a long file
    * indexes a cue per cluster and a linear walk would be no cheaper
    * than the packet walk this exists to avoid. */
   lo   = 0;
   hi   = webm->num_cues - 1;
   best = 0;
   while (lo <= hi)
   {
      int mid = lo + (hi - lo) / 2;
      if (webm->cues[mid].time_ticks <= ticks)
      {
         best = mid;
         lo   = mid + 1;
      }
      else
         hi = mid - 1;
   }
   return best;
}

int64_t rwebm_cue_time_ns(const rwebm_t *webm, int64_t ns)
{
   int best = webm_cue_index(webm, ns);
   return best < 0 ? -1 : webm->cues[best].time_ticks * webm->timestamp_scale;
}

static int64_t webm_select_time_ns(rwebm_t *webm, int64_t ns, int resident)
{
   int best = webm_cue_index(webm, ns);
   if (best < 0) return -1;
   {
      const uint8_t *at = webm->seg_body + webm->cues[best].cluster_pos;
      /* Under a partial read the target may be past the wall; say so
       * rather than pointing the walk at bytes that are not there. */
      if (resident && at >= webm->avail_end)
         return -1;
      webm->cur        = at;
   }
   /* The cluster's own Timestamp element re-establishes this as the
    * walk descends, exactly as it does after a rewind. */
   webm->cluster_ts      = 0;
   webm->lace_count      = 0;
   webm->lace_index      = 0;
   webm->pending_discard = 0;
   webm->pending_duration = -1;
   webm->pending_additions = NULL;
   webm->pending_additions_size = 0;
   webm->pending_reference = 0;
   webm->need_hi         = 0;
   return webm->cues[best].time_ticks * webm->timestamp_scale;
}

int64_t rwebm_seek_time_ns(rwebm_t *webm, int64_t ns)
{
   return webm_select_time_ns(webm, ns, 1);
}

int64_t rwebm_select_time_ns(rwebm_t *webm, int64_t ns)
{
   return webm_select_time_ns(webm, ns, 0);
}

void rwebm_rewind(rwebm_t *webm)
{
   if (!webm)
      return;
   webm->cur        = webm->clusters_begin;
   webm->cluster_ts = 0;
   webm->lace_count = 0;
   webm->lace_index = 0;
   webm->pending_duration = -1;
   webm->pending_additions = NULL;
   webm->pending_additions_size = 0;
   webm->pending_reference = 0;
   webm->need_hi    = 0;
}

void rwebm_read_span(const rwebm_t *webm, size_t *lo, size_t *hi)
{
   if (lo) *lo = 0;
   if (hi) *hi = 0;
   if (!webm || !lo || !hi || !webm->need_hi) return;
   *lo = (size_t)(webm->cur - webm->data);
   *hi = webm->need_hi;
}

void rwebm_set_inert_callback(rwebm_t *webm,
      rwebm_inert_range_cb_t callback, void *user)
{
   if (!webm) return;
   webm->inert_cb = callback;
   webm->inert_user = user;
}

/* DiscardPadding for the Block just parsed: the element may sit before
 * the Block (already captured in pending_discard) or after it within
 * the same BlockGroup, so scan the remaining group siblings. */
static int64_t webm_group_discard(rwebm_t *webm, const uint8_t *p,
      const uint8_t *group_end, int *keyframe)
{
   int64_t v = webm->pending_discard;
   ebml_reader s;
   *keyframe = !webm->pending_reference;
   webm->pending_reference = 0;
   webm->pending_discard = 0;
   s.p   = p;
   s.end = group_end;
   while (s.p < s.end)
   {
      int ok;
      uint32_t id = ebml_read_id(&s);
      uint64_t sz = ebml_read_vint(&s, 1, &ok);
      if (!id || !ok || s.p + sz > s.end)
         break;
      if (id == ID_DISCARDPADDING && sz >= 1 && sz <= 8)
         v = ebml_sint(s.p, (size_t)sz);
      if (id == ID_REFERENCEBLOCK)
         *keyframe = 0;
      s.p += sz;
   }
   return v;
}

static int64_t webm_duration_ns(rwebm_t *webm, const uint8_t *data, size_t size)
{
   uint64_t ticks, limit = (~(uint64_t)0) >> 1;
   if (!size || size > 8 || webm->timestamp_scale <= 0)
      return -2;
   ticks = be_uint(data, size);
   if (ticks > limit / (uint64_t)webm->timestamp_scale)
      return -2;
   return (int64_t)(ticks * (uint64_t)webm->timestamp_scale);
}

static void webm_group_metadata(rwebm_t *webm, const uint8_t *p,
      const uint8_t *group_end, rwebm_packet *pkt)
{
   ebml_reader reader;
   pkt->duration_ns = webm->pending_duration;
   pkt->block_additions = webm->pending_additions;
   pkt->block_additions_size = webm->pending_additions_size;
   webm->pending_duration = -1;
   webm->pending_additions = NULL;
   webm->pending_additions_size = 0;
   reader.p = p; reader.end = group_end;
   while (reader.p < reader.end)
   {
      int ok;
      uint32_t id = ebml_read_id(&reader);
      uint64_t size = ebml_read_vint(&reader, 1, &ok);
      if (!id || !ok || size > (uint64_t)(reader.end - reader.p))
         break;
      if (id == ID_BLOCKDURATION)
         pkt->duration_ns = webm_duration_ns(webm, reader.p, (size_t)size);
      else if (id == ID_BLOCKADDITIONS)
      {
         pkt->block_additions = reader.p;
         pkt->block_additions_size = (size_t)size;
      }
      reader.p += (size_t)size;
   }
}

int rwebm_packet_addition(const rwebm_packet *packet, uint64_t wanted,
      const uint8_t **data, size_t *size)
{
   ebml_reader reader;
   unsigned walked = 0;
   int found = 0;
   if (!packet || !data || !size || !wanted)
      return -1;
   *data = NULL;
   *size = 0;
   if (!packet->block_additions_size)
      return 0;
   if (!packet->block_additions)
      return -1;
   reader.p = packet->block_additions;
   reader.end = reader.p + packet->block_additions_size;
   while (reader.p < reader.end)
   {
      int ok;
      uint32_t id;
      uint64_t length;
      if (++walked > 256) return -1;
      id = ebml_read_id(&reader);
      length = ebml_read_vint(&reader, 1, &ok);
      if (!id || !ok || length > (uint64_t)(reader.end - reader.p)) return -1;
      if (id == 0xa6)
      {
         ebml_reader more;
         uint64_t add_id = 1;
         const uint8_t *payload = NULL;
         size_t payload_size = 0;
         int have_id = 0;
         more.p = reader.p;
         more.end = more.p + (size_t)length;
         while (more.p < more.end)
         {
            uint32_t child;
            uint64_t bytes;
            if (++walked > 256) return -1;
            child = ebml_read_id(&more);
            bytes = ebml_read_vint(&more, 1, &ok);
            if (!child || !ok || bytes > (uint64_t)(more.end - more.p)) return -1;
            if (child == 0xee)
            {
               if (have_id || !bytes || bytes > 8) return -1;
               add_id = be_uint(more.p, (size_t)bytes);
               if (!add_id) return -1;
               have_id = 1;
            }
            else if (child == 0xa5)
            {
               if (payload) return -1;
               payload = more.p;
               payload_size = (size_t)bytes;
            }
            more.p += (size_t)bytes;
         }
         if (!payload) return -1;
         if (add_id == wanted)
         {
            if (found) return -1;
            found = 1;
            *data = payload;
            *size = payload_size;
         }
      }
      reader.p += (size_t)length;
   }
   return found;
}

static int webm_group_selected(rwebm_t *webm, const uint8_t *body,
      size_t size, int selected)
{
   const uint8_t *end = body + size;
   ebml_reader group;
   unsigned walked = 0;
   group.p = body;
   group.end = end < webm->avail_end ? end : webm->avail_end;
   while (group.p < end)
   {
      int ok;
      uint32_t id;
      uint64_t length;
      const uint8_t *child = group.p;
      if (walked++ == 256) return 1;
      id = ebml_read_id(&group);
      length = ebml_read_vint(&group, 1, &ok);
      if (!id || !ok)
      {
         size_t prefix = (size_t)(end - child);
         if (prefix > 12) prefix = 12;
         if ((size_t)(group.end - child) >= prefix) return -1;
         webm->need_hi = (size_t)(child - webm->data) + prefix;
         return RWEBM_READ_AGAIN;
      }
      if (length > (uint64_t)(end - group.p)) return -1;
      if (id == ID_BLOCK)
      {
         uint64_t number;
         size_t prefix = length < 11 ? (size_t)length : 11;
         ebml_reader block;
         block.p = group.p;
         block.end = length < (uint64_t)(group.end - group.p)
            ? group.p + (size_t)length : group.end;
         number = ebml_read_vint(&block, 1, &ok);
         if (!ok || block.end - block.p < 3)
         {
            if ((size_t)(group.end - group.p) >= prefix) return -1;
            webm->need_hi = (size_t)(group.p - webm->data) + prefix;
            return RWEBM_READ_AGAIN;
         }
         return number == (uint64_t)webm->tracks[selected].number;
      }
      group.p += (size_t)length;
      if (group.p > group.end)
      {
         size_t prefix = (size_t)(end - group.p);
         if (!prefix) return -1;
         if (prefix > 12) prefix = 12;
         webm->need_hi = (size_t)(group.p - webm->data) + prefix;
         return RWEBM_READ_AGAIN;
      }
   }
   return -1;
}

static int webm_lace_time(rwebm_t *webm, rwebm_packet *pkt, unsigned index)
{
   const rwebm_track *track = &webm->tracks[webm->lace_track];
   uint64_t offset, limit = (~(uint64_t)0) >> 1;
   if (track->type != RWEBM_TRACK_VIDEO)
      return 1;
   if (webm->lace_duration == -2)
      return -1;
   if (webm->lace_duration >= 0)
   {
      uint64_t duration = (uint64_t)webm->lace_duration;
      uint64_t count = (unsigned)webm->lace_count;
      uint64_t whole = duration / count, part = duration % count;
      offset = whole * index + part * index / count;
      pkt->duration_ns = (int64_t)(whole * (index + 1)
            + part * (index + 1) / count - offset);
   }
   else
   {
      if (index && track->default_duration_ns > limit / index)
         return -1;
      offset = track->default_duration_ns * index;
   }
   if (pkt->timestamp > (int64_t)(limit - offset))
      return -1;
   pkt->timestamp += (int64_t)offset;
   return 1;
}

static int rwebm_read_packet_filtered(rwebm_t *webm, rwebm_packet *pkt,
      int selected)
{
   ebml_reader r;
   unsigned walked = 0;
   if (!webm || !pkt)
      return -1;
   webm->need_hi = 0;
   pkt->timestamp_continuation = 0;
   pkt->duration_ns = -1;
   pkt->block_additions = NULL;
   pkt->block_additions_size = 0;

   /* A caller changing tracks must not receive the previous track's lace. */
   if (selected >= 0 && webm->lace_track != selected)
      webm->lace_index = webm->lace_count;
   /* Drain a laced block first. */
   if (webm->lace_index < webm->lace_count)
   {
      int i = webm->lace_index++;
      pkt->data      = webm->lace_frame_ptr[i];
      pkt->size      = webm->lace_frame[i];
      pkt->track     = webm->lace_track;
      pkt->timestamp = webm->lace_ts;
      pkt->timestamp_continuation = 1;
      pkt->keyframe  = webm->lace_keyframe;
      pkt->discard_padding = (webm->lace_index == webm->lace_count)
         ? webm->lace_discard : 0;
      return webm_lace_time(webm, pkt, (unsigned)i);
   }

   /* Parse against the available prefix only: bytes past avail_end are
    * not yet in the buffer (a partial reader's tail is uninitialised),
    * so an element crossing it must not be parsed - or consumed.  When
    * avail_end == segment_end this clamp is the old behaviour. */
   r.p = webm->cur; r.end = webm->avail_end;
   while (r.p < r.end
         || (selected >= 0 && r.p < webm->avail_end))
   {
      int ok;
      uint32_t id;
      uint64_t sz;
      const uint8_t *body;
      if (selected >= 0 && r.p >= r.end)
         r.end = webm->avail_end;
      if (selected >= 0 && walked++ == 256)
      {
         webm->cur = r.p;
         return RWEBM_READ_YIELD;
      }
      id = ebml_read_id(&r);
      sz = ebml_read_vint(&r, 1, &ok);
      body = r.p;
      if (!id || !ok)
      {
         if (webm->avail_end < webm->segment_end)
            return RWEBM_READ_AGAIN;   /* header still arriving */
         webm->cur = r.end;
         return 0;
      }
      if (id == ID_CLUSTER)
      {
         /* Descend on the header alone: a short clip is often a single
          * cluster spanning the whole file, so requiring the cluster's
          * full extent inside the partial-read wall would hold every
          * still hostage to the complete read.  Clamp the descent to
          * the wall; each child gates itself, and the walker's
          * established context-free resume (the cursor lands after
          * each block, mid-cluster, every call) makes re-entry at the
          * wall safe. */
         const uint8_t *cend = sz > (uint64_t)(webm->segment_end - body)
            ? webm->segment_end : body + (size_t)sz;
         r.p   = body;
         r.end = cend < r.end ? cend : r.end;
         continue;
      }
      if (id == ID_VOID)
      {
         /* Padding carries no packet state. Its header establishes the
          * next byte frontier even if its payload is not resident. Do
          * not make a bounded feeder load a large padding body merely
          * to discover that it contains no data. */
         if (sz > (uint64_t)(webm->segment_end - body)) return -1;
         if (webm->inert_cb && !webm->inert_cb(webm->inert_user,
                  (size_t)(body - webm->data),
                  (size_t)(body - webm->data) + (size_t)sz)) return -1;
         r.p = body + (size_t)sz;
         webm->cur = r.p;
         continue;
      }
      if (sz > (uint64_t)(webm->segment_end - body)) return -1;
      if (selected >= 0 && id == ID_ATTACHMENTS)
      {
         /* Keep offsets only. A sparse reader can jump over cover art
          * and load a requested font later, after the window moves. */
         webm->attachments = (size_t)(body - webm->data);
         webm->attachments_end = webm->attachments + (size_t)sz;
         webm->cur = r.p = body + (size_t)sz;
         continue;
      }
      if (selected >= 0 && id == ID_BLOCKGROUP)
      {
         int match = webm_group_selected(webm, body, (size_t)sz, selected);
         if (match < 0 || match == RWEBM_READ_AGAIN) return match;
         if (!match)
         {
            r.p = body + (size_t)sz;
            webm->cur = r.p;
            continue;
         }
      }
      if (selected >= 0 && id == ID_SIMPLEBLOCK)
      {
         ebml_reader block;
         uint64_t number;
         size_t prefix = sz < 11 ? (size_t)sz : 11;
         block.p = body;
         block.end = body + ((uint64_t)(r.end - body) < sz
               ? (size_t)(r.end - body) : (size_t)sz);
         number = ebml_read_vint(&block, 1, &ok);
         if (!ok || block.end - block.p < 3)
         {
            if ((size_t)(r.end - body) < prefix)
            {
               webm->need_hi = (size_t)(body - webm->data) + prefix;
               return RWEBM_READ_AGAIN;
            }
            return -1;
         }
         if (number != (uint64_t)webm->tracks[selected].number)
         {
            /* Only this cursor ignores the payload. It is not globally
             * inert: a separate video cursor may still need its bytes. */
            r.p = body + (size_t)sz;
            webm->cur = r.p;
            continue;
         }
      }
      if (sz > (uint64_t)(r.end - body))
      {
         /* Truncated at the wall: if the file continues past it, the
          * element is merely not buffered yet - consume nothing (the
          * cursor stays where this walk began; any elements skipped
          * getting here are re-skipped on retry, which is idempotent)
          * and ask the caller to retry with more data.  A genuinely
          * malformed element yields spurious retries only until the
          * read completes, when this path closes.  BlockGroup is
          * deliberately NOT descended on a partial extent: its
          * trailing siblings feed webm_group_discard, and a clamped
          * group could yield a different DiscardPadding than the
          * fully-resident decode. */
         if (webm->avail_end < webm->segment_end)
         {
            webm->need_hi = (size_t)(body - webm->data) + (size_t)sz;
            return RWEBM_READ_AGAIN;
         }
         webm->cur = r.end;
         return 0;
      }
      if (id == ID_BLOCKGROUP)
      {
         /* Descend: BlockGroup wraps a single Block (plus
          * DiscardPadding/duration/refs). Scan children. */
         webm->pending_discard = 0;
         webm->pending_reference = 0;
         webm->pending_duration = -1;
         webm->pending_additions = NULL;
         webm->pending_additions_size = 0;
         r.p   = body;
         r.end = body + sz;
         continue;
      }
      if (id == ID_REFERENCEBLOCK)
      {
         webm->pending_reference = 1;
         r.p = body + sz;
         continue;
      }
      if (id == ID_BLOCKDURATION)
      {
         webm->pending_duration = webm_duration_ns(webm, body, (size_t)sz);
         r.p = body + sz;
         continue;
      }
      if (id == ID_BLOCKADDITIONS)
      {
         webm->pending_additions = body;
         webm->pending_additions_size = (size_t)sz;
         r.p = body + sz;
         continue;
      }
      if (id == ID_DISCARDPADDING)
      {
         /* Signed big-endian integer, nanoseconds; may precede the
          * Block within its BlockGroup. */
         if (sz >= 1 && sz <= 8)
            webm->pending_discard = ebml_sint(body, (size_t)sz);
         r.p = body + sz;
         continue;
      }
      if (id == ID_TIMESTAMP)
      {
         webm->cluster_ts = (int64_t)be_uint(body, (size_t)sz);
         r.p = body + sz;
         continue;
      }
      if (id == ID_SIMPLEBLOCK || id == ID_BLOCK)
      {
         ebml_reader br;
         int         bok;
         uint64_t    tracknum;
         int16_t     rel_ts;
         uint8_t     flags;
         const uint8_t *frame;
         size_t      frame_len;
         br.p = body; br.end = body + sz;
         tracknum = ebml_read_vint(&br, 1, &bok);
         if (!bok || br.p + 3 > br.end)
         { r.p = body + sz; continue; }
         rel_ts = (int16_t)((br.p[0] << 8) | br.p[1]);
         flags  = br.p[2];
         br.p  += 3;
         frame     = br.p;
         frame_len = (size_t)(br.end - br.p);
         {
            /* Map Matroska track number to our 0-based index. */
            int ti, tidx = -1;
            for (ti = 0; ti < webm->num_tracks; ti++)
               if (webm->tracks[ti].number == (int)tracknum)
               { tidx = ti; break; }
            if (tidx < 0)
            { r.p = body + sz; continue; }

            /* Lacing: bits 1-2 of flags. 0 = no lacing (one frame). */
            if ((flags & 0x06) == 0)
            {
               pkt->data      = frame;
               pkt->size      = frame_len;
               pkt->track     = tidx;
               pkt->timestamp = webm_scale_ts(webm->cluster_ts + rel_ts,
                              webm->timestamp_scale);
               pkt->keyframe  = (id == ID_SIMPLEBLOCK)
                              ? ((flags & 0x80) != 0) : 1;
               if (id == ID_BLOCK)
                  webm_group_metadata(webm, body + sz, r.end, pkt);
               pkt->discard_padding = (id == ID_BLOCK)
                  ? webm_group_discard(webm, body + sz, r.end,
                        &pkt->keyframe) : 0;
               webm->cur      = body + sz;
               return 1;
            }
            else if (!frame_len)
            { r.p = body + sz; continue; }
            else
            {
               /* Laced block: parse the frame count + sizes, stash them,
                * then return the first frame; subsequent calls drain. */
               int      nframes = frame[0] + 1;
               int      lace_type = (flags & 0x06) >> 1;
               const uint8_t *fp = frame + 1;
               const uint8_t *fend = frame + frame_len;
               int      k;
               /* Built in place: any earlier lace is fully drained or
                * abandoned by now, and lace_count stays put until this
                * table has validated. */
               uint32_t *sizes = webm->lace_frame;
               if (lace_type == 1) /* Xiph */
               {
                  int bad = 0;
                  for (k = 0; k < nframes - 1; k++)
                  {
                     uint32_t l = 0;
                     while (fp < fend && *fp == 255) { l += 255; fp++; }
                     if (fp >= fend) { bad = 1; break; }
                     l += *fp++;
                     sizes[k] = l;
                  }
                  if (bad)
                  { r.p = body + sz; continue; }
               }
               else if (lace_type == 3 && nframes > 1) /* EBML */
               {
                  ebml_reader lr; int lok = 0;
                  uint64_t first;
                  int bad = 0;
                  int64_t prev;
                  lr.p = fp; lr.end = fend;
                  first = ebml_read_vint(&lr, 1, &lok);
                  if (!lok || first > (uint64_t)(fend - lr.p))
                  { r.p = body + sz; continue; }
                  sizes[0] = (uint32_t)first;
                  prev = (int64_t)first;
                  for (k = 1; k < nframes - 1; k++)
                  {
                     /* signed vint delta; decode as vint then unbias */
                     const uint8_t *sp = lr.p;
                     int64_t bias, val;
                     uint64_t raw;
                     raw  = ebml_read_vint(&lr, 1, &lok);
                     if (!lok) { bad = 1; break; }
                     bias = (int64_t)((((uint64_t)1)
                           << (7 * (int)(lr.p - sp) - 1)) - 1);
                     val  = prev + ((int64_t)raw - bias);
                     /* Bounded before the narrowing below can hide it. */
                     if (val < 0 || (uint64_t)val > (uint64_t)(fend - lr.p))
                     { bad = 1; break; }
                     sizes[k] = (uint32_t)val;
                     prev = val;
                  }
                  if (bad)
                  { r.p = body + sz; continue; }
                  fp = lr.p;
               }
               else /* fixed-size, or a lone EBML frame with no size table */
               {
                  uint32_t each = (uint32_t)((size_t)(fend - fp)
                        / (size_t)nframes);
                  for (k = 0; k < nframes; k++)
                     sizes[k] = each;
               }
               /* last frame size = remainder */
               {
                  const uint8_t *data_start = fp;
                  const uint8_t *cursor;
                  int j;
                  if (lace_type != 2)
                  {
                     size_t avail = (size_t)(fend - data_start);
                     size_t used  = 0;
                     /* Every frame must lie within [data_start, fend).
                      * Compare with what is left: a running total can
                      * wrap back into range on a 32-bit size_t. */
                     for (k = 0; k < nframes - 1
                           && sizes[k] <= avail - used; k++)
                        used += sizes[k];
                     if (k < nframes - 1)
                     { r.p = body + sz; continue; }
                     sizes[nframes - 1] = (uint32_t)(avail - used);
                  }
                  cursor = data_start;
                  webm->lace_count = nframes;
                  webm->lace_index = 0;
                  webm->lace_track = tidx;
                  webm->lace_ts    = webm_scale_ts(
                                     webm->cluster_ts + rel_ts,
                                     webm->timestamp_scale);
                  webm->lace_keyframe = (id == ID_SIMPLEBLOCK)
                                      ? ((flags & 0x80) != 0) : 1;
                  webm->lace_duration = -1;
                  if (id == ID_BLOCK)
                  {
                     webm_group_metadata(webm, body + sz, r.end, pkt);
                     webm->lace_duration = pkt->duration_ns;
                     pkt->duration_ns = -1;
                     pkt->block_additions = NULL;
                     pkt->block_additions_size = 0;
                  }
                  webm->lace_discard = (id == ID_BLOCK)
                     ? webm_group_discard(webm, body + sz, r.end,
                           &webm->lace_keyframe) : 0;
                  for (j = 0; j < nframes; j++)
                  {
                     webm->lace_frame_ptr[j] = cursor;
                     cursor += sizes[j];
                  }
                  webm->cur = body + sz;
                  /* emit first frame now */
                  {
                     int i = webm->lace_index++;
                     pkt->data      = webm->lace_frame_ptr[i];
                     pkt->size      = webm->lace_frame[i];
                     pkt->track     = webm->lace_track;
                     pkt->timestamp = webm->lace_ts;
                     pkt->keyframe  = webm->lace_keyframe;
                     pkt->discard_padding =
                        (webm->lace_index == webm->lace_count)
                        ? webm->lace_discard : 0;
                     return webm_lace_time(webm, pkt, (unsigned)i);
                  }
               }
            }
         }
      }
      /* Any other element: skip its body. */
      r.p = body + sz;
   }
   if (webm->avail_end < webm->segment_end)
   {
      /* The walk consumed everything buffered so far without finding a
       * block; remember the position so the retry resumes here instead
       * of re-skipping (positions before r.p held no packets). */
      webm->cur = r.p;
      return RWEBM_READ_AGAIN;
   }
   webm->cur = r.end;
   return 0;
}

int rwebm_read_packet(rwebm_t *webm, rwebm_packet *pkt)
{
   return rwebm_read_packet_filtered(webm, pkt, -1);
}

int rwebm_read_packet_track(rwebm_t *webm, int track, rwebm_packet *pkt)
{
   if (!webm || track < 0 || track >= webm->num_tracks)
      return -1;
   return rwebm_read_packet_filtered(webm, pkt, track);
}

static int webm_attachment_header(rwebm_peek_t peek, void *user,
      size_t *at, size_t limit, uint32_t *id, size_t *end)
{
   uint8_t bytes[12];
   ebml_reader r;
   uint64_t size;
   size_t n = limit - *at;
   int ok;
   if (n > sizeof(bytes)) n = sizeof(bytes);
   if (!n || !peek(user, *at, bytes, n)) return 0;
   r.p = bytes;
   r.end = bytes + n;
   *id = ebml_read_id(&r);
   size = ebml_read_vint(&r, 1, &ok);
   *at += (size_t)(r.p - bytes);
   if (!*id || !ok || size > limit - *at) return 0;
   *end = *at + (size_t)size;
   return 1;
}

int rwebm_next_attachment(const rwebm_t *w, size_t *cursor,
      rwebm_peek_t peek, void *user, rwebm_attachment_t *out)
{
   size_t at, end, next;
   unsigned fields = 0;
   uint32_t id;
   if (!w || !cursor || !peek || !out) return -1;
   at = *cursor ? *cursor : w->attachments;
   if (at >= w->attachments_end) return 0;
   if (at < w->attachments || !webm_attachment_header(peek, user,
            &at, w->attachments_end, &id, &end)) return -1;
   *cursor = end;
   if (id != ID_ATTACHEDFILE) return RWEBM_READ_YIELD;
   out->name[0] = 0;
   out->size = out->offset = 0;
   while (at < end)
   {
      if (++fields > 64 || !webm_attachment_header(peek, user,
               &at, end, &id, &next)) return RWEBM_READ_YIELD;
      if (id == ID_FILENAME && next - at < sizeof(out->name))
      {
         if (!peek(user, at, out->name, next - at)) return -1;
         out->name[next - at] = 0;
      }
      else if (id == ID_FILEDATA)
      {
         out->offset = at;
         out->size = next - at;
      }
      at = next;
   }
   return out->name[0] && out->size ? 1 : RWEBM_READ_YIELD;
}

/* SeekHead positions are relative to Segment data, not the file header. */
static void parse_seekhead(rwebm_t *w, const uint8_t *p, const uint8_t *end)
{
   ebml_reader r;
   r.p = p;
   r.end = end;
   while (r.p < r.end)
   {
      int ok;
      uint32_t id = ebml_read_id(&r);
      uint64_t size = ebml_read_vint(&r, 1, &ok);
      const uint8_t *body = r.p;
      if (!id || !ok || size > (uint64_t)(r.end - body))
         break;
      if (id == ID_SEEK)
      {
         ebml_reader q;
         uint64_t target = 0, position = 0;
         int have_position = 0;
         q.p = body;
         q.end = body + (size_t)size;
         while (q.p < q.end)
         {
            uint32_t child = ebml_read_id(&q);
            uint64_t length = ebml_read_vint(&q, 1, &ok);
            const uint8_t *value = q.p;
            if (!child || !ok || length > (uint64_t)(q.end - value))
               break;
            if (child == ID_SEEKID && length <= 4)
               target = be_uint(value, (size_t)length);
            else if (child == ID_SEEKPOSITION && length && length <= 8)
            {
               position = be_uint(value, (size_t)length);
               have_position = 1;
            }
            q.p = value + (size_t)length;
         }
         if (target == ID_CUES && have_position
               && position < (uint64_t)(w->segment_end - w->seg_body))
            w->cues_at = (size_t)(w->seg_body - w->data) + (size_t)position;
      }
      r.p = body + (size_t)size;
   }
}

size_t rwebm_cues_offset(const rwebm_t *w)
{
   return w && !w->cues_loaded ? w->cues_at : 0;
}

/* Decode only the separately admitted index span. No packet cursor moves. */
int rwebm_load_cues(rwebm_t *w, const uint8_t *data, size_t available,
      int track, size_t *needed)
{
   ebml_reader r;
   uint32_t id;
   uint64_t size;
   size_t header;
   int ok;
   if (needed)
      *needed = 12;
   if (!w || !data || !needed || track < 0
         || w->cues_at > w->size || available > w->size - w->cues_at)
      return -1;
   if (available < 12)
      return 0;
   r.p = data;
   r.end = data + available;
   id = ebml_read_id(&r);
   size = ebml_read_vint(&r, 1, &ok);
   header = (size_t)(r.p - data);
   if (id != ID_CUES || !ok || size > 4u * 1024u * 1024u
         || w->cues_at > w->size || header > w->size - w->cues_at
         || size > w->size - w->cues_at - header)
   {
      w->cues_loaded = 1;
      return -1;
   }
   *needed = header + (size_t)size;
   if (available < *needed)
      return 0;
   free(w->cues);
   w->cues = NULL;
   w->num_cues = 0;
   parse_cues(w, r.p, r.p + (size_t)size, track);
   w->cues_loaded = 1;
   return 1;
}

/* ===== Open ===== */

rwebm_t *rwebm_open_memory_avail(const uint8_t *data, size_t size,
      size_t avail, int *need_more)
{
   rwebm_t    *w;
   ebml_reader r;
   int         ok;
   uint32_t    id;
   uint64_t    sz;
   const uint8_t *seg_body;
   const uint8_t *avail_end;

   if (need_more)
      *need_more = 0;
   if (avail > size)
      avail = size;
   if (!data || size < 8)
      return NULL;
   if (avail < 8)
      goto more;

   /* Header parsing is bounded by the available prefix: bytes past it
    * are not yet in the buffer, and parsing them would read
    * uninitialised memory.  At avail == size this is the old
    * behaviour. */
   avail_end = data + avail;
   r.p = data; r.end = avail_end;

   /* EBML header must come first. */
   id = ebml_read_id(&r);
   if (id != ID_EBML)
      return NULL;
   sz = ebml_read_vint(&r, 1, &ok);
   if (!ok || r.p + sz > r.end)
      goto more_or_fail;
   r.p += sz;   /* skip the EBML header body (DocType etc.) */

   /* Segment. */
   id = ebml_read_id(&r);
   if (id != ID_SEGMENT)
      goto more_or_fail;
   sz = ebml_read_vint(&r, 1, &ok);
   if (!ok)
      goto more_or_fail;
   seg_body = r.p;
   if (seg_body + sz > data + size)
      sz = (uint64_t)(data + size - seg_body); /* tolerate unknown/overlong */

   w = (rwebm_t*)calloc(1, sizeof(*w));
   if (!w)
      return NULL;
   w->data            = data;
   w->size            = size;
   w->timestamp_scale = 1000000;   /* Matroska default: 1 ms per tick      */
   w->seg_body        = seg_body;
   w->segment_end     = seg_body + sz;
   w->avail_end       = avail_end < w->segment_end
                      ? avail_end : w->segment_end;

   /* Walk the segment's top-level children for Info and Tracks; remember
    * where the first non-metadata element (usually the first Cluster)
    * begins so packet reading can start there. */
   {
      ebml_reader s;
      s.p = seg_body;
      s.end = w->avail_end;   /* == segment_end when fully resident */
      w->clusters_begin = seg_body;
      while (s.p < s.end)
      {
         uint32_t eid = ebml_read_id(&s);
         uint64_t esz = ebml_read_vint(&s, 1, &ok);
         const uint8_t *ebody = s.p;
         if (!eid || !ok || ebody + esz > s.end)
            break;
         if (eid == ID_SEEKHEAD)
            parse_seekhead(w, ebody, ebody + esz);
         else if (eid == ID_INFO)
         {
            ebml_reader ir;
            ir.p = ebody; ir.end = ebody + esz;
            while (ir.p < ir.end)
            {
               int      iok;
               uint32_t iid = ebml_read_id(&ir);
               uint64_t isz = ebml_read_vint(&ir, 1, &iok);
               const uint8_t *ibody = ir.p;
               if (!iid || !iok || ibody + isz > ir.end)
                  break;
               if (iid == ID_TIMESTAMPSCALE)
               {
                  int64_t ts = (int64_t)be_uint(ibody, (size_t)isz);
                  /* Matroska caps this at 10 ms/tick; reject nonsense and
                   * keep the 1 ms default so timestamp math stays sane. */
                  if (ts > 0 && ts <= 10000000)
                     w->timestamp_scale = ts;
               }
               else if (iid == ID_DURATION)
                  w->duration_ticks = be_float(ibody, (size_t)isz);
               ir.p = ibody + isz;
            }
         }
         else if (eid == ID_ATTACHMENTS)
         {
            w->attachments = (size_t)(ebody - data);
            w->attachments_end = w->attachments + (size_t)esz;
         }
         else if (eid == ID_TRACKS)
         {
            ebml_reader tr;
            tr.p = ebody; tr.end = ebody + esz;
            while (tr.p < tr.end && w->num_tracks < RWEBM_MAX_TRACKS)
            {
               int      tok;
               uint32_t tid = ebml_read_id(&tr);
               uint64_t tsz = ebml_read_vint(&tr, 1, &tok);
               const uint8_t *tbody = tr.p;
               if (!tid || !tok || tbody + tsz > tr.end)
                  break;
               if (tid == ID_TRACKENTRY)
               {
                  parse_track_entry(tbody, tbody + tsz,
                        &w->tracks[w->num_tracks], &w->languages[w->num_tracks]);
                  w->num_tracks++;
               }
               tr.p = tbody + tsz;
            }
            /* First cluster/data starts right after Tracks. */
            w->clusters_begin = ebody + esz;
         }
         else if (eid == ID_CUES)
            parse_cues(w, ebody, ebody + esz, 0);
         s.p = ebody + esz;
      }
   }

   if (w->num_tracks == 0)
   {
      /* No Tracks within the available prefix: either the header is
       * still arriving (retry with more) or the file is malformed.
       * A Cues element ahead of the missing Tracks will have already
       * allocated the index, so release that too - rwebm_close is not
       * going to run for a handle that was never returned. */
      free(w->cues);
      free(w);
      goto more_or_fail;
   }

   w->cur        = w->clusters_begin;
   w->cluster_ts = 0;
   return w;

more_or_fail:
   if (avail == size)
      return NULL;
more:
   if (need_more)
      *need_more = 1;
   return NULL;
}

rwebm_t *rwebm_open_memory(const uint8_t *data, size_t size)
{
   return rwebm_open_memory_avail(data, size, size, NULL);
}

void rwebm_set_avail(rwebm_t *webm, size_t avail)
{
   const uint8_t *e;
   if (!webm)
      return;
   if (avail > webm->size)
      avail = webm->size;
   e = webm->data + avail;
   if (e > webm->segment_end)
      e = webm->segment_end;
   /* An exact store, not a raise: see rmp4_set_avail.  A windowed
    * caller's bound follows its feed frontier down as well as up -
    * after a loop's rewind the old high-water bound would admit walks
    * onto pages the window decommitted. */
   webm->avail_end = e;
}
