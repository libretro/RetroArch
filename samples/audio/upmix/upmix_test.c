/* The stereo-to-wider stage, at the last step before the device.
 *
 * A layout is a mask of speaker positions, interleaved in ascending
 * bit order; the count comes from the mask. What must hold: the front
 * pair carries the stereo unchanged; a centred mono voice lands in
 * the centre at the level a stereo pair would put it at; the rear
 * pair carries the stereo at -3 dB, at the back or at the sides as
 * the layout says - the same six-channel frame means two different
 * things under the two 5.1 masks, and the slots the signal lands in
 * differ; the LFE follows the bass and not the treble; stereo is a
 * copy; a mask the stage cannot fill is refused. And a frame in is a
 * frame out, whatever the count. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "../../../audio/audio_upmix.h"

static unsigned failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("      FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } } while (0)

static float rms(const float *x, size_t n, unsigned stride, int ch)
{
   double s = 0; size_t i;
   if (ch < 0) return 0.0f;
   for (i = 0; i < n; i++) s += (double)x[i * stride + ch] * x[i * stride + ch];
   return (float)sqrt(s / n);
}

static void fill_tones(float *in, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
      float t = (float)i / 48000.0f;
      float bass = 0.2f * sinf(2 * 3.14159265f * 40.0f * t);
      in[2 * i]     = 0.5f * sinf(2 * 3.14159265f * 1000.0f * t) + bass;
      in[2 * i + 1] = 0.5f * sinf(2 * 3.14159265f * 3000.0f * t) + bass;
   }
}

int main(void)
{
   audio_upmix_t up;
   size_t n = 48000, i;
   float *in  = (float*)malloc(n * 2 * sizeof(float));
   float *out = (float*)malloc(n * 8 * sizeof(float));
   struct { uint32_t layout; const char *name; unsigned ch; } cases[4] = {
      { AUDIO_LAYOUT_QUAD,             "quad",         4 },
      { AUDIO_LAYOUT_5POINT1,          "5.1 (back)",   6 },
      { AUDIO_LAYOUT_5POINT1_SURROUND, "5.1 (sides)",  6 },
      { AUDIO_LAYOUT_7POINT1,          "7.1",          8 },
   };
   unsigned k;

   printf("upmix:\n");
   printf("   layouts are masks: counts derive, positions are in ascending bit order\n");
   CHECK(audio_layout_channels(AUDIO_LAYOUT_STEREO) == 2, "stereo is not 2");
   CHECK(audio_layout_channels(AUDIO_LAYOUT_QUAD) == 4, "quad is not 4");
   CHECK(audio_layout_channels(AUDIO_LAYOUT_5POINT1) == 6, "5.1 is not 6");
   CHECK(audio_layout_channels(AUDIO_LAYOUT_5POINT1_SURROUND) == 6, "5.1 surround is not 6");
   CHECK(audio_layout_channels(AUDIO_LAYOUT_7POINT1) == 8, "7.1 is not 8");
   CHECK(AUDIO_LAYOUT_5POINT1 != AUDIO_LAYOUT_5POINT1_SURROUND, "the two 5.1 layouts are one value");
   /* 5.1: FL FR FC LFE BL BR - the SDL, WAVEFORMATEXTENSIBLE and
    * PipeWire order. Slot of BL is 4 in one, SL is 4 in the other. */
   audio_upmix_init(&up, AUDIO_LAYOUT_5POINT1, 48000);
   CHECK(up.fl == 0 && up.fr == 1 && up.fc == 2 && up.lfe == 3 && up.bl == 4 && up.br == 5 && up.sl < 0 && up.sr < 0,
         "5.1's slots are not FL FR FC LFE BL BR");
   audio_upmix_init(&up, AUDIO_LAYOUT_5POINT1_SURROUND, 48000);
   CHECK(up.fl == 0 && up.fr == 1 && up.fc == 2 && up.lfe == 3 && up.sl == 4 && up.sr == 5 && up.bl < 0 && up.br < 0,
         "5.1 surround's slots are not FL FR FC LFE SL SR");
   audio_upmix_init(&up, AUDIO_LAYOUT_7POINT1, 48000);
   CHECK(up.bl == 4 && up.br == 5 && up.sl == 6 && up.sr == 7, "7.1's rear slots are not BL BR SL SR");

   printf("   refusals\n");
   CHECK(!audio_upmix_init(&up, AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER, 48000) && up.layout == AUDIO_LAYOUT_STEREO, "3.0 was accepted");
   CHECK(!audio_upmix_init(&up, AUDIO_LAYOUT_QUAD | AUDIO_SPEAKER_LOW_FREQUENCY, 48000), "4.1 was accepted");
   CHECK(!audio_upmix_init(&up, 0, 48000) && up.layout == AUDIO_LAYOUT_STEREO, "an empty mask was accepted");
   CHECK(audio_upmix_init(&up, AUDIO_LAYOUT_STEREO, 48000) && up.layout == AUDIO_LAYOUT_STEREO, "stereo was refused");

   fill_tones(in, n);
   printf("   stereo is a copy\n");
   audio_upmix_init(&up, AUDIO_LAYOUT_STEREO, 48000);
   audio_upmix_process(&up, out, in, n);
   CHECK(memcmp(out, in, n * 2 * sizeof(float)) == 0, "stereo changed the samples");

   for (k = 0; k < 4; k++)
   {
      unsigned ch = cases[k].ch;
      float l_in = rms(in, n, 2, 0), r_in = rms(in, n, 2, 1);
      printf("   %-12s fronts unchanged, rear pair at -3 dB in its own slots", cases[k].name);
      CHECK(audio_upmix_init(&up, cases[k].layout, 48000) && up.channels == ch, "%s refused", cases[k].name);
      memset(out, 0, n * 8 * sizeof(float));
      audio_upmix_process(&up, out, in, n);
      for (i = 0; i < n; i++)
         if (out[i * ch] != in[2 * i] || out[i * ch + 1] != in[2 * i + 1])
         { CHECK(0, "%s: the fronts differ at frame %u", cases[k].name, (unsigned)i); break; }
      {
         int rl = up.bl >= 0 ? up.bl : up.sl, rr = up.br >= 0 ? up.br : up.sr;
         float bl = rms(out, n, ch, rl), br = rms(out, n, ch, rr);
         CHECK(fabsf(bl / l_in - 0.7071f) < 0.01f, "%s: rear left is %.3f of front, not 0.707", cases[k].name, bl / l_in);
         CHECK(fabsf(br / r_in - 0.7071f) < 0.01f, "%s: rear right is %.3f of front, not 0.707", cases[k].name, br / r_in);
         /* The slots the layout does not have carry nothing. */
         if (up.bl < 0 && ch == 6)
            CHECK(rms(out, n, ch, 4) > 0.2f, "%s: slot 4 (SL) is empty", cases[k].name);
      }
      if (ch >= 6)
      {
         float c = rms(out, n, ch, up.fc);
         double sum2 = 0, bass2 = 0; float sum_rms, bass_rms, lfe;
         for (i = 0; i < n; i++) { double m = 0.5 * (in[2 * i] + in[2 * i + 1]); sum2 += m * m; }
         sum_rms = (float)sqrt(sum2 / n);
         CHECK(fabsf(c / sum_rms - 1.0f) < 0.01f, "%s: the centre is %.3f of the -6 dB sum", cases[k].name, c / sum_rms);
         for (i = 0; i < n; i++) { double b = 0.2 * sin(2 * 3.14159265 * 40.0 * i / 48000.0); bass2 += b * b; }
         bass_rms = (float)sqrt(bass2 / n);
         lfe = rms(out + (n / 2) * ch, n / 2, ch, up.lfe);
         printf(", LFE %.2f of the bass", lfe / bass_rms);
         CHECK(lfe / bass_rms > 0.8f && lfe / bass_rms < 1.05f, "%s: the LFE carries %.2f of the bass", cases[k].name, lfe / bass_rms);
         {
            audio_upmix_t up2; float *nb = (float*)malloc(n * 2 * sizeof(float)); float *o2 = (float*)malloc(n * 8 * sizeof(float));
            for (i = 0; i < n; i++) { float t = (float)i / 48000.0f; nb[2 * i] = 0.5f * sinf(2 * 3.14159265f * 3000.0f * t); nb[2 * i + 1] = nb[2 * i]; }
            audio_upmix_init(&up2, cases[k].layout, 48000);
            audio_upmix_process(&up2, o2, nb, n);
            CHECK(rms(o2 + (n / 2) * ch, n / 2, ch, up2.lfe) < 0.03f, "%s: 3 kHz reaches the LFE at %.3f", cases[k].name, rms(o2 + (n / 2) * ch, n / 2, ch, up2.lfe));
            free(nb); free(o2);
         }
      }
      if (ch == 8)
      {
         float sl = rms(out, n, 8, up.sl), sr = rms(out, n, 8, up.sr);
         CHECK(fabsf(sl / l_in - 0.7071f) < 0.01f, "7.1 sides: left is %.3f of front", sl / l_in);
         CHECK(fabsf(sr / r_in - 0.7071f) < 0.01f, "7.1 sides: right is %.3f of front", sr / r_in);
      }
      printf("\n");
   }

   free(in); free(out);
   /* The int16 form against the float form: the same gains and the
    * same LFE filter, within the rounding of an int16, on a stereo
    * tone set through 5.1 - what an int16 pipeline into an int16
    * device now runs instead of widening to float and back. */
   printf("   int16 upmix agrees with the float one to the LSB\n");
   {
      audio_upmix_t uf, ui;
      size_t m = 4800, j;
      int16_t *in16 = (int16_t*)malloc(m * 2 * sizeof(int16_t));
      int16_t *o16  = (int16_t*)malloc(m * 6 * sizeof(int16_t));
      float   *inf  = (float*)malloc(m * 2 * sizeof(float));
      float   *of   = (float*)malloc(m * 6 * sizeof(float));
      int worst = 0;
      audio_upmix_init(&uf, AUDIO_LAYOUT_5POINT1, 48000);
      audio_upmix_init(&ui, AUDIO_LAYOUT_5POINT1, 48000);
      for (j = 0; j < m; j++)
      {
         in16[2 * j]     = (int16_t)(20000.0 * sin(2.0 * 3.14159265358979 * 60.0 * (double)j / 48000.0)
                                  + 8000.0 * sin(2.0 * 3.14159265358979 * 3000.0 * (double)j / 48000.0));
         in16[2 * j + 1] = (int16_t)(15000.0 * sin(2.0 * 3.14159265358979 * 90.0 * (double)j / 48000.0));
         inf[2 * j]      = in16[2 * j] / 32768.0f;
         inf[2 * j + 1]  = in16[2 * j + 1] / 32768.0f;
      }
      audio_upmix_process(&uf, of, inf, m);
      {
         audio_upmix_t fused;
         float chunk[37 * 6];
         audio_upmix_init(&fused, AUDIO_LAYOUT_5POINT1, 48000);
         for (j = 0; j < m; j += 37)
         {
            size_t frames = m - j < 37 ? m - j : 37;
            audio_upmix_process_s16_to_float(&fused, chunk, in16 + j * 2, frames);
            CHECK(!memcmp(chunk, of + j * 6, frames * 6 * sizeof(float)),
                  "direct int16-to-float upmix differs at frame %u", (unsigned)j);
         }
      }
      audio_upmix_process_s16(&ui, o16, in16, m);
      {
         /* the LFE against a double-precision run of the same filter:
          * the float form's own rounding is a few LSB there, the
          * int16 form's state is Q30 */
         double lfe = 0.0, a = uf.lfe_coeff;
         int worst_f = 0, worst_i = 0;
         for (j = 0; j < m; j++)
         {
            double mm = ((double)in16[2 * j] + in16[2 * j + 1]) * 0.5 / 32768.0;
            int ref, df, di;
            lfe += a * (mm - lfe);
            ref = (int)floor(lfe * 32768.0 + 0.5);
            df  = abs(ref - (int)floor(of[j * 6 + 3] * 32768.0f + 0.5f));
            di  = abs(ref - (int)o16[j * 6 + 3]);
            if (df > worst_f) worst_f = df;
            if (di > worst_i) worst_i = di;
         }
         printf("      LFE against double precision: float form %d LSB, int16 form %d LSB\n", worst_f, worst_i);
         CHECK(worst_i <= 1, "the int16 LFE is %d LSB from the double-precision filter", worst_i);
      }
      for (j = 0; j < m * 6; j++)
      {
         int ref, d;
         if (j % 6 == 3) continue;   /* the LFE is judged above */
         ref = (int)floor(of[j] * 32768.0f + 0.5f);
         d   = abs(ref - (int)o16[j]);
         if (d > worst) worst = d;
      }
      printf("      worst difference elsewhere: %d LSB over %u samples of 5.1\n", worst, (unsigned)(m * 6));
      CHECK(worst <= 1, "int16 upmix is %d LSB from the float one", worst);
      free(in16); free(o16); free(inf); free(of);
   }

   /* The fold the multi-channel batch entry uses: a core's wider
    * frame to the stereo pipeline. Each position at its BS.775 gain,
    * the LFE dropped, int16 the float to the bit, mono to both. */
   printf("   downmix: a wider frame to stereo at the ITU gains\n");
   {
      float  f6[6]  = { 0.5f, -0.25f, 0.4f, 0.9f, 0.2f, -0.3f };  /* FL FR FC LFE BL BR */
      float  o[2]   = { 0, 0 };
      int16_t i6[6], oi[2];
      float  el, er;
      unsigned c;
      audio_downmix_f32(o, f6, 1, AUDIO_LAYOUT_5POINT1, 6);
      el = 0.5f + 0.70710678f * 0.4f + 0.70710678f * 0.2f;
      er = -0.25f + 0.70710678f * 0.4f + 0.70710678f * -0.3f;
      CHECK(fabsf(o[0] - el) < 1e-6f && fabsf(o[1] - er) < 1e-6f,
            "5.1 folds to %.4f %.4f, expected %.4f %.4f", o[0], o[1], el, er);
      for (c = 0; c < 6; c++) i6[c] = (int16_t)(f6[c] * 32767.0f);
      audio_downmix_s16(oi, i6, 1, AUDIO_LAYOUT_5POINT1, 6);
      CHECK(abs((int)oi[0] - (int)(el * 32767.0f)) <= 2 && abs((int)oi[1] - (int)(er * 32767.0f)) <= 2,
            "int16 fold gives %d %d, expected about %d %d", oi[0], oi[1], (int)(el * 32767.0f), (int)(er * 32767.0f));
      /* sides fold as the back pair; a lone back centre at -6 dB each */
      audio_downmix_f32(o, f6, 1, AUDIO_LAYOUT_5POINT1_SURROUND, 6);
      CHECK(fabsf(o[0] - el) < 1e-6f, "5.1 sides folds differently from 5.1 back");
      {
         float f3[3] = { 0.5f, -0.25f, 0.8f };   /* FL FR BC */
         audio_downmix_f32(o, f3, 1, AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_BACK_CENTER, 3);
         CHECK(fabsf(o[0] - (0.5f + 0.4f)) < 1e-6f && fabsf(o[1] - (-0.25f + 0.4f)) < 1e-6f,
               "a back centre folds at %.3f into left, expected -6 dB", o[0] - 0.5f);
      }
      {
         float m = 0.3f;
         audio_downmix_f32(o, &m, 1, AUDIO_SPEAKER_FRONT_CENTER, 1);
         CHECK(o[0] == 0.3f && o[1] == 0.3f, "mono is not both sides at unity");
      }
      /* saturation on correlated int16 content */
      {
         int16_t loud[6] = { 30000, 30000, 30000, 0, 30000, 30000 };
         audio_downmix_s16(oi, loud, 1, AUDIO_LAYOUT_5POINT1, 6);
         CHECK(oi[0] == 32767 && oi[1] == 32767, "correlated loud content did not saturate (%d)", oi[0]);
      }
      CHECK(audio_layout_known(AUDIO_LAYOUT_7POINT1) && !audio_layout_known(0x800u) && !audio_layout_known(0),
            "layout_known is wrong at the edges");
   }

   /* The vector arms (SSE2, NEON, AltiVec) against scalar forms kept
    * here, over every layout and frame counts that leave each a tail:
    * int16 to the bit, float to its rounding; nothing written past the
    * last frame. make check-aarch64 / check-armhf / check-ppc run the
    * same lane under qemu. */
   printf("   downmix arms: every layout, int16 and int16 to float to the bit\n");
   {
      static const float g[11][2] = {
         { 1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.70710678f, 0.70710678f },
         { 0.0f, 0.0f }, { 0.70710678f, 0.0f }, { 0.0f, 0.70710678f },
         { 0.70710678f, 0.0f }, { 0.0f, 0.70710678f }, { 0.5f, 0.5f },
         { 0.70710678f, 0.0f }, { 0.0f, 0.70710678f } };
      static const size_t counts[10] = { 0, 1, 2, 3, 4, 5, 7, 8, 9, 2049 };
      enum { MAXF = 2049 };
      int16_t *i16 = (int16_t*)malloc(MAXF * 11 * sizeof(int16_t));
      float   *f32 = (float*)malloc(MAXF * 11 * sizeof(float));
      int16_t *o16 = (int16_t*)malloc((MAXF * 2 + 1) * sizeof(int16_t));
      float   *of  = (float*)malloc((MAXF * 2 + 1) * sizeof(float));
      float   *o2f = (float*)malloc((MAXF * 2 + 1) * sizeof(float));
      static const float gains[3] = { 1.0f, 0.5f, 0.3f };
      unsigned bad = 0, seed = 12345;
      uint32_t layout;
      for (i = 0; i < (size_t)MAXF * 11; i++)
      {
         seed   = seed * 1103515245u + 12345u;
         i16[i] = (int16_t)(seed >> 16);
         if (i % 37 == 0) i16[i] = -32768;
         if (i % 41 == 0) i16[i] = 32767;
         f32[i] = (float)i16[i] * (1.5f / 32768.0f);
      }
      for (layout = 1; layout < 0x800u && !bad; layout++)
      {
         float gl[11], gr[11];
         int32_t ql[11], qr[11];
         unsigned nc = 0, c, bit, ci;
         for (bit = 0; bit < 11; bit++)
            if (layout & (1u << bit))
            {
               gl[nc] = g[bit][0];
               gr[nc] = g[bit][1];
               nc++;
            }
         if (nc == 1)
            gl[0] = gr[0] = 1.0f;
         for (c = 0; c < nc; c++)
         {
            ql[c] = (int32_t)(gl[c] * 32768.0f + 0.5f);
            qr[c] = (int32_t)(gr[c] * 32768.0f + 0.5f);
         }
         for (ci = 0; ci < 10 && !bad; ci++)
         {
            size_t frames = counts[ci], f;
            const float gain = gains[ci % 3];
            const float k    = gain / 0x8000;
            o16[frames * 2] = 0x5a5a;
            of[frames * 2]  = 12345.0f;
            o2f[frames * 2] = 12345.0f;
            audio_downmix_s16(o16, i16, frames, layout, nc);
            audio_downmix_f32(of, f32, frames, layout, nc);
            audio_downmix_s16_to_float(o2f, i16, frames, layout, nc, gain);
            for (f = 0; f < frames && !bad; f++)
            {
               int64_t l = 16384, r = 16384;
               double  dl = 0, dr = 0;
               volatile float el, er;
               const int16_t *a = i16 + f * nc;
               const float   *b = f32 + f * nc;
               for (c = 0; c < nc; c++)
               {
                  l  += (int64_t)a[c] * ql[c];
                  r  += (int64_t)a[c] * qr[c];
                  dl += (double)b[c] * gl[c];
                  dr += (double)b[c] * gr[c];
               }
               l >>= 15;
               r >>= 15;
               l = l > 32767 ? 32767 : l < -32768 ? -32768 : l;
               r = r > 32767 ? 32767 : r < -32768 ? -32768 : r;
               /* stored, so an x87 build compares floats, not its
                * wider registers */
               el = (float)l * k;
               er = (float)r * k;
               if (o2f[f * 2] != el || o2f[f * 2 + 1] != er)
               {
                  CHECK(0, "int16 to float layout 0x%03x, %u frames at gain %g: frame %u is %g %g, expected %g %g",
                        (unsigned)layout, (unsigned)frames, gain, (unsigned)f,
                        o2f[f * 2], o2f[f * 2 + 1], (double)el, (double)er);
                  bad++;
               }
               else if (o16[f * 2] != (int16_t)l || o16[f * 2 + 1] != (int16_t)r)
               {
                  CHECK(0, "int16 layout 0x%03x, %u frames: frame %u is %d %d, expected %d %d",
                        (unsigned)layout, (unsigned)frames, (unsigned)f,
                        o16[f * 2], o16[f * 2 + 1], (int)l, (int)r);
                  bad++;
               }
               else if (fabs(of[f * 2] - dl) > 1e-5 * (1.0 + fabs(dl))
                     || fabs(of[f * 2 + 1] - dr) > 1e-5 * (1.0 + fabs(dr)))
               {
                  CHECK(0, "float layout 0x%03x, %u frames: frame %u is %g %g, expected %g %g",
                        (unsigned)layout, (unsigned)frames, (unsigned)f,
                        of[f * 2], of[f * 2 + 1], dl, dr);
                  bad++;
               }
            }
            if (!bad && (o16[frames * 2] != 0x5a5a || of[frames * 2] != 12345.0f
                     || o2f[frames * 2] != 12345.0f))
            {
               CHECK(0, "layout 0x%03x, %u frames: written past the last frame",
                     (unsigned)layout, (unsigned)frames);
               bad++;
            }
         }
      }
      free(i16); free(f32); free(o16); free(of); free(o2f);
   }

   /* The remap the recorder's push uses: a batch of one layout to a
    * recording of another. */
   printf("   remap: a batch to a recording of another layout\n");
   {
      int16_t s51[6] = { 1000, -2000, 3000, 4000, 5000, -6000 };   /* FL FR FC LFE BL BR */
      int16_t st[2]  = { 700, -800 };
      int16_t out[8];
      /* 5.1 to 5.1: a copy */
      audio_layout_remap_s16(out, AUDIO_LAYOUT_5POINT1, s51, AUDIO_LAYOUT_5POINT1, 1);
      CHECK(memcmp(out, s51, sizeof(s51)) == 0, "equal layouts are not a copy");
      /* stereo to 5.1: fronts, the rest zero */
      audio_layout_remap_s16(out, AUDIO_LAYOUT_5POINT1, st, AUDIO_LAYOUT_STEREO, 1);
      CHECK(out[0] == 700 && out[1] == -800 && !out[2] && !out[3] && !out[4] && !out[5],
            "stereo into 5.1 is not fronts and silence (%d %d %d %d %d %d)", out[0], out[1], out[2], out[3], out[4], out[5]);
      /* 5.1 to stereo: the fold, as audio_downmix_s16 */
      audio_layout_remap_s16(out, AUDIO_LAYOUT_STEREO, s51, AUDIO_LAYOUT_5POINT1, 1);
      CHECK(abs(out[0] - (1000 + (int)(0.70710678f * 3000) + (int)(0.70710678f * 5000))) <= 2,
            "5.1 into stereo left is %d", out[0]);
      CHECK(abs(out[1] - (-2000 + (int)(0.70710678f * 3000) + (int)(0.70710678f * -6000))) <= 2,
            "5.1 into stereo right is %d", out[1]);
      /* 5.1 to 7.1: the six in place, the side pair zero */
      audio_layout_remap_s16(out, AUDIO_LAYOUT_7POINT1, s51, AUDIO_LAYOUT_5POINT1, 1);
      CHECK(memcmp(out, s51, sizeof(s51)) == 0 && !out[6] && !out[7], "5.1 into 7.1 is not in place");
      audio_layout_remap_s16(out, AUDIO_LAYOUT_7POINT1, s51, AUDIO_LAYOUT_5POINT1_SURROUND, 1);
      CHECK(!memcmp(out, s51, 4 * sizeof(*out)) && !out[4] && !out[5]
            && out[6] == s51[4] && out[7] == s51[5],
            "5.1 side channels misplaced in 7.1 recording");
      /* 5.1 sides to 5.1 back: the side pair has no slot, folds to the fronts */
      audio_layout_remap_s16(out, AUDIO_LAYOUT_5POINT1, s51, AUDIO_LAYOUT_5POINT1_SURROUND, 1);
      CHECK(out[4] == 0 && out[5] == 0 && abs(out[0] - (1000 + (int)(0.70710678f * 5000))) <= 2,
            "sides into a back recording: back %d %d, left %d", out[4], out[5], out[0]);
   }

   {
      const int16_t quad[] = { 100, -200, 1000, -2000 };
      const int16_t back[] = { 100, -200, 0, 0, 1000, -2000 };
      const int16_t side[] = { 807, -1614, 0, 0, 0, 0 };
      int16_t out[6];
      audio_layout_remap_s16(out, AUDIO_LAYOUT_5POINT1, quad, AUDIO_LAYOUT_QUAD, 1);
      CHECK(!memcmp(out, back, sizeof(back)), "quad back pair misplaced in back 5.1");
      audio_layout_remap_s16(out, AUDIO_LAYOUT_5POINT1_SURROUND, quad, AUDIO_LAYOUT_QUAD, 1);
      CHECK(!memcmp(out, side, sizeof(side)), "quad back pair folded incorrectly in side 5.1");
   }

   {
      const uint32_t layouts[] = { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND,
         AUDIO_LAYOUT_7POINT1 };
      const int16_t source[] = { 11, -22, 33, -44, 55, -66, 77, -88 };
      const int16_t without_lfe[] = { 11, -22, 33, 55, -66, 77, -88 };
      const int16_t with_silent_lfe[] = { 11, -22, 33, 0, 55, -66, 77, -88 };
      int16_t out[8];
      unsigned i;
      for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++)
      {
         uint32_t reduced = layouts[i] & ~AUDIO_SPEAKER_LOW_FREQUENCY;
         unsigned channels = audio_layout_channels(layouts[i]);
         audio_layout_remap_s16(out, reduced, source, layouts[i], 1);
         CHECK(!memcmp(out, without_lfe, (channels - 1) * sizeof(*out)),
               "dropping LFE changed speaker order for mask %u", (unsigned)layouts[i]);
         audio_layout_remap_s16(out, layouts[i], without_lfe, reduced, 1);
         CHECK(!memcmp(out, with_silent_lfe, channels * sizeof(*out)),
               "silent LFE misplaced for mask %u", (unsigned)layouts[i]);
      }
   }

   {
      const uint32_t back = AUDIO_LAYOUT_5POINT1, side = AUDIO_LAYOUT_5POINT1_SURROUND;
      const uint32_t lfe = AUDIO_SPEAKER_LOW_FREQUENCY;
      const int16_t in5[] = { 100, -200, 33, 1000, -2000,
         32000, -32000, -77, 2000, -2000 };
      const int16_t in6[] = { 100, -200, 33, 30000, 1000, -2000,
         32000, -32000, -77, -30000, 2000, -2000 };
      const int16_t want5[] = { 807, -1614, 33, 0, 0, 32767, -32768, -77, 0, 0 };
      const int16_t want6[] = { 807, -1614, 33, 0, 0, 0, 32767, -32768, -77, 0, 0, 0 };
      const struct { uint32_t from, to; const int16_t *input, *expected; } cases[] = {
         { back, side & ~lfe, in6, want5 }, { side, back & ~lfe, in6, want5 },
         { back & ~lfe, side, in5, want6 }, { side & ~lfe, back, in5, want6 }
      };
      unsigned i, k;
      for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
      {
         float input[12];
         int16_t out[12];
         size_t bytes = 2 * audio_layout_channels(cases[i].to) * sizeof(*out);
         for (k = 0; k < 2 * audio_layout_channels(cases[i].from); k++)
            input[k] = cases[i].input[k] / 32768.0f;
         memset(out, 0x55, sizeof(out));
         audio_layout_remap_s16(out, cases[i].to, cases[i].input, cases[i].from, 2);
         CHECK(!memcmp(out, cases[i].expected, bytes), "mixed-LFE int16 mapping %u", i);
         memset(out, 0x55, sizeof(out));
         audio_layout_remap_f32_to_s16(out, cases[i].to, input, cases[i].from, 2);
         CHECK(!memcmp(out, cases[i].expected, bytes), "mixed-LFE float mapping %u", i);
      }
   }

   {
      const uint32_t front = AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER;
      const int16_t in3[] = { 32600, -200, 1000, 100, -32600, -1000 };
      const int16_t in4[] = { 32600, -200, 1000, -30000, 100, -32600, -1000, 30000 };
      const int16_t stereo[] = { 32767, 507, -607, -32768 };
      unsigned lfe;
      for (lfe = 0; lfe <= 1; lfe++)
      {
         uint32_t layout = front | (lfe ? AUDIO_SPEAKER_LOW_FREQUENCY : 0);
         const int16_t *input = lfe ? in4 : in3;
         int16_t out[12];
         unsigned f;
         audio_layout_remap_s16(out, AUDIO_LAYOUT_STEREO, input, layout, 2);
         CHECK(!memcmp(out, stereo, sizeof(stereo)), "front-channel stereo fold, LFE=%u", lfe);
         memset(out, 0x55, sizeof(out));
         audio_layout_remap_s16(out, AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY,
               input, layout, 2);
         for (f = 0; f < 2; f++)
            CHECK(!memcmp(out + f * 3, stereo + f * 2, 2 * sizeof(*out))
                  && out[f * 3 + 2] == (lfe ? in4[f * 4 + 3] : 0),
                  "front-channel 2.1 fold frame %u, LFE=%u", f, lfe);
         memset(out, 0x55, sizeof(out));
         audio_layout_remap_s16(out, AUDIO_LAYOUT_5POINT1, input, layout, 2);
         for (f = 0; f < 2; f++)
         {
            const int16_t *frame = out + f * 6;
            CHECK(!memcmp(frame, in3 + f * 3, 3 * sizeof(*frame))
                  && frame[3] == (lfe ? in4[f * 4 + 3] : 0) && !frame[4] && !frame[5],
                  "front-channel expansion frame %u, LFE=%u", f, lfe);
         }
      }
   }

   printf("   a device's own channel order: the permutation into it\n");
   {
      static const uint32_t hda[6] = {
         AUDIO_SPEAKER_FRONT_LEFT, AUDIO_SPEAKER_FRONT_RIGHT,
         AUDIO_SPEAKER_BACK_LEFT,  AUDIO_SPEAKER_BACK_RIGHT,
         AUDIO_SPEAKER_FRONT_CENTER, AUDIO_SPEAKER_LOW_FREQUENCY };
      static const uint32_t dup[3] = {
         AUDIO_SPEAKER_FRONT_LEFT, AUDIO_SPEAKER_FRONT_RIGHT, AUDIO_SPEAKER_FRONT_LEFT };
      static const uint32_t two[2] = { 0x3u, AUDIO_SPEAKER_FRONT_RIGHT };
      static const uint32_t far_[2] = { AUDIO_SPEAKER_FRONT_LEFT, 0x800u };
      uint32_t layout = 0;
      uint8_t  order[8];
      bool     identity = true;
      int16_t  s[12];
      float    f[6];
      unsigned k;
      CHECK(audio_layout_order(hda, 6, &layout, order, &identity),
            "FL FR RL RR FC LFE was refused");
      CHECK(layout == AUDIO_LAYOUT_5POINT1 && !identity, "layout 0x%x, identity %d",
            layout, identity);
      CHECK(order[0] == 0 && order[1] == 1 && order[2] == 4 && order[3] == 5
            && order[4] == 2 && order[5] == 3, "order %u %u %u %u %u %u",
            order[0], order[1], order[2], order[3], order[4], order[5]);
      CHECK(audio_layout_order(hda, 4, &layout, order, &identity)
            && identity && layout == AUDIO_LAYOUT_QUAD, "quad is not the identity");
      CHECK(!audio_layout_order(dup, 3, &layout, order, &identity), "a repeated position");
      CHECK(!audio_layout_order(two, 2, &layout, order, &identity), "two positions in one");
      CHECK(!audio_layout_order(far_, 2, &layout, order, &identity), "an unknown position");
      CHECK(!audio_layout_order(hda, 0, &layout, order, &identity), "no channels");
      audio_layout_order(hda, 6, &layout, order, &identity);
      for (k = 0; k < 12; k++)
         s[k] = (int16_t)(k + 1);
      audio_layout_permute(s, s, 2, 6, order, sizeof(int16_t));
      CHECK(s[0] == 1 && s[1] == 2 && s[2] == 5 && s[3] == 6 && s[4] == 3 && s[5] == 4
            && s[6] == 7 && s[8] == 11 && s[10] == 9, "int16 in place: %d %d %d %d %d %d | %d %d %d",
            s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[8], s[10]);
      for (k = 0; k < 6; k++)
         f[k] = (float)(k + 1);
      {
         float o[6];
         audio_layout_permute(o, f, 1, 6, order, sizeof(float));
         CHECK(o[2] == 5.0f && o[4] == 3.0f && o[5] == 4.0f && f[2] == 3.0f,
               "float out of place: %g %g %g, source %g", o[2], o[4], o[5], f[2]);
      }
   }

   printf("   in silence the LFE's low-pass comes to rest\n");
   {
      static const float quiet[800 * 2];
      static float wide[800 * 6];
      static int16_t wide_i[800 * 6];
      audio_upmix_t up;
      unsigned pass, k;
      for (pass = 0; pass < 2; pass++)
      {
         audio_upmix_init(&up, AUDIO_LAYOUT_5POINT1, 48000);
         up.lfe_state = 0.5f;
         for (k = 0; k < 600; k++)
            if (pass)
               audio_upmix_pack_discrete(&up, wide_i, quiet, wide, NULL, 4, 2, 800);
            else
               audio_upmix_process(&up, wide, quiet, 800);
         CHECK(up.lfe_state == 0.0f, "pass %u: still at %g after 10 s", pass, up.lfe_state);
      }
   }

   if (failures)
   {
      printf("%u failure(s)\n", failures);
      return 1;
   }
   printf("upmix: a layout is positions, not a count; the fronts are the stereo, the room is filled at -3 dB, the LFE follows the bass\n");
   return 0;
}
