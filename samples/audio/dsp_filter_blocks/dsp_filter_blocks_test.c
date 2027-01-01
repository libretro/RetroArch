/* The filters that work in blocks or feed back on themselves. The
 * equalizer and the pitch shifter, however the audio is cut into calls:
 *
 * - the equalizer is the convolution with its impulse response, on each
 *   channel by itself, and gives the same samples for any call sizes;
 * - its int16 path stays within a step of its float path, and leaves a
 *   silent channel silent next to a loud one;
 * - neither allocates once it runs, for calls the audio driver makes;
 * - a call larger than those still works.
 *
 * And those with feedback:
 *
 * - echo and the reverbs give the same samples for any call sizes too;
 * - none is left circling denormals once the sound has stopped.
 *
 * And those with a sweep or a curve: float and int16 come out alike. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned allocs;
static void *count_malloc(size_t n) { allocs++; return malloc(n); }
static void *count_calloc(size_t c, size_t n) { allocs++; return calloc(c, n); }
static void *count_realloc(void *p, size_t n) { allocs++; return realloc(p, n); }
#define malloc  count_malloc
#define calloc  count_calloc
#define realloc count_realloc
#include "eq.c"
#include "wsolapitchtempo.c"
#include "chorus.c"
#include "echo.c"
#include "iir.c"
#include "overdrive.c"
#include "phaser.c"
#include "reverb.c"
#include "reverb_early.c"
#include "tremolo.c"
#include "vibrato.c"
#include "wahwah.c"
#undef malloc
#undef calloc
#undef realloc

#define FRAMES   24000
#define CALL_MAX 1024
#define BIG_CALL 5000

static unsigned failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; \
   printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

static int   cfg_log2;
static float cfg_pitch;

static int cfg_float(void *u, const char *key, float *v, float def)
{
   (void)u;
   *v = strcmp(key, "pitch") ? def : cfg_pitch;
   return 1;
}

static int cfg_int(void *u, const char *key, int *v, int def)
{
   (void)u;
   *v = strcmp(key, "block_size_log2") ? def : cfg_log2;
   return 1;
}

static int cfg_floats(void *u, const char *key, float **v, unsigned *n,
      const float *def, unsigned def_n)
{
   static const float freq[4] = { 60.0f, 400.0f, 3000.0f, 12000.0f };
   static const float gain[4] = { 5.0f, -4.0f, 3.0f, -9.0f };
   (void)u;
   if (strcmp(key, "gains") && strcmp(key, "frequencies"))
   {
      *n = def_n;
      *v = (float*)malloc(def_n * sizeof(*def));
      memcpy(*v, def, def_n * sizeof(*def));
      return 0;
   }
   *n = 4;
   *v = (float*)malloc(sizeof(freq));
   memcpy(*v, strcmp(key, "gains") ? freq : gain, sizeof(freq));
   return 1;
}

static int cfg_string(void *u, const char *key, char **v, const char *def)
{
   (void)u; (void)key;
   *v = (char*)calloc(1, strlen(def) + 1);
   strcpy(*v, def);
   return 1;
}

static void cfg_free(void *p) { free(p); }

static struct dspfilter_config config;
static const struct dspfilter_info info = { 48000.0f };

static float   src_f[FRAMES * 2],   out_f[2][FRAMES * 4];
static int16_t src_i[FRAMES * 2],   out_i[2][FRAMES * 4];

/* call 0 cuts at random up to CALL_MAX. Returns frames out; *made is
 * what was allocated along the way. */
static unsigned run(const struct dspfilter_implementation *impl, void *f,
      int s16, unsigned call, void *dst, unsigned *made)
{
   static float   tmp_f[BIG_CALL * 2];
   static int16_t tmp_i[BIG_CALL * 2];
   unsigned at = 0, got = 0, before = allocs;
   while (at < FRAMES)
   {
      unsigned n = call ? call : 1 + (unsigned)rand() % CALL_MAX;
      if (n > FRAMES - at)
         n = FRAMES - at;
      /* From a copy just as long, so what the filter keeps a pointer to
       * is gone by the next call. */
      if (s16)
      {
         struct dspfilter_input_i16  in;
         struct dspfilter_output_i16 out;
         memcpy(tmp_i, src_i + at * 2, n * 2 * sizeof(int16_t));
         in.samples = tmp_i;
         in.frames  = n;
         impl->process_i16(f, &out, &in);
         memcpy((int16_t*)dst + got * 2, out.samples,
               out.frames * 2 * sizeof(int16_t));
         got       += out.frames;
      }
      else
      {
         struct dspfilter_input  in;
         struct dspfilter_output out;
         memcpy(tmp_f, src_f + at * 2, n * 2 * sizeof(float));
         in.samples = tmp_f;
         in.frames  = n;
         impl->process(f, &out, &in);
         memcpy((float*)dst + got * 2, out.samples,
               out.frames * 2 * sizeof(float));
         got       += out.frames;
      }
      at += n;
   }
   *made = allocs - before;
   return got;
}

static void source(int silent_right)
{
   unsigned i;
   for (i = 0; i < FRAMES; i++)
   {
      src_i[2 * i]     = (int16_t)(15000.0 * sin(i * 0.013)
            + 3000.0 * sin(i * 0.9) + rand() % 500);
      src_i[2 * i + 1] = (int16_t)(silent_right ? 0
            : 9000.0 * sin(i * 0.21) + rand() % 2000);
      src_f[2 * i]     = src_i[2 * i]     / 32768.0f;
      src_f[2 * i + 1] = src_i[2 * i + 1] / 32768.0f;
   }
}

static void equalizer(int size_log2)
{
   static const unsigned calls[] = { 0, 1, 256, 800, CALL_MAX, BIG_CALL };
   const struct dspfilter_implementation *impl =
      eq_dspfilter_get_implementation(0);
   unsigned size = 1u << size_log2;
   unsigned c, i, k, made, got;
   double worst  = 0.0;
   double *h     = (double*)calloc(size, sizeof(*h));
   void *f;

   cfg_log2 = size_log2;

   /* The response, from a click on the left. */
   memset(src_f, 0, sizeof(src_f));
   src_f[0] = 1.0f;
   f        = impl->init(&info, &config, NULL);
   run(impl, f, 0, CALL_MAX, out_f[0], &made);
   impl->free(f);
   for (i = 0; i < size; i++)
      h[i]  = out_f[0][2 * i];

   source(0);
   f   = impl->init(&info, &config, NULL);
   got = run(impl, f, 0, 0, out_f[0], &made);
   CHECK(!made, "eq %u: %u allocations while running", size, made);
   CHECK(got == FRAMES / size * size, "eq %u: %u frames", size, got);
   impl->free(f);
   for (i = 0; i < got; i += 7)
   {
      for (c = 0; c < 2; c++)
      {
         double sum = 0.0;
         for (k = 0; k < size && k <= i; k++)
            sum += h[k] * src_f[2 * (i - k) + c];
         sum = fabs(sum - out_f[0][2 * i + c]);
         if (sum > worst)
            worst = sum;
      }
   }
   CHECK(worst < 4e-6, "eq %u: %g off the convolution", size, worst);

   f = impl->init(&info, &config, NULL);
   run(impl, f, 1, 0, out_i[0], &made);
   CHECK(!made, "eq %u int16: %u allocations while running", size, made);
   impl->free(f);
   worst = 0.0;
   for (i = 0; i < got * 2; i++)
   {
      double d = fabs(out_f[0][i] * 32768.0 - out_i[0][i]);
      if (d > worst)
         worst = d;
   }
   CHECK(worst < 1.0, "eq %u: int16 %g off float", size, worst);

   for (c = 0; c < sizeof(calls) / sizeof(calls[0]); c++)
   {
      f = impl->init(&info, &config, NULL);
      run(impl, f, 0, calls[c], out_f[1], &made);
      CHECK(!memcmp(out_f[0], out_f[1], got * 2 * sizeof(float)),
            "eq %u: calls of %u differ", size, calls[c]);
      run(impl, f, 1, calls[c], out_i[1], &made);
      CHECK(!memcmp(out_i[0], out_i[1], got * 2 * sizeof(int16_t)),
            "eq %u int16: calls of %u differ", size, calls[c]);
      impl->free(f);
   }

   source(1);
   f     = impl->init(&info, &config, NULL);
   run(impl, f, 0, 0, out_f[0], &made);
   run(impl, f, 1, 0, out_i[0], &made);
   impl->free(f);
   worst = 0.0;
   for (i = 0, k = 0; i < got; i++)
   {
      k |= (unsigned)(out_i[0][2 * i + 1] != 0);
      if (fabs(out_f[0][2 * i + 1]) > worst)
         worst = fabs(out_f[0][2 * i + 1]);
   }
   CHECK(!k, "eq %u int16: the silent channel is not silent", size);
   CHECK(worst < 1e-6, "eq %u: %g on the silent channel", size, worst);
   free(h);
}

static void pitch(float semitones)
{
   static const unsigned calls[] = { 0, 1, 800, CALL_MAX, BIG_CALL };
   const struct dspfilter_implementation *impl =
      wsolapitchtempo_dspfilter_get_implementation(0);
   unsigned c, s16, made, got;

   cfg_pitch = semitones;
   source(0);
   for (c = 0; c < sizeof(calls) / sizeof(calls[0]); c++)
   {
      void *f = impl->init(&info, &config, NULL);
      for (s16 = 0; s16 < 2; s16++)
      {
         got = run(impl, f, (int)s16, calls[c],
               s16 ? (void*)out_i[1] : (void*)out_f[1], &made);
         CHECK(got == FRAMES, "pitch %g, calls of %u: %u frames",
               semitones, calls[c], got);
         CHECK(!made || calls[c] > CALL_MAX,
               "pitch %g, calls of %u: %u allocations while running",
               semitones, calls[c], made);
      }
      impl->free(f);
   }
}

static void cuts(const struct dspfilter_implementation *impl)
{
   static const unsigned calls[] = { 0, 1, 63, 800, BIG_CALL };
   unsigned c, made;
   void *f;

   source(0);
   f = impl->init(&info, &config, NULL);
   run(impl, f, 0, CALL_MAX, out_f[0], &made);
   run(impl, f, 1, CALL_MAX, out_i[0], &made);
   impl->free(f);
   for (c = 0; c < sizeof(calls) / sizeof(calls[0]); c++)
   {
      f = impl->init(&info, &config, NULL);
      run(impl, f, 0, calls[c], out_f[1], &made);
      CHECK(!memcmp(out_f[0], out_f[1], FRAMES * 2 * sizeof(float)),
            "%s: calls of %u differ", impl->ident, calls[c]);
      run(impl, f, 1, calls[c], out_i[1], &made);
      CHECK(!memcmp(out_i[0], out_i[1], FRAMES * 2 * sizeof(int16_t)),
            "%s int16: calls of %u differ", impl->ident, calls[c]);
      impl->free(f);
   }
}

/* The float path, whose sines and curves come a cheaper way than from the
 * C library, against the int16 path, whose tables do not. off is in steps
 * of int16. */
static void agree(const struct dspfilter_implementation *impl, double off)
{
   unsigned i, made;
   double worst = 0.0;
   void *f      = impl->init(&info, &config, NULL);
   source(0);
   for (i = 0; i < FRAMES * 2; i++)
   {
      src_i[i] /= 4;
      src_f[i]  = src_i[i] / 32768.0f;
   }
   run(impl, f, 0, 0, out_f[0], &made);
   CHECK(!made, "%s: %u allocations while running", impl->ident, made);
   impl->free(f);
   f = impl->init(&info, &config, NULL);
   run(impl, f, 1, 0, out_i[0], &made);
   impl->free(f);
   for (i = 0; i < FRAMES * 2; i++)
   {
      double d = fabs(out_f[0][i] * 32768.0 - out_i[0][i]);
      worst    = d > worst ? d : worst;
   }
   CHECK(worst < off, "%s: float and int16 are %g apart", impl->ident, worst);
}

static int denormal(float v)
{
   return v != 0.0f && fabs(v) < 1.17549435e-38;
}

static void silence(const struct dspfilter_implementation *impl)
{
   unsigned i, made, found = 0;
   void *f = impl->init(&info, &config, NULL);

   source(0);
   run(impl, f, 0, 800, out_f[0], &made);
   memset(src_f, 0, sizeof(src_f));
   for (i = 0; i < 80; i++)
      run(impl, f, 0, 800, out_f[0], &made);
   for (i = 0; i < FRAMES * 2; i++)
      found += denormal(out_f[0][i]);
   /* The phaser's own cancel out before they are heard. */
   if (impl == phaser_dspfilter_get_implementation(0))
      for (i = 0; i < 24; i++)
         found += denormal(((struct phaser_data*)f)->old[i][0])
            + denormal(((struct phaser_data*)f)->old[i][1]);
   CHECK(!found, "%s: denormals after 40 seconds of silence", impl->ident);
   impl->free(f);
}

int main(void)
{
   config.get_float       = cfg_float;
   config.get_int         = cfg_int;
   config.get_float_array = cfg_floats;
   config.get_string      = cfg_string;
   config.free            = cfg_free;

   equalizer(4);
   equalizer(8);
   equalizer(10);
   pitch(-12.0f);
   pitch(3.25f);
   pitch(12.0f);
   cuts(echo_dspfilter_get_implementation(0));
   cuts(reverb_dspfilter_get_implementation(0));
   cuts(earlyreverb_dspfilter_get_implementation(0));
   cuts(tremolo_dspfilter_get_implementation(0));
   cuts(phaser_dspfilter_get_implementation(0));
   cuts(wahwah_dspfilter_get_implementation(0));
   agree(chorus_dspfilter_get_implementation(0), 1.0);
   agree(overdrive_dspfilter_get_implementation(0), 1.5);
   agree(phaser_dspfilter_get_implementation(0), 1.0);
   agree(tremolo_dspfilter_get_implementation(0), 1.0);
   agree(vibrato_dspfilter_get_implementation(0), 1.0);
   agree(wahwah_dspfilter_get_implementation(0), 1.0);
   silence(echo_dspfilter_get_implementation(0));
   silence(iir_dspfilter_get_implementation(0));
   silence(overdrive_dspfilter_get_implementation(0));
   silence(phaser_dspfilter_get_implementation(0));
   silence(reverb_dspfilter_get_implementation(0));
   silence(earlyreverb_dspfilter_get_implementation(0));
   silence(wahwah_dspfilter_get_implementation(0));

   if (failures)
      return 1;
   puts("PASS");
   return 0;
}
