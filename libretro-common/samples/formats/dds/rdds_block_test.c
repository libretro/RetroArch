/* rdds_block_test.c - the public block decoders against known blocks.
 *
 * BC1: colour0 = 0xF800 (pure red), colour1 = 0x001F (pure blue),
 * indices all 0 -> sixteen red pixels, alpha 255. Then indices all 1 ->
 * sixteen blue. Then the index pattern 0,1,2,3 in the first row: red,
 * blue, 2/3 red + 1/3 blue, 1/3 red + 2/3 blue (colour0 > colour1, so
 * the four-colour mode) -- the interpolation, which is where a decoder
 * goes wrong if it does.
 * BC2: the same colour block behind 64 bits of explicit alpha: nibble
 * 0xF for pixel 0, 0x0 for pixel 1 -> alpha 255 then 0.
 * BC3: the same colour block behind an alpha block with a0 = 200,
 * a1 = 100 and indices 0 -> alpha 200 everywhere.
 * BC7: a mode 6 block of all-zero payload after the mode bit decodes
 * to a single colour with alpha; the value is not derivable by hand
 * here, so the check is that the four decoders agree with the loader's
 * own use of them -- the same static functions -- which the linkage
 * itself guarantees. BC7 is therefore checked only to run and to write
 * every pixel (a sentinel pattern is overwritten).
 * BGRA: the _bgra block decoders give the RGBA ones' bytes with red and
 * blue swapped, over many random blocks.
 * Whole images: random BC1/BC2/BC3 DDS files, with edges (sizes not a
 * multiple of 4), decoded by rdds_process_image for an RGBA and for a
 * BGRA driver, each pixel checked against the block decoders. The
 * loader's fast paths have their own fused decoders; they must agree
 * with these texel for texel (a BC3 alpha ramp once truncated on the
 * RGBA path and rounded on the BGRA one).
 */

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include <formats/rdds.h>
#include <formats/image.h>

typedef void (*block_fn)(const void *block, void *out, int pitch);

static const char *yuv_extra_names[] = { "AYUV", "Y410", "Y416", "NV12", "P010", "P016" };

static uint32_t rnd_state = 0x12345678u;
static uint8_t rnd8(void)
{
   rnd_state = rnd_state * 1664525u + 1013904223u;
   return (uint8_t)(rnd_state >> 24);
}

static void put32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* A DDS file of random blocks: a 128-byte header, then the blocks */
static uint8_t *make_dds(unsigned w, unsigned h, const char *fourcc,
      unsigned block_size, size_t *len)
{
   size_t   n = (size_t)((w + 3) / 4) * ((h + 3) / 4) * block_size, i;
   uint8_t *d = (uint8_t*)calloc(1, 128 + n);
   memcpy(d, "DDS ", 4);
   put32(d + 4, 124);
   put32(d + 8, 0x1007 | 0x80000); /* caps, height, width, pixelformat, linear size */
   put32(d + 12, h);
   put32(d + 16, w);
   put32(d + 20, (uint32_t)n);
   put32(d + 28, 1);
   put32(d + 76, 32);
   put32(d + 80, 4);                 /* DDPF_FOURCC */
   memcpy(d + 84, fourcc, 4);
   put32(d + 108, 0x1000);           /* DDSCAPS_TEXTURE */
   for (i = 0; i < n; i++)
      d[128 + i] = rnd8();
   *len = 128 + n;
   return d;
}

/* rdds_process_image to the end; NULL on failure */
static uint32_t *decode_image(uint8_t *dds, size_t len, bool rgba,
      unsigned *w, unsigned *h)
{
   rdds_t *r   = rdds_alloc();
   void   *buf = NULL;
   int     ret;
   rdds_set_buf_ptr(r, dds);
   do
      ret = rdds_process_image(r, &buf, len, w, h, rgba);
   while (ret == IMAGE_PROCESS_NEXT);
   rdds_free(r);
   if (ret != IMAGE_PROCESS_END)
   {
      free(buf);
      return NULL;
   }
   return (uint32_t*)buf;
}

/* Every pixel of the image, decoded for an RGBA or a BGRA driver, is the
 * block decoder's texel: A<<24|B<<16|G<<8|R, or A<<24|R<<16|G<<8|B */
static int check_image(const char *name, const char *fourcc,
      unsigned block_size, block_fn dec, unsigned w, unsigned h)
{
   size_t    len;
   uint8_t  *dds = make_dds(w, h, fourcc, block_size, &len);
   unsigned  bx, by, bw = (w + 3) / 4, bh = (h + 3) / 4, iw, ih;
   uint32_t *img[2];
   int       mode, bad = 0;

   img[0] = decode_image(dds, len, true,  &iw, &ih);
   img[1] = decode_image(dds, len, false, &iw, &ih);
   if (!img[0] || !img[1] || iw != w || ih != h)
      bad = -1;
   for (by = 0; bad >= 0 && by < bh; by++)
      for (bx = 0; bx < bw; bx++)
      {
         uint8_t  t[64];
         unsigned x, y;
         dec(dds + 128 + ((size_t)by * bw + bx) * block_size, t, 16);
         for (y = 0; y < 4; y++)
            for (x = 0; x < 4; x++)
            {
               unsigned       px = bx * 4 + x, py = by * 4 + y;
               const uint8_t *p  = t + (y * 4 + x) * 4;
               uint32_t       want[2];
               if (px >= w || py >= h)
                  continue;
               want[0] = ((uint32_t)p[3] << 24) | ((uint32_t)p[2] << 16)
                       | ((uint32_t)p[1] << 8) | p[0];
               want[1] = ((uint32_t)p[3] << 24) | ((uint32_t)p[0] << 16)
                       | ((uint32_t)p[1] << 8) | p[2];
               for (mode = 0; mode < 2; mode++)
                  if (img[mode][(size_t)py * w + px] != want[mode])
                     bad++;
            }
      }
   printf("  %s: %s %ux%u image, RGBA and BGRA, as the block decoder (%d wrong)\n",
         bad == 0 ? "ok" : "FAIL", name, w, h, bad);
   free(img[0]);
   free(img[1]);
   free(dds);
   return bad == 0;
}

static int px(const uint8_t *out, int i, int r, int g, int b, int a)
{
   const uint8_t *p = out + i * 4;
   return p[0] == r && p[1] == g && p[2] == b && p[3] == a;
}

static uint8_t *make_uncompressed(unsigned w, unsigned h,
      const uint32_t *format, unsigned padding, size_t *len)
{
   unsigned bytes = format[0] / 8;
   size_t pitch = (size_t)w * bytes + padding;
   uint8_t *dds = (uint8_t*)malloc(128 + pitch * h);
   unsigned x, y, b;
   if (!dds)
      return NULL;
   memset(dds, 0, 128);
   memset(dds + 128, 0xA5, pitch * h);
   memcpy(dds, "DDS ", 4);
   put32(dds + 4, 124);
   put32(dds + 8, 0x100F); /* DDSD_PITCH */
   put32(dds + 12, h);
   put32(dds + 16, w);
   put32(dds + 20, (uint32_t)pitch);
   put32(dds + 76, 32);
   put32(dds + 80, format[1]);
   put32(dds + 88, format[0]);
   for (b = 0; b < 4; b++)
      put32(dds + 92 + b * 4, format[2 + b]);
   put32(dds + 108, 0x1000);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
         for (b = 0; b < bytes; b++)
            dds[128 + (size_t)y * pitch + (size_t)x * bytes + b]
                  = (uint8_t)(x * 29 + y * 71 + b * 43);
   *len = 128 + pitch * h;
   return dds;
}

static int check_pitch(void)
{
   static const uint32_t formats[][6] = {
      {8, 0x20000, 0xFF, 0, 0, 0}, /* L8, byte lookup */
      {8, 0x40, 0xE0, 0x1C, 3, 0}, /* R3G3B2 */
      {16, 0x40, 0xF800, 0x7E0, 0x1F, 0}, /* RGB565, word lookup */
      {16, 0x20001, 0xFF, 0, 0, 0xFF00}, /* A8L8 */
      {24, 0x40, 0xFF0000, 0xFF00, 0xFF, 0}, /* byte shuffle */
      {32, 0x41, 0xFF0000, 0xFF00, 0xFF, 0xFF000000},
      {32, 0x41, 0x3FF, 0xFFC00, 0x3FF00000, 0xC0000000} /* scalar */
   };
   static const unsigned widths[] = {1, 3, 129};
   static const unsigned heights[] = {1, 3, 129};
   static const unsigned pads[] = {0, 1, 7, 16};
   unsigned f, wi, hi, pi, mode, tail, cases = 0, bad = 0;
   for (f = 0; f < sizeof(formats) / sizeof(formats[0]); f++)
      for (wi = 0; wi < 3; wi++)
         for (hi = 0; hi < 3; hi++)
            for (pi = 0; pi < 4; pi++)
            {
               unsigned w = widths[wi], h = heights[hi];
               size_t packed_len, padded_len;
               uint8_t *packed = make_uncompressed(w, h, formats[f],
                     0, &packed_len);
               uint8_t *padded = make_uncompressed(w, h, formats[f],
                     pads[pi], &padded_len);
               if (!packed || !padded)
                  exit(2);
               for (mode = 0; mode < 2; mode++)
               {
                  unsigned iw = 0, ih = 0;
                  uint32_t *want = decode_image(packed, packed_len,
                        mode != 0, &iw, &ih);
                  for (tail = 0; tail < 2; tail++)
                  {
                     size_t len = padded_len - (tail ? pads[pi] : 0);
                     uint32_t *got = decode_image(padded, len,
                           mode != 0, &iw, &ih);
                     if (!want || !got || iw != w || ih != h
                           || memcmp(want, got, (size_t)w * h * 4))
                        bad++;
                     free(got);
                     cases++;
                  }
                  free(want);
               }
               /* A missing final texel byte must fail before decoding. */
               {
                  unsigned iw = 0, ih = 0;
                  uint32_t *got = decode_image(padded,
                        padded_len - pads[pi] - 1, true, &iw, &ih);
                  if (got)
                     bad++;
                  free(got);
               }
               free(packed);
               free(padded);
            }
   /* Reject impossible pitches. Ignore the field without DDSD_PITCH,
    * including a stray linear-size value on an uncompressed surface. */
   for (mode = 0; mode < 5; mode++)
   {
      size_t len;
      unsigned w = 0, h = 0;
      uint8_t *dds = make_uncompressed(3, 3, formats[4], 0, &len);
      uint32_t *got;
      put32(dds + 20, mode == 0 ? 0 : (mode == 1 ? 8 : 0xFFFFFFFFu));
      if (mode >= 3)
         put32(dds + 8, mode == 3 ? 0x1007 : 0x81007);
      got = decode_image(dds, len, true, &w, &h);
      if ((mode < 3 && got) || (mode >= 3 && !got))
         bad++;
      free(got);
      free(dds);
   }
   {
      size_t len;
      unsigned w, h;
      uint8_t *dds = make_dds(4, 4, "DXT1", 8, &len);
      uint32_t *got;
      put32(dds + 8, 0x100F);
      put32(dds + 20, 1); /* DDSD_PITCH has no meaning for BC blocks. */
      got = decode_image(dds, len, true, &w, &h);
      if (!got)
         bad++;
      free(got);
      free(dds);
   }
   printf("  %s: DDS row pitch, %u comparisons, %u failures\n",
         bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static uint8_t *make_dx10(const uint8_t *legacy, size_t len,
      uint32_t dxgi, uint32_t alpha)
{
   uint8_t *dds = (uint8_t*)malloc(len + 20);
   if (!dds)
      exit(2);
   memcpy(dds, legacy, 128);
   memset(dds + 128, 0, 20);
   memcpy(dds + 148, legacy + 128, len - 128);
   put32(dds + 80, 4);
   memcpy(dds + 84, "DX10", 4);
   memset(dds + 88, 0xA5, 20); /* DXGI overrides legacy depth/masks. */
   put32(dds + 128, dxgi);
   put32(dds + 132, 3); /* TEXTURE2D */
   put32(dds + 140, 1);
   put32(dds + 144, alpha);
   return dds;
}

static uint32_t straight_alpha(uint32_t pixel)
{
   unsigned alpha = pixel >> 24;
   uint32_t result = pixel & 0xFF000000u;
   unsigned shift;
   if (!alpha)
      return 0;
   for (shift = 0; shift < 24; shift += 8)
   {
      double channel = (double)((pixel >> shift) & 255) * 255.0 / alpha;
      unsigned value = channel >= 255.0 ? 255 : (unsigned)(channel + 0.5);
      result |= (uint32_t)value << shift;
   }
   return result;
}

static uint32_t straight_rgb10(const uint8_t *p, bool rgba)
{
   uint32_t raw = (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
   unsigned a = raw >> 30, c;
   uint32_t result = (uint32_t)(a * 85) << 24;
   if (!a)
      return 0;
   for (c = 0; c < 3; c++)
   {
      double channel = (double)((raw >> (c * 10)) & 1023)
            * 3.0 * 255.0 / (1023.0 * a);
      unsigned value = channel >= 255.0 ? 255 : (unsigned)(channel + 0.5);
      unsigned shift = (rgba ? c : 2 - c) * 8;
      result |= (uint32_t)value << shift;
   }
   return result;
}

static int check_dx10_uncompressed(void)
{
   /* DXGI codes and their legacy mask equivalents, not encoder defaults. */
   static const uint32_t formats[][7] = {
      {28, 32, 0x41, 0xFF, 0xFF00, 0xFF0000, 0xFF000000},
      {29, 32, 0x41, 0xFF, 0xFF00, 0xFF0000, 0xFF000000},
      {87, 32, 0x41, 0xFF0000, 0xFF00, 0xFF, 0xFF000000},
      {91, 32, 0x41, 0xFF0000, 0xFF00, 0xFF, 0xFF000000},
      {88, 32, 0x40, 0xFF0000, 0xFF00, 0xFF, 0},
      {93, 32, 0x40, 0xFF0000, 0xFF00, 0xFF, 0},
      {24, 32, 0x41, 0x3FF, 0xFFC00, 0x3FF00000, 0xC0000000},
      {85, 16, 0x40, 0xF800, 0x7E0, 0x1F, 0},
      {86, 16, 0x41, 0x7C00, 0x3E0, 0x1F, 0x8000},
      {115, 16, 0x41, 0xF00, 0xF0, 0xF, 0xF000},
      {191, 16, 0x41, 0xF000, 0xF00, 0xF0, 0xF},
      {61, 8, 0x40, 0xFF, 0, 0, 0},
      {49, 16, 0x40, 0xFF, 0xFF00, 0, 0},
      {56, 16, 0x40, 0xFFFF, 0, 0, 0},
      {35, 32, 0x40, 0xFFFF, 0xFFFF0000, 0, 0},
      {65, 8, 0x41, 0, 0, 0, 0xFF}
   };
   static const uint32_t alphas[] = {0, 1, 2, 3};
   static const unsigned sizes[][2] = {{1, 1}, {3, 5}, {129, 129}};
   unsigned f, a, sz, pad, order, cases = 0, bad = 0;
   for (f = 0; f < sizeof(formats) / sizeof(formats[0]); f++)
      for (a = 0; a < 4; a++)
         for (sz = 0; sz < 3; sz++)
            for (pad = 0; pad < 2; pad++)
            {
               size_t len;
               unsigned w = sizes[sz][0], h = sizes[sz][1];
               uint8_t *legacy = make_uncompressed(w, h, formats[f] + 1,
                     pad ? 7 : 0, &len);
               uint8_t *dds;
               if (!legacy)
                  exit(2);
               dds = make_dx10(legacy, len, formats[f][0], alphas[a]);
               for (order = 0; order < 2; order++)
               {
                  unsigned iw = 0, ih = 0;
                  uint32_t *want = decode_image(legacy, len,
                        order != 0, &iw, &ih);
                  uint32_t *got = decode_image(dds, len + 20,
                        order != 0, &iw, &ih);
                  unsigned i;
                  if (want && alphas[a] == 3)
                     for (i = 0; i < w * h; i++)
                        want[i] |= 0xFF000000u;
                  if (want && alphas[a] == 2)
                  {
                     for (i = 0; i < w * h; i++)
                        if (formats[f][0] == 24)
                           want[i] = straight_rgb10(legacy + 128
                                 + (size_t)(i / w) * (w * 4 + (pad ? 7 : 0))
                                 + (i % w) * 4, order != 0);
                        else
                           want[i] = straight_alpha(want[i]);
                  }
                  if (!want || !got || iw != w || ih != h
                        || memcmp(want, got, (size_t)w * h * 4))
                     bad++;
                  free(want);
                  free(got);
                  cases++;
               }
               /* Last pixel short, even with no final row padding. */
               {
                  unsigned iw, ih;
                  uint32_t *got = decode_image(dds,
                        len + 20 - (pad ? 7 : 0) - 1, true, &iw, &ih);
                  if (got)
                     bad++;
                  free(got);
               }
               free(dds);
               free(legacy);
            }
   {
      size_t len;
      unsigned i, w, h;
      uint8_t *legacy = make_uncompressed(3, 5, formats[0] + 1, 0, &len);
      uint8_t *dds = make_dx10(legacy, len, 28, 1);
      static const unsigned offsets[] = {128, 128, 132, 136, 140,
         140, 144, 144, 144};
      static const uint32_t values[] = {30, 2, 4, 4, 0, 2, 5, 4, 7};
      for (i = 128; i <= 148; i++)
      {
         uint32_t *got = decode_image(dds, i, true, &w, &h);
         if (got)
            bad++;
         free(got);
      }
      for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
      {
         uint32_t old;
         uint32_t *got;
         unsigned off = offsets[i];
         old = (uint32_t)dds[off] | ((uint32_t)dds[off + 1] << 8)
               | ((uint32_t)dds[off + 2] << 16)
               | ((uint32_t)dds[off + 3] << 24);
         put32(dds + off, values[i]);
         got = decode_image(dds, len + 20, true, &w, &h);
         if (got)
            bad++;
         free(got);
         put32(dds + off, old);
      }
      free(dds);
      free(legacy);
   }
   printf("  %s: DX10 uncompressed, %u comparisons, %u failures\n",
         bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static int check_premultiplied_pixels(void)
{
   static const uint8_t input[] = {
      32, 16, 8, 64, 0, 0, 0, 0, 200, 100, 50, 0,
      255, 0, 1, 1, 17, 83, 201, 255
   };
   static const uint8_t expected[] = {
      128, 64, 32, 64, 0, 0, 0, 0, 0, 0, 0, 0,
      255, 0, 255, 1, 17, 83, 201, 255
   };
   static const uint32_t format[] = {
      32, 0x41, 0xFF, 0xFF00, 0xFF0000, 0xFF000000u
   };
   size_t len;
   unsigned order, bad = 0;
   uint8_t *legacy = make_uncompressed(5, 1, format, 0, &len);
   uint8_t *dds;
   if (!legacy)
      exit(2);
   memcpy(legacy + 128, input, sizeof(input));
   dds = make_dx10(legacy, len, 28, 2);
   for (order = 0; order < 2; order++)
   {
      unsigned w, h, i;
      uint32_t *got = decode_image(dds, len + 20, order != 0, &w, &h);
      if (!got || w != 5 || h != 1)
         bad++;
      else
         for (i = 0; i < 5; i++)
         {
            const uint8_t *p = expected + i * 4;
            uint32_t want = ((uint32_t)p[3] << 24) | ((uint32_t)p[1] << 8)
                  | ((uint32_t)p[order ? 2 : 0] << 16) | p[order ? 0 : 2];
            if (got[i] != want)
               bad++;
         }
      free(got);
   }
   free(dds);
   free(legacy);
   printf("  %s: DX10 premultiplied alpha pixel values\n", bad ? "FAIL" : "ok");
   return !bad;
}

static int check_dx10_channels(void)
{
   static const uint32_t formats[][7] = {
      {61, 8, 0x40, 0xFF, 0, 0, 0},
      {49, 16, 0x40, 0xFF, 0xFF00, 0, 0},
      {56, 16, 0x40, 0xFFFF, 0, 0, 0},
      {35, 32, 0x40, 0xFFFF, 0xFFFF0000u, 0, 0},
      {65, 8, 0x41, 0, 0, 0, 0xFF}
   };
   static const unsigned samples[] = {0, 1, 128, 129, 32767, 32768, 65534, 65535};
   unsigned f, alpha, order, bad = 0, cases = 0;
   for (f = 0; f < 5; f++)
      for (alpha = 0; alpha < 4; alpha++)
      {
         size_t len;
         unsigned i, bytes = formats[f][1] / 8;
         uint8_t *legacy = make_uncompressed(8, 1, formats[f] + 1, 3, &len);
         uint8_t *dds;
         if (!legacy)
            exit(2);
         for (i = 0; i < 8; i++)
         {
            uint8_t *p = legacy + 128 + i * bytes;
            unsigned value = samples[i], other = 65535 - value;
            p[0] = (uint8_t)value;
            if (f == 1)
               p[1] = (uint8_t)other;
            if (f == 2 || f == 3)
               p[1] = (uint8_t)(value >> 8);
            if (f == 3)
            {
               p[2] = (uint8_t)other;
               p[3] = (uint8_t)(other >> 8);
            }
         }
         dds = make_dx10(legacy, len, formats[f][0], alpha);
         for (order = 0; order < 2; order++)
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len + 20 - 3, order != 0, &w, &h);
            if (!got || w != 8 || h != 1)
               bad++;
            else
               for (i = 0; i < 8; i++)
               {
                  unsigned value = samples[i], other = 65535 - value;
                  unsigned r = 0, g = 0, a = 255;
                  uint32_t want;
                  if (f < 2)
                     r = value & 255;
                  else if (f < 4)
                     r = value / 256;
                  if (f == 1)
                     g = other & 255;
                  if (f == 3)
                     g = other / 256;
                  if (f == 4 && alpha != 3)
                     a = value & 255;
                  want = ((uint32_t)a << 24) | ((uint32_t)g << 8)
                        | ((uint32_t)r << (order ? 0 : 16));
                  if (got[i] != want)
                     bad++;
               }
            free(got);
            cases++;
         }
         free(dds);
         free(legacy);
      }
   {
      static const unsigned refused[] = {33, 36, 38, 48, 50,
         52, 53, 55, 57, 59, 60, 62, 64};
      size_t len;
      uint8_t *legacy = make_uncompressed(1, 1, formats[3] + 1, 0, &len);
      uint8_t *dds = make_dx10(legacy, len, 35, 1);
      unsigned i, w, h;
      for (i = 0; i < sizeof(refused) / sizeof(refused[0]); i++)
      {
         uint32_t *got;
         put32(dds + 128, refused[i]);
         got = decode_image(dds, len + 20, true, &w, &h);
         if (got)
            bad++;
         free(got);
      }
      free(dds);
      free(legacy);
   }
   printf("  %s: DX10 R/RG/A channel values, %u comparisons, %u failures\n",
         bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static int check_legacy_alpha(void)
{
   static const uint32_t format[] = {8, 2, 0, 0, 0, 0xFF};
   static const unsigned sizes[][2] = {{1, 1}, {3, 5}, {257, 129}};
   static const unsigned pads[] = {0, 1, 7};
   unsigned sz, pad, noise, order, tail, cases = 0, bad = 0;
   for (sz = 0; sz < 3; sz++)
      for (pad = 0; pad < 3; pad++)
         for (noise = 0; noise < 2; noise++)
         {
            size_t len;
            unsigned w = sizes[sz][0], h = sizes[sz][1];
            uint8_t *dds = make_uncompressed(w, h, format, pads[pad], &len);
            if (!dds)
               exit(2);
            if (noise)
            {
               put32(dds + 92, 0xFF);
               put32(dds + 96, 0xFF);
               put32(dds + 100, 0xFF); /* Not colour masks in an alpha-only file. */
            }
            for (order = 0; order < 2; order++)
               for (tail = 0; tail < 2; tail++)
               {
                  unsigned iw = 0, ih = 0, x, y;
                  uint32_t *got = decode_image(dds, len - (tail ? pads[pad] : 0),
                        order != 0, &iw, &ih);
                  if (!got || iw != w || ih != h)
                     bad++;
                  else
                     for (y = 0; y < h; y++)
                        for (x = 0; x < w; x++)
                           if (got[(size_t)y * w + x]
                                 != (uint32_t)((x * 29 + y * 71) & 255) << 24)
                              bad++;
                  free(got);
                  cases++;
               }
            {
               unsigned iw, ih;
               uint32_t *got = decode_image(dds, len - pads[pad] - 1,
                     true, &iw, &ih);
               if (got)
                  bad++;
               free(got);
            }
            free(dds);
         }
   {
      static const unsigned offsets[] = {88, 88, 88, 104, 104, 104, 80};
      static const unsigned values[] = {4, 16, 32, 0, 15, 256, 1};
      size_t len;
      unsigned i, w, h;
      uint8_t *dds = make_uncompressed(3, 5, format, 0, &len);
      if (!dds)
         exit(2);
      for (i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
      {
         uint32_t *got;
         put32(dds + offsets[i], values[i]);
         got = decode_image(dds, len, true, &w, &h);
         if (got)
            bad++;
         free(got);
         put32(dds + 88, 8);
         put32(dds + 104, 255);
         put32(dds + 80, 2);
      }
      free(dds);
   }
   printf("  %s: legacy A8 alpha-only, %u comparisons, %u failures\n",
         bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static int check_a4b4g4r4(void)
{
   static const uint32_t format[] = {16,0x41,0xF000,0xF00,0xF0,0xF};
   size_t len;
   uint8_t *legacy = make_uncompressed(256, 256, format, 3, &len);
   unsigned value, alpha, order, bad = 0;
   if (!legacy) exit(2);
   for (value = 0; value < 65536; value++)
   {
      uint8_t *p = legacy + 128 + (value / 256) * 515 + (value % 256) * 2;
      p[0] = (uint8_t)value; p[1] = (uint8_t)(value >> 8);
   }
   for (alpha = 0; alpha < 4; alpha++)
   {
      uint8_t *dds = make_dx10(legacy, len, 191, alpha);
      for (order = 0; order < 2; order++)
      {
         unsigned w, h;
         uint32_t *got = decode_image(dds, len + 20 - 3, order != 0, &w, &h);
         if (!got || w != 256 || h != 256)
            bad++;
         else
            for (value = 0; value < 65536; value++)
            {
               unsigned a = value % 16, b = (value / 16) % 16;
               unsigned g = (value / 256) % 16, r = value / 4096;
               unsigned channels[3], c;
               uint32_t expected = (uint32_t)(alpha == 3 ? 255 : a * 17) << 24;
               channels[0] = r; channels[1] = g; channels[2] = b;
               for (c = 0; c < 3; c++)
               {
                  unsigned channel = channels[c] * 17;
                  unsigned shift = (order ? c : 2 - c) * 8;
                  if (alpha == 2)
                  {
                     double straight = a ? (double)channels[c] * 255.0 / a : 0.0;
                     channel = straight >= 255.0 ? 255 : (unsigned)(straight + 0.5);
                  }
                  expected |= (uint32_t)channel << shift;
               }
               if (got[value] != expected) bad++;
            }
         free(got);
      }
      free(dds);
   }
   free(legacy);
   printf("  %s: A4B4G4R4 all 65536 pixels, four alpha modes, two orders: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_snorm_channels(void)
{
   static const uint32_t formats[][6] = {
      {8,0x40,0xFF,0,0,0}, {16,0x40,0xFF,0xFF00,0,0}
   };
   unsigned two, alpha, order, bad = 0;
   for (two = 0; two < 2; two++)
   {
      size_t len;
      unsigned h = two ? 256 : 1, bytes = two ? 2 : 1, value;
      unsigned pitch = 256 * bytes + 3;
      uint8_t *legacy = make_uncompressed(256, h, formats[two], 3, &len);
      if (!legacy) exit(2);
      for (value = 0; value < 256 * h; value++)
      {
         uint8_t *p = legacy + 128 + (value / 256) * pitch + (value % 256) * bytes;
         p[0] = (uint8_t)value;
         if (two) p[1] = (uint8_t)(value / 256);
      }
      for (alpha = 0; alpha < (two ? 5u : 4u); alpha++)
      {
         size_t extra = alpha < 4 ? 20 : 0;
         uint8_t *dds;
         if (alpha < 4)
            dds = make_dx10(legacy, len, two ? 51 : 63, alpha);
         else
         {
            dds = legacy;
            put32(dds + 80, 0x80000); /* DDPF_BUMPDUDV */
         }
         for (order = 0; order < 2; order++)
         {
            unsigned w, ih;
            uint32_t *got = decode_image(dds, len + extra - 3, order != 0, &w, &ih);
            if (!got || w != 256 || ih != h) bad++;
            else
               for (value = 0; value < 256 * h; value++)
               {
                  int r = (int)(value % 256), g = two ? (int)(value / 256) : 0;
                  uint32_t expected;
                  if (r >= 128) r -= 256;
                  if (g >= 128) g -= 256;
                  if (r < -127) r = -127;
                  if (g < -127) g = -127;
                  expected = 0xFF000000u | ((uint32_t)(g + 128) << 8)
                        | ((uint32_t)(r + 128) << (order ? 0 : 16))
                        | (128u << (order ? 16 : 0));
                  if (got[value] != expected) bad++;
               }
            free(got);
         }
         {
            unsigned w, ih;
            uint32_t *got = decode_image(dds, len + extra - 4, true, &w, &ih);
            if (got) bad++;
            free(got);
         }
         if (alpha < 4) free(dds);
      }
      free(legacy);
   }
   printf("  %s: R8/RG8 SNORM and V8U8, all byte values/pairs: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static unsigned snorm16_reference(unsigned raw)
{
   double value = raw < 32768 ? (double)raw : (double)raw - 65536.0;
   int rounded;
   if (value < -32767.0) value = -32767.0;
   if (value < 0.0) rounded = -(int)(-value * 127.0 / 32767.0 + 0.5);
   else rounded = (int)(value * 127.0 / 32767.0 + 0.5);
   return (unsigned)(rounded + 128);
}

static int check_snorm16_channels(void)
{
   static const uint32_t formats[][6] = {
      {16,0x40,0xFFFF,0,0,0}, {32,0x40,0xFFFF,0xFFFF0000u,0,0}
   };
   unsigned two, alpha, order, bad = 0;
   for (two = 0; two < 2; two++)
   {
      size_t len;
      unsigned bytes = two ? 4 : 2, pitch = 256 * bytes + 3, value;
      uint8_t *legacy = make_uncompressed(256, 256, formats[two], 3, &len);
      if (!legacy) exit(2);
      for (value = 0; value < 65536; value++)
      {
         unsigned other = 65535 - value;
         uint8_t *p = legacy + 128 + (value / 256) * pitch + (value % 256) * bytes;
         p[0] = (uint8_t)value; p[1] = (uint8_t)(value >> 8);
         if (two) { p[2] = (uint8_t)other; p[3] = (uint8_t)(other >> 8); }
      }
      for (alpha = 0; alpha < (two ? 5u : 4u); alpha++)
      {
         size_t extra = alpha < 4 ? 20 : 0;
         uint8_t *dds;
         if (alpha < 4)
            dds = make_dx10(legacy, len, two ? 37 : 58, alpha);
         else
         {
            dds = legacy;
            put32(dds + 80, 0x80000); /* DDPF_BUMPDUDV */
         }
         for (order = 0; order < 2; order++)
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len + extra - 3, order != 0, &w, &h);
            if (!got || w != 256 || h != 256) bad++;
            else
               for (value = 0; value < 65536; value++)
               {
                  unsigned r = snorm16_reference(value);
                  unsigned g = two ? snorm16_reference(65535 - value) : 128;
                  uint32_t expected = 0xFF000000u | ((uint32_t)g << 8)
                        | ((uint32_t)r << (order ? 0 : 16))
                        | (128u << (order ? 16 : 0));
                  if (got[value] != expected) bad++;
               }
            free(got);
         }
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len + extra - 4, true, &w, &h);
            if (got) bad++;
            free(got);
         }
         if (alpha < 4) free(dds);
      }
      free(legacy);
   }
   printf("  %s: R16/RG16 SNORM and V16U16, all word values: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_xr_bias(void)
{
   static const uint32_t format[] = {32,0x41,0x3FF,0xFFC00,0x3FF00000,0xC0000000u};
   size_t len;
   uint8_t *legacy = make_uncompressed(256, 16, format, 3, &len);
   unsigned i, alpha, order, bad = 0;
   if (!legacy) exit(2);
   for (i = 0; i < 4096; i++)
   {
      unsigned code = i % 1024;
      uint32_t pixel = code | (((code + 17) % 1024) << 10)
            | ((1023 - code) << 20) | ((uint32_t)(i / 1024) << 30);
      put32(legacy + 128 + (i / 256) * 1027 + (i % 256) * 4, pixel);
   }
   for (alpha = 0; alpha < 4; alpha++)
   {
      uint8_t *dds = make_dx10(legacy, len, 89, alpha);
      for (order = 0; order < 2; order++)
      {
         unsigned w, h;
         uint32_t *got = decode_image(dds, len + 20 - 3, order != 0, &w, &h);
         if (!got || w != 256 || h != 16) bad++;
         else
            for (i = 0; i < 4096; i++)
            {
               unsigned code = i % 1024, a = i / 1024, c;
               unsigned channels[3];
               uint32_t expected = (uint32_t)(alpha == 3 ? 255 : a * 85) << 24;
               channels[0] = code; channels[1] = (code + 17) % 1024;
               channels[2] = 1023 - code;
               for (c = 0; c < 3; c++)
               {
                  /* Scale first to keep half-byte ties exact in double. */
                  double linear = ((double)channels[c] - 384.0) * 255.0 / 510.0;
                  unsigned channel, shift = (order ? c : 2 - c) * 8;
                  if (alpha == 2) linear = a ? linear * 3.0 / a : 0.0;
                  if (linear <= 0.0) channel = 0;
                  else if (linear >= 255.0) channel = 255;
                  else channel = (unsigned)(linear + 0.5);
                  expected |= (uint32_t)channel << shift;
               }
               if (got[i] != expected) bad++;
            }
         free(got);
      }
      {
         unsigned w, h;
         uint32_t *got = decode_image(dds, len + 20 - 4, true, &w, &h);
         if (got) bad++;
         free(got);
      }
      free(dds);
   }
   free(legacy);
   printf("  %s: XR RGB10A2, all channel codes/alpha values/modes: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_rgb_pairs(void)
{
   static const uint32_t format[] = {16,0x40,0xF800,0x7E0,0x1F,0};
   static const unsigned widths[] = {2, 6, 130};
   static const unsigned heights[] = {1, 3, 129};
   static const unsigned pads[] = {0, 1, 7, 16};
   unsigned f, wi, hi, pi, alpha, order, tail, cases = 0, bad = 0;
   for (f = 0; f < 2; f++)
      for (wi = 0; wi < 3; wi++)
         for (hi = 0; hi < 3; hi++)
            for (pi = 0; pi < 4; pi++)
            {
               unsigned w = widths[wi], h = heights[hi], y, pair;
               size_t len, pitch = (size_t)w * 2 + pads[pi];
               uint8_t *legacy = make_uncompressed(w, h, format, pads[pi], &len);
               if (!legacy) exit(2);
               for (y = 0; y < h; y++)
                  for (pair = 0; pair < w / 2; pair++)
                  {
                     uint8_t *p = legacy + 128 + (size_t)y * pitch + pair * 4;
                     unsigned red = f ? 1 : 0, green = red ^ 1u;
                     p[red] = (uint8_t)(pair * 29 + y * 71);
                     p[red + 2] = (uint8_t)(pair * 61 + y * 37);
                     p[green] = (uint8_t)(pair * 43 + y * 17);
                     p[green + 2] = (uint8_t)(255 - p[green]);
                  }
               for (alpha = 0; alpha < 6; alpha++)
               {
                  size_t extra = alpha < 4 ? 20 : 0;
                  uint8_t *dds;
                  if (alpha < 4)
                     dds = make_dx10(legacy, len, 68 + f, alpha);
                  else
                  {
                     unsigned field;
                     dds = legacy;
                     put32(dds + 80, 4); /* DDPF_FOURCC */
                     memcpy(dds + 84, f ? "GRGB" : "RGBG", 4);
                     /* FourCC selects the layout; mask fields are unused. */
                     for (field = 88; field <= 104; field += 4)
                        put32(dds + field, alpha == 4 ? 0 : 0xDEADBEEFu);
                  }
                  for (order = 0; order < 2; order++)
                     for (tail = 0; tail < 2; tail++)
                     {
                        unsigned iw, ih, x;
                        uint32_t *got = decode_image(dds,
                              len + extra - (tail ? pads[pi] : 0), order != 0, &iw, &ih);
                        if (!got || iw != w || ih != h) bad++;
                        else
                           for (y = 0; y < h; y++)
                              for (x = 0; x < w; x++)
                              {
                                 unsigned r = ((x / 2) * 29 + y * 71) & 255;
                                 unsigned b = ((x / 2) * 61 + y * 37) & 255;
                                 unsigned g = ((x / 2) * 43 + y * 17) & 255;
                                 uint32_t want;
                                 if (x & 1u) g = 255 - g;
                                 want = 0xFF000000u | ((uint32_t)g << 8)
                                       | ((uint32_t)r << (order ? 0 : 16))
                                       | ((uint32_t)b << (order ? 16 : 0));
                                 if (got[(size_t)y * w + x] != want) bad++;
                              }
                        cases++;
                        free(got);
                     }
                  {
                     unsigned iw, ih;
                     uint32_t *got = decode_image(dds,
                           len + extra - pads[pi] - 1, true, &iw, &ih);
                     if (got) bad++;
                     free(got);
                  }
                  if (alpha < 4) free(dds);
               }
               free(legacy);
            }
   for (f = 0; f < 2; f++)
   {
      unsigned mode;
      for (mode = 0; mode < 13; mode++)
      {
         size_t len;
         unsigned iw, ih;
         uint8_t *legacy = make_uncompressed(6, 3, format, 0, &len);
         uint8_t *dds = make_dx10(legacy, len, 68 + f, 0);
         uint32_t *got;
         switch (mode)
         {
            case 0: put32(dds + 16, 5); break;
            case 1: put32(dds + 20, 0); break;
            case 2: put32(dds + 20, 11); break;
            case 3: put32(dds + 20, 0xFFFFFFFFu); break;
            case 4: put32(dds + 132, 2); break;
            case 5: put32(dds + 136, 4); break;
            case 6: put32(dds + 140, 0); break;
            case 7: put32(dds + 140, 2); break;
            case 8: put32(dds + 144, 4); break;
            case 9: put32(dds + 144, 7); break;
            case 10: put32(dds + 16, 1); break;
            default:
               put32(dds + 8, mode == 11 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len + 20, true, &iw, &ih);
         if ((mode < 11 && got) || (mode >= 11 && !got)) bad++;
         free(got);
         free(dds);
         free(legacy);
      }
   }
   for (f = 0; f < 2; f++)
   {
      unsigned mode;
      for (mode = 0; mode < 8; mode++)
      {
         size_t len;
         unsigned iw, ih;
         uint8_t *dds = make_uncompressed(6, 3, format, 0, &len);
         uint32_t *got;
         put32(dds + 80, 4);
         memcpy(dds + 84, f ? "GRGB" : "RGBG", 4);
         switch (mode)
         {
            case 0: put32(dds + 16, 5); break;
            case 1: put32(dds + 16, 1); break;
            case 2: put32(dds + 20, 0); break;
            case 3: put32(dds + 20, 11); break;
            case 4: put32(dds + 20, 0xFFFFFFFFu); break;
            case 5: memcpy(dds + 84, "RGGB", 4); break;
            default:
               put32(dds + 8, mode == 6 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len, true, &iw, &ih);
         if ((mode < 6 && got) || (mode >= 6 && !got)) bad++;
         free(got);
         free(dds);
      }
   }
   printf("  %s: DX10/legacy RGBG/GRGB pairs, %u comparisons, %u failures\n",
         bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

/* Independent double reference for the documented fixed-point preview. */
static uint32_t yuv_reference(double y, double u, double v, unsigned order)
{
   double luma = ((double)y - 16.0) * (298.0 / 256.0);
   double cb = (double)u - 128.0, cr = (double)v - 128.0;
   double values[3];
   uint32_t result = 0xFF000000u;
   unsigned c;
   values[0] = luma + cr * (409.0 / 256.0);
   values[1] = luma - cb * (100.0 / 256.0) - cr * (208.0 / 256.0);
   values[2] = luma + cb * (516.0 / 256.0);
   for (c = 0; c < 3; c++)
   {
      unsigned value = values[c] <= 0.0 ? 0 : (values[c] >= 255.0 ? 255
            : (unsigned)(values[c] + 0.5));
      result |= (uint32_t)value << ((order ? c : 2 - c) * 8);
   }
   return result;
}

static uint32_t yuv16_reference(unsigned y, unsigned u, unsigned v,
      unsigned ten_bit, unsigned order)
{
   if (ten_bit) { y &= 0xFFC0; u &= 0xFFC0; v &= 0xFFC0; }
   return yuv_reference(y / 256.0, u / 256.0, v / 256.0, order);
}

static void yuv16_codes(unsigned value, unsigned set, unsigned raw[4])
{
   value &= 65535;
   raw[0] = value; raw[1] = (value + 257) & 65535;
   raw[2] = 65535 - value; raw[3] = (value + 32771) & 65535;
   if (set == 1) raw[1] = raw[3] = 32768;
   if (set == 2) { raw[0] = 4096; raw[2] = 60160; raw[1] = value; raw[3] = 65535 - value; }
   if (set == 3) { raw[0] = 32768; raw[2] = 32769; raw[1] = value; raw[3] = 32768; }
}

static int check_yuv_pairs(void)
{
   static const uint32_t formats[][6] = {
      {16,0x40,0xF800,0x7E0,0x1F,0}, {32,0x40,0,0,0,0}
   };
   static const char *names[] = { "YUY2", "UYVY", "Y210", "Y216" };
   static const unsigned widths[] = {2, 6, 130};
   static const unsigned heights[] = {1, 3, 129};
   static const unsigned pads[] = {0, 1, 7, 16};
   unsigned f, wi, hi, pi, alpha, order, tail, cases = 0, bad = 0;
   for (f = 0; f < 4; f++)
      for (wi = 0; wi < 3; wi++)
         for (hi = 0; hi < 3; hi++)
            for (pi = 0; pi < 4; pi++)
            {
               unsigned w = widths[wi], h = heights[hi], y, pair;
               size_t len, pitch = (size_t)w * (f >= 2 ? 4 : 2) + pads[pi];
               uint8_t *legacy = make_uncompressed(w, h, formats[f >= 2], pads[pi], &len);
               if (!legacy) exit(2);
               for (y = 0; y < h; y++)
                  for (pair = 0; pair < w / 2; pair++)
                  {
                     uint8_t *p = legacy + 128 + (size_t)y * pitch + pair * (f >= 2 ? 8 : 4);
                     if (f >= 2)
                     {
                        unsigned raw[4], c;
                        yuv16_codes(pair + y * (w / 2), 0, raw);
                        for (c = 0; c < 4; c++)
                        { p[c * 2] = (uint8_t)raw[c]; p[c * 2 + 1] = (uint8_t)(raw[c] >> 8); }
                     }
                     else
                     {
                        unsigned red = f ? 1 : 0, green = red ^ 1u;
                        p[red] = (uint8_t)(pair * 29 + y * 71);
                        p[red + 2] = (uint8_t)(pair * 61 + y * 37);
                        p[green] = (uint8_t)(pair * 43 + y * 17);
                        p[green + 2] = (uint8_t)(255 - p[green]);
                     }
                  }
               for (alpha = f == 1 ? 4 : 0; alpha < 6; alpha++)
               {
                  size_t extra = alpha < 4 ? 20 : 0;
                  uint8_t *dds;
                  if (alpha < 4)
                     dds = make_dx10(legacy, len, f >= 2 ? 106 + f : 107, alpha);
                  else
                  {
                     unsigned field;
                     dds = legacy;
                     put32(dds + 80, 4); /* DDPF_FOURCC */
                     memcpy(dds + 84, names[f], 4);
                     /* FourCC selects the layout; mask fields are unused. */
                     for (field = 88; field <= 104; field += 4)
                        put32(dds + field, alpha == 4 ? 0 : 0xDEADBEEFu);
                  }
                  for (order = 0; order < 2; order++)
                     for (tail = 0; tail < 2; tail++)
                     {
                        unsigned iw, ih, x;
                        uint32_t *got = decode_image(dds,
                              len + extra - (tail ? pads[pi] : 0), order != 0, &iw, &ih);
                        if (!got || iw != w || ih != h) bad++;
                        else
                           for (y = 0; y < h; y++)
                              for (x = 0; x < w; x++)
                              {
                                 uint32_t want;
                                 if (f >= 2)
                                 {
                                    unsigned raw[4];
                                    yuv16_codes(x / 2 + y * (w / 2), 0, raw);
                                    want = yuv16_reference(raw[(x & 1u) * 2], raw[1], raw[3], f == 2, order);
                                 }
                                 else
                                 {
                                    unsigned r = ((x / 2) * 29 + y * 71) & 255;
                                    unsigned b = ((x / 2) * 61 + y * 37) & 255;
                                    unsigned g = ((x / 2) * 43 + y * 17) & 255;
                                    want = yuv_reference((x & 1u) ? b : r, g, 255 - g, order);
                                 }
                                 if (got[(size_t)y * w + x] != want) bad++;
                              }
                        cases++;
                        free(got);
                     }
                  {
                     unsigned iw, ih;
                     uint32_t *got = decode_image(dds,
                           len + extra - pads[pi] - 1, true, &iw, &ih);
                     if (got) bad++;
                     free(got);
                  }
                  if (alpha < 4) free(dds);
               }
               free(legacy);
            }
   for (f = 0; f < 3; f++)
   {
      unsigned mode;
      for (mode = 0; mode < 13; mode++)
      {
         size_t len;
         unsigned iw, ih;
         uint8_t *legacy = make_uncompressed(6, 3, formats[f != 0], 0, &len);
         uint8_t *dds = make_dx10(legacy, len, 107 + f, 0);
         uint32_t *got;
         switch (mode)
         {
            case 0: put32(dds + 16, 5); break;
            case 1: put32(dds + 20, 0); break;
            case 2: put32(dds + 20, f ? 23 : 11); break;
            case 3: put32(dds + 20, 0xFFFFFFFFu); break;
            case 4: put32(dds + 132, 2); break;
            case 5: put32(dds + 136, 4); break;
            case 6: put32(dds + 140, 0); break;
            case 7: put32(dds + 140, 2); break;
            case 8: put32(dds + 144, 4); break;
            case 9: put32(dds + 144, 7); break;
            case 10: put32(dds + 16, 1); break;
            default:
               put32(dds + 8, mode == 11 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len + 20, true, &iw, &ih);
         if ((mode < 11 && got) || (mode >= 11 && !got)) bad++;
         free(got);
         free(dds);
         free(legacy);
      }
   }
   for (f = 0; f < 4; f++)
   {
      unsigned mode;
      for (mode = 0; mode < 9; mode++)
      {
         size_t len;
         unsigned iw, ih;
         uint8_t *dds = make_uncompressed(6, 3, formats[f >= 2], 0, &len);
         uint32_t *got;
         put32(dds + 80, 4);
         memcpy(dds + 84, names[f], 4);
         switch (mode)
         {
            case 0: put32(dds + 16, 5); break;
            case 1: put32(dds + 16, 1); break;
            case 2: put32(dds + 20, 0); break;
            case 3: put32(dds + 20, f >= 2 ? 23 : 11); break;
            case 4: put32(dds + 20, 0xFFFFFFFFu); break;
            case 5: memcpy(dds + 84, f >= 2 ? "Y212" : "YUV2", 4); break;
            case 6:
               put32(dds + 16, 0xFFFFFFFFu / (f >= 2 ? 4 : 2) + 1u);
               put32(dds + 12, 1); put32(dds + 8, 0x1007);
               break;
            default:
               put32(dds + 8, mode == 7 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len, true, &iw, &ih);
         if ((mode < 7 && got) || (mode >= 7 && !got)) bad++;
         free(got);
         free(dds);
      }
   }
   printf("  %s: DX10/legacy packed YUV pairs, %u comparisons, %u failures\n",
         bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static int check_yuv_codes(void)
{
   static const uint32_t format[] = {16,4,0,0,0,0};
   static const unsigned levels[] = {0,16,17,81,128,234,235,255};
   unsigned f, set, order, value, bad = 0;
   for (f = 0; f < 3; f++)
      for (set = 0; set <= sizeof(levels) / sizeof(levels[0]); set++)
      {
         size_t len, size;
         unsigned pitch = 1027, luma = f == 1 ? 1 : 0, chroma = luma ^ 1u;
         uint8_t *base = make_uncompressed(512, 256, format, 3, &len);
         uint8_t *dds;
         if (!base) exit(2);
         for (value = 0; value < 65536; value++)
         {
            uint8_t *q = base + 128 + (value / 256) * pitch + (value % 256) * 4;
            unsigned y = set < sizeof(levels) / sizeof(levels[0]) ? levels[set] : value & 255;
            q[luma] = (uint8_t)y; q[luma + 2] = (uint8_t)(255 - y);
            q[chroma] = (uint8_t)value; q[chroma + 2] = (uint8_t)(value >> 8);
         }
         if (f == 2) { dds = make_dx10(base, len, 107, 0); size = len + 20; }
         else { dds = base; memcpy(dds + 84, f ? "UYVY" : "YUY2", 4); size = len; }
         for (order = 0; order < 2; order++)
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, size - 3, order != 0, &w, &h);
            if (!got || w != 512 || h != 256) bad++;
            else
               for (value = 0; value < 65536; value++)
               {
                  unsigned y = set < sizeof(levels) / sizeof(levels[0]) ? levels[set] : value & 255;
                  unsigned u = value & 255, v = value >> 8;
                  if (got[value * 2] != yuv_reference(y, u, v, order)
                        || got[value * 2 + 1] != yuv_reference(255 - y, u, v, order)) bad++;
               }
            free(got);
         }
         if (dds != base) free(dds);
         free(base);
      }
   printf("  %s: YUY2/UYVY all chroma pairs, luma boundaries: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_yuv16_codes(void)
{
   static const uint32_t format[] = {32,4,0,0,0,0};
   unsigned f, set, mode, order, value, bad = 0;
   for (f = 0; f < 2; f++)
      for (set = 0; set < 4; set++)
      {
         size_t len;
         unsigned pitch = 2051;
         uint8_t *base = make_uncompressed(512, 256, format, 3, &len);
         if (!base) exit(2);
         for (value = 0; value < 65536; value++)
         {
            unsigned raw[4], c;
            uint8_t *q = base + 128 + (value / 256) * pitch + (value % 256) * 8;
            yuv16_codes(value, set, raw);
            for (c = 0; c < 4; c++)
            { q[c * 2] = (uint8_t)raw[c]; q[c * 2 + 1] = (uint8_t)(raw[c] >> 8); }
         }
         for (mode = 0; mode < 5; mode++)
         {
            size_t size = mode == 4 ? len : len + 20;
            uint8_t *dds = mode == 4 ? base : make_dx10(base, len, 108 + f, mode);
            if (mode == 4)
            {
               unsigned field;
               memcpy(dds + 84, f ? "Y216" : "Y210", 4);
               for (field = 88; field <= 104; field += 4) put32(dds + field, 0);
            }
            for (order = 0; order < 2; order++)
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, size - 3, order != 0, &w, &h);
               if (!got || w != 512 || h != 256) bad++;
               else
                  for (value = 0; value < 65536; value++)
                  {
                     unsigned raw[4];
                     yuv16_codes(value, set, raw);
                     if (got[value * 2] != yuv16_reference(raw[0], raw[1], raw[3], !f, order)
                           || got[value * 2 + 1] != yuv16_reference(raw[2], raw[1], raw[3], !f, order)) bad++;
                  }
               free(got);
            }
            if (dds != base) free(dds);
         }
         free(base);
      }
   printf("  %s: Y210/Y216 all component words and padding bits: %u failures\n", bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_yuv_vectors(void)
{
   static const uint32_t formats[][6] = { {16,4,0,0,0,0}, {32,4,0,0,0,0} };
   static const unsigned samples[][6] = {
      {16,235,128,128,0x000000,0xFFFFFF},
      {81,81,90,240,0xFF0000,0xFF0000},
      {145,145,54,34,0x00FF01,0x00FF01},
      {41,41,240,110,0x0000FF,0x0000FF}
   };
   unsigned f, order, pair, bad = 0;
   for (f = 0; f < 5; f++)
   {
      size_t len, size;
      uint8_t *base = make_uncompressed(8, 1, formats[f >= 3], 0, &len), *dds;
      unsigned luma = f == 1 ? 1 : 0;
      if (!base) exit(2);
      for (pair = 0; pair < 4; pair++)
      {
         uint8_t *q = base + 128 + pair * (f >= 3 ? 8 : 4);
         if (f >= 3)
         {
            unsigned c, indexes[4] = {0,2,1,3};
            for (c = 0; c < 4; c++)
            { q[c * 2] = 0; q[c * 2 + 1] = (uint8_t)samples[pair][indexes[c]]; }
            continue;
         }
         q[luma] = (uint8_t)samples[pair][0];
         q[luma + 2] = (uint8_t)samples[pair][1];
         q[luma ^ 1u] = (uint8_t)samples[pair][2];
         q[(luma ^ 1u) + 2] = (uint8_t)samples[pair][3];
      }
      if (f >= 2) { dds = make_dx10(base, len, 105 + f, 0); size = len + 20; }
      else { dds = base; memcpy(dds + 84, f ? "UYVY" : "YUY2", 4); size = len; }
      for (order = 0; order < 2; order++)
      {
         unsigned w, h, x;
         uint32_t *got = decode_image(dds, size, order != 0, &w, &h);
         if (!got || w != 8 || h != 1) bad++;
         else
            for (x = 0; x < 8; x++)
            {
               uint32_t rgb = samples[x / 2][4 + (x & 1u)];
               uint32_t want = 0xFF000000u | (order ? ((rgb & 255) << 16)
                     | (rgb & 0xFF00) | (rgb >> 16) : rgb);
               if (got[x] != want) bad++;
            }
         free(got);
      }
      if (dds != base) free(dds);
      free(base);
   }
   printf("  %s: packed YUV black/white/colour vectors: %u failures\n", bad ? "FAIL" : "ok", bad);
   return !bad;
}

static void yuv_alpha_codes(unsigned f, unsigned value, unsigned set, unsigned raw[4])
{
   static const unsigned a8[] = {0,1,2,127,128,254,255};
   static const unsigned a16[] = {0,1,255,256,32767,32768,65534,65535};
   unsigned limit = f == 0 ? 255 : (f == 1 ? 1023 : 65535);
   raw[0] = value & limit;
   raw[1] = f == 0 ? value >> 8 : (value * 73 + 17) & limit;
   raw[2] = limit - raw[1];
   raw[3] = f == 0 ? (set < 7 ? a8[set] : value >> 8)
         : (f == 1 ? (set < 4 ? set : value & 3) : (set < 8 ? a16[set] : value));
}

static uint32_t yuv_alpha_reference(unsigned f, const unsigned raw[4],
      unsigned mode, unsigned order)
{
   unsigned unit = f == 0 ? 1 : (f == 1 ? 4 : 256);
   unsigned amax = f == 0 ? 255 : (f == 1 ? 3 : 65535);
   unsigned a = mode == 3 ? amax : raw[3], c;
   double luma = 298.0 * ((double)raw[0] - 16.0 * unit);
   double u = (double)raw[1] - 128.0 * unit, v = (double)raw[2] - 128.0 * unit;
   double rgb[3];
   uint32_t result = (uint32_t)((double)a * 255.0 / amax + 0.5) << 24;
   rgb[0] = luma + 409.0 * v;
   rgb[1] = luma - 100.0 * u - 208.0 * v;
   rgb[2] = luma + 516.0 * u;
   for (c = 0; c < 3; c++)
   {
      double value = mode == 2 ? (a ? rgb[c] * amax / (256.0 * unit * a) : 0.0)
            : rgb[c] / (256.0 * unit);
      unsigned channel = value <= 0.0 ? 0 : (value >= 255.0 ? 255 : (unsigned)(value + 0.5));
      result |= (uint32_t)channel << ((order ? c : 2 - c) * 8);
   }
   return result;
}

static void yuv_alpha_store(uint8_t *p, unsigned f, const unsigned raw[4])
{
   if (f == 0) { p[0] = (uint8_t)raw[2]; p[1] = (uint8_t)raw[1]; p[2] = (uint8_t)raw[0]; p[3] = (uint8_t)raw[3]; }
   else if (f == 1) put32(p, raw[1] | (raw[0] << 10) | (raw[2] << 20) | ((uint32_t)raw[3] << 30));
   else { put32(p, raw[1] | ((uint32_t)raw[0] << 16)); put32(p + 4, raw[2] | ((uint32_t)raw[3] << 16)); }
}

static int check_yuv_alpha(void)
{
   static const uint32_t formats[][6] = { {32,4,0,0,0,0}, {64,4,0,0,0,0} };
   unsigned f, set, mode, order, value, bad = 0, cases = 0;
   for (f = 0; f < 3; f++)
      for (set = 0; set < (f == 0 ? 8u : (f == 1 ? 5u : 9u)); set++)
      {
         unsigned w = f == 1 ? 32 : 256, h = w, bytes = f == 2 ? 8 : 4;
         unsigned pitch = w * bytes + 3;
         size_t len;
         uint8_t *base = make_uncompressed(w, h, formats[f == 2], 3, &len);
         if (!base) exit(2);
         for (value = 0; value < w * h; value++)
         {
            unsigned raw[4];
            yuv_alpha_codes(f, value, set, raw);
            yuv_alpha_store(base + 128 + (value / w) * pitch + (value % w) * bytes, f, raw);
         }
         for (mode = 0; mode < 5; mode++)
         {
            size_t size = mode == 4 ? len : len + 20;
            uint8_t *dds = mode == 4 ? base : make_dx10(base, len, 100 + f, mode);
            if (mode == 4) memcpy(dds + 84, yuv_extra_names[f], 4);
            for (order = 0; order < 2; order++)
            {
               unsigned iw, ih;
               uint32_t *got = decode_image(dds, size - 3, order != 0, &iw, &ih);
               if (!got || iw != w || ih != h) bad++;
               else for (value = 0; value < w * h; value++)
               {
                  unsigned raw[4];
                  yuv_alpha_codes(f, value, set, raw);
                  if (got[value] != yuv_alpha_reference(f, raw, mode, order)) bad++;
               }
               cases++; free(got);
            }
            {
               unsigned iw, ih;
               uint32_t *got = decode_image(dds, size - 4, true, &iw, &ih);
               if (got) bad++;
               free(got);
            }
            if (dds != base) free(dds);
         }
         free(base);
      }
   printf("  %s: AYUV/Y410/Y416 codes and alpha, %u fixtures: %u failures\n", bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static int check_yuv_alpha_vectors(void)
{
   static const uint32_t formats[][6] = { {32,4,0,0,0,0}, {64,4,0,0,0,0} };
   /* Red and grey, with literal on-disk words independent of the fixture encoder. */
   static const uint32_t words[][4] = {
      {0x80515AF0u,0x80518080u,0,0}, {0xBC051168u,0xA0051200u,0,0},
      {0x51005A00u,0x8000F000u,0x51008000u,0x80008000u}
   };
   unsigned f, mode, order, bad = 0;
   for (f = 0; f < 3; f++)
   {
      size_t len;
      unsigned word;
      uint8_t *base = make_uncompressed(2, 1, formats[f == 2], 0, &len);
      if (!base) exit(2);
      for (word = 0; word < (f == 2 ? 4u : 2u); word++) put32(base + 128 + word * 4, words[f][word]);
      for (mode = 0; mode < 5; mode++)
      {
         uint8_t *dds = mode == 4 ? base : make_dx10(base, len, 100 + f, mode);
         if (mode == 4) memcpy(dds + 84, yuv_extra_names[f], 4);
         for (order = 0; order < 2; order++)
         {
            unsigned w, h, alpha = mode == 3 ? 255 : (f == 1 ? 170 : 128);
            unsigned grey = mode == 2 ? (f == 1 ? 113 : 151) : 76;
            uint32_t *got = decode_image(dds, len + (mode == 4 ? 0 : 20), order != 0, &w, &h);
            uint32_t red = ((uint32_t)alpha << 24) | (order ? 0xFFu : 0xFF0000u);
            uint32_t neutral = ((uint32_t)alpha << 24) | (grey * 0x010101u);
            if (!got || w != 2 || h != 1 || got[0] != red || got[1] != neutral) bad++;
            free(got);
         }
         if (dds != base) free(dds);
      }
      free(base);
   }
   printf("  %s: packed YUV alpha literal colour vectors: %u failures\n", bad ? "FAIL" : "ok", bad);
   return !bad;
}

static unsigned yuv_planar_luma(unsigned f, unsigned x, unsigned y)
{
   return f == 0 ? (x * 29 + y * 71) & 255 : (x * 257 + y * 1009 + 31) & 65535;
}

static void yuv_planar_chroma(unsigned f, unsigned x, unsigned y, unsigned *u, unsigned *v)
{
   unsigned mask = f == 0 ? 255 : 65535;
   *u = (x * 73 + y * 139 + 17) & mask;
   *v = (x * 257 + y * 61 + 32771) & mask;
}

static uint8_t *make_yuv_planar(unsigned f, unsigned w, unsigned h,
      unsigned pad, int exhaustive, size_t *len)
{
   static const uint32_t formats[][6] = { {8,4,0,0,0,0}, {16,4,0,0,0,0} };
   unsigned x, y, bytes = f == 0 ? 1 : 2, pitch = w * bytes + pad;
   uint8_t *dds = make_uncompressed(w, h + h / 2, formats[f != 0], pad, len);
   if (!dds) exit(2);
   put32(dds + 12, h);
   memcpy(dds + 84, yuv_extra_names[f + 3], 4);
   for (y = 0; y < h; y++)
      for (x = 0; x < w; x++)
      {
         unsigned group = (y / 2) * (w / 2) + x / 2;
         unsigned code = exhaustive ? (group + (x & 1u) * 257 + (y & 1u) * 1009) & (f ? 65535 : 255)
               : yuv_planar_luma(f, x, y);
         uint8_t *p = dds + 128 + (size_t)y * pitch + x * bytes;
         p[0] = (uint8_t)code; if (f) p[1] = (uint8_t)(code >> 8);
      }
   for (y = 0; y < h / 2; y++)
      for (x = 0; x < w / 2; x++)
      {
         unsigned u, v, group = y * (w / 2) + x;
         uint8_t *q = dds + 128 + (size_t)(h + y) * pitch + x * bytes * 2;
         if (exhaustive) { u = group & (f ? 65535 : 255); v = f ? 65535 - group : group >> 8; }
         else yuv_planar_chroma(f, x, y, &u, &v);
         q[0] = (uint8_t)u; q[bytes] = (uint8_t)v;
         if (f) { q[1] = (uint8_t)(u >> 8); q[3] = (uint8_t)(v >> 8); }
      }
   return dds;
}

static int check_yuv_planar(void)
{
   static const unsigned widths[] = {2,6,258}, heights[] = {2,6,130}, pads[] = {0,1,7,16};
   unsigned f, wi, hi, pi, mode, order, tail, cases = 0, bad = 0;
   for (f = 0; f < 3; f++)
      for (wi = 0; wi < 3; wi++)
         for (hi = 0; hi < 3; hi++)
            for (pi = 0; pi < 4; pi++)
            {
               size_t len;
               unsigned w = widths[wi], h = heights[hi];
               uint8_t *base = make_yuv_planar(f, w, h, pads[pi], 0, &len);
               for (mode = 0; mode < 5; mode++)
               {
                  size_t size = mode == 4 ? len : len + 20;
                  uint8_t *dds = mode == 4 ? base : make_dx10(base, len, 103 + f, mode);
                  for (order = 0; order < 2; order++)
                     for (tail = 0; tail < 2; tail++)
                     {
                        unsigned iw, ih, x, y;
                        uint32_t *got = decode_image(dds, size - (tail ? pads[pi] : 0), order != 0, &iw, &ih);
                        if (!got || iw != w || ih != h) bad++;
                        else for (y = 0; y < h; y++)
                           for (x = 0; x < w; x++)
                           {
                              unsigned u, v, yy = yuv_planar_luma(f, x, y);
                              uint32_t want;
                              yuv_planar_chroma(f, x / 2, y / 2, &u, &v);
                              want = f ? yuv16_reference(yy, u, v, f == 1, order) : yuv_reference(yy, u, v, order);
                              if (got[(size_t)y * w + x] != want) bad++;
                           }
                        cases++; free(got);
                     }
                  {
                     unsigned iw, ih;
                     uint32_t *got = decode_image(dds, size - pads[pi] - 1, true, &iw, &ih);
                     if (got) bad++;
                     free(got);
                  }
                  if (dds != base) free(dds);
               }
               free(base);
            }
   printf("  %s: NV12/P010/P016 planes and strides, %u fixtures: %u failures\n", bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static int check_yuv_planar_codes(void)
{
   unsigned f, mode, order, bad = 0;
   for (f = 0; f < 3; f++)
   {
      size_t len;
      uint8_t *base = make_yuv_planar(f, 512, 512, 3, 1, &len);
      for (mode = 0; mode < 2; mode++)
      {
         size_t size = mode ? len : len + 20;
         uint8_t *dds = mode ? base : make_dx10(base, len, 103 + f, 0);
         for (order = 0; order < 2; order++)
         {
            unsigned w, h, x, y;
            uint32_t *got = decode_image(dds, size - 3, order != 0, &w, &h);
            if (!got || w != 512 || h != 512) bad++;
            else for (y = 0; y < 512; y++)
               for (x = 0; x < 512; x++)
               {
                  unsigned group = (y / 2) * 256 + x / 2;
                  unsigned yy = (group + (x & 1u) * 257 + (y & 1u) * 1009) & (f ? 65535 : 255);
                  unsigned u = group & (f ? 65535 : 255), v = f ? 65535 - group : group >> 8;
                  uint32_t want = f ? yuv16_reference(yy, u, v, f == 1, order) : yuv_reference(yy, u, v, order);
                  if (got[(size_t)y * 512 + x] != want) bad++;
               }
            free(got);
         }
         if (dds != base) free(dds);
      }
      free(base);
   }
   printf("  %s: planar YUV all component words and padding bits: %u failures\n", bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_yuv_extra_headers(void)
{
   static const uint32_t formats[][6] = { {32,4,0,0,0,0}, {64,4,0,0,0,0} };
   unsigned f, legacy, mode, bad = 0;
   for (f = 0; f < 6; f++)
      for (legacy = 0; legacy < 2; legacy++)
         for (mode = 0; mode < 21; mode++)
         {
            size_t len, size;
            unsigned iw, ih, w = f >= 3 ? 4 : 3, h = w;
            unsigned bytes = f < 3 ? (f == 2 ? 8 : 4) : (f == 3 ? 1 : 2);
            uint8_t *base = f >= 3 ? make_yuv_planar(f - 3, w, h, 3, 0, &len)
                  : make_uncompressed(w, h, formats[f == 2], 3, &len);
            uint8_t *dds;
            uint32_t *got;
            if (f < 3) memcpy(base + 84, yuv_extra_names[f], 4);
            dds = legacy ? base : make_dx10(base, len, 100 + f, 0);
            size = len + (legacy ? 0 : 20);
            switch (mode)
            {
               case 0: put32(dds + 16, 0); break;
               case 1: put32(dds + 12, 0); break;
               case 2: put32(dds + 20, 0); break;
               case 3: put32(dds + 20, w * bytes - 1); break;
               case 4: put32(dds + 20, 0xFFFFFFFFu); break;
               case 5: put32(dds + 16, f >= 3 ? 3 : 0xFFFFFFFFu); break;
               case 6: put32(dds + 12, f >= 3 ? 3 : 0xFFFFFFFFu); break;
               case 7: size = (legacy ? 128 : 148) + (size_t)h * (w * bytes + 3) - 1; break;
               case 8: size = (legacy ? 128 : 148) + (size_t)h * (w * bytes + 3); break;
               case 9: put32(dds + 16, 0xFFFFFFFEu); put32(dds + 12, 2); break;
               case 10: put32(dds + 80, 4); if (legacy) memcpy(dds + 84, "YUV4", 4); else put32(dds + 128, 106); break;
               case 11: if (legacy) put32(dds + 80, 0); else put32(dds + 132, 2); break;
               case 12: if (legacy) size = 127; else put32(dds + 136, 4); break;
               case 13: if (legacy) size = 128; else put32(dds + 140, 0); break;
               case 14: if (legacy) size = 0; else put32(dds + 140, 2); break;
               case 15: if (legacy) put32(dds + 4, 123); else put32(dds + 144, 4); break;
               case 16: if (legacy) dds[0] = 0; else put32(dds + 144, 7); break;
               case 17: size -= 4; break;
               case 18: break;
               default:
                  /* Tightly pack rows before verifying that unflagged pitch is ignored. */
                  free(dds == base ? NULL : dds); free(base);
                  base = f >= 3 ? make_yuv_planar(f - 3, w, h, 0, 0, &len)
                        : make_uncompressed(w, h, formats[f == 2], 0, &len);
                  if (f < 3) memcpy(base + 84, yuv_extra_names[f], 4);
                  dds = legacy ? base : make_dx10(base, len, 100 + f, 0);
                  size = len + (legacy ? 0 : 20);
                  put32(dds + 8, mode == 19 ? 0x1007 : 0x81007);
                  put32(dds + 20, 0xFFFFFFFFu);
                  break;
            }
            got = decode_image(dds, size, true, &iw, &ih);
            /* Packed input has no separate UV plane, so cases 7/8 are valid. */
            if (((mode < 18 && !(f < 3 && (mode == 7 || mode == 8))) && got)
                  || ((mode >= 18 || (f < 3 && (mode == 7 || mode == 8))) && !got)) bad++;
            free(got); if (dds != base) free(dds); free(base);
         }
   printf("  %s: packed/planar YUV header bounds: %u failures\n", bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_r1(void)
{
   static const uint32_t format[] = {8,0x40,0xFF,0,0,0};
   static const unsigned widths[] = {1, 7, 8, 9, 129, 2048};
   static const unsigned heights[] = {1, 3, 256};
   static const unsigned pads[] = {0, 1, 7};
   unsigned wi, hi, pi, alpha, order, tail, cases = 0, bad = 0;
   for (wi = 0; wi < 6; wi++)
      for (hi = 0; hi < 3; hi++)
         for (pi = 0; pi < 3; pi++)
         {
            unsigned w = widths[wi], h = heights[hi];
            size_t len;
            uint8_t *legacy = make_uncompressed((w + 7) / 8, h, format,
                  pads[pi], &len);
            if (!legacy) exit(2);
            put32(legacy + 16, w);
            for (alpha = 0; alpha < 4; alpha++)
            {
               uint8_t *dds = make_dx10(legacy, len, 66, alpha);
               for (order = 0; order < 2; order++)
                  for (tail = 0; tail < 2; tail++)
                  {
                     unsigned iw, ih, x, y;
                     uint32_t *got = decode_image(dds,
                           len + 20 - (tail ? pads[pi] : 0), order != 0, &iw, &ih);
                     if (!got || iw != w || ih != h) bad++;
                     else
                        for (y = 0; y < h; y++)
                           for (x = 0; x < w; x++)
                           {
                              unsigned byte = ((x / 8) * 29 + y * 71) & 255;
                              unsigned mask = 128u / (1u << (x % 8));
                              unsigned red = (byte & mask) ? 255 : 0;
                              uint32_t want = 0xFF000000u
                                    | ((uint32_t)red << (order ? 0 : 16));
                              if (got[(size_t)y * w + x] != want) bad++;
                           }
                     cases++;
                     free(got);
                  }
               {
                  unsigned iw, ih;
                  uint32_t *got = decode_image(dds,
                        len + 20 - pads[pi] - 1, true, &iw, &ih);
                  if (got) bad++;
                  free(got);
               }
               free(dds);
            }
            free(legacy);
         }
   for (wi = 0; wi < 14; wi++)
   {
      size_t len;
      unsigned iw, ih;
      uint8_t *legacy = make_uncompressed(2, 3, format, 0, &len);
      uint8_t *dds = make_dx10(legacy, len, 66, 0);
      uint32_t *got;
      put32(dds + 16, 9);
      switch (wi)
      {
         case 0: put32(dds + 20, 0); break;
         case 1: put32(dds + 20, 1); break;
         case 2: put32(dds + 20, 0xFFFFFFFFu); break;
         case 3: put32(dds + 132, 2); break;
         case 4: put32(dds + 136, 4); break;
         case 5: put32(dds + 140, 0); break;
         case 6: put32(dds + 140, 2); break;
         case 7: put32(dds + 144, 4); break;
         case 8: put32(dds + 16, 0); break;
         case 9:
            put32(dds + 16, 0xFFFFFFFFu);
            put32(dds + 12, 0xFFFFFFFFu);
            break;
         case 10: put32(dds + 144, 7); break;
         case 11: /* Legacy mask-described 1bpp is not DXGI R1. */
            put32(dds + 80, 0x40);
            put32(dds + 88, 1);
            break;
         default:
            put32(dds + 8, wi == 12 ? 0x1007 : 0x81007);
            put32(dds + 20, 0xFFFFFFFFu);
            break;
      }
      got = decode_image(dds, len + 20, true, &iw, &ih);
      if ((wi < 12 && got) || (wi >= 12 && !got)) bad++;
      free(got);
      free(dds);
      free(legacy);
   }
   printf("  %s: DX10 R1_UNORM, %u comparisons, %u failures\n",
         bad ? "FAIL" : "ok", cases, bad);
   return !bad;
}

static int check_bump_headers(void)
{
   static const uint32_t formats[][6] = {
      {16,0x80000,0xFF,0xFF00,0,0},
      {32,0x80000,0xFFFF,0xFFFF0000u,0,0}
   };
   unsigned f, mode, bad = 0;
   for (f = 0; f < 2; f++)
      for (mode = 0; mode < 15; mode++)
      {
         size_t len;
         unsigned w, h;
         uint8_t *dds = make_uncompressed(3, 3, formats[f], 0, &len);
         uint32_t *got;
         switch (mode)
         {
            case 0: put32(dds + 88, 8); break;
            case 1: put32(dds + 88, 24); break;
            case 2: put32(dds + 92, 0); break;
            case 3: put32(dds + 96, 0); break;
            case 4: put32(dds + 100, 0xFF0000); break;
            case 5: put32(dds + 104, 0x8000); break;
            case 6: put32(dds + 80, 0x80001); break;
            case 7: put32(dds + 80, 0x80002); break;
            case 8: put32(dds + 80, 0x80040); break;
            case 9: put32(dds + 80, 0xA0000); break;
            case 10: put32(dds + 80, 0xC0000); break;
            case 11: put32(dds + 20, 0); break;
            case 12: put32(dds + 20, 3 * (formats[f][0] / 8) - 1); break;
            default:
               put32(dds + 8, mode == 13 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len, true, &w, &h);
         if ((mode < 13 && got) || (mode >= 13 && !got)) bad++;
         free(got);
         free(dds);
      }
   printf("  %s: legacy signed bump headers, %u failures\n", bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_rgba16(void)
{
   static const uint32_t format[] = {64,0x40,0,0,0,0};
   static const unsigned alphas[] = {0, 1, 255, 256, 32767, 32768, 65534, 65535};
   size_t len;
   unsigned value, ai, mode, order, bad = 0;
   uint8_t *legacy = make_uncompressed(256, 256, format, 3, &len);
   if (!legacy) exit(2);
   put32(legacy + 80, 4);
   put32(legacy + 84, 36);
   for (ai = 0; ai < 8; ai++)
   {
      for (value = 0; value < 65536; value++)
      {
         unsigned channels[4], c;
         uint8_t *p = legacy + 128 + (value / 256) * 2051 + (value % 256) * 8;
         channels[0] = value; channels[1] = 65535 - value;
         channels[2] = (value + 257) & 65535; channels[3] = alphas[ai];
         for (c = 0; c < 4; c++)
         {
            p[c * 2] = (uint8_t)channels[c];
            p[c * 2 + 1] = (uint8_t)(channels[c] >> 8);
         }
      }
      for (mode = 0; mode < 5; mode++)
      {
         size_t extra = mode == 4 ? 0 : 20;
         uint8_t *dds = mode == 4 ? legacy : make_dx10(legacy, len, 11, mode);
         for (order = 0; order < 2; order++)
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len + extra - 3, order != 0, &w, &h);
            if (!got || w != 256 || h != 256) bad++;
            else
               for (value = 0; value < 65536; value++)
               {
                  unsigned channels[3], c;
                  unsigned a = mode == 3 ? 65535 : alphas[ai];
                  uint32_t expected = (uint32_t)(a / 256) << 24;
                  channels[0] = value; channels[1] = 65535 - value;
                  channels[2] = (value + 257) & 65535;
                  for (c = 0; c < 3; c++)
                  {
                     unsigned channel = channels[c] / 256;
                     if (mode == 2)
                     {
                        double scaled = a ? (double)channels[c] * 255.0 / a : 0.0;
                        channel = scaled >= 255.0 ? 255 : (unsigned)(scaled + 0.5);
                     }
                     expected |= (uint32_t)channel << ((order ? c : 2 - c) * 8);
                  }
                  if (got[value] != expected) bad++;
               }
            free(got);
         }
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len + extra - 4, true, &w, &h);
            if (got) bad++;
            free(got);
         }
         if (mode != 4) free(dds);
      }
   }
   free(legacy);
   for (mode = 0; mode < 13; mode++)
   {
      size_t size;
      unsigned w, h;
      uint8_t *base = make_uncompressed(3, 3, format, 0, &size);
      uint8_t *dds = make_dx10(base, size, 11, 0);
      uint32_t *got;
      switch (mode)
      {
         case 0: put32(dds + 20, 0); break;
         case 1: put32(dds + 20, 23); break;
         case 2: put32(dds + 20, 0xFFFFFFFFu); break;
         case 3: put32(dds + 132, 2); break;
         case 4: put32(dds + 136, 4); break;
         case 5: put32(dds + 140, 2); break;
         case 6: put32(dds + 144, 4); break;
         case 7: put32(dds + 128, 12); break; /* UINT is distinct. */
         case 8:
            put32(dds + 16, 0x20000000u);
            put32(dds + 12, 1);
            put32(dds + 8, 0x1007);
            break;
         case 9:
            put32(dds + 80, 0x40); /* Mask-described 64bpp is unsupported. */
            put32(dds + 88, 64);
            break;
         case 10: put32(dds + 128, 14); break; /* SINT is distinct. */
         default:
            put32(dds + 8, mode == 11 ? 0x1007 : 0x81007);
            put32(dds + 20, 0xFFFFFFFFu);
            break;
      }
      got = decode_image(dds, size + 20, true, &w, &h);
      if ((mode < 11 && got) || (mode >= 11 && !got)) bad++;
      free(got); free(dds); free(base);
   }
   printf("  %s: RGBA16 UNORM, all channel words, alpha modes and legacy: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_compressed_edges(void)
{
   static const char *names[] = {"BC1", "BC2", "BC3"};
   static const char *fourcc[] = {"DXT1", "DXT3", "DXT5"};
   static const block_fn dec[] = {rdds_decode_block_bc1,
      rdds_decode_block_bc2, rdds_decode_block_bc3};
   unsigned f, w, h;
   int ok = 1;
   for (f = 0; f < 3; f++)
   {
      for (w = 1; w <= 9; w++)
         for (h = 1; h <= 9; h++)
            ok &= check_image(names[f], fourcc[f], f ? 16 : 8, dec[f], w, h);
      ok &= check_image(names[f], fourcc[f], f ? 16 : 8, dec[f], 1025, 129);
   }
   printf("  %s: BC1/BC2/BC3 interior, edge and sliced output\n", ok ? "ok" : "FAIL");
   return ok;
}

static unsigned half_code(unsigned value, unsigned channel, unsigned set)
{
   if (set == 0) return channel ? 65535 - value : value;
   if (set == 1) return channel ? 0x3C00 - (value % 0x3C01) : value % 0x3C01;
   if (set == 2) return value == 65535 ? (channel ? 0x4000 : 0x4400)
         : (channel ? 0x3800 : 0x3400);
   return value % 3 == 0 ? 0x7E00 : (value % 3 == 1 ? 0xFC00 : 0x8000);
}

static double half_reference(unsigned code)
{
   unsigned exp = (code >> 10) & 31, mantissa = code & 1023;
   if (code & 0x8000) return 0.0;
   if (exp == 31) return mantissa ? 0.0 : 65504.0;
   if (!exp) return ldexp((double)mantissa, -24);
   return ldexp((double)(1024 + mantissa), (int)exp - 25);
}

static int check_half_channels(void)
{
   static const uint32_t formats[][6] = {
      {16,0x40,0xFFFF,0,0,0}, {32,0x40,0xFFFF,0xFFFF0000u,0,0}
   };
   static const double peaks[] = {65504.0, 1.0, 4.0, 0.0};
   unsigned two, set, mode, order, value, bad = 0;
   for (two = 0; two < 2; two++)
      for (set = 0; set < 4; set++)
      {
         size_t len;
         unsigned bytes = two ? 4 : 2, pitch = 256 * bytes + 3;
         uint8_t *legacy = make_uncompressed(256, 256, formats[two], 3, &len);
         if (!legacy) exit(2);
         put32(legacy + 80, 4); put32(legacy + 84, 111 + two);
         for (value = 0; value < 65536; value++)
         {
            unsigned c;
            uint8_t *p = legacy + 128 + (value / 256) * pitch + (value % 256) * bytes;
            for (c = 0; c <= two; c++)
            {
               unsigned code = half_code(value, c, set);
               p[c * 2] = (uint8_t)code; p[c * 2 + 1] = (uint8_t)(code >> 8);
            }
         }
         for (mode = 0; mode < 5; mode++)
         {
            size_t extra = mode == 4 ? 0 : 20;
            uint8_t *dds = mode == 4 ? legacy : make_dx10(legacy, len, two ? 34 : 54, mode);
            for (order = 0; order < 2; order++)
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, len + extra - 3, order != 0, &w, &h);
               if (!got || w != 256 || h != 256) bad++;
               else
                  for (value = 0; value < 65536; value++)
                  {
                     unsigned c;
                     uint32_t expected = 0xFF000000u;
                     for (c = 0; c <= two; c++)
                     {
                        double v = half_reference(half_code(value, c, set));
                        unsigned channel;
                        if (peaks[set] > 1.0)
                           v = v * (1.0 + v / (peaks[set] * peaks[set])) / (1.0 + v);
                        channel = v >= 1.0 ? 255 : (unsigned)(v * 255.0 + 0.5);
                        expected |= (uint32_t)channel << (c ? 8 : (order ? 0 : 16));
                     }
                     if (got[value] != expected) bad++;
                  }
               free(got);
            }
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, len + extra - 4, true, &w, &h);
               if (got) bad++;
               free(got);
            }
            if (mode != 4) free(dds);
         }
         free(legacy);
      }
   for (two = 0; two < 2; two++)
      for (mode = 0; mode < 11; mode++)
      {
         size_t len;
         unsigned w, h;
         uint8_t *legacy = make_uncompressed(3, 3, formats[two], 0, &len);
         uint8_t *dds = make_dx10(legacy, len, two ? 34 : 54, 0);
         uint32_t *got;
         switch (mode)
         {
            case 0: put32(dds + 20, 0); break;
            case 1: put32(dds + 20, 3 * (two ? 4 : 2) - 1); break;
            case 2: put32(dds + 20, 0xFFFFFFFFu); break;
            case 3: put32(dds + 132, 2); break;
            case 4: put32(dds + 136, 4); break;
            case 5: put32(dds + 140, 2); break;
            case 6: put32(dds + 144, 4); break;
            case 7: put32(dds + 128, two ? 36 : 57); break;
            case 8:
               put32(dds + 84, 117); /* Reconstructed normals are distinct. */
               break;
            default:
               put32(dds + 8, mode == 9 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len + 20, true, &w, &h);
         if ((mode < 9 && got) || (mode >= 9 && !got)) bad++;
         free(got); free(dds); free(legacy);
      }
   printf("  %s: R16/RG16 half floats, all bit patterns, SDR/HDR/invalid: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static unsigned half_rgba_code(unsigned value, unsigned c, unsigned set)
{
   if (set == 0) return (value + c * 1021) & 65535;
   if (set == 1) return c == 3 ? 0x3800 : (value + c * 257) % 0x3C01;
   if (set == 2)
      return c == 3 ? 0x3400 : (value == 65535 ? 0x4400 - c * 1024 : 0x3800);
   return c == 3 ? value : 0x3800 - c * 1024;
}

static void half_rgba_reference(unsigned value, unsigned set, unsigned mode,
      double rgba[4])
{
   unsigned c;
   double a = mode == 3 ? 1.0 : half_reference(half_rgba_code(value, 3, set));
   for (c = 0; c < 3; c++)
   {
      double v = half_reference(half_rgba_code(value, c, set));
      if (mode == 2)
      {
         v = a > 0.0 ? v / a : 0.0;
         if (v > 65504.0) v = 65504.0;
      }
      rgba[c] = v;
   }
   rgba[3] = a > 1.0 ? 1.0 : a;
}

static int check_half_rgba(void)
{
   static const uint32_t format[] = {64,0x40,0,0,0,0};
   unsigned set, mode, order, value, bad = 0;
   for (set = 0; set < 4; set++)
   {
      size_t len;
      uint8_t *legacy = make_uncompressed(256, 256, format, 3, &len);
      if (!legacy) exit(2);
      put32(legacy + 80, 4); put32(legacy + 84, 113);
      for (value = 0; value < 65536; value++)
      {
         unsigned c;
         uint8_t *p = legacy + 128 + (value / 256) * 2051 + (value % 256) * 8;
         for (c = 0; c < 4; c++)
         {
            unsigned code = half_rgba_code(value, c, set);
            p[c * 2] = (uint8_t)code; p[c * 2 + 1] = (uint8_t)(code >> 8);
         }
      }
      for (mode = 0; mode < 5; mode++)
      {
         size_t extra = mode == 4 ? 0 : 20;
         uint8_t *dds = mode == 4 ? legacy : make_dx10(legacy, len, 10, mode);
         double peak = 0.0;
         for (value = 0; value < 65536; value++)
         {
            unsigned c;
            double rgba[4];
            half_rgba_reference(value, set, mode, rgba);
            for (c = 0; c < 3; c++)
               if (rgba[c] > peak) peak = rgba[c];
         }
         for (order = 0; order < 2; order++)
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len + extra - 3, order != 0, &w, &h);
            if (!got || w != 256 || h != 256) bad++;
            else
               for (value = 0; value < 65536; value++)
               {
                  double rgba[4];
                  unsigned c;
                  uint32_t expected = 0;
                  int pixel_bad = 0;
                  half_rgba_reference(value, set, mode, rgba);
                  for (c = 0; c < 4; c++)
                  {
                     double v = rgba[c];
                     unsigned channel, shift = c == 3 ? 24 : (order ? c : 2 - c) * 8;
                     if (c < 3 && peak > 1.0)
                        v = v * (1.0 + v / (peak * peak)) / (1.0 + v);
                     channel = v >= 1.0 ? 255 : (unsigned)(v * 255.0 + 0.5);
                     expected |= (uint32_t)channel << shift;
                     /* Float arithmetic can fall either side of a colour tie. */
                     if (((got[value] >> shift) & 255) != channel
                           && (c == 3 || fabs((double)((got[value] >> shift) & 255)
                                 - v * 255.0) > 0.5001))
                        pixel_bad = 1;
                  }
                  if (pixel_bad)
                  {
                     if (bad < 8)
                        printf("half RGBA set=%u mode=%u value=%u order=%u got=%08X want=%08X peak=%g\n",
                              set, mode, value, order, (unsigned)got[value], (unsigned)expected, peak);
                     bad++;
                  }
               }
            free(got);
         }
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len + extra - 4, true, &w, &h);
            if (got) bad++;
            free(got);
         }
         if (mode != 4) free(dds);
      }
      free(legacy);
   }
   for (mode = 0; mode < 11; mode++)
   {
      size_t len;
      unsigned w, h;
      uint8_t *legacy = make_uncompressed(3, 3, format, 0, &len);
      uint8_t *dds = make_dx10(legacy, len, 10, 0);
      uint32_t *got;
      switch (mode)
      {
         case 0: put32(dds + 20, 0); break;
         case 1: put32(dds + 20, 23); break;
         case 2: put32(dds + 20, 0xFFFFFFFFu); break;
         case 3: put32(dds + 132, 2); break;
         case 4: put32(dds + 136, 4); break;
         case 5: put32(dds + 140, 2); break;
         case 6: put32(dds + 144, 4); break;
         case 7: put32(dds + 128, 9); break;
         case 8: put32(dds + 128, 14); break;
         default:
            put32(dds + 8, mode == 9 ? 0x1007 : 0x81007);
            put32(dds + 20, 0xFFFFFFFFu);
            break;
      }
      got = decode_image(dds, len + 20, true, &w, &h);
      if ((mode < 9 && got) || (mode >= 9 && !got)) bad++;
      free(got); free(dds); free(legacy);
   }
   printf("  %s: RGBA half floats, all bit patterns, alpha and HDR: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static uint32_t float_code(unsigned value, unsigned c, unsigned set)
{
   static const uint32_t edge[] = {0, 1, 0x7FFFFF, 0x800000, 0x3DCCCCCD,
      0x3F000000, 0x3F800000, 0x40000000, 0x477FE000, 0x47800000,
      0x7F7FFFFF, 0x7F800000, 0x7F800001, 0x7FC00000, 0x80000000,
      0xBF800000, 0xFF800000, 0xFFC00000};
   if (set == 0) return ((uint32_t)((value + c * 1021) & 65535) << 16)
         | ((value * 251 + c * 17) & 65535);
   if (set == 1) return c == 3 ? 0x3F000000u
         : 0x3F000000u + (((value + c * 257) & 65535) << 7);
   if (set == 2) return c == 3 ? 0x3E800000u
         : (value == 65535 ? 0x40800000u - c * 0x800000u : 0x3F000000u);
   if (set == 3) return edge[(value + c * 5) % (sizeof(edge) / sizeof(edge[0]))];
   if (value % 3 == 2) return c == 3 || c == 0 ? 1 : 0;
   return (value % 3 ? 0x71800000u : 0x7F7FFFFFu)
         - (c == 3 ? 0 : (c + 1) * 0x800000u);
}

static double float_reference(uint32_t code)
{
   unsigned exp = (code >> 23) & 255;
   uint32_t mantissa = code & 0x7FFFFF;
   if (code & 0x80000000u) return 0.0;
   if (exp == 255) return mantissa ? 0.0 : ldexp(16777215.0, 104);
   if (!exp) return ldexp((double)mantissa, -149);
   return ldexp((double)(0x800000u + mantissa), (int)exp - 150);
}

static void float_pixel_reference(unsigned value, unsigned set, unsigned mode,
      unsigned channels, double rgba[4])
{
   unsigned c;
   double a = channels == 4 && mode != 3
         ? float_reference(float_code(value, 3, set)) : 1.0;
   for (c = 0; c < 3; c++)
   {
      double v = c < channels ? float_reference(float_code(value, c, set)) : 0.0;
      if (channels == 4 && mode == 2) v = a > 0.0 ? v / a : 0.0;
      rgba[c] = v > 65504.0 ? 65504.0 : v;
   }
   rgba[3] = a > 1.0 ? 1.0 : a;
}

static int check_float_channels(void)
{
   static const unsigned formats[][3] = {{41,1,114}, {16,2,115}, {6,3,0}, {2,4,116}};
   unsigned f, set, mode, order, value, bad = 0;
   for (f = 0; f < 4; f++)
      for (set = 0; set < 5; set++)
      {
         unsigned channels = formats[f][1], bytes = channels * 4;
         uint32_t format[6] = {0,0x40,0,0,0,0};
         size_t len;
         uint8_t *legacy;
         format[0] = channels * 32;
         legacy = make_uncompressed(256, 256, format, 3, &len);
         if (!legacy) exit(2);
         put32(legacy + 80, 4); put32(legacy + 84, formats[f][2]);
         for (value = 0; value < 65536; value++)
         {
            unsigned c;
            uint8_t *p = legacy + 128 + (value / 256) * (256 * bytes + 3)
                  + (value % 256) * bytes;
            for (c = 0; c < channels; c++) put32(p + c * 4, float_code(value, c, set));
         }
         for (mode = 0; mode < (formats[f][2] ? 5u : 4u); mode++)
         {
            size_t extra = mode == 4 ? 0 : 20;
            uint8_t *dds = mode == 4 ? legacy : make_dx10(legacy, len, formats[f][0], mode);
            double peak = 0.0;
            for (value = 0; value < 65536; value++)
            {
               unsigned c;
               double rgba[4];
               float_pixel_reference(value, set, mode, channels, rgba);
               for (c = 0; c < 3; c++) if (rgba[c] > peak) peak = rgba[c];
            }
            for (order = 0; order < 2; order++)
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, len + extra - 3, order != 0, &w, &h);
               if (!got || w != 256 || h != 256) bad++;
               else
                  for (value = 0; value < 65536; value++)
                  {
                     double rgba[4];
                     unsigned c;
                     int pixel_bad = 0;
                     float_pixel_reference(value, set, mode, channels, rgba);
                     for (c = 0; c < 4; c++)
                     {
                        double v = rgba[c];
                        unsigned channel, shift = c == 3 ? 24 : (order ? c : 2 - c) * 8;
                        if (c < 3 && peak > 1.0)
                           v = v * (1.0 + v / (peak * peak)) / (1.0 + v);
                        channel = (got[value] >> shift) & 255;
                        if (fabs((double)channel - v * 255.0) > 0.5001) pixel_bad = 1;
                     }
                     if (pixel_bad)
                     {
                        if (bad < 8) printf("float32 f=%u set=%u mode=%u value=%u got=%08X peak=%g\n",
                              f, set, mode, value, (unsigned)got[value], peak);
                        bad++;
                     }
                  }
               free(got);
            }
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, len + extra - 4, true, &w, &h);
               if (got) bad++;
               free(got);
            }
            if (mode != 4) free(dds);
         }
         free(legacy);
      }
   for (f = 0; f < 4; f++)
      for (mode = 0; mode < 12; mode++)
      {
         uint32_t format[6] = {0,0x40,0,0,0,0};
         size_t len;
         unsigned w, h, bytes = formats[f][1] * 4;
         uint8_t *legacy, *dds;
         uint32_t *got;
         format[0] = bytes * 8;
         legacy = make_uncompressed(3, 3, format, 0, &len);
         dds = make_dx10(legacy, len, formats[f][0], 0);
         switch (mode)
         {
            case 0: put32(dds + 20, 0); break;
            case 1: put32(dds + 20, 3 * bytes - 1); break;
            case 2: put32(dds + 20, 0xFFFFFFFFu); break;
            case 3: put32(dds + 132, 2); break;
            case 4: put32(dds + 136, 4); break;
            case 5: put32(dds + 140, 2); break;
            case 6: put32(dds + 144, 4); break;
            case 7: put32(dds + 128, formats[f][0] + 1); break;
            case 8: put32(dds + 84, 117); break;
            case 9:
               put32(dds + 16, 0xFFFFFFFFu / bytes + 1u);
               put32(dds + 12, 1); put32(dds + 8, 0x1007);
               break;
            default:
               put32(dds + 8, mode == 10 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len + 20, true, &w, &h);
         if ((mode < 10 && got) || (mode >= 10 && !got)) bad++;
         free(got); free(dds); free(legacy);
      }
   printf("  %s: float32 DDS, all exponents/signs, alpha and HDR: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static uint32_t packed_float_word(unsigned value, unsigned f, unsigned set)
{
   unsigned r, g, b, e;
   if (!f)
   {
      if (set == 0) { r = value % 2048; g = (value * 37 + 7) % 2048; b = (value * 11 + 19) % 1024; }
      else if (set == 1) { r = value % 961; g = (value * 37 + 7) % 961; b = (value * 11 + 19) % 481; }
      else if (set == 2)
      {
         r = value == 65535 ? 0x7C0 : 0x380;
         g = value == 65535 ? 0x440 : 0x340;
         b = value == 65535 ? 0x1E0 : 0x180;
      }
      else { r = g = 0x7C1; b = 0x3E1; }
      return (uint32_t)r | ((uint32_t)g << 11) | ((uint32_t)b << 22);
   }
   if (set == 0) { e = (value >> 9) & 31; r = value & 511; g = (value * 37 + 7) & 511; b = 511 - r; }
   else if (set == 1) { e = 16; r = value % 257; g = (value * 37 + 7) % 257; b = (value * 11 + 19) % 257; }
   else if (set == 2)
   {
      e = value == 65535 ? 31 : 15;
      r = value == 65535 ? 511 : 256; g = 128; b = 64;
   }
   else { e = value & 31; r = g = b = 0; }
   return (uint32_t)r | ((uint32_t)g << 9) | ((uint32_t)b << 18) | ((uint32_t)e << 27);
}

static void packed_float_reference(uint32_t word, unsigned f, double rgb[3])
{
   if (!f)
   {
      rgb[0] = half_reference((word & 0x7FF) << 4);
      rgb[1] = half_reference(((word >> 11) & 0x7FF) << 4);
      rgb[2] = half_reference((word >> 22) << 5);
   }
   else
   {
      int power = (int)(word >> 27) - 24;
      rgb[0] = ldexp((double)(word & 511), power);
      rgb[1] = ldexp((double)((word >> 9) & 511), power);
      rgb[2] = ldexp((double)((word >> 18) & 511), power);
   }
}

static int check_packed_floats(void)
{
   static const uint32_t format[] = {32,0x40,0,0,0,0};
   unsigned f, set, mode, order, value, bad = 0;
   for (f = 0; f < 2; f++)
      for (set = 0; set < 4; set++)
      {
         size_t len;
         double peak = 0.0;
         uint8_t *legacy = make_uncompressed(256, 256, format, 3, &len);
         if (!legacy) exit(2);
         for (value = 0; value < 65536; value++)
         {
            unsigned c;
            double rgb[3];
            uint32_t word = packed_float_word(value, f, set);
            put32(legacy + 128 + (value / 256) * 1027 + (value % 256) * 4, word);
            packed_float_reference(word, f, rgb);
            for (c = 0; c < 3; c++) if (rgb[c] > peak) peak = rgb[c];
         }
         for (mode = 0; mode < 4; mode++)
         {
            uint8_t *dds = make_dx10(legacy, len, f ? 67 : 26, mode);
            for (order = 0; order < 2; order++)
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, len + 20 - 3, order != 0, &w, &h);
               if (!got || w != 256 || h != 256) bad++;
               else
                  for (value = 0; value < 65536; value++)
                  {
                     double rgb[3];
                     unsigned c;
                     int pixel_bad = got[value] >> 24 != 255;
                     packed_float_reference(packed_float_word(value, f, set), f, rgb);
                     for (c = 0; c < 3; c++)
                     {
                        double v = rgb[c];
                        unsigned channel = (got[value] >> ((order ? c : 2 - c) * 8)) & 255;
                        if (peak > 1.0) v = v * (1.0 + v / (peak * peak)) / (1.0 + v);
                        if (fabs((double)channel - v * 255.0) > 0.5001) pixel_bad = 1;
                     }
                     if (pixel_bad) bad++;
                  }
               free(got);
            }
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, len + 20 - 4, true, &w, &h);
               if (got) bad++;
               free(got);
            }
            free(dds);
         }
         free(legacy);
      }
   for (f = 0; f < 2; f++)
      for (mode = 0; mode < 11; mode++)
      {
         size_t len;
         unsigned w, h;
         uint8_t *legacy = make_uncompressed(3, 3, format, 0, &len);
         uint8_t *dds = make_dx10(legacy, len, f ? 67 : 26, 0);
         uint32_t *got;
         switch (mode)
         {
            case 0: put32(dds + 20, 0); break;
            case 1: put32(dds + 20, 11); break;
            case 2: put32(dds + 20, 0xFFFFFFFFu); break;
            case 3: put32(dds + 132, 2); break;
            case 4: put32(dds + 136, 4); break;
            case 5: put32(dds + 140, 2); break;
            case 6: put32(dds + 144, 4); break;
            case 7: put32(dds + 128, 25); break;
            case 8: put32(dds + 128, 39); break;
            default:
               put32(dds + 8, mode == 9 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len + 20, true, &w, &h);
         if ((mode < 9 && got) || (mode >= 9 && !got)) bad++;
         free(got); free(dds); free(legacy);
      }
   printf("  %s: R11G11B10/RGB9E5, all codes/exponents, SDR/HDR/zero: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static unsigned bump_signed_reference(unsigned raw, unsigned bits)
{
   int value = (int)raw, limit = (1 << (bits - 1)) - 1, rounded;
   double scaled;
   if (value > limit) value -= 1 << bits;
   if (value < -limit) value = -limit;
   scaled = (double)value * 127.0 / limit;
   rounded = scaled < 0.0 ? -(int)(-scaled + 0.5) : (int)(scaled + 0.5);
   return (unsigned)(rounded + 128);
}

static int check_bump_luminance(void)
{
   static const uint32_t formats[][6] = {
      {16,0x40000,0x1F,0x3E0,0xFC00,0},
      {32,0x40000,0xFF,0xFF00,0xFF0000,0}
   };
   unsigned f, set, order, value, mode, bad = 0;
   for (f = 0; f < 2; f++)
      for (set = 0; set < (f ? 3u : 1u); set++)
      {
         size_t len;
         unsigned bytes = f ? 4 : 2, pitch = 256 * bytes + 3;
         uint8_t *dds = make_uncompressed(256, 256, formats[f], 3, &len);
         if (!dds) exit(2);
         for (value = 0; value < 65536; value++)
         {
            uint8_t *p = dds + 128 + (value / 256) * pitch + (value % 256) * bytes;
            if (!f) { p[0] = (uint8_t)value; p[1] = (uint8_t)(value >> 8); }
            else
            {
               unsigned lum = set == 0 ? value & 255 : (set == 1 ? 255 - (value & 255)
                     : (value * 37 + (value >> 8) * 71) & 255);
               put32(p, (value & 65535) | ((uint32_t)lum << 16)
                     | ((uint32_t)((value * 29 + set * 127) & 255) << 24));
            }
         }
         for (order = 0; order < 2; order++)
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len - 3, order != 0, &w, &h);
            if (!got || w != 256 || h != 256) bad++;
            else
               for (value = 0; value < 65536; value++)
               {
                  unsigned r = bump_signed_reference(value & (f ? 255 : 31), f ? 8 : 5);
                  unsigned g = bump_signed_reference((value >> (f ? 8 : 5)) & (f ? 255 : 31), f ? 8 : 5);
                  unsigned b = (unsigned)((double)(value >> 10) * 255.0 / 63.0 + 0.5);
                  uint32_t want;
                  if (f) b = set == 0 ? value & 255 : (set == 1 ? 255 - (value & 255)
                        : (value * 37 + (value >> 8) * 71) & 255);
                  want = 0xFF000000u | ((uint32_t)g << 8)
                        | ((uint32_t)r << (order ? 0 : 16))
                        | ((uint32_t)b << (order ? 16 : 0));
                  if (got[value] != want) bad++;
               }
            free(got);
         }
         {
            unsigned w, h;
            uint32_t *got = decode_image(dds, len - 4, true, &w, &h);
            if (got) bad++;
            free(got);
         }
         free(dds);
      }
   for (f = 0; f < 2; f++)
      for (mode = 0; mode < 17; mode++)
      {
         size_t len;
         unsigned w, h;
         uint8_t *dds = make_uncompressed(3, 3, formats[f], 0, &len);
         uint32_t *got;
         switch (mode)
         {
            case 0: put32(dds + 88, 8); break;
            case 1: put32(dds + 88, 24); break;
            case 2: put32(dds + 92, 0); break;
            case 3: put32(dds + 96, 0); break;
            case 4: put32(dds + 100, 0); break;
            case 5: put32(dds + 104, 0x8000); break;
            case 6: put32(dds + 80, 0x40001); break;
            case 7: put32(dds + 80, 0x40002); break;
            case 8: put32(dds + 80, 0x40040); break;
            case 9: put32(dds + 80, 0x60000); break;
            case 10: put32(dds + 80, 0xC0000); break;
            case 11: put32(dds + 20, 0); break;
            case 12: put32(dds + 20, 3 * (formats[f][0] / 8) - 1); break;
            case 15: put32(dds + 20, 0xFFFFFFFFu); break;
            case 16:
               put32(dds + 92, formats[f][3]); put32(dds + 96, formats[f][2]);
               break;
            default:
               put32(dds + 8, mode == 13 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len, true, &w, &h);
         if ((got != NULL) != (mode == 13 || mode == 14)) bad++;
         free(got); free(dds);
      }
   printf("  %s: L6V5U5/X8L8V8U8, all words/byte pairs and luminance: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_signed_rgb10(void)
{
   static const uint32_t format[] = {32,0x80001,0x3FF00000,0xFFC00,0x3FF,0xC0000000u};
   size_t len;
   unsigned value, order, tail, mode, bad = 0;
   uint8_t *dds = make_uncompressed(256, 256, format, 3, &len);
   if (!dds) exit(2);
   for (value = 0; value < 65536; value++)
   {
      unsigned r = value % 1024, g = (r + 17) % 1024, b = 1023 - r;
      uint32_t pixel = ((uint32_t)r << 20) | ((uint32_t)g << 10) | b
            | ((uint32_t)((value / 1024) % 4) << 30);
      put32(dds + 128 + (value / 256) * 1027 + (value % 256) * 4, pixel);
   }
   for (order = 0; order < 2; order++)
      for (tail = 0; tail < 2; tail++)
      {
         unsigned w, h;
         uint32_t *got = decode_image(dds, len - (tail ? 3 : 0), order != 0, &w, &h);
         if (!got || w != 256 || h != 256) bad++;
         else
            for (value = 0; value < 65536; value++)
            {
               unsigned code = value % 1024;
               unsigned r = bump_signed_reference(code, 10);
               unsigned g = bump_signed_reference((code + 17) % 1024, 10);
               unsigned b = bump_signed_reference(1023 - code, 10);
               unsigned a = ((value / 1024) % 4) * 85;
               uint32_t want = ((uint32_t)a << 24) | ((uint32_t)g << 8)
                     | ((uint32_t)r << (order ? 0 : 16))
                     | ((uint32_t)b << (order ? 16 : 0));
               if (got[value] != want) bad++;
            }
         free(got);
      }
   {
      unsigned w, h;
      uint32_t *got = decode_image(dds, len - 4, true, &w, &h);
      if (got) bad++;
      free(got);
   }
   free(dds);
   for (mode = 0; mode < 17; mode++)
   {
      size_t size;
      unsigned w, h;
      uint8_t *image = make_uncompressed(3, 3, format, 0, &size);
      uint32_t *got;
      switch (mode)
      {
         case 0: put32(image + 88, 16); break;
         case 1: put32(image + 88, 24); break;
         case 2: put32(image + 92, 0); break;
         case 3: put32(image + 96, 0); break;
         case 4: put32(image + 100, 0); break;
         case 5: put32(image + 104, 0); break;
         case 6: put32(image + 104, 0x80000000u); break;
         case 7: put32(image + 80, 0x80000); break;
         case 8: put32(image + 80, 0x80003); break;
         case 9: put32(image + 80, 0x80041); break;
         case 10: put32(image + 20, 0); break;
         case 11: put32(image + 20, 11); break;
         case 12: put32(image + 20, 0xFFFFFFFFu); break;
         case 13:
            put32(image + 92, 0x3FF); put32(image + 100, 0x3FF00000);
            break;
         case 16: put32(image + 80, 0xC0001); break;
         default:
            put32(image + 8, mode == 14 ? 0x1007 : 0x81007);
            put32(image + 20, 0xFFFFFFFFu);
            break;
      }
      got = decode_image(image, size, true, &w, &h);
      if ((got != NULL) != (mode == 14 || mode == 15)) bad++;
      free(got); free(image);
   }
   printf("  %s: A2W10V10U10, all signed codes and alpha values: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static const unsigned snorm_alpha_edges[] = {
   0, 1, 2, 127, 128, 255, 256, 16383, 16384, 32766, 32767, 32768, 65534, 65535
};

static void snorm_rgba_codes(unsigned value, unsigned wide, unsigned set,
      unsigned raw[4])
{
   if (!wide)
   {
      raw[0] = value & 255; raw[1] = (raw[0] + 17) & 255;
      raw[2] = 255 - raw[0]; raw[3] = value >> 8;
   }
   else
   {
      raw[0] = value; raw[1] = 65535 - value; raw[2] = (value + 257) & 65535;
      raw[3] = set < sizeof(snorm_alpha_edges) / sizeof(snorm_alpha_edges[0])
            ? snorm_alpha_edges[set] : value;
   }
}

static uint32_t snorm_rgba_reference(const unsigned raw[4], unsigned bits,
      unsigned mode, unsigned order)
{
   unsigned limit = (1u << (bits - 1)) - 1, c;
   unsigned a = mode == 3 ? limit : (raw[3] <= limit ? raw[3] : 0);
   unsigned alpha = (unsigned)((double)a * 255.0 / limit + 0.5);
   uint32_t result = (uint32_t)alpha << 24;
   for (c = 0; c < 3; c++)
   {
      int v = raw[c] > limit ? (int)raw[c] - (1 << bits) : (int)raw[c];
      int rounded;
      double scaled;
      if (v < -(int)limit) v = -(int)limit;
      scaled = mode == 2 ? (a ? (double)v * 127.0 / a : 0.0)
            : (double)v * 127.0 / limit;
      if (scaled < -127.0) scaled = -127.0;
      if (scaled > 127.0) scaled = 127.0;
      rounded = scaled < 0.0 ? -(int)(-scaled + 0.5) : (int)(scaled + 0.5);
      result |= (uint32_t)(rounded + 128) << ((order ? c : 2 - c) * 8);
   }
   return result;
}

static int check_snorm_rgba(void)
{
   static const uint32_t formats[][6] = {
      {32,0x41,0xFF,0xFF00,0xFF0000,0xFF000000u}, {64,0x40,0,0,0,0}
   };
   unsigned f, set, mode, order, value, bad = 0;
   for (f = 0; f < 2; f++)
      for (set = 0; set < (f ? sizeof(snorm_alpha_edges) / sizeof(snorm_alpha_edges[0]) + 1 : 1); set++)
      {
         size_t len;
         unsigned bytes = f ? 8 : 4, pitch = 256 * bytes + 3;
         uint8_t *legacy = make_uncompressed(256, 256, formats[f], 3, &len);
         if (!legacy) exit(2);
         for (value = 0; value < 65536; value++)
         {
            unsigned raw[4], c;
            uint8_t *p = legacy + 128 + (value / 256) * pitch + (value % 256) * bytes;
            snorm_rgba_codes(value, f, set, raw);
            for (c = 0; c < 4; c++)
            {
               p[c * (f ? 2 : 1)] = (uint8_t)raw[c];
               if (f) p[c * 2 + 1] = (uint8_t)(raw[c] >> 8);
            }
         }
         for (mode = 0; mode < 5; mode++)
         {
            size_t size = mode == 4 ? len : len + 20;
            uint8_t *dds = mode == 4 ? legacy : make_dx10(legacy, len, f ? 13 : 31, mode);
            if (mode == 4)
            {
               put32(dds + 80, f ? 4 : 0x80000);
               put32(dds + 84, f ? 110 : 0);
               if (f)
               {
                  unsigned c;
                  for (c = 0; c < 5; c++) put32(dds + 88 + c * 4, 0);
               }
            }
            for (order = 0; order < 2; order++)
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, size - 3, order != 0, &w, &h);
               if (!got || w != 256 || h != 256) bad++;
               else
                  for (value = 0; value < 65536; value++)
                  {
                     unsigned raw[4];
                     uint32_t want;
                     snorm_rgba_codes(value, f, set, raw);
                     want = snorm_rgba_reference(raw, f ? 16 : 8, mode, order);
                     if (got[value] != want) bad++;
                  }
               free(got);
            }
            {
               unsigned w, h;
               uint32_t *got = decode_image(dds, size - 4, true, &w, &h);
               if (got) bad++;
               free(got);
            }
            if (dds != legacy) free(dds);
         }
         free(legacy);
      }
   for (f = 0; f < 2; f++)
      for (mode = 0; mode < 12; mode++)
      {
         size_t len;
         unsigned w, h, bytes = f ? 8 : 4;
         uint8_t *legacy = make_uncompressed(3, 3, formats[f], 0, &len);
         uint8_t *dds = make_dx10(legacy, len, f ? 13 : 31, 0);
         uint32_t *got;
         switch (mode)
         {
            case 0: put32(dds + 20, 0); break;
            case 1: put32(dds + 20, 3 * bytes - 1); break;
            case 2: put32(dds + 20, 0xFFFFFFFFu); break;
            case 3: put32(dds + 132, 2); break;
            case 4: put32(dds + 136, 4); break;
            case 5: put32(dds + 140, 2); break;
            case 6: put32(dds + 144, 4); break;
            case 7: put32(dds + 128, f ? 12 : 30); break;
            case 8: put32(dds + 128, f ? 9 : 27); break;
            case 9:
               put32(dds + 16, 0xFFFFFFFFu / bytes + 1u);
               put32(dds + 12, 1); put32(dds + 8, 0x1007);
               break;
            default:
               put32(dds + 8, mode == 10 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len + 20, true, &w, &h);
         if ((mode < 10 && got) || (mode >= 10 && !got)) bad++;
         free(got); free(dds); free(legacy);
      }
   printf("  %s: RGBA8/RGBA16 SNORM, all component codes and alpha boundaries: %u failures\n",
         bad ? "FAIL" : "ok", bad);
   return !bad;
}

static int check_legacy_snorm_rgba_headers(void)
{
   static const uint32_t formats[][6] = {
      {32,0x80000,0xFF,0xFF00,0xFF0000,0xFF000000u}, {64,4,0,0,0,0}
   };
   unsigned f, mode, bad = 0;
   for (f = 0; f < 2; f++)
      for (mode = 0; mode < 10; mode++)
      {
         size_t len;
         unsigned w, h, bytes = f ? 8 : 4;
         uint8_t *dds = make_uncompressed(3, 3, formats[f], 0, &len);
         uint32_t *got;
         if (f) { put32(dds + 84, 110); put32(dds + 88, 0); }
         switch (mode)
         {
            case 0: put32(dds + 20, 0); break;
            case 1: put32(dds + 20, 3 * bytes - 1); break;
            case 2: put32(dds + 20, 0xFFFFFFFFu); break;
            case 3: put32(dds + (f ? 84 : 88), f ? 109 : 16); break;
            case 4: put32(dds + (f ? 84 : 92), f ? 117 : 0xFF0000); break;
            case 5: put32(dds + (f ? 84 : 104), f ? 119 : 0); break;
            case 6: put32(dds + 80, f ? 0x80000 : 0x80001); break;
            case 7:
               put32(dds + 16, 0xFFFFFFFFu / bytes + 1u);
               put32(dds + 12, 1); put32(dds + 8, 0x1007);
               break;
            default:
               put32(dds + 8, mode == 8 ? 0x1007 : 0x81007);
               put32(dds + 20, 0xFFFFFFFFu);
               break;
         }
         got = decode_image(dds, len, true, &w, &h);
         if ((mode < 8 && got) || (mode >= 8 && !got)) bad++;
         free(got); free(dds);
      }
   printf("  %s: legacy signed RGBA headers: %u failures\n", bad ? "FAIL" : "ok", bad);
   return !bad;
}

int main(void)
{
   uint8_t out[64];
   int ok = 1;
   setvbuf(stdout, NULL, _IONBF, 0);
   printf("rdds blocks\n");

   /* BC1: c0 = F800, c1 = 001F, little-endian in the block */
   {
      uint8_t bc1_red[8]  = { 0x00, 0xF8, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00 };
      uint8_t bc1_blue[8] = { 0x00, 0xF8, 0x1F, 0x00, 0x55, 0x55, 0x55, 0x55 };
      uint8_t bc1_mix[8]  = { 0x00, 0xF8, 0x1F, 0x00, 0xE4, 0x00, 0x00, 0x00 }; /* row 0: 00 01 10 11 */
      int i, good;
      memset(out, 0xAA, sizeof(out)); rdds_decode_block_bc1(bc1_red, out, 16);
      for (good = 1, i = 0; i < 16; i++) good &= px(out, i, 255, 0, 0, 255);
      printf("  %s: BC1 all index 0 -> sixteen red\n", good ? "ok" : "FAIL"); ok &= good;
      memset(out, 0xAA, sizeof(out)); rdds_decode_block_bc1(bc1_blue, out, 16);
      for (good = 1, i = 0; i < 16; i++) good &= px(out, i, 0, 0, 255, 255);
      printf("  %s: BC1 all index 1 -> sixteen blue\n", good ? "ok" : "FAIL"); ok &= good;
      memset(out, 0xAA, sizeof(out)); rdds_decode_block_bc1(bc1_mix, out, 16);
      good = px(out, 0, 255, 0, 0, 255) && px(out, 1, 0, 0, 255, 255)
          && out[8] > 150 && out[10] < 100 && out[11] == 255      /* 2/3 red */
          && out[12] < 100 && out[14] > 150 && out[15] == 255;    /* 2/3 blue */
      printf("  %s: BC1 four-colour interpolation in row 0 (%u,%u,%u / %u,%u,%u)\n", good ? "ok" : "FAIL", out[8], out[9], out[10], out[12], out[13], out[14]); ok &= good;
   }
   /* BC2: explicit alpha, then the same colour block */
   {
      uint8_t bc2[16] = { 0x0F, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,   /* nibbles: px0 = F, px1 = 0 */
                          0x00, 0xF8, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00 };
      int good;
      memset(out, 0xAA, sizeof(out)); rdds_decode_block_bc2(bc2, out, 16);
      good = px(out, 0, 255, 0, 0, 255) && px(out, 1, 255, 0, 0, 0);
      printf("  %s: BC2 explicit alpha 255 then 0 over red\n", good ? "ok" : "FAIL"); ok &= good;
   }
   /* BC3: interpolated alpha a0 = 200, a1 = 100, all indices 0 */
   {
      uint8_t bc3[16] = { 200, 100, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                          0x00, 0xF8, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00 };
      int i, good;
      memset(out, 0xAA, sizeof(out)); rdds_decode_block_bc3(bc3, out, 16);
      for (good = 1, i = 0; i < 16; i++) good &= px(out, i, 255, 0, 0, 200);
      printf("  %s: BC3 alpha a0 everywhere over red\n", good ? "ok" : "FAIL"); ok &= good;
   }
   /* BC3: the ramp rounds. a0 = 255, a1 = 0, index 2 = 6/7 of a0 =
    * 218.57..., which is 219 rounded and 218 truncated; index 7 (1/7) is
    * 36.43 -> 36 either way, so index 2 is the one that tells. Row 0
    * indices: 2 7 0 1 -> alpha 219, 36, 255, 0. */
   {
      uint8_t bc3[16] = { 255, 0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                          0x00, 0xF8, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00 };
      int good;
      /* 3-bit indices, LSB first: px0 = 2, px1 = 7, px2 = 0, px3 = 1 ->
       * 2 | 7 << 3 | 0 << 6 | 1 << 9 = 0x23A -> bytes 0x3A, 0x02 */
      bc3[2] = 0x3A; bc3[3] = 0x02;
      memset(out, 0xAA, sizeof(out)); rdds_decode_block_bc3(bc3, out, 16);
      good = out[3] == 219 && out[7] == 36 && out[11] == 255 && out[15] == 0;
      printf("  %s: BC3 ramp rounds: 6/7 of 255 -> %u (219 rounded, 218 truncated), 1/7 -> %u\n", good ? "ok" : "FAIL", out[3], out[7]); ok &= good;
   }
   /* BC7: mode 6, runs and writes every pixel */
   {
      uint8_t bc7[16] = { 0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };  /* bit 6 set: mode 6 */
      int i, untouched = 0;
      memset(out, 0xAA, sizeof(out)); rdds_decode_block_bc7(bc7, out, 16);
      for (i = 0; i < 64; i++) untouched += (out[i] == 0xAA);
      printf("  %s: BC7 mode 6 wrote every byte (%d untouched)\n", untouched == 0 ? "ok" : "FAIL", untouched); ok &= (untouched == 0);
   }
   /* pitch: rows land where the pitch says */
   {
      uint8_t wide[4 * 32];
      uint8_t bc1_red[8] = { 0x00, 0xF8, 0x1F, 0x00, 0x00, 0x00, 0x00, 0x00 };
      int good;
      memset(wide, 0x11, sizeof(wide)); rdds_decode_block_bc1(bc1_red, wide, 32);
      good = wide[0] == 255 && wide[16] == 0x11 && wide[32] == 255 && wide[3 * 32] == 255;
      printf("  %s: pitch 32 leaves the gap between rows untouched\n", good ? "ok" : "FAIL"); ok &= good;
   }
   /* BGRA block decoders: the RGBA bytes, red and blue swapped */
   {
      static const block_fn rgba_fn[3] = { rdds_decode_block_bc1, rdds_decode_block_bc2, rdds_decode_block_bc3 };
      static const block_fn bgra_fn[3] = { rdds_decode_block_bc1_bgra, rdds_decode_block_bc2_bgra, rdds_decode_block_bc3_bgra };
      int f, n, i, bad = 0;
      for (f = 0; f < 3; f++)
         for (n = 0; n < 20000; n++)
         {
            uint8_t blk[16], a[64], b[64];
            for (i = 0; i < 16; i++)
               blk[i] = rnd8();
            rgba_fn[f](blk, a, 16);
            bgra_fn[f](blk, b, 16);
            for (i = 0; i < 16; i++)
               bad += a[i * 4] != b[i * 4 + 2] || a[i * 4 + 1] != b[i * 4 + 1]
                   || a[i * 4 + 2] != b[i * 4] || a[i * 4 + 3] != b[i * 4 + 3];
         }
      printf("  %s: BC1/BC2/BC3 BGRA = RGBA with red and blue swapped, 60000 random blocks (%d wrong)\n",
            bad ? "FAIL" : "ok", bad);
      ok &= !bad;
   }
   /* Whole images, edges included */
   ok &= check_image("BC1", "DXT1",  8, rdds_decode_block_bc1, 64, 64);
   ok &= check_image("BC1", "DXT1",  8, rdds_decode_block_bc1, 37, 29);
   ok &= check_image("BC2", "DXT3", 16, rdds_decode_block_bc2, 64, 64);
   ok &= check_image("BC2", "DXT3", 16, rdds_decode_block_bc2, 37, 29);
   ok &= check_image("BC3", "DXT5", 16, rdds_decode_block_bc3, 64, 64);
   ok &= check_image("BC3", "DXT5", 16, rdds_decode_block_bc3, 37, 29);
   /* Signed BC4/BC5 (BC4S/BC5S): endpoints are two's complement,
    * -127..127, shown as value + 128 (-1.0 -> 1, 0.0 -> 128, +1.0 -> 255).
    * Read as unsigned, -127 (0x81) came out 129 and 0 stayed 0. */
   {
      static const struct { const char *fourcc; unsigned bs; uint8_t blk[16]; uint32_t want; } s[] = {
         /* red -127 (0x81), all indices 0; B and A as for a missing channel */
         { "BC4S",  8, { 0x81, 0x00 }, 0xFF808001u },
         /* red 0, green +127, all indices 0 */
         { "BC5S", 16, { 0x00, 0x00, 0, 0, 0, 0, 0, 0, 0x7F, 0x00 }, 0xFF80FF80u },
         /* red -127, green -64 (0xC0), all indices 0 */
         { "BC5S", 16, { 0x81, 0x00, 0, 0, 0, 0, 0, 0, 0xC0, 0x00 }, 0xFF804001u },
         /* red -128 (0x80) is -1.0 like -127, so 1 */
         { "BC4S",  8, { 0x80, 0x00 }, 0xFF808001u },
         /* red -128/-127 both -1.0: 4-value mode, index 7 is +1.0 -> 255 */
         { "BC4S",  8, { 0x80, 0x81, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF }, 0xFF8080FFu },
         /* same mode, index 6 (0b110 in every texel) is -1.0 -> 1, not 0 */
         { "BC4S",  8, { 0x00, 0x7F, 0xB6, 0x6D, 0xDB, 0xB6, 0x6D, 0xDB }, 0xFF808001u },
      };
      int k;
      for (k = 0; k < (int)(sizeof(s) / sizeof(s[0])); k++)
      {
         size_t    len;
         uint8_t  *dds = make_dds(4, 4, s[k].fourcc, s[k].bs, &len);
         unsigned  iw, ih, i, bad = 0;
         uint32_t *img;
         memcpy(dds + 128, s[k].blk, s[k].bs);
         img = decode_image(dds, len, true, &iw, &ih);
         if (!img || iw != 4 || ih != 4)
            bad = 16;
         else
            for (i = 0; i < 16; i++)
               bad += img[i] != s[k].want;
         printf("  %s: %s signed endpoints -> 0x%08X (%u wrong, got 0x%08X)\n",
               bad ? "FAIL" : "ok", s[k].fourcc, (unsigned)s[k].want, bad,
               img ? (unsigned)img[0] : 0u);
         ok &= !bad;
         free(img);
         free(dds);
      }
   }
   ok &= check_pitch();
   ok &= check_dx10_uncompressed();
   ok &= check_premultiplied_pixels();
   ok &= check_dx10_channels();
   ok &= check_legacy_alpha();
   ok &= check_a4b4g4r4();
   ok &= check_snorm_channels();
   ok &= check_snorm16_channels();
   ok &= check_xr_bias();
   ok &= check_rgb_pairs();
   ok &= check_yuv_pairs();
   ok &= check_yuv_codes();
   ok &= check_yuv16_codes();
   ok &= check_yuv_vectors();
   ok &= check_yuv_alpha();
   ok &= check_yuv_alpha_vectors();
   ok &= check_yuv_planar();
   ok &= check_yuv_planar_codes();
   ok &= check_yuv_extra_headers();
   ok &= check_r1();
   ok &= check_bump_headers();
   ok &= check_rgba16();
   ok &= check_compressed_edges();
   ok &= check_half_channels();
   ok &= check_half_rgba();
   ok &= check_float_channels();
   ok &= check_packed_floats();
   ok &= check_bump_luminance();
   ok &= check_signed_rgb10();
   ok &= check_snorm_rgba();
   ok &= check_legacy_snorm_rgba_headers();
   printf(ok ? "rdds blocks: ok\n" : "rdds blocks: FAILED\n");
   return ok ? 0 : 1;
}
