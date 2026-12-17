/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rjpeg_encode.c).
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

/* Baseline JPEG encoder. See rjpeg_encode.h. Written from ITU-T T.81:
 * the forward DCT is the scaled one of Arai, Agui and Nakajima, its
 * output scaling folded into the quantiser's divisors. */

/*
 * What it implements: 8-bit baseline and progressive JPEG encoding from full-range
 * BT.601 4:2:0 or 4:2:2 planes.
 *
 * What it does not implement: arithmetic, lossless or
 * high-bit-depth JPEG encoding.
 */

#include <string.h>

#include <formats/rjpeg_encode.h>

/* T.81 Table K.1 and K.2, raster order */
static const uint8_t rjpeg_std_q[2][64] =
{
   {
      16, 11, 10, 16,  24,  40,  51,  61,
      12, 12, 14, 19,  26,  58,  60,  55,
      14, 13, 16, 24,  40,  57,  69,  56,
      14, 17, 22, 29,  51,  87,  80,  62,
      18, 22, 37, 56,  68, 109, 103,  77,
      24, 35, 55, 64,  81, 104, 113,  92,
      49, 64, 78, 87, 103, 121, 120, 101,
      72, 92, 95, 98, 112, 100, 103,  99
   },
   {
      17, 18, 24, 47, 99, 99, 99, 99,
      18, 21, 26, 66, 99, 99, 99, 99,
      24, 26, 56, 99, 99, 99, 99, 99,
      47, 66, 99, 99, 99, 99, 99, 99,
      99, 99, 99, 99, 99, 99, 99, 99,
      99, 99, 99, 99, 99, 99, 99, 99,
      99, 99, 99, 99, 99, 99, 99, 99,
      99, 99, 99, 99, 99, 99, 99, 99
   }
};

/* zigzag position -> raster index, T.81 Figure 5 */
static const uint8_t rjpeg_zigzag[64] =
{
    0,  1,  8, 16,  9,  2,  3, 10, 17, 24, 32, 25, 18, 11,  4,  5,
   12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13,  6,  7, 14, 21, 28,
   35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
   58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63
};

/* T.81 Tables K.3 to K.6: code counts by length 1..16, then the symbols */
static const uint8_t rjpeg_dc_lum_bits[16] = { 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t rjpeg_dc_chr_bits[16] = { 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0 };
static const uint8_t rjpeg_dc_vals[12]     = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };

static const uint8_t rjpeg_ac_lum_bits[16] = { 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d };
static const uint8_t rjpeg_ac_lum_vals[162] =
{
   0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
   0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
   0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
   0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
   0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
   0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
   0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
   0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
   0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
   0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
   0xf9, 0xfa
};

static const uint8_t rjpeg_ac_chr_bits[16] = { 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77 };
static const uint8_t rjpeg_ac_chr_vals[162] =
{
   0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
   0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
   0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
   0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
   0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
   0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
   0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
   0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
   0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
   0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
   0xf9, 0xfa
};

/* The DCT's output scaling, cos(k pi / 16) * sqrt(2) for k > 0 */
static const double rjpeg_aan[8] =
{
   1.0, 1.387039845, 1.306562965, 1.175875602,
   1.0, 0.785694958, 0.541196100, 0.275899379
};

/* Canonical codes from the counts, T.81 Annex C */
static void build_huff(rjpeg_encoder_t *e, unsigned t, const uint8_t *bits,
      const uint8_t *vals)
{
   unsigned len, k = 0, code = 0;
   for (len = 1; len <= 16; len++)
   {
      unsigned n;
      for (n = 0; n < bits[len - 1]; n++, k++)
      {
         e->code[t][vals[k]] = (uint16_t)code++;
         e->len[t][vals[k]]  = (uint8_t)len;
      }
      code <<= 1;
   }
}

/* T.81 Annex K. Join the two lightest trees, keeping each tree's
 * leaves in a chain. Symbol 256 reserves the all-ones padding code.
 * Even the largest 4:2:2 frame has at most 8192*8192*63 AC symbols
 * per table, including the two chroma components together. */
static int optimize_table(rjpeg_huffman_workspace_t *w, unsigned t)
{
   uint32_t *freq = w->count[t];
   int16_t next[257];
   uint8_t depth[257] = {0};
   uint16_t hist[257] = {0};
   int i, j, max = 0, n = 0;
   freq[256] = 1;
   for (i = 0; i <= 256; i++) next[i] = -1;
   for (;;)
   {
      int a = -1, b = -1, tail;
      for (i = 0; i <= 256; i++)
         if (freq[i])
         {
            if (a < 0 || freq[i] <= freq[a])
            {
               b = a;
               a = i;
            }
            else if (b < 0 || freq[i] <= freq[b])
               b = i;
         }
      if (b < 0) break;
      freq[a] += freq[b];
      freq[b] = 0;
      for (tail = a; next[tail] >= 0; tail = next[tail]) depth[tail]++;
      depth[tail]++;
      next[tail] = (int16_t)b;
      for (i = b; i >= 0; i = next[i]) depth[i]++;
   }
   for (i = 0; i <= 256; i++)
      if (depth[i])
      {
         hist[depth[i]]++;
         if (depth[i] > max) max = depth[i];
      }
   if (!max) return 0;
   /* Keep the original depth ordering when assigning shortened codes. */
   for (i = 1; i <= max; i++)
      for (j = 0; j < 256; j++)
         if (depth[j] == i) w->vals[t][n++] = (uint8_t)j;
   for (i = max; i > 16; i--)
      while (hist[i])
      {
         /* Collapse a sibling pair and split a shorter leaf. */
         for (j = i - 2; j > 0 && !hist[j]; j--) { }
         if (!j || hist[i] < 2) return 0;
         hist[i] -= 2;
         hist[i-1]++;
         hist[j]--;
         hist[j+1] += 2;
      }
   for (i = 16; i > 0 && !hist[i]; i--) { }
   hist[i]--; /* remove the reserved code */
   for (i = 1; i <= 16; i++) w->bits[t][i-1] = (uint8_t)hist[i];
   build_huff(&w->tables, t, w->bits[t], w->vals[t]);
   return 1;
}

void rjpeg_encoder_init(rjpeg_encoder_t *e, unsigned quality)
{
   unsigned scale, t, i;

   if (quality < 1)
      quality = 1;
   if (quality > 100)
      quality = 100;
   scale = quality < 50 ? 5000 / quality : 200 - quality * 2;

   for (t = 0; t < 2; t++)
      for (i = 0; i < 64; i++)
      {
         unsigned r = rjpeg_zigzag[i];
         unsigned q = (rjpeg_std_q[t][r] * scale + 50) / 100;
         double   d;
         if (q < 1)
            q = 1;
         if (q > 255)
            q = 255;
         e->qt[t][i] = (uint8_t)q;
         d = q * rjpeg_aan[r >> 3] * rjpeg_aan[r & 7] * 8.0;
         e->recip[t][r] = (uint32_t)(65536.0 / d + 0.5);
      }
   memset(e->code, 0, sizeof(e->code));
   memset(e->len, 0, sizeof(e->len));
   build_huff(e, 0, rjpeg_dc_lum_bits, rjpeg_dc_vals);
   build_huff(e, 1, rjpeg_ac_lum_bits, rjpeg_ac_lum_vals);
   build_huff(e, 2, rjpeg_dc_chr_bits, rjpeg_dc_vals);
   build_huff(e, 3, rjpeg_ac_chr_bits, rjpeg_ac_chr_vals);
}

size_t rjpeg_encode_bound(unsigned width, unsigned height)
{
   /* a block can take 64 codes of up to 26 bits, every byte of it
    * stuffed: under 420 bytes; three blocks a luma block at most */
   size_t blocks = (size_t)((width + 15) / 16) * ((height + 15) / 16) * 8;
   return blocks * 420 + 1024;
}

/* --------------------------------------------------------------------- */

enum rjpeg_scan_mode { RJPEG_SEQUENTIAL, RJPEG_DC, RJPEG_AC };
typedef struct
{
   enum rjpeg_scan_mode scan;
   rjpeg_huffman_workspace_t *work;
   int counting;
   uint8_t *p;
   size_t   pos, cap;
   uint32_t acc;
   unsigned nbits;
   int      overflow;
} rjpeg_bw_t;

static void put_byte(rjpeg_bw_t *b, unsigned v)
{
   if (b->pos < b->cap)
      b->p[b->pos++] = (uint8_t)v;
   else
      b->overflow = 1;
}

/* Entropy-coded bits, 0xFF stuffed with a zero byte */
static void put_bits(rjpeg_bw_t *b, uint32_t v, unsigned n)
{
   b->acc    = (b->acc << n) | (v & ((1u << n) - 1));
   b->nbits += n;
   while (b->nbits >= 8)
   {
      unsigned byte = (b->acc >> (b->nbits - 8)) & 0xFF;
      b->nbits -= 8;
      put_byte(b, byte);
      if (byte == 0xFF)
         put_byte(b, 0);
   }
}

static void flush_bits(rjpeg_bw_t *b)
{
   if (b->nbits)
      put_bits(b, 0x7F, 8 - b->nbits);   /* padded with ones */
}

static void put_marker_len(rjpeg_bw_t *b, unsigned marker, unsigned len)
{
   put_byte(b, 0xFF);
   put_byte(b, marker);
   put_byte(b, len >> 8);
   put_byte(b, len & 0xFF);
}

static void put_dht(rjpeg_bw_t *b, unsigned cls_id, const uint8_t *bits,
      const uint8_t *vals)
{
   unsigned i, n = 0;
   for (i = 0; i < 16; i++)
      n += bits[i];
   put_marker_len(b, 0xC4, 2 + 1 + 16 + n);
   put_byte(b, cls_id);
   for (i = 0; i < 16; i++)
      put_byte(b, bits[i]);
   for (i = 0; i < n; i++)
      put_byte(b, vals[i]);
}

/* --------------------------------------------------------------------- */
/* Forward DCT                                                           */
/* --------------------------------------------------------------------- */

/* Arai, Agui and Nakajima, constants in 12 fractional bits. The outputs
 * carry 8 * aan[u] * aan[v] of gain, which rjpeg_encoder_init() folds
 * into the reciprocals. Products are written as multiplications: the
 * operands are routinely negative. */
#define C0_382683433 1567
#define C0_541196100 2217
#define C0_707106781 2896
#define C1_306562965 5352
#define MULC(x, c) (((x) * (c) + 2048) >> 12)

static void fdct_1d(int *d, unsigned step)
{
   int tmp0 = d[0 * step] + d[7 * step], tmp7 = d[0 * step] - d[7 * step];
   int tmp1 = d[1 * step] + d[6 * step], tmp6 = d[1 * step] - d[6 * step];
   int tmp2 = d[2 * step] + d[5 * step], tmp5 = d[2 * step] - d[5 * step];
   int tmp3 = d[3 * step] + d[4 * step], tmp4 = d[3 * step] - d[4 * step];
   int tmp10 = tmp0 + tmp3, tmp13 = tmp0 - tmp3;
   int tmp11 = tmp1 + tmp2, tmp12 = tmp1 - tmp2;
   int z1, z2, z3, z4, z5, z11, z13;

   d[0 * step] = tmp10 + tmp11;
   d[4 * step] = tmp10 - tmp11;
   z1 = MULC(tmp12 + tmp13, C0_707106781);
   d[2 * step] = tmp13 + z1;
   d[6 * step] = tmp13 - z1;

   tmp10 = tmp4 + tmp5;
   tmp11 = tmp5 + tmp6;
   tmp12 = tmp6 + tmp7;
   z5  = MULC(tmp10 - tmp12, C0_382683433);
   z2  = MULC(tmp10, C0_541196100) + z5;
   z4  = MULC(tmp12, C1_306562965) + z5;
   z3  = MULC(tmp11, C0_707106781);
   z11 = tmp7 + z3;
   z13 = tmp7 - z3;
   d[5 * step] = z13 + z2;
   d[3 * step] = z13 - z2;
   d[1 * step] = z11 + z4;
   d[7 * step] = z11 - z4;
}

/* --------------------------------------------------------------------- */

typedef struct
{
   const uint8_t *p;
   size_t         stride;
   unsigned       w, h;     /* the plane's own size */
} rjpeg_plane_t;

static void emit_symbol(rjpeg_bw_t *b, const rjpeg_encoder_t *e,
      unsigned table, unsigned symbol, int value, unsigned size)
{
   if (b->counting)
      b->work->count[table][symbol]++;
   else
   {
      unsigned len = e->len[table][symbol];
      if (!len)
      {
         b->overflow = 1;
         return;
      }
      put_bits(b, e->code[table][symbol], len);
      if (size)
         put_bits(b, (uint32_t)(value < 0 ? value - 1 : value), size);
   }
}

static int quantize(int c, uint32_t recip)
{
   uint32_t m = (uint32_t)(c < 0 ? -c : c);
   int v = (int)((m * recip + 32768u) >> 16);
   return c < 0 ? -v : v;
}

static unsigned magnitude_bits(int value)
{
   unsigned mag = (unsigned)(value < 0 ? -value : value), bits = 0;
   while (mag)
   {
      mag >>= 1;
      bits++;
   }
   return bits;
}

/* Quantise in coding order directly from the transformed block. */
static void code_coefs(rjpeg_bw_t *b, int *d, const rjpeg_encoder_t *e,
      unsigned t, int *pred)
{
   unsigned i, j, run = 0;
   unsigned ac = 2 * t + 1;
   const uint32_t *recip = e->recip[t];
   int flat = 0;
   if (b->scan == RJPEG_DC)
   {
      for (i = 1; i < 64; i++) d[0] += d[i];
   }
   else
   {
      /* A constant row transforms to its sum and seven zeroes.
       * If all rows are constant, only column zero needs a DCT. */
      for (j = 0; j < 8; j++)
      {
         int *row = d + 8 * j;
         for (i = 1; i < 8 && row[i] == row[0]; i++) { }
         if (i < 8) break;
      }
      if (j == 8)
      {
         for (i = 1; i < 8 && d[8*i] == d[0]; i++) { }
         flat = i == 8;
         if (flat)
            d[0] *= 64;
         else
         {
            for (j = 0; j < 8; j++)
            {
               d[8*j] *= 8;
               memset(d + 8*j + 1, 0, 7 * sizeof(*d));
            }
            fdct_1d(d, 8);
         }
      }
      else
      {
         for (j = 0; j < 8; j++) fdct_1d(d + j * 8, 1);
         for (i = 0; i < 8; i++) fdct_1d(d + i, 8);
      }
   }
   if (b->scan != RJPEG_AC)
   {
      int dc = quantize(d[0], recip[0]);
      int diff = dc - *pred;
      unsigned cat = magnitude_bits(diff);
      *pred = dc;
      emit_symbol(b, e, 2 * t, cat, diff, cat);
      if (b->scan == RJPEG_DC) return;
   }
   if (flat)
   {
      emit_symbol(b, e, ac, 0, 0, 0);
      return;
   }
   for (i = 1; i < 64; i++)
   {
      unsigned r = rjpeg_zigzag[i];
      int v = quantize(d[r], recip[r]);
      unsigned cat;
      if (!v)
      {
         run++;
         continue;
      }
      while (run > 15)
      {
         emit_symbol(b, e, ac, 0xF0, 0, 0);
         run -= 16;
      }
      cat = magnitude_bits(v);
      emit_symbol(b, e, ac, (run << 4) | cat, v, cat);
      run = 0;
   }
   if (run)
      emit_symbol(b, e, ac, 0, 0, 0);
}

/* One block from (x, y) of a plane, past-the-edge samples repeating the
 * last ones; coded */
static void code_block(rjpeg_bw_t *b, const rjpeg_plane_t *pl, unsigned x,
      unsigned y, const rjpeg_encoder_t *e, unsigned t, int *pred)
{
   int      d[64];
   unsigned i, j;

   if (x + 8 <= pl->w && y + 8 <= pl->h)
      for (j = 0; j < 8; j++)
      {
         const uint8_t *row = pl->p + (y + j) * pl->stride + x;
         for (i = 0; i < 8; i++)
            d[j * 8 + i] = (int)row[i] - 128;
      }
   else
      for (j = 0; j < 8; j++)
      {
         unsigned       yy  = y + j < pl->h ? y + j : pl->h - 1;
         const uint8_t *row = pl->p + yy * pl->stride;
         for (i = 0; i < 8; i++)
            d[j * 8 + i] = (int)row[x + i < pl->w ? x + i : pl->w - 1] - 128;
      }

   code_coefs(b, d, e, t, pred);
}

/* SOI to SOS: three components (Y at @vs rows to a chroma row) or one, a
 * restart interval when @restart is not 0 */
static void put_headers(rjpeg_bw_t *b, const rjpeg_encoder_t *e,
      unsigned width, unsigned height, unsigned ncomp, unsigned vs,
      unsigned restart)
{
   static const uint8_t jfif[14] =
   { 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0 };
   unsigned i, ntab = ncomp == 3 ? 2 : 1;

   put_byte(b, 0xFF);
   put_byte(b, 0xD8);
   put_marker_len(b, 0xE0, 2 + sizeof(jfif));
   for (i = 0; i < sizeof(jfif); i++)
      put_byte(b, jfif[i]);

   put_marker_len(b, 0xDB, 2 + ntab * 65);
   for (i = 0; i < ntab; i++)
   {
      unsigned k;
      put_byte(b, i);
      for (k = 0; k < 64; k++)
         put_byte(b, e->qt[i][k]);
   }

   put_marker_len(b, b->scan == RJPEG_DC ? 0xC2 : 0xC0, 8 + ncomp * 3);
   put_byte(b, 8);
   put_byte(b, height >> 8);
   put_byte(b, height & 0xFF);
   put_byte(b, width >> 8);
   put_byte(b, width & 0xFF);
   put_byte(b, ncomp);
   if (ncomp == 3)
   {
      put_byte(b, 1); put_byte(b, 0x20 | vs); put_byte(b, 0);
      put_byte(b, 2); put_byte(b, 0x11);      put_byte(b, 1);
      put_byte(b, 3); put_byte(b, 0x11);      put_byte(b, 1);
   }
   else
   {
      put_byte(b, 1); put_byte(b, 0x11);      put_byte(b, 0);
   }

   if (b->work)
   {
      for (i = 0; i < ntab * 2; i++)
         put_dht(b, ((i & 1) << 4) | (i >> 1),
               b->work->bits[i], b->work->vals[i]);
   }
   else
   {
      put_dht(b, 0x00, rjpeg_dc_lum_bits, rjpeg_dc_vals);
      put_dht(b, 0x10, rjpeg_ac_lum_bits, rjpeg_ac_lum_vals);
      if (ncomp == 3)
      {
         put_dht(b, 0x01, rjpeg_dc_chr_bits, rjpeg_dc_vals);
         put_dht(b, 0x11, rjpeg_ac_chr_bits, rjpeg_ac_chr_vals);
      }
   }

   if (restart)
   {
      put_marker_len(b, 0xDD, 4);
      put_byte(b, restart >> 8);
      put_byte(b, restart & 0xFF);
   }

   put_marker_len(b, 0xDA, 6 + 2 * ncomp);
   put_byte(b, ncomp);
   put_byte(b, 1); put_byte(b, 0x00);
   if (ncomp == 3)
   {
      put_byte(b, 2); put_byte(b, b->scan == RJPEG_DC ? 0x10 : 0x11);
      put_byte(b, 3); put_byte(b, b->scan == RJPEG_DC ? 0x10 : 0x11);
   }
   put_byte(b, 0);
   put_byte(b, b->scan == RJPEG_DC ? 0 : 63);
   put_byte(b, 0);
}

static void init_writer(rjpeg_bw_t *b, uint8_t *dst, size_t cap)
{
   b->work     = NULL;
   b->counting = 0;
   b->scan     = RJPEG_SEQUENTIAL;
   b->p        = dst;
   b->pos      = 0;
   b->cap      = cap;
   b->acc      = 0;
   b->nbits    = 0;
   b->overflow = 0;
}

static size_t finish(rjpeg_bw_t *b)
{
   flush_bits(b);
   put_byte(b, 0xFF);
   put_byte(b, 0xD9);
   return b->overflow ? 0 : b->pos;
}

size_t rjpeg_encode(const rjpeg_encoder_t *e, uint8_t *dst, size_t cap,
      unsigned width, unsigned height, enum rjpeg_encode_sampling sampling,
      const uint8_t *y, size_t y_stride,
      const uint8_t *cb, size_t cb_stride,
      const uint8_t *cr, size_t cr_stride)
{
   rjpeg_plane_t pl[3];
   rjpeg_bw_t    b;
   unsigned      mcu_h = sampling == RJPEG_ENCODE_420 ? 16 : 8;
   unsigned      vs    = sampling == RJPEG_ENCODE_420 ? 2 : 1;
   unsigned      mx, my;
   int           pred[3] = { 0, 0, 0 };

   if (!e || !dst || !y || !cb || !cr || !width || !height
         || width > 65535 || height > 65535)
      return 0;

   init_writer(&b, dst, cap);

   pl[0].p = y;  pl[0].stride = y_stride;  pl[0].w = width;  pl[0].h = height;
   pl[1].p = cb; pl[1].stride = cb_stride;
   pl[2].p = cr; pl[2].stride = cr_stride;
   pl[1].w = pl[2].w = (width + 1) / 2;
   pl[1].h = pl[2].h = vs == 2 ? (height + 1) / 2 : height;

   put_headers(&b, e, width, height, 3, vs, 0);
   if (b.overflow)
      return 0;

   for (my = 0; my < height; my += mcu_h)
   {
      for (mx = 0; mx < width; mx += 16)
      {
         unsigned by;
         for (by = 0; by < vs; by++)
         {
            code_block(&b, &pl[0], mx,     my + by * 8, e, 0, &pred[0]);
            code_block(&b, &pl[0], mx + 8, my + by * 8, e, 0, &pred[0]);
         }
         code_block(&b, &pl[1], mx / 2, my / vs, e, 1, &pred[1]);
         code_block(&b, &pl[2], mx / 2, my / vs, e, 1, &pred[2]);
      }
      if (b.overflow)
         return 0;
   }
   return finish(&b);
}

/* One block from the caller's source; coded */
static void code_source_block(rjpeg_bw_t *b, const struct rjpeg_encode_source *src,
      unsigned c, unsigned x, unsigned y, const rjpeg_encoder_t *e, unsigned t,
      int *pred)
{
   uint8_t  px[64];
   int      d[64];
   unsigned i;
   src->block(src->user, c, x, y, px);
   for (i = 0; i < 64; i++)
      d[i] = (int)px[i] - 128;
   code_coefs(b, d, e, t, pred);
}

/* Shared traversal for spectral selection and both optimization passes.
 * Keep the same restart boundaries and DC predictors in both passes. */
static size_t rjpeg_write_scans(const rjpeg_encoder_t *e, uint8_t *dst,
      size_t cap, unsigned width, unsigned height,
      const struct rjpeg_encode_source *src, const rjpeg_plane_t *planes,
      unsigned progressive, rjpeg_huffman_workspace_t *work, int counting)
{
   rjpeg_bw_t b;
   unsigned components = src->grey ? 1 : 3;
   unsigned hs = src->grey ? 1 : 2;
   unsigned vs = !src->grey && src->sampling == RJPEG_ENCODE_420 ? 2 : 1;
   unsigned restart = src->restart_interval;
   unsigned scan;
   if (!e || !dst || !width || width > 65535 || !height || height > 65535
         || restart > 65535) return 0;
   init_writer(&b, dst, cap);
   b.work = work;
   b.counting = counting;
   /* AC histograms do not depend on order or restart predictors.
    * Count both bands during one interleaved source visit. Omit AC
    * for MCU padding that the single-component scans never visit. */
   b.scan = progressive && !counting ? RJPEG_DC : RJPEG_SEQUENTIAL;
   if (!counting)
      put_headers(&b, e, width, height, components, vs, restart);
   for (scan = 0; scan <= (progressive && !counting ? components : 0); scan++)
   {
      unsigned x, y, c, dx, dy, left = restart, rst = 0;
      unsigned w = scan > 1 ? (width + hs-1)/hs : width;
      unsigned h = scan > 1 ? (height + vs-1)/vs : height;
      int pred[3] = {0, 0, 0};
      if (scan)
      {
         b.scan = RJPEG_AC;
         flush_bits(&b);
         put_marker_len(&b, 0xDA, 8);
         put_byte(&b, 1);
         put_byte(&b, scan);
         put_byte(&b, scan > 1 ? 1 : 0);
         put_byte(&b, 1);
         put_byte(&b, 63);
         put_byte(&b, 0);
      }
      for (y = 0; y < h; y += scan ? 8 : 8*vs)
         for (x = 0; x < w; x += scan ? 8 : 8*hs)
         {
            if (b.overflow) return 0;
            if (restart && !left)
            {
               if (!counting)
               {
                  flush_bits(&b);
                  put_byte(&b, 0xff);
                  put_byte(&b, 0xd0 + (rst++ & 7));
               }
               pred[0] = pred[1] = pred[2] = 0;
               left = restart;
            }
            if (restart) left--;
            for (c = scan ? scan-1 : 0; c < (scan ? scan : components); c++)
            {
               unsigned bx = !scan && c ? x/hs : x;
               unsigned by = !scan && c ? y/vs : y;
               for (dy = 0; dy < (!scan && !c ? vs : 1); dy++)
                  for (dx = 0; dx < (!scan && !c ? hs : 1); dx++)
                  {
                     unsigned px = bx + 8 * dx, py = by + 8 * dy;
                     if (counting && progressive)
                        b.scan = !c && (px >= width || py >= height)
                              ? RJPEG_DC : RJPEG_SEQUENTIAL;
                     if (planes)
                        code_block(&b, &planes[c], px, py, e, c != 0, &pred[c]);
                     else
                        code_source_block(&b, src, c, px, py, e, c != 0, &pred[c]);
                  }
            }
         }
   }
   return counting ? 1 : finish(&b);
}

static size_t rjpeg_optimized(const rjpeg_encoder_t *e,
      rjpeg_huffman_workspace_t *work, unsigned progressive,
      uint8_t *dst, size_t cap, unsigned width, unsigned height,
      const struct rjpeg_encode_source *src, const rjpeg_plane_t *planes)
{
   unsigned t;
   if (!work || !cap) return 0;
   memset(work->count, 0, sizeof(work->count));
   if (!rjpeg_write_scans(e, dst, cap, width, height, src, planes,
            progressive, work, 1))
      return 0;
   memcpy(work->tables.qt, e->qt, sizeof(e->qt));
   memcpy(work->tables.recip, e->recip, sizeof(e->recip));
   memset(work->tables.len, 0, sizeof(work->tables.len));
   for (t = 0; t < (src->grey ? 2u : 4u); t++)
      if (!optimize_table(work, t)) return 0;
   return rjpeg_write_scans(&work->tables, dst, cap, width, height,
         src, planes, progressive, work, 0);
}

size_t rjpeg_encode_optimized_blocks(const rjpeg_encoder_t *e,
      rjpeg_huffman_workspace_t *work, unsigned progressive,
      uint8_t *dst, size_t cap, unsigned width, unsigned height,
      const struct rjpeg_encode_source *src)
{
   if (!src || !src->block) return 0;
   return rjpeg_optimized(e, work, progressive, dst, cap, width, height, src, NULL);
}

size_t rjpeg_encode_blocks(const rjpeg_encoder_t *e, uint8_t *dst, size_t cap,
      unsigned width, unsigned height, const struct rjpeg_encode_source *src)
{
   if (!src || !src->block) return 0;
   return rjpeg_write_scans(e, dst, cap, width, height, src, NULL, 0, NULL, 0);
}

size_t rjpeg_encode_progressive_blocks(const rjpeg_encoder_t *e,
      uint8_t *dst, size_t cap, unsigned width, unsigned height,
      const struct rjpeg_encode_source *src)
{
   if (!src || !src->block) return 0;
   return rjpeg_write_scans(e, dst, cap, width, height, src, NULL, 1, NULL, 0);
}

static size_t rjpeg_encode_planes(const rjpeg_encoder_t *e,
      rjpeg_huffman_workspace_t *work, unsigned progressive, uint8_t *dst,
      size_t cap, unsigned width, unsigned height, enum rjpeg_encode_sampling sampling,
      const uint8_t *y, size_t y_stride, const uint8_t *cb, size_t cb_stride,
      const uint8_t *cr, size_t cr_stride)
{
   struct rjpeg_encode_source src;
   rjpeg_plane_t pl[3];
   if (!y || !cb || !cr) return 0;
   memset(&src, 0, sizeof(src));
   src.sampling = sampling;
   pl[0].p = y;  pl[0].stride = y_stride; pl[0].w = width; pl[0].h = height;
   pl[1].p = cb; pl[1].stride = cb_stride;
   pl[2].p = cr; pl[2].stride = cr_stride;
   pl[1].w = pl[2].w = (width + 1)/2;
   pl[1].h = pl[2].h = sampling == RJPEG_ENCODE_420 ? (height + 1)/2 : height;
   if (work)
      return rjpeg_optimized(e, work, progressive, dst, cap, width, height, &src, pl);
   return rjpeg_write_scans(e, dst, cap, width, height, &src, pl, 1, NULL, 0);
}

size_t rjpeg_encode_progressive(const rjpeg_encoder_t *e, uint8_t *dst,
      size_t cap, unsigned width, unsigned height, enum rjpeg_encode_sampling sampling,
      const uint8_t *y, size_t y_stride, const uint8_t *cb, size_t cb_stride,
      const uint8_t *cr, size_t cr_stride)
{
   return rjpeg_encode_planes(e, NULL, 1, dst, cap, width, height, sampling,
         y, y_stride, cb, cb_stride, cr, cr_stride);
}

size_t rjpeg_encode_optimized(const rjpeg_encoder_t *e,
      rjpeg_huffman_workspace_t *work, unsigned progressive,
      uint8_t *dst, size_t cap, unsigned width, unsigned height,
      enum rjpeg_encode_sampling sampling, const uint8_t *y, size_t y_stride,
      const uint8_t *cb, size_t cb_stride, const uint8_t *cr, size_t cr_stride)
{
   if (!work) return 0;
   return rjpeg_encode_planes(e, work, progressive, dst, cap, width, height,
         sampling, y, y_stride, cb, cb_stride, cr, cr_stride);
}
