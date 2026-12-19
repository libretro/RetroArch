/* The standard's tables, checked against each other.
 *
 * bndtab and bndsz must tile the 256 bins and masktab must be the
 * band each bin falls in; hth must be nonzero and within the range
 * the allocation compares it in; baptab must be nondecreasing and
 * end at 15; latab must start at 0x40 and fall to 0; the window must
 * rise from near zero to one and satisfy the Princen-Bradley
 * condition, w[n]^2 + w[255-n]^2 = 1, which the overlap-add depends
 * on. A transcription slip in any one shows here. */

#include <stdio.h>
#include <math.h>
#include "../../../formats/ac3/rac3_decode.c"
#include "ecpl_fixture.h"

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)


static void spx_test_bits(uint8_t *data, unsigned *position, unsigned value, unsigned count)
{
   while (count--)
   {
      if ((value >> count) & 1) data[*position >> 3] |= (uint8_t)(1u << (7 - (*position & 7)));
      (*position)++;
   }
}

static void spx_strategy_test(void)
{
   rac3_decoder_t *d = rac3_decoder_new();
   unsigned begin, end, master, band;
   uint8_t data[64];
   rac3_br_t b;
   CHECK(d != NULL, "SPX strategy decoder allocation");
   if (!d) return;
   d->nfchans = 1; d->acmod = 1;
   for (begin = 0; begin < 8; begin++) for (end = 0; end < 8; end++) for (master = 0; master < 4; master++)
   {
      unsigned pos = 0, first = begin < 6 ? begin + 2 : 2 * begin - 3;
      unsigned last = end < 3 ? end + 5 : 2 * end + 3;
      unsigned count = first < last ? last - first : 0;
      memset(data, 0, sizeof(data)); memset(&d->e, 0, sizeof(d->e));
      d->e.firstspxcos[0] = 1;
#define SPX_WRITE(value, bits) spx_test_bits(data, &pos, (value), (bits))
      SPX_WRITE(1,1); SPX_WRITE(0,2); SPX_WRITE(begin,3); SPX_WRITE(end,3); SPX_WRITE(0,1);
      SPX_WRITE(9,5); SPX_WRITE(master,2);
      for (band = 0; band < count; band++) { SPX_WRITE(band & 15,4); SPX_WRITE(band & 3,2); }
      b.p = data; b.len = sizeof(data); b.bit = 0; b.over = false;
      CHECK(rac3_spx_parse(d, &b, 0) == (first < last), "SPX strategy bounds %u/%u", begin, end);
      if (first >= last) continue;
      CHECK(d->e.nspxbands == count && b.bit == pos, "SPX strategy consumes coordinates %u/%u", begin, end);
      for (band = 0; band < count; band++)
      {
         double centre = 25.0 + 12.0 * (first + band) + 6.0;
         double ratio = centre / (25 + 12 * last) - 9.0 / 32.0;
         double coord = ldexp((band & 15) == 15 ? (band & 3) / 4.0 : ((band & 3) + 4) / 8.0, -(int)((band & 15) + 3 * master)) * 32.0;
         if (ratio < 0.0) ratio = 0.0;
         CHECK(fabs(d->e.spxsignal[0][band] - coord * sqrt(1.0 - ratio)) < 0.000002, "SPX signal coordinate %u", band);
         CHECK(fabs(d->e.spxnoise[0][band] - coord * sqrt(3.0 * ratio)) < 0.000002, "SPX noise coordinate %u", band);
      }
      memset(data, 0, sizeof(data)); b.bit = 0;
      CHECK(rac3_spx_parse(d, &b, 1) && b.bit == 2, "SPX reuses strategy and coordinates");
      CHECK(d->e.nspxbands == count, "SPX reuse preserves bands");
      pos = 0; SPX_WRITE(1,1); SPX_WRITE(0,1); b.bit = 0;
      CHECK(rac3_spx_parse(d, &b, 2) && !d->e.spxinu && d->e.firstspxcos[0], "SPX disable resets first coordinates");
#undef SPX_WRITE
   }
   rac3_decoder_free(d);
}

static void spx_reconstruction_test(void)
{
   rac3_decoder_t *d = rac3_decoder_new();
   unsigned attenuation, pattern, ch, band, bin;
   double reference[256], rms[17];
   uint32_t seed;
   CHECK(d != NULL, "SPX decoder allocation");
   if (!d) return;
   d->nfchans = 1; d->acmod = 1; d->e.chinspx[0] = 1;
   d->e.spxcopy = 25; d->e.spxbegin = 49;
   for (attenuation = 0; attenuation < 33; attenuation++) for (pattern = 0; pattern < 2; pattern++)
   {
      unsigned starts[3] = {49,61,73}, sizes[3] = {12,12,24}, wrap[3], copy = 25;
      if (pattern) { starts[1] = 85; starts[2] = 97; sizes[0] = 36; sizes[1] = 12; sizes[2] = 36; }
      d->e.nspxbands = 3; d->e.spxattencod[0] = attenuation == 32 ? -1 : (int)attenuation;
      d->e.spxend = starts[2] + sizes[2]; seed = d->dither = 0x12345678u;
      for (bin = 0; bin < 256; bin++) reference[bin] = d->coef[0][bin] = bin < 49 ? (float)sin((double)bin * 0.7) * 0.01f : 0.0f;
      for (band = 0; band < 3; band++)
      {
         double energy = 0.0;
         d->e.spxsize[band] = sizes[band]; d->e.spxsignal[0][band] = 0.25f; d->e.spxnoise[0][band] = 0.5f;
         wrap[band] = copy + sizes[band] > 49;
         if (wrap[band]) copy = 25;
         for (bin = starts[band]; bin < starts[band] + sizes[band]; bin++)
         {
            if (copy == 49) copy = 25;
            reference[bin] = reference[copy++]; energy += reference[bin] * reference[bin];
         }
         rms[band] = sqrt(energy / sizes[band]);
      }
      if (attenuation < 32)
         for (band = 0; band < 3; band++) if (!band || wrap[band])
         {
            int delta;
            for (delta = -2; delta <= 2; delta++)
            {
               unsigned distance = delta < 0 ? (unsigned)-delta : (unsigned)delta;
               reference[(int)starts[band] + delta] *= pow(2.0, -(double)((attenuation + 1) * (3 - distance)) / 15.0);
            }
         }
      for (band = 0; band < 3; band++) for (bin = starts[band]; bin < starts[band] + sizes[band]; bin++)
      {
         double noise;
         seed = seed * 1664525u + 1013904223u; noise = (double)seed / 2147483648.0 - 1.0;
         reference[bin] = reference[bin] * 0.25 + noise * rms[band] * 0.5;
      }
      rac3_spx_apply(d);
      CHECK(d->dither == seed, "SPX noise advances once per synthesized bin");
      for (bin = 0; bin < 256; bin++) CHECK(fabs(d->coef[0][bin] - reference[bin]) < 0.00000002,
            "SPX reference coefficient %u attenuation %u wrap %u", bin, attenuation, pattern);
   }
   for (ch = 0; ch < 32; ch++) for (band = 0; band < 3; band++)
      CHECK(fabs(d->spx_atten[ch][band] - pow(2.0, -(double)((ch + 1) * (band + 1)) / 15.0)) < 0.00000004,
            "SPX attenuation table %u/%u", ch, band);
   rac3_decoder_free(d);
}

static void ecpl_strategy_test(void)
{
   static const unsigned edge[23] =
      {13,19,25,31,37,49,61,73,85,97,109,121,133,145,157,169,181,193,205,217,229,241,253};
   rac3_decoder_t *d = rac3_decoder_new();
   uint8_t data[32];
   unsigned begin, end, spx, explicit_bands, code, ch, bin;
   CHECK(d != NULL, "ECPL strategy allocation");
   if (!d) return;
   for (spx = 0; spx < 2; spx++) for (begin = 0; begin < 16; begin++)
      for (end = 0; end < (spx ? 8u : 16u); end++) for (explicit_bands = 0; explicit_bands < 2; explicit_bands++)
      {
         rac3_br_t b;
         unsigned bit = 0, sb, total = 0;
         unsigned first = begin < 3 ? begin*2 : begin < 13 ? begin+2 : begin*2-10;
         unsigned last = spx ? (end < 6 ? end+5 : end*2) : end+7;
         bool valid = first < last;
         memset(data, 0, sizeof(data));
         rac3_decoder_reset(d);
         d->e.spxinu = spx; d->e.spxbegf = end;
         spx_test_bits(data, &bit, begin, 4);
         if (!spx) spx_test_bits(data, &bit, end, 4);
         spx_test_bits(data, &bit, explicit_bands, 1);
         if (explicit_bands) for (sb = first+1 > 9 ? first+1 : 9; sb < last; sb++)
            spx_test_bits(data, &bit, 1, 1);
         b.p = data; b.len = (bit+7)/8; b.bit = 0; b.over = false;
         CHECK(rac3_ecpl_strategy(d, &b) == valid, "ECPL bounds begin%u end%u SPX%u", begin, end, spx);
         if (!valid) continue;
         CHECK(d->blk.cplstrtmant == edge[first] && d->blk.cplendmant == edge[last], "ECPL bin boundaries");
         for (sb = 0; sb < d->e.ecplbands; sb++) total += d->e.ecplsize[sb];
         CHECK(total == edge[last]-edge[first], "ECPL bands cover the coupled range");
         CHECK(b.bit == bit, "ECPL strategy consumes exactly its fields");
      }
   /* Independent scalar amplitude oracle, all channels and every code. */
   d->nfchans = 5; d->e.ecplbands = 1; d->e.ecplsize[0] = 240;
   d->blk.cplstrtmant = 13; d->blk.cplendmant = 253;
   for (ch = 0; ch < 5; ch++) d->blk.chincpl[ch] = 1;
   for (bin = 13; bin < 253; bin++) { d->cplcoef[bin] = (float)sin(bin); d->blk.cplbap[bin] = 15; }
   for (code = 0; code < 32; code++)
   {
      double gain;
      if (code == 31) gain = 0;
      else if (!code) gain = 1;
      else
      {
         static const unsigned values[4] = {27,23,19,16};
         gain = values[(code-1)%4] / 32.0 / pow(2.0, floor((code-1)/4.0));
      }
      for (ch = 0; ch < 5; ch++) d->e.ecplamp[ch][0] = code;
      rac3_ecpl_apply(d);
      for (ch = 0; ch < 5; ch++) for (bin = 13; bin < 253; bin++)
         CHECK(fabs(d->coef[ch][bin] - d->cplcoef[bin] * gain) < 0.00000004, "ECPL scalar amplitude %u", code);
   }
   /* Fixture quantizers must actually match its literal 16-bit mantissas. */
   {
      uint8_t *frame = (uint8_t*)malloc(ECPL_TEST_BYTES);
      float *pcm = (float*)malloc(1536*2*sizeof(float));
      rac3_frame_info_t info;
      CHECK(frame && pcm, "ECPL fixture allocation");
      if (frame && pcm)
      {
         ecpl_test_packet(frame, 3, 1, 0, 2, 0, 0);
         rac3_decoder_reset(d);
         CHECK(rac3_decode_frame(d, frame, ECPL_TEST_BYTES, pcm, &info) == 1536, "ECPL fixture syntax");
         for (bin = 13; bin < 73; bin++)
         {
            int value = ((int)((bin*13 + 17 + 5*7)%61) - 30)*32;
            CHECK(d->blk.cplbap[bin] == 15 && d->cplcoef[bin] == value/32768.0f,
                  "ECPL literal coefficient bin %u", bin);
         }
      }
      free(frame); free(pcm);
   }
   rac3_decoder_free(d);
}


/* Independent widths from Table 7.12. */
static const uint8_t rac3_bndsz[50] = {
     1,   1,   1,   1,   1,   1,   1,   1,   1,   1,
     1,   1,   1,   1,   1,   1,   1,   1,   1,   1,
     1,   1,   1,   1,   1,   1,   1,   1,   3,   3,
     3,   3,   3,   3,   3,   6,   6,   6,   6,   6,
     6,  12,  12,  12,  12,  24,  24,  24,  24,  24,
};

int main(void)
{
   unsigned b, i;
   printf("rac3 tables:\n");
   printf("   bands tile the bins and masktab agrees\n");
   for (b = 0; b < 50; b++)
      CHECK(rac3_bndtab[b] + rac3_bndsz[b] == rac3_bndtab[b + 1], "band %u ends at %u, band %u starts at %u", b, rac3_bndtab[b] + rac3_bndsz[b], b + 1, rac3_bndtab[b + 1]);
   CHECK(rac3_bndtab[50] == 253, "the last band ends at %u, not 253", rac3_bndtab[50]);
   for (i = 0; i < 253; i++)
   {
      unsigned band = 0;
      while (band + 1 < 50 && rac3_bndtab[band + 1] <= i) band++;
      CHECK(rac3_masktab[i] == band, "masktab[%u] is %u, the band is %u", i, rac3_masktab[i], band);
   }
   printf("   latab, baptab, hth\n");
   CHECK(rac3_latab[0] == 0x40 && rac3_latab[255] == 0, "latab ends: 0x%02x .. 0x%02x", rac3_latab[0], rac3_latab[255]);
   for (i = 1; i < 256; i++)
      CHECK(rac3_latab[i] <= rac3_latab[i - 1], "latab rises at %u", i);
   for (i = 1; i < 64; i++)
      CHECK(rac3_baptab[i] >= rac3_baptab[i - 1], "baptab falls at %u", i);
   CHECK(rac3_baptab[63] == 15 && rac3_baptab[0] == 0, "baptab ends: %u .. %u", rac3_baptab[0], rac3_baptab[63]);
   for (b = 0; b < 3; b++)
      for (i = 0; i < 50; i++)
         CHECK(rac3_hth[b][i] >= 0x200 && rac3_hth[b][i] <= 0x900, "hth[%u][%u] = 0x%x is out of range", b, i, rac3_hth[b][i]);
   printf("   the window: monotone, and Princen-Bradley\n");
   CHECK(rac3_window[0] > 0.0f && rac3_window[0] < 0.001f, "w[0] = %f", rac3_window[0]);
   CHECK(rac3_window[255] == 1.0f, "w[255] = %f", rac3_window[255]);
   for (i = 1; i < 256; i++)
      CHECK(rac3_window[i] >= rac3_window[i - 1], "the window falls at %u", i);
   for (i = 0; i < 256; i++)
   {
      float s = rac3_window[i] * rac3_window[i] + rac3_window[255 - i] * rac3_window[255 - i];
      CHECK(fabsf(s - 1.0f) < 0.0005f, "w[%u]^2 + w[%u]^2 = %f", i, 255 - i, s);
   }
   ecpl_strategy_test();
   spx_strategy_test();
   spx_reconstruction_test();
   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("rac3 tables: the standard's tables agree with each other\n");
   return 0;
}
