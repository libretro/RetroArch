/* The HDR video blits against references worked here in double
 * precision, independently of the tables the blits use:
 *
 *   - PQ and HLG to linear scRGB half floats (rwebm_video_blit_i420_fp16):
 *     a grey ramp lands on the ST 2084 EOTF / the BT.2100 HLG inverse
 *     OETF and 1000-nit OOTF, over 80 nits; a BT.2020 primary keeps the
 *     components outside 709 that scRGB carries as negatives; any other
 *     transfer is refused with nothing written;
 *   - HLG through the SDR paths (_hbd, _10bit) is tone-mapped as HDR:
 *     a grey ramp rises monotonically to white, where taking it as SDR
 *     would leave it at the signal's own code values;
 *   - SDR rows, made eight pixels at a time where the CPU can, are to
 *     the bit the integer formula worked a pixel at a time here: every
 *     width from 1 to 41, matrix, range and word order;
 *   - tone-mapped and scRGB rows, made in blocks where the CPU can, are
 *     what the same pixels come out as two at a time, which is under the
 *     width of a vector: 8-bit in both word orders and 10-bit, PQ at the
 *     default and at other peaks, prepared or not, and HLG;
 *   - every subsampling, depth from 8 to 16 bits, mixed depths, range
 *     and word order the 4:2:0 paths do not take, against the eight-bit
 *     formula. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#include <formats/rwebm_video.h>

static unsigned failures;

#define CHECK(cond, ...) do { if (!(cond)) { failures++; \
   fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
   fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

static double half_to_double(uint16_t h)
{
   int      e = (h >> 10) & 0x1f;
   unsigned m = h & 0x3ff;
   double   v = e ? ldexp(1.0 + m / 1024.0, e - 15) : ldexp(m / 1024.0, -14);
   return (h & 0x8000) ? -v : v;
}

static double pq_nits(double e)
{
   const double m1 = 0.1593017578125, m2 = 78.84375;
   const double c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
   double ep  = pow(e, 1.0 / m2);
   double num = ep - c1 > 0.0 ? ep - c1 : 0.0;
   return 10000.0 * pow(num / (c2 - c3 * ep), 1.0 / m1);
}

static double hlg_scene(double e)
{
   const double a = 0.17883277, b = 1.0 - 4.0 * 0.17883277;
   const double c = 0.5 - a * log(4.0 * a);
   return e <= 0.5 ? e * e / 3.0 : (exp((e - c) / a) + b) / 12.0;
}

/* Limited-range neutral grey: the blits' integer YCbCr step maps luma
 * code Y to R'=G'=B' = (298 * (Y - 64) + 128) >> 8. */
static int grey_code(int yc)
{
   int r = (298 * (yc - 64) + 128) >> 8;
   return r < 0 ? 0 : r > 1023 ? 1023 : r;
}

#define W 64
#define H 2

static uint16_t ybuf[W * H], ubuf[W / 2], vbuf[W / 2];
static uint16_t out16[W * H * 4];
static uint32_t out32[W * H];

static void fill_grey(int step)
{
   int i;
   for (i = 0; i < W * H; i++)
      ybuf[i] = (uint16_t)(64 + ((i % W) * step) % 877);
   for (i = 0; i < W / 2; i++)
   {
      ubuf[i] = 512;
      vbuf[i] = 512;
   }
}

static void lane_fp16_ramp(unsigned transfer, const char *name)
{
   int i;
   double worst = 0.0;
   fill_grey(14);
   CHECK(rwebm_video_blit_i420_fp16(out16, W, W, H, ybuf, W, ubuf, vbuf,
         W / 2, 9, transfer, 1), "%s: refused", name);
   for (i = 0; i < W; i++)
   {
      double e   = grey_code(ybuf[i]) / 1023.0;
      double ref = transfer == 16
         ? pq_nits(e) / 80.0
         : 1000.0 * pow(hlg_scene(e), 1.2) / 80.0;
      double got;
      int k;
      for (k = 0; k < 3; k++)
      {
         double err;
         got = half_to_double(out16[i * 4 + k]);
         /* grey stays grey through the gamut matrix; half precision is
          * 2^-11 relative, the matrix rows sum to 1 within 1e-5 */
         err = fabs(got - ref) / (ref > 1e-3 ? ref : 1e-3);
         if (err > worst)
            worst = err;
      }
      CHECK(out16[i * 4 + 3] == 0x3c00, "%s: alpha not 1.0", name);
   }
   CHECK(worst < 2e-3, "%s: grey ramp off its reference by %.5f relative",
         name, worst);
   if (!failures)
      printf("[ok]   %s to scRGB: grey ramp within %.5f of the reference\n",
            name, worst);
}

static void lane_fp16_gamut(void)
{
   /* Full-range BT.2020 red at PQ 100 nits-ish: R' high, G'=B'=0. Built
    * by inverting the full-range matrix is not needed: Cr high, Y low. */
   int i;
   double r, g, b;
   for (i = 0; i < W * H; i++)
      ybuf[i] = 300;
   for (i = 0; i < W / 2; i++)
   {
      ubuf[i] = 400;
      vbuf[i] = 900;
   }
   rwebm_video_blit_i420_fp16(out16, W, W, H, ybuf, W, ubuf, vbuf, W / 2,
         9, 16, 1);
   r = half_to_double(out16[0]);
   g = half_to_double(out16[1]);
   b = half_to_double(out16[2]);
   CHECK(r > 0.0 && (g < 0.0 || b < 0.0),
         "a saturated BT.2020 red kept no component outside 709 "
         "(%.4f %.4f %.4f)", r, g, b);
   if (!failures)
      printf("[ok]   wide gamut kept: 2020 red is (%.3f, %.3f, %.3f) in "
             "scRGB\n", r, g, b);
}

static void lane_fp16_refuses_sdr(void)
{
   unsigned t;
   static const unsigned sdr[] = { 0, 1, 6, 13, 14, 15 };
   for (t = 0; t < sizeof(sdr) / sizeof(sdr[0]); t++)
   {
      memset(out16, 0xab, sizeof(out16));
      CHECK(!rwebm_video_blit_i420_fp16(out16, W, W, H, ybuf, W, ubuf,
            vbuf, W / 2, 1, sdr[t], 1),
            "transfer %u taken as HDR", sdr[t]);
      CHECK(out16[0] == 0xabab, "transfer %u wrote while refusing",
            sdr[t]);
   }
   if (!failures)
      printf("[ok]   SDR transfers refused, nothing written\n");
}

static void lane_hlg_tonemapped(void)
{
   int i, prev = -1, mono = 1, top;
   fill_grey(14);
   rwebm_video_blit_i420_hbd(out32, W, W, H, ybuf, W, ubuf, vbuf, W / 2,
         9, 18, 1, 0, 1);
   for (i = 0; i < W; i++)
   {
      int ri = (int)(out32[i] & 0xff);
      if (ybuf[i] > ybuf[i ? i - 1 : 0] && ri < prev)
         mono = 0;
      prev = ri;
   }
   /* the ramp's brightest sample: well above SDR white in HLG */
   top = 0;
   for (i = 0; i < W; i++)
      if ((int)(out32[i] & 0xff) > top)
         top = (int)(out32[i] & 0xff);
   CHECK(mono, "HLG tone map not monotonic over a grey ramp");
   CHECK(top >= 240, "HLG peak tone-mapped to %d, not near white", top);
   /* As SDR the darkest steps would sit at their own code values;
    * tone-mapped, the OOTF's gamma pulls them below. */
   CHECK((int)(out32[2] & 0xff) < (grey_code(ybuf[2]) + 2) / 4,
         "HLG darks left at their SDR code values");
   rwebm_video_blit_i420_10bit(out32, W, W, H, ybuf, W, ubuf, vbuf, W / 2,
         9, 18, 1, 0);
   {
      int top10 = 0;
      for (i = 0; i < W; i++)
         if ((int)((out32[i] >> 20) & 0x3ff) > top10)
            top10 = (int)((out32[i] >> 20) & 0x3ff);
      CHECK(top10 >= 960, "HLG 10-bit peak tone-mapped to %d, not near "
            "white", top10);
   }
   if (!failures)
      printf("[ok]   HLG through the SDR paths is tone-mapped (peak %d)\n",
            top);
}

static double tone_curve(double x)
{
   return (x * (0.15 * x + 0.05) + 0.004)
      / (x * (0.15 * x + 0.5) + 0.06) - 0.02 / 0.3;
}

/* Reference starts at normalized source code values, without the
 * production integer matrix or transfer/output lookup tables. */
static void reference_sdr(unsigned y, unsigned u, unsigned v,
      unsigned full, unsigned transfer, unsigned primaries,
      unsigned peak_nits, double rgb[3])
{
   static const double gamut[3][3] = {
      {6801.0/4096,-2407.0/4096,-298.0/4096},
      {-510.0/4096,4640.0/4096,-34.0/4096},
      {-75.0/4096,-412.0/4096,4583.0/4096}
   };
   double yy = ((double)y - (full ? 0 : 64)) / (full ? 1023 : 876);
   double cb = ((double)u - 512) / (full ? 1023 : 896);
   double cr = ((double)v - 512) / (full ? 1023 : 896);
   double linear[3], lo = 1, hi = 8, gain = 2, norm;
   unsigned i, j;
   rgb[0] = yy + 1.4746 * cr;
   rgb[1] = yy - 0.16455313 * cb - 0.57135313 * cr;
   rgb[2] = yy + 1.8814 * cb;
   for (i = 0; i < 48; i++)
   {
      gain = (lo + hi) / 2;
      if (tone_curve(gain) / tone_curve(gain * peak_nits / 203) < 0.8)
         lo = gain;
      else
         hi = gain;
   }
   norm = tone_curve(gain * peak_nits / 203);
   for (i = 0; i < 3; i++)
   {
      double e = rgb[i] < 0 ? 0 : rgb[i] > 1 ? 1 : rgb[i];
      double light = transfer == 16 ? pq_nits(e)
         : 1000 * pow(hlg_scene(e), 1.2);
      linear[i] = tone_curve(gain * light / 203) / norm;
      if (linear[i] > 1) linear[i] = 1;
   }
   for (i = 0; i < 3; i++)
   {
      double x = 0;
      if (primaries == 1)
         x = linear[i];
      else
         for (j = 0; j < 3; j++) x += gamut[i][j] * linear[j];
      if (x < 0) x = 0;
      if (x > 1) x = 1;
      rgb[i] = x <= 0.0031308 ? 12.92 * x
         : 1.055 * pow(x, 1.0 / 2.4) - 0.055;
   }
}

static void lane_sdr_color_precision(void)
{
   unsigned transfer, full, y, u, v, c, i;
   int worst8 = 0, worst10 = 0;
   for (transfer = 16; transfer <= 18; transfer += 2)
      for (full = 0; full < 2; full++)
         for (y = full ? 0 : 64; y <= (full ? 1023 : 940); y += 17)
            for (u = 448; u <= 576; u += 64)
               for (v = 448; v <= 576; v += 64)
               {
                  uint16_t luma[4], cb = (uint16_t)u, cr = (uint16_t)v;
                  uint32_t got8[4], got10[4];
                  double ref[3];
                  reference_sdr(y, u, v, full, transfer, 9, 1000, ref);
                  for (i = 0; i < 4; i++) luma[i] = (uint16_t)y;
                  rwebm_video_blit_i420_hbd(got8, 2, 2, 2, luma, 2,
                        &cb, &cr, 1, 9, transfer, full ? 2 : 1, 0, 0);
                  rwebm_video_blit_i420_10bit(got10, 2, 2, 2, luma, 2,
                        &cb, &cr, 1, 9, transfer, full ? 2 : 1, 0);
                  for (c = 0; c < 3; c++)
                  {
                     int e8 = abs((int)((got8[0] >> (16 - 8 * c)) & 255)
                           - (int)(ref[c] * 255 + 0.5));
                     int e10 = abs((int)((got10[0] >> (20 - 10 * c)) & 1023)
                           - (int)(ref[c] * 1023 + 0.5));
                     if (e8 > worst8) worst8 = e8;
                     if (e10 > worst10) worst10 = e10;
                  }
               }
   CHECK(worst8 <= 2, "PQ/HLG SDR color differs by %d eight-bit units", worst8);
   CHECK(worst10 <= 6, "PQ/HLG SDR color differs by %d ten-bit units", worst10);
   printf("[info] PQ/HLG full/limited color precision: max %d / %d units\n",
         worst8, worst10);
}

static void lane_source_primaries(void)
{
   unsigned transfer, full, primaries, peak, c, i;
   static const unsigned values[][3] = {
      {128,448,576}, {253,568,448}, {400,448,576},
      {512,576,448}, {700,448,576}, {900,576,448}
   };
   int worst8 = 0, worst10 = 0;
   for (transfer = 16; transfer <= 18; transfer += 2)
      for (full = 0; full < 2; full++)
         for (primaries = 1; primaries <= 9; primaries += 8)
            for (peak = 1000; peak <= 4000; peak += 3000)
               for (i = 0; i < sizeof(values) / sizeof(values[0]); i++)
               {
                  uint16_t luma[4], cb = (uint16_t)values[i][1];
                  uint16_t cr = (uint16_t)values[i][2];
                  uint32_t got8[4], got10[4], legacy[4];
                  double ref[3];
                  unsigned k;
                  reference_sdr(values[i][0], cb, cr, full, transfer,
                        primaries, transfer == 16 ? peak : 1000, ref);
                  for (k = 0; k < 4; k++) luma[k] = (uint16_t)values[i][0];
                  rwebm_video_blit_i420_hbd_color(got8, 2, 2, 2, luma, 2,
                        &cb, &cr, 1, 9, transfer, full ? 2 : 1, peak, primaries, 0);
                  rwebm_video_blit_i420_10bit_color(got10, 2, 2, 2, luma, 2,
                        &cb, &cr, 1, 9, transfer, full ? 2 : 1, peak, primaries);
                  for (c = 0; c < 3; c++)
                  {
                     int e8 = abs((int)((got8[0] >> (16 - 8 * c)) & 255)
                           - (int)(ref[c] * 255 + 0.5));
                     int e10 = abs((int)((got10[0] >> (20 - 10 * c)) & 1023)
                           - (int)(ref[c] * 1023 + 0.5));
                     if (e8 > worst8) worst8 = e8;
                     if (e10 > worst10) worst10 = e10;
                  }
                  if (primaries == 9)
                  {
                     rwebm_video_blit_i420_hbd(legacy, 2, 2, 2, luma, 2,
                           &cb, &cr, 1, 9, transfer, full ? 2 : 1, peak, 0);
                     CHECK(!memcmp(legacy, got8, sizeof(legacy)), "legacy 8-bit wrapper changed");
                     rwebm_video_blit_i420_10bit(legacy, 2, 2, 2, luma, 2,
                           &cb, &cr, 1, 9, transfer, full ? 2 : 1, peak);
                     CHECK(!memcmp(legacy, got10, sizeof(legacy)), "legacy 10-bit wrapper changed");
                  }
               }
   CHECK(worst8 <= 2 && worst10 <= 6,
         "source-primary/peak SDR mismatch %d / %d", worst8, worst10);
   printf("[info] source primaries and peak: max %d / %d units\n", worst8, worst10);
}

static void lane_709_scrgb(void)
{
   uint16_t y[4] = {400,400,400,400}, u = 448, v = 576;
   uint16_t out[16];
   unsigned transfer, c;
   /* The unchanged linear blit's quantized encoded RGB step. The
    * reference then evaluates PQ/HLG directly in the source primaries. */
   double encoded[3] = {
      ((298 * (400-64) + 431 * (576-512) + 128) >> 8) / 1023.0,
      ((298 * (400-64) - 48 * (448-512) - 167 * (576-512) + 128) >> 8) / 1023.0,
      ((298 * (400-64) + 548 * (448-512) + 128) >> 8) / 1023.0
   };
   for (transfer = 16; transfer <= 18; transfer += 2)
   {
      double ref[3];
      CHECK(rwebm_video_blit_i420_fp16_color(out, 2, 2, 2, y, 2,
            &u, &v, 1, 9, transfer, 1, 1), "BT709 HDR linear blit refused");
      if (transfer == 16)
         for (c = 0; c < 3; c++) ref[c] = pq_nits(encoded[c]) / 80;
      else
      {
         double scene[3], ys;
         for (c = 0; c < 3; c++) scene[c] = hlg_scene(encoded[c]);
         ys = .2126 * scene[0] + .7152 * scene[1] + .0722 * scene[2];
         for (c = 0; c < 3; c++) ref[c] = scene[c] * 1000 / 80 * pow(ys, .2);
      }
      for (c = 0; c < 3; c++)
         CHECK(fabs(half_to_double(out[c]) - ref[c]) <= fabs(ref[c]) * .002 + .002,
               "BT709 linear HDR changed primaries: transfer %u channel %u", transfer, c);
      CHECK(out[3] == 0x3c00, "BT709 linear HDR alpha changed");
   }
}

static void lane_unspecified_hdr_matrix(void)
{
   static const unsigned matrices[] = {0,2,9};
   static const unsigned primaries[] = {0,1,2,9};
   uint16_t y[4] = {256,400,600,900}, u = 448, v = 576;
   uint32_t out8[3][4], out10[3][4];
   uint16_t linear[3][16];
   unsigned t, full, p, m;
   for (t = 16; t <= 18; t += 2)
      for (full = 0; full < 2; full++)
         for (p = 0; p < sizeof(primaries) / sizeof(primaries[0]); p++)
         {
            for (m = 0; m < 3; m++)
            {
               rwebm_video_blit_i420_hbd_color(out8[m],2,2,2,y,2,&u,&v,1,
                     matrices[m],t,full?2:1,1000,primaries[p],0);
               rwebm_video_blit_i420_10bit_color(out10[m],2,2,2,y,2,&u,&v,1,
                     matrices[m],t,full?2:1,1000,primaries[p]);
               CHECK(rwebm_video_blit_i420_fp16_color(linear[m],2,2,2,y,2,&u,&v,1,
                     matrices[m],t,full?2:1,primaries[p]), "HDR default matrix refused");
            }
            for (m = 0; m < 2; m++)
            {
               CHECK(!memcmp(out8[m],out8[2],sizeof(out8[m])),
                     "HDR matrix %u differs from BT2020 in SDR8",matrices[m]);
               CHECK(!memcmp(out10[m],out10[2],sizeof(out10[m])),
                     "HDR matrix %u differs from BT2020 in SDR10",matrices[m]);
               CHECK(!memcmp(linear[m],linear[2],sizeof(linear[m])),
                     "HDR matrix %u differs from BT2020 in scRGB",matrices[m]);
            }
         }
}

static void lane_prepared_tone(void)
{
   static rwebm_video_hdr_tone_t tone;
   static const unsigned peaks[] = {0, 399, 400, 1000, 4000, 10000, 10001, 65535};
   static const uint16_t y[4] = {256, 400, 600, 900}, u[1] = {448}, v[1] = {576};
   uint32_t expected[4], actual[4];
   unsigned p, transfer, range, primaries;
   for (p = 0; p < sizeof(peaks) / sizeof(peaks[0]); p++)
   {
      rwebm_video_hdr_tone_init(&tone, peaks[p]);
      for (transfer = 16; transfer <= 18; transfer += 2)
         for (range = 1; range <= 2; range++)
            for (primaries = 1; primaries <= 9; primaries += 8)
            {
               rwebm_video_blit_i420_hbd_color(expected, 2, 2, 2, y, 2, u, v, 1,
                     9, transfer, range, peaks[p], primaries, 0);
               rwebm_video_blit_i420_hbd_tone(actual, 2, 2, 2, y, 2, u, v, 1,
                     9, transfer, range, peaks[p], primaries, 0, &tone);
               CHECK(!memcmp(expected, actual, sizeof(actual)), "prepared SDR8 peak %u", peaks[p]);
               rwebm_video_blit_i420_10bit_color(expected, 2, 2, 2, y, 2, u, v, 1,
                     9, transfer, range, peaks[p], primaries);
               rwebm_video_blit_i420_10bit_tone(actual, 2, 2, 2, y, 2, u, v, 1,
                     9, transfer, range, peaks[p], primaries, &tone);
               CHECK(!memcmp(expected, actual, sizeof(actual)), "prepared SDR10 peak %u", peaks[p]);
            }
   }
}

static void lane_metadata_peak(void)
{
   video_mastering_display_t mastering;
   memset(&mastering, 0, sizeof(mastering));
   mastering.present = 0x100u;
   mastering.luminance_max = 40000000;
   CHECK(video_color_tonemap_peak_nits(16, 0, &mastering) == 4000, "mastering peak fallback");
   CHECK(video_color_tonemap_peak_nits(16, 400, &mastering) == 400, "content peak precedes mastering");
   CHECK(video_color_tonemap_peak_nits(16, 399, &mastering) == 1000, "invalid signalled content peak defaults");
   CHECK(video_color_tonemap_peak_nits(18, 400, &mastering) == 1000, "HLG ignores source peak metadata");
   mastering.present = 0;
   CHECK(video_color_tonemap_peak_nits(16, 0, &mastering) == 1000, "absent mastering maximum");
   CHECK(video_color_tonemap_peak_nits(16, 0, NULL) == 1000, "absent peak metadata");
}

static int clamp_to(int v, int top)
{
   return v < 0 ? 0 : v > top ? top : v;
}

/* one SDR pixel by the formula, in the word each blit packs */
static uint32_t sdr_pixel(int yc, int cb, int cr, unsigned matrix,
      int full, int abgr, int ten)
{
   int re = 459, gd = 55, ge = 136, bd = 541;
   int c = yc - 64, d = cb - 512, e = cr - 512;
   int r, g, b;
   if (matrix == 5 || matrix == 6)
   {
      re = 409; gd = 100; ge = 208; bd = 517;
   }
   else if (matrix == 9 || matrix == 10)
   {
      re = 431; gd = 48; ge = 167; bd = 548;
   }
   if (full)
   {
      c = (yc * 877) >> 10;
      d = (d * 897) >> 10;
      e = (e * 897) >> 10;
   }
   r = clamp_to((298 * c + re * e + 128) >> 8, 1023);
   g = clamp_to((298 * c - gd * d - ge * e + 128) >> 8, 1023);
   b = clamp_to((298 * c + bd * d + 128) >> 8, 1023);
   if (ten)
      return 0xC0000000u | ((uint32_t)r << 20) | ((uint32_t)g << 10)
         | (uint32_t)b;
   r = clamp_to((r + 2) >> 2, 255);
   g = clamp_to((g + 2) >> 2, 255);
   b = clamp_to((b + 2) >> 2, 255);
   return 0xFF000000u | ((uint32_t)g << 8)
      | ((uint32_t)(abgr ? b : r) << 16) | (uint32_t)(abgr ? r : b);
}

static void lane_sdr_exact(void)
{
   static const unsigned matrices[] = { 0, 1, 5, 9 };
   enum { MW = 41, MH = 4, ST = 44 };
   unsigned w, m, full, mode, pass, seed = 1;
   unsigned long wrong = 0, past = 0, pixels = 0;
   for (w = 1; w <= MW; w++)
      for (m = 0; m < 4; m++)
         for (full = 0; full < 2; full++)
            for (mode = 0; mode < 3; mode++)
               for (pass = 0; pass < 6; pass++)
   {
      /* the planes to the size, so that reading past one is seen */
      unsigned  cw = (w + 1) / 2, i, j;
      uint16_t *y  = (uint16_t*)malloc((size_t)w * MH * 2);
      uint16_t *u  = (uint16_t*)malloc((size_t)cw * (MH / 2) * 2);
      uint16_t *v  = (uint16_t*)malloc((size_t)cw * (MH / 2) * 2);
      uint32_t  out[ST * MH];
      if (!y || !u || !v)
         abort();
#define SAMPLE() (seed = seed * 1103515245u + 12345u, \
      (uint16_t)(pass & 1 ? ((seed >> 16) & 1 ? 1023 : 0) \
                          : (seed >> 16) & 1023))
      for (i = 0; i < w * MH; i++)
         y[i] = SAMPLE();
      for (i = 0; i < cw * (MH / 2); i++)
      {
         u[i] = SAMPLE();
         v[i] = SAMPLE();
      }
#undef SAMPLE
      for (i = 0; i < ST * MH; i++)
         out[i] = 0x12345678u;
      if (mode == 2)
         rwebm_video_blit_i420_10bit(out, ST, w, MH, y, (int)w, u, v,
               (int)cw, matrices[m], 1, full ? 2 : 1, 0);
      else
         rwebm_video_blit_i420_hbd(out, ST, w, MH, y, (int)w, u, v,
               (int)cw, matrices[m], 1, full ? 2 : 1, 0, (int)mode);
      for (j = 0; j < MH; j++)
         for (i = 0; i < ST; i++)
         {
            uint32_t got = out[j * ST + i];
            if (i >= w)
               past += got != 0x12345678u;
            else
            {
               unsigned c = (j / 2) * cw + i / 2;
               pixels++;
               wrong += got != sdr_pixel(y[j * w + i], u[c], v[c],
                     matrices[m], (int)full, mode == 1, mode == 2);
            }
         }
      free(y);
      free(u);
      free(v);
   }
   CHECK(!wrong, "%lu of %lu SDR pixels are not the formula's", wrong, pixels);
   CHECK(!past, "%lu words written past a row", past);
   if (!wrong && !past)
      printf("[ok]   SDR rows: %lu pixels as the formula makes them\n", pixels);
}

/* mode 0 and 1 are the 8-bit word orders, 2 is 10-bit, 3 is scRGB */
static void hdr_blit(uint32_t *out, unsigned w, const uint16_t *y,
      const uint16_t *u, const uint16_t *v, unsigned matrix,
      unsigned transfer, unsigned range, unsigned cll, unsigned primaries,
      unsigned mode, const rwebm_video_hdr_tone_t *tone)
{
   if (mode == 3)
      rwebm_video_blit_i420_fp16_color((uint16_t*)out, w, w, 1, y, (int)w,
            u, v, (int)w, matrix, transfer, range, primaries);
   else if (mode == 2)
      rwebm_video_blit_i420_10bit_tone(out, w, w, 1, y, (int)w, u, v,
            (int)w, matrix, transfer, range, cll, primaries, tone);
   else
      rwebm_video_blit_i420_hbd_tone(out, w, w, 1, y, (int)w, u, v,
            (int)w, matrix, transfer, range, cll, primaries, (int)mode, tone);
}

static void lane_hdr_rows(void)
{
   static const unsigned widths[]   = { 1, 2, 7, 8, 9, 15, 16, 47, 48, 49, 63, 64, 65,
      72, 127, 128, 136, 203 };
   static const unsigned matrices[] = { 0, 1, 5, 9 };
   static const unsigned peaks[]    = { 0, 400, 4000 };
   static rwebm_video_hdr_tone_t tones[3];
   unsigned a, m, k, mode, x, i, seed = 7;
   unsigned long wrong = 0, past = 0, pixels = 0;
   for (k = 0; k < 3; k++)
      rwebm_video_hdr_tone_init(&tones[k], peaks[k]);
   for (a = 0; a < sizeof(widths) / sizeof(widths[0]); a++)
      for (m = 0; m < 4; m++)
         for (k = 0; k < 4 * 2 * 2 * 3; k++)
            for (mode = 0; mode < 4; mode++)
   {
      unsigned w      = widths[a], cw = (w + 1) / 2;
      unsigned hlg    = (k & 3) == 3;
      unsigned cll    = peaks[hlg ? 0 : k & 3];
      unsigned range  = (k >> 2) & 1 ? 2 : 1;
      unsigned prim   = (k >> 3) & 1 ? 1 : 9;
      unsigned kind   = k >> 4;
      unsigned words  = mode == 3 ? 2 : 1;
      const rwebm_video_hdr_tone_t *tone = &tones[hlg ? 0 : k & 3];
      uint16_t *y     = (uint16_t*)malloc((size_t)w * 2);
      uint16_t *u     = (uint16_t*)malloc((size_t)cw * 2);
      uint16_t *v     = (uint16_t*)malloc((size_t)cw * 2);
      uint32_t *out   = (uint32_t*)malloc(((size_t)w * words + 4) * 4);
      if (!y || !u || !v || !out)
         abort();
      /* any code, the two ends alone, or dark and close to grey */
#define SAMPLE(mid) (seed = seed * 1103515245u + 12345u, (uint16_t)( \
      kind == 0 ? (seed >> 16) & 1023 \
      : kind == 1 ? ((seed >> 16) & 1 ? 1023 : 0) \
      : (mid) + ((seed >> 16) & 31)))
      for (i = 0; i < w; i++)
         y[i] = SAMPLE(50);
      for (i = 0; i < cw; i++)
      {
         u[i] = SAMPLE(496);
         v[i] = SAMPLE(496);
      }
#undef SAMPLE
      for (i = 0; i < w * words + 4; i++)
         out[i] = 0x12345678u;
      /* unprepared, the table is made on the way: once is enough */
      hdr_blit(out, w, y, u, v, matrices[m], hlg ? 18 : 16, range, cll,
            prim, mode, w == 203 && m == 3 ? NULL : tone);
      for (i = 0; i < 4; i++)
         past += out[w * words + i] != 0x12345678u;
      for (x = 0; x < w; x += 2)
      {
         uint32_t ref[4];
         unsigned n = w - x < 2 ? 1 : 2;
         hdr_blit(ref, n, y + x, u + x / 2, v + x / 2, matrices[m],
               hlg ? 18 : 16, range, cll, prim, mode, tone);
         pixels += n;
#if defined(__x86_64__) || defined(_M_X64)
         wrong  += memcmp(ref, out + x * words, n * words * 4) != 0;
#else
         /* elsewhere a compiler may fuse a multiply and an add in one
          * path and not the other: a half apart in its last place */
         if (mode != 3)
            wrong += memcmp(ref, out + x, n * 4) != 0;
         else
            for (i = 0; i < n * 4; i++)
            {
               int d = (int)((const uint16_t*)ref)[i]
                     - (int)((const uint16_t*)(out + x * 2))[i];
               wrong += d < -1 || d > 1;
            }
#endif
      }
      free(y);
      free(u);
      free(v);
      free(out);
   }
   CHECK(!wrong, "%lu pairs of %lu HDR pixels differ in a long row",
         wrong, pixels);
   CHECK(!past, "%lu words written past an HDR row", past);
   if (!wrong && !past)
      printf("[ok]   HDR rows: %lu pixels as made two at a time\n", pixels);
}

static void lane_any(void)
{
   static const int16_t k[4] = { 459, 55, 136, 541 };
   static const unsigned widths[] = { 1, 2, 7, 8, 9, 17, 64, 77 };
   static const int depths[][2]   = { { 8, 8 }, { 9, 9 }, { 10, 10 },
      { 12, 12 }, { 14, 14 }, { 8, 10 }, { 12, 8 }, { 16, 16 } };
   enum { ROWS = 4, PAD = 3 };
   unsigned a, q, n, i, j, seed = 3;
   unsigned long wrong = 0, past = 0, pixels = 0;
   for (a = 0; a < sizeof(widths) / sizeof(widths[0]); a++)
      for (q = 0; q < sizeof(depths) / sizeof(depths[0]); q++)
         for (n = 0; n < 64; n++)
   {
      unsigned w  = widths[a];
      int chsh    = n & 1, cvsh = (n >> 1) & 1, full = (n >> 2) & 1;
      int argb    = (n >> 3) & 1, gbr = (n >> 4) & 1;
      /* eight-bit samples come both as bytes and in words */
      int wide    = q || (n >> 5);
      int bd      = depths[q][0], cbd = depths[q][1];
      unsigned cw = chsh ? (w + 1) / 2 : w, ch = cvsh ? ROWS / 2 : ROWS;
      size_t at   = wide ? 2 : 1;
      uint8_t *p[3];
      uint32_t *out = (uint32_t*)malloc((size_t)(w + PAD) * ROWS * 4);
      p[0] = (uint8_t*)malloc((size_t)w * ROWS * at);
      p[1] = (uint8_t*)malloc((size_t)cw * ch * at);
      p[2] = (uint8_t*)malloc((size_t)cw * ch * at);
      if (!out || !p[0] || !p[1] || !p[2])
         abort();
      for (j = 0; j < 3; j++)
         for (i = 0; i < (j ? cw * ch : w * ROWS); i++)
         {
            unsigned v = (seed = seed * 1103515245u + 12345u) >> 15;
            v &= (1u << (j ? cbd : bd)) - 1;
            if (wide)
               ((uint16_t*)p[j])[i] = (uint16_t)v;
            else
               p[j][i] = (uint8_t)v;
         }
      for (i = 0; i < (w + PAD) * ROWS; i++)
         out[i] = 0x12345678u;
      rwebm_video_blit_yuv_any(out, w + PAD, w, ROWS, p[0], (int)w, p[1], p[2],
            (int)cw, wide, chsh, cvsh, bd, cbd, k, full, argb, gbr);
      for (j = 0; j < ROWS; j++)
         for (i = 0; i < w + PAD; i++)
         {
            uint32_t got = out[j * (w + PAD) + i];
            int s[3], c, r, g, b;
            unsigned at_c = (j >> cvsh) * cw + (i >> chsh);
            if (i >= w)
            {
               past += got != 0x12345678u;
               continue;
            }
            for (c = 0; c < 3; c++)
            {
               unsigned o = c ? at_c : j * w + i;
               s[c] = wide ? ((uint16_t*)p[c])[o] >> ((c ? cbd : bd) - 8)
                  : p[c][o];
            }
            if (gbr)
            {
               g = s[0];
               b = s[1];
               r = s[2];
            }
            else
            {
               c = full ? 256 * s[0] : 298 * (s[0] - 16);
               r = clamp_to((c + k[0] * (s[2] - 128) + 128) >> 8, 255);
               g = clamp_to((c - k[1] * (s[1] - 128) - k[2] * (s[2] - 128)
                        + 128) >> 8, 255);
               b = clamp_to((c + k[3] * (s[1] - 128) + 128) >> 8, 255);
            }
            pixels++;
            wrong += got != (0xFF000000u | ((uint32_t)g << 8)
                  | ((uint32_t)(argb ? r : b) << 16)
                  | (uint32_t)(argb ? b : r));
         }
      free(p[0]);
      free(p[1]);
      free(p[2]);
      free(out);
   }
   CHECK(!wrong, "%lu of %lu pixels of other layouts are not the formula's",
         wrong, pixels);
   CHECK(!past, "%lu words written past a row of another layout", past);
   if (!wrong && !past)
      printf("[ok]   other layouts: %lu pixels as the formula makes them\n",
            pixels);
}

int main(void)
{
   lane_fp16_ramp(16, "PQ");
   lane_fp16_ramp(18, "HLG");
   lane_fp16_gamut();
   lane_fp16_refuses_sdr();
   lane_sdr_exact();
   lane_hdr_rows();
   lane_any();
   lane_hlg_tonemapped();
   lane_sdr_color_precision();
   lane_source_primaries();
   lane_709_scrgb();
   lane_unspecified_hdr_matrix();
   lane_prepared_tone();
   lane_metadata_peak();
   if (failures)
   {
      fprintf(stderr, "%u failure(s)\n", failures);
      return 1;
   }
   printf("[pass] image_hdr_blit_test\n");
   return 0;
}
