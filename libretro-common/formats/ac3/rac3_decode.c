/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (rac3_decode.c).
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

/* An AC-3 decoder from ATSC A/52:2018 sections 5, 6 and 7, with
 * E-AC-3 enhanced coupling from ETSI TS 102 366 V1.4.1 E.2.5: the syntax of section 5.3, exponent decoding of
 * 7.1.3, the parametric bit allocation of 7.2.2 in its seven steps,
 * the mantissas of 7.3, coupling of 7.4, rematrixing of 7.5, dynamic
 * range of 7.7.1, and the transforms of 7.9.4 with the window of
 * 7.33. Section numbers are given where the code follows the text. */

/*
 * What it implements: AC-3 decoding and independent E-AC-3 decoding at
 * 32, 44.1 and 48 kHz, with coupling, rematrixing, spectral extension
 * (including attenuation and reusable band coordinates), enhanced coupling
 * (ETSI amplitude scaling), and PCM output.
 *
 * What it does not implement: E-AC-3 dependent-substream assembly,
 * adaptive hybrid transforms or reduced-rate decoding. ECPL follows ETSI TS 102 366 V1.4.1; the
 * ATSC-only phase/chaos synthesis model is not used.
 */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "rac3_output.h"
#include "../audio_pcm.h"
#include "rac3_tables.h"

#define RAC3_PI 3.14159265358979323846

/* ---- bit reader ---------------------------------------------------- */

typedef struct
{
   const uint8_t *p;
   size_t len;     /* bytes */
   size_t bit;
   bool   over;
} rac3_br_t;

static unsigned br_get(rac3_br_t *b, unsigned n)
{
   unsigned v = 0;
   while (n--)
   {
      size_t byte = b->bit >> 3;
      if (byte >= b->len)
      {
         b->over = true;
         return 0;
      }
      v = (v << 1) | ((b->p[byte] >> (7 - (b->bit & 7))) & 1u);
      b->bit++;
   }
   return v;
}

static int br_gets(rac3_br_t *b, unsigned n)
{
   /* two's complement of n bits */
   unsigned v = br_get(b, n);
   return (v & (1u << (n - 1))) ? (int)v - (int)(1u << n) : (int)v;
}

/* ---- the decoder's state ----------------------------------------- */

#define RAC3_NCH_MAX 5   /* full-bandwidth channels */

typedef struct
{
   /* per audio block, kept across blocks where the syntax reuses */
   unsigned blksw[RAC3_NCH_MAX];
   unsigned dithflag[RAC3_NCH_MAX];
   unsigned dynrng, dynrng2;
   unsigned cplinu;
   unsigned chincpl[RAC3_NCH_MAX];
   unsigned phsflginu;
   unsigned cplbegf;
   int      cplendf;       /* SPX may place the end below code zero */
   unsigned ncplsubnd, ncplbnd;
   unsigned cplbndstrc[18];
   float    cplco[RAC3_NCH_MAX][18];   /* per sub-band after expansion */
   unsigned phsflg[18];
   unsigned rematflg[4];
   unsigned chexpstr[RAC3_NCH_MAX], cplexpstr, lfeexpstr;
   unsigned chbwcod[RAC3_NCH_MAX];
   uint8_t  exps[RAC3_NCH_MAX][256];
   uint8_t  cplexps[256];
   uint8_t  lfeexps[7];
   unsigned endmant[RAC3_NCH_MAX];
   unsigned cplstrtmant, cplendmant;
   /* bit allocation parameters */
   unsigned sdcycod, fdcycod, sgaincod, dbpbcod, floorcod;
   unsigned csnroffst;
   unsigned fsnroffst[RAC3_NCH_MAX], fgaincod[RAC3_NCH_MAX];
   unsigned cplfsnroffst, cplfgaincod;
   unsigned lfefsnroffst, lfefgaincod;
   unsigned cplfleak, cplsleak;
   /* delta bit allocation */
   unsigned cpldeltbae, deltbae[RAC3_NCH_MAX];
   unsigned cpldeltnseg, cpldeltoffst[8], cpldeltlen[8], cpldeltba[8];
   unsigned deltnseg[RAC3_NCH_MAX], deltoffst[RAC3_NCH_MAX][8], deltlen[RAC3_NCH_MAX][8], deltba[RAC3_NCH_MAX][8];
   /* bit allocation output */
   uint8_t  bap[RAC3_NCH_MAX][256];
   uint8_t  cplbap[256];
   uint8_t  lfebap[7];
} rac3_block_t;

struct rac3_decoder
{
   /* What survives rac3_decoder_reset: the caller's setting and the
    * tables made once.  Everything from acmod on is stream state, and
    * a reset zeroes it as the calloc in rac3_decoder_new did. */
   bool     drc;
   /* transform twiddles and the IFFT tables, made once */
   float    xcos1[128], xsin1[128], xcos2[64], xsin2[64];
   float    fft_cos[128], fft_sin[128];
   float    spx_atten[32][3];
   unsigned acmod, nfchans, lfeon, fscod;
   unsigned cmixlev, surmixlev;
   /* the transform coefficients of the block, per channel, and the LFE */
   float    coef[RAC3_NCH_MAX][256];
   float    lfecoef[256];
   /* overlap-add delay per output channel (fbw + lfe) */
   float    delay[RAC3_NCH_MAX + 1][256];
   /* grouped-mantissa state carried across channels within a block */
   int      grp1_left, grp1_codes[3];
   int      grp2_left, grp2_codes[3];
   int      grp4_left, grp4_codes[2];
   uint32_t dither;
   rac3_block_t blk;
   /* E-AC-3 (Annex E): what the audio frame header fixes for its
    * blocks, read once and used by every block; zero for AC-3. */
   struct
   {
      bool     on;
      unsigned nblocks;
      unsigned strmtyp;
      unsigned blkswe, dithflage, bamode, frmfgaincode, dbaflde, skipflde;
      unsigned snroffststr, frmcsnroffst, frmfsnroffst;
      unsigned cplstre[6], cplinu[6];
      unsigned cplexpstr[6], chexpstr[6][RAC3_NCH_MAX], lfeexpstr[6];
      unsigned firstcplcos[RAC3_NCH_MAX], firstcplleak;
      unsigned spxinu, chinspx[RAC3_NCH_MAX], firstspxcos[RAC3_NCH_MAX];
      unsigned spxcopy, spxbegin, spxend, spxbegf, nspxbands;
      unsigned spxjoin[17], spxsize[17];
      int      spxattencod[RAC3_NCH_MAX];
      float    spxsignal[RAC3_NCH_MAX][17], spxnoise[RAC3_NCH_MAX][17];
      unsigned ecplinu, ecplbands;
      unsigned ecpljoin[22], ecplsize[22];
      uint8_t ecplamp[RAC3_NCH_MAX][22];
      unsigned cplbndstrc_set;   /* a banding read or defaulted this frame */
      bool     ahte;
      unsigned chahtinu[RAC3_NCH_MAX], cplahtinu, lfeahtinu;
   } e;
   /* scratch, here rather than on the stack: the decoder runs on
    * threads with small stacks on some targets */
   float    cplcoef[256];
   float    x[512];
   int      psd[256], bndpsd[50], excite[50], mask[50];
   float    zr[128], zi[128];               /* the transforms' complex scratch */
   float    z2r[64], z2i[64], X1[128], X2[128];
};

/* ---- setup ---------------------------------------------------------- */

rac3_decoder_t *rac3_decoder_new(void)
{
   rac3_decoder_t *d = (rac3_decoder_t*)calloc(1, sizeof(*d));
   unsigned k;
   if (!d)
      return NULL;
   d->drc    = true;
   d->dither = 0x12345678u;
   /* 7.9.4.1 step 2 and 7.9.4.2 step 2: the pre/post twiddles */
   for (k = 0; k < 128; k++)
   {
      d->xcos1[k] = (float)-cos(2.0 * RAC3_PI * (8.0 * k + 1.0) / (8.0 * 512.0));
      d->xsin1[k] = (float)-sin(2.0 * RAC3_PI * (8.0 * k + 1.0) / (8.0 * 512.0));
      d->fft_cos[k] = (float)cos(2.0 * RAC3_PI * k / 128.0);
      d->fft_sin[k] = (float)sin(2.0 * RAC3_PI * k / 128.0);
   }
   for (k = 0; k < 64; k++)
   {
      d->xcos2[k] = (float)-cos(2.0 * RAC3_PI * (8.0 * k + 1.0) / (4.0 * 512.0));
      d->xsin2[k] = (float)-sin(2.0 * RAC3_PI * (8.0 * k + 1.0) / (4.0 * 512.0));
   }
   /* Annex E Table E3.14; retained with the transform tables at reset. */
   for (k = 0; k < 32; k++)
   {
      unsigned j;
      for (j = 0; j < 3; j++) d->spx_atten[k][j] = (float)pow(2.0, -(double)((k + 1) * (j + 1)) / 15.0);
   }
   return d;
}

void rac3_decoder_free(rac3_decoder_t *d)
{
   free(d);
}

void rac3_decoder_reset(rac3_decoder_t *d)
{
   if (!d)
      return;
   memset(&d->acmod, 0, sizeof(*d) - offsetof(rac3_decoder_t, acmod));
   d->dither = 0x12345678u;
}

void rac3_decoder_set_drc(rac3_decoder_t *d, bool on)
{
   if (d)
      d->drc = on;
}

/* ---- 7.1.3 exponent decoding --------------------------------------- */

/* ngrps groups of 7-bit mapped values from the stream, starting from
 * the absolute exponent absexp, into exps[0..]; grpsize is 1, 2 or 4
 * for D15, D25, D45. Writes exps[0] = absexp then the decoded ones.
 * Returns false if an exponent would leave 0..24. */
static bool decode_exponents(rac3_br_t *b, unsigned ngrps, unsigned grpsize,
      unsigned absexp, uint8_t *exps, bool first_is_absexp)
{
   unsigned grp, i;
   int prev = (int)absexp;
   uint8_t *out = exps;
   if (first_is_absexp)
      *out++ = (uint8_t)absexp;
   for (grp = 0; grp < ngrps; grp++)
   {
      unsigned gexp = br_get(b, 7);
      int dexp[3];
      dexp[0] = (int)(gexp / 25);
      dexp[1] = (int)((gexp % 25) / 5);
      dexp[2] = (int)((gexp % 25) % 5);
      for (i = 0; i < 3; i++)
      {
         unsigned r;
         int e = prev + dexp[i] - 2;
         if (e < 0 || e > 24)
            return false;
         for (r = 0; r < grpsize; r++)
            *out++ = (uint8_t)e;
         prev = e;
      }
   }
   return !b->over;
}

/* ---- 7.2.2 parametric bit allocation ------------------------------- */

static int logadd(int a, int b)
{
   int c = a - b;
   int address = (c < 0 ? -c : c) >> 1;
   if (address > 255) address = 255;
   return (c >= 0 ? a : b) + (int)rac3_latab[address];
}

static int calc_lowcomp(int a, int b0, int b1, int bin)
{
   if (bin < 7)
   {
      if ((b0 + 256) == b1)
         a = 384;
      else if (b0 > b1)
         a = a - 64 > 0 ? a - 64 : 0;
   }
   else if (bin < 20)
   {
      if ((b0 + 256) == b1)
         a = 320;
      else if (b0 > b1)
         a = a - 64 > 0 ? a - 64 : 0;
   }
   else
      a = a - 128 > 0 ? a - 128 : 0;
   return a;
}

/* One exponent set through the seven steps, into bap[start..end).
 * is_cpl selects the coupling initialisation; deltbae/nseg/... the
 * delta allocation of that set. */
static void bit_allocation(rac3_decoder_t *d, const rac3_block_t *k,
      const uint8_t *exps, unsigned start, unsigned end,
      unsigned fgaincod, unsigned fsnroffst, bool is_cpl, bool is_lfe,
      unsigned deltbae, unsigned deltnseg, const unsigned *deltoffst,
      const unsigned *deltlen, const unsigned *deltba,
      uint8_t *bap)
{
   int *psd = d->psd, *bndpsd = d->bndpsd, *excite = d->excite, *mask = d->mask;
   int sdecay, fdecay, sgain, dbknee, floor_, fgain, snroffset;
   int fastleak = 0, slowleak = 0, lowcomp = 0;
   unsigned bin, j, kk, bndstrt, bndend, begin, lastbin;

   /* 7.2.2.1.1: every SNR offset zero means no bits anywhere */
   if (k->csnroffst == 0 && fsnroffst == 0)
   {
      memset(bap + start, 0, end - start);
      return;
   }
   sdecay = rac3_slowdec[k->sdcycod];
   fdecay = rac3_fastdec[k->fdcycod];
   sgain  = rac3_slowgain[k->sgaincod];
   dbknee = rac3_dbpbtab[k->dbpbcod];
   floor_ = rac3_floortab[k->floorcod];
   if (floor_ == 0xf800)
      floor_ = (int)(int16_t)0xf800;
   fgain  = rac3_fastgain[fgaincod];
   /* (((csnroffst - 15) << 4) + fsnroffst) << 2, as multiplies so a
    * negative csnroffst - 15 is defined. */
   snroffset = ((((int)k->csnroffst - 15) * 16) + (int)fsnroffst) * 4;
   if (is_cpl)
   {
      fastleak = ((int)k->cplfleak << 8) + 768;
      slowleak = ((int)k->cplsleak << 8) + 768;
   }

   /* 7.2.2.2 */
   for (bin = start; bin < end; bin++)
      psd[bin] = 3072 - ((int)exps[bin] << 7);

   /* 7.2.2.3 */
   j  = start;
   kk = rac3_masktab[start];
   do
   {
      unsigned i;
      lastbin = rac3_bndtab[kk] + rac3_bndsz[kk];
      if (lastbin > end) lastbin = end;
      bndpsd[kk] = psd[j];
      j++;
      for (i = j; i < lastbin; i++)
      {
         bndpsd[kk] = logadd(bndpsd[kk], psd[j]);
         j++;
      }
      kk++;
   } while (end > lastbin);

   /* 7.2.2.4 */
   bndstrt = rac3_masktab[start];
   bndend  = rac3_masktab[end - 1] + 1;
   if (bndstrt == 0)   /* fbw and lfe */
   {
      lowcomp = calc_lowcomp(lowcomp, bndpsd[0], bndpsd[1], 0);
      excite[0] = bndpsd[0] - fgain - lowcomp;
      lowcomp = calc_lowcomp(lowcomp, bndpsd[1], bndpsd[2], 1);
      excite[1] = bndpsd[1] - fgain - lowcomp;
      begin = 7;
      for (bin = 2; bin < 7; bin++)
      {
         if (!(bndend == 7 && bin == 6))
            lowcomp = calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], (int)bin);
         fastleak = bndpsd[bin] - fgain;
         slowleak = bndpsd[bin] - sgain;
         excite[bin] = fastleak - lowcomp;
         if (!(bndend == 7 && bin == 6))
         {
            if (bndpsd[bin] <= bndpsd[bin + 1])
            {
               begin = bin + 1;
               break;
            }
         }
      }
      for (bin = begin; bin < (bndend < 22 ? bndend : 22); bin++)
      {
         if (!(bndend == 7 && bin == 6))
            lowcomp = calc_lowcomp(lowcomp, bndpsd[bin], bndpsd[bin + 1], (int)bin);
         fastleak -= fdecay;
         if (fastleak < bndpsd[bin] - fgain) fastleak = bndpsd[bin] - fgain;
         slowleak -= sdecay;
         if (slowleak < bndpsd[bin] - sgain) slowleak = bndpsd[bin] - sgain;
         excite[bin] = (fastleak - lowcomp > slowleak) ? fastleak - lowcomp : slowleak;
      }
      begin = 22;
   }
   else                /* coupling channel */
      begin = bndstrt;
   for (bin = begin; bin < bndend; bin++)
   {
      fastleak -= fdecay;
      if (fastleak < bndpsd[bin] - fgain) fastleak = bndpsd[bin] - fgain;
      slowleak -= sdecay;
      if (slowleak < bndpsd[bin] - sgain) slowleak = bndpsd[bin] - sgain;
      excite[bin] = fastleak > slowleak ? fastleak : slowleak;
   }

   /* 7.2.2.5 */
   for (bin = bndstrt; bin < bndend; bin++)
   {
      int m;
      if (bndpsd[bin] < dbknee)
         excite[bin] += (dbknee - bndpsd[bin]) >> 2;
      m = (int)rac3_hth[d->fscod][bin];
      mask[bin] = excite[bin] > m ? excite[bin] : m;
   }

   /* 7.2.2.6 */
   if (deltbae == 0 || deltbae == 1)
   {
      unsigned seg, band = 0;
      for (seg = 0; seg < deltnseg + 1; seg++)
      {
         int delta;
         unsigned c;
         band += deltoffst[seg];
         if (deltba[seg] >= 4)
            delta = ((int)deltba[seg] - 3) * 128;
         else
            delta = ((int)deltba[seg] - 4) * 128;
         for (c = 0; c < deltlen[seg]; c++)
         {
            if (band < 50)
               mask[band] += delta;
            band++;
         }
      }
   }

   /* 7.2.2.7 */
   {
      unsigned i = start;
      j = rac3_masktab[start];
      do
      {
         unsigned c;
         lastbin = rac3_bndtab[j] + rac3_bndsz[j];
         if (lastbin > end) lastbin = end;
         mask[j] -= snroffset;
         mask[j] -= floor_;
         if (mask[j] < 0)
            mask[j] = 0;
         mask[j] &= 0x1fe0;
         mask[j] += floor_;
         for (c = i; c < lastbin; c++)
         {
            int address = (psd[i] - mask[j]) >> 5;
            if (address < 0) address = 0;
            if (address > 63) address = 63;
            bap[i] = rac3_baptab[address];
            i++;
         }
         j++;
      } while (end > lastbin);
   }
   (void)is_lfe;
}

/* ---- 7.3 mantissas --------------------------------------------------- */

/* Symmetric quantizer value for level L and code c: (2c + 1 - L) / L. */
static float sym_value(unsigned levels, unsigned code)
{
   return (float)(2 * (int)code + 1 - (int)levels) / (float)levels;
}

/* The dither of 7.3.4: uniform in about +/-0.707. */
static float next_dither(rac3_decoder_t *d)
{
   d->dither = d->dither * 1664525u + 1013904223u;
   return ((float)(int16_t)(d->dither >> 16) / 32768.0f) * 0.707f;
}

/* One mantissa by its bap, as a fraction, from the stream; the
 * grouped kinds are shared across sets within a block (7.3.5). */
static float read_mantissa(rac3_decoder_t *d, rac3_br_t *b, unsigned bap, bool dith)
{
   unsigned code;
   switch (bap)
   {
      case 0:
         return dith ? next_dither(d) : 0.0f;
      case 1:
         if (d->grp1_left == 0)
         {
            code = br_get(b, 5);
            d->grp1_codes[0] = (int)(code / 9);
            d->grp1_codes[1] = (int)((code % 9) / 3);
            d->grp1_codes[2] = (int)((code % 9) % 3);
            d->grp1_left = 3;
         }
         code = (unsigned)d->grp1_codes[3 - d->grp1_left];
         d->grp1_left--;
         return sym_value(3, code < 3 ? code : 2);
      case 2:
         if (d->grp2_left == 0)
         {
            code = br_get(b, 7);
            d->grp2_codes[0] = (int)(code / 25);
            d->grp2_codes[1] = (int)((code % 25) / 5);
            d->grp2_codes[2] = (int)((code % 25) % 5);
            d->grp2_left = 3;
         }
         code = (unsigned)d->grp2_codes[3 - d->grp2_left];
         d->grp2_left--;
         return sym_value(5, code < 5 ? code : 4);
      case 3:
         code = br_get(b, 3);
         return sym_value(7, code < 7 ? code : 6);
      case 4:
         if (d->grp4_left == 0)
         {
            code = br_get(b, 7);
            d->grp4_codes[0] = (int)(code / 11);
            d->grp4_codes[1] = (int)(code % 11);
            d->grp4_left = 2;
         }
         code = (unsigned)d->grp4_codes[2 - d->grp4_left];
         d->grp4_left--;
         return sym_value(11, code < 11 ? code : 10);
      case 5:
         code = br_get(b, 4);
         return sym_value(15, code < 15 ? code : 14);
      default:
      {
         /* 7.3.2: asymmetric two's complement fraction of bap_bits bits */
         unsigned bits = rac3_bap_bits[bap];
         int v = br_gets(b, bits);
         return (float)v / (float)(1u << (bits - 1));
      }
   }
}

/* A set of mantissas into coef[start..end) scaled by their exponents. */
static void read_mantissas(rac3_decoder_t *d, rac3_br_t *b, const uint8_t *bap,
      const uint8_t *exps, unsigned start, unsigned end, bool dith, float *coef)
{
   unsigned bin;
   for (bin = start; bin < end; bin++)
   {
      float m = read_mantissa(d, b, bap[bin], dith);
      coef[bin] = (float)ldexp((double)m, -(int)exps[bin]);
   }
}

/* ---- 7.9.4 the transforms -------------------------------------------- */

/* N/4 = 128 point complex IFFT, radix-2, in place. Also serves the
 * 64-point one with stride 2 in the twiddles. */
static void ifft(const rac3_decoder_t *d, float *re, float *im, unsigned n)
{
   unsigned i, j, k, len, stride = 128 / n;
   /* bit reversal */
   for (i = 1, j = 0; i < n; i++)
   {
      unsigned bit = n >> 1;
      for (; j & bit; bit >>= 1) j ^= bit;
      j ^= bit;
      if (i < j)
      {
         float t = re[i]; re[i] = re[j]; re[j] = t;
         t = im[i]; im[i] = im[j]; im[j] = t;
      }
   }
   for (len = 2; len <= n; len <<= 1)
   {
      unsigned step = n / len;
      for (i = 0; i < n; i += len)
      {
         for (k = 0; k < len / 2; k++)
         {
            /* e^{+j 2 pi k / len}: an inverse transform */
            float wr = d->fft_cos[k * step * stride];
            float wi = d->fft_sin[k * step * stride];
            float ur = re[i + k], ui = im[i + k];
            float vr = re[i + k + len / 2] * wr - im[i + k + len / 2] * wi;
            float vi = re[i + k + len / 2] * wi + im[i + k + len / 2] * wr;
            re[i + k] = ur + vr;            im[i + k] = ui + vi;
            re[i + k + len / 2] = ur - vr;  im[i + k + len / 2] = ui - vi;
         }
      }
   }
}

/* 7.9.4.1: 512-point, X[0..255] to x[0..511] windowed. */
static void imdct512(rac3_decoder_t *d, const float *X, float *x)
{
   float *zr = d->zr, *zi = d->zi;
   unsigned k, n;
   const unsigned N = 512;
   for (k = 0; k < N / 4; k++)
   {
      float a = X[N / 2 - 2 * k - 1], bb = X[2 * k];
      zr[k] = a * d->xcos1[k] - bb * d->xsin1[k];
      zi[k] = bb * d->xcos1[k] + a * d->xsin1[k];
   }
   ifft(d, zr, zi, 128);
   for (n = 0; n < N / 4; n++)
   {
      float r = zr[n], i = zi[n];
      zr[n] = r * d->xcos1[n] - i * d->xsin1[n];
      zi[n] = i * d->xcos1[n] + r * d->xsin1[n];
   }
   for (n = 0; n < N / 8; n++)
   {
      x[2 * n]               = -zi[N / 8 + n]         * rac3_window[2 * n];
      x[2 * n + 1]           =  zr[N / 8 - n - 1]     * rac3_window[2 * n + 1];
      x[N / 4 + 2 * n]       = -zr[n]                 * rac3_window[N / 4 + 2 * n];
      x[N / 4 + 2 * n + 1]   =  zi[N / 4 - n - 1]     * rac3_window[N / 4 + 2 * n + 1];
      x[N / 2 + 2 * n]       = -zr[N / 8 + n]         * rac3_window[N / 2 - 2 * n - 1];
      x[N / 2 + 2 * n + 1]   =  zi[N / 8 - n - 1]     * rac3_window[N / 2 - 2 * n - 2];
      x[3 * N / 4 + 2 * n]   =  zi[n]                 * rac3_window[N / 4 - 2 * n - 1];
      x[3 * N / 4 + 2 * n + 1] = -zr[N / 4 - n - 1]   * rac3_window[N / 4 - 2 * n - 2];
   }
}

/* 7.9.4.2: two 256-point transforms on the even and odd coefficients. */
static void imdct256(rac3_decoder_t *d, const float *X, float *x)
{
   float *X1 = d->X1, *X2 = d->X2, *z1r = d->zr, *z1i = d->zi, *z2r = d->z2r, *z2i = d->z2i;
   unsigned k, n;
   const unsigned N = 512;
   for (k = 0; k < N / 4; k++)
   {
      X1[k] = X[2 * k];
      X2[k] = X[2 * k + 1];
   }
   for (k = 0; k < N / 8; k++)
   {
      float a1 = X1[N / 4 - 2 * k - 1], b1 = X1[2 * k];
      float a2 = X2[N / 4 - 2 * k - 1], b2 = X2[2 * k];
      z1r[k] = a1 * d->xcos2[k] - b1 * d->xsin2[k];
      z1i[k] = b1 * d->xcos2[k] + a1 * d->xsin2[k];
      z2r[k] = a2 * d->xcos2[k] - b2 * d->xsin2[k];
      z2i[k] = b2 * d->xcos2[k] + a2 * d->xsin2[k];
   }
   ifft(d, z1r, z1i, 64);
   ifft(d, z2r, z2i, 64);
   for (n = 0; n < N / 8; n++)
   {
      float r, i;
      r = z1r[n]; i = z1i[n];
      z1r[n] = r * d->xcos2[n] - i * d->xsin2[n];
      z1i[n] = i * d->xcos2[n] + r * d->xsin2[n];
      r = z2r[n]; i = z2i[n];
      z2r[n] = r * d->xcos2[n] - i * d->xsin2[n];
      z2i[n] = i * d->xcos2[n] + r * d->xsin2[n];
   }
   for (n = 0; n < N / 8; n++)
   {
      x[2 * n]                 = -z1i[n]              * rac3_window[2 * n];
      x[2 * n + 1]             =  z1r[N / 8 - n - 1]  * rac3_window[2 * n + 1];
      x[N / 4 + 2 * n]         = -z1r[n]              * rac3_window[N / 4 + 2 * n];
      x[N / 4 + 2 * n + 1]     =  z1i[N / 8 - n - 1]  * rac3_window[N / 4 + 2 * n + 1];
      x[N / 2 + 2 * n]         = -z2r[n]              * rac3_window[N / 2 - 2 * n - 1];
      x[N / 2 + 2 * n + 1]     =  z2i[N / 8 - n - 1]  * rac3_window[N / 2 - 2 * n - 2];
      x[3 * N / 4 + 2 * n]     =  z2i[n]              * rac3_window[N / 4 - 2 * n - 1];
      x[3 * N / 4 + 2 * n + 1] = -z2r[N / 8 - n - 1]  * rac3_window[N / 4 - 2 * n - 2];
   }
}

/* The 512-entry window from the 256 stored: w[n] for n >= 256 is
 * w[511 - n]. The indexing above uses only the first half's indices
 * except the mirrored ones, which are written as N/2 - 2n - 1 etc,
 * all below 256. */

/* Overlap-add of 7.9.4.1 step 6, into out (stride, one channel). */
static void overlap_add(float *delay, const float *x, float *out,
      int16_t *out16, unsigned blk, unsigned slot, unsigned stride,
      const struct rac3_output_map *map)
{
   unsigned n, offset;
   if (map)
   {
      unsigned c;
      /* All destinations of a split surround channel need the same
       * previous overlap. Advance it once, even for an omitted LFE. */
      for (c = 0; c < map->channels; c++)
      {
         if ((unsigned)map->source[c] != slot)
            continue;
         offset = blk * 256 * map->channels + c;
         for (n = 0; n < 256; n++, offset += map->channels)
         {
            float value = 2.0f * (x[n] + delay[n]);
            value *= map->gain[c];
            if (out16)
               out16[offset] = audio_transfer_unit_to_s16(value);
            else
               out[offset] = value;
         }
      }
      memcpy(delay, x + 256, 256 * sizeof(*delay));
      return;
   }
   offset = blk * 256 * stride + slot;
   if (!out && !out16)
   {
      /* Seek preroll only needs the next block's overlap history. */
      memcpy(delay, x + 256, 256 * sizeof(*delay));
      return;
   }
   for (n = 0; n < 256; n++)
   {
      float value = 2.0f * (x[n] + delay[n]);
      if (out16)
         out16[offset + n * stride] = audio_transfer_unit_to_s16(value);
      else
         out[offset + n * stride] = value;
      delay[n] = x[256 + n];
   }
}

/* ---- 7.7.1 dynamic range -------------------------------------------- */

static float dynrng_gain(unsigned dynrng)
{
   int x;
   float y;
   if (dynrng == 0)
      return 1.0f;
   x = (int)(dynrng >> 5);          /* 3-bit signed */
   if (x >= 4) x -= 8;
   y = (float)(32 + (dynrng & 31)) / 64.0f;   /* 0.1YYYYY */
   return (float)ldexp((double)y, x + 1);
}

/* ---- the frame ----------------------------------------------------- */

/* Coupling sub-band k spans bins 37 + 12k .. 48 + 12k (Table 7.24). */

/* Annex E 2.2.4 and 3.6: band strategy and reusable coordinates. */
static bool rac3_spx_parse(rac3_decoder_t *d, rac3_br_t *b, unsigned blk)
{
   unsigned ch, band, sb;
   if (blk == 0 || br_get(b, 1))
   {
      d->e.spxinu = br_get(b, 1);
      if (d->e.spxinu)
      {
         unsigned begin, end;
         for (ch = 0; ch < d->nfchans; ch++)
            d->e.chinspx[ch] = d->acmod == 1 ? 1 : br_get(b, 1);
         d->e.spxcopy = 25 + 12 * br_get(b, 2);
         d->e.spxbegf = br_get(b, 3);
         begin = d->e.spxbegf < 6 ? d->e.spxbegf + 2 : d->e.spxbegf * 2 - 3;
         end = br_get(b, 3);
         end = end < 3 ? end + 5 : end * 2 + 3;
         d->e.spxbegin = 25 + 12 * begin;
         d->e.spxend = 25 + 12 * end;
         if (begin >= end || end > 17 || d->e.spxcopy >= d->e.spxbegin) return false;
         if (br_get(b, 1))
            for (sb = begin + 1; sb < end; sb++) d->e.spxjoin[sb] = br_get(b, 1);
         d->e.nspxbands = 1; d->e.spxsize[0] = 12;
         for (sb = begin + 1; sb < end; sb++)
         {
            if (!d->e.spxjoin[sb]) d->e.spxsize[d->e.nspxbands++] = 12;
            else d->e.spxsize[d->e.nspxbands - 1] += 12;
         }
      }
      else
         for (ch = 0; ch < d->nfchans; ch++)
         { d->e.chinspx[ch] = 0; d->e.firstspxcos[ch] = 1; }
   }
   if (!d->e.spxinu) return !b->over;
   for (ch = 0; ch < d->nfchans; ch++)
   {
      if (!d->e.chinspx[ch]) { d->e.firstspxcos[ch] = 1; continue; }
      if (d->e.firstspxcos[ch] || br_get(b, 1))
      {
         unsigned blend = br_get(b, 5), master = br_get(b, 2), bin = d->e.spxbegin;
         d->e.firstspxcos[ch] = 0;
         for (band = 0; band < d->e.nspxbands; band++)
         {
            unsigned exponent = br_get(b, 4), mantissa = br_get(b, 2);
            double ratio = ((double)bin + d->e.spxsize[band] * 0.5) / d->e.spxend - blend / 32.0;
            double coord = ldexp(exponent == 15 ? mantissa / 4.0 : (mantissa + 4) / 8.0,
                  -(int)(exponent + 3 * master)) * 32.0;
            if (ratio < 0.0) ratio = 0.0;
            if (ratio > 1.0) ratio = 1.0;
            d->e.spxsignal[ch][band] = (float)(coord * sqrt(1.0 - ratio));
            d->e.spxnoise[ch][band] = (float)(coord * sqrt(3.0 * ratio));
            bin += d->e.spxsize[band];
         }
      }
   }
   return !b->over;
}

static void rac3_spx_apply(rac3_decoder_t *d)
{
   unsigned start[17], copy[17], wrap[17];
   unsigned ch, band, bin = d->e.spxbegin, index = d->e.spxcopy;
   for (band = 0; band < d->e.nspxbands; band++)
   {
      unsigned size = d->e.spxsize[band], i;
      wrap[band] = index + size > d->e.spxbegin;
      if (wrap[band]) index = d->e.spxcopy;
      start[band] = bin; copy[band] = index;
      for (i = 0; i < size; i++)
      { if (index == d->e.spxbegin) index = d->e.spxcopy; index++; }
      bin += size;
   }
   for (ch = 0; ch < d->nfchans; ch++)
   {
      int attenuation = d->e.spxattencod[ch];
      if (!d->e.chinspx[ch]) continue;
      for (band = 0; band < d->e.nspxbands; band++)
      {
         unsigned i, size = d->e.spxsize[band];
         double energy = 0.0;
         float rms;
         index = copy[band];
         for (i = 0; i < size; i++)
         {
            float value;
            if (index == d->e.spxbegin) index = d->e.spxcopy;
            value = d->coef[ch][index++]; energy += (double)value * value;
         }
         rms = (float)sqrt(energy / size);
         index = copy[band];
         /* Synthesize directly from the unmodified copy region: no intermediate
          * high-band copy. Baseband notch taps are applied after synthesis. */
         for (i = 0; i < size; i++)
         {
            unsigned boundary;
            float value, noise;
            bin = start[band] + i;
            if (index == d->e.spxbegin) index = d->e.spxcopy;
            value = d->coef[ch][index++];
            if (attenuation >= 0)
               for (boundary = 0; boundary < d->e.nspxbands; boundary++)
                  if (!boundary || wrap[boundary])
                  {
                     int distance = (int)bin - (int)start[boundary];
                     if (distance < 0) distance = -distance;
                     if (distance <= 2) value *= d->spx_atten[attenuation][2 - distance];
                  }
            d->dither = d->dither * 1664525u + 1013904223u;
            noise = (float)((double)d->dither / 2147483648.0 - 1.0);
            d->coef[ch][bin] = value * d->e.spxsignal[ch][band] + noise * rms * d->e.spxnoise[ch][band];
         }
      }
      if (attenuation >= 0)
      {
         d->coef[ch][d->e.spxbegin - 2] *= d->spx_atten[attenuation][0];
         d->coef[ch][d->e.spxbegin - 1] *= d->spx_atten[attenuation][1];
      }
   }
}

/* ETSI TS 102 366 V1.4.1 E.1.3.3 and E.2.5. */
static const unsigned rac3_ecpl_bins[23] =
   {13,19,25,31,37,49,61,73,85,97,109,121,133,145,157,169,181,193,205,217,229,241,253};

static bool rac3_ecpl_strategy(rac3_decoder_t *d, rac3_br_t *b)
{
   unsigned code = br_get(b, 4), begin, end, sb, band;
   begin = code < 3 ? code * 2 : code < 13 ? code + 2 : code * 2 - 10;
   end = d->e.spxinu ? (d->e.spxbegf < 6 ? d->e.spxbegf + 5 : d->e.spxbegf * 2) : br_get(b, 4) + 7;
   if (begin >= end || end > 22) return false;
   for (sb = 0; sb <= begin || sb <= 8; sb++) d->e.ecpljoin[sb] = 0;
   if (br_get(b, 1))
      for (sb = begin + 1 > 9 ? begin + 1 : 9; sb < end; sb++)
         d->e.ecpljoin[sb] = br_get(b, 1);
   band = 0;
   d->e.ecplsize[0] = rac3_ecpl_bins[begin + 1] - rac3_ecpl_bins[begin];
   for (sb = begin + 1; sb < end; sb++)
   {
      unsigned size = rac3_ecpl_bins[sb + 1] - rac3_ecpl_bins[sb];
      if (sb <= 8 || !d->e.ecpljoin[sb]) d->e.ecplsize[++band] = size;
      else d->e.ecplsize[band] += size;
   }
   d->e.ecplbands = band + 1;
   d->blk.cplstrtmant = rac3_ecpl_bins[begin];
   d->blk.cplendmant = rac3_ecpl_bins[end];
   d->blk.phsflginu = 0;
   return !b->over;
}

static bool rac3_ecpl_coordinates(rac3_decoder_t *d, rac3_br_t *b)
{
   unsigned ch, band, first = RAC3_NCH_MAX;
   br_get(b, 1); /* rsvdbit */
   for (ch = 0; ch < d->nfchans; ch++)
   {
      unsigned amplitude, reserved;
      if (!d->blk.chincpl[ch]) { d->e.firstcplcos[ch] = 1; continue; }
      if (first == RAC3_NCH_MAX) first = ch;
      amplitude = d->e.firstcplcos[ch] ? 1 : br_get(b, 1);
      reserved = ch == first ? 0 : d->e.firstcplcos[ch] ? 1 : br_get(b, 1);
      d->e.firstcplcos[ch] = 0;
      if (amplitude)
         for (band = 0; band < d->e.ecplbands; band++) d->e.ecplamp[ch][band] = br_get(b, 5);
      if (reserved)
         for (band = 0; band < d->e.ecplbands; band++)
         {
            br_get(b, 9); /* reserved field */
         }
      if (ch != first) br_get(b, 1); /* reserved bit */
   }
   return first != RAC3_NCH_MAX && !b->over;
}

/* ETSI TS 102 366 V1.4.1 E.2.5.5 defines amplitude-only decoding.
 * ATSC A/52:2018 retains an older phase/chaos synthesis description;
 * those bit positions are reserved in ETSI E.1.3.3.22 and are consumed
 * above, without affecting PCM. No adjacent-frame lookahead is needed. */
static void rac3_ecpl_apply(rac3_decoder_t *d)
{
   unsigned ch, band;
   for (ch = 0; ch < d->nfchans; ch++)
   {
      unsigned bin = d->blk.cplstrtmant;
      if (!d->blk.chincpl[ch]) continue;
      for (band = 0; band < d->e.ecplbands; band++)
      {
         static const unsigned mantissa[4] = {27,23,19,16};
         unsigned code = d->e.ecplamp[ch][band], end = bin + d->e.ecplsize[band];
         float amplitude = code == 31 ? 0 : code == 0 ? 1.0f :
            (float)ldexp(mantissa[(code - 1) % 4] / 32.0, -(int)((code - 1) / 4));
         for (; bin < end; bin++)
         {
            float value = d->cplcoef[bin];
            if (!d->blk.cplbap[bin] && d->blk.dithflag[ch])
               value = (float)ldexp((double)next_dither(d), -(int)d->blk.cplexps[bin]);
            d->coef[ch][bin] = value * amplitude;
         }
      }
   }
}

static bool decode_block(rac3_decoder_t *d, rac3_br_t *b, unsigned blk,
      float *out, int16_t *out16, unsigned nchans_out,
      const struct rac3_output_map *map)
{
   rac3_block_t *k = &d->blk;
   unsigned ch, bnd, i;
   unsigned nfchans = d->nfchans;
   float   *cplcoef = d->cplcoef;

   const bool eac3 = d->e.on;

   /* block switch and dither flags: E-AC-3 sends them only when the
    * frame says so, off and on otherwise */
   if (!eac3 || d->e.blkswe)
      for (ch = 0; ch < nfchans; ch++) k->blksw[ch]    = br_get(b, 1);
   else
      for (ch = 0; ch < nfchans; ch++) k->blksw[ch]    = 0;
   if (!eac3 || d->e.dithflage)
      for (ch = 0; ch < nfchans; ch++) k->dithflag[ch] = br_get(b, 1);
   else
      for (ch = 0; ch < nfchans; ch++) k->dithflag[ch] = 1;
   /* dynamic range */
   if (br_get(b, 1)) k->dynrng = br_get(b, 8);
   else if (blk == 0) k->dynrng = 0;
   if (d->acmod == 0)
   {
      if (br_get(b, 1)) k->dynrng2 = br_get(b, 8);
      else if (blk == 0) k->dynrng2 = 0;
   }
   if (eac3 && !rac3_spx_parse(d, b, blk)) return false;
   /* coupling strategy: the E-AC-3 frame says which blocks carry one */
   if (eac3 ? d->e.cplstre[blk] : br_get(b, 1))
   {
      k->cplinu = eac3 ? d->e.cplinu[blk] : br_get(b, 1);
      if (k->cplinu)
      {
         d->e.ecplinu = eac3 ? br_get(b, 1) : 0;
         if (eac3 && d->acmod == 2)
            k->chincpl[0] = k->chincpl[1] = 1;
         else
            for (ch = 0; ch < nfchans; ch++) k->chincpl[ch] = br_get(b, 1);
         if (d->e.ecplinu)
         {
            if (!rac3_ecpl_strategy(d, b)) return false;
         }
         else
         {
            k->phsflginu = (d->acmod == 2) ? br_get(b, 1) : 0;
            k->cplbegf = br_get(b, 4);
            k->cplendf = eac3 && d->e.spxinu ? (int)((d->e.spxbegin - 37) / 12) - 3 : (int)br_get(b, 4);
            if (3 + k->cplendf < (int)k->cplbegf)
               return false;
            k->ncplsubnd = 3 + k->cplendf - k->cplbegf;
            k->cplbndstrc[0] = 0;
            k->ncplbnd = k->ncplsubnd;
            if (!eac3 || br_get(b, 1))   /* cplbndstrce */
               for (bnd = 1; bnd < k->ncplsubnd; bnd++)
               {
                  k->cplbndstrc[bnd] = br_get(b, 1);
                  k->ncplbnd -= k->cplbndstrc[bnd];
               }
            else
            {
               /* E-AC-3 Table E2.12: the default banding, by the
                * sub-band's absolute index, in a frame's first coupled
                * block; a later block reuses the block before */
               static const uint8_t defcplbndstrc[18] =
                  { 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 1, 1, 1, 1 };
               if (blk == 0 || !d->e.cplbndstrc_set)
                  for (bnd = 1; bnd < k->ncplsubnd; bnd++)
                     k->cplbndstrc[bnd] = defcplbndstrc[bnd + k->cplbegf];
               for (bnd = 1; bnd < k->ncplsubnd; bnd++)
                  k->ncplbnd -= k->cplbndstrc[bnd];
            }
            d->e.cplbndstrc_set = 1;
            k->cplstrtmant = 37 + 12 * k->cplbegf;
            k->cplendmant  = 37 + 12 * (k->cplendf + 3);
         }
      }
      else
      {
         for (ch = 0; ch < nfchans; ch++)
         {
            k->chincpl[ch]      = 0;
            d->e.firstcplcos[ch] = 1;
         }
         d->e.firstcplleak = 1;
         k->phsflginu      = 0;
         d->e.ecplinu = 0;
      }
   }
   else if (blk == 0 && !eac3)
      return false;
   /* coupling coordinates and phase flags: E-AC-3 sends a channel's
    * first set without a flag */
   if (k->cplinu && d->e.ecplinu)
   {
      if (!rac3_ecpl_coordinates(d, b)) return false;
   }
   else if (k->cplinu)
   {
      unsigned cplcoe[RAC3_NCH_MAX] = {0};
      for (ch = 0; ch < nfchans; ch++)
      {
         if (!k->chincpl[ch])
         {
            d->e.firstcplcos[ch] = 1;
            continue;
         }
         if (eac3 && d->e.firstcplcos[ch])
         {
            cplcoe[ch]           = 1;
            d->e.firstcplcos[ch] = 0;
         }
         else
            cplcoe[ch] = br_get(b, 1);
         if (cplcoe[ch])
         {
            unsigned mstrcplco = br_get(b, 2);
            unsigned sb = 0;
            float bandco[18];
            for (bnd = 0; bnd < k->ncplbnd; bnd++)
            {
               unsigned e = br_get(b, 4), m = br_get(b, 4);
               float t = (e == 15) ? (float)m / 16.0f : (float)(m + 16) / 32.0f;
               bandco[bnd] = (float)ldexp((double)t, -(int)(e + 3 * mstrcplco));
            }
            /* bands to sub-bands by cplbndstrc */
            bnd = 0;
            for (sb = 0; sb < k->ncplsubnd; sb++)
            {
               if (sb > 0 && !k->cplbndstrc[sb]) bnd++;
               k->cplco[ch][sb] = bandco[bnd];
            }
         }
      }
      if (d->acmod == 2 && k->phsflginu && (cplcoe[0] || cplcoe[1]))
      {
         float bandph[18];
         unsigned sb;
         for (bnd = 0; bnd < k->ncplbnd; bnd++) bandph[bnd] = br_get(b, 1) ? -1.0f : 1.0f;
         bnd = 0;
         for (sb = 0; sb < k->ncplsubnd; sb++)
         {
            if (sb > 0 && !k->cplbndstrc[sb]) bnd++;
            k->phsflg[sb] = bandph[bnd] < 0 ? 1 : 0;
         }
      }
   }
   /* rematrixing: E-AC-3 has the strategy in block 0 without a flag */
   if (d->acmod == 2)
   {
      if ((eac3 && blk == 0) || br_get(b, 1))
      {
         unsigned nremat = 4;
         if (k->cplinu || (eac3 && d->e.spxinu))
         {
            unsigned limit = k->cplinu ? k->cplstrtmant : d->e.spxbegin;
            static const unsigned lows[4] = {13,25,37,61};
            nremat = 0;
            while (nremat < 4 && lows[nremat] < limit) nremat++;
         }
         for (bnd = 0; bnd < nremat; bnd++) k->rematflg[bnd] = br_get(b, 1);
      }
      else if (blk == 0)
         return false;
   }
   /* exponent strategy: E-AC-3's are in the frame header */
   if (eac3)
   {
      k->cplexpstr = d->e.cplexpstr[blk];
      for (ch = 0; ch < nfchans; ch++) k->chexpstr[ch] = d->e.chexpstr[blk][ch];
      k->lfeexpstr = d->e.lfeexpstr[blk];
   }
   else
   {
      if (k->cplinu) k->cplexpstr = br_get(b, 2);
      for (ch = 0; ch < nfchans; ch++) k->chexpstr[ch] = br_get(b, 2);
      if (d->lfeon) k->lfeexpstr = br_get(b, 1);
   }
   for (ch = 0; ch < nfchans; ch++)
   {
      if (k->chexpstr[ch] != 0 && !k->chincpl[ch] && !(eac3 && d->e.chinspx[ch]))
      {
         k->chbwcod[ch] = br_get(b, 6);
         if (k->chbwcod[ch] > 60)
            return false;
      }
   }
   /* end mantissas */
   for (ch = 0; ch < nfchans; ch++)
      k->endmant[ch] = k->chincpl[ch] ? k->cplstrtmant : (eac3 && d->e.chinspx[ch] ? d->e.spxbegin : ((k->chbwcod[ch] + 12) * 3) + 37);
   /* exponents */
   if (k->cplinu && k->cplexpstr != 0)
   {
      unsigned grpsize = 1u << (k->cplexpstr - 1);
      unsigned ngrps   = (k->cplendmant - k->cplstrtmant) / (3 * grpsize);
      unsigned absexp  = br_get(b, 4) << 1;
      if (!decode_exponents(b, ngrps, grpsize, absexp, k->cplexps + k->cplstrtmant, false))
         return false;
   }
   for (ch = 0; ch < nfchans; ch++)
   {
      if (k->chexpstr[ch] != 0)
      {
         unsigned grpsize = 1u << (k->chexpstr[ch] - 1);
         unsigned ngrps   = (k->endmant[ch] - 1 + 3 * grpsize - 3) / (3 * grpsize);
         unsigned absexp  = br_get(b, 4);
         if (!decode_exponents(b, ngrps, grpsize, absexp, k->exps[ch], true))
            return false;
         br_get(b, 2);   /* gainrng: for a fixed-point transform; not used here */
      }
   }
   if (d->lfeon && k->lfeexpstr != 0)
   {
      unsigned absexp = br_get(b, 4);
      if (!decode_exponents(b, 2, 1, absexp, k->lfeexps, true))
         return false;
   }
   /* bit allocation parameters: E-AC-3 fixes them at their defaults
    * unless the frame says they are sent */
   if (eac3 && !d->e.bamode)
   {
      k->sdcycod  = 2;
      k->fdcycod  = 1;
      k->sgaincod = 1;
      k->dbpbcod  = 2;
      k->floorcod = 7;
   }
   else if (br_get(b, 1))
   {
      k->sdcycod  = br_get(b, 2);
      k->fdcycod  = br_get(b, 2);
      k->sgaincod = br_get(b, 2);
      k->dbpbcod  = br_get(b, 2);
      k->floorcod = br_get(b, 3);
   }
   else if (blk == 0 && !eac3)
      return false;
   /* SNR offsets and fast gains: E-AC-3 has three strategies for the
    * offsets, and gains only when the frame says */
   if (eac3)
   {
      if (d->e.snroffststr == 0)
      {
         k->csnroffst    = d->e.frmcsnroffst;
         k->cplfsnroffst = d->e.frmfsnroffst;
         for (ch = 0; ch < nfchans; ch++) k->fsnroffst[ch] = d->e.frmfsnroffst;
         k->lfefsnroffst = d->e.frmfsnroffst;
      }
      else if (blk == 0 || br_get(b, 1))
      {
         k->csnroffst = br_get(b, 6);
         if (d->e.snroffststr == 1)
         {
            unsigned f = br_get(b, 4);
            k->cplfsnroffst = f;
            for (ch = 0; ch < nfchans; ch++) k->fsnroffst[ch] = f;
            k->lfefsnroffst = f;
         }
         else
         {
            if (k->cplinu) k->cplfsnroffst = br_get(b, 4);
            for (ch = 0; ch < nfchans; ch++) k->fsnroffst[ch] = br_get(b, 4);
            if (d->lfeon) k->lfefsnroffst = br_get(b, 4);
         }
      }
      if (d->e.frmfgaincode && br_get(b, 1))
      {
         if (k->cplinu) k->cplfgaincod = br_get(b, 3);
         for (ch = 0; ch < nfchans; ch++) k->fgaincod[ch] = br_get(b, 3);
         if (d->lfeon) k->lfefgaincod = br_get(b, 3);
      }
      else
      {
         k->cplfgaincod = 4;
         for (ch = 0; ch < nfchans; ch++) k->fgaincod[ch] = 4;
         k->lfefgaincod = 4;
      }
      if (d->e.strmtyp == 0 && br_get(b, 1))
         br_get(b, 10);        /* convsnroffst: for a converter to AC-3 */
   }
   else if (br_get(b, 1))
   {
      k->csnroffst = br_get(b, 6);
      if (k->cplinu)
      {
         k->cplfsnroffst = br_get(b, 4);
         k->cplfgaincod  = br_get(b, 3);
      }
      for (ch = 0; ch < nfchans; ch++)
      {
         k->fsnroffst[ch] = br_get(b, 4);
         k->fgaincod[ch]  = br_get(b, 3);
      }
      if (d->lfeon)
      {
         k->lfefsnroffst = br_get(b, 4);
         k->lfefgaincod  = br_get(b, 3);
      }
   }
   else if (blk == 0)
      return false;
   if (k->cplinu)
   {
      unsigned cplleake;
      if (eac3 && d->e.firstcplleak)
      {
         cplleake          = 1;
         d->e.firstcplleak = 0;
      }
      else
         cplleake = br_get(b, 1);
      if (cplleake)
      {
         k->cplfleak = br_get(b, 3);
         k->cplsleak = br_get(b, 3);
      }
   }
   /* delta bit allocation: E-AC-3 only when the frame says */
   if (eac3 && !d->e.dbaflde)
   {
      if (blk == 0)
      {
         k->cpldeltbae = 2;
         for (ch = 0; ch < nfchans; ch++) k->deltbae[ch] = 2;
      }
   }
   else if (br_get(b, 1))
   {
      if (k->cplinu) k->cpldeltbae = br_get(b, 2);
      for (ch = 0; ch < nfchans; ch++) k->deltbae[ch] = br_get(b, 2);
      if (k->cplinu && k->cpldeltbae == 1)
      {
         unsigned seg;
         k->cpldeltnseg = br_get(b, 3);
         for (seg = 0; seg <= k->cpldeltnseg; seg++)
         {
            k->cpldeltoffst[seg] = br_get(b, 5);
            k->cpldeltlen[seg]   = br_get(b, 4);
            k->cpldeltba[seg]    = br_get(b, 3);
         }
      }
      for (ch = 0; ch < nfchans; ch++)
      {
         if (k->deltbae[ch] == 1)
         {
            unsigned seg;
            k->deltnseg[ch] = br_get(b, 3);
            for (seg = 0; seg <= k->deltnseg[ch]; seg++)
            {
               k->deltoffst[ch][seg] = br_get(b, 5);
               k->deltlen[ch][seg]   = br_get(b, 4);
               k->deltba[ch][seg]    = br_get(b, 3);
            }
         }
      }
      if (k->cpldeltbae == 3) return false;
      for (ch = 0; ch < nfchans; ch++) if (k->deltbae[ch] == 3) return false;
   }
   else if (blk == 0)
   {
      k->cpldeltbae = 2;
      for (ch = 0; ch < nfchans; ch++) k->deltbae[ch] = 2;
   }
   /* skip field: E-AC-3 only when the frame says */
   if ((!eac3 || d->e.skipflde) && br_get(b, 1))
   {
      unsigned skipl = br_get(b, 9);
      while (skipl--) br_get(b, 8);
   }
   if (b->over)
      return false;

   /* bit allocation: every set, then the mantissas in stream order */
   for (ch = 0; ch < nfchans; ch++)
      bit_allocation(d, k, k->exps[ch], 0, k->endmant[ch], k->fgaincod[ch], k->fsnroffst[ch],
            false, false, k->deltbae[ch], k->deltnseg[ch], k->deltoffst[ch], k->deltlen[ch], k->deltba[ch], k->bap[ch]);
   if (k->cplinu)
      bit_allocation(d, k, k->cplexps, k->cplstrtmant, k->cplendmant, k->cplfgaincod, k->cplfsnroffst,
            true, false, k->cpldeltbae, k->cpldeltnseg, k->cpldeltoffst, k->cpldeltlen, k->cpldeltba, k->cplbap);
   if (d->lfeon)
      bit_allocation(d, k, k->lfeexps, 0, 7, k->lfefgaincod, k->lfefsnroffst,
            false, true, 2, 0, NULL, NULL, NULL, k->lfebap);

   /* mantissas: the grouped kinds restart each block */
   d->grp1_left = d->grp2_left = d->grp4_left = 0;
   memset(cplcoef, 0, 256 * sizeof(float));
   {
      bool got_cpl = false;
      for (ch = 0; ch < nfchans; ch++)
      {
         memset(d->coef[ch], 0, sizeof(d->coef[ch]));
         read_mantissas(d, b, k->bap[ch], k->exps[ch], 0, k->endmant[ch], k->dithflag[ch] != 0, d->coef[ch]);
         if (k->cplinu && k->chincpl[ch] && !got_cpl)
         {
            /* The coupling channel's dither is applied per coupled
             * channel after decoupling (7.3.4); read it undithered
             * and dither the zero-bap bins per channel below. */
            read_mantissas(d, b, k->cplbap, k->cplexps, k->cplstrtmant, k->cplendmant, false, cplcoef);
            got_cpl = true;
         }
      }
      if (d->lfeon)
      {
         memset(d->lfecoef, 0, sizeof(d->lfecoef));
         read_mantissas(d, b, k->lfebap, k->lfeexps, 0, 7, false, d->lfecoef);
      }
   }
   if (b->over)
      return false;

   /* ETSI E.2.5, or ordinary A/52 7.4 decoupling. */
   if (k->cplinu && d->e.ecplinu)
      rac3_ecpl_apply(d);
   else if (k->cplinu)
   {
      for (ch = 0; ch < nfchans; ch++)
      {
         unsigned sb;
         if (!k->chincpl[ch]) continue;
         for (sb = 0; sb < k->ncplsubnd; sb++)
         {
            float co = k->cplco[ch][sb] * 8.0f;
            if (d->acmod == 2 && ch == 1 && k->phsflginu && k->phsflg[sb])
               co = -co;
            for (i = 0; i < 12; i++)
            {
               unsigned bin = k->cplstrtmant + sb * 12 + i;
               float v;
               if (k->cplbap[bin] == 0 && k->dithflag[ch])
                  v = (float)ldexp((double)next_dither(d), -(int)k->cplexps[bin]);
               else
                  v = cplcoef[bin];
               d->coef[ch][bin] = v * co;
            }
         }
      }
   }

   /* 7.5: rematrixing, 2/0 only */
   if (d->acmod == 2)
   {
      unsigned bandlo[4] = { 13, 25, 37, 61 };
      unsigned bandhi[4] = { 25, 37, 61, 253 };
      unsigned nremat = 4, end = k->endmant[0] < k->endmant[1] ? k->endmant[0] : k->endmant[1];
      if (k->cplinu)
      {
         nremat = 0;
         while (nremat < 4 && bandlo[nremat] < k->cplstrtmant) nremat++;
         if (nremat) bandhi[nremat - 1] = k->cplstrtmant;
      }
      else
         bandhi[3] = end;
      for (bnd = 0; bnd < nremat; bnd++)
      {
         if (!k->rematflg[bnd]) continue;
         for (i = bandlo[bnd]; i < bandhi[bnd] && i < end; i++)
         {
            float l = d->coef[0][i], r = d->coef[1][i];
            d->coef[0][i] = l + r;
            d->coef[1][i] = l - r;
         }
      }
   }

   if (eac3 && d->e.spxinu) rac3_spx_apply(d);

   /* 7.7.1: dynamic range */
   if (d->drc)
   {
      float g1 = dynrng_gain(k->dynrng);
      float g2 = (d->acmod == 0) ? dynrng_gain(k->dynrng2) : g1;
      for (ch = 0; ch < nfchans; ch++)
      {
         float g = (d->acmod == 0 && ch == 1) ? g2 : g1;
         if (g != 1.0f)
            for (i = 0; i < 256; i++) d->coef[ch][i] *= g;
      }
      if (d->lfeon && g1 != 1.0f)
         for (i = 0; i < 7; i++) d->lfecoef[i] *= g1;
   }

   /* 7.9: transforms and overlap-add, into the output in the mask's
    * order: the stream's channel order per acmod is mapped to slots. */
   {
      /* Table 5.8's order per acmod, as slots of the mask order. For
       * 3/2: L C R Ls Rs -> FL FR FC (LFE) SL SR: slots 0 2 1 [3+lfe] ... */
      static const uint8_t order[8][5] = {
         { 0, 1, 0, 0, 0 },            /* 1+1: Ch1 Ch2 as L R */
         { 0, 0, 0, 0, 0 },            /* 1/0: C */
         { 0, 1, 0, 0, 0 },            /* 2/0: L R */
         { 0, 2, 1, 0, 0 },            /* 3/0: L C R -> FL FR FC */
         { 0, 1, 2, 0, 0 },            /* 2/1: L R S -> FL FR BC */
         { 0, 2, 1, 3, 0 },            /* 3/1: L C R S -> FL FR FC BC */
         { 0, 1, 2, 3, 0 },            /* 2/2: L R Ls Rs -> FL FR SL SR */
         { 0, 2, 1, 3, 4 }             /* 3/2: L C R Ls Rs -> FL FR FC SL SR */
      };
      /* The LFE's slot in the mask order is after FC (bit 8 follows
       * bit 4): for layouts with a centre it is slot 3, else 2. */
      unsigned lfe_slot = 0;
      float *x = d->x;
      if (d->lfeon)
      {
         static const uint8_t lfeslot[8] = { 2, 1, 2, 3, 2, 3, 2, 3 };
         lfe_slot = lfeslot[d->acmod];
      }
      for (ch = 0; ch < nfchans; ch++)
      {
         unsigned slot = order[d->acmod][ch];
         /* channels after the LFE's slot move up one */
         if (d->lfeon && slot >= lfe_slot) slot++;
         if (k->blksw[ch]) imdct256(d, d->coef[ch], x);
         else              imdct512(d, d->coef[ch], x);
         overlap_add(d->delay[ch], x, out, out16,
               blk, slot, nchans_out, map);
      }
      if (d->lfeon)
      {
         imdct512(d, d->lfecoef, x);
         overlap_add(d->delay[RAC3_NCH_MAX], x, out, out16,
               blk, lfe_slot, nchans_out, map);
      }
   }
   return true;
}

/* E-AC-3 (Annex E): the bsi and the audio frame header, to the first
 * audio block. Independent streams (and dependent ones' syntax, which
 * only differs in bsi), with spectral extension and enhanced coupling but
 * without the adaptive hybrid transform: what the frame header says of
 * those is read and, where the stream uses them, refused. Returns
 * false on a stream this decoder does not decode. */
static bool decode_eac3_header(rac3_decoder_t *d, rac3_br_t *b, const rac3_frame_info_t *info)
{
   unsigned strmtyp, fscod, numblkscod, acmod, lfeon, blk, ch;
   unsigned nfchans = d->nfchans;
   static const uint8_t blocks_of[4] = { 1, 2, 3, 6 };

   memset(&d->e, 0, sizeof(d->e));
   for (ch = 0; ch < nfchans; ch++) { d->e.firstspxcos[ch] = 1; d->e.spxattencod[ch] = -1; }
   {
      static const uint8_t defaults[22] =
         {0,0,0,0,0,0,0,0,0,1,0,1,0,1,0,1,1,1,0,1,1,1};
      for (ch = 0; ch < 22; ch++) d->e.ecpljoin[ch] = defaults[ch];
   }
   for (ch = 8; ch < 17; ch += 2) d->e.spxjoin[ch] = 1;
   d->e.on = true;
   b->bit  = 16;
   strmtyp = br_get(b, 2);
   br_get(b, 3);                      /* substreamid */
   br_get(b, 11);                     /* frmsiz */
   fscod   = br_get(b, 2);
   if (fscod == 3)
   {
      br_get(b, 2);                   /* fscod2: a halved rate */
      numblkscod = 3;
   }
   else
      numblkscod = br_get(b, 2);
   acmod   = br_get(b, 3);
   lfeon   = br_get(b, 1);
   br_get(b, 5);                      /* bsid */
   br_get(b, 5);                      /* dialnorm */
   if (br_get(b, 1)) br_get(b, 8);    /* compr */
   if (acmod == 0)
   {
      br_get(b, 5);
      if (br_get(b, 1)) br_get(b, 8);
   }
   if (strmtyp == 1)
      if (br_get(b, 1)) br_get(b, 16);   /* chanmap */
   d->e.strmtyp = strmtyp;
   d->e.nblocks = blocks_of[numblkscod];
   /* mixing metadata */
   if (br_get(b, 1))
   {
      if (acmod > 2) br_get(b, 2);                 /* dmixmod */
      if ((acmod & 1) && acmod > 2) br_get(b, 6);  /* ltrtcmixlev, lorocmixlev */
      if (acmod & 4) br_get(b, 6);                 /* ltrtsurmixlev, lorosurmixlev */
      if (lfeon && br_get(b, 1)) br_get(b, 5);     /* lfemixlevcod */
      if (strmtyp == 0)
      {
         if (br_get(b, 1)) br_get(b, 6);           /* pgmscl */
         if (acmod == 0 && br_get(b, 1)) br_get(b, 6);
         if (br_get(b, 1)) br_get(b, 6);           /* extpgmscl */
         {
            unsigned mixdef = br_get(b, 2);
            if (mixdef == 1)
               br_get(b, 5);
            else if (mixdef == 2)
               br_get(b, 12);
            else if (mixdef == 3)
            {
               unsigned mixdeflen = br_get(b, 5);
               unsigned n = (mixdeflen + 2) * 8;
               while (n--) br_get(b, 1);            /* mixdata2, mixdata3, mixdata and fill: mixdeflen+2 bytes in all */
            }
         }
         if (acmod < 2)
         {
            if (br_get(b, 1)) br_get(b, 14);        /* paninfo */
            if (acmod == 0 && br_get(b, 1)) br_get(b, 14);
         }
         if (br_get(b, 1))                          /* frmmixcfginfoe */
         {
            if (numblkscod == 0)
               br_get(b, 5);
            else
               for (blk = 0; blk < d->e.nblocks; blk++)
                  if (br_get(b, 1)) br_get(b, 5);
         }
      }
   }
   /* informational metadata */
   if (br_get(b, 1))
   {
      br_get(b, 3);                                 /* bsmod */
      br_get(b, 2);                                 /* copyrightb, origbs */
      if (acmod == 2) br_get(b, 4);                 /* dsurmod, dheadphonmod */
      if (acmod >= 6) br_get(b, 2);                 /* dsurexmod */
      if (br_get(b, 1)) br_get(b, 8);               /* audprodi */
      if (acmod == 0 && br_get(b, 1)) br_get(b, 8);
      if (fscod < 3) br_get(b, 1);                  /* sourcefscod */
   }
   if (strmtyp == 0 && numblkscod != 3) br_get(b, 1);   /* convsync */
   if (strmtyp == 2)
   {
      unsigned blkid = (numblkscod == 3) ? 1 : br_get(b, 1);
      if (blkid) br_get(b, 6);                      /* frmsizecod */
   }
   if (br_get(b, 1))                                /* addbsi */
   {
      unsigned n = br_get(b, 6) + 1;
      while (n--) br_get(b, 8);
   }
   if (b->over)
      return false;

   /* audfrm */
   {
      unsigned expstre = 1;
      if (numblkscod == 3)
      {
         expstre   = br_get(b, 1);
         d->e.ahte = br_get(b, 1) != 0;
      }
      d->e.snroffststr  = br_get(b, 2);
      {
         unsigned transproce = br_get(b, 1);
         d->e.blkswe        = br_get(b, 1);
         d->e.dithflage     = br_get(b, 1);
         d->e.bamode        = br_get(b, 1);
         d->e.frmfgaincode  = br_get(b, 1);
         d->e.dbaflde       = br_get(b, 1);
         d->e.skipflde      = br_get(b, 1);
         {
            unsigned spxattene = br_get(b, 1);
            /* coupling: which blocks carry a strategy, and use it */
            if (acmod > 1)
            {
               d->e.cplstre[0] = 1;
               d->e.cplinu[0]  = br_get(b, 1);
               for (blk = 1; blk < d->e.nblocks; blk++)
               {
                  d->e.cplstre[blk] = br_get(b, 1);
                  d->e.cplinu[blk]  = d->e.cplstre[blk] ? br_get(b, 1) : d->e.cplinu[blk - 1];
               }
            }
            /* exponent strategies, per block or from the frame table */
            if (expstre)
            {
               for (blk = 0; blk < d->e.nblocks; blk++)
               {
                  if (d->e.cplinu[blk]) d->e.cplexpstr[blk] = br_get(b, 2);
                  for (ch = 0; ch < nfchans; ch++) d->e.chexpstr[blk][ch] = br_get(b, 2);
               }
            }
            else
            {
               unsigned ncplblks = 0, code;
               for (blk = 0; blk < 6; blk++) ncplblks += d->e.cplinu[blk];
               if (acmod > 1 && ncplblks > 0)
               {
                  code = br_get(b, 5);
                  for (blk = 0; blk < 6; blk++) d->e.cplexpstr[blk] = rac3_frmexpstr[code][blk];
               }
               for (ch = 0; ch < nfchans; ch++)
               {
                  code = br_get(b, 5);
                  for (blk = 0; blk < 6; blk++) d->e.chexpstr[blk][ch] = rac3_frmexpstr[code][blk];
               }
            }
            if (lfeon)
               for (blk = 0; blk < d->e.nblocks; blk++) d->e.lfeexpstr[blk] = br_get(b, 1);
            /* converter exponent strategies: for a converter to AC-3 */
            if (strmtyp == 0)
            {
               unsigned convexpstre = (numblkscod != 3) ? br_get(b, 1) : 1;
               if (convexpstre)
                  for (ch = 0; ch < nfchans; ch++) br_get(b, 5);
            }
            /* AHT: which channels use it; any that does is refused */
            if (d->e.ahte)
            {
               unsigned ncplregs = 0, nchregs;
               unsigned ncplblks = 0;
               for (blk = 0; blk < 6; blk++) ncplblks += d->e.cplinu[blk];
               for (blk = 0; blk < 6; blk++)
                  if (d->e.cplstre[blk] && d->e.cplexpstr[blk] != 0) ncplregs++;
               d->e.cplahtinu = (ncplblks == 6 && ncplregs == 1) ? br_get(b, 1) : 0;
               for (ch = 0; ch < nfchans; ch++)
               {
                  nchregs = 0;
                  for (blk = 0; blk < 6; blk++) if (d->e.chexpstr[blk][ch] != 0) nchregs++;
                  d->e.chahtinu[ch] = (nchregs == 1) ? br_get(b, 1) : 0;
               }
               if (lfeon)
               {
                  unsigned nlferegs = 0;
                  for (blk = 0; blk < 6; blk++) if (d->e.lfeexpstr[blk] != 0) nlferegs++;
                  d->e.lfeahtinu = (nlferegs == 1) ? br_get(b, 1) : 0;
               }
               if (d->e.cplahtinu || d->e.lfeahtinu)
                  return false;
               for (ch = 0; ch < nfchans; ch++) if (d->e.chahtinu[ch]) return false;
            }
            if (d->e.snroffststr == 0)
            {
               d->e.frmcsnroffst = br_get(b, 6);
               d->e.frmfsnroffst = br_get(b, 4);
            }
            if (transproce)
               for (ch = 0; ch < nfchans; ch++)
                  if (br_get(b, 1)) br_get(b, 18);   /* transprocloc, transproclen */
            if (spxattene)
               for (ch = 0; ch < nfchans; ch++)
                  if (br_get(b, 1)) d->e.spxattencod[ch] = (int)br_get(b, 5);
            /* block start information: (nblocks-1) * (4 + ceil(log2(words))) bits */
            if (numblkscod != 0 && br_get(b, 1))
            {
               unsigned words = info->frame_bytes / 2, lg = 0, n;
               while ((1u << lg) < words) lg++;
               n = (d->e.nblocks - 1) * (4 + lg);
               while (n--) br_get(b, 1);
            }
         }
      }
   }
   for (ch = 0; ch < nfchans; ch++) d->e.firstcplcos[ch] = 1;
   d->e.firstcplleak = 1;
   return !b->over;
}

static size_t rac3_decode_pcm(rac3_decoder_t *d, const uint8_t *src, size_t len,
      float *out, int16_t *out16, rac3_frame_info_t *info,
      const struct rac3_output_map *map)
{
   rac3_br_t b;
   unsigned blk, acmod;
   rac3_frame_info_t local;

   if (!info) info = &local;
   if (rac3_parse_frame_info(src, len, info) != RAC3_OK)
      return 0;
   if (info->frame_bytes > len)
      return 0;
   if (!rac3_frame_crc_ok(src, info->frame_bytes))
      return 0;

   if (map)
   {
      unsigned c;
      for (c = 0; c < map->channels; c++)
         if ((unsigned)map->source[c] >= info->channels)
            return 0;
   }

   /* A change of configuration resets the overlap. */
   if (d->acmod != info->acmod || d->lfeon != (unsigned)info->lfe || d->fscod != (info->sample_rate == 48000 ? 0 : info->sample_rate == 44100 ? 1 : 2))
   {
      memset(d->delay, 0, sizeof(d->delay));
      memset(&d->blk, 0, sizeof(d->blk));
   }
   d->acmod   = info->acmod;
   d->lfeon   = info->lfe ? 1 : 0;
   d->fscod   = info->sample_rate == 48000 ? 0 : info->sample_rate == 44100 ? 1 : 2;
   {
      static const uint8_t nfchans_of[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };
      d->nfchans = nfchans_of[d->acmod];
   }

   b.p = src; b.len = info->frame_bytes; b.bit = 40; b.over = false;
   if (info->kind == RAC3_KIND_EAC3)
   {
      if (info->sample_rate != 48000 && info->sample_rate != 44100 && info->sample_rate != 32000)
         return 0;         /* the halved rates need the reduced-rate tables */
      if (!decode_eac3_header(d, &b, info))
         return 0;
      for (blk = 0; blk < d->e.nblocks; blk++)
         if (!decode_block(d, &b, blk, out, out16, info->channels, map))
            return 0;
      return d->e.nblocks * 256;
   }
   d->e.on = false;
   /* Walk the BSI to the audio blocks: syncinfo is 40 bits; then the
    * bsi as Table 5.2. */
   br_get(&b, 5);                     /* bsid */
   br_get(&b, 3);                     /* bsmod */
   acmod = br_get(&b, 3);
   if ((acmod & 1) && acmod != 1) d->cmixlev = br_get(&b, 2);
   if (acmod & 4) d->surmixlev = br_get(&b, 2);
   if (acmod == 2) br_get(&b, 2);
   br_get(&b, 1);                     /* lfeon */
   br_get(&b, 5);                     /* dialnorm */
   if (br_get(&b, 1)) br_get(&b, 8);  /* compr */
   if (br_get(&b, 1)) br_get(&b, 8);  /* langcod */
   if (br_get(&b, 1)) br_get(&b, 7);  /* mixlevel, roomtyp */
   if (acmod == 0)
   {
      br_get(&b, 5);
      if (br_get(&b, 1)) br_get(&b, 8);
      if (br_get(&b, 1)) br_get(&b, 8);
      if (br_get(&b, 1)) br_get(&b, 7);
   }
   br_get(&b, 2);                     /* copyrightb, origbs */
   if (br_get(&b, 1)) br_get(&b, 14); /* timecod1 */
   if (br_get(&b, 1)) br_get(&b, 14); /* timecod2 */
   if (br_get(&b, 1))                 /* addbsi */
   {
      unsigned n = br_get(&b, 6) + 1;
      while (n--) br_get(&b, 8);
   }
   if (b.over)
      return 0;

   for (blk = 0; blk < 6; blk++)
      if (!decode_block(d, &b, blk, out, out16, info->channels, map))
         return 0;
   return 1536;
}

size_t rac3_decode_frame(rac3_decoder_t *d, const uint8_t *src, size_t len,
      float *out, rac3_frame_info_t *info)
{
   return rac3_decode_pcm(d, src, len, out, NULL, info, NULL);
}

size_t rac3_decode_frame_s16(rac3_decoder_t *d, const uint8_t *src, size_t len,
      int16_t *out, rac3_frame_info_t *info)
{
   return rac3_decode_pcm(d, src, len, NULL, out, info, NULL);
}

size_t rac3_decode_mapped(rac3_decoder_t *d, const uint8_t *src, size_t len,
      float *out, int16_t *out16, const struct rac3_output_map *map,
      rac3_frame_info_t *info)
{
   if (!map || !map->channels || map->channels > 6
         || (out == NULL) == (out16 == NULL))
      return 0;
   return rac3_decode_pcm(d, src, len, out, out16, info, map);
}
