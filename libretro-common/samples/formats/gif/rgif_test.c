/* rgif: GIFs written here - every colour table size, plain and
 * interlaced, a global or the image's own table, transparency, an image
 * that does not fill the screen with and without a background colour,
 * LZW tables that fill and are cleared or left full - decoded into rows
 * of any pitch in each byte order and checked pixel for pixel; files cut
 * short decoded as far as they go; broken files refused. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <formats/image.h>
#include <formats/rgif.h>

static int fails;

#define CHECK(c, what) do { if (!(c)) { printf("FAIL: %s (%s:%d)\n", what, __FILE__, __LINE__); fails++; } } while (0)

/* ---- a small GIF writer ---- */

struct out
{
   uint8_t *p;
   size_t   n, cap;
};

static void put(struct out *o, const void *d, size_t n)
{
   if (o->n + n > o->cap)
   {
      o->cap = (o->n + n) * 2 + 64;
      o->p   = (uint8_t*)realloc(o->p, o->cap);
   }
   memcpy(o->p + o->n, d, n);
   o->n += n;
}

static void put8(struct out *o, unsigned v)
{
   uint8_t b = (uint8_t)v;
   put(o, &b, 1);
}

static void put16(struct out *o, unsigned v)
{
   put8(o, v & 0xff);
   put8(o, v >> 8);
}

/* LZW, packed into sub-blocks; the code size steps as a decoder's does */
struct lzw
{
   struct out *o;
   uint8_t     block[255];
   unsigned    block_n;
   uint32_t    bits;
   unsigned    nbits;
   unsigned    min, cs, next, avail;
   int         first;
   int16_t    *dict;     /* [4096][256]: the code for a string and an index */
};

static void lzw_byte(struct lzw *z, unsigned b)
{
   z->block[z->block_n++] = (uint8_t)b;
   if (z->block_n == 255)
   {
      put8(z->o, 255);
      put(z->o, z->block, 255);
      z->block_n = 0;
   }
}

static void lzw_bits(struct lzw *z, unsigned code)
{
   z->bits  |= (uint32_t)code << z->nbits;
   z->nbits += z->cs;
   while (z->nbits >= 8)
   {
      lzw_byte(z, z->bits & 0xff);
      z->bits  >>= 8;
      z->nbits  -= 8;
   }
}

static void lzw_reset(struct lzw *z)
{
   z->cs    = z->min + 1;
   z->next  = (1u << z->min) + 2;
   z->avail = z->next;
   z->first = 1;
   memset(z->dict, 0xff, sizeof(int16_t) * 4096 * 256);
}

static void lzw_clear(struct lzw *z)
{
   lzw_bits(z, 1u << z->min);
   lzw_reset(z);
}

static void lzw_code(struct lzw *z, unsigned code)
{
   unsigned mask;
   lzw_bits(z, code);
   if (!z->first)
      z->avail++;
   z->first = 0;
   mask = (1u << z->cs) - 1;
   if ((z->avail & mask) == 0 && z->avail <= 0x0fff)
      z->cs++;
}

/* @full: 1 clears a full table, 0 goes on with it full */
static void lzw_encode(struct out *o, const uint8_t *idx, size_t n,
      unsigned min, int full)
{
   struct lzw z;
   size_t     i;
   unsigned   w;

   memset(&z, 0, sizeof(z));
   z.o    = o;
   z.min  = min;
   z.dict = (int16_t*)malloc(sizeof(int16_t) * 4096 * 256);
   put8(o, min);
   lzw_reset(&z);
   lzw_clear(&z);
   w = idx[0];
   for (i = 1; i < n; i++)
   {
      unsigned k = idx[i];
      int16_t  c = z.dict[w * 256 + k];
      if (c >= 0)
      {
         w = (unsigned)c;
         continue;
      }
      lzw_code(&z, w);
      if (z.next < 4096)
      {
         z.dict[w * 256 + k] = (int16_t)z.next++;
         if (z.next == 4096 && full)
            lzw_clear(&z);
      }
      w = k;
   }
   lzw_code(&z, w);
   lzw_bits(&z, (1u << min) + 1);
   if (z.nbits)
      lzw_byte(&z, z.bits & 0xff);
   if (z.block_n)
   {
      put8(o, z.block_n);
      put(o, z.block, z.block_n);
   }
   put8(o, 0);
   free(z.dict);
}

struct gif_desc
{
   unsigned w, h;                  /* the screen */
   unsigned x, y, iw, ih;          /* the image */
   unsigned bits;                  /* colour table: 2 << (bits - 1) entries */
   int      local;                 /* the image's own table, no global one */
   int      bgindex;
   int      transparent;           /* -1: none */
   int      interlace;
   int      full_clear;
   const uint8_t *idx;             /* iw x ih indices */
};

static void table(uint8_t *pal, unsigned n, unsigned seed)
{
   unsigned i;
   for (i = 0; i < n * 3; i++)
      pal[i] = (uint8_t)(i * 37 + seed * 11 + 5);
}

static void write_gif(struct out *o, const struct gif_desc *d)
{
   unsigned n = 2u << (d->bits - 1);
   uint8_t  pal[768];
   uint8_t *order = (uint8_t*)malloc((size_t)d->iw * d->ih + 1);
   size_t   k = 0;

   put(o, "GIF89a", 6);
   put16(o, d->w);
   put16(o, d->h);
   put8(o, d->local ? 0 : 0x80 | (d->bits - 1));
   put8(o, d->bgindex);
   put8(o, 0);
   if (!d->local)
   {
      table(pal, n, 1);
      put(o, pal, n * 3);
   }
   put(o, "\x21\xfe\x03" "abc" "\0", 7); /* a comment */
   if (d->transparent >= 0)
   {
      put(o, "\x21\xf9\x04\x01\x00\x00", 6);
      put8(o, d->transparent);
      put8(o, 0);
   }
   put8(o, 0x2c);
   put16(o, d->x);
   put16(o, d->y);
   put16(o, d->iw);
   put16(o, d->ih);
   put8(o, (d->local ? 0x80 | (d->bits - 1) : 0) | (d->interlace ? 0x40 : 0));
   if (d->local)
   {
      table(pal, n, 2);
      put(o, pal, n * 3);
   }
   /* the rows in the order they are stored */
   if (d->interlace)
   {
      static const unsigned start[4] = { 0, 4, 2, 1 }, step[4] = { 8, 8, 4, 2 };
      unsigned p, y;
      for (p = 0; p < 4; p++)
         for (y = start[p]; y < d->ih; y += step[p])
         {
            memcpy(order + k, d->idx + (size_t)y * d->iw, d->iw);
            k += d->iw;
         }
   }
   else
   {
      memcpy(order, d->idx, (size_t)d->iw * d->ih);
      k = (size_t)d->iw * d->ih;
   }
   lzw_encode(o, order, k ? k : 1, d->bits < 2 ? 2 : d->bits, d->full_clear);
   put8(o, 0x3b);
   free(order);
}

/* what the screen should hold, RGBA */
static void expect(const struct gif_desc *d, uint8_t *e)
{
   unsigned n = 2u << (d->bits - 1);
   uint8_t  gpal[768], lpal[768];
   const uint8_t *pal;
   unsigned x, y;

   memset(gpal, 0, sizeof(gpal));
   if (!d->local)
      table(gpal, n, 1);
   table(lpal, n, 2);
   pal = d->local ? lpal : gpal;
   for (y = 0; y < d->h; y++)
      for (x = 0; x < d->w; x++)
      {
         uint8_t *p = e + ((size_t)y * d->w + x) * 4;
         if (d->bgindex > 0)
         {
            p[0] = gpal[d->bgindex * 3];
            p[1] = gpal[d->bgindex * 3 + 1];
            p[2] = gpal[d->bgindex * 3 + 2];
            p[3] = 255;
         }
         else
            memset(p, 0, 4);
      }
   for (y = 0; y < d->ih; y++)
      for (x = 0; x < d->iw; x++)
      {
         unsigned i = d->idx[(size_t)y * d->iw + x];
         uint8_t *p = e + ((size_t)(d->y + y) * d->w + d->x + x) * 4;
         if ((int)i == d->transparent || i >= n)
            memset(p, 0, 4);
         else
         {
            p[0] = pal[i * 3];
            p[1] = pal[i * 3 + 1];
            p[2] = pal[i * 3 + 2];
            p[3] = 255;
         }
      }
}

static void check_gif(rgif_t *g, const struct gif_desc *d, const char *what)
{
   static const unsigned orders[3] = { RGIF_RGBA, RGIF_ARGB, RGIF_BGRA };
   struct out o;
   size_t     stride = (size_t)d->w * 4 + 12;
   uint8_t   *e      = (uint8_t*)malloc((size_t)d->w * d->h * 4 + 4);
   uint8_t   *got    = (uint8_t*)malloc(stride * d->h + 4);
   unsigned   w, h, k;

   memset(&o, 0, sizeof(o));
   write_gif(&o, d);
   expect(d, e);
   CHECK(rgif_size(o.p, o.n, &w, &h) && w == d->w && h == d->h, what);
   for (k = 0; k < 3; k++)
   {
      unsigned y, x;
      int      ok = 1;
      memset(got, 0xa5, stride * d->h + 4);
      CHECK(rgif_decode(g, o.p, o.n, got, stride, orders[k]), what);
      for (y = 0; y < d->h; y++)
      {
         const uint8_t *row = got + y * stride;
         for (x = 0; x < d->w; x++)
         {
            const uint8_t *s = e + ((size_t)y * d->w + x) * 4;
            const uint8_t *p = row + x * 4;
            uint8_t want[4];
            if (orders[k] == RGIF_ARGB)
            {
               want[0] = s[3]; want[1] = s[0]; want[2] = s[1]; want[3] = s[2];
            }
            else if (orders[k] == RGIF_BGRA)
            {
               want[0] = s[2]; want[1] = s[1]; want[2] = s[0]; want[3] = s[3];
            }
            else
               memcpy(want, s, 4);
            if (memcmp(p, want, 4))
               ok = 0;
         }
         /* the pitch's padding is the caller's */
         for (x = d->w * 4; x < stride; x++)
            if (row[x] != 0xa5)
               ok = 0;
      }
      CHECK(ok, what);
   }

   /* Poison each discarded prefix, including partial codes and the
    * boundaries where the dictionary grows or resets. */
   {
      uint8_t *bytes = (uint8_t*)calloc(o.n, 1);
      void *pixels = NULL;
      size_t at = 0, released = 0;
      int rc = IMAGE_PROCESS_WAIT;
      uint32_t one = 1;
      rgif_set_buf_ptr(g, bytes, o.n);
      while (at < o.n && rc == IMAGE_PROCESS_WAIT)
      {
         size_t n = o.n - at, off;
         if (n > 37) n = 37;
         memcpy(bytes + at, o.p + at, n);
         at += n;
         rgif_set_avail(g, at);
         rc = rgif_process_image(g, &pixels, o.n, &w, &h, true);
         if (rc != IMAGE_PROCESS_WAIT) break;
         off = rgif_consumed(g);
         CHECK(off >= released && off <= at && !pixels, what);
         if (off < released || off > at) break;
         memset(bytes + released, 0xa5, off - released);
         released = off;
      }
      CHECK(rc == IMAGE_PROCESS_END && pixels && w == d->w && h == d->h, what);
      if (pixels && *(uint8_t*)&one)
         CHECK(!memcmp(pixels, e, (size_t)d->w * d->h * 4), what);
      free(pixels);
      free(bytes);
   }

   /* cut short: what came before the cut, without reading past it */
   if (o.n > 40)
   {
      uint8_t *cut = (uint8_t*)malloc(o.n / 2);
      memcpy(cut, o.p, o.n / 2);
      rgif_decode(g, cut, o.n / 2, got, stride, RGIF_RGBA);
      free(cut);
   }

   free(o.p);
   free(e);
   free(got);
}

static uint8_t *noise(unsigned n, unsigned colours, unsigned seed, int smooth)
{
   uint8_t *p = (uint8_t*)malloc(n + 1);
   uint32_t x = seed * 2654435761u + 1;
   unsigned i;
   for (i = 0; i < n; i++)
   {
      x = x * 1103515245u + 12345u;
      /* runs, so the table grows with long strings too */
      p[i] = (uint8_t)(smooth && i && (x >> 28) < 12 ? p[i - 1]
            : (x >> 16) % colours);
   }
   return p;
}

static void broken(rgif_t *g)
{
   static const uint8_t pal[6] = { 0, 0, 0, 255, 255, 255 };
   static const uint8_t lzw[] = { 2, 2, 0x44, 0x0a, 0 };
   uint8_t    px[64];
   struct out o;
   unsigned   w, h;

   /* a 2x1 screen, one image: index 0 then 1 */
   memset(&o, 0, sizeof(o));
   put(&o, "GIF87a\x02\x00\x01\x00\x80\x00\x00", 13);
   put(&o, pal, 6);
   put(&o, "\x2c\0\0\0\0\x02\0\x01\0\0", 10);
   put(&o, lzw, sizeof(lzw));
   put8(&o, 0x3b);
   CHECK(rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA), "a hand-made GIF87a");
   CHECK(!memcmp(px, "\0\0\0\xff\xff\xff\xff\xff", 8), "a hand-made GIF87a: its pixels");

   o.p[3] = '7'; o.p[4] = '8';
   CHECK(!rgif_size(o.p, o.n, &w, &h) && !rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA),
         "not a GIF");
   o.p[3] = '8'; o.p[4] = '7';

   o.p[13 + 6 + 5] = 3; /* the image 3 wide on a screen 2 wide */
   CHECK(!rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA), "an image past the screen");
   o.p[13 + 6 + 5] = 2;

   o.p[10] = 0; /* no global table, and none of its own */
   CHECK(!rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA), "no colour table");
   o.p[10] = 0x80;

   o.p[13 + 6 + 10] = 13; /* LZW codes over 12 bits */
   CHECK(!rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA), "an LZW code size of 13");
   o.p[13 + 6 + 10] = 2;

   o.p[13 + 6 + 12] = 0x40; /* the first code is not a clear */
   CHECK(!rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA), "no clear code first");
   o.p[13 + 6 + 12] = 0x44;

   o.p[13 + 6] = 0x2b; /* no such block */
   CHECK(!rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA), "an unknown block");
   o.p[13 + 6] = 0x3b; /* the trailer, and no image */
   CHECK(!rgif_decode(g, o.p, o.n, px, 8, RGIF_RGBA), "no image");
   CHECK(!rgif_decode(g, o.p, 5, px, 8, RGIF_RGBA), "a header cut short");
   CHECK(!rgif_decode(g, NULL, 0, px, 8, RGIF_RGBA), "no file");
   free(o.p);
}

/* The image_transfer interface: a 32-bit texture of its own, ARGB32 or
 * ABGR32 in native order; nothing until the whole file is resident */
static void texture(rgif_t *g)
{
   struct gif_desc d;
   struct out      o;
   uint8_t        *idx = noise(13 * 9, 16, 77, 1);
   uint8_t        *ref = (uint8_t*)malloc(13 * 9 * 4);
   void           *px  = NULL;
   unsigned        w = 0, h = 0, k;
   uint32_t        one = 1;
   int             le  = *(uint8_t*)&one == 1;

   memset(&d, 0, sizeof(d));
   memset(&o, 0, sizeof(o));
   d.w = d.iw = 13; d.h = d.ih = 9; d.bits = 4; d.transparent = 3;
   d.idx = idx;
   write_gif(&o, &d);

   CHECK(rgif_header_ready(o.p, o.n) && !rgif_header_ready(o.p, 12),
         "header_ready");
   for (k = 0; k < 2; k++)
   {
      int rgba = (int)k;
      unsigned order = le ? (rgba ? RGIF_RGBA : RGIF_BGRA)
                          : (rgba ? RGIF_ABGR : RGIF_ARGB);
      rgif_set_buf_ptr(g, o.p, o.n);
      {
         size_t i;
         for (i = 0; i < o.n - 1; i++)
         {
            rgif_set_avail(g, i);
            CHECK(rgif_process_image(g, &px, o.n, &w, &h, rgba != 0)
                  == IMAGE_PROCESS_WAIT && !px, "wait for first image terminator");
         }
      }
      rgif_set_avail(g, o.n - 1);
      CHECK(rgif_process_image(g, &px, o.n, &w, &h, rgba != 0)
            == IMAGE_PROCESS_END && px && w == 13 && h == 9,
            "the texture");
      rgif_decode(g, o.p, o.n, ref, 13 * 4, order);
      CHECK(px && !memcmp(px, ref, 13 * 9 * 4),
            "the texture: ARGB32 / ABGR32 in native order");
      free(px);
      px = NULL;
   }
   o.p[0] = 'X';
   rgif_set_buf_ptr(g, o.p, o.n);
   CHECK(rgif_process_image(g, &px, o.n, &w, &h, true) == IMAGE_PROCESS_ERROR
         && !px, "the texture of no GIF");
   free(o.p);
   free(idx);
   free(ref);
}

static void anim_image(struct out *o, unsigned frame, unsigned interlace)
{
   static const uint8_t indices[][6] = {
      {1,1,1,1,1,1}, {2,2}, {3,3}, {1,1}, {0,3,0,3}
   };
   static const unsigned disposal[] = {1,3,2,0,1};
   struct gif_desc d;
   struct out image = {0};
   size_t start;
   memset(&d, 0, sizeof(d));
   d.w = 3; d.h = 2; d.ih = 2; d.bits = 2;
   d.iw = frame == 0 ? 3 : (frame == 4 ? 2 : 1);
   d.x = frame == 2 ? 2 : (frame == 3 ? 1 : 0);
   d.local = frame == 1;
   d.transparent = frame == 4 ? 0 : -1;
   d.interlace = interlace;
   d.idx = indices[frame];
   write_gif(&image, &d);
   start = 13 + (d.local ? 0 : 12) + 7 + (d.transparent >= 0 ? 8 : 0);
   put(o, "\x21\xf9\x04", 3);
   put8(o, disposal[frame] * 4 + (d.transparent >= 0));
   put16(o, frame + 1);
   put8(o, 0); put8(o, 0);
   put(o, image.p + start, image.n - start - 1);
   free(image.p);
}

struct probe_window
{
   const uint8_t *source;
   uint8_t *data;
   size_t frontier, limit;
};

/* Expose exactly one requested field and overwrite its predecessor. */
static size_t probe_read(void *user, size_t at, size_t need)
{
   struct probe_window *p = (struct probe_window*)user;
   CHECK(at == p->frontier && need > at, "GIF forward-only probe");
   if (need > p->limit) return 0;
   memset(p->data + 25, 0xa5, at - 25);
   memcpy(p->data + at, p->source + at, need - at);
   p->frontier = need;
   return need;
}

static void probe_animation(const struct out *o, size_t first_end)
{
   struct probe_window p;
   rgif_anim_t *s;
   int duration, loops;
   p.source = o->p;
   p.data = (uint8_t*)malloc(o->n);
   if (!p.data) exit(1);
   memcpy(p.data, o->p, 25);
   p.frontier = 25;
   p.limit = o->n;
   s = rgif_anim_open_window(p.data, o->n, 25, probe_read, &p);
   /* GCE, descriptor, local table and code size, no second payload. */
   CHECK(s && p.frontier == first_end + 8 + 10 + 12 + 1,
         "GIF probe stops at second header");
   if (s)
   {
      rgif_anim_get_info(s, NULL, NULL, NULL, &loops);
      CHECK(loops == 3, "GIF probe retains loop metadata");
      memcpy(p.data, o->p, o->n);
      rgif_anim_set_avail(s, o->n);
      CHECK(rgif_anim_next(s, &duration) && duration == 10,
            "GIF playback after probe rewind");
      rgif_anim_close(s);
   }
   p.frontier = 25;
   p.limit = first_end - 1;
   s = rgif_anim_open_window(p.data, o->n, 25, probe_read, &p);
   CHECK(!s, "GIF probe read failure");
   rgif_anim_close(s);
   p.frontier = 25;
   p.limit = first_end + 1;
   /* Use the original first image with a trailer in place of frame two. */
   {
      uint8_t *still = (uint8_t*)malloc(p.limit);
      if (!still) exit(1);
      memcpy(still, o->p, first_end);
      still[first_end] = 0x3b;
      p.source = still;
      s = rgif_anim_open_window(p.data, p.limit, 25, probe_read, &p);
      CHECK(!s && p.frontier == p.limit, "GIF probe rejects a still");
      rgif_anim_close(s);
      free(still);
   }
   free(p.data);
}

static void animation_extensions(struct out *o, unsigned interlace)
{
   struct out seq = {0}, image = {0};
   rgif_anim_t *s;
   size_t start, after_control, avail, retired, split, descriptor;
   int duration, loops;
   uint32_t saved[6] = {0};
   const uint32_t *shown;
   put(&seq, o->p, o->n);
   anim_image(&seq, 0, interlace);
   anim_image(&seq, 1, interlace);
   start = seq.n;
   anim_image(&image, 2, interlace);
   put(&seq, image.p, 8);
   after_control = seq.n;
   put(&seq, "\x21\xfe\x03" "abc" "\x04" "defg" "\0", 12);
   split = after_control + 6;
   put(&seq, "\x21\xff\x0bNETSCAPE2.0\x03\x01\x06\0\0", 19);
   descriptor = seq.n;
   put(&seq, image.p + 8, image.n - 8);
   put8(&seq, 0x3b);
   s = rgif_anim_open_avail(seq.p, seq.n, start, NULL);
   CHECK(s != NULL, "GIF extension stream");
   if (s)
   {
      CHECK(rgif_anim_next(s, &duration), "GIF extension first frame");
      shown = rgif_anim_next(s, &duration);
      CHECK(shown != NULL, "GIF extension second frame");
      if (shown) memcpy(saved, shown, sizeof(saved));
      rgif_anim_set_avail(s, split);
      CHECK(!rgif_anim_next(s, &duration) && rgif_anim_consumed(s) == split,
            "GIF releases complete comment sub-blocks");
      rgif_anim_rewind(s);
      CHECK(rgif_anim_next(s, &duration) && duration == 10, "GIF extension rewind");
      shown = rgif_anim_next(s, &duration);
      retired = start;
      for (avail = start; avail < seq.n - 1; avail++)
      {
         size_t lo, hi;
         rgif_anim_set_avail(s, avail);
         rgif_anim_next_span(s, &lo, &hi);
         CHECK(lo == retired && hi > lo && (avail >= descriptor || hi > avail),
               "GIF extension span resumes");
         CHECK(!rgif_anim_next(s, &duration) && duration == -1, "GIF extension wait");
         CHECK(shown && !memcmp(saved, shown, sizeof(saved)), "GIF extension stable canvas");
         retired = rgif_anim_consumed(s);
         CHECK(retired <= avail, "GIF extension readable frontier");
         if (avail == split) CHECK(retired == split, "GIF comment progress");
         memset(seq.p, 0xa5, retired);
      }
      rgif_anim_set_avail(s, seq.n);
      CHECK(rgif_anim_next(s, &duration) && duration == 30, "GIF retained delay");
      rgif_anim_get_info(s, NULL, NULL, NULL, &loops);
      CHECK(loops == 7, "GIF resumed loop application");
      rgif_anim_close(s);
   }
   free(image.p);
   free(seq.p);
}

static void animation(void)
{
   unsigned interlace, order, mode, f, x, y;
   uint8_t global[12], local[12];
   table(global, 4, 1); table(local, 4, 2);
   for (interlace = 0; interlace < 2; interlace++)
   {
      struct out o = {0};
      put(&o, "GIF89a", 6); put16(&o, 3); put16(&o, 2);
      put8(&o, 0x81); put8(&o, 0); put8(&o, 0);
      put(&o, global, 12);
      put(&o, "\x21\xff\x0bNETSCAPE2.0\x03\x01\x02\0\0", 19);
      animation_extensions(&o, interlace);
      /* Restore a nonzero-offset strip twice, then grow the saved
       * region. Change channel order while the strip is pending. */
      {
         struct out seq = {0};
         rgif_anim_t *stream;
         const uint32_t *frame;
         uint32_t expected;
         int duration;
         put(&seq, o.p, o.n);
         anim_image(&seq, 0, interlace);
         for (f = 0; f < 3; f++)
         {
            size_t at = seq.n;
            anim_image(&seq, f == 2 ? 4 : 1, interlace);
            if (f < 2) seq.p[at + 9] = 1; /* image left after the GCE */
            seq.p[at + 3] = 12 | (seq.p[at + 3] & 1);
         }
         anim_image(&seq, 2, interlace);
         put8(&seq, 0x3B);
         stream = rgif_anim_open_avail(seq.p, seq.n, seq.n, NULL);
         CHECK(stream != NULL, "GIF restore sequence");
         if (stream)
         {
            CHECK(rgif_anim_next(stream, &duration), "GIF baseline");
            CHECK(rgif_anim_next(stream, &duration), "GIF strip");
            CHECK(rgif_anim_set_argb(stream, true), "GIF pending order");
            CHECK(rgif_anim_next(stream, &duration), "GIF repeated strip");
            frame = rgif_anim_next(stream, &duration);
            CHECK(frame && frame[1] != frame[0], "GIF wider overlay");
            frame = rgif_anim_next(stream, &duration);
            expected = 0xFF000000u | ((uint32_t)global[3] << 16)
                  | ((uint32_t)global[4] << 8) | global[5];
            CHECK(frame && frame[1] == expected && frame[4] == expected,
                  "GIF packed saved rows restored");
            rgif_anim_close(stream);
         }
         free(seq.p);
      }
      anim_image(&o, 0, interlace);
      {
         size_t first_end = o.n;
         for (f = 1; f < 5; f++) anim_image(&o, f, interlace);
         put8(&o, 0x3B);
         probe_animation(&o, first_end);
      }
      for (order = 0; order < 2; order++)
         for (mode = 0; mode < 3; mode++)
         {
            size_t avail = mode == 0 ? o.n : 0, step = mode == 1 ? 1 : 7;
            rgif_anim_t *stream = NULL;
            unsigned w = 0, h = 0;
            int more = 0, frames = -1, loops = -1, duration = 0;
            uint32_t saved[6];
            const uint32_t *shown = NULL;
            size_t advances = 0;
            uint8_t *input = (uint8_t*)malloc(o.n);
            if (!input) exit(1);
            memcpy(input, o.p, o.n);
            while (!stream)
            {
               stream = rgif_anim_open_avail(input, o.n, avail, &more);
               if (!stream && (!more || avail == o.n)) break;
               if (!stream) avail = avail + step < o.n ? avail + step : o.n;
            }
            CHECK(stream != NULL, "animated GIF progressive open");
            if (!stream) { free(input); continue; }
            rgif_anim_get_info(stream, &w, &h, &frames, &loops);
            CHECK(w == 3 && h == 2 && frames == 0 && loops == 3, "GIF axes and repeats");
            CHECK(rgif_anim_set_argb(stream, order), "GIF output order");
            for (f = 0; f < 5; f++)
            {
               const uint32_t *frame;
               for (;;)
               {
                  size_t before = rgif_anim_consumed(stream);
                  frame = rgif_anim_next(stream, &duration);
                  if (frame || duration != -1) break;
                  CHECK(rgif_anim_waiting(stream), "GIF waiting for bytes");
                  CHECK(before <= rgif_anim_consumed(stream)
                        && rgif_anim_consumed(stream) <= avail, "GIF retired prefix");
                  if (shown)
                     CHECK(!memcmp(saved, shown, sizeof(saved)), "GIF stable across waits");
                  if (before < rgif_anim_consumed(stream))
                  {
                     advances++;
                     memset(input, 0xa5, rgif_anim_consumed(stream));
                     rgif_anim_set_avail(stream, before);
                     CHECK(!rgif_anim_next(stream, &duration) && duration == -1,
                           "GIF lowered frontier while suspended");
                  }
                  if (avail == o.n) break;
                  avail = avail + step < o.n ? avail + step : o.n;
                  rgif_anim_set_avail(stream, avail);
               }
               CHECK(frame && duration == (int)(f + 1) * 10, "GIF frame delay");
               if (!frame) break;
               shown = frame;
               memcpy(saved, frame, sizeof(saved));
               for (y = 0; y < 2; y++)
                  for (x = 0; x < 3; x++)
                  {
                     const uint8_t *colour = global + 3;
                     uint8_t expected[4];
                     uint32_t word;
                     if (f == 1 && x == 0) colour = local + 6;
                     if (f == 2 && x == 2) colour = global + 9;
                     if (f >= 3 && x == 2) colour = global;
                     if (f == 4 && x == 1) colour = global + 9;
                     if (order)
                     {
                        word = 0xFF000000u | ((uint32_t)colour[0] << 16)
                              | ((uint32_t)colour[1] << 8) | colour[2];
                        memcpy(expected, &word, 4);
                     }
                     else
                     {
                        memcpy(expected, colour, 3); expected[3] = 255;
                     }
                     CHECK(!memcmp((const uint8_t*)frame + (y * 3 + x) * 4,
                              expected, 4), "GIF composition and disposal");
                  }
            }
            rgif_anim_set_avail(stream, o.n);
            CHECK(!rgif_anim_next(stream, &duration) && duration == 0, "GIF pass EOF");
            rgif_anim_get_info(stream, NULL, NULL, &frames, NULL);
            CHECK(frames == 5, "GIF frame count after scan");
            CHECK(mode != 1 || advances > 4, "GIF releases LZW bytes mid-frame");
            memcpy(input, o.p, o.n);
            rgif_anim_rewind(stream);
            CHECK(rgif_anim_next(stream, &duration) && duration == 10, "GIF rewind");
            if (mode == 1)
            {
               size_t lo, hi;
               rgif_anim_next_span(stream, &lo, &hi);
               CHECK(hi > lo, "GIF second frame span");
               rgif_anim_set_avail(stream, hi - 1);
               CHECK(!rgif_anim_next(stream, &duration) && rgif_anim_waiting(stream),
                     "GIF suspended before terminator");
               CHECK(rgif_anim_set_argb(stream, !order), "GIF suspended order change");
               rgif_anim_rewind(stream);
               CHECK(!rgif_anim_waiting(stream)
                     && rgif_anim_consumed(stream) == rgif_anim_media_floor(stream),
                     "GIF suspended rewind");
               rgif_anim_set_avail(stream, o.n);
               CHECK(rgif_anim_next(stream, &duration) && duration == 10,
                     "GIF restart after suspended rewind");
               CHECK(rgif_anim_next(stream, &duration) && duration == 20,
                     "GIF local palette after suspended rewind");
            }
            rgif_anim_close(stream);
            free(input);
         }
      /* Every shorter logical file remains bounded, including frame interiors. */
      for (x = 0; x < o.n; x++)
      {
         rgif_anim_t *stream = rgif_anim_open_avail(o.p, x, x, NULL);
         if (stream)
         {
            int duration, guard = 0;
            while (rgif_anim_next(stream, &duration) && ++guard < 10) { }
            CHECK(guard < 10, "truncated animation terminates");
            rgif_anim_close(stream);
         }
      }
      for (x = 25; x < o.n; x++)
      {
         uint8_t saved = o.p[x];
         rgif_anim_t *stream;
         o.p[x] ^= 255;
         stream = rgif_anim_open_avail(o.p, o.n, o.n, NULL);
         if (stream)
         {
            int duration, guard = 0;
            while (rgif_anim_next(stream, &duration) && ++guard < 256) { }
            CHECK(guard < 256, "corrupt animation terminates");
            rgif_anim_close(stream);
         }
         o.p[x] = saved;
      }
      free(o.p);
   }
}

int main(void)
{
   static const unsigned sizes[][2] = { { 1, 1 }, { 7, 5 }, { 33, 17 }, { 160, 120 } };
   rgif_t  *g = rgif_new();
   unsigned s, bits, il, var;
   char     what[128];

   for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++)
   for (bits = 1; bits <= 8; bits++)
   for (il = 0; il < 2; il++)
   for (var = 0; var < 4; var++)
   {
      struct gif_desc d;
      unsigned colours = 2u << (bits - 1);
      memset(&d, 0, sizeof(d));
      d.w = sizes[s][0]; d.h = sizes[s][1];
      d.iw = d.w; d.ih = d.h;
      d.bits = bits;
      d.interlace = (int)il;
      d.transparent = -1;
      d.full_clear = 1;
      switch (var)
      {
         case 1: /* its own table and a transparent index */
            d.local = 1;
            d.transparent = (int)(colours / 2);
            break;
         case 2: /* not the whole screen, a background colour */
            d.x = d.w / 3; d.y = d.h / 4;
            d.iw = d.w - d.x; d.ih = d.h - d.y - (d.h > 2);
            d.bgindex = (int)(colours - 1);
            d.transparent = 0;
            break;
         case 3: /* not the whole screen, background entry 0: none */
            d.x = d.w > 1; d.iw = d.w - d.x;
            d.ih = d.h / 2 + 1 > d.h ? d.h : d.h / 2 + 1;
            break;
      }
      /* every index the LZW codes can name: past a 2-entry table too */
      d.idx = noise(d.iw * d.ih, bits < 2 ? 4 : colours,
            s * 64 + bits * 8 + il * 4 + var, var & 1);
      sprintf(what, "%ux%u, %u colours, %s, case %u", d.w, d.h, colours,
            il ? "interlaced" : "plain", var);
      check_gif(g, &d, what);
      free((void*)d.idx);
   }

   /* a full table: cleared, or kept as it is */
   {
      struct gif_desc d;
      memset(&d, 0, sizeof(d));
      d.w = d.iw = 300; d.h = d.ih = 200; d.bits = 8; d.transparent = -1;
      d.idx = noise(d.iw * d.ih, 256, 7, 0);
      d.full_clear = 1;
      check_gif(g, &d, "a table that fills, cleared");
      free((void*)d.idx);
      d.w = d.iw = 70; d.h = d.ih = 40; d.full_clear = 0;
      d.idx = noise(d.iw * d.ih, 256, 9, 0);
      check_gif(g, &d, "a table that fills and stays full");
      free((void*)d.idx);
   }

   broken(g);
   texture(g);
   animation();
   rgif_free(g);

   printf("rgif_test: %s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
