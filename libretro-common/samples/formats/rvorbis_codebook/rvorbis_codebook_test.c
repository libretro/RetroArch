/* rvorbis' codebook size bound: libvorbis' limit, so every table
 * sized from an accepted codebook stays under 2^24 entries, and a real
 * stream still decodes in full.  A sparse codebook with no entry in use
 * and a lookup table frees the table's scratch (LeakSanitizer).  A
 * mapping keeps all 16 submaps apart, and a residue's classbook past
 * the codebooks is refused, and so are lookup values that would
 * overflow; a code may take all 32 bits that are held.  The Ogg stream decodes a packet that is
 * whole in its window where it lies and gathers only one that is not,
 * with the same output however the input is cut, and passes over a
 * comment header larger than any packet it would gather.  A packet
 * overlaps the last one's tail where that was decoded, in the other
 * half of the channel's store.  A lookup table of values that count from
 * one another adds them up along each vector, and only there. */

#include <stdio.h>

#include "../../../formats/vorbis/rvorbis.c"
#include "../../audio/audio_mixer_loop/ogg_fixture.h"

static int failures = 0;

#define CHECK(c) do { if (!(c)) { \
   fprintf(stderr, "FAIL %d: %s\n", __LINE__, #c); failures++; } } while (0)

static void test_bounds(void)
{
   int d;
   CHECK( codebook_size_valid(1, 1));
   CHECK(!codebook_size_valid(0, 1));
   CHECK(!codebook_size_valid(1, 0));
   CHECK( codebook_size_valid(1, (1 << 23) - 1));
   CHECK(!codebook_size_valid(1, 1 << 23));
   CHECK( codebook_size_valid(65535, 255));
   CHECK(!codebook_size_valid(65535, 256));
   CHECK(!codebook_size_valid(65535, (1 << 24) - 1));

   /* for every dimension count, the most entries it may have keeps the
    * product under 2^24, and one more is refused */
   for (d = 1; d <= 65535; d++)
   {
      int e = (1 << (24 - ilog(d))) - 1;
      if (e < 1)
      {
         CHECK(!codebook_size_valid(d, 1));
         continue;
      }
      if (!codebook_size_valid(d, e) || codebook_size_valid(d, e + 1)
            || (unsigned long)d * (unsigned long)e >= (1ul << 24))
      {
         fprintf(stderr, "FAIL dimensions %d, entries %d\n", d, e);
         failures++;
         break;
      }
   }
}

static void test_fixture_decodes(void)
{
   int err = 0;
   int frames = 0;
   int got;
   float out[512];
   rvorbis *v = rvorbis_open_memory(ogg_fixture, OGG_FIXTURE_SIZE, &err,
         NULL);
   CHECK(v != NULL);
   if (!v)
      return;
   while ((got = rvorbis_get_samples_float_interleaved(v,
               OGG_FIXTURE_CHANNELS, out, 512)) > 0)
      frames += got;
   CHECK(frames == OGG_FIXTURE_FRAMES);
   rvorbis_close(v);
}

/* What the decoder hands out is its channels' samples frame by frame,
 * however many frames a call takes and whatever is asked for: its own
 * channels, fewer, or more (the rest silent). */
static void test_drain(void)
{
   enum { FRAMES = 61 };
   static float left[FRAMES], right[FRAMES], out[FRAMES * 3 + 8];
   rvorbis *v = (rvorbis *)calloc(1, sizeof(*v));
   int want, step, i, c;
   CHECK(v != NULL);
   if (!v)
      return;
   for (i = 0; i < FRAMES; i++)
   {
      left[i]  = (float)(i + 1);
      right[i] = (float)-(i + 1) * 0.5f;
   }
   v->channels           = 2;
   v->channel_buffers[0] = left;
   v->channel_buffers[1] = right;
   for (want = 1; want <= 3; want++)
      for (step = 1; step <= 9; step++)
      {
         float *at  = out;
         int    got = 0, n;
         v->channel_buffer_start = 0;
         v->channel_buffer_end   = FRAMES;
         for (i = 0; i < FRAMES * 3 + 8; i++)
            out[i] = 99.0f;
         while ((n = rvorbis_drain_float(v, want, &at, step)) > 0)
            got += n;
         CHECK(got == FRAMES && at == out + FRAMES * want);
         for (i = 0; i < FRAMES; i++)
            for (c = 0; c < want; c++)
            {
               float expect = c == 0 ? left[i] : c == 1 ? right[i] : 0.0f;
               if (out[i * want + c] != expect)
               {
                  fprintf(stderr, "FAIL drain: %d channels, %d a call, frame %d\n",
                        want, step, i);
                  failures++;
                  i = FRAMES;
                  break;
               }
            }
         CHECK(out[FRAMES * want] == 99.0f);
      }
   free(v);
}

/* Vorbis packs header fields from the low bit up */
struct bitw { unsigned char *p; int bit; };

static void put_bits(struct bitw *w, uint32_t v, int n)
{
   int i;
   for (i = 0; i < n; i++, w->bit++)
      if ((v >> i) & 1)
         w->p[w->bit >> 3] |= (unsigned char)(1 << (w->bit & 7));
}

static void test_sparse_unused_lookup(void)
{
   static const unsigned char id[30] = {
      1, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0,   /* version 0       */
      1, 0x44, 0xAC, 0, 0,                         /* mono, 44100 Hz  */
      0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
      0xB8, 1                                      /* blocks 256/2048 */
   };
   unsigned char setup[128];
   struct bitw w;
   int i, err = 0;
   rvorbis *v;

   memset(setup, 0, sizeof(setup));
   memcpy(setup, "\005vorbis", 7);
   w.p   = setup;
   w.bit = 7 * 8;
   put_bits(&w, 0, 8);                  /* one codebook             */
   put_bits(&w, 0x564342, 24);          /* its sync pattern         */
   put_bits(&w, 1, 16);                 /* 1 dimension              */
   put_bits(&w, 8, 24);                 /* 8 entries                */
   put_bits(&w, 0, 1);                  /* not ordered              */
   put_bits(&w, 1, 1);                  /* sparse                   */
   for (i = 0; i < 8; i++)
      put_bits(&w, 0, 1);               /* no entry in use          */
   put_bits(&w, 1, 4);                  /* lookup type 1            */
   put_bits(&w, 0, 32);                 /* minimum                  */
   put_bits(&w, 0, 32);                 /* delta                    */
   put_bits(&w, 3, 4);                  /* 4-bit values             */
   put_bits(&w, 0, 1);                  /* no sequence              */
   for (i = 0; i < 8; i++)
      put_bits(&w, (uint32_t)i, 4);     /* the lookup table         */

   /* what follows the codebook is not a valid setup; the codebook is
    * read either way */
   v = rvorbis_open_packets(id, (int)sizeof(id), setup, (int)sizeof(setup),
         &err, NULL);
   if (v)
      rvorbis_close(v);
}

/* A sparse book with one code in use of nine, for the pair 2, 1 counted from
 * one another.  Its table has two values and the lookup three. */
static void test_sequence(void)
{
   const uint32_t one = ((uint32_t)788 << 21) | 1;
   unsigned char  setup[128];
   struct bitw    w;
   int            i;
   rvorbis       *f = (rvorbis*)calloc(1, sizeof(*f));

   if (!f)
   {
      failures++;
      return;
   }
   memset(setup, 0, sizeof(setup));
   memcpy(setup, "\005vorbis", 7);
   w.p   = setup;
   w.bit = 7 * 8;
   put_bits(&w, 0, 8);                  /* one codebook             */
   put_bits(&w, 0x564342, 24);
   put_bits(&w, 2, 16);                 /* 2 dimensions             */
   put_bits(&w, 9, 24);                 /* 9 entries                */
   put_bits(&w, 0, 1);                  /* not ordered              */
   put_bits(&w, 1, 1);                  /* sparse                   */
   for (i = 0; i < 9; i++)
   {
      put_bits(&w, i == 5, 1);          /* the sixth is in use      */
      if (i == 5)
         put_bits(&w, 0, 5);            /* 1 bit long               */
   }
   put_bits(&w, 1, 4);                  /* lookup type 1            */
   put_bits(&w, 0, 32);                 /* minimum 0                */
   put_bits(&w, one, 32);               /* delta 1                  */
   put_bits(&w, 1, 4);                  /* 2-bit values             */
   put_bits(&w, 1, 1);                  /* sequence                 */
   for (i = 0; i < 3; i++)
      put_bits(&w, (uint32_t)i, 2);

   /* what follows the codebook is not a valid setup */
   f->channels    = 1;
   f->packet_mode = 1;
   rvorbis_feed_packet(f, setup, (uint32_t)sizeof(setup));
   CHECK(!start_decoder_setup(f));
   CHECK(f->codebooks && f->codebooks[0].multiplicands
         && f->codebooks[0].sorted_entries == 1);
   if (f->codebooks && f->codebooks[0].multiplicands)
   {
      CHECK(f->codebooks[0].multiplicands[0] == 2.0f);
      CHECK(f->codebooks[0].multiplicands[1] == 3.0f);
      CHECK(f->codebooks[0].multiplicands_q[1] == rvq_coef_q20(3.0f));
   }
   rvorbis_close(f);
}

static const unsigned char mono_id[30] = {
   1, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0,   /* version 0       */
   1, 0x44, 0xAC, 0, 0,                         /* mono, 44100 Hz  */
   0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
   0xB8, 1                                      /* blocks 256/2048 */
};

/* One codebook, two floors, one residue, one mapping with the given
 * submaps (the last one on floor 1, the rest on floor 0, all on
 * residue 0) and one mode. */
static rvorbis *open_setup_lookup(int submaps, int classbook,
      uint32_t minimum, uint32_t delta)
{
   unsigned char setup[256];
   struct bitw w;
   int i, err = 0;

   memset(setup, 0, sizeof(setup));
   memcpy(setup, "\005vorbis", 7);
   w.p   = setup;
   w.bit = 7 * 8;
   put_bits(&w, 0, 8);                  /* one codebook             */
   put_bits(&w, 0x564342, 24);
   put_bits(&w, 1, 16);                 /* 1 dimension              */
   put_bits(&w, 2, 24);                 /* 2 entries                */
   put_bits(&w, 0, 1);                  /* not ordered              */
   put_bits(&w, 0, 1);                  /* not sparse               */
   put_bits(&w, 0, 5);                  /* both 1 bit long          */
   put_bits(&w, 0, 5);
   if (minimum || delta)
   {
      put_bits(&w, 1, 4);               /* lookup type 1            */
      put_bits(&w, minimum, 32);
      put_bits(&w, delta, 32);
      put_bits(&w, 0, 4);               /* 1-bit values             */
      put_bits(&w, 0, 1);               /* no sequence              */
      put_bits(&w, 2, 2);               /* 0 and 1                  */
   }
   else
      put_bits(&w, 0, 4);               /* no lookup                */
   put_bits(&w, 0, 6);                  /* one time domain entry    */
   put_bits(&w, 0, 16);
   put_bits(&w, 1, 6);                  /* two floors               */
   for (i = 0; i < 2; i++)
   {
      put_bits(&w, 1, 16);              /* floor 1                  */
      put_bits(&w, 0, 5);               /* no partitions            */
      put_bits(&w, 0, 2);               /* multiplier 1             */
      put_bits(&w, 4, 4);               /* range bits               */
   }
   put_bits(&w, 0, 6);                  /* one residue              */
   put_bits(&w, 0, 16);                 /* type 0                   */
   put_bits(&w, 0, 24);                 /* begin                    */
   put_bits(&w, 0, 24);                 /* end                      */
   put_bits(&w, 0, 24);                 /* partition size 1         */
   put_bits(&w, 0, 6);                  /* one classification       */
   put_bits(&w, (uint32_t)classbook, 8);
   put_bits(&w, 0, 3);                  /* no cascade               */
   put_bits(&w, 0, 1);
   put_bits(&w, 0, 6);                  /* one mapping              */
   put_bits(&w, 0, 16);
   put_bits(&w, 1, 1);                  /* submaps follow           */
   put_bits(&w, (uint32_t)(submaps - 1), 4);
   put_bits(&w, 0, 1);                  /* no coupling              */
   put_bits(&w, 0, 2);                  /* reserved                 */
   if (submaps > 1)
      put_bits(&w, 0, 4);               /* the channel's submap     */
   for (i = 0; i < submaps; i++)
   {
      put_bits(&w, 0, 8);               /* unused                   */
      put_bits(&w, i == submaps - 1 ? 1 : 0, 8);
      put_bits(&w, 0, 8);               /* residue 0                */
   }
   put_bits(&w, 0, 6);                  /* one mode                 */
   put_bits(&w, 0, 1);
   put_bits(&w, 0, 16);
   put_bits(&w, 0, 16);
   put_bits(&w, 0, 8);                  /* mapping 0                */
   put_bits(&w, 1, 1);                  /* framing                  */

   return rvorbis_open_packets(mono_id, (int)sizeof(mono_id), setup,
         (w.bit + 7) >> 3, &err, NULL);
}

static rvorbis *open_setup(int submaps, int classbook)
{
   return open_setup_lookup(submaps, classbook, 0, 0);
}

/* Values that no encoder writes, and that overflow into infinities and
 * NaNs on their way out, are refused; ordinary ones are read. */
static void test_lookup_range(void)
{
   /* mantissa 1, exponent biased by 788 */
   const uint32_t one  = (788u << 21) | 1;
   const uint32_t huge = ((788u + 120) << 21) | 1;
   const uint32_t inf  = (1023u << 21) | 0x1fffff;
   rvorbis *v = open_setup_lookup(1, 0, one | 0x80000000u, one);
   CHECK(v != NULL);
   if (v)
   {
      CHECK(v->codebooks[0].multiplicands[0] == -1.0f);
      CHECK(v->codebooks[0].multiplicands[1] ==  0.0f);
      rvorbis_close(v);
   }
   CHECK(open_setup_lookup(1, 0, huge, one) == NULL);
   CHECK(open_setup_lookup(1, 0, one, huge) == NULL);
   CHECK(open_setup_lookup(1, 0, inf, one) == NULL);
   CHECK(open_setup_lookup(1, 0, one, inf | 0x80000000u) == NULL);
}

/* A code can be as long as the bits that are held: 32. */
static void test_longest_code(void)
{
   static uint8_t  lengths[2]   = { 1, 32 };
   static uint32_t codewords[2] = { 0, 0xFFFFFFFFu };
   static vorb     f;
   Codebook        c;
   memset(&c, 0, sizeof(c));
   c.entries          = 2;
   c.dimensions       = 1;
   c.codeword_lengths = lengths;
   c.codewords        = codewords;
   f.acc              = 0xFFFFFFFFu;
   f.valid_bits       = 32;
   CHECK(codebook_decode_scalar_raw(&f, &c) == 1);
   CHECK(f.acc == 0 && f.valid_bits == 0);
   f.acc              = 0xFFFFFFFEu;
   f.valid_bits       = 32;
   CHECK(codebook_decode_scalar_raw(&f, &c) == 0);
   CHECK(f.acc == 0x7FFFFFFFu && f.valid_bits == 31);
}

static void test_sixteen_submaps(void)
{
   int i;
   rvorbis *v = open_setup(16, 0);
   CHECK(v != NULL);
   if (!v)
      return;
   CHECK(v->mapping[0].submaps == 16);
   for (i = 0; i < 16; i++)
   {
      CHECK(v->mapping[0].submap_floor[i]   == (i == 15 ? 1 : 0));
      CHECK(v->mapping[0].submap_residue[i] == 0);
   }
   rvorbis_close(v);
}

static void test_classbook_bound(void)
{
   rvorbis *v = open_setup(1, 0);
   CHECK(v != NULL);
   if (v)
      rvorbis_close(v);
   v = open_setup(1, 1);
   CHECK(v == NULL);
   if (v)
      rvorbis_close(v);
}

/* The fixture's pages: the id header alone, then comment and setup,
 * then the audio. */
static size_t fixture_page(size_t off)
{
   size_t n = 27 + ogg_fixture[off + 26];
   int    k;
   for (k = 0; k < ogg_fixture[off + 26]; k++)
      n += ogg_fixture[off + 27 + k];
   return n;
}

struct oggw { unsigned char *p; size_t len; };

static void ogg_put_page(struct oggw *o, const unsigned char *lace,
      int nsegs, const unsigned char *body, size_t body_len, int flags)
{
   unsigned char *h = o->p + o->len;
   memset(h, 0, 27);
   memcpy(h, "OggS", 4);
   memcpy(h + 14, ogg_fixture + 14, 4);   /* the fixture's serial   */
   h[5]  = (unsigned char)flags;
   h[26] = (unsigned char)nsegs;
   memcpy(h + 27, lace, (size_t)nsegs);
   memcpy(h + 27 + nsegs, body, body_len);
   o->len += 27 + (size_t)nsegs + body_len;
}

/* Header packets laced across as many pages as they take, granule 0 */
static void ogg_put_packets(struct oggw *o, const unsigned char **pkt,
      const size_t *len, int count)
{
   static unsigned char body[255 * 255];
   unsigned char lace[255];
   int    nsegs = 0, cont = 0, i;
   size_t bl    = 0;
   for (i = 0; i < count; i++)
   {
      size_t pos = 0;
      size_t seg;
      do
      {
         seg = len[i] - pos < 255 ? len[i] - pos : 255;
         lace[nsegs++] = (unsigned char)seg;
         memcpy(body + bl, pkt[i] + pos, seg);
         bl  += seg;
         pos += seg;
         if (nsegs == 255)
         {
            ogg_put_page(o, lace, nsegs, body, bl, cont);
            cont  = (seg == 255);
            nsegs = 0;
            bl    = 0;
         }
      } while (seg == 255);
   }
   if (nsegs)
      ogg_put_page(o, lace, nsegs, body, bl, cont);
}

/* Decodes @len bytes presented @window at a time.  Returns the frames,
 * or -1 on an error. */
static int stream_decode(rvorbis_stream_t *s, const unsigned char *buf,
      size_t len, size_t window, int16_t *out, size_t cap)
{
   size_t off = 0, frames = 0;
   for (;;)
   {
      size_t rd = 0, wr = 0;
      size_t n  = len - off < window ? len - off : window;
      int    r;
      rvorbis_stream_set_out_s16(s, out + frames, cap - frames);
      rvorbis_stream_set_in(s, buf + off, n);
      r       = rvorbis_stream_process(s, &rd, &wr);
      off    += rd;
      frames += wr;
      if (r == RVORBIS_STREAM_ERROR)
         return -1;
      if (r == RVORBIS_STREAM_EOS || frames >= cap)
         break;
      if (r == RVORBIS_STREAM_NEED_IN && off >= len)
         break;
   }
   return (int)frames;
}

static void test_stream_windows(const unsigned char *buf, size_t len,
      int in_place)
{
   static const size_t windows[] = { 1, 7, 300, 4096 };
   int16_t ref[OGG_FIXTURE_FRAMES + 64];
   int16_t out[OGG_FIXTURE_FRAMES + 64];
   rvorbis_stream_t *s = rvorbis_stream_new();
   int    n;
   size_t w;
   CHECK(s != NULL);
   if (!s)
      return;
   n = stream_decode(s, buf, len, len, ref, OGG_FIXTURE_FRAMES + 64);
   CHECK(n == OGG_FIXTURE_FRAMES);
   /* every packet was whole in the one window: none was gathered */
   if (in_place)
      CHECK(s->pkt_cap == 0);
   rvorbis_stream_free(s);
   for (w = 0; w < sizeof(windows) / sizeof(windows[0]); w++)
   {
      if (!(s = rvorbis_stream_new()))
         continue;
      memset(out, 0, sizeof(out));
      n = stream_decode(s, buf, len, windows[w], out,
            OGG_FIXTURE_FRAMES + 64);
      if (n != OGG_FIXTURE_FRAMES
            || memcmp(out, ref, OGG_FIXTURE_FRAMES * sizeof(int16_t)))
      {
         fprintf(stderr, "FAIL window %u: %d frames\n",
               (unsigned)windows[w], n);
         failures++;
      }
      rvorbis_stream_free(s);
   }
}

static void test_stream(void)
{
   size_t p0 = fixture_page(0);
   size_t p1 = fixture_page(p0);
   const unsigned char *body;
   const unsigned char *pkt[2];
   size_t len[2];
   size_t big = 2u << 20;   /* past the largest packet ever gathered */
   unsigned char *comment, *buf;
   struct oggw o;
   int k, nsegs;

   test_stream_windows(ogg_fixture, OGG_FIXTURE_SIZE, 1);

   /* the second page holds the comment, then the setup */
   nsegs  = ogg_fixture[p0 + 26];
   body   = ogg_fixture + p0 + 27 + nsegs;
   len[0] = 0;
   for (k = 0; ogg_fixture[p0 + 27 + k] == 255; k++)
      len[0] += 255;
   len[0] += ogg_fixture[p0 + 27 + k];
   len[1]  = p1 - 27 - (size_t)nsegs - len[0];

   comment = (unsigned char *)malloc(big);
   buf     = (unsigned char *)malloc(big + big / 255 + 65536);
   CHECK(comment && buf);
   if (comment && buf)
   {
      memcpy(comment, body, len[0]);
      memset(comment + len[0], 'A', big - len[0]);
      pkt[0] = comment;
      pkt[1] = body + len[0];
      len[0] = big;
      o.p    = buf;
      memcpy(buf, ogg_fixture, p0);
      o.len  = p0;
      ogg_put_packets(&o, pkt, len, 2);
      memcpy(buf + o.len, ogg_fixture + p0 + p1,
            OGG_FIXTURE_SIZE - p0 - p1);
      o.len += OGG_FIXTURE_SIZE - p0 - p1;
      test_stream_windows(buf, o.len, 0);
   }
   free(comment);
   free(buf);
}

static void test_overlap_in_place(void)
{
   int     err = 0, frames = 0, k;
   float **out;
   float  *last = NULL;
   rvorbis *v = rvorbis_open_memory(ogg_fixture, OGG_FIXTURE_SIZE, &err,
         NULL);
   CHECK(v != NULL);
   if (!v)
      return;
   /* the first packet only primes the overlap */
   for (k = 0; k < 64 && frames < OGG_FIXTURE_FRAMES; k++)
   {
      float *store = v->channel_store[0];
      frames += rvorbis_get_frame_float(v, NULL, &out);
      /* the tail is a view of this packet's half, not a copy */
      CHECK(v->previous_window[0] >= v->channel_buffers[0]);
      CHECK(v->previous_window[0] <= v->channel_buffers[0] + v->blocksize_1);
      CHECK(v->channel_buffers[0] == store
            || v->channel_buffers[0] == store + v->blocksize_1);
      CHECK(v->channel_buffers[0] != last);
      last = v->channel_buffers[0];
   }
   CHECK(frames >= OGG_FIXTURE_FRAMES);
   rvorbis_close(v);
}

int main(void)
{
   test_bounds();
   test_fixture_decodes();
   test_drain();
   test_sparse_unused_lookup();
   test_sequence();
   test_lookup_range();
   test_longest_code();
   test_sixteen_submaps();
   test_classbook_bound();
   test_stream();
   test_overlap_in_place();
   printf("rvorbis_codebook: %s (%d failures)\n",
         failures ? "FAIL" : "PASS", failures);
   return failures ? 1 : 0;
}
