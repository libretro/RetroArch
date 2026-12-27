/* rh264 against ffmpeg as the oracle, byte-exact: High 4:4:4
 * Predictive (the transform bypass, 4:4:4 chroma, 10-bit samples),
 * CABAC I_PCM, constrained_intra_pred.
 *
 * x264's lossless mode (-qp 0) sets qpprime_y_zero_transform_bypass_flag
 * and codes every macroblock at QP'Y 0: the residual is the sample
 * difference itself, no transform, no scaling, no DC Hadamard, plus the
 * DPCM accumulation for straight-down / straight-across intra
 * prediction (8.5.15).  rh264 used to refuse the SPS.  The corpus below
 * is built here with ffmpeg and covers CAVLC and CABAC, the 4x4 and
 * 8x8 transforms, I/P/B pictures and all-intra:
 *
 *   L1..L6  six lossless encodes decode byte-exact against ffmpeg.
 *
 * The deblocking rule (8.7.2.1): the samples of a macroblock in
 * transform-bypass mode are never modified by the filter, while the
 * other side of a shared edge still is.  No encoder mixes lossless and
 * lossy macroblocks, so the stream is made here: two slices per
 * picture, the first taken from a lossless encode, the second from a
 * lossy one of the same frames, with the second slice's header patched
 * to its real QP and the filter enabled across the boundary.  ffmpeg
 * filters the bypass side too (it is not conformant here), so on that
 * stream the oracle is split:
 *
 *   M1  the bypass slice's samples are the untouched source (the
 *       lossless decode with the filter off);
 *   M2  the lossy slice matches ffmpeg (the q side reads the unfiltered
 *       p samples, so whether p is written back does not reach it).
 *
 * Needs ffmpeg with libx264 in PATH; that is a hard requirement, a
 * missing tool is a failure, not a skip.  Fixtures are built in a
 * temporary directory and removed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <stdarg.h>

#include <formats/rmp4.h>
#include <formats/rh264.h>
#include "../../le_reference.h"
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <rthreads/tpool.h>
#endif

static int fails;
static char dir[256];

static void check(const char *what, int ok)
{
   printf("  %-64s %s\n", what, ok ? "ok" : "FAIL");
   if (!ok)
      fails++;
}

static uint8_t *slurp(const char *path, size_t *len)
{
   FILE *f = fopen(path, "rb");
   uint8_t *b;
   long n;
   if (!f)
      return NULL;
   fseek(f, 0, SEEK_END);
   n = ftell(f);
   fseek(f, 0, SEEK_SET);
   if (n <= 0 || !(b = (uint8_t*)malloc((size_t)n)))
   {
      fclose(f);
      return NULL;
   }
   if (fread(b, 1, (size_t)n, f) != (size_t)n)
   {
      fclose(f);
      free(b);
      return NULL;
   }
   fclose(f);
   *len = (size_t)n;
   return b;
}

static int run(const char *fmt, ...)
{
   char cmd[2048];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(cmd, sizeof(cmd), fmt, ap);
   va_end(ap);
   return system(cmd);
}

/* Decode an MP4 through rmp4 + rh264 and compare every output sample
 * with the reference planes: for luma row y (chroma row y/2) below
 * 'split' against ref_a, from it on against ref_b (ref_b == ref_a and
 * split == 0 for a single reference).  Returns the number of differing
 * samples, -1 on decode failure, and writes the frame count. */
/* Picture contexts in rotation for the decode under test. The
 * pictures still decode one after the other, so the output at four
 * must be the output at one to the byte: a difference means some piece
 * of picture state was left in the decoder rather than the context,
 * and would be shared between pictures decoding concurrently. Every
 * case is decoded at both. */
static int g_contexts = 1;
/* Pool threads for the decode under test; 0 is the calling thread. With
 * a pool the pictures decode concurrently, a picture reading from one
 * still decoding waits for the rows it needs, and the output must be
 * the single-thread output to the byte - a difference is a row read
 * before it was final, or published before it was. */
static int g_threads = 0;
static void *g_pool = NULL;

/* Pictures posted to a pool over the run */
static long g_posted;

static long compare(const char *mp4, const uint8_t *ref_a, size_t alen,
      const uint8_t *ref_b, int split, int *frames_out)
{
   size_t n;
   uint8_t *b = slurp(mp4, &n);
   rmp4_t *m;
   rh264_video *h;
   rmp4_packet pkt;
   int trk = -1, i, frames = 0;
   long bad = 0;
   size_t off = 0;
   if (!b)
      return -1;
   if (!(m = rmp4_open_memory(b, n)))
   {
      free(b);
      return -1;
   }
   for (i = 0; i < rmp4_num_tracks(m); i++)
      if (rmp4_get_track(m, i)->type == RMP4_TRACK_VIDEO)
      {
         trk = i;
         break;
      }
   h = rh264_video_open();
   if (h && g_contexts > 1)
      rh264_video_set_contexts(h, g_contexts);
   if (h && g_threads > 1 && g_pool)
      rh264_video_set_thread_pool(h, g_pool, g_threads);
   if (trk < 0 || !h || rh264_video_set_extradata(h,
            rmp4_get_track(m, trk)->codec_private,
            rmp4_get_track(m, trk)->codec_private_size))
   {
      if (h) rh264_video_close(h);
      rmp4_close(m);
      free(b);
      return -1;
   }
   for (;;)
   {
      int r = rmp4_read_packet(m, &pkt), got;
      if (r != 1)
         break;
      if (pkt.track != trk)
         continue;
      got = rh264_video_decode(h, pkt.data, pkt.size);
      if (getenv("RH264_TRACE"))
         fprintf(stderr, "TRACE threads=%d sample=%zu got=%d\n", g_threads, pkt.size, got);
      if (got < 0)
      {
         bad = -1;
         goto done;
      }
      if (got == 1)
      {
         const uint8_t *p[3];
         int st[3], w[3], hh[3], k;
         for (k = 0; k < 3; k++)
            p[k] = rh264_video_plane(h, k, &st[k], &w[k], &hh[k]);
         /* above 8 bits the planes and the reference hold uint16_t
          * samples: compare bytes */
         int bps = (rh264_video_bit_depth(h) > 8) ? 2 : 1;
         for (k = 0; k < 3; k++)
         {
            int y, x, sp = k ? split / 2 : split;
            for (y = 0; y < hh[k]; y++)
            {
               const uint8_t *ref = (y < sp) ? ref_a : ref_b;
               if (off + (size_t)w[k]*bps > alen)
               {
                  bad = -1;
                  goto done;
               }
               for (x = 0; x < w[k]*bps; x++)
                  if (p[k][(size_t)y*st[k]*bps + x] != ref[off + x])
                     bad++;
               off += (size_t)w[k]*bps;
            }
         }
         if (getenv("RH264_FRAMEDIFF"))
            fprintf(stderr, "FRAME %d diff so far %ld\n", frames, bad);
         if (getenv("RH264_DUMP") && frames == atoi(getenv("RH264_DUMP")))
         {
            /* luma of this frame, one line per macroblock row: the
             * count of samples differing from the reference */
            size_t o = 0; int fy; int y, x;
            for (fy = 0; fy < frames; fy++)
               for (k = 0; k < 3; k++) o += (size_t)w[k] * hh[k] * bps;
            for (y = 0; y < hh[0]; y += 16)
            {
               long d = 0; int yy;
               for (yy = y; yy < y + 16 && yy < hh[0]; yy++)
                  for (x = 0; x < w[0]*bps; x++)
                     if (p[0][(size_t)yy*st[0]*bps + x] != ref_a[o + (size_t)yy*w[0]*bps + x]) d++;
               fprintf(stderr, "ROW %2d diff %ld\n", y / 16, d);
            }
         }
         frames++;
      }
   }
   while (rh264_video_drain(h) == 0)
   {
      const uint8_t *p[3];
      int st[3], w[3], hh[3], k;
      for (k = 0; k < 3; k++)
         p[k] = rh264_video_plane(h, k, &st[k], &w[k], &hh[k]);
      int bps = (rh264_video_bit_depth(h) > 8) ? 2 : 1;
      for (k = 0; k < 3; k++)
      {
         int y, x, sp = k ? split / 2 : split;
         for (y = 0; y < hh[k]; y++)
         {
            const uint8_t *ref = (y < sp) ? ref_a : ref_b;
            if (off + (size_t)w[k]*bps > alen)
            {
               bad = -1;
               goto done;
            }
            for (x = 0; x < w[k]*bps; x++)
               if (p[k][(size_t)y*st[k]*bps + x] != ref[off + x])
                  bad++;
            off += (size_t)w[k]*bps;
         }
      }
      if (getenv("RH264_FRAMEDIFF"))
         fprintf(stderr, "FRAME %d (drained) diff so far %ld\n", frames, bad);
      if (getenv("RH264_DUMP") && frames == atoi(getenv("RH264_DUMP")))
      {
         /* luma of this frame against reference frames f-1, f and f+1,
          * whole-frame counts: an order slip shows as a match elsewhere */
         int cand, y, x;
         for (cand = frames - 1; cand <= frames + 1; cand++)
         {
            size_t o = 0; long dd = 0; int fy;
            for (fy = 0; fy < cand; fy++)
               for (k = 0; k < 3; k++) o += (size_t)w[k] * hh[k] * bps;
            if (o + (size_t)w[0]*hh[0]*bps > alen) { fprintf(stderr, "ref %d: past end\n", cand); continue; }
            for (y = 0; y < hh[0]; y++)
               for (x = 0; x < w[0]*bps; x++)
                  if (p[0][(size_t)y*st[0]*bps + x] != ref_a[o + (size_t)y*w[0]*bps + x]) dd++;
            fprintf(stderr, "frame %d vs ref %d: %ld luma differ\n", frames, cand, dd);
         }
      }
      frames++;
   }
   if (off != alen)
      bad = bad < 0 ? bad : bad + 1;   /* short: not every reference frame came out */
done:
   *frames_out = frames;
   {
      int posted = 0;
      rh264_video_stats(h, &posted, NULL, NULL, NULL, NULL, NULL);
      g_posted += posted;
   }
   rh264_video_close(h);
   rmp4_close(m);
   free(b);
   return bad;
}

/* Encode 'src' with x264 ('rate' is -qp 0 / -crf N, 'pix' the chroma
 * format), decode it through rmp4 + rh264 and compare every sample
 * with ffmpeg's decode. */
static void oracle_case(const char *name, const char *src, int frames,
      const char *pix, const char *rate, const char *x264)
{
   char mp4[512], yuv[512], label[160];
   uint8_t *ref;
   size_t rlen;
   int nf = 0;
   long bad;
   int mono = !strncmp(pix, "gray", 4);
   const char *ref_pix = mono ? (!strcmp(pix, "gray") ? "yuv420p" : "yuv420p10le") : pix;
   const char *range = mono ? "-vf scale=in_range=full:out_range=full" : "";
   snprintf(mp4, sizeof(mp4), "%s/%s.mp4", dir, name);
   snprintf(yuv, sizeof(yuv), "%s/%s.yuv", dir, name);
   snprintf(label, sizeof(label), "%s (%s %s) byte-exact vs ffmpeg",
         name, pix, x264);
   if (run("ffmpeg -v error -y -f lavfi -i \"%s\" -frames:v %d -c:v libx264 "
           "%s -pix_fmt %s %s '%s' && "
           "ffmpeg -v error -y -i '%s' -fps_mode passthrough %s -f rawvideo -pix_fmt %s '%s'",
           src, frames, rate, pix, x264, mp4, mp4, range, ref_pix, yuv) != 0
       || !(ref = slurp(yuv, &rlen)))
   {
      check(label, 0);
      return;
   }
   /* above 8 bits, 16-bit samples in ffmpeg's order */
   if (strstr(ref_pix, "le"))
      le16_reference(ref, rlen);
   bad = compare(mp4, ref, rlen, ref, 0, &nf);
   printf("      %d frames, %ld differing samples%s\n", nf, bad < 0 ? 0 : bad,
         bad < 0 ? " (decode refused or failed)" : "");
   check(label, bad == 0 && nf == frames);
   g_contexts = 4;
   bad = compare(mp4, ref, rlen, ref, 0, &nf);
   g_contexts = 1;
   printf("      %d frames, %ld differing samples with 4 contexts in rotation\n",
         nf, bad < 0 ? 0 : bad);
   check("  same with 4 picture contexts in rotation", bad == 0 && nf == frames);
   if (g_pool)
   {
      g_threads = 4;
      bad = compare(mp4, ref, rlen, ref, 0, &nf);
      printf("      %d frames, %ld differing samples with 4 pictures decoding concurrently\n",
            nf, bad < 0 ? 0 : bad);
      check("  same with 4 pictures decoding concurrently", bad == 0 && nf == frames);
      /* and with every row's publication held back at random, so the
       * readers wait for their rows instead of finding them */
      rh264_video_set_publish_delay(200);
      bad = compare(mp4, ref, rlen, ref, 0, &nf);
      rh264_video_set_publish_delay(0);
      g_threads = 0;
      printf("      %d frames, %ld differing samples concurrently with rows held back\n",
            nf, bad < 0 ? 0 : bad);
      check("  same concurrently with every row's publication delayed", bad == 0 && nf == frames);
   }
   free(ref);
}

static void lossless_case(const char *name, const char *src,
      int frames, const char *x264)
{
   oracle_case(name, src, frames, "yuv420p", "-qp 0", x264);
}

/* ---- the mixed stream: Annex-B surgery ---------------------------- */

typedef struct { const uint8_t *b; size_t n; size_t pos; } br_t;
static unsigned br_u(br_t *r, int n)
{
   unsigned v = 0;
   while (n-- > 0)
   {
      v = (v << 1) | ((r->b[r->pos >> 3] >> (7 - (r->pos & 7))) & 1);
      r->pos++;
   }
   return v;
}
static unsigned br_ue(br_t *r)
{
   int z = 0;
   while (br_u(r, 1) == 0 && z < 32) z++;
   return z ? ((1u << z) - 1 + br_u(r, z)) : 0;
}
static int br_se(br_t *r)
{
   unsigned k = br_ue(r);
   return (k & 1) ? (int)((k + 1) / 2) : -(int)(k / 2);
}

typedef struct { uint8_t *b; size_t cap; size_t pos; } bw_t;
static void bw_bit(bw_t *w, int bit)
{
   if ((w->pos >> 3) >= w->cap)
      return;
   if (bit) w->b[w->pos >> 3] |= (uint8_t)(0x80 >> (w->pos & 7));
   w->pos++;
}
static void bw_ue(bw_t *w, unsigned v)
{
   unsigned x = v + 1;
   int n = 0, i;
   while ((x >> n) > 1) n++;
   for (i = 0; i < n; i++) bw_bit(w, 0);
   for (i = n; i >= 0; i--) bw_bit(w, (x >> i) & 1);
}
static void bw_se(bw_t *w, int v)
{
   bw_ue(w, v > 0 ? (unsigned)(2*v - 1) : (unsigned)(-2*v));
}

static size_t unescape(const uint8_t *s, size_t n, uint8_t *d)
{
   size_t i, o = 0; int z = 0;
   for (i = 0; i < n; i++)
   {
      if (z >= 2 && s[i] == 3) { z = 0; continue; }
      d[o++] = s[i];
      z = s[i] ? 0 : z + 1;
   }
   return o;
}
static size_t escape(const uint8_t *s, size_t n, uint8_t *d)
{
   size_t i, o = 0; int z = 0;
   for (i = 0; i < n; i++)
   {
      if (z >= 2 && s[i] <= 3) { d[o++] = 3; z = 0; }
      d[o++] = s[i];
      z = s[i] ? 0 : z + 1;
   }
   return o;
}

static void bw_fixed(bw_t *w, unsigned value, int bits)
{
   while (bits--)
      bw_bit(w, (value >> bits) & 1);
}

static size_t finish_pcm_nal(bw_t *w, uint8_t *nal, uint8_t header)
{
   size_t n;
   bw_bit(w, 1);
   nal[0] = 0; nal[1] = 0; nal[2] = 1; nal[3] = header;
   n = escape(w->b, (w->pos + 7) / 8, nal + 4);
   memset(w->b, 0, w->cap);
   w->pos = 0;
   return 4 + n;
}

/* Each pair starts with one PCM macroblock. The other field uses P-skip
 * to predict every sample from that first field's reference slot. */
static void field_reference_loan_case(int bottom_first)
{
   static const uint8_t params[] = {
      0, 0, 1, 0x67, 0xf4, 0, 0x14, 0xf2, 0xd3, 0x24, /* 16x32 monochrome */
      0, 0, 1, 0x68, 0xce, 0x38, 0x80
   };
   uint8_t rbsp[512] = {0}, packet[1024];
   bw_t w = {rbsp, sizeof(rbsp), 0};
   rh264_video *v = rh264_video_open();
   void *owner = NULL;
   const uint8_t *held = NULL;
   int held_stride = 0, pair, ok = v != NULL;
   for (pair = 0; ok && pair < 2; pair++)
   {
      int field, x, y, rc = 0, stride, width, height;
      const uint8_t *plane;
      for (field = 0; field < 2; field++)
      {
         size_t n = 0;
         if (!pair && !field)
         {
            memcpy(packet, params, sizeof(params));
            n = sizeof(params);
         }
         bw_ue(&w, 0); bw_ue(&w, field ? 0 : 2); bw_ue(&w, 0);
         bw_fixed(&w, 0, 4); bw_bit(&w, 1); bw_bit(&w, bottom_first ^ field);
         if (!field)
         {
            bw_ue(&w, pair); bw_fixed(&w, 0, 2); /* IDR marking */
            bw_se(&w, 0); bw_ue(&w, 25);
            while (w.pos & 7) bw_bit(&w, 0);
            for (y = 0; y < 16; y++)
               for (x = 0; x < 16; x++)
                  bw_fixed(&w, 1 + x + 3*y + 64*pair, 8);
         }
         else
         {
            bw_fixed(&w, 0, 2); /* default reference count and list */
            bw_se(&w, 0); bw_ue(&w, 1); /* skip one macroblock */
         }
         n += finish_pcm_nal(&w, packet + n, field ? 0x01 : 0x65);
         rc = rh264_video_decode(v, packet, n);
         if (rc < 0) break;
      }
      if (!rc) rc = rh264_video_drain(v) == 0;
      plane = rh264_video_plane(v, 0, &stride, &width, &height);
      ok = rc == 1 && plane && width == 16 && height == 32;
      for (y = 0; ok && y < height; y++)
         for (x = 0; x < width; x++)
            if (plane[y*stride+x] != 1 + x + 3*(y/2) + 64*pair) ok = 0;
      if (ok && !pair)
      {
         owner = rh264_video_retain_planes(v);
         held = plane;
         held_stride = stride;
         ok = owner != NULL;
      }
   }
   rh264_video_close(v);
   if (ok)
   {
      int x, y;
      for (y = 0; y < 32; y++)
         for (x = 0; x < 16; x++)
            if (held[y*held_stride+x] != 1 + x + 3*(y/2)) ok = 0;
   }
   rh264_video_release_planes(owner);
   check(bottom_first ? "bottom field predicts top; retained pair survives close"
                      : "top field predicts bottom; retained pair survives close", ok);
}

/* A single PCM macroblock. Its ramp patterns expose swapped component
 * depths, bit packing and precision loss in the borrowed output. */
/* Two trailing ones in each AC block. At the top-left of each plane
 * the first field MB has no neighbour; all subsequent neighbours have
 * TotalCoeff=2, including the top MB of a frame-coded pair. */
static void two_ac_blocks(bw_t *w, int blocks, int has_top, int signs, int uneven_first)
{
   int i;
   for (i = 0; i < blocks; i++)
   {
      if (!i && uneven_first)
      {
         bw_fixed(w, 3, 5); /* three trailing ones, nC=0 */
         bw_fixed(w, 2, 3);
         bw_fixed(w, 5, 4); /* total_zeros = 0 */
         continue;
      }
      bw_fixed(w, i || has_top ? 3 : 1, 3);
      bw_fixed(w, signs, 2);
      bw_fixed(w, 7, 3); /* total_zeros = 0 */
   }
}

static void mixed_depth_case(int ybits, int cbits, int format, int mb_type, int mbaff_mode)
{
   uint8_t rbsp[4096] = {0}, au[8192];
   bw_t w = {rbsp, sizeof(rbsp), 0};
   rh264_video *v = rh264_video_open();
   size_t n;
   int c, i, mb, rc, depth = ybits > cbits ? ybits : cbits;
   int cw = format == 3 ? 16 : 8, ch = format == 1 ? 8 : 16;
   int pcm_tail = mbaff_mode == 9 || mbaff_mode == 10;
   int pcm_prefix = mbaff_mode == 11 || mbaff_mode == 12;
   int dc_prefix = mbaff_mode == 13 || mbaff_mode == 14;
   int chroma_dc = mb_type == 7 || mb_type == 23;
   int empty_ac = mb_type == 15 || mb_type == 23;
   int plane_counts = mbaff_mode == 17 || mbaff_mode == 18;
   int distant_pair = mbaff_mode == 19 || mbaff_mode == 20;
   int two_ac = mbaff_mode == 15 || mbaff_mode == 16 || plane_counts || distant_pair;
   int varying_pairs = two_ac && !plane_counts;
   int mbaff = mbaff_mode != 0;
   int field_pair = mbaff_mode >= 2 && mbaff_mode != 8 && mbaff_mode != 10 && mbaff_mode != 12 && mbaff_mode != 14 && mbaff_mode != 16 && mbaff_mode != 18 && mbaff_mode != 20;
   int predict_pair = mbaff_mode >= 3, filter_pair = mbaff_mode >= 4 && mbaff_mode <= 6;
   int two_slices = mbaff_mode >= 5 && !pcm_tail && !pcm_prefix && !dc_prefix && !two_ac, mixed_pairs = mbaff_mode >= 7;
   int first_idc = mbaff_mode == 7 ? 2 : !filter_pair;
   int second_idc = mbaff_mode == 7 ? 1 : (mbaff_mode == 5 ? 0 : 2);
   int ok = 1;

   bw_fixed(&w, 244, 8); bw_fixed(&w, 0, 8); bw_fixed(&w, 10, 8);
   bw_ue(&w, 0); bw_ue(&w, format); /* SPS 0 */
   if (format == 3) bw_bit(&w, 0); /* jointly coded */
   bw_ue(&w, ybits - 8); bw_ue(&w, cbits - 8); bw_fixed(&w, 0, 2);
   bw_ue(&w, 0); bw_ue(&w, 2); bw_ue(&w, 1); bw_bit(&w, 0);
   bw_ue(&w, dc_prefix || varying_pairs ? 2 : predict_pair); bw_ue(&w, 0); bw_bit(&w, !mbaff);
   if (mbaff) bw_bit(&w, 1); /* mb_adaptive_frame_field_flag */
   bw_fixed(&w, 4, 3); /* direct inference, no crop or VUI */
   n = finish_pcm_nal(&w, au, 0x67);

   bw_ue(&w, 0); bw_ue(&w, 0); bw_fixed(&w, 0, 2); /* PPS 0, CAVLC */
   bw_ue(&w, 0); bw_ue(&w, 0); bw_ue(&w, 0); bw_fixed(&w, 0, 3);
   bw_se(&w, 0); bw_se(&w, 0); bw_se(&w, 0); bw_fixed(&w, 4, 3);
   n += finish_pcm_nal(&w, au + n, 0x68);

   bw_ue(&w, 0); bw_ue(&w, 2); bw_ue(&w, 0); /* first MB, I, PPS 0 */
   bw_fixed(&w, 0, 4); /* frame_num */
   if (mbaff) bw_bit(&w, 0); /* frame picture */
   bw_ue(&w, 0); bw_fixed(&w, 0, 2);
   bw_se(&w, dc_prefix ? 18 : 0); bw_ue(&w, first_idc);
   if (first_idc != 1) { bw_se(&w, 2); bw_se(&w, 2); }
   if (mbaff) bw_bit(&w, field_pair); /* mb_field_decoding_flag */
   for (mb = 0; mb <= mbaff; mb++)
   {
      int has_top = !field_pair && mb;
      bw_ue(&w, mb_type);
      if (mb_type != 25)
      {
         if (format != 3) bw_ue(&w, 0); /* DC chroma prediction */
         bw_se(&w, 0); /* mb_qp_delta */
         if (dc_prefix)
         {
            bw_fixed(&w, 1, 2); /* one trailing one in the DC block */
            bw_bit(&w, mb);     /* opposite signs in the two macroblocks */
            bw_bit(&w, 1);      /* total_zeros = 0 */
         }
         else if (two_ac && has_top) bw_fixed(&w, 3, 2); /* zero DC, nC=2 */
         else bw_bit(&w, 1); /* zero luma DC coefficients */
         if (two_ac) two_ac_blocks(&w, 16, has_top, 1 + mb, distant_pair && !mb);
         else if (empty_ac) bw_fixed(&w, 0xffff, 16); /* sixteen zero luma AC tokens */
         if (chroma_dc)
         {
            for (c = 1; c < 3; c++)
            {
               bw_fixed(&w, 1, format == 1 ? 1 : 2); /* one trailing one */
               bw_bit(&w, mb ^ (c == 2)); /* opposite signs on Cb and Cr */
               bw_bit(&w, 1); /* total_zeros = 0 */
            }
         }
         if (empty_ac)
         {
            for (c = 1; c < 3; c++)
            {
               if (format == 3)
               {
                  if (two_ac && !plane_counts && has_top) bw_fixed(&w, 3, 2);
                  else bw_bit(&w, 1); /* zero chroma DC */
               }
               if (plane_counts)
               {
                  for (i = 0; i < cw * ch / 16; i++)
                  {
                     if (c == 1) bw_bit(&w, 1); /* zero Cb AC */
                     else bw_fixed(&w, 5, 4); /* one positive Cr AC, no zeros */
                  }
               }
               else if (two_ac) two_ac_blocks(&w, cw * ch / 16, has_top, c ^ mb, 0);
               else for (i = 0; i < cw * ch / 16; i++) bw_bit(&w, 1);
            }
         }
         else if (format == 3) bw_fixed(&w, 3, 2); /* and Cb / Cr DC */
      }
      else while (w.pos & 7) bw_bit(&w, 0);
      for (c = 0; mb_type == 25 && c < 3; c++)
         for (i = 0; i < (c ? cw * ch : 256); i++)
            {
               int sample = filter_pair ? 64 + 4 * (i / (c ? cw : 16) / 4) : 17 * i;
               if (two_slices)
                  sample = (1 << ((c ? cbits : ybits) - 1)) - 2 + mb - c;
               else
                  sample += c + mb * 31;
               bw_fixed(&w, sample, c ? cbits : ybits);
            }
   }
   if (dc_prefix)
   {
      int pair;
      for (pair = 1; pair <= 2; pair++)
      {
         bw_bit(&w, pair == 1 ? !field_pair : field_pair);
         for (mb = 0; mb < 2; mb++)
         {
            bw_ue(&w, 2); /* horizontal Intra16 */
            if (format != 3) bw_ue(&w, 1);
            bw_se(&w, 0); bw_bit(&w, 1); /* zero DC, nC=0 */
            if (format == 3) bw_fixed(&w, 3, 2);
         }
      }
   }
   else if (predict_pair)
   {
      if (two_slices)
      {
         n += finish_pcm_nal(&w, au + n, 0x65);
         bw_ue(&w, 1); bw_ue(&w, 2); bw_ue(&w, 0); /* second pair, I slice */
         bw_fixed(&w, 0, 5); bw_ue(&w, 0); bw_fixed(&w, 0, 2);
         bw_se(&w, 0); bw_ue(&w, second_idc);
         if (second_idc != 1) { bw_se(&w, 5); bw_se(&w, 5); }
      }
      bw_bit(&w, distant_pair ? field_pair : (!mixed_pairs || !field_pair)); /* second pair's coding mode */
      for (mb = 0; mb < 2; mb++)
      {
         if (two_ac)
         {
            int second_is_field = distant_pair ? field_pair : !field_pair;
            int nc = second_is_field || !mb ? 2 : 1;
            bw_ue(&w, 2); /* horizontal Intra16 */
            if (format != 3) bw_ue(&w, 1);
            bw_se(&w, 0);
            for (c = 0; c < (format == 3 ? 3 : 1); c++)
            {
               int high_context = nc == 2 && (!plane_counts || c == 0);
               bw_fixed(&w, high_context ? 3 : 1, high_context ? 2 : 1);
            }
            continue;
         }
         if (pcm_tail)
         {
            bw_ue(&w, 25);
            while (w.pos & 7) bw_bit(&w, 0);
            for (c = 0; c < 3; c++)
               for (i = 0; i < (c ? cw * ch : 256); i++)
                  bw_fixed(&w, 17 * i + c + mb * 31, c ? cbits : ybits);
            continue;
         }
         if (two_slices)
         {
            /* Joint 4:4:4 DC prediction without neighbours. Each plane
             * uses the zero-coefficient token for nC=0. */
            bw_ue(&w, 3); bw_se(&w, 0); bw_fixed(&w, 7, 3);
            continue;
         }
         bw_ue(&w, 2); /* Intra16 horizontal, no AC */
         if (format != 3) bw_ue(&w, 1); /* horizontal chroma */
         bw_se(&w, 0);
         bw_fixed(&w, 3, 6); /* zero DC coefficients, PCM neighbour */
         if (format == 3)
         {
            bw_fixed(&w, 3, 6);
            bw_fixed(&w, 3, 6);
         }
      }
   }
   if (varying_pairs)
   {
      /* Switch back. The immediately preceding pair has zero AC counts,
       * whereas the first pair has two per block. */
      bw_bit(&w, distant_pair ? !field_pair : field_pair);
      for (mb = 0; mb < 2; mb++)
      {
         bw_ue(&w, 2);
         if (format != 3) bw_ue(&w, 1);
         bw_se(&w, 0); bw_bit(&w, 1);
         if (format == 3) bw_fixed(&w, 3, 2);
      }
   }
   n += finish_pcm_nal(&w, au + n, 0x65);

   rc = v ? rh264_video_decode(v, au, n) : -1;
   if (!rc) rc = rh264_video_drain(v);
   if (rc == 1)
   {
      size_t size = rh264_video_state_size(v);
      void *state = malloc(size);
      if (!state || !size || rh264_video_save_state(v, state, size) != size ||
          rh264_video_load_state(v, state, size) != 0)
         ok = 0;
      free(state);
   }
   if (rc != 1 || rh264_video_bit_depth(v) != depth)
      ok = 0;
   else for (c = 0; c < 3; c++)
   {
      int stride, width, height, bits = c ? cbits : ybits;
      const uint16_t *p = (const uint16_t *)rh264_video_plane(v, c,
            &stride, &width, &height);
      if (!p || width != (c ? cw : 16) * (1 + predict_pair + (dc_prefix || varying_pairs)) || height != (c ? ch : 16) * (1 + mbaff))
         ok = 0;
      else if (two_ac)
      {
         /* JM 19 plane hashes by chroma format and starting pair mode. */
         static const uint32_t expected[3][2][3] = {
            {{0x08b3c5c5U, 0x61f41305U, 0x393dd605U}, {0x1256eac5U, 0x41ac7445U, 0xd6beebc5U}},
            {{0x08b3c5c5U, 0x6e9f48c5U, 0x7daa4a45U}, {0x1256eac5U, 0x1ac4b745U, 0x0f4b7145U}},
            {{0x08b3c5c5U, 0x4cb0b3c5U, 0xcfcf4ec5U}, {0x1256eac5U, 0xa8787dc5U, 0xf517b5c5U}}
         };
         uint32_t hash = 2166136261U;
         for (i = 0; i < width * height; i++)
            hash = (hash ^ (p[i / width * stride + i % width] >> (depth - bits))) * 16777619U;
         if (distant_pair)
         {
            static const uint32_t distant[3][2][3] = {
               {{0xdcdcb3f5U,0x61f41305U,0x393dd605U},
                {0xb68921adU,0x41ac7445U,0xd6beebc5U}},
               {{0xdcdcb3f5U,0x6e9f48c5U,0x7daa4a45U},
                {0xb68921adU,0x1ac4b745U,0x0f4b7145U}},
               {{0xdcdcb3f5U,0x4cb0b3c5U,0xcfcf4ec5U},
                {0xb68921adU,0xa8787dc5U,0xf517b5c5U}}
            };
            if (hash != distant[format-1][field_pair][c]) ok = 0;
         }
         else if (plane_counts)
         {
            static const uint32_t per_plane[3][2][3] = {
               {{0xc81675c5U, 0xb20437c5U, 0x17ba37c5U}, {0x2e64e6c5U, 0xf44c9c45U, 0xd17e2985U}},
               {{0xc81675c5U, 0x4e1696c5U, 0x28789245U}, {0x2e64e6c5U, 0x4eb0dac5U, 0x6b28f345U}},
               {{0xc81675c5U, 0x68c16dc5U, 0x16ef7dc5U}, {0x2e64e6c5U, 0xb6d16dc5U, 0x4741bdc5U}}
            };
            if (hash != per_plane[format-1][field_pair][c]) ok = 0;
         }
         else if (hash != expected[format-1][field_pair][c]) ok = 0;
      }
      else if (dc_prefix)
      {
         for (i = 0; i < width * height; i++)
         {
            int row = i / width;
            int lower_mb = field_pair ? row % 2 : row >= (c ? ch : 16);
            /* JM 19: the bottom frame MB predicts DC from the top MB,
             * while the two field MBs each start at the midpoint. */
            int sample = 1 << (bits - 1);
            if (!c)
               sample = field_pair ? (lower_mb ? 122 : 135) : (lower_mb ? 512 : 538);
            else if (chroma_dc)
            {
               /* JM reconstruction by format, initial field/frame mode,
                * component, and macroblock in the first pair. */
               static const uint16_t chroma_samples[2][2][2][2] = {
                  {{{134,129}, {123,129}}, {{534,490}, {490,534}}},
                  {{{132,128}, {124,128}}, {{528,496}, {496,528}}}
               };
               sample = chroma_samples[format - 1][field_pair][c - 1][lower_mb];
            }
            if (p[row * stride + i % width] != sample << (depth - bits))
               ok = 0;
         }
      }
      else if (filter_pair)
      {
         /* Hash visible native samples in raster order, independent of stride
          * and endianness. Expected values come from the JM 19 decoder. */
         static const uint32_t expected[][3] = {
            {0xe9224305U, 0x53e44f85U, 0x83c73485U},
            {0x18ba4925U, 0x11bd12a5U, 0x1f625b45U}, /* across the slice boundary */
            {0x12b056c5U, 0x58d4d0c5U, 0x1995e0c5U}  /* within each slice only */
         };
         uint32_t hash = 2166136261U;
         for (i = 0; i < width * height; i++)
            hash = (hash ^ (p[i / width * stride + i % width] >> (depth - bits))) * 16777619U;
         if (hash != expected[mbaff_mode - 4][c]) ok = 0;
      }
      else for (i = 0; i < width * height; i++)
      {
         int row = i / width, mb_height = c ? ch : 16;
         int parity = field_pair ? row % 2 : row / mb_height;
         int local_row = field_pair ? row / 2 : row % mb_height;
         int mb_width = c ? cw : 16;
         int col = i % width < mb_width ? i % width : mb_width - 1;
         int sample = (17 * (local_row * mb_width + col) + c + parity * 31) & ((1 << bits) - 1);
         if (mixed_pairs && !pcm_prefix)
         {
            sample = 1 << (bits - 1); /* DC prediction in the new slice */
            if (i % width < mb_width) sample += parity - 2 - c;
         }
         if (mb_type == 3) sample = 1 << (bits - 1);
         if (pcm_tail && i % width >= mb_width)
         {
            int pcm_row = field_pair ? row % mb_height : row / 2;
            int pcm_mb = field_pair ? row / mb_height : row % 2;
            sample = (17 * (pcm_row * mb_width + i % mb_width) + c +
                  pcm_mb * 31) & ((1 << bits) - 1);
         }
         if (p[(i / width) * stride + i % width] != sample << (depth - bits))
            ok = 0;
      }
   }
   if (ok && mb_type == 25 && !filter_pair && !mixed_pairs)
   {
      int c = ybits < cbits ? 0 : 1, st, bits;
      const uint16_t *native = (const uint16_t *)rh264_video_native_plane(v,
            c, &st, NULL, NULL, &bits);
      const uint16_t *expanded = (const uint16_t *)rh264_video_plane(v,
            c, NULL, NULL, NULL);
      void *owner = rh264_video_retain_planes(v);
      rh264_video_close(v);
      v = NULL;
      ok = owner && native && expanded && native != expanded &&
           bits == (c ? cbits : ybits) && native[1] == 17 + c &&
           expanded[1] == (17 + c) << (depth - bits);
      rh264_video_release_planes(owner);
   }
   {
      char label[112];
      snprintf(label, sizeof(label), "mixed-depth %dY/%dC %s %s%s",
            ybits, cbits, format == 3 ? "4:4:4" : format == 2 ? "4:2:2" : "4:2:0",
            distant_pair ? "Intra16 distant nonuniform pair" : plane_counts ? "Intra16 per-plane AC counts" : two_ac ? "Intra16 two AC coefficients" : empty_ac ? "Intra16 zero AC tokens" : chroma_dc ? "Intra16 chroma DC" : mb_type == 3 ? "Intra16 DC prediction" : "PCM with retained planes", mixed_pairs ? (field_pair ? " (field to frame)" : " (frame to field)") : two_slices ? (mbaff_mode == 5 ? " (across slices)" : " (within slices)") : filter_pair ? " (field deblocking)" : predict_pair ? " (horizontal field prediction)" : field_pair ? " (field pair)" : mbaff ? " (frame pair)" : "");
      check(label, ok);
   }
   if (v) rh264_video_close(v);
}

/* Rewrite an IDR slice header (CAVLC, frame_mbs_only, POC type 2,
 * log2_max_frame_num 4, no weighted prediction - what x264 emits for
 * these encodes): slice_qp_delta becomes 'qp', the deblocking filter
 * is enabled with offsets +3/+3, the slice data follows bit-exact. */
static size_t patch_slice(const uint8_t *nal, size_t n, int qp,
      uint8_t *out, size_t cap, unsigned *first_mb)
{
   uint8_t *rb = (uint8_t*)malloc(n), *nb;
   size_t rn, i, pos_qp, pos_end, obits, on;
   br_t r;
   bw_t w;
   int idc;
   if (!rb)
      return 0;
   rn = unescape(nal, n, rb);
   r.b = rb; r.n = rn; r.pos = 8;
   *first_mb = br_ue(&r);            /* first_mb_in_slice   */
   br_ue(&r);                        /* slice_type          */
   br_ue(&r);                        /* pic_parameter_set_id*/
   br_u(&r, 4);                      /* frame_num           */
   br_ue(&r);                        /* idr_pic_id          */
   br_u(&r, 1); br_u(&r, 1);         /* no_output_of_prior, long_term_ref */
   pos_qp = r.pos;
   br_se(&r);                        /* slice_qp_delta      */
   idc = (int)br_ue(&r);             /* disable_deblocking_filter_idc */
   if (idc != 1) { br_se(&r); br_se(&r); }
   pos_end = r.pos;
   nb = (uint8_t*)calloc(1, rn + 16);
   if (!nb) { free(rb); return 0; }
   w.b = nb; w.cap = rn + 16; w.pos = 0;
   for (i = 0; i < pos_qp; i++) bw_bit(&w, (rb[i >> 3] >> (7 - (i & 7))) & 1);
   bw_se(&w, qp); bw_ue(&w, 0); bw_se(&w, 3); bw_se(&w, 3);
   for (i = pos_end; i < rn * 8; i++) bw_bit(&w, (rb[i >> 3] >> (7 - (i & 7))) & 1);
   obits = w.pos;
   on = (obits + 7) >> 3;
   /* the rbsp trailing bits are inside the copied tail; the byte pad is zero */
   if (on * 2 + 4 > cap) { free(rb); free(nb); return 0; }
   on = escape(nb, on, out);
   free(rb); free(nb);
   return on;
}

/* Annex-B: for each NAL, call fn(nal, len). */
static int for_each_nal(const uint8_t *b, size_t n,
      int (*fn)(const uint8_t *nal, size_t len, void *ud), void *ud)
{
   size_t i = 0, start = 0;
   int have = 0;
   for (i = 0; i + 2 < n; i++)
   {
      if (b[i] == 0 && b[i+1] == 0 && b[i+2] == 1)
      {
         if (have)
         {
            size_t e = i;
            while (e > start && b[e-1] == 0) e--;
            if (fn(b + start, e - start, ud)) return -1;
         }
         start = i + 3; have = 1; i += 2;
      }
   }
   if (have && fn(b + start, n - start, ud)) return -1;
   return 0;
}

typedef struct { uint8_t *out; size_t cap, len; int nslice; const uint8_t *lossy; size_t lossy_len; int init_qp; } mix_t;

typedef struct { int want, seen; const uint8_t *nal; size_t len; } pick_t;

static int lossy_pick(const uint8_t *nal, size_t len, void *ud)
{
   /* the k-th slice of the lossy stream, k = target index */
   pick_t *st = (pick_t*)ud;
   if ((nal[0] & 31) != 5) return 0;
   if (st->seen++ == st->want) { st->nal = nal; st->len = len; }
   return 0;
}

/* pic_init_qp, which a slice's own is a difference to. It is not
 * always the stream's qp: 26 with some versions of x264. */
static int pps_init_qp(const uint8_t *nal, size_t n)
{
   uint8_t *rb = (uint8_t*)malloc(n + 8);
   br_t r;
   int qp;
   if (!rb)
      return -1;
   memset(rb, 0xff, n + 8);
   r.b = rb; r.n = unescape(nal, n, rb); r.pos = 8;
   br_ue(&r); br_ue(&r);             /* pps and sps ids     */
   br_u(&r, 2);                      /* entropy mode, field order present */
   br_ue(&r);                        /* slice groups - 1: 0 */
   br_ue(&r); br_ue(&r);             /* reference counts    */
   br_u(&r, 3);                      /* weighted prediction */
   qp = 26 + br_se(&r);
   free(rb);
   return qp;
}

static int mix_emit(const uint8_t *nal, size_t len, void *ud)
{
   mix_t *m = (mix_t*)ud;
   const uint8_t *src = nal;
   size_t slen = len, pn;
   unsigned fm = 0;
   uint8_t pat[65536];
   if ((nal[0] & 31) == 8)
      m->init_qp = pps_init_qp(nal, len);
   if ((nal[0] & 31) == 5)
   {
      int k = m->nslice++;
      int lossy = (k & 1);
      if (lossy)
      {
         pick_t st;
         st.want = k; st.seen = 0; st.nal = NULL; st.len = 0;
         for_each_nal(m->lossy, m->lossy_len, lossy_pick, &st);
         if (!st.nal) return -1;
         src = st.nal; slen = st.len;
      }
      pn = patch_slice(src, slen, (lossy ? 27 : 0) - m->init_qp, pat, sizeof(pat), &fm);
      if (!pn || (lossy && fm == 0) || (!lossy && fm != 0)) return -1;
      src = pat; slen = pn;
   }
   if (m->len + 4 + slen > m->cap) return -1;
   memcpy(m->out + m->len, "\0\0\0\1", 4); m->len += 4;
   memcpy(m->out + m->len, src, slen); m->len += slen;
   return 0;
}

static void mixed_case(void)
{
   char ll[512], lo[512], mix[512], mixmp4[512], srcyuv[512], ffyuv[512];
   uint8_t *a, *b, *ref_src, *ref_ff;
   size_t an, bn, sn, fn;
   mix_t m;
   FILE *f;
   int nf = 0;
   long bad;
   snprintf(ll, sizeof(ll), "%s/ll2.h264", dir);
   snprintf(lo, sizeof(lo), "%s/lossy2.h264", dir);
   snprintf(mix, sizeof(mix), "%s/mix.h264", dir);
   snprintf(mixmp4, sizeof(mixmp4), "%s/mix.mp4", dir);
   snprintf(srcyuv, sizeof(srcyuv), "%s/ll2.yuv", dir);
   snprintf(ffyuv, sizeof(ffyuv), "%s/mix.yuv", dir);
   /* the same three frames, two slices each: lossless (filter off,
    * so its decode is the source), and CQP 27 with the filter on */
   if (run("ffmpeg -v error -y -f lavfi -i testsrc2=s=96x80:r=10 -frames:v 3 "
           "-c:v libx264 -preset ultrafast -qp 0 -g 1 -x264-params slices=2 "
           "-pix_fmt yuv420p '%s/ll2.mp4' && "
           "ffmpeg -v error -y -i '%s/ll2.mp4' -c:v copy -bsf:v h264_mp4toannexb '%s' && "
           "ffmpeg -v error -y -i '%s/ll2.mp4' -fps_mode passthrough -f rawvideo -pix_fmt yuv420p '%s' && "
           "ffmpeg -v error -y -f lavfi -i testsrc2=s=96x80:r=10 -frames:v 3 "
           "-c:v libx264 -preset ultrafast -qp 30 -g 1 "
           "-x264-params slices=2:deblock=6,6:aq-mode=0 -pix_fmt yuv420p '%s/lossy2.mp4' && "
           "ffmpeg -v error -y -i '%s/lossy2.mp4' -c:v copy -bsf:v h264_mp4toannexb '%s'",
           dir, dir, ll, dir, srcyuv, dir, dir, lo) != 0)
   {
      check("M0 mixed-stream fixtures built", 0);
      return;
   }
   a = slurp(ll, &an); b = slurp(lo, &bn);
   if (!a || !b)
   {
      check("M0 mixed-stream fixtures built", 0);
      free(a); free(b);
      return;
   }
   m.cap = an * 2 + bn * 2 + 4096;
   m.out = (uint8_t*)malloc(m.cap);
   m.len = 0; m.nslice = 0; m.lossy = b; m.lossy_len = bn; m.init_qp = 26;
   if (!m.out || for_each_nal(a, an, mix_emit, &m) != 0 || m.nslice != 6)
   {
      check("M0 mixed stream assembled (6 slices)", 0);
      free(a); free(b); free(m.out);
      return;
   }
   f = fopen(mix, "wb");
   if (!f || fwrite(m.out, 1, m.len, f) != m.len)
   {
      if (f) fclose(f);
      check("M0 mixed stream written", 0);
      free(a); free(b); free(m.out);
      return;
   }
   fclose(f);
   free(a); free(b); free(m.out);
   check("M0 mixed stream assembled (6 slices)", 1);
   if (run("ffmpeg -v error -y -i '%s' -c:v copy '%s' && "
           "ffmpeg -v error -y -i '%s' -fps_mode passthrough -f rawvideo -pix_fmt yuv420p '%s'",
           mix, mixmp4, mixmp4, ffyuv) != 0)
   {
      check("M0 ffmpeg decodes the mixed stream", 0);
      return;
   }
   ref_src = slurp(srcyuv, &sn);
   ref_ff  = slurp(ffyuv, &fn);
   if (!ref_src || !ref_ff || sn != fn)
   {
      check("M0 references readable", 0);
      free(ref_src); free(ref_ff);
      return;
   }
   /* luma rows 0..47 are the bypass slice: must be the source; rows
    * 48.. are the lossy slice: must match ffmpeg */
   bad = compare(mixmp4, ref_src, sn, ref_ff, 48, &nf);
   printf("      %d frames, %ld differing samples\n", nf, bad < 0 ? 0 : bad);
   check("M1/M2 bypass slice untouched by the filter, lossy slice == ffmpeg",
         bad == 0 && nf == 3);
   free(ref_src); free(ref_ff);
}

int main(void)
{
   /* RH264_FILE=path RH264_REF=path.yuv: decode one file against its
    * ffmpeg reference, at one thread and, with RH264_FILE_THREADS,
    * concurrently - for a file that misbehaves in the field. */
   if (getenv("RH264_FILE"))
   {
      /* The reference is ffmpeg's decode of the same stream, its
       * pictures and no more: without -fps_mode passthrough ffmpeg
       * duplicates pictures to hold the declared rate against the
       * timestamps, and the last picture of a file then compares
       * against a copy of the one before it. RH264_REF names a
       * reference already made that way. */
      size_t rlen = 0;
      const char *rf = getenv("RH264_REF");
      char made[512];
      uint8_t *ref;
      if (!rf)
      {
         snprintf(made, sizeof(made), "/tmp/rh264_file_ref_%ld.yuv", (long)getpid());
         if (run("ffmpeg -v error -y -i '%s' -fps_mode passthrough "
                 "-f rawvideo -pix_fmt yuv420p '%s'", getenv("RH264_FILE"), made))
            return 2;
         rf = made;
      }
      ref = slurp(rf, &rlen);
      int nf = 0;
      long bad;
      const char *te = getenv("RH264_FILE_THREADS");
      if (!ref)
         return 2;
      #ifdef HAVE_THREADS
      g_pool = tpool_create_with_stack_size(3, 512 * 1024);
      #endif
      bad = compare(getenv("RH264_FILE"), ref, rlen, ref, 0, &nf);
      printf("one thread: %d frames, %ld differing samples, %d reads short of their rows\n",
            nf, bad, rh264_video_ref_wait_misses());
      g_contexts = 4;
      bad = compare(getenv("RH264_FILE"), ref, rlen, ref, 0, &nf);
      g_contexts = 1;
      printf("4 contexts, one thread: %d frames, %ld differing samples\n", nf, bad);
      if (te && g_pool)
      {
         g_threads = atoi(te);
         bad = compare(getenv("RH264_FILE"), ref, rlen, ref, 0, &nf);
         printf("%d threads: %d frames, %ld differing samples\n", g_threads, nf, bad);
      }
      free(ref);
      if (rf == made)
         remove(made);
      return bad != 0;
   }
   {
      int format;
      field_reference_loan_case(0);
      field_reference_loan_case(1);
      for (format = 1; format <= 3; format++)
      {
         mixed_depth_case(8, 10, format, 25, 0);
         mixed_depth_case(10, 8, format, 25, 0);
         mixed_depth_case(8, 10, format, 3, 0);
         mixed_depth_case(10, 8, format, 3, 0);
         mixed_depth_case(10, 12, format, 3, 0);
         mixed_depth_case(14, 9, format, 25, 0);
         mixed_depth_case(10, 8, format, 25, 1);
         mixed_depth_case(10, 8, format, 25, 2);
         mixed_depth_case(8, 10, format, 25, 2);
         mixed_depth_case(8, 10, format, 25, 3);
         mixed_depth_case(8, 10, format, 3, 9);
         mixed_depth_case(10, 8, format, 3, 10);
         mixed_depth_case(8, 10, format, 25, 11);
         mixed_depth_case(10, 8, format, 25, 12);
         mixed_depth_case(8, 10, format, 3, 13);
         mixed_depth_case(10, 8, format, 3, 14);
         mixed_depth_case(8, 10, format, format == 3 ? 15 : 23, 13);
         mixed_depth_case(10, 8, format, format == 3 ? 15 : 23, 14);
         mixed_depth_case(8, 10, format, format == 3 ? 15 : 23, 15);
         mixed_depth_case(10, 8, format, format == 3 ? 15 : 23, 16);
         mixed_depth_case(8, 10, format, format == 3 ? 15 : 23, 17);
         mixed_depth_case(10, 8, format, format == 3 ? 15 : 23, 18);
         mixed_depth_case(8, 10, format, format == 3 ? 15 : 23, 19);
         mixed_depth_case(10, 8, format, format == 3 ? 15 : 23, 20);
         if (format != 3)
         {
            mixed_depth_case(8, 10, format, 7, 13);
            mixed_depth_case(10, 8, format, 7, 14);
         }
         if (format == 3)
         {
            mixed_depth_case(8, 10, format, 25, 4);
            mixed_depth_case(8, 10, format, 25, 5);
            mixed_depth_case(8, 10, format, 25, 6);
            mixed_depth_case(8, 10, format, 25, 7);
            mixed_depth_case(8, 10, format, 25, 8);
         }
      }
   }
   if (system("ffmpeg -version >/dev/null 2>&1") != 0)
   {
      printf("rh264_lossless_test: ffmpeg is required (with libx264)\n");
      return 1;
   }
   snprintf(dir, sizeof(dir), "/tmp/rh264_lossless_%ld", (long)getpid());
   if (run("mkdir -p '%s'", dir) != 0)
      return 2;

   printf("rh264 transform bypass (x264 -qp 0), byte-exact vs ffmpeg:\n");
   lossless_case("uf_i",      "testsrc2=s=96x80:r=10",    6, "-preset ultrafast -g 1");
   lossless_case("uf_ip",     "testsrc2=s=96x80:r=10",   10, "-preset ultrafast");
   lossless_case("med_ibp",   "testsrc2=s=96x80:r=10",   12, "-preset medium");
   lossless_case("med_cavlc", "testsrc2=s=96x80:r=10",   12, "-preset medium -x264-params cabac=0");
   lossless_case("mandel_med","mandelbrot=s=112x96:r=10", 8, "-preset medium");
   lossless_case("mandel_i",  "mandelbrot=s=112x96:r=10", 4, "-preset ultrafast -g 1");
   /* Noise is cheaper raw than coded: x264 lossless makes every
    * macroblock I_PCM, which under CABAC pins where the samples start
    * relative to the arithmetic decoder's read position (the engine
    * prefetches; the samples begin after the stop bit, byte aligned). */
   lossless_case("pcm_cabac", "nullsrc=s=96x80:r=10,geq=lum='random(1)*255':cb='random(2)*255':cr='random(3)*255'",
         2, "-preset medium -g 1");
   printf("deblocking across a bypass / lossy slice boundary (8.7.2.1):\n");
   mixed_case();
   /* 4:4:4 (ChromaArrayType 3): Cb and Cr decoded as luma.  Intra and
    * inter, CAVLC and CABAC, 4x4 and 8x8 transforms, weighted
    * bi-prediction with a B-pyramid, I_PCM, the deblocking filter on
    * (luma-style on the chroma planes), lossy and lossless. */
   /* constrained_intra_pred: an inter-coded neighbour is not available
    * to intra prediction (8.3.1.2) - the up-right and up-left ones too,
    * and in CABAC the contexts still see it.  Intra macroblocks amid
    * inter ones in P / B pictures exercise every neighbour position. */
   printf("constrained_intra_pred, byte-exact vs ffmpeg:\n");
   #ifdef HAVE_THREADS
   g_pool = tpool_create_with_stack_size(3, 512 * 1024);
   #endif
   if (!g_pool)
      printf("no thread pool: the concurrent decodes are skipped\n");
   oracle_case("cip_cabac",  "testsrc2=s=176x144:r=15",   8, "yuv420p", "-crf 20",
         "-preset medium -x264-params constrained-intra=1");
   oracle_case("cip_cavlc",  "testsrc2=s=176x144:r=15",   8, "yuv420p", "-crf 20",
         "-preset medium -x264-params constrained-intra=1:cabac=0");
   /* High 10 / High 4:2:2 / High 4:4:4 Predictive at 10 bits: uint16_t
    * planes, the QpBdOffset domain, scaled deblocking thresholds and
    * weighted-prediction offsets, ten-bit I_PCM, the 16-bit kernel
    * instantiation (no SIMD) end to end. */
   printf("10-bit (uint16_t planes), byte-exact vs ffmpeg:\n");
   oracle_case("mono_cavlc", "testsrc2=s=174x138:r=10", 8, "gray", "-crf 20",
         "-x264-params cabac=0:bframes=2");
   oracle_case("mono_cabac_10", "testsrc2=s=174x138:r=10", 8, "gray10le", "-crf 20",
         "-x264-params cabac=1:bframes=2");
   oracle_case("hb_i_cavlc",   "testsrc2=s=96x80:r=10",    3, "yuv420p10le", "-crf 18",
         "-preset medium -g 1 -x264-params cabac=0:deblock=2,2");
   oracle_case("hb_ipb_cabac", "testsrc2=s=96x80:r=10",    6, "yuv420p10le", "-crf 22",
         "-preset medium -x264-params deblock=1,1");
   oracle_case("hb_wp_bpyr",   "testsrc2=s=96x80:r=10,fade=in:0:6", 8, "yuv420p10le", "-crf 20",
         "-preset slow -x264-params weightp=2:bframes=3:b-pyramid=normal");
   oracle_case("hb_422",       "testsrc2=s=96x80:r=10",    6, "yuv422p10le", "-crf 20",
         "-preset medium");
   oracle_case("hb_444_ll",    "mandelbrot=s=112x96:r=10", 6, "yuv444p10le", "-qp 0",
         "-preset medium");
   oracle_case("hb_pcm",       "nullsrc=s=96x80:r=10,geq=lum='random(1)*1023':cb='random(2)*1023':cr='random(3)*1023'",
         2, "yuv420p10le", "-qp 0", "-preset medium -g 1");
   printf("High 4:4:4 Predictive, 4:4:4 chroma, byte-exact vs ffmpeg:\n");
   oracle_case("c444_i_cavlc",   "testsrc2=s=96x80:r=10",    4, "yuv444p", "-crf 16",
         "-preset medium -g 1 -x264-params cabac=0:deblock=2,2");
   oracle_case("c444_i_cabac8",  "mandelbrot=s=112x96:r=10", 3, "yuv444p", "-crf 16",
         "-preset medium -g 1");
   oracle_case("c444_ipb_cavlc", "testsrc2=s=96x80:r=10",    6, "yuv444p", "-crf 22",
         "-preset medium -x264-params cabac=0:no-8x8dct=1");
   oracle_case("c444_ipb_cabac", "mandelbrot=s=112x96:r=10", 6, "yuv444p", "-crf 22",
         "-preset medium -x264-params deblock=1,1");
   oracle_case("c444_wp_bpyr",   "testsrc2=s=96x80:r=10,fade=in:0:6", 8, "yuv444p", "-crf 20",
         "-preset slow -x264-params weightp=2:bframes=3:b-pyramid=normal:deblock=3,3");
   oracle_case("c444_lossless",  "mandelbrot=s=112x96:r=10", 6, "yuv444p", "-qp 0",
         "-preset medium");
   oracle_case("c444_ll_cavlc",  "mandelbrot=s=112x96:r=10", 3, "yuv444p", "-qp 0",
         "-preset medium -g 1 -x264-params cabac=0");
   /* Every picture in eight slices: the shape the field sent in, and
    * the one that showed the concurrent decoder stopping a sample at
    * the first slice that showed a picture. Larger than the others so
    * that eight slices are eight rows of macroblocks. */
   oracle_case("slices8_ipb",    "mandelbrot=s=176x256:r=10", 8, "yuv420p", "-qp 0",
         "-preset medium -x264-params slices=8:bframes=2");
   /* Interlaced, macroblock-adaptive frame/field (x264's interlaced
    * coding): pair scanning, field motion compensation and the
    * per-pair deblocking; and with pictures in flight, the rows of a
    * MBAFF picture published only at its completion. */
   oracle_case("mbaff_cavlc",    "mandelbrot=s=176x144:r=10", 8, "yuv420p", "-crf 20",
         "-preset medium -x264-params tff=1:cabac=0:bframes=2");
   oracle_case("mbaff_cabac_b",  "mandelbrot=s=176x144:r=10", 8, "yuv420p", "-crf 20",
         "-preset medium -x264-params tff=1:cabac=1:bframes=2:b-pyramid=normal");
   oracle_case("mbaff_wp",       "mandelbrot=s=176x144:r=10", 8, "yuv420p", "-crf 20",
         "-preset medium -x264-params tff=1:cabac=1:bframes=2:weightp=2");

   run("rm -rf '%s'", dir);
   /* The row counter every reference read consults: on one thread a
    * reference is complete before it is read, so the read must never
    * find rows missing. A miss here means the counter, or what the
    * reads ask of it, is wrong - and a threaded decoder would wait on
    * a row it had already been handed. */
   printf("row progress: %d reference reads short of their rows\n",
         rh264_video_ref_wait_misses());
   check("row progress never short on one thread",
         rh264_video_ref_wait_misses() == 0);
#if defined(HAVE_THREADS) && !defined(RETRO_ATOMIC_HAS_PTR)
   /* Without pointer atomics the decoder takes no pool: the threaded
    * cases above decoded on one thread, still byte-exact */
   printf("pictures posted to a pool without pointer atomics: %ld\n",
         g_posted);
   check("no pool without pointer atomics", g_posted == 0);
#endif
   printf("rh264_lossless_test: %s (%d failure%s)\n", fails ? "FAIL" : "PASS",
         fails, fails == 1 ? "" : "s");
   return fails ? 1 : 0;
}
