/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rac3_encode.c).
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
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

/* A basic AC-3 encoder from ATSC A/52:2018 section 8 and the syntax
 * of section 5: the forward transform of 8.2.3 (long blocks only),
 * exponents by 8.2.7 with D15 coding in block 0 and reuse after,
 * the core bit allocation of 7.2 run forward with 8.2.12's nominal
 * parameters and the SNR offset searched to fill the frame, the
 * quantisers of 7.3 with 7.3.5's grouping, and the frame packed as
 * Tables 5.1 to 5.5 with both CRCs of 7.10.1. No coupling, no
 * rematrixing, no block switching: everything an encoder may leave
 * out, left out. */

/*
 * What it implements: AC-3 encoding with long transforms, D15 exponents
 * and frame CRCs.
 *
 * What it does not implement: coupling, rematrixing, block switching or
 * E-AC-3 encoding.
 */

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <limits.h>

#include <retro_inline.h>
#include <formats/rac3.h>
#include "rac3_tables.h"

#define RAC3_PI 3.14159265358979323846
#define ENC_NCH_MAX 5
#define ENC_FULL_BINS 253u /* chbwcod 60 */
#define ENC_LFE_BINS 7u
#define ENC_MDCT_ROWS ((ENC_FULL_BINS + 3u) & ~3u)
#define ENC_LFE_ROWS ((ENC_LFE_BINS + 3u) & ~3u)

/* ---- bit writer ---------------------------------------------------- */

typedef struct
{
   uint8_t *p;
   size_t   cap;    /* bytes; writes past it are counted, not stored */
   size_t   bit;
} rac3_bw_t;

/* Fields are at most 16 bits, so an unaligned field touches at most
 * three bytes. The packet starts cleared, including reserved groups. */
static void rac3_store_bits(rac3_bw_t *w, size_t bit, unsigned v, unsigned n)
{
   size_t byte = bit >> 3;
   unsigned end = (unsigned)(bit & 7) + n;
   uint32_t value = (uint32_t)(v & ((1u << n) - 1)) << (24 - end);
   /* The final 18 bits are reserved for flags and CRC2. Even the
    * last valid field therefore has a three-byte window. Bits
    * outside the field are zero and leave adjacent fields intact. */
   if (byte + 2 >= w->cap) return;
   w->p[byte]     |= (uint8_t)(value >> 16);
   w->p[byte + 1] |= (uint8_t)(value >> 8);
   w->p[byte + 2] |= (uint8_t)value;
}

static void bw_put(rac3_bw_t *w, unsigned v, unsigned n)
{
   if (w->p) rac3_store_bits(w, w->bit, v, n);
   w->bit += n;
}

/* ---- the encoder --------------------------------------------------- */

struct rac3_encoder
{
   unsigned fscod, kbps, frmsizecod_even;
   long     size_acc;              /* which of the two this frame takes */
   int16_t block_budget[2]; /* per-block mantissa bits, or -1 if impossible */
   unsigned acmod, lfeon, nfchans, nchans;
   unsigned slot[ENC_NCH_MAX];     /* stream channel -> input slot */
   unsigned lfe_slot;
   unsigned words_even, words_odd; /* 44.1 kHz: the two sizes */
   /* All transforms finish before exponent selection and bit allocation. */
   union
   {
      float x[1024];
      struct
      {
         uint8_t  exps[ENC_NCH_MAX + 1][256];   /* the frame's shared exponents */
         /* Band scratch expires before the cost table is built. */
         union
         {
            struct
            {
               int bndpsd[50], excite[50];
            } bands;
            uint64_t cost[192];
            uint8_t bap[ENC_NCH_MAX + 1][256];
         } work;
         int mask[ENC_NCH_MAX + 1][50];
      } alloc;
   } scratch;
   float    window512[512];
   /* Overlap and coefficients follow the encoder in one allocation. */
   float *prev;
   float *coef;
};

static const uint8_t enc_nfchans[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };

/* The acmod for a layout and the slot of each stream channel in the
 * input's mask order (FL FR FC LFE BC SL SR ascending). */
typedef struct
{
   unsigned acmod, lfeon, nfchans, nchans, lfe_slot;
   unsigned slot[ENC_NCH_MAX];
} enc_layout_t;

static bool enc_layout(enc_layout_t *e, uint32_t layout)
{
   uint32_t fbw = layout & ~0x008u;
   unsigned lfe = (layout & 0x008u) ? 1 : 0;
   unsigned i, n = 0, pos[16], slot_of_bit[16];
   /* slots in ascending bit order */
   for (i = 0; i < 16; i++) slot_of_bit[i] = 0;
   for (i = 0; i < 16; i++)
      if (layout & (1u << i)) slot_of_bit[i] = n++;
   (void)pos;
   switch (fbw)
   {
      case 0x004u: e->acmod = 1; e->slot[0] = slot_of_bit[2]; break;                              /* C */
      case 0x003u: e->acmod = 2; e->slot[0] = slot_of_bit[0]; e->slot[1] = slot_of_bit[1]; break; /* L R */
      case 0x007u: e->acmod = 3; e->slot[0] = slot_of_bit[0]; e->slot[1] = slot_of_bit[2]; e->slot[2] = slot_of_bit[1]; break;
      case 0x103u: e->acmod = 4; e->slot[0] = slot_of_bit[0]; e->slot[1] = slot_of_bit[1]; e->slot[2] = slot_of_bit[8]; break;
      case 0x107u: e->acmod = 5; e->slot[0] = slot_of_bit[0]; e->slot[1] = slot_of_bit[2]; e->slot[2] = slot_of_bit[1]; e->slot[3] = slot_of_bit[8]; break;
      case 0x603u: e->acmod = 6; e->slot[0] = slot_of_bit[0]; e->slot[1] = slot_of_bit[1]; e->slot[2] = slot_of_bit[9]; e->slot[3] = slot_of_bit[10]; break;
      case 0x607u: e->acmod = 7; e->slot[0] = slot_of_bit[0]; e->slot[1] = slot_of_bit[2]; e->slot[2] = slot_of_bit[1]; e->slot[3] = slot_of_bit[9]; e->slot[4] = slot_of_bit[10]; break;
      default: return false;
   }
   e->lfeon    = lfe;
   e->lfe_slot = lfe ? slot_of_bit[3] : 0;
   e->nfchans  = enc_nfchans[e->acmod];
   e->nchans   = n;
   return true;
}

int rac3_layout_acmod(uint32_t layout)
{
   enc_layout_t l;
   if (!enc_layout(&l, layout))
      return -1;
   return (int)l.acmod;
}

static size_t pack_frame(rac3_encoder_t *e, rac3_bw_t *w, unsigned csnroffst,
      unsigned fsnroffst, unsigned frmsizecod, bool silent);

rac3_encoder_t *rac3_encoder_new(unsigned rate, uint32_t layout, unsigned kbps)
{
   static const uint16_t rates[19] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640 };
   rac3_encoder_t *e;
   unsigned i, code = 19;
   for (i = 0; i < 19; i++) if (rates[i] == kbps) code = i;
   if (code == 19) return NULL;
   if (rate != 48000 && rate != 44100 && rate != 32000) return NULL;
   {
      enc_layout_t l = {0};
      unsigned rows;
      if (!enc_layout(&l, layout)) return NULL;
      /* The paired transform writes complete groups of four bins. */
      rows = l.nfchans * ENC_MDCT_ROWS + l.lfeon * ENC_LFE_ROWS;
      e = (rac3_encoder_t*)calloc(1, sizeof(*e)
            + (l.nchans * 256u + 6u * rows) * sizeof(float));
      if (!e) return NULL;
      e->prev = (float*)(e + 1);
      e->coef = e->prev + l.nchans * 256u;
      e->acmod = l.acmod; e->lfeon = l.lfeon; e->nfchans = l.nfchans;
      e->nchans = l.nchans; e->lfe_slot = l.lfe_slot;
      memcpy(e->slot, l.slot, sizeof(e->slot));
   }
   e->kbps  = kbps;
   e->fscod = rate == 48000 ? 0 : rate == 44100 ? 1 : 2;
   e->frmsizecod_even = code * 2;
   switch (e->fscod)
   {
      case 0: e->words_even = e->words_odd = kbps * 2; break;
      case 1: e->words_even = (kbps * 320u) / 147u; e->words_odd = e->words_even + 1; break;
      default: e->words_even = e->words_odd = kbps * 3; break;
   }
   for (i = 0; i < 256; i++)
   {
      e->window512[i]       = rac3_window[i];
      e->window512[511 - i] = rac3_window[i];
   }
   /* Layout and D15 fix the non-mantissa widths even when 44.1 kHz
    * alternates frame sizes. Include auxdatae, crcrsv and CRC2. */
   {
      rac3_bw_t w = {0};
      unsigned fixed = (unsigned)pack_frame(e, &w, 0, 0, e->frmsizecod_even, true) + 18;
      /* All six blocks share an allocation. Even the largest frame
       * (3840 bytes) has at most 5120 bits per block. */
      for (i = 0; i < 2; i++)
      {
         unsigned bits = (i ? e->words_odd : e->words_even) * 16u;
         e->block_budget[i] = bits < fixed ? -1 : (int16_t)((bits - fixed) / 6);
      }
   }
   return e;
}

void rac3_encoder_reset(rac3_encoder_t *e)
{
   if (!e)
      return;
   /* The remaining work buffers are overwritten for each frame. */
   e->size_acc = 0;
   memset(e->prev, 0, e->nchans * 256u * sizeof(float));
}

void rac3_encoder_free(rac3_encoder_t *e)
{
   free(e);
}

size_t rac3_encoder_frame_bytes(const rac3_encoder_t *e)
{
   return e ? (size_t)e->words_odd * 2 : 0;
}

/* ---- 8.2.3: the forward transform ------------------------------------ */

/* XD[k] = -2/N sum x[n] cos(2 pi/(4N) (2n+1)(2k+1) + pi/4 (2k+1)), the
 * long transform (alpha = 0), on a 512-sample windowed block. A
 * direct sum against the cosine rows needed by the coded bandwidth,
 * rounded up to a multiple of four for the inner loop. */
static float mdct_cos[ENC_MDCT_ROWS][512];
static bool  mdct_cos_have = false;

static void rac3_mdct_init(void)
{
   unsigned n, k;
   if (!mdct_cos_have)
   {
      for (k = 0; k < ENC_MDCT_ROWS; k++)
         for (n = 0; n < 512; n++)
            mdct_cos[k][n] = (float)(-2.0 / 512.0 * cos(2.0 * RAC3_PI / 2048.0 * (double)((2 * n + 1) * (2 * k + 1))
                  + RAC3_PI / 4.0 * (double)(2 * k + 1)));
      mdct_cos_have = true;
   }
}

static void mdct512(const float *x, float *X, float *Y, unsigned bins)
{
   unsigned n, k;
   /* Share four rows across two blocks without changing the order
    * of the four partial sums for each coefficient. */
   for (k = 0; k < bins; k += 4)
   {
      const float *row0 = mdct_cos[k];
      const float *row1 = mdct_cos[k + 1];
      const float *row2 = mdct_cos[k + 2];
      const float *row3 = mdct_cos[k + 3];
#if defined(__clang__)
      /* Keep adjacent samples together. Clang otherwise packs pairs
       * across rows with scalar loads and shuffles for every sample. */
      typedef float float4_t __attribute__((vector_size(16)));
      float4_t sum0 = {0}, sum1 = {0}, sum2 = {0}, sum3 = {0};
      float4_t other0 = {0}, other1 = {0}, other2 = {0}, other3 = {0};
#pragma clang loop unroll_count(2)
      for (n = 0; n < 512; n += 4)
      {
         float4_t samples, next, first, second, third, fourth;
         memcpy(&samples, x + n, sizeof(samples));
         memcpy(&next, x + 512 + n, sizeof(next));
         memcpy(&first, row0 + n, sizeof(first));
         memcpy(&second, row1 + n, sizeof(second));
         memcpy(&third, row2 + n, sizeof(third));
         memcpy(&fourth, row3 + n, sizeof(fourth));
         sum0 += samples * first;
         other0 += next * first;
         sum1 += samples * second;
         other1 += next * second;
         sum2 += samples * third;
         other2 += next * third;
         sum3 += samples * fourth;
         other3 += next * fourth;
      }
#else
      float sum0[4] = {0}, sum1[4] = {0}, sum2[4] = {0}, sum3[4] = {0};
      float other0[4] = {0}, other1[4] = {0}, other2[4] = {0}, other3[4] = {0};
      unsigned lane;
      /* Keep the four lanes together. Early unrolling makes GCC 13
       * shuffle samples across iterations at -O3. */
      for (n = 0; n < 512; n += 4)
#if defined(__GNUC__) && __GNUC__ >= 8
#pragma GCC unroll 1
#endif
         for (lane = 0; lane < 4; lane++)
         {
            sum0[lane] += x[n + lane] * row0[n + lane];
            other0[lane] += x[512 + n + lane] * row0[n + lane];
            sum1[lane] += x[n + lane] * row1[n + lane];
            other1[lane] += x[512 + n + lane] * row1[n + lane];
            sum2[lane] += x[n + lane] * row2[n + lane];
            other2[lane] += x[512 + n + lane] * row2[n + lane];
            sum3[lane] += x[n + lane] * row3[n + lane];
            other3[lane] += x[512 + n + lane] * row3[n + lane];
         }
#endif
      X[k]     = (sum0[0] + sum0[1]) + (sum0[2] + sum0[3]);
      X[k + 1] = (sum1[0] + sum1[1]) + (sum1[2] + sum1[3]);
      X[k + 2] = (sum2[0] + sum2[1]) + (sum2[2] + sum2[3]);
      X[k + 3] = (sum3[0] + sum3[1]) + (sum3[2] + sum3[3]);
      Y[k]     = (other0[0] + other0[1]) + (other0[2] + other0[3]);
      Y[k + 1] = (other1[0] + other1[1]) + (other1[2] + other1[3]);
      Y[k + 2] = (other2[0] + other2[1]) + (other2[2] + other2[3]);
      Y[k + 3] = (other3[0] + other3[1]) + (other3[2] + other3[3]);
   }
}

/* ---- 8.2.7 / 8.2.10: exponents ----------------------------------------- */

static unsigned rac3_peak_exponent(float peak)
{
   /* Scale the 24 exponent steps to bits 24..1. Bit zero represents
    * every smaller value and keeps the leading-zero count defined. */
#if (defined(__GNUC__) || defined(__clang__)) && INT_MAX >= 16777216
   unsigned value = (unsigned)(int)(peak * 33554432.0f) | 1u;
   return (unsigned)__builtin_clz(value) - (sizeof(unsigned) * CHAR_BIT - 25);
#else
   unsigned exponent = 0;
   while (peak < 0.5f && exponent < 24) { peak *= 2.0f; exponent++; }
   return exponent;
#endif
}

/* Six consecutive blocks per channel, with the short LFE rows
 * immediately after the active full-band channels. */
static float *rac3_channel_coef(const rac3_encoder_t *e, unsigned ch)
{
   unsigned slot = ch == ENC_NCH_MAX ? e->nfchans : ch;
   return e->coef + slot * 6u * ENC_MDCT_ROWS;
}

/* The frame's shared exponent per bin is the smallest over the six
 * blocks (the largest coefficient decides), then made D15-legal:
 * exps[0] within 4 bits and every step within +/-2, by lowering
 * exponents (a lower exponent only costs mantissa precision, never
 * legality). */
static void frame_exponents(rac3_encoder_t *e, unsigned ch, unsigned nmant, bool silent)
{
   unsigned blk, i;
   size_t rows = ch == ENC_NCH_MAX ? ENC_LFE_ROWS : ENC_MDCT_ROWS;
   const float *coef = rac3_channel_coef(e, ch);
   uint8_t *ex = e->scratch.alloc.exps[ch];
   if (silent)
   {
      /* Silence starts at 24 everywhere. The DC cap and maximum
       * step of two produce the same ramp for all channels. */
      static const uint8_t ramp[] = {15, 17, 19, 21, 23};
      memcpy(ex, ramp, sizeof(ramp));
      memset(ex + sizeof(ramp), 24, nmant - sizeof(ramp));
      return;
   }
   else
   {
      for (i = 0; i < nmant; i++)
      {
         float peak = 0.0f;
         for (blk = 0; blk < 6; blk++)
         {
            float v = (float)fabs((double)coef[blk * rows + i]);
            /* Larger magnitudes already select exponent zero. */
            v = v < 0.5f ? v : 0.5f;
            if (v > peak) peak = v;
         }
         ex[i] = (uint8_t)rac3_peak_exponent(peak);
      }
   }
   if (ex[0] > 15) ex[0] = 15;
   for (i = 1; i < nmant; i++)
      if (ex[i] > ex[i - 1] + 2) ex[i] = (uint8_t)(ex[i - 1] + 2);
   for (i = nmant - 1; i > 0; i--)
      if (ex[i - 1] > ex[i] + 2) ex[i - 1] = (uint8_t)(ex[i] + 2);
   if (ex[0] > 15) ex[0] = 15;
}

/* ---- 7.2.2 forward: the allocation --------------------------------- */

static int enc_logadd(int a, int b)
{
   int c = a - b;
   int address = (c < 0 ? -c : c) >> 1;
   if (address > 255) address = 255;
   return (c >= 0 ? a : b) + (int)rac3_latab[address];
}

static int enc_calc_lowcomp(int a, int b0, int b1, int bin)
{
   if (bin < 7)
   {
      if ((b0 + 256) == b1) a = 384;
      else if (b0 > b1) a = a - 64 > 0 ? a - 64 : 0;
   }
   else if (bin < 20)
   {
      if ((b0 + 256) == b1) a = 320;
      else if (b0 > b1) a = a - 64 > 0 ? a - 64 : 0;
   }
   else
      a = a - 128 > 0 ? a - 128 : 0;
   return a;
}

/* 8.2.12's nominal parameters, fixed. */
#define ENC_SDCYCOD 2
#define ENC_FDCYCOD 1
#define ENC_SGAINCOD 1
#define ENC_DBPBCOD 2
#define ENC_FLOORCOD 4
#define ENC_FGAINCOD 4

static int rac3_bin_psd(uint8_t exponent)
{
   return 3072 - ((int)exponent << 7);
}

/* Exponents and masking thresholds are fixed for the entire SNR search. */
static void rac3_prepare_mask(rac3_encoder_t *e, unsigned ch, unsigned end)
{
   const uint8_t *exps = e->scratch.alloc.exps[ch];
   int *bndpsd = e->scratch.alloc.work.bands.bndpsd;
   int *excite = e->scratch.alloc.work.bands.excite;
   int *mask = e->scratch.alloc.mask[ch];
   int sdecay = rac3_slowdec[ENC_SDCYCOD], fdecay = rac3_fastdec[ENC_FDCYCOD];
   int sgain = rac3_slowgain[ENC_SGAINCOD], dbknee = rac3_dbpbtab[ENC_DBPBCOD];
   int fgain = rac3_fastgain[ENC_FGAINCOD];
   int fastleak = 0, slowleak = 0, lowcomp = 0;
   unsigned bin, j = 0, bndend, begin, lastbin;

   /* Both bandwidths end at band boundaries (7 and 253 bins).
    * The first 28 bands have one bin each, including all LFE bins. */
   if (end == ENC_LFE_BINS)
      for (; j < ENC_LFE_BINS; j++)
         bndpsd[j] = rac3_bin_psd(exps[j]);
   else
      for (; j < 28; j++)
         bndpsd[j] = rac3_bin_psd(exps[j]);
   for (bndend = j; j < end; bndend++)
   {
      int psd;
      lastbin = rac3_bndtab[bndend + 1];
      psd = rac3_bin_psd(exps[j++]);
      while (j < lastbin)
         psd = enc_logadd(psd, rac3_bin_psd(exps[j++]));
      bndpsd[bndend] = psd;
   }
   {
      lowcomp = enc_calc_lowcomp(lowcomp, bndpsd[0], bndpsd[1], 0);
      excite[0] = bndpsd[0] - fgain - lowcomp;
      lowcomp = enc_calc_lowcomp(lowcomp, bndpsd[1], bndpsd[2], 1);
      excite[1] = bndpsd[1] - fgain - lowcomp;
      begin = 7;
      for (bin = 2; bin < 7; bin++)
      {
         if (!(bndend == 7 && bin == 6))
            lowcomp = enc_calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], (int)bin);
         fastleak = bndpsd[bin] - fgain;
         slowleak = bndpsd[bin] - sgain;
         excite[bin] = fastleak - lowcomp;
         if (!(bndend == 7 && bin == 6))
            if (bndpsd[bin] <= bndpsd[bin + 1]) { begin = bin + 1; break; }
      }
      for (bin = begin; bin < (bndend < 22 ? bndend : 22); bin++)
      {
         if (!(bndend == 7 && bin == 6))
            lowcomp = enc_calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], (int)bin);
         fastleak -= fdecay; if (fastleak < bndpsd[bin] - fgain) fastleak = bndpsd[bin] - fgain;
         slowleak -= sdecay; if (slowleak < bndpsd[bin] - sgain) slowleak = bndpsd[bin] - sgain;
         excite[bin] = (fastleak - lowcomp > slowleak) ? fastleak - lowcomp : slowleak;
      }
      begin = 22;
   }
   for (bin = begin; bin < bndend; bin++)
   {
      fastleak -= fdecay; if (fastleak < bndpsd[bin] - fgain) fastleak = bndpsd[bin] - fgain;
      slowleak -= sdecay; if (slowleak < bndpsd[bin] - sgain) slowleak = bndpsd[bin] - sgain;
      excite[bin] = fastleak > slowleak ? fastleak : slowleak;
   }
   for (bin = 0; bin < bndend; bin++)
   {
      int m;
      if (bndpsd[bin] < dbknee) excite[bin] += (dbknee - bndpsd[bin]) >> 2;
      m = (int)rac3_hth[e->fscod][bin];
      /* Fold the fixed part of the SNR offset into each band once. */
      mask[bin] = (excite[bin] > m ? excite[bin] : m)
            + 15 * 16 * 4 - rac3_floortab[ENC_FLOORCOD];
   }
}

/* A block has at most 5 * 253 + 7 mantissas. Four 16-bit fields
 * hold the direct bit cost (at most 20352) and the counts for the
 * three grouped codes. No field can carry into its neighbour. */
static const uint64_t rac3_mantissa_cost[16] = {
   0, (uint64_t)1 << 16, (uint64_t)1 << 32, 3, (uint64_t)1 << 48, 4,
   5, 6, 7, 8, 9, 10, 11, 12, 14, 16
};

static int rac3_band_base(int mask, int offset)
{
   int floor_ = rac3_floortab[ENC_FLOORCOD];
   int m = mask - offset;
   if (m < 0) m = 0;
   return (3072 - floor_ - (m & 0x1fe0)) >> 5;
}

static uint64_t rac3_apply_snr(rac3_encoder_t *e, unsigned ch, unsigned end,
      unsigned snr, bool trial)
{
   uint64_t cost = 0;
   const int *mask = e->scratch.alloc.mask[ch];
   const uint8_t *exps = e->scratch.alloc.exps[ch];
   uint8_t *bap = e->scratch.alloc.work.bap[ch];
   const int max_base = rac3_band_base(0, 0);
   int offset = (int)snr * 4;
   unsigned i = 0, j = 0;

   if (!snr)
   {
      if (!trial) memset(bap, 0, end);
      return 0;
   }
   /* The first 28 allocation bands contain one bin each. During
    * the SNR search each needs just one cost lookup. */
   if (trial)
   {
      unsigned stop = end < 28 ? end : 28;
      for (; i < stop; i++)
      {
         int address = rac3_band_base(mask[i], offset) - 4 * (int)exps[i];
         if (address < 0) address = 0;
         cost += e->scratch.alloc.work.cost[max_base - address];
      }
      if (i == end) return cost;
      j = i;
   }
   /* The next band boundary is the exclusive end of this band.
    * Both LFE and full-band input end on complete bands. */
   do
   {
      unsigned lastbin = rac3_bndtab[j + 1];
      int m = rac3_band_base(mask[j], offset);
      /* Each exponent step subtracts 128 from the PSD, exactly four
       * allocation table entries after the five-bit shift. */
      if (trial)
      {
         /* The base cannot exceed 3072 / 32. Nonpositive bases
          * can only produce BAP 0. For positive bases the index is
          * at most 95 + 4 * 24, including the largest exponent. */
         if (m <= 0)
            i = lastbin;
         else
         {
            const uint64_t *base = e->scratch.alloc.work.cost + (max_base - m);
            /* After the single-bin bands, Table 7.12 uses widths
             * 3, 6, 12 and 24. The 253-bin bandwidth ends on a
             * band boundary, so no partial triplet remains. */
            for (; i < lastbin; i += 3)
               cost += base[4u * exps[i]] + base[4u * exps[i + 1]]
                     + base[4u * exps[i + 2]];
         }
      }
      else
      {
         for (; i < lastbin; i++)
         {
            int address = m - 4 * (int)exps[i];
            if (address < 0) address = 0;
            if (address > 63) address = 63;
            bap[i] = rac3_baptab[address];
         }
      }
      j++;
   } while (i < end);
   return cost;
}

/* ---- 7.3 forward: quantisation and packing --------------------------- */

static unsigned sym_code(float m, unsigned levels)
{
   /* inverse of (2c + 1 - L) / L: c = (m L + L - 1) / 2, rounded */
   float c = (m * (float)levels + (float)levels - 1.0f) * 0.5f;
   double rounded = (double)c + 0.5;
   /* Truncation equals floor after clamping to nonnegative codes. */
   if (!(rounded > 0)) return 0;
   if (rounded >= levels) return levels - 1;
   return (unsigned)(int)rounded;
}

static unsigned rac3_signed_code(unsigned bits, float m)
{
   int lim = 1 << (bits - 1);
   double scaled = (double)m * (double)lim + 0.5;
   int q;
   if (scaled >= lim) q = lim - 1;
   else if (!(scaled > -lim)) q = -lim;
   else
   {
      q = (int)scaled;
      if (q > scaled) q--;
   }
   return (unsigned)q & ((1u << bits) - 1);
}

/* Grouped codes occupy the position of their first mantissa. Reserve
 * zero bits there, then fill only that field when the group completes.
 * Groups span channels and are zero-padded at the end of each block. */
typedef struct rac3_group
{
   size_t bit;
   unsigned code, left;
} rac3_group_t;

static void rac3_write_group(rac3_bw_t *w, rac3_group_t *g,
      unsigned code, unsigned radix, unsigned count, unsigned bits)
{
   if (!g->left)
   {
      g->bit = w->bit;
      g->code = code;
      g->left = count - 1;
      w->bit += bits;
   }
   else
   {
      g->code = g->code * radix + code;
      if (!--g->left)
         rac3_store_bits(w, g->bit, g->code, bits);
   }
}

/* Zero maps to the midpoint of each symmetric quantizer. Signed
 * mantissas are already zero in the cleared frame. Keep the same
 * group state across channel boundaries as for live input. */
static void rac3_write_silence(rac3_bw_t *w, rac3_group_t *groups,
      const uint8_t *bap, unsigned end)
{
   unsigned i;
   for (i = 0; i < end; i++)
      switch (bap[i])
      {
         case 0: break;
         case 1: rac3_write_group(w, &groups[0], 1, 3, 3, 5); break;
         case 2: rac3_write_group(w, &groups[1], 2, 5, 3, 7); break;
         case 3: bw_put(w, 3, 3); break;
         case 4: rac3_write_group(w, &groups[2], 5, 11, 2, 7); break;
         case 5: bw_put(w, 7, 4); break;
         default: w->bit += rac3_bap_bits[bap[i]]; break;
      }
}

static void rac3_write_channel(const rac3_encoder_t *e, rac3_bw_t *w,
      rac3_group_t *groups, unsigned blk, unsigned ch, unsigned end)
{
   unsigned i;
   unsigned rows = ch == ENC_NCH_MAX ? ENC_LFE_ROWS : ENC_MDCT_ROWS;
   const float *coef = rac3_channel_coef(e, ch) + blk * rows;
   for (i = 0; i < end; i++)
   {
      unsigned bap = e->scratch.alloc.work.bap[ch][i];
      unsigned bits, code;
      float m;
      if (!bap) continue;
      /* frame_exponents bounds the shift to 0..24. */
      m = coef[i] * (float)(1u << e->scratch.alloc.exps[ch][i]);
      switch (bap)
      {
         case 1:
            rac3_write_group(w, &groups[0], sym_code(m, 3), 3, 3, 5);
            continue;
         case 2:
            rac3_write_group(w, &groups[1], sym_code(m, 5), 5, 3, 7);
            continue;
         case 3:
            code = sym_code(m, 7);
            bits = 3;
            break;
         case 4:
            rac3_write_group(w, &groups[2], sym_code(m, 11), 11, 2, 7);
            continue;
         case 5:
            code = sym_code(m, 15);
            bits = 4;
            break;
         default:
            bits = rac3_bap_bits[bap];
            code = rac3_signed_code(bits, m);
            break;
      }
      bw_put(w, code, bits);
   }
}

static void put_exponents(rac3_bw_t *w, const uint8_t *exps, unsigned nmant)
{
   unsigned i;
   unsigned prev = exps[0];
   size_t bit = w->bit;
   w->bit += 4 + 7 * ((nmant - 1) / 3);
   if (!w->p) return;
   rac3_store_bits(w, bit, prev, 4);
   bit += 4;
   /* frame_exponents limits D15 steps to [-2, 2]. For three steps
    * biased by two, expand 25*a + 5*b + c to use each exponent once.
    * Both channel types have an even number of seven-bit groups. */
   for (i = 6; i < nmant; i += 6, bit += 14)
   {
      unsigned mid = exps[i - 3];
      unsigned last = exps[i];
      unsigned hi = 62u + 20u * exps[i - 5] + 4u * exps[i - 4]
            + mid - 25u * prev;
      unsigned lo = 62u + 20u * exps[i - 2] + 4u * exps[i - 1]
            + last - 25u * mid;
      rac3_store_bits(w, bit, (hi << 7) | lo, 14);
      prev = last;
   }
}

/* ---- the frame ------------------------------------------------------- */

/* All six blocks reuse the same bit allocation. Grouped mantissas
 * span channels (including LFE) but restart at each block boundary. */
static bool rac3_block_fits(rac3_encoder_t *e, unsigned snr,
      unsigned channels, unsigned budget)
{
   uint64_t cost = 0;
   unsigned ch;
   for (ch = 0; ch < channels; ch++)
   {
      cost += rac3_apply_snr(e, ch, ENC_FULL_BINS, snr, true);
      /* Direct bits alone can reject a trial before counting groups
       * or evaluating the remaining channels. */
      if ((cost & 0xffff) > budget)
         return false;
   }
   /* Scale identical silent channels before rounding grouped codes. */
   if (channels < e->nfchans)
      cost *= e->nfchans;
   if (e->lfeon)
      cost += rac3_apply_snr(e, ENC_NCH_MAX, ENC_LFE_BINS, snr, true);

   return (unsigned)(cost & 0xffff)
        + 5 * ((((unsigned)(cost >> 16) & 0xffff) + 2) / 3)
        + 7 * ((((unsigned)(cost >> 32) & 0xffff) + 2) / 3)
        + 7 * (((unsigned)(cost >> 48) + 1) / 2) <= budget;
}

/* A count-only writer measures the fixed fields without mantissas. */
static size_t pack_frame(rac3_encoder_t *e, rac3_bw_t *w, unsigned csnroffst,
      unsigned fsnroffst, unsigned frmsizecod, bool silent)
{
   unsigned blk, ch, i;
   unsigned ends[ENC_NCH_MAX];
   /* Reuse headers are all zero. Per channel: blksw, dithflag,
    * two exponent bits. Fixed flags: dynrnge, cplstre, baie,
    * snroffste, deltbaie and skiple. */
   unsigned reuse_bits = 4 * e->nfchans + 6 + (e->acmod == 0)
         + (e->acmod == 2) + e->lfeon;
   /* The first six bytes are aligned. CRC1 stays clear until the
    * packet is complete. A null writer only measures field widths. */
   if (w->p && w->cap >= 6)
   {
      w->p[0] = 0x0b;
      w->p[1] = 0x77;
      w->p[4] = (uint8_t)((e->fscod << 6) | frmsizecod);
      w->p[5] = 8 << 3; /* bsid 8, bsmod complete main */
   }
   w->bit = 48;
   bw_put(w, e->acmod, 3);
   if ((e->acmod & 1) && e->acmod != 1) w->bit += 2;   /* cmixlev -3 dB */
   if (e->acmod & 4) w->bit += 2;                        /* surmixlev -3 dB */
   if (e->acmod == 2) w->bit += 2;                       /* dsurmod */
   /* dialnorm -31 dB, no compression, language or production info. */
   bw_put(w, (e->lfeon << 5) | 31, 6);
   w->bit += 3;
   if (e->acmod == 0)
      bw_put(w, 31 << 3, 8);
   /* copyrightb, origbs, timecod1e, timecod2e, addbsie */
   bw_put(w, 8, 5);

   /* Block zero sets the parameters reused by the other five.
    * The packet starts cleared, including blksw, dithflag and dynrnge. */
   w->bit += 2 * e->nfchans + 1 + (e->acmod == 0);
   bw_put(w, 2, 2);                         /* coupling strategy off */
   if (e->acmod == 2)
      bw_put(w, 16, 5);                     /* rematrixing off */
   for (ch = 0; ch < e->nfchans; ch++) bw_put(w, 1, 2); /* D15 */
   if (e->lfeon) bw_put(w, 1, 1);
   for (ch = 0; ch < e->nfchans; ch++) bw_put(w, 60, 6);   /* chbwcod */
   for (ch = 0; ch < e->nfchans; ch++)
   {
      put_exponents(w, e->scratch.alloc.exps[silent ? 0 : ch], ENC_FULL_BINS);
      w->bit += 2;                     /* gainrng is already zero */
   }
   if (e->lfeon)
      put_exponents(w, e->scratch.alloc.exps[ENC_NCH_MAX], ENC_LFE_BINS);
   /* Bit allocation parameters bracketed by baie and snroffste. */
   bw_put(w, (1u << 12) | (ENC_SDCYCOD << 10) | (ENC_FDCYCOD << 8)
         | (ENC_SGAINCOD << 6) | (ENC_DBPBCOD << 4)
         | (ENC_FLOORCOD << 1) | 1u, 13);
   bw_put(w, csnroffst, 6);
   for (ch = 0; ch < e->nfchans + e->lfeon; ch++)
      bw_put(w, (fsnroffst << 3) | ENC_FGAINCOD, 7);
   w->bit += 2;                             /* deltbaie, skiple */

   if (!w->p)
      return w->bit + 5 * reuse_bits;

   /* The allocation applies to all six blocks. Skip the trailing
    * bins with no mantissa once per channel. */
   for (ch = 0; ch < (silent ? 1u : e->nfchans); ch++)
   {
      unsigned end = ENC_FULL_BINS;
      const uint8_t *bap = e->scratch.alloc.work.bap[ch];
      while (end && !bap[end - 1])
      {
         if (end >= 8)
         {
            uint64_t tail;
            memcpy(&tail, bap + end - 8, sizeof(tail));
            if (!tail)
            {
               end -= 8;
               continue;
            }
         }
         end--;
      }
      ends[ch] = end;
   }

   for (blk = 0; blk < 6; blk++)
   {
      rac3_group_t groups[3] = {{0}};
      if (blk) w->bit += reuse_bits;
      if (silent)
      {
         for (ch = 0; ch < e->nfchans; ch++)
            rac3_write_silence(w, groups, e->scratch.alloc.work.bap[0], ends[0]);
         if (e->lfeon)
            rac3_write_silence(w, groups, e->scratch.alloc.work.bap[ENC_NCH_MAX], ENC_LFE_BINS);
      }
      else
      {
         for (ch = 0; ch < e->nfchans; ch++)
            rac3_write_channel(e, w, groups, blk, ch, ends[ch]);
         if (e->lfeon)
            rac3_write_channel(e, w, groups, blk, ENC_NCH_MAX, ENC_LFE_BINS);
      }
      for (i = 0; i < 3; i++)
      {
         rac3_group_t *g = &groups[i];
         if (!g->left) continue;
         while (g->left)
         {
            g->code *= i == 0 ? 3 : i == 1 ? 5 : 11;
            g->left--;
         }
         rac3_store_bits(w, g->bit, g->code, i == 0 ? 5 : 7);
      }
   }
   /* auxdata: auxdatae = 0 is the last bit before errorcheck; the
    * caller pads the auxbits to put it and crc2 at the end */
   return w->bit;
}

/* AC-3 CRC1 precedes the bytes it covers. Walk those bytes backwards
 * from the required final remainder of zero. The low bit tells us
 * whether the forward step applied the polynomial (0x8005). Undo
 * the shift and feedback, then undo the byte XOR. Two more zero
 * bytes undo the shifts for the CRC1 field itself. */
static uint16_t solve_crc1(const uint8_t *rest, size_t n)
{
   /* Combine the two independent nibble contributions to one byte
    * of reverse CRC feedback (four and eight polynomial steps). */
   static const uint16_t step4[16] = {
      0x0000, 0x7801, 0xf002, 0x8803, 0x6001, 0x1800, 0x9003, 0xe802,
      0xc002, 0xb803, 0x3000, 0x4801, 0xa003, 0xd802, 0x5001, 0x2800
   };
   static const uint16_t step8[16] = {
      0x0000, 0x7f81, 0xff02, 0x8083, 0x7e01, 0x0180, 0x8103, 0xfe82,
      0xfc02, 0x8383, 0x0300, 0x7c81, 0x8203, 0xfd82, 0x7d01, 0x0280
   };
   uint16_t crc = 0;
   size_t i;
   for (i = n + 2; i > 0; i--)
   {
      crc = (uint16_t)((crc >> 8) ^ step4[(crc >> 4) & 15] ^ step8[crc & 15]);
      if (i > 2)
         crc ^= (uint16_t)(rest[i - 3] << 8);
   }
   return crc;
}

static size_t rac3_pack_coefficients(rac3_encoder_t *e, uint8_t *out,
      unsigned words, unsigned frmsizecod, bool silent)
{
   size_t frame_bytes = words * 2;
   size_t frame_bits = frame_bytes * 8;
   size_t used;
   int block_budget = e->block_budget[frmsizecod & 1];
   const unsigned max_base = (unsigned)rac3_band_base(0, 0);
   unsigned ch, lo, hi, best_snr = 0;
   /* Pack every silent full-band channel from channel zero. */
   unsigned channels = silent ? 1 : e->nfchans;
   rac3_bw_t w;

   if (block_budget < 0) return 0;

   /* exponents for the frame */
   for (ch = 0; ch < channels; ch++) frame_exponents(e, ch, ENC_FULL_BINS, silent);
   if (e->lfeon) frame_exponents(e, ENC_NCH_MAX, ENC_LFE_BINS, silent);

   /* the SNR offset: the largest that fits, by bisection on the
    * combined (csnroffst, fsnroffst) in 0..1023 */
   for (ch = 0; ch < channels; ch++)
      rac3_prepare_mask(e, ch, ENC_FULL_BINS);
   if (e->lfeon) rac3_prepare_mask(e, ENC_NCH_MAX, ENC_LFE_BINS);
   /* Reverse the address table so exponent steps are positive.
    * A zero mask gives the largest base (80 at the selected floor).
    * Pad the other end for the maximum exponent offset of 4 * 24. */
   for (lo = 0; lo < max_base; lo++)
      e->scratch.alloc.work.cost[lo] = rac3_mantissa_cost[
            rac3_baptab[lo < max_base - 63 ? 63 : max_base - lo]];
   memset(e->scratch.alloc.work.cost + max_base, 0, 96 * sizeof(uint64_t));
   lo = 0; hi = 1023;
   while (lo <= hi)
   {
      unsigned mid = (lo + hi) / 2;
      if (rac3_block_fits(e, mid, channels, (unsigned)block_budget))
      {
         best_snr = mid;
         lo = mid + 1;
      }
      else { if (mid == 0) break; hi = mid - 1; }
   }
   /* the final pack, for real */
   {
      unsigned cs = best_snr >> 4, fs = best_snr & 15;
      for (ch = 0; ch < channels; ch++) rac3_apply_snr(e, ch, ENC_FULL_BINS, best_snr, false);
      if (e->lfeon) rac3_apply_snr(e, ENC_NCH_MAX, ENC_LFE_BINS, best_snr, false);
      memset(out, 0, frame_bytes);
      w.p = out; w.cap = frame_bytes;
      used = pack_frame(e, &w, cs, fs, frmsizecod, silent);
      if (used > frame_bits - 18) return 0;
   }
   /* crc1 over the first five eighths (7.10.1), crc2 over the rest */
   {
      size_t five_eighths = ((words >> 1) + (words >> 3)) * 2;
      uint16_t c1 = solve_crc1(out + 4, five_eighths - 4);
      uint16_t c2;
      out[2] = (uint8_t)(c1 >> 8);
      out[3] = (uint8_t)c1;
      c2 = rac3_crc16(out + five_eighths, frame_bytes - 2 - five_eighths);
      out[frame_bytes - 2] = (uint8_t)(c2 >> 8);
      out[frame_bytes - 1] = (uint8_t)c2;
   }
   return frame_bytes;
}

size_t rac3_encoder_probe(rac3_encoder_t *e, uint8_t *out, size_t cap)
{
   if (!e || !out || cap < e->words_even * 2u)
      return 0;
   if (e->block_budget[0] < 0)
      return 0;
   /* Silence with zero history has zero coefficients. Warm the table
    * before live input, leaving overlap and frame-size phase untouched. */
   rac3_mdct_init();
   return rac3_pack_coefficients(e, out, e->words_even, e->frmsizecod_even, true);
}

/* These arrays occupy disjoint encoder storage. The input pair is
 * borrowed from the caller only for this transform. */
#if defined(__GNUC__) || defined(__clang__) || defined(_MSC_VER)
#define RAC3_RESTRICT __restrict
#else
#define RAC3_RESTRICT
#endif
static INLINE void rac3_window_pair(float *RAC3_RESTRICT x,
      float *RAC3_RESTRICT prev, const float *window,
      const float *pair, unsigned stride)
{
   unsigned i;
   for (i = 0; i < 256; i++)
   {
      float low = window[i];
      float high = window[256 + i];
      float first = pair[i * stride];
      float second = pair[(256 + i) * stride];
      x[i]       = prev[i] * low;
      x[256 + i] = first * high;
      x[512 + i] = first * low;
      x[768 + i] = second * high;
      prev[i]    = second;
   }
}
#undef RAC3_RESTRICT

/* Keep the stride variants out of the transform loop. GCC otherwise
 * duplicates them when splitting full-band and LFE processing. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void rac3_window_input(float *x, float *prev, const float *window,
      const float *pair, unsigned stride)
{
   /* Constant strides let the compiler vectorize interleaved loads. */
   switch (stride)
   {
      case 1: rac3_window_pair(x, prev, window, pair, 1); break;
      case 2: rac3_window_pair(x, prev, window, pair, 2); break;
      case 3: rac3_window_pair(x, prev, window, pair, 3); break;
      case 4: rac3_window_pair(x, prev, window, pair, 4); break;
      case 5: rac3_window_pair(x, prev, window, pair, 5); break;
      case 6: rac3_window_pair(x, prev, window, pair, 6); break;
      default: rac3_window_pair(x, prev, window, pair, stride); break;
   }
}

size_t rac3_encode_frame(rac3_encoder_t *e, const float *in, uint8_t *out, size_t cap)
{
   unsigned blk, ch, words, frmsizecod;
   float *x;

   if (!e || !in || !out)
      return 0;
   /* 44.1 kHz: the size that keeps the rate exact, alternating */
   if (e->fscod == 1)
   {
      e->size_acc += (long)e->kbps * 320 - (long)e->words_even * 147;
      if (e->size_acc >= 147) { words = e->words_odd; e->size_acc -= 147; frmsizecod = e->frmsizecod_even + 1; }
      else { words = e->words_even; frmsizecod = e->frmsizecod_even; }
   }
   else
   {
      words = e->words_even;
      frmsizecod = e->frmsizecod_even;
   }
   /* Skip the transforms only when even the largest frame cannot
    * fit the fixed fields. A short 44.1 kHz frame may still need
    * to supply overlap for a longer frame that follows. */
   if (cap < words * 2u || e->block_budget[1] < 0)
      return 0;

   /* the transforms: block b covers prev's last 256 and the new 256 */
   rac3_mdct_init();
   x = e->scratch.x;
   for (ch = 0; ch < e->nfchans + e->lfeon; ch++)
   {
      unsigned sch  = ch < e->nfchans ? ch : ENC_NCH_MAX;
      unsigned slot = ch < e->nfchans ? e->slot[ch] : e->lfe_slot;
      float *prev = e->prev + ch * 256u;
      float *coef = rac3_channel_coef(e, sch);
      unsigned stride = e->nchans;
      unsigned rows = sch == ENC_NCH_MAX ? ENC_LFE_ROWS : ENC_MDCT_ROWS;
      /* Keep the second half of each pair as overlap for the next
       * pair, including the first pair of the following frame. */
      for (blk = 0; blk < 6; blk += 2)
      {
         const float *pair = in + slot + blk * 256 * stride;
         rac3_window_input(x, prev, e->window512, pair, stride);
         mdct512(x, coef + blk * rows, coef + (blk + 1) * rows,
               ch < e->nfchans ? ENC_FULL_BINS : ENC_LFE_BINS);
      }
   }
   return rac3_pack_coefficients(e, out, words, frmsizecod, false);
}
