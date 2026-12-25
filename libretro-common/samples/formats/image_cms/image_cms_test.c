/* image_cms_test: colour management to sRGB, alone and through rpng.
 *
 * The transform is pinned to LittleCMS 2.19 (relative colorimetric)
 * on matrix/TRC profiles made for this test; every rpng path is then
 * checked against the untagged decode put through the same transform,
 * and the files that must not change against the untagged decode
 * itself, byte for byte. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <zlib.h>

#include <boolean.h>
#include <retro_endianness.h>
#include <formats/image.h>
#include <formats/image_cms.h>
#include <formats/rpng.h>
#include <formats/rjpeg.h>
#include <formats/rwebp.h>

static int failures = 0;

#define CHECK(cond, what) do { \
   if (cond) printf("[SUCCESS] %s\n", what); \
   else { printf("[ERROR] %s (line %d)\n", what, __LINE__); failures++; } \
} while (0)

#include "icc_fixtures.h"
#include "jpeg_fixtures.h"
#include "webp_fixtures.h"

/* LittleCMS's result for some pixels of each: in R,G,B then out */
static const int pin_p3[12][6] = { {0,0,0,0,0,0}, {64,64,64,64,64,64}, {200,200,200,200,200,200}, {255,255,255,255,255,255}, {51,219,32,0,223,0}, {52,254,45,0,255,0}, {101,218,226,5,221,228}, {154,226,195,130,228,193}, {234,89,51,253,75,29}, {100,182,163,64,184,162}, {198,25,59,216,0,53}, {190,154,255,197,152,255} };
static const int pin_adobe[12][6] = { {0,0,0,0,0,0}, {64,64,64,62,62,62}, {200,200,200,201,201,201}, {255,255,255,255,255,255}, {65,24,40,73,17,36}, {130,118,89,136,119,87}, {136,220,214,71,221,215}, {153,52,171,178,49,176}, {34,227,192,0,228,192}, {109,173,33,61,175,0}, {211,58,114,244,55,116}, {158,48,184,184,44,189} };
static const int pin_g18[12][6] = { {0,0,0,0,0,0}, {64,64,64,81,81,81}, {200,200,200,210,210,210}, {255,255,255,255,255,255}, {160,44,189,176,58,201}, {22,122,56,29,141,72}, {128,26,148,146,34,165}, {54,195,1,70,206,0}, {226,20,20,232,26,26}, {215,174,191,223,188,203}, {201,230,160,211,235,176}, {237,240,85,241,243,104} };
static const int pin_para4[12][6] = { {0,0,0,7,7,7}, {64,64,64,77,77,77}, {200,200,200,206,205,205}, {255,255,255,255,255,255}, {17,238,139,0,241,143}, {252,26,216,255,44,224}, {246,45,52,255,60,66}, {252,95,215,255,107,223}, {119,137,83,122,147,92}, {25,212,114,0,217,119}, {175,117,48,199,128,58}, {12,236,127,0,239,130} };

static uint32_t rgba(int r, int g, int b, int a)
{
   return ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)g << 8)
        | (uint32_t)r;
}

static image_cms_t *cms_of(const uint8_t *icc, size_t len, unsigned flags)
{
   struct image_cms_space s;
   if (!image_cms_space_from_icc(&s, icc, len))
      return NULL;
   return image_cms_new(&s, flags);
}

static void test_pins(const char *name, const uint8_t *icc, size_t len,
      const int pin[12][6])
{
   image_cms_t *cms = cms_of(icc, len, 0);
   char what[128];
   int  i, c, worst = 0, order = 0;
   if (!cms)
   {
      snprintf(what, sizeof(what), "%s: a transform is made", name);
      CHECK(0, what);
      return;
   }
   for (i = 0; i < 12; i++)
   {
      uint32_t a = rgba(pin[i][0], pin[i][1], pin[i][2], 77);
      uint32_t b = (77u << 24) | ((uint32_t)pin[i][0] << 16)
                 | ((uint32_t)pin[i][1] << 8) | (uint32_t)pin[i][2];
      uint32_t f;
      uint8_t  q[4];
      q[0] = (uint8_t)pin[i][0]; q[1] = (uint8_t)pin[i][1];
      q[2] = (uint8_t)pin[i][2]; q[3] = 77;
      image_cms_row(cms, &a, 1, true);
      image_cms_row(cms, &b, 1, false);
      image_cms_row_rgba8(cms, &f, q, 1);
      for (c = 0; c < 3; c++)
      {
         int d = (int)((a >> (8 * c)) & 0xFF) - pin[i][3 + c];
         if (d < 0)
            d = -d;
         if (d > worst)
            worst = d;
      }
      /* The other order and the fused copy agree, and alpha stays */
      if (     (a >> 24) != 77 || f != a
            || b != ((a & 0xFF00FF00u) | ((a & 0xFFu) << 16)
               | ((a >> 16) & 0xFFu)))
         order = 1;
   }
   snprintf(what, sizeof(what), "%s: within 1 of LittleCMS (worst %d)",
         name, worst);
   CHECK(worst <= 1, what);
   snprintf(what, sizeof(what), "%s: both orders and the fused copy agree",
         name);
   CHECK(!order, what);
   image_cms_free(cms);
}

static void test_identity(void)
{
   static const double srgb_xy[8] = {
      0.3127, 0.3290, 0.64, 0.33, 0.30, 0.60, 0.15, 0.06 };
   /* sRGB's primaries in XYZ (D65), as a BMP V4 header gives them */
   static const double srgb_xyz[9] = {
      0.4124, 0.2126, 0.0193, 0.3576, 0.7152, 0.1192,
      0.1805, 0.0722, 0.9505 };
   struct image_cms_space s;
   image_cms_t *cms;

   CHECK(!cms_of(icc_srgbv4, sizeof(icc_srgbv4), 0),
         "sRGB v4 profile: no transform");
   image_cms_space_srgb(&s);
   CHECK(!image_cms_new(&s, 0), "sRGB space: no transform");
   image_cms_space_set_gamma(&s, 2.2);
   CHECK(!image_cms_new(&s, 0), "gamma 2.2: no transform");
   image_cms_space_set_gamma(&s, 1.0 / 0.45455);
   CHECK(!image_cms_new(&s, 0), "gAMA 45455: no transform");
   image_cms_space_srgb(&s);
   CHECK(image_cms_space_set_primaries(&s, srgb_xy) && !image_cms_new(&s, 0),
         "sRGB chromaticities: no transform");
   image_cms_space_srgb(&s);
   CHECK(image_cms_space_set_endpoints(&s, srgb_xyz) && !image_cms_new(&s, 0),
         "sRGB endpoints: no transform");
   image_cms_space_set_gamma(&s, 1.0);
   cms = image_cms_new(&s, 0);
   CHECK(cms != NULL, "gamma 1.0: a transform");
   image_cms_free(cms);
}

/* A broken profile is refused or used, never read past */
static void test_malformed(void)
{
   static const uint8_t vals[5] = { 0x00, 0x01, 0x7f, 0x80, 0xff };
   uint8_t *p = (uint8_t*)malloc(sizeof(icc_p3));
   size_t   n, off;
   unsigned v, made = 0;
   for (n = 0; n < sizeof(icc_p3); n++)
   {
      uint8_t *t = (uint8_t*)malloc(n ? n : 1);
      memcpy(t, icc_p3, n);
      image_cms_free(cms_of(t, n, IMAGE_CMS_10BIT));
      free(t);
   }
   for (off = 0; off < sizeof(icc_p3); off++)
      for (v = 0; v < 5; v++)
      {
         image_cms_t *cms;
         memcpy(p, icc_p3, sizeof(icc_p3));
         p[off] = vals[v];
         if ((cms = cms_of(p, sizeof(icc_p3), IMAGE_CMS_10BIT)))
         {
            uint32_t px[2] = { 0x80FF0010u, 0x00103080u };
            image_cms_row(cms, px, 2, true);
            image_cms_row_2101010(cms, px, 2);
            made++;
         }
         image_cms_free(cms);
      }
   free(p);
   CHECK(made > 0, "P3 profile cut and mutated: no fault, some still used");
}

/* ---- PNG fixtures ------------------------------------------------- */

struct buf { uint8_t *p; size_t n, cap; };

static void put(struct buf *b, const void *d, size_t n)
{
   if (b->n + n > b->cap)
   {
      b->cap = (b->n + n) * 2 + 64;
      b->p   = (uint8_t*)realloc(b->p, b->cap);
   }
   memcpy(b->p + b->n, d, n);
   b->n += n;
}

static void be32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static void chunk(struct buf *b, const char *type, const uint8_t *d,
      size_t n)
{
   uint8_t h[8], c[4];
   uLong   crc;
   be32(h, (uint32_t)n);
   memcpy(h + 4, type, 4);
   put(b, h, 8);
   if (n)
      put(b, d, n);
   crc = crc32(0, (const Bytef*)type, 4);
   if (n)
      crc = crc32(crc, d, (uInt)n);
   be32(c, (uint32_t)crc);
   put(b, c, 4);
}

static void zchunk(struct buf *b, const char *type, const uint8_t *pre,
      size_t npre, const uint8_t *raw, size_t nraw)
{
   uLongf   zn = compressBound((uLong)nraw);
   uint8_t *z  = (uint8_t*)malloc(npre + zn);
   if (npre)
      memcpy(z, pre, npre);
   compress2(z + npre, &zn, raw, (uLong)nraw, 6);
   chunk(b, type, z, npre + zn);
   free(z);
}

enum { C_GAMA = 1, C_CHRM = 2, C_SRGB = 4, C_ICCP = 8, C_CICP = 16 };

struct tags
{
   unsigned        which;
   uint32_t        gama;
   uint32_t        chrm[8];
   const uint8_t  *icc;
   size_t          icc_len;
};

static unsigned chans(int ct)
{
   return ct == 0 ? 1 : ct == 2 ? 3 : ct == 3 ? 1 : ct == 4 ? 2 : 4;
}

/* Sample s of pixel (x, y), channel c: a spread of values */
static unsigned sample(unsigned x, unsigned y, unsigned c, unsigned depth)
{
   unsigned v = (x * 37u + y * 91u + c * 53u + x * y * 7u) & 0xFFFFu;
   /* 16-bit spread over the range, so the 8 bits kept vary too */
   return depth == 16 ? ((v * 997u) & 0xFFFFu)
        : depth == 8  ? (v & 0xFF) : (v % 7u);
}

static void tags_out(struct buf *b, const struct tags *t)
{
   uint8_t d[32];
   int     i;
   if (t->which & C_GAMA)
   {
      be32(d, t->gama);
      chunk(b, "gAMA", d, 4);
   }
   if (t->which & C_CHRM)
   {
      for (i = 0; i < 8; i++)
         be32(d + 4 * i, t->chrm[i]);
      chunk(b, "cHRM", d, 32);
   }
   if (t->which & C_SRGB)
   {
      d[0] = 0;
      chunk(b, "sRGB", d, 1);
   }
   if (t->which & C_ICCP)
   {
      static const uint8_t pre[6] = { 't', 'e', 's', 't', 0, 0 };
      zchunk(b, "iCCP", pre, 6, t->icc, t->icc_len);
   }
   if (t->which & C_CICP)
   {
      d[0] = 1; d[1] = 13; d[2] = 0; d[3] = 1;
      chunk(b, "cICP", d, 4);
   }
}

static uint8_t *raw_image(unsigned w, unsigned h, int ct, unsigned depth,
      int interlace, size_t *n)
{
   static const unsigned ax[7] = { 0, 4, 0, 2, 0, 1, 0 };
   static const unsigned ay[7] = { 0, 0, 4, 0, 2, 0, 1 };
   static const unsigned sx[7] = { 8, 8, 4, 4, 2, 2, 1 };
   static const unsigned sy[7] = { 8, 8, 8, 4, 4, 2, 2 };
   unsigned ch = chans(ct), bpp = ch * depth, p, x, y, c;
   size_t   cap = (size_t)h * (2 + ((size_t)w * bpp + 7) / 8) * 2 + 64;
   uint8_t *r = (uint8_t*)calloc(1, cap), *o = r;
   for (p = interlace ? 0 : 6; p < 7; p++)
   {
      unsigned x0 = interlace ? ax[p] : 0, y0 = interlace ? ay[p] : 0;
      unsigned dx = interlace ? sx[p] : 1, dy = interlace ? sy[p] : 1;
      if (x0 >= w || y0 >= h)
         continue;
      for (y = y0; y < h; y += dy)
      {
         unsigned acc = 0, bits = 0;
         *o++ = 0;
         for (x = x0; x < w; x += dx)
            for (c = 0; c < ch; c++)
            {
               unsigned v = sample(x, y, c, depth);
               if (depth == 16)
               {
                  *o++ = (uint8_t)(v >> 8);
                  *o++ = (uint8_t)v;
               }
               else if (depth == 8)
                  *o++ = (uint8_t)v;
               else
               {
                  acc   = (acc << depth) | v;
                  bits += depth;
                  if (bits == 8)
                  {
                     *o++ = (uint8_t)acc;
                     acc  = bits = 0;
                  }
               }
            }
         if (bits)
            *o++ = (uint8_t)(acc << (8 - bits));
      }
   }
   *n = (size_t)(o - r);
   return r;
}

static uint8_t *make_png(unsigned w, unsigned h, int ct, unsigned depth,
      int interlace, const struct tags *t, size_t *len)
{
   static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
   struct buf b;
   uint8_t    ihdr[13], *raw;
   size_t     nraw;
   memset(&b, 0, sizeof(b));
   put(&b, sig, 8);
   be32(ihdr, w);
   be32(ihdr + 4, h);
   ihdr[8]  = (uint8_t)depth;
   ihdr[9]  = (uint8_t)ct;
   ihdr[10] = 0;
   ihdr[11] = 0;
   ihdr[12] = (uint8_t)interlace;
   chunk(&b, "IHDR", ihdr, 13);
   if (t)
      tags_out(&b, t);
   if (ct == 3)
   {
      uint8_t  pal[3 * 256];
      unsigned i;
      for (i = 0; i < 256; i++)
      {
         pal[3 * i]     = (uint8_t)(i * 29);
         pal[3 * i + 1] = (uint8_t)(i * 83 + 7);
         pal[3 * i + 2] = (uint8_t)(255 - i);
      }
      chunk(&b, "PLTE", pal, (size_t)3 << depth);
   }
   raw = raw_image(w, h, ct, depth, interlace, &nraw);
   zchunk(&b, "IDAT", NULL, 0, raw, nraw);
   free(raw);
   chunk(&b, "IEND", NULL, 0);
   *len = b.n;
   return b.p;
}

static bool raw_colour;

/* Decoded through the facade's order; @step > 0 raises the frontier
 * that many bytes at a time */
static uint32_t *decode_batch(uint8_t *png, size_t len, bool rgba, int want10,
      size_t step, unsigned *w, unsigned *h, struct rpng_pool *pool)
{
   rpng_t  *r     = pool ? rpng_alloc_pooled(pool) : rpng_alloc();
   void    *out   = NULL;
   size_t   avail = step ? step : len;
   int      ret   = IMAGE_PROCESS_NEXT, guard = 0;
   rpng_set_buf_ptr(r, png, len);
   if (step)
      rpng_set_avail(r, avail);
   if (want10)
      rpng_set_want_10bit(r, 1);
   rpng_set_raw_colour(r, raw_colour);
   if (!rpng_start(r))
   {
      rpng_free(r);
      return NULL;
   }
   for (;;)
   {
      if (rpng_iterate_image(r))
         continue;
      if (rpng_need_more(r) && avail < len)
      {
         avail = avail + step < len ? avail + step : len;
         rpng_set_avail(r, avail);
         continue;
      }
      break;
   }
   if (rpng_is_valid(r))
      while (     (ret = rpng_process_image(r, &out, len, w, h, rgba))
               == IMAGE_PROCESS_NEXT && ++guard < 1000000)
         ;
   rpng_free(r);
   if (ret != IMAGE_PROCESS_END)
   {
      free(out);
      return NULL;
   }
   return (uint32_t*)out;
}

static uint32_t *decode(uint8_t *png, size_t len, bool rgba, int want10,
      size_t step, unsigned *w, unsigned *h)
{
   return decode_batch(png, len, rgba, want10, step, w, h, NULL);
}

struct seen { uint32_t *img; unsigned w, h, told; };

static bool seen_size(void *u, unsigned w, unsigned h)
{
   struct seen *s = (struct seen*)u;
   s->w   = w;
   s->h   = h;
   s->img = (uint32_t*)calloc((size_t)w * h, 4);
   return s->img != NULL;
}

static void seen_done(void *u, unsigned y, const uint8_t *px)
{
   struct seen *s = (struct seen*)u;
   if (y < s->h)
   {
      /* Rows are bytes, an image is words */
      uint32_t *row = s->img + (size_t)y * s->w;
      unsigned  x;
      for (x = 0; x < s->w; x++, px += 4)
         row[x] = (uint32_t)px[0]         | ((uint32_t)px[1] <<  8)
                | ((uint32_t)px[2] << 16) | ((uint32_t)px[3] << 24);
      s->told++;
   }
}

static uint32_t *decode_rows(uint8_t *png, size_t len, unsigned *told)
{
   struct rpng_out_rows rows;
   struct seen s;
   rpng_t *r  = rpng_alloc();
   void   *out = NULL;
   unsigned w, h;
   memset(&s, 0, sizeof(s));
   rows.size = seen_size;
   rows.done = seen_done;
   rows.user = &s;
   rpng_set_buf_ptr(r, png, len);
   rpng_set_rows(r, &rows);
   rpng_start(r);
   while (rpng_iterate_image(r))
      ;
   while (rpng_process_image(r, &out, len, &w, &h, true)
         == IMAGE_PROCESS_NEXT)
      ;
   rpng_free(r);
   free(out);
   *told = s.told;
   return s.img;
}

/* @want, decoded untagged, through @cms (none: as it is) */
static bool same_as(const uint32_t *got, uint32_t *plain, size_t n,
      const image_cms_t *cms, bool rgba)
{
   if (!got || !plain)
      return false;
   if (cms)
      image_cms_row(cms, plain, n, rgba);
   return !memcmp(got, plain, n * 4);
}

static void test_png(void)
{
   struct rpng_pool pool = {0};
   struct tags t;
   unsigned    w = 37, h = 23, ww, hh, told = 0;
   size_t      len, plen, n = (size_t)37 * 23;
   uint8_t    *png, *plain_png;
   uint32_t   *got, *plain;
   image_cms_t *p3 = cms_of(icc_p3, sizeof(icc_p3), IMAGE_CMS_10BIT);
   static const int cts[5] = { 2, 6, 0, 4, 3 };
   int i, k;

   /* Untagged-alike: no pixel may change */
   {
      static const unsigned which[4] = { C_SRGB, C_CICP | C_ICCP,
         C_GAMA, C_SRGB | C_ICCP };
      static const char *name[4] = { "sRGB", "cICP over iCCP",
         "gAMA 45455", "sRGB over iCCP" };
      plain_png = make_png(w, h, 2, 8, 0, NULL, &plen);
      plain     = decode(plain_png, plen, true, 0, 0, &ww, &hh);
      for (k = 0; k < 4; k++)
      {
         char what[96];
         memset(&t, 0, sizeof(t));
         t.which   = which[k];
         t.gama    = 45455;
         t.icc     = icc_p3;
         t.icc_len = sizeof(icc_p3);
         png = make_png(w, h, 2, 8, 0, &t, &len);
         got = decode(png, len, true, 0, 0, &ww, &hh);
         snprintf(what, sizeof(what), "PNG %s: bit-identical to untagged",
               name[k]);
         CHECK(got && plain && !memcmp(got, plain, n * 4), what);
         free(got);
         free(png);
      }
      free(plain);
      free(plain_png);
   }

   /* Abandon a decode with an active inflater, then reuse the same
    * pool for the colour-managed images below. */
   {
      rpng_t *r = rpng_alloc_pooled(&pool);
      void *out = NULL;
      png = make_png(w, h, 2, 8, 0, NULL, &len);
      if (r && png && rpng_set_buf_ptr(r, png, len) && rpng_start(r))
         while (rpng_iterate_image(r))
            ;
      CHECK(r && rpng_is_valid(r)
            && rpng_process_image(r, &out, len, &ww, &hh, false) == IMAGE_PROCESS_NEXT,
            "abandon a pooled PNG after process initialization");
      rpng_free(r);
      free(out);
      free(png);
   }

   /* iCCP P3 over each colour type and both orders; the palette one
    * is converted on its palette, the rest by rows */
   for (i = 0; i < 5; i++)
      for (k = 0; k < 2; k++)
      {
         bool rgba = k == 0;
         char what[128];
         memset(&t, 0, sizeof(t));
         t.which   = C_ICCP;
         t.icc     = (cts[i] & 2) ? icc_p3 : icc_gray;
         t.icc_len = (cts[i] & 2) ? sizeof(icc_p3) : sizeof(icc_gray);
         png       = make_png(w, h, cts[i], 8, 0, &t, &len);
         plain_png = make_png(w, h, cts[i], 8, 0, NULL, &plen);
         got       = decode(png, len, rgba, 0, 0, &ww, &hh);
         plain     = decode(plain_png, plen, rgba, 0, 0, &ww, &hh);
         {
            image_cms_t *c = cms_of(t.icc, t.icc_len, 0);
            snprintf(what, sizeof(what),
                  "PNG colour type %d iCCP (%s): rows through the profile",
                  cts[i], rgba ? "RGBA" : "ARGB");
            CHECK(same_as(got, plain, n, c, rgba), what);
            free(got);
            got = decode_batch(png, len, rgba, 0, 0, &ww, &hh, &pool);
            /* same_as already converted the reference pixels in place. */
            CHECK(same_as(got, plain, n, NULL, rgba), "pooled ICC and scanline scratch");
            image_cms_free(c);
         }
         free(got);
         free(plain);
         free(png);
         free(plain_png);
      }
   rpng_pool_release(&pool);

   /* As stored, on request: no colour type or depth is converted */
   for (i = 0; i < 5; i++)
      for (k = 0; k < 4; k++)
      {
         static const uint32_t p3_chrm[8] = { 31270, 32900, 68000, 32000,
            26500, 69000, 15000, 6000 };
         unsigned depth = (k & 2) && cts[i] != 3 ? 16 : 8;
         char what[96];
         memset(&t, 0, sizeof(t));
         t.which   = (k & 1) ? (C_GAMA | C_CHRM) : C_ICCP;
         t.gama    = 100000;
         memcpy(t.chrm, p3_chrm, sizeof(p3_chrm));
         t.icc     = (cts[i] & 2) ? icc_p3 : icc_gray;
         t.icc_len = (cts[i] & 2) ? sizeof(icc_p3) : sizeof(icc_gray);
         png       = make_png(w, h, cts[i], depth, 0, &t, &len);
         plain_png = make_png(w, h, cts[i], depth, 0, NULL, &plen);
         plain     = decode(plain_png, plen, true, 0, 0, &ww, &hh);
         raw_colour = true;
         got       = decode(png, len, true, 0, 0, &ww, &hh);
         raw_colour = false;
         snprintf(what, sizeof(what), "PNG colour type %d, %u bits, %s: as stored",
               cts[i], depth, (k & 1) ? "gAMA + cHRM" : "iCCP");
         CHECK(same_as(got, plain, n, NULL, true), what);
         free(got);
         free(plain);
         free(png);
         free(plain_png);
      }

   /* A profile of the other kind is not used */
   memset(&t, 0, sizeof(t));
   t.which = C_ICCP; t.icc = icc_p3; t.icc_len = sizeof(icc_p3);
   png       = make_png(w, h, 0, 8, 0, &t, &len);
   plain_png = make_png(w, h, 0, 8, 0, NULL, &plen);
   got       = decode(png, len, true, 0, 0, &ww, &hh);
   plain     = decode(plain_png, plen, true, 0, 0, &ww, &hh);
   CHECK(same_as(got, plain, n, NULL, true),
         "PNG grey with an RGB profile: left as it is");
   free(got); free(plain); free(png); free(plain_png);

   /* gAMA + cHRM (P3's chromaticities, linear light) */
   {
      static const uint32_t chrm[8] = { 31270, 32900, 68000, 32000,
         26500, 69000, 15000, 6000 };
      static const double xy[8] = { 0.3127, 0.3290, 0.68, 0.32, 0.265,
         0.69, 0.15, 0.06 };
      struct image_cms_space s;
      image_cms_t *c;
      memset(&t, 0, sizeof(t));
      t.which = C_GAMA | C_CHRM;
      t.gama  = 100000;
      memcpy(t.chrm, chrm, sizeof(chrm));
      png       = make_png(w, h, 2, 8, 0, &t, &len);
      plain_png = make_png(w, h, 2, 8, 0, NULL, &plen);
      got       = decode(png, len, false, 0, 0, &ww, &hh);
      plain     = decode(plain_png, plen, false, 0, 0, &ww, &hh);
      image_cms_space_srgb(&s);
      image_cms_space_set_primaries(&s, xy);
      image_cms_space_set_gamma(&s, 1.0);
      c = image_cms_new(&s, 0);
      CHECK(c && same_as(got, plain, n, c, false),
            "PNG gAMA 1.0 + cHRM P3: rows through the space");
      image_cms_free(c);
      free(got); free(plain); free(png); free(plain_png);
   }

   /* 16-bit to 10-bit output, and to 8-bit */
   memset(&t, 0, sizeof(t));
   t.which = C_ICCP; t.icc = icc_p3; t.icc_len = sizeof(icc_p3);
   png       = make_png(w, h, 2, 16, 0, &t, &len);
   plain_png = make_png(w, h, 2, 16, 0, NULL, &plen);
   got       = decode(png, len, true, 1, 0, &ww, &hh);
   plain     = decode(plain_png, plen, true, 1, 0, &ww, &hh);
   if (got && plain && p3)
      image_cms_row_2101010(p3, plain, n);
   CHECK(got && plain && !memcmp(got, plain, n * 4),
         "PNG 16-bit iCCP as 10-bit: through the 10-bit tables");
   free(got); free(plain);
   got   = decode(png, len, true, 0, 0, &ww, &hh);
   plain = decode(plain_png, plen, true, 0, 0, &ww, &hh);
   CHECK(same_as(got, plain, n, p3, true),
         "PNG 16-bit iCCP as 8-bit: rows through the profile");
   free(got); free(plain); free(png); free(plain_png);

   /* Adam7, a growing frontier and rows all land on the same pixels */
   for (i = 0; i < 2; i++)
   {
      int ct = i ? 6 : 2;
      char what[128];
      uint32_t *ref, *ia, *fr, *rows;
      png = make_png(w, h, ct, 8, 0, &t, &len);
      ref = decode(png, len, true, 0, 0, &ww, &hh);
      fr  = decode(png, len, true, 0, 7, &ww, &hh);
      rows = decode_rows(png, len, &told);
      free(png);
      png = make_png(w, h, ct, 8, 1, &t, &len);
      ia  = decode(png, len, true, 0, 0, &ww, &hh);
      snprintf(what, sizeof(what), "PNG type %d iCCP: Adam7, 7-byte frontier, "
            "rows all equal the whole decode", ct);
      CHECK(ref && ia && fr && rows && told == h
            && !memcmp(ref, ia, n * 4) && !memcmp(ref, fr, n * 4)
            && !memcmp(ref, rows, n * 4), what);
      free(rows);
      free(png);
      free(ref); free(ia); free(fr);
      png = make_png(w, h, ct, 8, 1, &t, &len);
      rows = decode_rows(png, len, &told);
      ref  = decode(png, len, true, 0, 0, &ww, &hh);
      snprintf(what, sizeof(what), "PNG type %d iCCP Adam7: rows equal the "
            "whole decode", ct);
      CHECK(ref && rows && told == h && !memcmp(ref, rows, n * 4), what);
      free(rows); free(ref); free(png);
   }

   /* The pins again, through a whole PNG */
   {
      uint8_t  raw[1 + 12 * 3];
      struct buf b;
      static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
      uint8_t  ihdr[13];
      int      worst = 0, c;
      memset(&b, 0, sizeof(b));
      put(&b, sig, 8);
      be32(ihdr, 12); be32(ihdr + 4, 1);
      ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
      chunk(&b, "IHDR", ihdr, 13);
      tags_out(&b, &t);
      raw[0] = 0;
      for (i = 0; i < 12; i++)
         for (c = 0; c < 3; c++)
            raw[1 + i * 3 + c] = (uint8_t)pin_p3[i][c];
      zchunk(&b, "IDAT", NULL, 0, raw, sizeof(raw));
      chunk(&b, "IEND", NULL, 0);
      got = decode(b.p, b.n, true, 0, 0, &ww, &hh);
      for (i = 0; got && i < 12; i++)
         for (c = 0; c < 3; c++)
         {
            int d = (int)((got[i] >> (8 * c)) & 0xFF) - pin_p3[i][3 + c];
            if (d < 0) d = -d;
            if (d > worst) worst = d;
         }
      CHECK(got && worst <= 1, "PNG iCCP P3: within 1 of LittleCMS");
      free(got);
      free(b.p);
   }
   image_cms_free(p3);
}

/* Two full-canvas frames, iCCP before them: each frame through the
 * profile the file names */
static void test_apng(void)
{
   static const uint8_t sig[8] = { 137, 'P', 'N', 'G', 13, 10, 26, 10 };
   unsigned w = 19, h = 11, f, x, y;
   struct buf b;
   struct tags t;
   uint8_t  d[26], *raw[2];
   size_t   nraw[2];
   image_cms_t *p3 = cms_of(icc_p3, sizeof(icc_p3), 0);
   rpng_apng_stream_t *s;
   int ok = 1;

   memset(&b, 0, sizeof(b));
   memset(&t, 0, sizeof(t));
   t.which = C_ICCP; t.icc = icc_p3; t.icc_len = sizeof(icc_p3);
   put(&b, sig, 8);
   be32(d, w); be32(d + 4, h);
   d[8] = 8; d[9] = 6; d[10] = d[11] = d[12] = 0;
   chunk(&b, "IHDR", d, 13);
   be32(d, 2); be32(d + 4, 0);
   chunk(&b, "acTL", d, 8);
   tags_out(&b, &t);
   for (f = 0; f < 2; f++)
   {
      uint8_t *r = (uint8_t*)malloc((size_t)h * (1 + w * 4)), *o = r;
      for (y = 0; y < h; y++)
      {
         *o++ = 0;
         for (x = 0; x < w; x++)
         {
            *o++ = (uint8_t)(x * 13 + f * 90);
            *o++ = (uint8_t)(y * 23 + f * 40);
            *o++ = (uint8_t)(x * y + f * 7);
            *o++ = 255;
         }
      }
      raw[f]  = r;
      nraw[f] = (size_t)(o - r);
   }
   be32(d, 0); be32(d + 4, w); be32(d + 8, h); be32(d + 12, 0);
   be32(d + 16, 0); d[20] = 0; d[21] = 1; d[22] = 0; d[23] = 10;
   d[24] = 0; d[25] = 0;
   chunk(&b, "fcTL", d, 26);
   zchunk(&b, "IDAT", NULL, 0, raw[0], nraw[0]);
   be32(d, 1);
   chunk(&b, "fcTL", d, 26);
   {
      uint8_t seq[4];
      be32(seq, 2);
      zchunk(&b, "fdAT", seq, 4, raw[1], nraw[1]);
   }
   chunk(&b, "IEND", NULL, 0);

   s = rpng_apng_stream_open(b.p, b.n);
   for (f = 0; s && f < 2; f++)
   {
      int dur = 0;
      const uint32_t *px = rpng_apng_stream_next(s, &dur);
      if (!px)
      {
         ok = 0;
         break;
      }
      for (y = 0; y < h; y++)
         for (x = 0; x < w; x++)
         {
            const uint8_t *q = raw[f] + (size_t)y * (1 + w * 4) + 1 + x * 4;
            uint32_t want;
            image_cms_row_rgba8(p3, &want, q, 1);
            if (px[(size_t)y * w + x] != want)
               ok = 0;
         }
   }
   CHECK(s && ok && p3, "APNG frames: through the file's profile, made once");
   rpng_apng_stream_close(s);
   image_cms_free(p3);
   free(raw[0]);
   free(raw[1]);
   free(b.p);
}

/* ---- JPEG: APP2 profiles ----------------------------------------- */

enum { J_FACADE = 0, J_PROCESS, J_FRONTIER, J_ROWS, J_LENT, J_WAYS };
static const char *const jway[J_WAYS] = {
   "start/iterate/process", "process alone", "7-byte frontier",
   "rjpeg_set_rows", "rjpeg_decode_rows into lent rows" };

struct jseen { uint8_t *img; unsigned w, h, told; };

static bool jseen_size(void *u, unsigned w, unsigned h)
{
   struct jseen *s = (struct jseen*)u;
   s->w   = w;
   s->h   = h;
   s->img = (uint8_t*)calloc((size_t)w * h, 4);
   return s->img != NULL;
}

static uint8_t *jseen_row(void *u, unsigned y)
{
   struct jseen *s = (struct jseen*)u;
   return s->img + (size_t)y * s->w * 4;
}

static void jseen_done(void *u, unsigned y, const uint8_t *px)
{
   struct jseen *s = (struct jseen*)u;
   if (y < s->h)
   {
      if (px != s->img + (size_t)y * s->w * 4)
         memcpy(s->img + (size_t)y * s->w * 4, px, (size_t)s->w * 4);
      s->told++;
   }
}

/* @jpg decoded one way, as R,G,B,A or B,G,R,A bytes */
static uint8_t *jdecode(const uint8_t *jpg, size_t len, int way, bool rgba,
      unsigned *w, unsigned *h)
{
   rjpeg_t *r    = rjpeg_alloc();
   void    *out  = NULL;
   int      ret  = IMAGE_PROCESS_NEXT, guard = 0;
   size_t   avail = 7;
   struct rjpeg_rows rows;
   struct jseen      seen;
   uint8_t *copy = (uint8_t*)malloc(len);

   memcpy(copy, jpg, len);
   memset(&seen, 0, sizeof(seen));
   rows.size = jseen_size;
   rows.row  = (way == J_LENT) ? jseen_row : NULL;
   rows.done = jseen_done;
   rows.user = &seen;

   if (way == J_LENT)
   {
      bool ok = rjpeg_decode_rows(r, copy, len, rgba, &rows, w, h);
      rjpeg_free(r);
      free(copy);
      if (!ok || seen.told != *h)
      {
         free(seen.img);
         return NULL;
      }
      return seen.img;
   }

   rjpeg_set_buf_ptr(r, copy, len);
   /* Started once its header is here, as image_loader does */
   while (way == J_FRONTIER && avail < len && !rjpeg_header_ready(copy, avail))
      avail = avail + 7 < len ? avail + 7 : len;
   if (way == J_FRONTIER)
      rjpeg_set_avail(r, avail);
   if (way == J_ROWS)
      rjpeg_set_rows(r, &rows);
   rjpeg_set_out_rgba(r, rgba);
   if (way != J_PROCESS)
   {
      if (!rjpeg_start(r))
         ret = IMAGE_PROCESS_ERROR;
      while (ret != IMAGE_PROCESS_ERROR && ++guard < 1000000)
      {
         if (rjpeg_iterate_image(r))
            continue;
         if (way == J_FRONTIER && rjpeg_need_more(r) && avail < len)
         {
            avail = avail + 7 < len ? avail + 7 : len;
            rjpeg_set_avail(r, avail);
            continue;
         }
         break;
      }
   }
   while (ret != IMAGE_PROCESS_ERROR && ++guard < 2000000)
   {
      ret = rjpeg_process_image(r, &out, len, w, h, rgba);
      if (ret == IMAGE_PROCESS_WAIT && way == J_FRONTIER && avail < len)
      {
         avail = avail + 7 < len ? avail + 7 : len;
         rjpeg_set_avail(r, avail);
      }
      else if (ret != IMAGE_PROCESS_NEXT)
         break;
   }
   rjpeg_free(r);
   free(copy);
   if (ret != IMAGE_PROCESS_END)
   {
      free(out);
      free(seen.img);
      return NULL;
   }
   if (way == J_ROWS)
   {
      free(out);
      if (seen.told != *h)
      {
         free(seen.img);
         return NULL;
      }
      return seen.img;
   }
#ifdef MSB_FIRST
   {
      /* An image is words */
      uint32_t *px = (uint32_t*)out;
      size_t    i;
      for (i = 0; i < (size_t)*w * *h; i++)
      {
         uint32_t v = px[i];
         px[i] = (v >> 24) | ((v >> 8) & 0xFF00u)
               | ((v << 8) & 0xFF0000u) | (v << 24);
      }
   }
#endif
   return (uint8_t*)out;
}

/* @tagged decodes as @plain put through @icc (none: unchanged), every
 * way and in both byte orders */
static void jpeg_case(const char *name, const uint8_t *tagged, size_t tlen,
      const uint8_t *plain, size_t plen, const uint8_t *icc, size_t icc_len)
{
   image_cms_t *cms = icc ? cms_of(icc, icc_len, 0) : NULL;
   int way, k;
   for (way = 0; way < J_WAYS; way++)
      for (k = 0; k < 2; k++)
      {
         bool     rgba = k == 0;
         unsigned w = 0, h = 0, pw = 0, ph = 0;
         uint8_t *got = jdecode(tagged, tlen, way, rgba, &w, &h);
         uint8_t *ref = jdecode(plain, plen, way, rgba, &pw, &ph);
         char     what[192];
         bool     ok  = got && ref && w == pw && h == ph
                     && (!icc || cms);
         if (ok && cms)
            image_cms_row_bytes(cms, ref, (size_t)w * h, rgba);
         ok = ok && !memcmp(got, ref, (size_t)w * h * 4);
         snprintf(what, sizeof(what), "%s, %s (%s)", name, jway[way],
               rgba ? "RGBA" : "BGRA");
         CHECK(ok, what);
         free(got);
         free(ref);
      }
   image_cms_free(cms);
}

static void test_jpeg(void)
{
   jpeg_case("JPEG P3 profile", jpg_rgb_p3, sizeof(jpg_rgb_p3),
         jpg_rgb, sizeof(jpg_rgb), icc_p3, sizeof(icc_p3));
   jpeg_case("JPEG P3 profile in three chunks out of order",
         jpg_rgb_p3_split, sizeof(jpg_rgb_p3_split),
         jpg_rgb, sizeof(jpg_rgb), icc_p3, sizeof(icc_p3));
   jpeg_case("Progressive JPEG P3 profile", jpg_prog_p3, sizeof(jpg_prog_p3),
         jpg_prog, sizeof(jpg_prog), icc_p3, sizeof(icc_p3));
   jpeg_case("Grey JPEG grey profile", jpg_gray_g16, sizeof(jpg_gray_g16),
         jpg_gray, sizeof(jpg_gray), icc_gray, sizeof(icc_gray));
   jpeg_case("Grey JPEG with an RGB profile: left as it is", jpg_gray_p3,
         sizeof(jpg_gray_p3), jpg_gray, sizeof(jpg_gray), NULL, 0);
}

/* ---- WebP: ICCP -------------------------------------------------- */

struct wseen { uint32_t *img; unsigned w, h, told; };

static bool wseen_size(void *u, unsigned w, unsigned h)
{
   struct wseen *s = (struct wseen*)u;
   s->w   = w;
   s->h   = h;
   s->img = (uint32_t*)calloc((size_t)w * h, 4);
   return s->img != NULL;
}

static void wseen_done(void *u, unsigned y, const uint8_t *px)
{
   struct wseen *s = (struct wseen*)u;
   if (y < s->h)
   {
      memcpy(s->img + (size_t)y * s->w, px, (size_t)s->w * 4);
      s->told++;
   }
}

/* A still, whole (@rows 0) or as rows */
static uint32_t *wdecode(const uint8_t *webp, size_t len, int rows_way,
      bool rgba, unsigned *w, unsigned *h)
{
   rwebp_t *r   = rwebp_alloc();
   void    *out = NULL;
   int      ret, guard = 0;
   uint8_t *copy = (uint8_t*)malloc(len);
   struct rwebp_rows rows;
   struct wseen      seen;
   memcpy(copy, webp, len);
   memset(&seen, 0, sizeof(seen));
   rows.size = wseen_size;
   rows.done = wseen_done;
   rows.user = &seen;
   rwebp_set_buf_ptr(r, copy, len);
   rwebp_set_raw_colour(r, raw_colour);
   if (rows_way)
      rwebp_set_rows(r, &rows);
   while (     (ret = rwebp_process_image(r, &out, len, w, h, rgba))
            == IMAGE_PROCESS_NEXT && ++guard < 1000000)
      ;
   rwebp_free(r);
   free(copy);
   if (ret != IMAGE_PROCESS_END)
   {
      free(out);
      free(seen.img);
      return NULL;
   }
   if (rows_way)
   {
      free(out);
      if (seen.told != *h)
      {
         free(seen.img);
         return NULL;
      }
#ifdef MSB_FIRST
      {
         size_t i;
         for (i = 0; i < (size_t)*w * *h; i++)
         {
            uint32_t v = seen.img[i];
            seen.img[i] = (v >> 24) | ((v >> 8) & 0xFF00u)
                        | ((v << 8) & 0xFF0000u) | (v << 24);
         }
      }
#endif
      return seen.img;
   }
   return (uint32_t*)out;
}

static void webp_still(const char *name, const uint8_t *tagged, size_t tlen,
      const uint8_t *plain, size_t plen, const uint8_t *icc, size_t icc_len)
{
   image_cms_t *cms = icc ? cms_of(icc, icc_len, 0) : NULL;
   int way, k;
   for (way = 0; way < 2; way++)
      for (k = 0; k < 2; k++)
      {
         bool      rgba = k == 0;
         unsigned  w = 0, h = 0, pw = 0, ph = 0;
         uint32_t *got = wdecode(tagged, tlen, way, rgba, &w, &h);
         uint32_t *ref = wdecode(plain, plen, way, rgba, &pw, &ph);
         char      what[160];
         bool      ok  = got && ref && w == pw && h == ph && (!icc || cms);
         if (ok && cms)
            image_cms_row(cms, ref, (size_t)w * h, rgba);
         ok = ok && !memcmp(got, ref, (size_t)w * h * 4);
         snprintf(what, sizeof(what), "%s, %s (%s)", name,
               way ? "rwebp_set_rows" : "whole", rgba ? "RGBA" : "ARGB");
         CHECK(ok, what);
         free(got);
         free(ref);

         /* As stored, on request */
         ref        = wdecode(plain, plen, way, rgba, &pw, &ph);
         raw_colour = true;
         got        = wdecode(tagged, tlen, way, rgba, &w, &h);
         raw_colour = false;
         snprintf(what, sizeof(what), "%s, %s (%s): as stored", name,
               way ? "rwebp_set_rows" : "whole", rgba ? "RGBA" : "ARGB");
         CHECK(got && ref && w == pw && h == ph
               && !memcmp(got, ref, (size_t)w * h * 4), what);
         free(got);
         free(ref);
      }
   image_cms_free(cms);
}

/* Every frame of an animation of opaque full frames, through the
 * stream (with @lend, into the caller's memory) and rwebp_anim_decode */
static void webp_anim(const char *name, const uint8_t *tagged, size_t tlen,
      const uint8_t *plain, size_t plen, int lend)
{
   image_cms_t *cms = cms_of(icc_p3, sizeof(icc_p3), 0);
   rwebp_anim_stream_t *a = rwebp_anim_stream_open(tagged, tlen);
   rwebp_anim_stream_t *b = rwebp_anim_stream_open(plain, plen);
   unsigned w = 0, h = 0;
   int      n = 0, f, ok = a && b && cms, lent = 0;
   uint32_t *mine = NULL;
   char     what[160];
   if (ok)
   {
      rwebp_anim_stream_get_info(a, &w, &h, &n, NULL);
      if (lend && (mine = (uint32_t*)calloc((size_t)w * h, 4)))
         rwebp_anim_stream_set_output_stride(a, mine, w);
   }
   for (f = 0; ok && f < n; f++)
   {
      int dur;
      const uint32_t *pa = rwebp_anim_stream_next(a, &dur);
      const uint32_t *pb = rwebp_anim_stream_next(b, &dur);
      uint32_t *want;
      if (!pa || !pb)
      {
         ok = 0;
         break;
      }
      lent |= pa == mine;
      want = (uint32_t*)malloc((size_t)w * h * 4);
      memcpy(want, pb, (size_t)w * h * 4);
      image_cms_row(cms, want, (size_t)w * h, true);
      if (memcmp(pa, want, (size_t)w * h * 4))
         ok = 0;
      free(want);
   }
   snprintf(what, sizeof(what), "%s: %d frames through the profile%s",
         name, n, lend ? (lent ? ", into lent memory" : ", NOT lent")
                       : "");
   CHECK(ok && n == 2 && (!lend || lent), what);
   rwebp_anim_stream_close(a);
   rwebp_anim_stream_close(b);
   free(mine);

   if (!lend)
   {
      rwebp_anim_t *da = rwebp_anim_decode(tagged, tlen);
      rwebp_anim_t *db = rwebp_anim_decode(plain, plen);
      ok = da && db && rwebp_anim_num_frames(da) == 2;
      for (f = 0; ok && f < 2; f++)
      {
         int dur;
         const uint32_t *pa = rwebp_anim_get_frame(da, f, &dur);
         const uint32_t *pb = rwebp_anim_get_frame(db, f, &dur);
         uint32_t *want = (uint32_t*)malloc((size_t)w * h * 4);
         memcpy(want, pb, (size_t)w * h * 4);
         image_cms_row(cms, want, (size_t)w * h, true);
         if (!pa || memcmp(pa, want, (size_t)w * h * 4))
            ok = 0;
         free(want);
      }
      snprintf(what, sizeof(what), "%s: rwebp_anim_decode through the "
            "profile", name);
      CHECK(ok, what);
      rwebp_anim_free(da);
      rwebp_anim_free(db);
   }
   image_cms_free(cms);
}

/* A predictor-only VP8L image. Every tile selects clamped gradient
 * prediction (mode 12), every residual is ARGB 0x00010203. Single
 * symbol trees let the same stream exercise a wrapped history ring
 * just by changing the dimensions. */
static void test_webp_predictor_rows(void)
{
   uint8_t input[] = {
      0x52, 0x49, 0x46, 0x46, 0x20, 0x00, 0x00, 0x00, 0x57, 0x45,
      0x42, 0x50, 0x56, 0x50, 0x38, 0x4c, 0x14, 0x00, 0x00, 0x00,
      0x2f, 0x1e, 0x00, 0x04, 0x00, 0x81, 0x32, 0x14, 0xa0, 0x00,
      0xfd, 0x2f, 0x00, 0x2a, 0xd0, 0x80, 0x0e, 0x14, 0xa0, 0x00
   };
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned w = 0, h = 0, rw = 0, rh = 0;
      uint32_t *whole, *rows;
      if (pass == 2)
      {
         /* 1025 x 1025, with a row crossing the 2^20-pixel boundary. */
         input[21] = 0;
         input[22] = 4;
         input[23] = 0;
         input[24] = 1;
      }
      whole = wdecode(input, sizeof(input), 0, pass == 1, &w, &h);
      rows  = wdecode(input, sizeof(input), 1, pass == 1, &rw, &rh);
      CHECK(whole && rows && w == (pass == 2 ? 1025u : 31u)
            && h == (pass == 2 ? 1025u : 17u) && rw == w && rh == h
            && !memcmp(whole, rows, (size_t)w * h * 4),
            "VP8L predictor history matches full decode");
      free(whole);
      free(rows);
   }
}

static void test_webp(void)
{
   webp_still("WebP lossy P3", webp_lossy_p3, sizeof(webp_lossy_p3),
         webp_lossy_plain_p3, sizeof(webp_lossy_plain_p3),
         icc_p3, sizeof(icc_p3));
   webp_still("WebP lossy + ALPH P3", webp_alpha_p3, sizeof(webp_alpha_p3),
         webp_alpha_plain_p3, sizeof(webp_alpha_plain_p3),
         icc_p3, sizeof(icc_p3));
   webp_still("WebP lossless P3", webp_lossless_p3, sizeof(webp_lossless_p3),
         webp_lossless_plain_p3, sizeof(webp_lossless_plain_p3),
         icc_p3, sizeof(icc_p3));
   webp_still("WebP with a grey profile: left as it is", webp_lossy_gray,
         sizeof(webp_lossy_gray), webp_lossy_plain_gray,
         sizeof(webp_lossy_plain_gray), NULL, 0);
   webp_anim("Animated lossy WebP P3", webp_anim_p3, sizeof(webp_anim_p3),
         webp_anim_plain_p3, sizeof(webp_anim_plain_p3), 0);
   webp_anim("Animated lossy WebP P3", webp_anim_p3, sizeof(webp_anim_p3),
         webp_anim_plain_p3, sizeof(webp_anim_plain_p3), 1);
   webp_anim("Animated lossless WebP P3", webp_anim_ll_p3,
         sizeof(webp_anim_ll_p3), webp_anim_ll_plain_p3,
         sizeof(webp_anim_ll_plain_p3), 0);
}

/* Each SIMD row function against the scalar formula, every length
 * 0-37 so the four-wide loop and its tail are both crossed */
/* A word's channels as R, G, B, A bytes, by value, for either layout */
static void rows_rgba8_of(uint8_t *o, const uint32_t *w, size_t n, bool rgba)
{
   size_t i;
   for (i = 0; i < n; i++, o += 4)
   {
      o[0] = (uint8_t)(w[i] >> (rgba ? 0 : 16));
      o[1] = (uint8_t)(w[i] >> 8);
      o[2] = (uint8_t)(w[i] >> (rgba ? 16 : 0));
      o[3] = (uint8_t)(w[i] >> 24);
   }
}

static uint32_t rows_swap_rb(uint32_t w)
{
   return (w & 0xFF00FF00u) | ((w >> 16) & 0xFFu) | ((w & 0xFFu) << 16);
}

static void test_rows_exact(void)
{
   /* With a matrix, and with curves only */
   image_cms_t *cms[2];
   image_cms_t *c10[2];
   uint32_t src[37], a[37], b[37], want[37];
   uint8_t  s8[37 * 4];
#ifndef MSB_FIRST
   uint8_t  by[37 * 4];
#endif
   size_t   n, i;
   int      bad = 0, k, rgba;
   struct image_cms_space sp;
   cms[0] = cms_of(icc_adobe, sizeof(icc_adobe), 0);
   /* Curves only, a different one per channel */
   image_cms_space_srgb(&sp);
   sp.has_matrix = false;
   for (k = 0; k < 3; k++)
   {
      memset(sp.curve[k].p, 0, sizeof(sp.curve[k].p));
      sp.curve[k].type = IMAGE_CMS_CURVE_PARA;
      sp.curve[k].p[0] = 1.6 + 0.3 * k;
      sp.curve[k].p[1] = 1.0;
   }
   cms[1] = image_cms_new(&sp, 0);
   c10[0] = cms_of(icc_adobe, sizeof(icc_adobe), IMAGE_CMS_10BIT);
   c10[1] = image_cms_new(&sp, IMAGE_CMS_10BIT);
   for (i = 0; i < 37; i++)
      src[i] = (uint32_t)(i * 2654435761u) ^ 0x80000000u;
   for (k = 0; k < 2; k++)
      for (rgba = 0; rgba < 2; rgba++)
         for (n = 0; cms[k] && n <= 37; n++)
         {
            /* The reference: one pixel at a time through the RGBA8
             * reader, which takes channels by value */
            rows_rgba8_of(s8, src, n, rgba != 0);
            for (i = 0; i < n; i++)
            {
               image_cms_row_rgba8(cms[k], &want[i], s8 + i * 4, 1);
               if (!rgba)
                  want[i] = rows_swap_rb(want[i]);
            }
            memcpy(a, src, n * 4);
            image_cms_row(cms[k], a, n, rgba != 0);
            if (memcmp(a, want, n * 4))
               bad |= 1 << (k * 4);
            if (rgba)
            {
               image_cms_row_rgba8(cms[k], b, s8, n);
               if (memcmp(b, want, n * 4))
                  bad |= 2 << (k * 4);
            }
#ifndef MSB_FIRST
            memcpy(by, src, n * 4);
            image_cms_row_bytes(cms[k], by, n, rgba != 0);
            if (memcmp(by, want, n * 4))
               bad |= 4 << (k * 4);
#endif
         }
   CHECK(cms[0] && cms[1] && !bad, "Row transforms, matrix and curves, "
         "both layouts, every length 0-37: equal one pixel at a time");
   bad = 0;
   for (k = 0; k < 2; k++)
      for (n = 0; c10[k] && n <= 37; n++)
      {
         for (i = 0; i < n; i++)
         {
            want[i] = src[i];
            image_cms_row_2101010(c10[k], &want[i], 1);
         }
         memcpy(a, src, n * 4);
         image_cms_row_2101010(c10[k], a, n);
         if (memcmp(a, want, n * 4))
            bad = 1;
      }
   CHECK(c10[0] && c10[1] && !bad, "10-bit rows, matrix and curves, "
         "every length 0-37: equal one pixel at a time");
   image_cms_free(cms[0]);
   image_cms_free(cms[1]);
   image_cms_free(c10[0]);
   image_cms_free(c10[1]);
}

int main(void)
{
   test_pins("Display P3 (v4 para)", icc_p3, sizeof(icc_p3), pin_p3);
   test_pins("Adobe RGB (curv gamma)", icc_adobe, sizeof(icc_adobe),
         pin_adobe);
   test_pins("sRGB primaries, gamma 1.8", icc_g18, sizeof(icc_g18), pin_g18);
   test_pins("Adobe primaries, para type 4", icc_para4, sizeof(icc_para4),
         pin_para4);
   test_identity();
   test_malformed();
   test_png();
   test_apng();
   test_jpeg();
   test_webp_predictor_rows();
   test_webp();
   test_rows_exact();

   if (failures)
   {
      printf("\n%d image_cms test(s) failed.\n", failures);
      return 1;
   }
   printf("\nAll image_cms tests passed.\n");
   return 0;
}
