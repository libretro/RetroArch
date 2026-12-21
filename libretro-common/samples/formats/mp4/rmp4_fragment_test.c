/* formats/mp4/rmp4.c's movie fragments (moof/traf/trun), against
 * fragmented MP4s built here byte by byte:
 *
 *  - valid: two samples addressed through a trun data offset come
 *    back as packets holding exactly their bytes;
 *  - wrap: a tfhd base-data-offset near 2^64 whose sample end wraps
 *    round to inside the file gives no packet pointing outside it;
 *  - countless: a trun declaring 2^32-1 samples of no size, with no
 *    per-sample fields, opens at once rather than walking them all.
 *
 * Plain C and the C library only. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <formats/rmp4.h>

#ifdef RMP4_TEST_ALLOCATOR
static unsigned fail_next_malloc;
static unsigned fail_next_realloc;
static void *rmp4_test_malloc(size_t size)
{
   if (fail_next_malloc)
   {
      fail_next_malloc = 0;
      return NULL;
   }
   return malloc(size);
}
static void *rmp4_test_realloc(void *ptr, size_t size)
{
   if (fail_next_realloc)
   {
      fail_next_realloc = 0;
      return NULL;
   }
   return realloc(ptr, size);
}
#define malloc rmp4_test_malloc
#define realloc rmp4_test_realloc
#include "../../../formats/mp4/rmp4.c"
#undef malloc
#undef realloc
#endif

#include "../../../formats/mp4/rsvq1.h"
#include "../../../formats/mp4/rqdm2.h"

static int failures;

#define CHECK(cond, ...) do { if (!(cond)) { \
   printf("FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

/* ---- a box writer ---- */
typedef struct { uint8_t b[4096]; size_t n; } buf_t;

static void put8(buf_t *w, unsigned v)  { w->b[w->n++] = (uint8_t)v; }
static void put32(buf_t *w, uint32_t v)
{ put8(w, v >> 24); put8(w, v >> 16); put8(w, v >> 8); put8(w, v); }
static void put64(buf_t *w, uint64_t v)
{ put32(w, (uint32_t)(v >> 32)); put32(w, (uint32_t)v); }
static void putz(buf_t *w, size_t n) { while (n--) put8(w, 0); }
static void put4cc(buf_t *w, const char *s)
{ put8(w, s[0]); put8(w, s[1]); put8(w, s[2]); put8(w, s[3]); }

/* Opens a box; box_end() writes its size */
static size_t box(buf_t *w, const char *type)
{ size_t at = w->n; put32(w, 0); put4cc(w, type); return at; }
static void box_end(buf_t *w, size_t at)
{
   uint32_t sz = (uint32_t)(w->n - at);
   w->b[at] = sz >> 24; w->b[at + 1] = sz >> 16;
   w->b[at + 2] = sz >> 8; w->b[at + 3] = sz;
}

#ifdef RMP4_TEST_ALLOCATOR
/* mp4creator writes MPEG audio and video without DecoderSpecificInfo.
 * The sample entry alone cannot distinguish these from AAC or Part 2. */
static void test_quicktime_fields(void)
{
   rmp4_itrack t;
   buf_t w = {{0},0};
   size_t entry, field;
   memset(&t, 0, sizeof(t));
   t.pub.type = RMP4_TRACK_VIDEO;
   put32(&w, 0); put32(&w, 1);
   entry = box(&w, "mjpa");
   putz(&w, 24); put32(&w, (720u << 16) | 576); putz(&w, 50);
   field = box(&w, "fiel");
   put8(&w, 2); put8(&w, 1);
   box_end(&w, field); box_end(&w, entry);
   rmp4_parse_stsd(&t, w.b, w.n);
   CHECK(t.pub.codec == RMP4_CODEC_MJPA && t.pub.height == 576,
         "MJPA top field first");
   w.b[w.n - 1] = 6;
   t.pub.codec = RMP4_CODEC_UNKNOWN;
   rmp4_parse_stsd(&t, w.b, w.n);
   CHECK(t.pub.codec == RMP4_CODEC_UNKNOWN, "MJPA unsupported field order");

   memset(&t, 0, sizeof(t));
   t.pub.type = RMP4_TRACK_AUDIO;
   w.n = 0;
   put32(&w, 0); put32(&w, 1);
   entry = box(&w, "sowt");
   putz(&w, 16); put32(&w, (2u << 16) | 16);
   put32(&w, 0); put32(&w, 48000u << 16);
   box_end(&w, entry);
   rmp4_parse_stsd(&t, w.b, w.n);
   CHECK(t.pub.codec == RMP4_CODEC_PCM && t.pub.pcm_bits == 16
         && !t.pub.pcm_big_endian && t.pub.channels == 2
         && t.pub.sample_rate == 48000, "QuickTime little-endian PCM");
}

static void test_quicktime_animation(void)
{
   rmp4_t *m = (rmp4_t*)calloc(1, sizeof(*m));
   rmp4_itrack *t;
   rmp4_stbl tables;
   buf_t w = {{0},0};
   size_t entry;
   CHECK(m != NULL, "Animation fixture allocation");
   if (!m) return;
   m->num_tracks = 1;
   t = &m->trk[0];
   t->pub.type = RMP4_TRACK_VIDEO;
   put32(&w, 0); put32(&w, 1);
   entry = box(&w, "rle ");
   putz(&w, 24); put32(&w, (640u << 16) | 480);
   putz(&w, 46); put32(&w, 0x0010ffff);
   box_end(&w, entry);
   rmp4_parse_stsd(t, w.b, w.n);
   CHECK(t->pub.codec == RMP4_CODEC_QTRLE16, "16-bit QuickTime Animation");

   memset(t, 0, sizeof(*t));
   t->pub.type = RMP4_TRACK_AUDIO;
   t->timescale = 11025;
   w.n = 0;
   put32(&w, 0); put32(&w, 1);
   entry = box(&w, "alaw");
   putz(&w, 16); put32(&w, (1u << 16) | 16);
   put32(&w, 0); put32(&w, 11025u << 16);
   box_end(&w, entry);
   rmp4_parse_stsd(t, w.b, w.n);
   CHECK(t->pub.codec == RMP4_CODEC_PCM && t->pub.pcm_alaw &&
         t->pub.pcm_bits == 8, "A-law stores one byte per channel");

   /* More decoded frames than the sample-record limit, two chunks. */
   memset(&tables, 0, sizeof(tables));
   w.n = 0;
   tables.stsz = w.b; tables.stsz_size = 12;
   put32(&w, 0); put32(&w, 1); put32(&w, 8000003);
   tables.stts = w.b + w.n; tables.stts_size = 16;
   put32(&w, 0); put32(&w, 1); put32(&w, 8000003); put32(&w, 1);
   tables.stsc = w.b + w.n; tables.stsc_size = 32;
   put32(&w, 0); put32(&w, 2);
   put32(&w, 1); put32(&w, 8000000); put32(&w, 1);
   put32(&w, 2); put32(&w, 3); put32(&w, 1);
   tables.stco = w.b + w.n; tables.stco_size = 16;
   put32(&w, 0); put32(&w, 2); put32(&w, 16); put32(&w, 8000050);
   CHECK(rmp4_build_samples(t, &tables, 8000053) && t->count == 2 &&
         t->size[0] == 8000000 && t->size[1] == 3 &&
         t->pts[1] == rmp4_ticks_to_ns(8000000, 11025) &&
         t->sample_ticks == 8000003, "A-law chunk sizes and timestamps");
   rmp4_close(m);
}

static void test_wmv3_strf(void)
{
   unsigned extra;
   for (extra = 0; extra <= 2; extra++)
   {
      rmp4_itrack t;
      buf_t w = {{0},0};
      size_t entry, field;
      memset(&t, 0, sizeof(t));
      t.pub.type = RMP4_TRACK_VIDEO;
      put32(&w, 0); put32(&w, 1);
      entry = box(&w, "WMV3");
      putz(&w, 24); put32(&w, (720u << 16) | 576); putz(&w, 50);
      field = box(&w, "strf");
      put8(&w, extra ? 45 : 44); putz(&w, 15);
      put32(&w, 0x574d5633); putz(&w, 20);
      put32(&w, 0x4df10001);
      if (extra) put8(&w, extra - 1);
      box_end(&w, field);
      field = box(&w, "ASF ");
      put32(&w, 0x02000000); put32(&w, 0x1f200000);
      box_end(&w, field);
      box_end(&w, entry);
      rmp4_parse_stsd(&t, w.b, w.n);
      if (extra == 2)
         CHECK(t.pub.codec != RMP4_CODEC_WMV3, "reject unknown WMV3 extension");
      else
         CHECK(t.pub.codec == RMP4_CODEC_WMV3 && t.pub.codec_private_size == 4
               && t.pub.codec_private[3] == 1 && t.pub.asf_stream == 2,
               "QuickTime WMV3 sequence excludes optional zero padding");
   }
}

static void test_quicktime_aac(void)
{
   rmp4_itrack t;
   buf_t w;
   size_t entry, wave, esds;
   memset(&t, 0, sizeof(t));
   t.pub.type = RMP4_TRACK_AUDIO;
   w.n = 0;
   put32(&w, 0); put32(&w, 1);
   entry = box(&w, "mp4a");
   putz(&w, 8); put32(&w, 0x10000); putz(&w, 16);
   put32(&w, 1024); putz(&w, 12);
   wave = box(&w, "wave");
   put32(&w, 12); put32(&w, 0x66726d61); put32(&w, 0x6d703461);
   esds = box(&w, "esds");
   put32(&w, 0);
   put8(&w, 3); put8(&w, 22); putz(&w, 3);
   put8(&w, 4); put8(&w, 17); put8(&w, 0x40);
   put8(&w, 0x15); putz(&w, 11);
   put8(&w, 5); put8(&w, 2); put8(&w, 0x12); put8(&w, 0x10);
   box_end(&w, esds);
   box_end(&w, wave);
   box_end(&w, entry);
   rmp4_parse_stsd(&t, w.b, w.n);
   CHECK(t.pub.codec == RMP4_CODEC_AAC && t.pub.codec_private_size == 2
         && !memcmp(t.pub.codec_private, "\x12\x10", 2),
         "QuickTime version 1 mp4a with wave/esds");
}

static void test_mpeg_entries(void)
{
   static const unsigned types[] = { 0x6a, 0x61, 0x20, 0x6b, 0x69, 0x40 };
   unsigned i;
   for (i = 0; i < sizeof(types) / sizeof(types[0]); i++)
   {
      int video = i < 3;
      rmp4_itrack t;
      buf_t w;
      size_t entry, esds;
      memset(&t, 0, sizeof(t));
      t.pub.type = video ? RMP4_TRACK_VIDEO : RMP4_TRACK_AUDIO;
      w.n = 0;
      put32(&w, 0); put32(&w, 1);
      entry = box(&w, video ? "mp4v" : "mp4a");
      putz(&w, video ? 78 : 28);
      esds = box(&w, "esds");
      put32(&w, 0);
      put8(&w, 3); put8(&w, 18); putz(&w, 3);
      put8(&w, 4); put8(&w, 13); put8(&w, types[i]);
      put8(&w, video ? 0x11 : 0x15); putz(&w, 11);
      box_end(&w, esds);
      box_end(&w, entry);
      rmp4_parse_stsd(&t, w.b, w.n);
      CHECK(t.pub.object_type == types[i] && t.pub.codec ==
            (types[i] == 0x20 ? RMP4_CODEC_MPEG4_VIDEO :
             types[i] == 0x40 ? RMP4_CODEC_UNKNOWN :
             video ? RMP4_CODEC_MPEG_VIDEO : RMP4_CODEC_MPEG_AUDIO),
            "MPEG object type %x", types[i]);
   }
}
#endif

/* ftyp + moov for one audio track (ID 1, timescale 1000) with an empty
 * sample table and trex defaults of @dflt_size bytes, @dflt_dur ticks */
static void head_private(buf_t *w, uint32_t dflt_size, uint32_t dflt_dur,
      const char *sample, const char *config, size_t *config_pos)
{
   size_t moov, trak, mdia, minf, stbl, b, mvex;
   b = box(w, "ftyp"); put4cc(w, "iso6"); put32(w, 0); put4cc(w, "iso6");
   box_end(w, b);
   moov = box(w, "moov");
   b = box(w, "mvhd"); putz(w, 12); put32(w, 1000); put32(w, 0); putz(w, 80);
   box_end(w, b);
   trak = box(w, "trak");
   b = box(w, "tkhd"); putz(w, 12); put32(w, 1); putz(w, 68); box_end(w, b);
   mdia = box(w, "mdia");
   b = box(w, "mdhd"); putz(w, 12); put32(w, 1000); putz(w, 8); box_end(w, b);
   b = box(w, "hdlr"); putz(w, 8); put4cc(w, sample && !strcmp(sample, "tx3g") ? "sbtl" : sample ? "vide" : "soun"); putz(w, 13);
   box_end(w, b);
   minf = box(w, "minf");
   stbl = box(w, "stbl");
   b = box(w, "stsd"); put32(w, 0); put32(w, sample ? 1 : 0);
   if (sample)
   {
      size_t entry = box(w, sample), child;
      putz(w, 78);
      child = box(w, config);
      *config_pos = w->n;
      put32(w, 0x01020304);
      box_end(w, child); box_end(w, entry);
   }
   box_end(w, b);
   box_end(w, stbl); box_end(w, minf); box_end(w, mdia); box_end(w, trak);
   mvex = box(w, "mvex");
   b = box(w, "trex"); putz(w, 4); put32(w, 1); put32(w, 1);
   put32(w, dflt_dur); put32(w, dflt_size); put32(w, 0); box_end(w, b);
   box_end(w, mvex);
   box_end(w, moov);
}

static void head(buf_t *w, uint32_t dflt_size, uint32_t dflt_dur)
{
   head_private(w, dflt_size, dflt_dur, NULL, NULL, NULL);
}

static void test_long_fragment(void)
{
   static buf_t w;
   const uint32_t count = 262146;
   uint32_t stored = 0, offset;
   size_t moof, traf, b, data_offset, length;
   uint8_t *bytes;
   rmp4_t *m;
   rmp4_packet packet;
   memset(&w, 0, sizeof(w));
   head(&w, 1, 1);
   moof = box(&w, "moof");
   traf = box(&w, "traf");
   b = box(&w, "tfhd"); put32(&w, 0); put32(&w, 1); box_end(&w, b);
   b = box(&w, "trun"); put32(&w, 1); put32(&w, count);
   data_offset = w.n; put32(&w, 0); box_end(&w, b);
   box_end(&w, traf); box_end(&w, moof);
   put32(&w, count + 8); put4cc(&w, "mdat");
   offset = (uint32_t)(w.n - moof);
   w.b[data_offset] = offset >> 24; w.b[data_offset + 1] = offset >> 16;
   w.b[data_offset + 2] = offset >> 8; w.b[data_offset + 3] = offset;
   length = w.n + count;
   bytes = (uint8_t*)calloc(length, 1);
   CHECK(bytes != NULL, "long fragment: fixture allocation");
   if (!bytes) return;
   memcpy(bytes, w.b, w.n);
   bytes[length - 1] = 73;
   m = rmp4_open_memory(bytes, length);
   CHECK(m != NULL, "long fragment: opens");
   if (m)
   {
      CHECK(rmp4_track_pts(m, 0, &stored) && stored == count,
            "long fragment: retain all samples, got %u", stored);
      CHECK(rmp4_select_track_sample(m, 0, count - 1)
            && rmp4_read_packet(m, &packet) == 1 && packet.size == 1
            && packet.data[0] == 73, "long fragment: tail seek and read");
      rmp4_close(m);
   }
#ifdef RMP4_TEST_ALLOCATOR
   fail_next_realloc = 1;
   m = rmp4_open_memory(bytes, length);
   CHECK(!fail_next_realloc && !m,
         "long fragment: allocation failure cannot publish a truncated movie");
   rmp4_close(m);
#endif
   free(bytes);
}

/* A released metadata page can disappear while decoder configuration must
 * remain usable by a later seek or backend replacement. */
static void test_2vuy(void)
{
   buf_t w;
   size_t config_pos;
   rmp4_t *m;
   const rmp4_track *track;
   memset(&w, 0, sizeof(w));
   head_private(&w, 0, 10, "2vuy", "free", &config_pos);
   m = rmp4_open_memory(w.b, w.n);
   CHECK(m != NULL, "2vuy: metadata fixture opens");
   if (!m) return;
   track = rmp4_get_track(m, 0);
   CHECK(track && track->codec == RMP4_CODEC_UYVY, "2vuy: packed 4:2:2");
   rmp4_close(m);
}

static void test_flv(void)
{
   static const uint8_t flv[] = {
      'F','L','V',1,5,0,0,0,9,0,0,0,0,
      8,0,0,3,0,0,0,0,0,0,0,0x2b,0xff,0xf3,0,0,0,14,
      9,0,0,15,0,0,40,0,0,0,0,0x12,
      0,0,132,0,8,8,2,39,255,255,255,255,255,254,0,0,0,26
   };
   size_t lo, hi;
   int more;
   rmp4_t *m = rmp4_open_memory_avail(flv, sizeof(flv), 16, &more, &lo, &hi);
   CHECK(!m && more && !lo && hi == sizeof(flv), "FLV incomplete index");
   m = rmp4_open_memory(flv, sizeof(flv));
   CHECK(m && rmp4_num_tracks(m) == 2, "FLV track count");
   if (!m) return;
   CHECK(rmp4_get_track(m, 0)->codec == RMP4_CODEC_SPARK
         && rmp4_get_track(m, 0)->width == 16
         && rmp4_track_sample_key(m, 0, 0) == 1
         && rmp4_track_pts(m, 0, NULL)[0] == 40000000, "FLV Spark picture");
   CHECK(rmp4_track_sample_span(m, 1, 0, &lo, &hi)
         && lo == 25 && hi == 27, "FLV MP3 payload");
   rmp4_close(m);
}

static void test_qdm2(void)
{
   /* Type 18, frequency 1, level 17, phase 0, then two eight-hop
    * skips. The adjacent bins cancel at t=0 and add at t=128. */
   static const uint8_t tone[] = {3, 4, 18, 2, 34, 0};
   static const uint8_t bad[] = {3, 4, 18, 3, 34, 0};
   static const uint8_t checksum[] = {2, 6, 0, 0, 18, 2, 34, 0};
   size_t n;
   rqdm2 *q = qd_open();
   CHECK(q, "QDM2 allocation");
   if (!q) return;
   for (n = 0; n < sizeof(tone); n++)
      CHECK(!qd_decode(q, tone, n), "QDM2 truncated packet");
   CHECK(!qd_decode(q, bad, sizeof(bad)), "QDM2 subpacket length");
   CHECK(!qd_decode(q, checksum, sizeof(checksum)), "QDM2 checksum");
   CHECK(qd_decode(q, tone, sizeof(tone)), "QDM2 tone");
   CHECK(q->pcm[256] == 0 && q->pcm[320] == 107 && q->pcm[384] == -215,
         "QDM2 inverse transform and overlap");
   qd_reset(q, 9);
   CHECK(q->next == 7 && qd_decode(q, tone, sizeof(tone))
         && q->pcm[384] == -215, "QDM2 seek preroll");
   free(q);
}

static void test_svq1(void)
{
   /* Custom 16x16 size, three unsplit mean-only blocks at 128,
    * followed by a P picture with all three blocks skipped. */
   static const uint8_t intra[] = {
      0,0,0x80,0,7,1,0,0x10,0x14,0x95,0x25,0x49
   };
   static const uint8_t skip[] = {0,0,0x80,5,0x38};
   buf_t w = {{0},0};
   size_t config_pos, i;
   rmp4_t *m;
   svq1_t *v;
   head_private(&w, 0, 10, "SVQ1", "free", &config_pos);
   m = rmp4_open_memory(w.b, w.n);
   CHECK(m && rmp4_get_track(m, 0)
         && rmp4_get_track(m, 0)->codec == RMP4_CODEC_SVQ1, "SVQ1 entry");
   if (m) rmp4_close(m);

   v = svq1_open(16, 16);
   CHECK(v, "SVQ1 allocation");
   if (!v) return;
   CHECK(!svq1_decode(v, skip, sizeof(skip)), "SVQ1 missing reference");
   CHECK(svq1_decode(v, intra, sizeof(intra)), "SVQ1 intra");
   for (i = 0; i < sizeof(intra); i++)
      CHECK(!svq1_decode(v, intra, i), "SVQ1 truncated frame");
   CHECK(svq1_decode(v, skip, sizeof(skip)), "SVQ1 skipped blocks");
   if (v->frame)
      for (i = 0; i < v->size; i++)
         CHECK(v->frame[i] == 128, "SVQ1 reference preserved");
   svq1_free(v);
}

#ifdef HAVE_RMPEG1
/* A cut m1s sample with a picture start code split between two PES
 * packets, with an audio payload in between. */
static void test_mpeg_ps(void)
{
   static const uint8_t bytes[] = {
      0,0,1,0xba,0x21,0,3,0x19,0x41,0x80,0x1b,0x91,
      0,0,1,0xe0,0,17,15, 0,0,1,0xb3,0x16,1,0x20,0x83,
      0,0,1,0,0,8,0,0,
      0,0,1,0xc0,0,5,15, 0xff,0xfd,0xb0,0,
      0,0,1,0xe0,0,11,15, 1,0,0,16, 0,0,1,0,0,16
   };
   buf_t w = {{0},0};
   size_t moov, trak, mdia, minf, stbl, b, off, lo, hi;
   int more;
   rmp4_t *m;
   rmp4_packet packet;
   const rmp4_track *audio;
   moov = box(&w,"moov");
   b = box(&w,"mvhd");
   putz(&w,12); put32(&w,90000); put32(&w,900000); putz(&w,4); box_end(&w,b);
   trak = box(&w,"trak");
   mdia = box(&w,"mdia");
   b = box(&w,"mdhd");
   putz(&w,12); put32(&w,90000); putz(&w,8); box_end(&w,b);
   b = box(&w,"hdlr");
   putz(&w,8); put4cc(&w,"MPEG"); box_end(&w,b);
   minf = box(&w,"minf");
   stbl = box(&w,"stbl");
   b = box(&w,"stsd");
   put32(&w,0); put32(&w,1); put32(&w,16);
   put4cc(&w,"m1s "); putz(&w,8); box_end(&w,b);
   b = box(&w,"stsz");
   put32(&w,0); put32(&w,100000); put32(&w,1); box_end(&w,b);
   b = box(&w,"stco");
   put32(&w,0); put32(&w,1);
   off = w.n + 12;
   put32(&w,(uint32_t)off); box_end(&w,b);
   box_end(&w,stbl); box_end(&w,minf); box_end(&w,mdia);
   box_end(&w,trak); box_end(&w,moov);
   put32(&w,100008); put4cc(&w,"mdat");
   memcpy(w.b+w.n, bytes, sizeof(bytes));
   w.n += sizeof(bytes);
   m = rmp4_open_memory_avail(w.b,w.n,off,&more,&lo,&hi);
   CHECK(!m && more && lo == off && hi == w.n, "PS window request");
   rmp4_close(m);
   m = rmp4_open_memory(w.b,w.n);
   CHECK(m && rmp4_num_tracks(m) == 2, "PS track count");
   if (!m) return;
   audio = rmp4_get_track(m,1);
   CHECK(audio && audio->codec == RMP4_CODEC_MPEG_AUDIO &&
         audio->sample_rate == 44100 && audio->channels == 2 &&
         audio->index_end == w.n, "PS layer II metadata");
   CHECK(rmp4_duration_ns(m) == 80000000, "PS truncated duration");
   CHECK(rmp4_read_packet(m,&packet) == 1 && packet.track == 0 &&
         packet.keyframe && packet.size == 14, "PS sequence and I picture");
   CHECK(rmp4_read_packet(m,&packet) == 1 && packet.track == 0 &&
         packet.size == 6 && !memcmp(packet.data,"\0\0\1\0\0\20",6),
         "PS split picture");
   CHECK(rmp4_read_packet(m,&packet) == 1 && packet.track == 1 &&
         packet.size == 4 && packet.data == w.b+off+42, "PS audio span");
   CHECK(!rmp4_read_packet(m,&packet), "PS drops cut tail");
   rmp4_close(m);

   /* The sector address 00:01:00 looks like a picture prefix.
    * Keep it outside the PES parser even when a picture spans sectors. */
   w.n = off + 35;
   putz(&w, off + 2328 - w.n);
   put8(&w, 0);
   memset(w.b+w.n, 255, 10); w.n += 10;
   put8(&w, 0); put32(&w, 0x00010002);
   putz(&w, 8);
   memcpy(w.b+w.n, bytes, 12); w.n += 12;
   memcpy(w.b+w.n, bytes+35, sizeof(bytes)-35); w.n += sizeof(bytes)-35;
   m = rmp4_open_memory(w.b,w.n);
   CHECK(m && rmp4_num_tracks(m) == 2 && rmp4_duration_ns(m) == 80000000 &&
         rmp4_read_packet(m,&packet) == 1 && packet.size == 14 &&
         rmp4_read_packet(m,&packet) == 1 && packet.size == 6 &&
         !memcmp(packet.data,"\0\0\1\0\0\20",6), "PS VCD sector gap");
   rmp4_close(m);
}
#endif


static void test_asf_sample(void)
{
   /* Two video objects share a packet. The second continues in
    * another packet. Each MOV sample ends at its own last payload. */
   static const uint8_t sample[] = {
      0x82,0,0,9,0x5d,0,0,0,0,0,0,0,0x82,
      0x82,1,0,0,0,0,8,2,0,0,0,0,0,0,0,2,0,10,11,
      2,2,0,0,0,0,8,3,0,0,0,0,0,0,0,1,0,12,
      0x82,0,0,9,0x5d,0,0,0,0,0,0,0,0x81,
      2,2,1,0,0,0,8,3,0,0,0,0,0,0,0,2,0,13,14
   };
   rmp4_track t;
   uint8_t out[3];
   memset(&t, 0, sizeof(t));
   t.asf_stream = 2;
   t.asf_packet_size = 50;
   CHECK(rmp4_asf_object(&t, sample, 32, out, sizeof(out)) == 2
         && out[0] == 10 && out[1] == 11, "first ASF object");
   CHECK(rmp4_asf_object(&t, sample, sizeof(sample), out, sizeof(out)) == 3
         && out[0] == 12 && out[1] == 13 && out[2] == 14, "split ASF object");
   CHECK(!rmp4_asf_object(&t, sample, sizeof(sample)-1, out, sizeof(out)),
         "incomplete ASF payload");
   CHECK(!rmp4_asf_object(&t, sample, sizeof(sample), out, 2),
         "ASF output capacity");
}

static void test_raw_depth(void)
{
   buf_t w;
   size_t config_pos;
   unsigned depth;
   for (depth = 8; depth <= 24; depth += 8)
   {
      rmp4_t *m;
      const rmp4_track *track;
      memset(&w, 0, sizeof(w));
      head_private(&w, 0, 10, "raw ", "free", &config_pos);
      /* Depth precedes the colour table ID and child box header. */
      w.b[config_pos - 11] = (uint8_t)depth;
      m = rmp4_open_memory(w.b, w.n);
      CHECK(m != NULL, "raw: metadata fixture opens");
      if (!m) return;
      track = rmp4_get_track(m, 0);
      CHECK(track && track->codec == (depth == 16
            ? RMP4_CODEC_RGB555BE : RMP4_CODEC_UNKNOWN), "raw depth %u", depth);
      rmp4_close(m);
   }
}

static void test_private(const char *sample, const char *config,
      enum rmp4_codec codec)
{
   static buf_t w;
   static const uint8_t expected[] = { 1, 2, 3, 4 };
   size_t config_pos = 0;
   rmp4_t *m;
   const rmp4_track *track;
   memset(&w, 0, sizeof(w));
   head_private(&w, 0, 10, sample, config, &config_pos);
   m = rmp4_open_memory(w.b, w.n);
   CHECK(m != NULL, "%s: metadata fixture opens", sample);
   if (!m) return;
   track = rmp4_get_track(m, 0);
   CHECK(track && track->codec == codec, "%s: codec recognised", sample);
   CHECK(track && track->codec_private_size == sizeof(expected),
         "%s: configuration length", sample);
   memset(w.b + config_pos, 0, sizeof(expected));
   rmp4_rewind(m);
   if (track && track->codec_private_size == sizeof(expected))
      CHECK(!memcmp(track->codec_private, expected, sizeof(expected)),
            "%s: decoder configuration survives released input", sample);
   rmp4_close(m);
#ifdef RMP4_TEST_ALLOCATOR
   memset(&w, 0, sizeof(w));
   head_private(&w, 0, 10, sample, config, &config_pos);
   fail_next_malloc = 1;
   m = rmp4_open_memory(w.b, w.n);
   CHECK(!fail_next_malloc, "%s: configuration allocation failure injected", sample);
   CHECK(!m || !rmp4_num_tracks(m), "%s: allocation failure rejects track", sample);
   rmp4_close(m);
#endif
}

/* Every packet the demuxer gives, checked to lie inside the file */
static int read_all(rmp4_t *m, const buf_t *w, const char *name,
      const uint8_t **first)
{
   rmp4_packet pkt;
   int n = 0, r;
   for (;;)
   {
      size_t lo = 17, hi = 19;
      size_t again_lo = 23, again_hi = 29;
      rmp4_read_span(m, &lo, &hi);
      rmp4_read_span(m, &again_lo, &again_hi);
      CHECK(lo == again_lo && hi == again_hi,
            "%s: range query leaves the cursor intact", name);
      r = rmp4_read_packet(m, &pkt);
      if (r != 1)
         break;
      if (hi > lo)
         CHECK(lo == (size_t)(pkt.data - w->b) && hi - lo == pkt.size,
               "%s: predicted range matches packet %d", name, n);
      CHECK(pkt.data >= w->b && pkt.size <= w->n
            && (size_t)(pkt.data - w->b) <= w->n - pkt.size,
            "%s: packet %d points outside the file", name, n);
      if (!n && first)
         *first = pkt.data;
      if (++n > 16)
         break;
   }
   return n;
}

static void test_sample_cursor(rmp4_t *m, const buf_t *w, size_t payload)
{
   rmp4_packet pkt;
   size_t begin = 17, end = 19;
   rmp4_set_avail(m, 0);
   CHECK(rmp4_track_sample_span(m, 0, 1, &begin, &end)
         && begin == payload + 4 && end == payload + 8,
         "sample span: metadata without resident media");
   CHECK(!rmp4_track_sample_span(m, -1, 0, &begin, &end)
         && !rmp4_track_sample_span(m, 0, 2, &begin, &end)
         && !rmp4_track_sample_span(m, 0, 0, NULL, &end)
         && begin == payload + 4 && end == payload + 8,
         "sample span: invalid queries preserve outputs");
   CHECK(rmp4_track_sample_key(m, 0, 0) == 1,
         "sample cursor: key metadata without resident media");
   CHECK(rmp4_track_sample_key(m, -1, 0) == -1
         && rmp4_track_sample_key(m, 0, 2) == -1,
         "sample cursor: invalid key query");
   CHECK(rmp4_select_track_sample(m, 0, 1), "sample cursor: select second");
   CHECK(rmp4_consumed(m) == payload + 4,
         "sample cursor: feeder anchor follows selected sample");
   rmp4_read_span(m, &begin, &end);
   CHECK(begin == payload + 4 && end == payload + 8,
         "next packet range: metadata without resident media");
   CHECK(rmp4_read_packet(m, &pkt) == RMP4_READ_AGAIN,
         "sample cursor: read respects byte wall");
   rmp4_read_span(m, NULL, &end);
   rmp4_read_span(m, &begin, NULL);
   CHECK(begin == payload + 4 && end == payload + 8
         && rmp4_consumed(m) == payload + 4,
         "next packet range: retry and nullable outputs preserve cursor");
   CHECK(!rmp4_select_track_sample(m, -1, 0)
         && !rmp4_select_track_sample(m, 0, 2)
         && rmp4_consumed(m) == payload + 4,
         "sample cursor: invalid selection leaves position intact");
   rmp4_set_avail(m, w->n);
   CHECK(rmp4_read_packet(m, &pkt) == 1
         && pkt.data == w->b + payload + 4 && pkt.size == 4,
         "sample cursor: retry reads the selected sample");
   CHECK(rmp4_read_packet(m, &pkt) == 0, "sample cursor: selected track ends");
   rmp4_read_span(m, &begin, &end);
   CHECK(!begin && !end, "next packet range: EOF clears outputs");
   rmp4_rewind(m);
   CHECK(rmp4_consumed(m) == payload
         && rmp4_read_packet(m, &pkt) == 1 && pkt.data == w->b + payload,
         "sample cursor: rewind restores beginning");
   rmp4_read_span(m, &begin, &end);
   CHECK(begin == payload + 4 && end == payload + 8,
         "next packet range: follows rewound cursor");
#ifdef RMP4_TEST_ALLOCATOR
   {
      rmp4_itrack *track = &m->trk[0];
      uint32_t cursor = track->cursor;
      uint64_t offset = track->off[cursor];
      uint32_t size = track->size[cursor];
      track->off[cursor] = (uint64_t)m->len + 1;
      rmp4_read_span(m, &begin, &end);
      CHECK(!begin && !end, "next packet range: offset beyond file refused");
      track->off[cursor] = offset;
      track->size[cursor] = UINT32_MAX;
      rmp4_read_span(m, &begin, &end);
      CHECK(!begin && !end, "next packet range: end beyond file refused");
      track->size[cursor] = size;
   }
#endif
   rmp4_read_span(NULL, &begin, &end);
   CHECK(!begin && !end, "next packet range: null stream clears outputs");
}

#ifdef RMP4_TEST_ALLOCATOR
static void test_long_track(void)
{
   static buf_t sizes, times, chunks, offsets;
   static const uint32_t counts[] = {262143, 262144, 262145, 500000};
   rmp4_stbl tables;
   unsigned c;
   memset(&tables, 0, sizeof(tables));
   for (c = 0; c < sizeof(counts) / sizeof(counts[0]); c++)
   {
      uint32_t count = counts[c], stored = 0;
      uint8_t *bytes = (uint8_t*)calloc(count, 1);
      rmp4_t *m = (rmp4_t*)calloc(1, sizeof(*m));
      rmp4_packet packet;
      const int64_t *pts;
      CHECK(bytes && m, "long track: fixture allocation");
      if (!bytes || !m) { free(bytes); free(m); return; }
      sizes.n = times.n = chunks.n = offsets.n = 0;
      put32(&sizes, 0); put32(&sizes, 1); put32(&sizes, count);
      put32(&times, 0); put32(&times, 1);
      put32(&times, count); put32(&times, 1);
      put32(&chunks, 0); put32(&chunks, 1);
      put32(&chunks, 1); put32(&chunks, count); put32(&chunks, 1);
      put32(&offsets, 0); put32(&offsets, 1); put32(&offsets, 0);
      tables.stsz = sizes.b; tables.stsz_size = sizes.n;
      tables.stts = times.b; tables.stts_size = times.n;
      tables.stsc = chunks.b; tables.stsc_size = chunks.n;
      tables.stco = offsets.b; tables.stco_size = offsets.n;
      m->trk[0].timescale = 30;
      m->buf = bytes; m->len = m->avail = count; m->num_tracks = 1;
      CHECK(rmp4_build_samples(&m->trk[0], &tables, count),
            "long track: build %u samples", count);
      m->trk[0].pub.type = RMP4_TRACK_VIDEO;
      m->movie_timescale = 1000;
      m->movie_duration = 1;
      CHECK(rmp4_duration_ns(m) == (int64_t)count * 1000000000 / 30,
            "one-tick movie duration: use stts");
      m->movie_duration = 0;
      m->trk[0].play_edit_known = 1;
      m->trk[0].pub.presentation_duration_ns = 2000000000;
      m->trk[0].pub.presentation_delay_ns = 500000000;
      CHECK(rmp4_duration_ns(m) == 2500000000LL, "respect track edits");
      m->movie_duration = 3000;
      CHECK(rmp4_duration_ns(m) == 3000000000LL, "retain movie duration");
      pts = rmp4_track_pts(m, 0, &stored);
      CHECK(pts && stored == count, "long track: retain all %u samples, got %u", count, stored);
      bytes[count - 2] = 17; bytes[count - 1] = 29;
      CHECK(rmp4_select_track_sample(m, 0, count - 2),
            "long track: seek past old cutoff");
      CHECK(rmp4_read_packet(m, &packet) == 1 && packet.size == 1
            && packet.data[0] == 17, "long track: first tail sample");
      CHECK(rmp4_read_packet(m, &packet) == 1 && packet.size == 1
            && packet.data[0] == 29, "long track: playback continues after seek");
      CHECK(rmp4_read_packet(m, &packet) == 0, "long track: actual end of track");
      rmp4_close(m);
      /* A cut MOV still advertises the full movie and edit duration.
       * Only 143 video samples fit, even if fewer bytes are resident. */
      m = (rmp4_t*)calloc(1, sizeof(*m));
      if (!m) { free(bytes); failures++; return; }
      m->num_tracks = 1;
      m->movie_timescale = 1000;
      m->movie_duration = 352933;
      m->trk[0].pub.type = RMP4_TRACK_VIDEO;
      m->trk[0].timescale = 30;
      m->trk[0].play_edit_known = 1;
      m->trk[0].pub.presentation_duration_ns = 352933000000LL;
      CHECK(rmp4_build_samples(&m->trk[0], &tables, 143)
            && m->trk[0].count == 143
            && rmp4_duration_ns(m) == 4766666666LL,
            "cut MOV: seek timeline ends at the last complete sample");
      rmp4_close(m);
      free(bytes);
   }
   {
      rmp4_itrack *track = (rmp4_itrack*)calloc(1, sizeof(*track));
      CHECK(track != NULL, "index budget: fixture allocation");
      if (!track) return;
      sizes.n = 0;
      put32(&sizes, 0); put32(&sizes, 1); put32(&sizes, RMP4_MAX_SAMPLES + 1);
      fail_next_malloc = 1;
      CHECK(!rmp4_build_samples(track, &tables, RMP4_MAX_SAMPLES + 1)
            && !track->count && !track->off && fail_next_malloc,
            "index budget: reject excess before allocation instead of truncating");
      fail_next_malloc = 0;
      free(track);
   }
}

static void test_text_timing(void)
{
   static buf_t sizes, times, chunks, offsets;
   rmp4_stbl tables;
   rmp4_t *m = (rmp4_t*)calloc(1, sizeof(*m));
   unsigned i;
   int64_t first = -9, last = -7;
   CHECK(m != NULL, "text timing: allocation");
   if (!m) return;
   memset(&tables, 0, sizeof(tables));
   sizes.n = times.n = chunks.n = offsets.n = 0;
   put32(&sizes, 0); put32(&sizes, 1); put32(&sizes, 3);
   put32(&times, 0); put32(&times, 3);
   put32(&times, 1); put32(&times, 1501);
   put32(&times, 1); put32(&times, 0);
   put32(&times, 1); put32(&times, 2999);
   put32(&chunks, 0); put32(&chunks, 1);
   put32(&chunks, 1); put32(&chunks, 3); put32(&chunks, 1);
   put32(&offsets, 0); put32(&offsets, 1); put32(&offsets, 0);
   tables.stsz = sizes.b; tables.stsz_size = sizes.n;
   tables.stts = times.b; tables.stts_size = times.n;
   tables.stsc = chunks.b; tables.stsc_size = chunks.n;
   tables.stco = offsets.b; tables.stco_size = offsets.n;
   m->num_tracks = 1; m->len = 2048;
   m->trk[0].timescale = 3000;
   m->trk[0].pub.type = RMP4_TRACK_OTHER;
   m->trk[0].pub.presentation_duration_ns = -1;
   CHECK(rmp4_build_samples(&m->trk[0], &tables, m->len), "text timing: stts");
   CHECK(rmp4_track_text_duration(m, 0, 0) == 500333333,
         "text timing: exact rational duration");
   CHECK(rmp4_track_text_duration(m, 0, 1) == 0,
         "text timing: zero duration is retained");
   CHECK(rmp4_track_text_duration(m, 0, 2) == 999666666,
         "text timing: final sample needs no following PTS");
   CHECK(rmp4_track_text_duration(m, -1, 0) == -1
         && rmp4_track_text_duration(m, 0, 3) == -1
         && rmp4_track_text_duration(NULL, 0, 0) == -1,
         "text timing: invalid queries refused");
   CHECK(rmp4_track_text_time(m, 0, 0, &first, &last)
         && first == 0 && last == 500333333,
         "text timing: unedited movie interval");
   m->trk[0].pub.media_skip = 1500;
   m->trk[0].pub.presentation_delay_ns = 250000000;
   m->trk[0].pub.presentation_duration_ns = 700000000;
   CHECK(rmp4_track_text_time(m, 0, 0, &first, &last)
         && first == 250000000 && last == 250333333,
         "text timing: trim across first cue and leading delay");
   CHECK(rmp4_track_text_time(m, 0, 2, &first, &last)
         && first == 250333333 && last == 950000000,
         "text timing: cue clipped to edit end");
   m->trk[0].pts[0] = (int64_t)((~(uint64_t)0) >> 1) - 1;
   first = -9; last = -7;
   CHECK(!rmp4_track_text_time(m, 0, 0, &first, &last) && first == -9 && last == -7,
         "text timing: unrepresentable endpoint leaves outputs intact");
   for (i = 0; i < 1024; i++)
      CHECK(rmp4_track_append(&m->trk[0], 3 + i, 1,
               1500000000 + (int64_t)i * 1000000, i + 1, 1),
            "text timing: fragment append %u", i);
   CHECK(rmp4_track_text_duration(m, 0, 1026) == 341333333,
         "text timing: fragment duration survives array growth");
   rmp4_close(m);
   m = (rmp4_t*)calloc(1, sizeof(*m));
   CHECK(m != NULL, "text timing: audio allocation");
   if (!m) return;
   m->num_tracks = 1; m->len = 2048;
   m->trk[0].timescale = 3000;
   m->trk[0].pub.type = RMP4_TRACK_AUDIO;
   CHECK(rmp4_build_samples(&m->trk[0], &tables, m->len)
         && !m->trk[0].duration && rmp4_track_text_duration(m, 0, 0) == -1,
         "text timing: no extra table for audio/video");
   rmp4_close(m);
}

static void test_track_selection(void)
{
   static const uint8_t bytes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
   uint64_t offsets0[2] = {0, 4}, offsets1[2] = {2, 6};
   uint32_t sizes[2] = {2, 2};
   int64_t pts[2] = {0, 1000000};
   uint8_t keys[2] = {1, 0};
   rmp4_t *m = (rmp4_t*)calloc(1, sizeof(*m));
   rmp4_packet packet;
   int i;
   size_t begin = 17, end = 19;
   CHECK(m != NULL, "track selection: allocation");
   if (!m) return;
   m->buf = bytes;
   m->len = m->avail = sizeof(bytes);
   m->num_tracks = 2;
   for (i = 0; i < 2; i++)
   {
      m->trk[i].off = i ? offsets1 : offsets0;
      m->trk[i].size = sizes;
      m->trk[i].pts = pts;
      m->trk[i].key = keys;
      m->trk[i].count = 2;
   }
   CHECK(rmp4_track_sample_key(m, 0, 1) == 0,
         "track selection: non-key metadata");
   CHECK(rmp4_select_track_sample(m, 0, 1), "track selection: select second sample");
   rmp4_read_span(m, &begin, &end);
   CHECK(begin == 4 && end == 6,
         "next packet range: selected track parks the other cursor");
   CHECK(rmp4_read_packet(m, &packet) == 1
         && packet.track == 0 && packet.data == bytes + 4
         && rmp4_read_packet(m, &packet) == 0,
         "track selection: other track parked at end");
   rmp4_rewind(m);
   for (i = 0; i < 4; i++)
   {
      rmp4_read_span(m, &begin, &end);
      CHECK(begin == (size_t)i * 2 && end == (size_t)i * 2 + 2,
            "next packet range: interleaved tracks follow file order");
      CHECK(rmp4_read_packet(m, &packet) == 1
            && packet.track == (i & 1) && packet.data == bytes + i * 2,
            "track selection: rewind restores both tracks");
   }
   rmp4_read_span(m, &begin, &end);
   CHECK(!begin && !end, "next packet range: all tracks exhausted");
   rmp4_rewind(m);
   begin = 17;
   end = 19;
   offsets0[1] = sizeof(bytes) - 1;
   CHECK(!rmp4_track_sample_span(m, 0, 1, &begin, &end)
         && begin == 17 && end == 19,
         "sample span: rejects range beyond file");
   offsets0[1] = (uint64_t)-1;
   CHECK(!rmp4_track_sample_span(m, 0, 1, &begin, &end)
         && begin == 17 && end == 19,
         "sample span: rejects wrapped offset");
   CHECK(!rmp4_select_track_sample(m, 0, 1)
         && rmp4_read_packet(m, &packet) == 1 && packet.data == bytes,
         "track selection: malformed offset leaves cursors unchanged");
   free(m);
}
#endif

static void test_text_fragment(void)
{
   static buf_t w;
   size_t unused, moof, traf, b, data_offset, payload;
   rmp4_t *m;
   uint32_t delta;
   memset(&w, 0, sizeof(w));
   head_private(&w, 4, 17, "tx3g", "free", &unused);
   moof = box(&w, "moof");
   traf = box(&w, "traf");
   b = box(&w, "tfhd"); put32(&w, 0); put32(&w, 1); box_end(&w, b);
   b = box(&w, "trun"); put32(&w, 0x000101); put32(&w, 2);
   data_offset = w.n; put32(&w, 0);
   put32(&w, 1201); put32(&w, 701);
   box_end(&w, b); box_end(&w, traf); box_end(&w, moof);
   b = box(&w, "mdat"); payload = w.n;
   put32(&w, 0x00026869); put32(&w, 0x00026f6b); box_end(&w, b);
   delta = (uint32_t)(payload - moof);
   w.b[data_offset] = delta >> 24; w.b[data_offset + 1] = delta >> 16;
   w.b[data_offset + 2] = delta >> 8; w.b[data_offset + 3] = delta;
   m = rmp4_open_memory(w.b, w.n);
   CHECK(m && rmp4_num_tracks(m) == 1, "text fragment: opens");
   if (!m) return;
   CHECK(rmp4_get_track(m, 0)->type == RMP4_TRACK_OTHER
         && !strcmp(rmp4_get_track(m, 0)->codec_id, "tx3g"),
         "text fragment: codec identity");
   CHECK(rmp4_track_text_duration(m, 0, 0) == 1201000000
         && rmp4_track_text_duration(m, 0, 1) == 701000000,
         "text fragment: per-sample duration overrides trex");
   memset(w.b, 0, w.n);
   CHECK(rmp4_track_text_duration(m, 0, 1) == 701000000,
         "text fragment: duration survives released encoded metadata");
   rmp4_close(m);
}

static void test_valid(void)
{
   buf_t w;
   size_t moof, traf, b, trun_doff, mdat_payload;
   const uint8_t *first = NULL;
   rmp4_t *m;
   int n;

   memset(&w, 0, sizeof(w));
   head(&w, 0, 10);
   moof = box(&w, "moof");
   b = box(&w, "mfhd"); putz(&w, 4); put32(&w, 1); box_end(&w, b);
   traf = box(&w, "traf");
   b = box(&w, "tfhd"); put32(&w, 0); put32(&w, 1); box_end(&w, b);
   b = box(&w, "trun"); put32(&w, 0x000201); put32(&w, 2);
   trun_doff = w.n; put32(&w, 0);              /* data offset, below */
   put32(&w, 4); put32(&w, 4);                 /* sample sizes       */
   box_end(&w, b);
   box_end(&w, traf); box_end(&w, moof);
   b = box(&w, "mdat");
   mdat_payload = w.n;
   put32(&w, 0x11223344); put32(&w, 0x55667788);
   box_end(&w, b);
   /* the offset is from the moof's start */
   {
      uint32_t d = (uint32_t)(mdat_payload - moof);
      w.b[trun_doff] = d >> 24; w.b[trun_doff + 1] = d >> 16;
      w.b[trun_doff + 2] = d >> 8; w.b[trun_doff + 3] = d;
   }

   m = rmp4_open_memory(w.b, w.n);
   CHECK(m != NULL, "valid: opens");
   if (!m)
      return;
   CHECK(rmp4_get_track(m, 0)->presentation_duration_ns == -1,
         "valid: absent edit duration remains unknown");
   n = read_all(m, &w, "valid", &first);
   CHECK(n == 2, "valid: %d packets, not 2", n);
   CHECK(first == w.b + mdat_payload, "valid: the first packet is the mdat's");
   test_sample_cursor(m, &w, mdat_payload);
   rmp4_close(m);
   printf("valid: ok\n");
}

static void test_wrap(void)
{
   buf_t w;
   size_t moof, traf, b;
   rmp4_t *m;

   memset(&w, 0, sizeof(w));
   head(&w, 0, 10);
   moof = box(&w, "moof");
   b = box(&w, "mfhd"); putz(&w, 4); put32(&w, 1); box_end(&w, b);
   traf = box(&w, "traf");
   /* base-data-offset 2^64 - 16: plus a 32-byte sample, the end wraps
    * to 16, inside the file */
   b = box(&w, "tfhd"); put32(&w, 0x000001); put32(&w, 1);
   put64(&w, (uint64_t)0 - 16); box_end(&w, b);
   b = box(&w, "trun"); put32(&w, 0x000200); put32(&w, 1); put32(&w, 32);
   box_end(&w, b);
   box_end(&w, traf); box_end(&w, moof);
   b = box(&w, "mdat"); putz(&w, 64); box_end(&w, b);

   m = rmp4_open_memory(w.b, w.n);
   if (m)
   {
      read_all(m, &w, "wrap", NULL);
      rmp4_close(m);
   }
   printf("wrap: ok\n");
}

static void test_countless(void)
{
   buf_t w;
   size_t moof, traf, b;
   clock_t t0;
   double secs;
   rmp4_t *m;

   memset(&w, 0, sizeof(w));
   head(&w, 0, 1);
   moof = box(&w, "moof");
   b = box(&w, "mfhd"); putz(&w, 4); put32(&w, 1); box_end(&w, b);
   traf = box(&w, "traf");
   b = box(&w, "tfhd"); put32(&w, 0); put32(&w, 1); box_end(&w, b);
   b = box(&w, "trun"); put32(&w, 0); put32(&w, 0xFFFFFFFFu); box_end(&w, b);
   box_end(&w, traf); box_end(&w, moof);

   t0   = clock();
   m    = rmp4_open_memory(w.b, w.n);
   secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
   CHECK(secs < 1.0, "countless: open took %.1f s", secs);
   if (m)
   {
      read_all(m, &w, "countless", NULL);
      rmp4_close(m);
   }
   printf("countless: ok (%.3f s)\n", secs);
}

#ifdef RMP4_TEST_ALLOCATOR
static void edit_entry(buf_t *w, unsigned version, uint64_t duration,
      uint64_t media, uint32_t rate)
{
   if (version) { put64(w, duration); put64(w, media); }
   else { put32(w, (uint32_t)duration); put32(w, (uint32_t)media); }
   put32(w, rate);
}

/* Construct actual box bytes, including child order and malformed sizes;
 * expectations are track trim/delay values, not a replay of parser logic. */
static void test_edit_lists(void)
{
   static buf_t w, edit;
   unsigned version, mutation;
   for (version = 0; version <= 1; version++)
      for (mutation = 0; mutation < 15; mutation++)
      {
         rmp4_box moov, trak, mvhd;
         size_t moov_at, trak_at, insert, outer, inner;
         uint32_t count = mutation == 1 ? 1 : mutation == 6 ? 3 : 2;
         uint64_t delay = mutation == 9 ? ((~(uint64_t)0) >> 1) : 1500;
         uint64_t media = mutation == 5 ? (uint64_t)-2 : 128;
         uint64_t play = mutation == 12 ? ((~(uint64_t)0) >> 1)
            : mutation == 13 ? 0 : mutation == 14 ? ~(uint64_t)0 : 1000;
         int valid = mutation == 0 || mutation == 1 || mutation == 7
            || mutation == 13 || ((mutation == 9 || mutation == 12
                     || mutation == 14) && !version);
         int parsed;
         rmp4_t *m;
         memset(&w, 0, sizeof(w)); head(&w, 4, 40);
         CHECK(rmp4_find_child(w.b, w.n, RMP4_FOURCC('m','o','o','v'), &moov), "edit moov");
         CHECK(rmp4_find_child(moov.body, moov.size, RMP4_FOURCC('t','r','a','k'), &trak), "edit trak");
         moov_at = (size_t)(moov.body - w.b) - 8;
         trak_at = (size_t)(trak.body - w.b) - 8;
         insert = (size_t)(trak.body - w.b) + (size_t)trak.size;
         memset(&edit, 0, sizeof(edit));
         outer = box(&edit, "edts"); inner = box(&edit, "elst");
         put32(&edit, (mutation == 2 ? 2 : version) << 24); put32(&edit, count);
         if (count > 1)
            edit_entry(&edit, version, delay, mutation == 10 ? 0 : (uint64_t)-1,
                  mutation == 11 ? 0x00018000u : 0x00010000u);
         if (count > 2) edit_entry(&edit, version, 500, 0, 0x00010000u);
         edit_entry(&edit, version, play, media, mutation == 3 ? 0 : 0x00010000u);
         box_end(&edit, inner); box_end(&edit, outer);
         if (mutation == 4) edit.n--;
         memmove(w.b + insert + edit.n, w.b + insert, w.n - insert);
         memcpy(w.b + insert, edit.b, edit.n); w.n += edit.n;
         /* Patch just the two enclosing sizes. */
         {
            size_t end = w.n;
            w.n = insert + edit.n; box_end(&w, trak_at);
            w.n = end; box_end(&w, moov_at);
         }
         CHECK(rmp4_find_child(w.b, w.n, RMP4_FOURCC('m','o','o','v'), &moov), "edited moov");
         CHECK(rmp4_find_child(moov.body, moov.size, RMP4_FOURCC('m','v','h','d'), &mvhd), "edit mvhd");
         if (mutation == 8)
         {
            size_t scale = (size_t)(mvhd.body - w.b) + 12;
            memset(w.b + scale, 0, 4);
         }
         if (mutation == 7)
         {
            uint8_t header[128];
            size_t start = (size_t)(mvhd.body - w.b) - 8;
            size_t n = (size_t)mvhd.size + 8;
            memcpy(header, w.b + start, n);
            memmove(w.b + start, w.b + start + n, w.n - start - n);
            memcpy(w.b + w.n - n, header, n);
         }
         m = (rmp4_t*)calloc(1, sizeof(*m));
         CHECK(m != NULL, "edit allocation");
         if (!m) continue;
         parsed = rmp4_parse_moov(m, w.b + moov_at + 8, w.n - moov_at - 8);
         if (mutation == 8 || ((mutation == 9 || mutation == 12) && version))
            CHECK(!parsed, "edit v%u mutation%u must reject unrepresentable delay", version, mutation);
         else
         {
            CHECK(parsed && m->num_tracks == 1, "edit v%u mutation%u parse", version, mutation);
            CHECK(m->trk[0].pub.media_skip == (valid ? 128u : 0u),
                  "edit v%u mutation%u trim", version, mutation);
            CHECK(m->trk[0].pub.presentation_delay_ns == (mutation == 9 && !version
                     ? (int64_t)4294967295u * 1000000
                     : valid && mutation != 1 ? 1500000000 : 0),
                  "edit v%u mutation%u delay", version, mutation);
            CHECK(m->trk[0].pub.presentation_duration_ns == (!valid ? -1
                     : mutation == 13 ? 0 : mutation == 12 || mutation == 14
                     ? (int64_t)4294967295u * 1000000 : 1000000000),
                  "edit v%u mutation%u play length", version, mutation);
         }
         rmp4_close(m);
      }
   puts("MP4 edit-list v0/v1, bounds, rate, child order and delay overflow cases complete");
}
#endif

int main(void)
{
   test_valid();
   test_text_fragment();
   test_long_fragment();
#ifdef RMP4_TEST_ALLOCATOR
   test_quicktime_fields();
   test_mpeg_entries();
   test_quicktime_animation();
   test_wmv3_strf();
   test_quicktime_aac();
   test_long_track();
   test_track_selection();
   test_text_timing();
   test_edit_lists();
#endif
   test_wrap();
   test_countless();
   test_2vuy();
   test_svq1();
   test_flv();
   test_qdm2();
   test_raw_depth();
   test_asf_sample();
#ifdef HAVE_RMPEG1
   test_mpeg_ps();
#endif
   test_private("avc1", "avcC", RMP4_CODEC_H264);
   test_private("hvc1", "hvcC", RMP4_CODEC_H265);
   test_private("av01", "av1C", RMP4_CODEC_AV1);
   test_private("vp08", "vpcC", RMP4_CODEC_VP8);
   test_private("vp09", "vpcC", RMP4_CODEC_VP9);
   if (failures)
   {
      printf("%d failure(s)\n", failures);
      return 1;
   }
   printf("rmp4_fragment: all passed\n");
   return 0;
}
