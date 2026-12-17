/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rgif.c).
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

/*
 * What it implements: GIF first-image decoding with LZW, interlacing,
 * palettes and transparency into a caller-selected four-byte pixel
 * order.
 *
 * Streaming animation adds frame delays, looping and disposal to background
 * or previous content, using a persistent canvas and a disposal snapshot.
 * What it does not implement: GIF encoding, plain-text rendering, user-input
 * pauses or arbitrary application-extension metadata exposure.
 */

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include <retro_endianness.h>
#include <formats/image.h>
#include <formats/rgif.h>

#define RG_CODES 4096 /* 12-bit LZW codes */

/* Where the image's pixels go, in the order its LZW stream gives them */
struct rg_raster
{
   uint8_t *out;
   size_t   stride;
   unsigned x0, x1;       /* the image's columns, x0 to x1 - 1 */
   unsigned y0, y1;       /* and rows */
   unsigned x, y;         /* the next pixel */
   unsigned step;         /* rows from one to the next in this pass */
   unsigned parse;        /* interlace passes still to come */
   unsigned blend;        /* transparent indices leave the canvas intact */
   uint8_t *row;          /* out + y * stride */
};

struct rg_lzw
{
   unsigned lzw_cs, clear, codesize, codemask, avail, bits, valid, len;
   int oldcode, first;
   bool ended;
};

struct rgif
{
   /* the LZW table: each code is its prefix code and one last index */
   int16_t  prefix[RG_CODES];
   uint8_t  first[RG_CODES];   /* the first index of the code's string */
   uint8_t  suffix[RG_CODES];
   uint8_t  stack[RG_CODES];   /* a string, last index first */

   uint8_t  pal[256][4];       /* the global table: R, G, B, alpha */
   uint8_t  lpal[256][4];      /* the image's own */
   uint8_t  px[256][4];        /* each index as written: in @order, or
                                  0 where it is transparent */

   /* the image_transfer interface's file */
   const uint8_t *buf;
   size_t         len;
   size_t         avail;
   size_t         scan;
   bool           blocks;
   unsigned       width, height;
   struct rg_raster raster;
   struct rg_lzw    lzw;

   /* Only a suspended animation needs indices in LZW emission order. */
   uint8_t *indices;
   size_t capacity, count, limit;
};

/* The file, read as stb_image reads it: past the end, every byte is 0 */
struct rg_in
{
   const uint8_t *p;
   size_t         at, len;
};

struct rg_anim_frame
{
   size_t image, end, resume;
   bool extension, loop_app;
   unsigned x, y, w, h, flags;
   int transparent, delay, dispose, loops;
};

struct rgif_anim
{
   rgif_t *decoder;
   struct rg_anim_frame pending;
   const uint8_t *data; /* borrowed until close */
   uint8_t *canvas, *previous;
   size_t previous_bytes;
   size_t len, avail, start, at;
   unsigned width, height, colours, background, order;
   unsigned x, y, w, h;
   int dispose, clear, frames, total, loops, done, waiting;
};

static unsigned rg_get8(struct rg_in *in)
{
   return in->at < in->len ? in->p[in->at++] : 0;
}

static unsigned rg_get16(struct rg_in *in)
{
   unsigned lo = rg_get8(in);
   return lo | (rg_get8(in) << 8);
}

static void rg_skip(struct rg_in *in, size_t n)
{
   in->at = n < in->len - in->at ? in->at + n : in->len;
}

static void rg_put(uint8_t *d, unsigned order, unsigned r, unsigned g,
      unsigned b, unsigned a)
{
   switch (order)
   {
      case RGIF_ARGB:
         d[0] = (uint8_t)a; d[1] = (uint8_t)r; d[2] = (uint8_t)g; d[3] = (uint8_t)b;
         break;
      case RGIF_BGRA:
         d[0] = (uint8_t)b; d[1] = (uint8_t)g; d[2] = (uint8_t)r; d[3] = (uint8_t)a;
         break;
      case RGIF_ABGR:
         d[0] = (uint8_t)a; d[1] = (uint8_t)b; d[2] = (uint8_t)g; d[3] = (uint8_t)r;
         break;
      default:
         d[0] = (uint8_t)r; d[1] = (uint8_t)g; d[2] = (uint8_t)b; d[3] = (uint8_t)a;
         break;
   }
}

static void rg_colours(struct rg_in *in, uint8_t pal[256][4], unsigned n,
      int transparent)
{
   unsigned i;
   for (i = 0; i < n; i++)
   {
      pal[i][0] = (uint8_t)rg_get8(in);
      pal[i][1] = (uint8_t)rg_get8(in);
      pal[i][2] = (uint8_t)rg_get8(in);
      pal[i][3] = (int)i == transparent ? 0 : 255;
   }
}

static int rg_header(struct rg_in *in, unsigned *w, unsigned *h)
{
   unsigned v;
   if (rg_get8(in) != 'G' || rg_get8(in) != 'I' || rg_get8(in) != 'F'
         || rg_get8(in) != '8')
      return 0;
   v = rg_get8(in);
   if ((v != '7' && v != '9') || rg_get8(in) != 'a')
      return 0;
   *w = rg_get16(in);
   *h = rg_get16(in);
   return 1;
}

bool rgif_size(const uint8_t *data, size_t len,
      unsigned *width, unsigned *height)
{
   struct rg_in in;
   in.p = data; in.at = 0; in.len = data ? len : 0;
   return rg_header(&in, width, height) != 0;
}

rgif_t *rgif_new(void)
{
   return (rgif_t*)calloc(1, sizeof(rgif_t));
}

void rgif_free(rgif_t *g)
{
   if (!g) return;
   free(g->indices);
   free(g->raster.out);
   free(g);
}

static void rg_pixel(rgif_t *g, struct rg_raster *r, unsigned index)
{
   if (r->y >= r->y1)
      return; /* past the image: the rest of the stream is dropped */
   {
      const uint8_t *pixel = g->px[index];
      if (!r->blend || (pixel[0] | pixel[1] | pixel[2] | pixel[3]))
         memcpy(r->row + (size_t)r->x * 4, pixel, 4);
   }
   if (++r->x >= r->x1)
   {
      r->x  = r->x0;
      r->y += r->step;
      while (r->y >= r->y1 && r->parse)
      {
         r->step = 1u << r->parse; /* 8, 4, 2: from row 4, 2, 1 */
         r->y    = r->y0 + r->step / 2;
         r->parse--;
      }
      if (r->y < r->y1)
         r->row = r->out + (size_t)r->y * r->stride;
   }
}

/* A code's string, out to the image; the rows of an interlaced image in
 * GIF's four passes */
static void rg_emit(rgif_t *g, struct rg_raster *r, unsigned code)
{
   unsigned n = 0;

   do
   {
      g->stack[n++] = g->suffix[code];
      code          = (unsigned)g->prefix[code];
   } while (code < RG_CODES);

   if (!r)
   {
      while (n && g->count < g->limit)
         g->indices[g->count++] = g->stack[--n];
      return;
   }
   while (n && r->y < r->y1)
      rg_pixel(g, r, g->stack[--n]);
}

static int rg_lzw_begin(rgif_t *g, struct rg_in *in, struct rg_lzw *z)
{
   unsigned i;
   memset(z, 0, sizeof(*z));
   z->oldcode = -1;
   z->first = 1;
   z->lzw_cs = rg_get8(in);
   if (z->lzw_cs > 12)
      return 0;
   z->clear    = 1u << z->lzw_cs;
   z->codesize = z->lzw_cs + 1;
   z->codemask = (1u << z->codesize) - 1;
   for (i = 0; i < z->clear; i++)
   {
      g->prefix[i] = -1;
      g->first[i]  = (uint8_t)i;
      g->suffix[i] = (uint8_t)i;
   }
   z->avail = z->clear + 2;

   return 1;
}

/* Return -1 only at a temporary frontier. At true EOF retain the
 * one-shot decoder's zero padding. Dictionary entries live in g. */
static int rg_lzw_run(rgif_t *g, struct rg_in *in, struct rg_raster *r,
      struct rg_lzw *z, bool partial)
{
   for (;;)
   {
      unsigned code;
      if (z->ended || z->valid < z->codesize)
      {
         if (!z->len)
         {
            if (partial && in->at == in->len)
               return -1;
            z->len = rg_get8(in); /* the next sub-block */
            if (!z->len)
               return 1;
         }
         if (z->ended)
         {
            size_t before = in->at;
            rg_skip(in, z->len);
            z->len -= (unsigned)(in->at - before);
            if (z->len) return partial ? -1 : 1;
            continue;
         }
         if (partial && in->at == in->len)
            return -1;
         z->len--;
         z->bits  |= rg_get8(in) << z->valid;
         z->valid += 8;
         continue;
      }
      code   = z->bits & z->codemask;
      z->bits >>= z->codesize;
      z->valid -= z->codesize;

      if (code == z->clear)
      {
         z->codesize = z->lzw_cs + 1;
         z->codemask = (1u << z->codesize) - 1;
         z->avail    = z->clear + 2;
         z->oldcode  = -1;
         z->first    = 0;
      }
      else if (code == z->clear + 1)
      {
         z->ended = true;
      }
      else if (code <= z->avail && code < RG_CODES)
      {
         if (z->first)
            return 0; /* stb_image wants a clear code first */
         if (z->oldcode >= 0)
         {
            /* past 4096 a code can never be named; stb_image still
             * counts them, up to 8192 */
            if (z->avail < RG_CODES)
            {
               g->prefix[z->avail] = (int16_t)z->oldcode;
               g->first[z->avail]  = g->first[z->oldcode];
               g->suffix[z->avail] = code == z->avail ? g->first[z->oldcode]
                  : g->first[code];
            }
            if (++z->avail > 8192)
               return 0;
         }
         else if (code == z->avail)
            return 0;

         rg_emit(g, r, code);

         if ((z->avail & z->codemask) == 0 && z->avail <= 0x0fff)
         {
            z->codesize++;
            z->codemask = (1u << z->codesize) - 1;
         }
         z->oldcode = (int)code;
      }
      else
         return 0;
   }
}

static int rg_raster(rgif_t *g, struct rg_in *in, struct rg_raster *r)
{
   struct rg_lzw z;
   return rg_lzw_begin(g, in, &z) && rg_lzw_run(g, in, r, &z, false) == 1;
}

static bool rg_prepare(rgif_t *g, const uint8_t *data, size_t len,
      uint8_t *out, size_t stride, unsigned order,
      struct rg_in *input, struct rg_raster *raster)
{
   struct rg_in in;
   unsigned     w, h, flags, bgindex, eflags = 0, i;
   int          transparent = -1;
   uint8_t      bg[4];

   in.p = data; in.at = 0; in.len = data ? len : 0;
   if (!g || !rg_header(&in, &w, &h))
      return false;
   flags   = rg_get8(&in);
   bgindex = rg_get8(&in);
   rg_get8(&in); /* aspect ratio */

   memset(g->pal, 0, sizeof(g->pal));
   memset(g->lpal, 0, sizeof(g->lpal));
   if (flags & 0x80)
      rg_colours(&in, g->pal, 2u << (flags & 7), -1);

   /* Where the image does not reach: the background, opaque, unless the
    * file names entry 0 (none of it, in stb_image's reading) */
   if (bgindex > 0)
      rg_put(bg, order, g->pal[bgindex][0], g->pal[bgindex][1],
            g->pal[bgindex][2], 255);
   else
      memset(bg, 0, sizeof(bg));
   {
      unsigned y, x;
      for (y = 0; y < h; y++)
      {
         uint8_t *row = out + (size_t)y * stride;
         if (!bgindex)
            memset(row, 0, (size_t)w * 4);
         else
            for (x = 0; x < w; x++)
               memcpy(row + (size_t)x * 4, bg, 4);
      }
   }

   for (;;)
   {
      unsigned tag = rg_get8(&in);

      if (tag == 0x2c) /* an image */
      {
         struct rg_raster r;
         unsigned x = rg_get16(&in), y = rg_get16(&in);
         unsigned iw = rg_get16(&in), ih = rg_get16(&in);
         unsigned lflags;
         uint8_t (*table)[4];

         if (x + iw > w || y + ih > h)
            return false;
         lflags = rg_get8(&in);
         if (lflags & 0x80)
         {
            rg_colours(&in, g->lpal, 2u << (lflags & 7),
                  (eflags & 1) ? transparent : -1);
            table = g->lpal;
         }
         else if (flags & 0x80)
            table = g->pal;
         else
            return false;

         /* a transparent index, or one past the table, leaves the pixel
          * as stb_image's first frame has it: transparent black */
         for (i = 0; i < 256; i++)
         {
            if (table[i][3] > 128)
               rg_put(g->px[i], order, table[i][0], table[i][1], table[i][2],
                     table[i][3]);
            else
               memset(g->px[i], 0, 4);
         }

         r.blend  = 0;
         r.out    = out;
         r.stride = stride;
         r.x0     = x;
         r.x1     = x + iw;
         r.y0     = y;
         r.y1     = y + ih;
         r.x      = x;
         r.y      = iw ? y : r.y1; /* no columns: nothing to draw */
         if (lflags & 0x40)
         {
            r.step  = 8;
            r.parse = 3;
         }
         else
         {
            r.step  = 1;
            r.parse = 0;
         }
         r.row = out + (size_t)y * stride;
         *input = in;
         *raster = r;
         return true;
      }
      else if (tag == 0x21) /* an extension */
      {
         unsigned n;
         if (rg_get8(&in) == 0xf9) /* graphic control */
         {
            n = rg_get8(&in);
            if (n != 4)
            {
               /* stb_image skips it and reads on from there */
               rg_skip(&in, n);
               continue;
            }
            eflags = rg_get8(&in);
            rg_get16(&in); /* delay */
            if (transparent >= 0)
               g->pal[transparent][3] = 255;
            if (eflags & 1)
            {
               transparent = (int)rg_get8(&in);
               g->pal[transparent][3] = 0;
            }
            else
            {
               rg_skip(&in, 1);
               transparent = -1;
            }
         }
         while ((n = rg_get8(&in)) != 0)
            rg_skip(&in, n);
      }
      else
         return false; /* the trailer before any image, or no GIF block */
   }
}

bool rgif_decode(rgif_t *g, const uint8_t *data, size_t len,
      uint8_t *out, size_t stride, unsigned order)
{
   struct rg_in in;
   struct rg_raster r;
   return rg_prepare(g, data, len, out, stride, order, &in, &r)
         && rg_raster(g, &in, &r);
}

bool rgif_header_ready(const uint8_t *data, size_t len)
{
   unsigned w, h;
   return data && len >= 13 && rgif_size(data, len, &w, &h);
}

bool rgif_set_buf_ptr(rgif_t *g, void *data, size_t len)
{
   if (!g)
      return false;
   g->buf   = (const uint8_t*)data;
   g->len   = len;
   g->avail = len;
   g->scan = 0;
   g->blocks = false;
   free(g->raster.out);
   g->raster.out = NULL;
   return true;
}

void rgif_set_avail(rgif_t *g, size_t avail)
{
   if (g)
      g->avail = avail < g->len ? avail : g->len;
}

/* Walk extensions only, resuming at the next block on refill.
 * Keep the prefix for the ordinary first-image decoder. A malformed
 * layout falls back to its existing whole-file handling. */
static bool rgif_first_ready(rgif_t *g)
{
   const uint8_t *p = g->buf;
   if (!g->scan)
   {
      if (g->avail < 13) return false;
      g->scan = 13;
      if (p[10] & 128)
         g->scan += 3u * (2u << (p[10] & 7));
   }
   while (g->scan < g->avail)
   {
      size_t at = g->scan;
      size_t left = g->avail - at;
      if (g->blocks)
      {
         g->blocks = p[at] != 0;
         if (p[at] >= g->len - at) return false;
         g->scan += 1u + p[at];
      }
      else if (p[at] == 0x21)
      {
         if (left < 2) return false;
         g->scan += 2;
         g->blocks = true;
      }
      else if (p[at] == 0x2c)
      {
         unsigned flags, bytes = 11; /* descriptor and LZW code size */
         if (left < 10) return false;
         flags = p[at + 9];
         if (flags & 128)
            bytes += 3u * (2u << (flags & 7));
         if (left < bytes) return false;
         return true;
      }
      else
         return false;
   }
   return false;
}

int rgif_process_image(rgif_t *g, void **buf, size_t size,
      unsigned *width, unsigned *height, bool supports_rgba)
{
   struct rg_in in;
   size_t len;
   int status;
   if (!g || !g->buf || !buf)
      return IMAGE_PROCESS_ERROR;
   len = g->len ? g->len : size;
   if (!g->raster.out)
   {
      unsigned order;
      uint8_t *px;
      if (g->avail < len && !rgif_first_ready(g))
         return IMAGE_PROCESS_WAIT;
      if (!rgif_size(g->buf, g->avail, &g->width, &g->height)
            || !g->width || !g->height
            || (size_t)g->width * g->height > SIZE_MAX / 4)
         return IMAGE_PROCESS_ERROR;
      if (!(px = (uint8_t*)malloc((size_t)g->width * g->height * 4)))
         return IMAGE_PROCESS_ERROR;
      if (is_little_endian())
         order = supports_rgba ? RGIF_RGBA : RGIF_BGRA;
      else
         order = supports_rgba ? RGIF_ABGR : RGIF_ARGB;
      if (!rg_prepare(g, g->buf, g->avail, px, (size_t)g->width * 4,
               order, &in, &g->raster) || !rg_lzw_begin(g, &in, &g->lzw))
      {
         free(px);
         g->raster.out = NULL;
         return IMAGE_PROCESS_ERROR;
      }
   }
   else
   {
      if (g->avail < g->scan) return IMAGE_PROCESS_WAIT;
      in.p = g->buf;
      in.at = g->scan;
      in.len = g->avail;
   }
   status = rg_lzw_run(g, &in, &g->raster, &g->lzw, g->avail < len);
   g->scan = in.at;
   if (status < 0) return IMAGE_PROCESS_WAIT;
   if (!status)
   {
      free(g->raster.out);
      g->raster.out = NULL;
      return IMAGE_PROCESS_ERROR;
   }
   *buf = g->raster.out;
   g->raster.out = NULL;
   *width = g->width;
   *height = g->height;
   return IMAGE_PROCESS_END;
}

size_t rgif_consumed(const rgif_t *g)
{
   return g && g->raster.out ? g->scan : 0;
}

struct rg_probe
{
   rgif_probe_read_t read_window;
   void *user;
   size_t avail;
   bool second;
};

/* Only the forward-only animation probe can slide the window. Playback
 * scans need the descriptor again and must respect the caller's bound. */
static int rg_anim_have(size_t at, size_t n, size_t len, size_t avail,
      size_t *need, struct rg_probe *probe)
{
   if (at > len || n > len - at)
      return -1;
   *need = at + n;
   if (!probe)
      return *need <= avail ? 1 : 0;
   if (*need > probe->avail)
      probe->avail = probe->read_window(probe->user, at, *need);
   return probe->avail >= *need && probe->avail <= len ? 1 : -1;
}

/* 1 frame, 2 trailer, 0 incomplete prefix, -1 malformed. */
static int rg_anim_scan(const uint8_t *data, size_t len, size_t avail,
      size_t at, struct rg_anim_frame *f, size_t *need, struct rg_probe *probe,
      const struct rg_anim_frame *pending)
{
   int status;
   if (pending && pending->resume)
      *f = *pending;
   else
   {
      memset(f, 0, sizeof(*f));
      f->transparent = f->loops = -1;
   }
   for (;;)
   {
      unsigned tag, label = 0;
      /* A partial descriptor or control record must be retried from
       * its tag. Inside extensions only the current sub-block is needed. */
      f->resume = at;
      if (f->extension)
         goto subblocks;
      status = rg_anim_have(at, 1, len, avail, need, probe);
      if (status != 1) return status;
      tag = data[at++];
      if (tag == 0x3B)
      {
         f->end = at;
         return 2;
      }
      if (tag == 0x2C)
      {
         unsigned flags;
         size_t image = at;
         status = rg_anim_have(at, 9, len, avail, need, probe);
         if (status != 1) return status;
         flags = data[at + 8];
         at += 9;
         if (flags & 0x80)
         {
            size_t bytes = (size_t)(2u << (flags & 7)) * 3;
            status = rg_anim_have(at, bytes, len, avail, need, probe);
            if (status != 1) return status;
            at += bytes;
         }
         status = rg_anim_have(at, 1, len, avail, need, probe);
         if (status != 1) return status;
         if (data[at] < 2 || data[at] > 8) return -1;
         if (probe && probe->second)
            return 1; /* No need to traverse the second LZW stream. */
         f->image = image; /* descriptor, palette and code size resident */
         at++;
      }
      else if (tag == 0x21)
      {
         status = rg_anim_have(at, 1, len, avail, need, probe);
         if (status != 1) return status;
         label = data[at++];
         if (label == 0xF9)
         {
            status = rg_anim_have(at, 6, len, avail, need, probe);
            if (status != 1) return status;
            if (data[at] != 4 || data[at + 5]) return -1;
            f->dispose = (data[at + 1] >> 2) & 7;
            if (f->dispose > 3) return -1;
            f->transparent = data[at + 1] & 1 ? data[at + 4] : -1;
            f->delay = (data[at + 2] | ((unsigned)data[at + 3] << 8)) * 10;
            at += 6;
            continue;
         }
         if (label == 0xFF)
         {
            unsigned bytes;
            status = rg_anim_have(at, 1, len, avail, need, probe);
            if (status != 1) return status;
            bytes = data[at++];
            status = rg_anim_have(at, bytes, len, avail, need, probe);
            if (status != 1) return status;
            f->loop_app = bytes == 11 && (!memcmp(data + at, "NETSCAPE2.0", 11)
                  || !memcmp(data + at, "ANIMEXTS1.0", 11));
            at += bytes;
         }
         if (label == 1) /* A plain-text graphic consumes its control extension. */
         {
            f->transparent = -1;
            f->delay = f->dispose = 0;
         }
         f->extension = true;
      }
      else return -1;
subblocks:
      for (;;)
      {
         unsigned bytes;
         if (f->extension)
            f->resume = at;
         status = rg_anim_have(at, 1, len, avail, need, probe);
         if (status != 1) return status;
         bytes = data[at++];
         if (!bytes) break;
         status = rg_anim_have(at, bytes, len, avail, need, probe);
         if (status != 1) return status;
         if (f->loop_app && bytes == 3 && data[at] == 1)
         {
            unsigned repeats = data[at + 1] | ((unsigned)data[at + 2] << 8);
            f->loops = repeats ? (int)repeats + 1 : 0;
         }
         at += bytes;
      }
      if (!f->extension)
      {
         f->end = at;
         return 1;
      }
      f->extension = f->loop_app = false;
   }
}

static rgif_anim_t *rg_anim_open(const uint8_t *data, size_t len,
      size_t avail, int *need_more, struct rg_probe *probe)
{
   rgif_anim_t *s;
   struct rg_anim_frame frame;
   struct rg_in in;
   size_t start, at, need = 0, bytes;
   unsigned w, h, flags, colours, background, i;
   int status, loops = 1;
   if (need_more) *need_more = 0;
   if (!data) return NULL;
   if (avail > len) avail = len;
   status = rg_anim_have(0, 13, len, avail, &need, NULL);
   if (status != 1) goto refused;
   if (!rgif_size(data, 13, &w, &h) || !w || !h
         || (size_t)w > (size_t)-1 / 4 / h)
      return NULL;
   flags = data[10]; background = data[11];
   colours = flags & 0x80 ? 2u << (flags & 7) : 0;
   start = 13 + (size_t)colours * 3;
   status = rg_anim_have(0, start, len, avail, &need, NULL);
   if (status != 1) goto refused;
   at = start;
   for (i = 0; i < 2; i++)
   {
      if (probe) probe->second = i != 0;
      status = rg_anim_scan(data, len, avail, at, &frame, &need, probe, NULL);
      /* The second descriptor proves animation before its payload
       * arrives. The first image still has to be skipped in full. */
      if (status != 1 && !(i && !status && frame.image)) goto refused;
      if (frame.loops >= 0) loops = frame.loops;
      at = frame.end;
   }
   s = (rgif_anim_t*)calloc(1, sizeof(*s));
   if (!s) return NULL;
   bytes = (size_t)w * h * 4;
   s->decoder = rgif_new();
   s->canvas = (uint8_t*)malloc(bytes);
   if (!s->decoder || !s->canvas)
   {
      rgif_anim_close(s);
      return NULL;
   }
   s->data = data; s->len = len; s->avail = avail;
   s->start = s->at = start;
   s->width = w; s->height = h;
   s->colours = colours; s->background = background;
   s->loops = loops;
   in.p = data; in.at = 13; in.len = start;
   if (colours) rg_colours(&in, s->decoder->pal, colours, -1);
   return s;
refused:
   if (!status && need_more) *need_more = 1;
   return NULL;
}

rgif_anim_t *rgif_anim_open_avail(const uint8_t *data, size_t len,
      size_t avail, int *need_more)
{
   return rg_anim_open(data, len, avail, need_more, NULL);
}

rgif_anim_t *rgif_anim_open_window(const uint8_t *data, size_t len,
      size_t prefix, rgif_probe_read_t read_window, void *user)
{
   struct rg_probe probe;
   if (!read_window || prefix > len) return NULL;
   probe.read_window = read_window;
   probe.user = user;
   probe.avail = prefix;
   return rg_anim_open(data, len, prefix, NULL, &probe);
}

void rgif_anim_close(rgif_anim_t *s)
{
   if (!s) return;
   rgif_free(s->decoder);
   free(s->canvas);
   free(s->previous);
   free(s);
}

void rgif_anim_set_avail(rgif_anim_t *s, size_t avail)
{
   if (s) s->avail = avail < s->len ? avail : s->len;
}

void rgif_anim_get_info(const rgif_anim_t *s, unsigned *w, unsigned *h,
      int *frames, int *loops)
{
   if (!s) return;
   if (w) *w = s->width;
   if (h) *h = s->height;
   if (frames) *frames = s->total; /* unknown until the first pass ends */
   if (loops) *loops = s->loops;
}

size_t rgif_anim_media_floor(const rgif_anim_t *s)
{
   return s ? s->start : 0;
}

size_t rgif_anim_consumed(const rgif_anim_t *s)
{
   return s ? s->at : 0;
}

void rgif_anim_next_span(const rgif_anim_t *s, size_t *lo, size_t *hi)
{
   struct rg_anim_frame frame;
   size_t need = 0;
   int status;
   if (lo) *lo = 0;
   if (hi) *hi = 0;
   if (!s || s->done) return;
   if (s->pending.image)
   {
      size_t remaining = s->decoder->lzw.len;
      if (lo) *lo = s->at;
      if (hi) *hi = remaining < s->len - s->at
            ? s->at + remaining + 1 : s->len;
      return;
   }
   status = rg_anim_scan(s->data, s->len, s->avail, s->at, &frame,
         &need, NULL, &s->pending);
   if (status < 0) return;
   if (lo) *lo = s->at;
   if (hi) *hi = status ? frame.end : need;
}

static void rg_anim_convert(uint8_t *p, size_t count, unsigned from, unsigned to)
{
   size_t i;
   for (i = 0; i < count; i++, p += 4)
   {
      unsigned r, g, b, a;
      if (from == RGIF_ARGB) { a = p[0]; r = p[1]; g = p[2]; b = p[3]; }
      else if (from == RGIF_BGRA) { b = p[0]; g = p[1]; r = p[2]; a = p[3]; }
      else { r = p[0]; g = p[1]; b = p[2]; a = p[3]; }
      rg_put(p, to, r, g, b, a);
   }
}

bool rgif_anim_set_argb(rgif_anim_t *s, int argb)
{
   unsigned order = argb ? (is_little_endian() ? RGIF_BGRA : RGIF_ARGB) : RGIF_RGBA;
   if (!s) return false;
   if (s->frames && s->order != order)
   {
      rg_anim_convert(s->canvas, (size_t)s->width * s->height, s->order, order);
      if (s->dispose == 3)
         rg_anim_convert(s->previous, (size_t)s->w * s->h, s->order, order);
   }
   s->order = order;
   return true;
}

/* Only a disposal-to-previous rectangle needs a retained copy. */
static void rg_anim_rect(rgif_anim_t *s, int restore)
{
   unsigned y;
   size_t stride = (size_t)s->width * 4;
   for (y = s->y; y < s->y + s->h; y++)
   {
      uint8_t *canvas = s->canvas + (size_t)y * stride + (size_t)s->x * 4;
      uint8_t *saved = s->previous + (size_t)(y - s->y) * s->w * 4;
      if (restore) memcpy(canvas, saved, (size_t)s->w * 4);
      else memcpy(saved, canvas, (size_t)s->w * 4);
   }
}

static void rg_anim_clear(rgif_anim_t *s, unsigned x0, unsigned y0,
      unsigned w, unsigned h, int transparent)
{
   uint8_t pixel[4];
   unsigned x, y;
   if (transparent || s->background >= s->colours)
      memset(pixel, 0, sizeof(pixel));
   else
   {
      const uint8_t *p = s->decoder->pal[s->background];
      rg_put(pixel, s->order, p[0], p[1], p[2], 255);
   }
   for (y = y0; y < y0 + h; y++)
      for (x = x0; x < x0 + w; x++)
         memcpy(s->canvas + ((size_t)y * s->width + x) * 4, pixel, 4);
}

const uint32_t *rgif_anim_next(rgif_anim_t *s, int *duration_ms)
{
   struct rg_anim_frame frame;
   struct rg_in in;
   struct rg_raster r;
   size_t need;
   unsigned flags, colours, i, iw, ih;
   uint8_t (*table)[4];
   int status, reuse;
   if (duration_ms) *duration_ms = 0;
   if (!s || s->done) return NULL;
   if (s->frames == INT_MAX) { s->done = 1; return NULL; }
   s->waiting = 0;
   in.p = s->data;
   in.len = s->avail;
   if (s->pending.image)
   {
      frame = s->pending;
      in.at = s->at;
      if (in.at >= in.len)
         goto wait;
   }
   else
   {
      status = rg_anim_scan(s->data, s->len, s->avail, s->at, &frame,
            &need, NULL, &s->pending);
      if (!status && !frame.image)
      {
         s->pending = frame;
         s->at = frame.resume;
         goto wait;
      }
      if (status < 0 || status == 2)
      {
         if (status == 2) s->total = s->frames;
         goto done;
      }
      in.at = frame.image;
      frame.x = rg_get16(&in); frame.y = rg_get16(&in);
      frame.w = rg_get16(&in); frame.h = rg_get16(&in);
      if (!frame.w || !frame.h || frame.x + frame.w > s->width
            || frame.y + frame.h > s->height)
         goto done;
      frame.flags = rg_get8(&in);
      if (frame.flags & 0x80)
         rg_colours(&in, s->decoder->lpal, 2u << (frame.flags & 7), -1);
      else if (!s->colours)
         goto done;
      if (!status)
      {
         rgif_t *g = s->decoder;
         size_t pixels = (size_t)frame.w * frame.h;
         if (pixels > g->capacity)
         {
            uint8_t *indices = (uint8_t*)realloc(g->indices, pixels);
            if (!indices) goto done;
            g->indices = indices;
            g->capacity = pixels;
         }
         g->limit = pixels;
         g->count = 0;
         if (!rg_lzw_begin(g, &in, &g->lzw)) goto done;
         s->pending = frame;
      }
   }
   if (s->pending.image)
   {
      /* Require the sub-block terminator even at physical EOF. No
       * borrowed pointer survives a wait, including the local palette. */
      status = rg_lzw_run(s->decoder, &in, NULL, &s->decoder->lzw, true);
      s->at = in.at;
      if (status < 0 && s->avail < s->len) goto wait;
      if (status != 1) goto done;
      frame.end = in.at;
   }
   memset(&r, 0, sizeof(r));
   r.x0 = frame.x; r.y0 = frame.y;
   iw = frame.w; ih = frame.h;
   flags = frame.flags;
   colours = flags & 0x80 ? 2u << (flags & 7) : s->colours;
   table = flags & 0x80 ? s->decoder->lpal : s->decoder->pal;
   /* Grow before restoring so allocation failure leaves the last frame
    * intact. The validated rectangle fits in the checked canvas size. */
   reuse = frame.dispose == 3 && s->dispose == 3
         && s->x == r.x0 && s->y == r.y0 && s->w == iw && s->h == ih;
   if (frame.dispose == 3 && (size_t)iw * ih * 4 > s->previous_bytes)
   {
      size_t bytes = (size_t)iw * ih * 4;
      uint8_t *previous = (uint8_t*)realloc(s->previous, bytes);
      if (!previous) { s->done = 1; return NULL; }
      s->previous = previous;
      s->previous_bytes = bytes;
   }
   /* Apply the preceding frame's disposal before replacing its rectangle. */
   if (!s->frames)
      rg_anim_clear(s, 0, 0, s->width, s->height, frame.transparent >= 0);
   else if (s->dispose == 2)
      rg_anim_clear(s, s->x, s->y, s->w, s->h, s->clear);
   else if (s->dispose == 3)
      rg_anim_rect(s, 1);
   s->x = r.x0; s->y = r.y0; s->w = iw; s->h = ih;
   r.x1 = r.x0 + s->w; r.y1 = r.y0 + s->h;
   /* Transparent indices need the restore, but consecutive identical
    * rectangles already have the same baseline saved. */
   s->dispose = 0;
   if (frame.dispose == 3 && !reuse) rg_anim_rect(s, 0);
   for (i = 0; i < 256; i++)
   {
      if (i < colours && (int)i != frame.transparent)
         rg_put(s->decoder->px[i], s->order, table[i][0], table[i][1], table[i][2], 255);
      else memset(s->decoder->px[i], 0, 4);
   }
   r.out = s->canvas; r.stride = (size_t)s->width * 4;
   r.x = r.x0; r.y = r.y0; r.blend = 1;
   r.step = flags & 0x40 ? 8 : 1;
   r.parse = flags & 0x40 ? 3 : 0;
   r.row = r.out + (size_t)r.y * r.stride;
   if (s->pending.image)
   {
      size_t j;
      for (j = 0; j < s->decoder->count; j++)
         rg_pixel(s->decoder, &r, s->decoder->indices[j]);
      s->pending.image = 0;
   }
   else if (!rg_raster(s->decoder, &in, &r))
      goto done;
   s->pending.resume = 0;
   s->at = frame.end;
   s->dispose = frame.dispose;
   s->clear = frame.transparent >= 0;
   if (frame.loops >= 0) s->loops = frame.loops;
   s->frames++;
   if (duration_ms) *duration_ms = frame.delay;
   return (const uint32_t*)s->canvas;
wait:
   s->waiting = 1;
   if (duration_ms) *duration_ms = -1;
   return NULL;
done:
   s->done = 1;
   return NULL;
}

void rgif_anim_rewind(rgif_anim_t *s)
{
   if (!s) return;
   s->pending.image = s->pending.resume = 0;
   s->at = s->start;
   s->frames = s->dispose = s->done = s->waiting = 0;
}

bool rgif_anim_waiting(const rgif_anim_t *s)
{
   return s && s->waiting;
}
