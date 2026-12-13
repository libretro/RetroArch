/* Which kernel sinc init() selects for every mask, quality and HQ
 * shape. Outputs of the vector kernels match the scalar one within
 * rounding, so only the selection itself shows a fallback.
 *
 * The integer driver's kernels after it: the same selection, and output
 * identical to the scalar kernel's to the bit, which is what that driver
 * promises. */

#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include <features/features_cpu.h>

#include "../../../libretro-common/audio/resampler/drivers/sinc_resampler.c"
#include "../../../libretro-common/audio/resampler/drivers/sinc_resampler_int16.c"

typedef void (*sinc_kernel_t)(void *, struct resampler_data *);

static unsigned failures;

/* The widest arm this build compiles that the mask allows; on x86 its
 * direct-read form up to that tier's crossover tap count. */
static sinc_kernel_t expected(resampler_simd_mask_t mask, int kaiser,
      int avx_tier, unsigned taps)
{
   (void)avx_tier;
   (void)taps;
#ifdef SINC_HAVE_AVX512
   if ((mask & RESAMPLER_SIMD_AVX512) && avx_tier)
      return (taps <= SINC_IL_TAPS_AVX512)
         ? (kaiser ? resampler_sinc_process_avx512_il_kaiser
                   : resampler_sinc_process_avx512_il)
         : (kaiser ? resampler_sinc_process_avx512_kaiser
                   : resampler_sinc_process_avx512);
#endif
#ifdef SINC_HAVE_AVX
   if ((mask & RESAMPLER_SIMD_AVX) && avx_tier)
      return (taps <= SINC_IL_TAPS_AVX)
         ? (kaiser ? resampler_sinc_process_avx_il_kaiser
                   : resampler_sinc_process_avx_il)
         : (kaiser ? resampler_sinc_process_avx_kaiser
                   : resampler_sinc_process_avx);
#endif
#if defined(__SSE__)
   if (mask & RESAMPLER_SIMD_SSE)
      return (taps <= SINC_IL_TAPS_SSE)
         ? (kaiser ? resampler_sinc_process_sse_il_kaiser
                   : resampler_sinc_process_sse_il)
         : (kaiser ? resampler_sinc_process_sse_kaiser
                   : resampler_sinc_process_sse);
#endif
#if (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(HAVE_NEON))
   if (mask & RESAMPLER_SIMD_NEON)
      return kaiser ? resampler_sinc_process_neon_kaiser
                    : resampler_sinc_process_neon;
#endif
   return kaiser ? resampler_sinc_process_c_kaiser
                 : resampler_sinc_process_c;
}

static const char *kernel_name(sinc_kernel_t k)
{
#ifdef SINC_HAVE_AVX512
   if (k == resampler_sinc_process_avx512_il_kaiser) return "avx512_il_kaiser";
   if (k == resampler_sinc_process_avx512_il)        return "avx512_il";
   if (k == resampler_sinc_process_avx512_kaiser) return "avx512_kaiser";
   if (k == resampler_sinc_process_avx512)        return "avx512";
#endif
#ifdef SINC_HAVE_AVX
   if (k == resampler_sinc_process_avx_il_kaiser) return "avx_il_kaiser";
   if (k == resampler_sinc_process_avx_il)        return "avx_il";
   if (k == resampler_sinc_process_avx_kaiser) return "avx_kaiser";
   if (k == resampler_sinc_process_avx)        return "avx";
#endif
#if defined(__SSE__)
   if (k == resampler_sinc_process_sse_il_kaiser) return "sse_il_kaiser";
   if (k == resampler_sinc_process_sse_il)        return "sse_il";
   if (k == resampler_sinc_process_sse_kaiser) return "sse_kaiser";
   if (k == resampler_sinc_process_sse)        return "sse";
#endif
#if (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(HAVE_NEON))
   if (k == resampler_sinc_process_neon_kaiser) return "neon_kaiser";
   if (k == resampler_sinc_process_neon)        return "neon";
#endif
   if (k == resampler_sinc_process_c_kaiser)   return "c_kaiser";
   if (k == resampler_sinc_process_c)          return "c";
   return "?";
}


/* --- the integer driver -------------------------------------------- */

static const char *i16_name(sinc_i16_kernel_t k)
{
#ifdef SINC_I16_HAVE_AVX512
   if (k == sinc_i16_process_avx512) return "avx512";
#endif
#ifdef SINC_I16_HAVE_AVX2
   if (k == sinc_i16_process_avx2) return "avx2";
#endif
#ifdef SINC_I16_HAVE_SSE2
   if (k == sinc_i16_process_sse2) return "sse2";
#endif
#ifdef SINC_I16_HAVE_NEON
   if (k == sinc_i16_process_neon) return "neon";
#endif
   if (k == sinc_i16_process_kaiser)  return "c_kaiser";
   if (k == sinc_i16_process_lanczos) return "c_lanczos";
   return "?";
}

/* The driver's choice, from the mask, the window and the tap count; every
 * preset's table is inside the x86 limbs' range (checked apart below). */
static sinc_i16_kernel_t i16_expected(unsigned mask, int kaiser,
      unsigned taps)
{
   sinc_i16_kernel_t k = kaiser
      ? sinc_i16_process_kaiser : sinc_i16_process_lanczos;
   (void)taps;
#ifdef SINC_I16_HAVE_SSE2
   if (     (mask & RESAMPLER_SIMD_SSE2)
         && taps >= (kaiser ? SINC_I16_SSE2_MIN_TAPS_KAISER
                            : SINC_I16_SSE2_MIN_TAPS_LANCZOS))
      k = sinc_i16_process_sse2;
#endif
#ifdef SINC_I16_HAVE_AVX2
   if (     (mask & RESAMPLER_SIMD_AVX2) && kaiser
         && taps >= SINC_I16_AVX2_MIN_TAPS_KAISER)
      k = sinc_i16_process_avx2;
#endif
#ifdef SINC_I16_HAVE_AVX512
   if (     (mask & RESAMPLER_SIMD_AVX512) && kaiser
         && taps >= SINC_I16_AVX512_MIN_TAPS_KAISER)
      k = sinc_i16_process_avx512;
#endif
#ifdef SINC_I16_HAVE_NEON
   if (mask & RESAMPLER_SIMD_NEON)
      k = sinc_i16_process_neon;
#endif
   return k;
}

#define I16_FRAMES 2048
static int16_t i16_in[I16_FRAMES * 2];
static int16_t i16_ref[I16_FRAMES * 16 * 2];
static int16_t i16_out[I16_FRAMES * 16 * 2];

/* One stream through the scalar kernel and through the one mask picks,
 * fed the same uneven batches at the same ratios; 0 if they differ. */
static int i16_same(double band, enum sinc_int16_quality q, int hq,
      unsigned mask, int ratio_mode, int chunked, uint32_t seed)
{
   size_t n_ref = 0, n_out = 0, at = 0;
   unsigned call = 0;
   int same      = 1;
   void *c       = sinc_resampler_int16_init_simd(band, q, hq, 0);
   void *v       = sinc_resampler_int16_init_simd(band, q, hq, mask);
   if (!c || !v)
   {
      sinc_resampler_int16_free(c);
      sinc_resampler_int16_free(v);
      return 0;
   }
   while (at < I16_FRAMES)
   {
      struct resampler_data_int16 d;
      size_t n = I16_FRAMES - at;
      if (chunked)
      {
         seed = seed * 1103515245u + 12345u;
         n    = 1 + (seed >> 16) % 500;
         if ((seed >> 8) & 1)
            n = 1 + (seed >> 20) % 24;
         if (n > I16_FRAMES - at)
            n = I16_FRAMES - at;
      }
      /* steady; drifting as rate control moves it; and fast-forward
       * under the table's design, which runs the decimation stages and
       * their crossfades */
      d.ratio = band;
      if (ratio_mode == 1)
         d.ratio = band * (1.0 + 0.004 * sin(call * 0.7));
      else if (ratio_mode == 2)
         d.ratio = band * (0.3 + 0.2 * sin(call * 0.31));
      call++;
      d.data_in       = i16_in + 2 * at;
      d.input_frames  = n;
      d.output_frames = 0;
      d.data_out      = i16_ref + 2 * n_ref;
      sinc_resampler_int16_process(c, &d);
      n_ref          += d.output_frames;
      d.output_frames = 0;
      d.data_out      = i16_out + 2 * n_out;
      sinc_resampler_int16_process(v, &d);
      n_out          += d.output_frames;
      at             += n;
   }
   if (     n_ref != n_out
         || memcmp(i16_ref, i16_out, n_ref * 2 * sizeof(int16_t)))
      same = 0;
   sinc_resampler_int16_free(c);
   sinc_resampler_int16_free(v);
   return same;
}

static void i16_section(void)
{
   static const enum sinc_int16_quality qs[] = {
      SINC_INT16_QUALITY_LOWEST, SINC_INT16_QUALITY_LOWER,
      SINC_INT16_QUALITY_NORMAL, SINC_INT16_QUALITY_HIGHER,
      SINC_INT16_QUALITY_HIGHEST
   };
   static const char *qn[] = { "lowest", "lower", "normal", "higher",
      "highest" };
   /* up, down (a wider kernel, Lanczos 16 taps at the lower presets),
    * and an HQ ratio */
   static const double bands[] = { 48000.0 / 44100.0, 44100.0 / 48000.0,
      2.0 };
   static const unsigned masks[] = {
      0,
      RESAMPLER_SIMD_SSE2,
      RESAMPLER_SIMD_SSE2 | RESAMPLER_SIMD_AVX2,
      RESAMPLER_SIMD_SSE2 | RESAMPLER_SIMD_AVX2 | RESAMPLER_SIMD_AVX512,
      RESAMPLER_SIMD_NEON,
      ~0u
   };
   unsigned q, b, m, hq, mode, chunked, i;
   unsigned cpu   = (unsigned)cpu_features_get();
   unsigned runs  = 0;
   uint32_t seed  = 99u;

   /* Selection, for every preset; the stages choose for their own
    * one-phase table and the shadow is the kernel's twin. */
   for (q = 0; q < sizeof(qs) / sizeof(qs[0]); q++)
   for (b = 0; b < sizeof(bands) / sizeof(bands[0]); b++)
   for (hq = 0; hq < 2; hq++)
   for (m = 0; m < sizeof(masks) / sizeof(masks[0]); m++)
   {
      rarch_sinc_resampler_int16_t *re = (rarch_sinc_resampler_int16_t*)
         sinc_resampler_int16_init_simd(bands[b], qs[q], (int)hq, masks[m]);
      int kaiser;
      if (!re)
      {
         printf("FAIL int16 %s band %.3f: init failed\n", qn[q], bands[b]);
         failures++;
         continue;
      }
      kaiser = (re->window == SINC_I16_WINDOW_KAISER);
      if (!sinc_i16_limbs_fit(re, 1u << re->phase_bits))
      {
         printf("FAIL int16 %s band %.3f hq %u: table outside the limbs\n",
               qn[q], bands[b], hq);
         failures++;
      }
      if (re->kernel != i16_expected(masks[m], kaiser, re->taps))
      {
         printf("FAIL int16 %s band %.3f hq %u mask %#x: %s, expected %s\n",
               qn[q], bands[b], hq, masks[m], i16_name(re->kernel),
               i16_name(i16_expected(masks[m], kaiser, re->taps)));
         failures++;
      }
      if (     re->dec[0].kernel != i16_expected(masks[m], 0, re->dec[0].taps)
            || re->dec[SINC_I16_DEC_STAGES].kernel != re->kernel)
      {
         printf("FAIL int16 %s mask %#x: stage %s, shadow %s\n", qn[q],
               masks[m], i16_name(re->dec[0].kernel),
               i16_name(re->dec[SINC_I16_DEC_STAGES].kernel));
         failures++;
      }
      if (!b && !hq)
         printf("   int16 %-7s mask %-#6x %3u taps: %s, stages %s\n",
               qn[q], masks[m], re->taps, i16_name(re->kernel),
               i16_name(re->dec[0].kernel));
      sinc_resampler_int16_free(re);
   }

   /* The bound the x86 limbs need, at its edges: -2^30 is in, 2^30 is
    * out, and a Kaiser row plus its delta counts as one of the
    * coefficients the kernel can form. */
   {
      static int32_t table[2 * 24];
      rarch_sinc_resampler_int16_t t;
      memset(&t, 0, sizeof(t));
      t.phase_table = table;
      t.taps        = 24;
      t.window      = SINC_I16_WINDOW_LANCZOS;
      table[5]      = -(int32_t)(1L << 30);
      if (!sinc_i16_limbs_fit(&t, 1))
      {
         printf("FAIL int16 limbs: -2^30 refused\n");
         failures++;
      }
      table[5]      = (int32_t)(1L << 30);
      if (     sinc_i16_limbs_fit(&t, 1)
            || sinc_i16_select(&t, 1,
                  RESAMPLER_SIMD_SSE2 | RESAMPLER_SIMD_AVX2)
               != sinc_i16_process_lanczos)
      {
         printf("FAIL int16 limbs: 2^30 taken by the x86 kernels\n");
         failures++;
      }
      table[5]      = (int32_t)((1L << 30) - 8);
      table[24 + 5] = 16;
      t.window      = SINC_I16_WINDOW_KAISER;
      if (sinc_i16_limbs_fit(&t, 1))
      {
         printf("FAIL int16 limbs: a delta past the bound let through\n");
         failures++;
      }
   }

   /* The x86 blocks at their bound: every coefficient -2^30, whose top
    * limb is -1024, against samples all -32768, so each pmaddwd pair is
    * 2^26 exactly. Higher's 64 taps are eight pmaddwd per lane; a block
    * of seven keeps the four-lane sum under 2^31, one of eight would
    * wrap it to -2^31 and the output to the other rail. Real tables
    * never come near this, so only this stream can show it. */
   for (m = 1; m < sizeof(masks) / sizeof(masks[0]); m++)
   {
      unsigned k;
      size_t n_ref, n_out;
      struct resampler_data_int16 d;
      rarch_sinc_resampler_int16_t *c, *v;
      unsigned use = masks[m] & cpu;
      if (masks[m] == ~0u || use != masks[m])
         continue;
      c = (rarch_sinc_resampler_int16_t*)sinc_resampler_int16_init_simd(
            1.0, SINC_INT16_QUALITY_HIGHER, 0, 0);
      v = (rarch_sinc_resampler_int16_t*)sinc_resampler_int16_init_simd(
            1.0, SINC_INT16_QUALITY_HIGHER, 0, use);
      if (!c || !v)
      {
         printf("FAIL int16 bound stream: init failed\n");
         failures++;
         sinc_resampler_int16_free(c);
         sinc_resampler_int16_free(v);
         continue;
      }
      for (k = 0; k < (2u << c->phase_bits) * c->taps; k++)
      {
         int32_t val = ((k / c->taps) & 1) ? 0 : -(int32_t)(1L << 30);
         c->phase_table[k] = val;
         v->phase_table[k] = val;
      }
      for (k = 0; k < I16_FRAMES * 2; k++)
         i16_in[k] = -32768;
      d.data_in       = i16_in;
      d.input_frames  = I16_FRAMES;
      d.ratio         = 48000.0 / 44100.0;
      d.output_frames = 0;
      d.data_out      = i16_ref;
      sinc_resampler_int16_process(c, &d);
      n_ref           = d.output_frames;
      d.output_frames = 0;
      d.data_out      = i16_out;
      sinc_resampler_int16_process(v, &d);
      n_out           = d.output_frames;
      if (     n_ref != n_out || n_ref < c->taps
            || i16_ref[2 * (n_ref - 1)] != 32767
            || memcmp(i16_ref, i16_out, n_ref * 2 * sizeof(int16_t)))
      {
         printf("FAIL int16 bound stream mask %#x (%s): the limb sums"
               " overflowed\n", use, i16_name(v->kernel));
         failures++;
      }
      sinc_resampler_int16_free(c);
      sinc_resampler_int16_free(v);
   }

   /* Output: every arm the CPU runs, to the bit, on full-scale noise,
    * on a square at both rails (-32768 times the most negative limbs is
    * the pmaddwd edge), and on a tone. */
   for (i = 0; i < 3; i++)
   {
      unsigned k;
      for (k = 0; k < I16_FRAMES * 2; k++)
      {
         seed = seed * 1103515245u + 12345u;
         if (i == 0)
            i16_in[k] = (int16_t)(seed >> 16);
         else if (i == 1)
            i16_in[k] = ((seed >> 20) & 1) ? 32767 : -32768;
         else
            i16_in[k] = (int16_t)(20000.0 * sin(k * 0.0123));
      }
      for (m = 1; m < sizeof(masks) / sizeof(masks[0]); m++)
      {
         unsigned use = masks[m] & cpu;
         if (masks[m] != ~0u && use != masks[m])
            continue;
         for (q = 0; q < sizeof(qs) / sizeof(qs[0]); q++)
         for (b = 0; b < sizeof(bands) / sizeof(bands[0]); b++)
         for (hq = 0; hq < 2; hq++)
         for (mode = 0; mode < 3; mode++)
         for (chunked = 0; chunked < 2; chunked++)
         {
            if (hq && b != 2)
               continue;
            runs++;
            if (!i16_same(bands[b], qs[q], (int)hq, use, (int)mode,
                     (int)chunked, 7u * q + b + 31u * mode))
            {
               printf("FAIL int16 %s band %.3f hq %u mask %#x mode %u %s:"
                     " differs from the scalar kernel\n", qn[q], bands[b],
                     hq, use, mode, chunked ? "chunked" : "one batch");
               failures++;
            }
         }
      }
   }
   printf("   int16: %u streams compared to the scalar kernel\n", runs);
}

int main(void)
{
   static const struct
   {
      const char *name;
      enum resampler_quality quality;
      int hq;
      int kaiser;
      int avx_tier;
   } shapes[] = {
      { "lowest",  RESAMPLER_QUALITY_LOWEST,  0, 0, 0 },
      { "lower",   RESAMPLER_QUALITY_LOWER,   0, 0, 0 },
      { "normal",  RESAMPLER_QUALITY_NORMAL,  0, 1, 0 },
      { "higher",  RESAMPLER_QUALITY_HIGHER,  0, 1, 1 },
      { "highest", RESAMPLER_QUALITY_HIGHEST, 0, 1, 1 },
      { "hq",      RESAMPLER_QUALITY_NORMAL,  1, 1, 1 }
   };
   static const struct
   {
      const char *name;
      resampler_simd_mask_t mask;
   } masks[] = {
      { "none",    0 },
      { "sse",     RESAMPLER_SIMD_SSE },
      { "avx",     RESAMPLER_SIMD_AVX },
      { "sse+avx", RESAMPLER_SIMD_SSE | RESAMPLER_SIMD_SSE2
                 | RESAMPLER_SIMD_AVX },
      { "avx512",  RESAMPLER_SIMD_SSE | RESAMPLER_SIMD_AVX
                 | RESAMPLER_SIMD_AVX512 },
      { "neon",    RESAMPLER_SIMD_NEON },
      { "all",     ~(resampler_simd_mask_t)0 }
   };
   unsigned s, m;

   for (s = 0; s < sizeof(shapes) / sizeof(shapes[0]); s++)
      for (m = 0; m < sizeof(masks) / sizeof(masks[0]); m++)
      {
         sinc_kernel_t want;
         rarch_sinc_resampler_t *re = (rarch_sinc_resampler_t*)
            sinc_resampler_init_hq(4.0, shapes[s].quality, masks[m].mask,
                  shapes[s].hq);
         if (!re)
         {
            printf("FAIL %s/%s: init failed\n", shapes[s].name,
                  masks[m].name);
            failures++;
            continue;
         }
         want = expected(masks[m].mask, shapes[s].kaiser,
               shapes[s].avx_tier, re->taps);
         /* Stages run the one-phase layout through the same choice;
          * the shadow is the kernel's twin. */
         if (     re->dec[0].process
               != expected(masks[m].mask, 0, shapes[s].avx_tier,
                  re->dec[0].taps)
               || re->dec[SINC_DEC_STAGES].process != re->process)
         {
            printf("FAIL %s/%s: stage %s, shadow %s\n", shapes[s].name,
                  masks[m].name, kernel_name(re->dec[0].process),
                  kernel_name(re->dec[SINC_DEC_STAGES].process));
            failures++;
         }
         if (re->process != want)
         {
            printf("FAIL %s/%s: %s, expected %s\n", shapes[s].name,
                  masks[m].name, kernel_name(re->process),
                  kernel_name(want));
            failures++;
         }
         else
            printf("   %-7s %-7s %s\n", shapes[s].name,
                  masks[m].name, kernel_name(re->process));
         resampler_sinc_free(re);
      }

#if defined(__SSE__)
   /* A requested arm this build lacks must not hide one it has. */
   {
      rarch_sinc_resampler_t *re = (rarch_sinc_resampler_t*)
         sinc_resampler_init_hq(4.0, RESAMPLER_QUALITY_NORMAL,
               RESAMPLER_SIMD_SSE | RESAMPLER_SIMD_AVX, 1);
      if (!re || re->process == resampler_sinc_process_c_kaiser)
      {
         printf("FAIL hq with SSE|AVX fell back to scalar\n");
         failures++;
      }
      resampler_sinc_free(re);
   }
#endif

   /* Every kernel the CPU can run must produce what the scalar one
    * does, to rounding (the FMA kernels round once per tap, not twice).
    * Each SIMD tier is pinned in turn, and the input is fed both as one
    * batch and as a stream of uneven batches, some shorter than the
    * filter, so the vector kernels' seam carries history across calls.
    * Kernels the CPU lacks are skipped rather than run. */
   {
      static float in[4096 * 2], ref[4096 * 8 * 2], out[4096 * 8 * 2];
      uint64_t cpu = cpu_features_get();
      static const resampler_simd_mask_t tiers[] = {
         0,
         RESAMPLER_SIMD_NEON,
         RESAMPLER_SIMD_SSE,
         RESAMPLER_SIMD_SSE | RESAMPLER_SIMD_AVX,
         RESAMPLER_SIMD_SSE | RESAMPLER_SIMD_AVX | RESAMPLER_SIMD_AVX512
      };
      static const double ratios[] = { 48000.0 / 32040.5, 48000.0 / 44100.0,
         44100.0 / 48000.0 };
      /* 0.95 widens the kernel to a tap count that is an odd multiple
       * of 8, which runs the AVX-512 kernels' tail block. */
      static const double bands[] = { 4.0, 0.95 };
      unsigned i, r, b, t, chunked, odd_taps = 0;
      for (i = 0; i < 4096; i++)
      {
         in[2 * i + 0] = (float)sin(i * 0.0137) * 0.7f;
         in[2 * i + 1] = (float)cos(i * 0.0211) * 0.5f;
      }
      for (t = 0; t < sizeof(tiers) / sizeof(tiers[0]); t++)
      {
         if ((tiers[t] & (resampler_simd_mask_t)cpu) != tiers[t])
            continue;
         for (s = 0; s < sizeof(shapes) / sizeof(shapes[0]); s++)
         for (b = 0; b < sizeof(bands) / sizeof(bands[0]); b++)
         for (r = 0; r < sizeof(ratios) / sizeof(ratios[0]); r++)
         for (chunked = 0; chunked < 2; chunked++)
         {
            size_t n_ref = 0, n_out = 0, at = 0;
            float worst = 0.0f;
            void *c = sinc_resampler_init_hq(bands[b], shapes[s].quality, 0,
                  shapes[s].hq);
            void *v = sinc_resampler_init_hq(bands[b], shapes[s].quality,
                  tiers[t], shapes[s].hq);
            uint32_t seed = 12345u + s * 7 + r;
            if (!c || !v)
            {
               printf("FAIL %s band %.2f: compare init\n", shapes[s].name,
                     bands[b]);
               failures++;
               resampler_sinc_free(c);
               resampler_sinc_free(v);
               continue;
            }
            if (((rarch_sinc_resampler_t*)v)->taps & 8)
               odd_taps++;
            while (at < 4096)
            {
               struct resampler_data d;
               size_t n = 4096 - at;
               if (chunked)
               {
                  seed = seed * 1103515245u + 12345u;
                  n    = 1 + (seed >> 16) % 700;
                  if ((seed >> 8) & 1)
                     n = 1 + (seed >> 20) % 24;
                  if (n > 4096 - at)
                     n = 4096 - at;
               }
               d.data_in      = in + 2 * at;
               d.input_frames = n;
               d.ratio        = ratios[r];
               d.data_out     = ref + 2 * n_ref;
               resampler_sinc_process(c, &d);
               n_ref         += d.output_frames;
               d.data_out     = out + 2 * n_out;
               resampler_sinc_process(v, &d);
               n_out         += d.output_frames;
               at            += n;
            }
            if (n_out != n_ref)
            {
               printf("FAIL %s: %u frames, scalar %u\n", shapes[s].name,
                     (unsigned)n_out, (unsigned)n_ref);
               failures++;
            }
            else
               for (i = 0; i < n_ref * 2; i++)
               {
                  float e = (float)fabs(out[i] - ref[i]);
                  if (e > worst)
                     worst = e;
               }
            if (worst > 1e-5f)
            {
               printf("FAIL %s band %.2f ratio %.4f %s: %s off scalar by %g\n",
                     shapes[s].name, bands[b], ratios[r],
                     chunked ? "chunked" : "one batch",
                     kernel_name(((rarch_sinc_resampler_t*)v)->process),
                     worst);
               failures++;
            }
            resampler_sinc_free(c);
            resampler_sinc_free(v);
         }
      }
      if (!odd_taps)
      {
         printf("FAIL no shape reached a tap count off a multiple of 16\n");
         failures++;
      }
   }

   i16_section();

   printf("Sinc dispatch: %u failures\n", failures);
   return failures ? 1 : 0;
}
