#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <audio/sinc_resampler.h>
#include <file/config_file_userdata.h>

/* audio_resampler.c's resampler_config points at these. Nothing here
 * passes backend config userdata, so a call is a bug. Visible despite
 * -fwhole-program: audio_resampler.o links against them. */
#define CU_STUB __attribute__((externally_visible))
CU_STUB int config_userdata_get_float(void *u, const char *k, float *v, float d) { abort(); return 0; }
CU_STUB int config_userdata_get_int(void *u, const char *k, int *v, int d) { abort(); return 0; }
CU_STUB int config_userdata_get_float_array(void *u, const char *k, float **v, unsigned *n, const float *d, unsigned c) { abort(); return 0; }
CU_STUB int config_userdata_get_int_array(void *u, const char *k, int **v, unsigned *n, const int *d, unsigned c) { abort(); return 0; }
CU_STUB int config_userdata_get_string(void *u, const char *k, char **v, const char *d) { abort(); return 0; }
CU_STUB void config_userdata_free(void *p) { abort(); }
#ifndef EXTRA_TEST_SIMD
#define EXTRA_TEST_SIMD 0
#endif
static unsigned heap_calls;
static unsigned fail_at;
static struct { void *ptr; size_t size; } allocations[128];
static void *tracked_malloc(size_t size)
{
   unsigned i;
   void *p;
   heap_calls++;
   if (fail_at && (heap_calls == fail_at || size > 1024 * 1024)) return NULL;
   p = malloc(size);
   if (!p) return NULL;
   for (i = 0; i < 128; i++)
      if (!allocations[i].ptr || allocations[i].ptr == p)
      {
         allocations[i].ptr = p;
         allocations[i].size = size;
         return p;
      }
   abort();
   return NULL;
}
/* Retire tracked buffers even when the allocator does not reuse addresses.
 * Keep the linker wrapper visible despite -fwhole-program. */
void __real_free(void *p);
__attribute__((externally_visible)) void __wrap_free(void *p)
{
   unsigned i;
   if (p)
      for (i = 0; i < 128; i++)
         if (allocations[i].ptr == p)
         {
            allocations[i].ptr = NULL;
            allocations[i].size = 0;
            break;
         }
   __real_free(p);
}
static unsigned live_allocations(void)
{
   unsigned i, count = 0;
   for (i = 0; i < 128; i++)
      if (allocations[i].ptr) count++;
   return count;
}
static size_t allocation_size(void *p)
{
   unsigned i;
   for (i = 0; i < 128; i++)
      if (allocations[i].ptr == p) return allocations[i].size;
   return 0;
}
static unsigned realloc_calls;
static void *tracked_realloc(void *ptr, size_t bytes)
{
   realloc_calls++;
   return realloc(ptr, bytes);
}
#define realloc tracked_realloc
#define malloc tracked_malloc
#define AUDIO_DRIVER_PIPE_TEST 1
#include "../../../audio/audio_driver.c"
#include "../binaural/binaural_reference.h"
#undef malloc
#undef realloc

/* Only the resampler factory is stubbed; preparation and processing are real. */
/* As with retro_resampler_realloc_hq() below: the harness supplies the
 * resampler layer rather than linking it, and the lanes here drive sinc. */
bool retro_resampler_int16_new(retro_resampler_int16_t *out,
      const char *short_ident, enum resampler_quality quality,
      double bw_ratio, bool hq_oversampling)
{
   (void)short_ident;
   (void)quality;
   memset(out, 0, sizeof(*out));
   if (!(out->data = sinc_resampler_int16_init_hq(bw_ratio,
               SINC_INT16_QUALITY_NORMAL, hq_oversampling)))
      return false;
   out->process = sinc_resampler_int16_process;
   out->reset   = sinc_resampler_int16_reset;
   out->free    = sinc_resampler_int16_free;
   return true;
}

bool retro_resampler_realloc_hq(void **re, const retro_resampler_t **backend,
      const char *ident, enum resampler_quality quality, double ratio, bool hq)
{
   static retro_resampler_t alternate;
   if (*re && *backend) (*backend)->free(*re);
   *re = NULL;
   *backend = NULL;
   if (ident && strcmp(ident, "fail") == 0) return false;
   *backend = &sinc_resampler;
   if (ident && strcmp(ident, "other") == 0)
   {
      /* A backend that does not offer HQ oversampling, which is what
       * the policy reads now rather than the identity of sinc. */
      alternate = sinc_resampler;
      alternate.caps &= ~RESAMPLER_CAP_HQ_OVERSAMPLE;
      *backend = &alternate;
      hq = false;
   }
   *re = sinc_resampler_init_hq(ratio, quality, EXTRA_TEST_SIMD, hq);
   return *re != NULL;
}

static unsigned failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL %d: %s\n", __LINE__, #x); failures++; } } while (0)
/* Samples that have to be the same to the bit. The first that differ are
 * told, once, with what the processor has: which path was taken goes by
 * that, and the machine that fails is not always one to be tried on. */
static void check_same(const float *got, const float *want, size_t n, int line)
{
   static bool told;
   size_t i;
   for (i = 0; i < n; i++)
      if (memcmp(&got[i], &want[i], sizeof(*got)))
         break;
   if (i == n)
      return;
   failures++;
   if (told)
      printf("FAIL %d: sample %u differs\n", line, (unsigned)i);
   else
      printf("FAIL %d: sample %u of %u is %a, not %a (cpu %08lx)\n", line,
            (unsigned)i, (unsigned)n, (double)got[i], (double)want[i],
            (unsigned long)cpu_features_get());
   told = true;
}
#define CHECK_SAME(got, want) \
   check_same(got, want, sizeof(got) / sizeof((got)[0]), __LINE__)

static bool audio_driver_extra_prepare(audio_driver_state_t *audio_st,
      unsigned channels, uint32_t positions, size_t frames, bool is_float, bool int16_path)
{
   return audio_driver_extra_prepare_input(audio_st, channels, positions,
         frames, is_float, int16_path, false);
}

static void check_lane(int integer)
{
   static audio_driver_state_t st;
   unsigned step, i;
   void *front;
   static float output_f[16384 * 2];
   static int16_t output_i[16384 * 2];
   const size_t counts[] = {32, 512, 1024, 16, 1024};
   memset(&st, 0, sizeof(st));
   st.resampler = &sinc_resampler;
   st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   st.src_ratio_orig = 8.0;
   st.output_samples_buf_length = 16384 * 2 * sizeof(float);
   st.output_samples_int16_length = 16384 * 2 * sizeof(int16_t);
   st.resampler_int16_process = sinc_resampler_int16_process;
   st.resampler_int16_free = sinc_resampler_int16_free;
   front = integer ? sinc_resampler_int16_init(8.0, SINC_INT16_QUALITY_NORMAL)
      : sinc_resampler.init(NULL, 8.0, RESAMPLER_QUALITY_NORMAL, EXTRA_TEST_SIMD);
   if (!front) exit(2);
   for (step = 0; step < 5; step++)
   {
      unsigned before = heap_calls;
      size_t produced;
      CHECK(audio_driver_extra_prepare(&st, 2, 0, counts[step], !integer, integer));
      CHECK(st.extra.cap_out >= 16384);
      if (step >= 3) CHECK(heap_calls == before);
      CHECK(!st.extra.pair_in && !st.extra.pair_in_i);
      CHECK(!st.extra.pair_out && !st.extra.pair_out_i);
      CHECK((st.extra.in_f != NULL) == !integer);
      CHECK((st.extra.in_i != NULL) == integer);
      {
         size_t bytes = counts[step] * 2 * (integer ? sizeof(int16_t) : sizeof(float));
         size_t capacity = allocation_size(integer ? (void*)st.extra.in_i : (void*)st.extra.in_f);
         CHECK(capacity >= bytes);
         if (capacity < bytes) break;
      }
      /* Refuse to exercise unsafe allocations when run against the old code. */
      if (st.extra.cap_out < 16384) break;
      for (i = 0; i < counts[step] * 2; i++)
      {
         if (integer) st.extra.in_i[i] = (int16_t)(i * 53);
         else st.extra.in_f[i] = (float)(i % 256) / 512.0f;
      }
      if (integer)
      {
         struct resampler_data_int16 d;
         d.data_in = st.extra.in_i; d.data_out = output_i;
         d.input_frames = counts[step]; d.ratio = 8.0;
         sinc_resampler_int16_process(front, &d); produced = d.output_frames;
      }
      else
      {
         struct resampler_data d;
         d.data_in = st.extra.in_f; d.data_out = output_f;
         d.input_frames = counts[step]; d.ratio = 8.0;
         sinc_resampler.process(front, &d); produced = d.output_frames;
      }
      before = heap_calls;
      st.extra.pending = true;
      audio_driver_extra_resample(&st, 8.0, counts[step], false);
      CHECK(st.extra.out_frames >= counts[step] * 8);
      CHECK(st.extra.out_frames <= st.extra.cap_out);
      CHECK(heap_calls == before);
      CHECK(st.extra.out_frames == produced);
      if (integer) CHECK(memcmp(st.extra.out_i, output_i, produced * 2 * sizeof(int16_t)) == 0);
      else CHECK(memcmp(st.extra.out_f, output_f, produced * 2 * sizeof(float)) == 0);
   }
   audio_driver_extra_free(&st);
   if (integer) sinc_resampler_int16_free(front);
   else sinc_resampler.free(front);
}

static unsigned reset_calls;
static void count_reset(void *state)
{
   reset_calls++;
   sinc_resampler.reset(state);
}

static void check_bypass(void)
{
   static audio_driver_state_t st;
   static float front_input[256 * 2], front_output[1024 * 2];
   retro_resampler_t backend = sinc_resampler;
   void *front;
   unsigned pass, i, before;
   backend.reset = count_reset;
   memset(&st, 0, sizeof(st));
   st.resampler = &backend;
   st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   st.src_ratio_orig = 1.0;
   st.output_samples_buf_length = sizeof(front_output);
   /* Four extras exercise two independently owned histories. */
   CHECK(audio_driver_extra_prepare(&st, 4, 0, 256, true, false));
   front = sinc_resampler.init(NULL, 1.0, RESAMPLER_QUALITY_NORMAL, EXTRA_TEST_SIMD);
   if (!front) exit(2);
   for (i = 0; i < 256; i++)
   {
      unsigned ch;
      for (ch = 0; ch < 4; ch++)
         st.extra.in_f[4 * i + ch] = (float)((i + ch) % 23) / 32.0f;
   }
   st.extra.pending = true;
   audio_driver_extra_resample(&st, 1.5, 256, false);
   reset_calls = 0;
   before = heap_calls;
   for (pass = 0; pass < 3; pass++)
   {
      st.extra.pending = true;
      audio_driver_extra_resample(&st, 1.0, 256, true);
      CHECK(st.extra.out_frames == 256);
      CHECK(st.extra.read_f == st.extra.in_f);
      CHECK(reset_calls == 2);
   }
   CHECK(heap_calls == before);
   CHECK(audio_driver_extra_prepare(&st, 4, 0, 256, false, false));
   memset(st.extra.in_i, 0, 256 * 4 * sizeof(int16_t));
   before = heap_calls;
   st.extra.pending = true;
   audio_driver_extra_resample(&st, 1.0, 256, true);
   CHECK(st.extra.read_int16 && st.extra.read_i == st.extra.in_i);
   CHECK(!st.extra.res_int16 && reset_calls == 2);
   memset(front_input, 0, sizeof(front_input));
   for (pass = 0; pass < 2; pass++)
   {
      struct resampler_data d;
      d.data_in = front_input; d.data_out = front_output;
      d.input_frames = 256; d.ratio = 1.5;
      sinc_resampler.process(front, &d);
      st.extra.pending = true;
      audio_driver_extra_resample(&st, 1.5, 256, false);
      CHECK(!st.extra.read_int16 && st.extra.read_f == st.extra.out_f);
      CHECK(st.extra.out_frames == d.output_frames);
      for (i = 0; i < d.output_frames * 4; i++)
         CHECK(st.extra.out_f[i] == front_output[(i / 4) * 2 + (i % 2)]);
      CHECK(reset_calls == 2);
   }
   CHECK(heap_calls == before);
   audio_driver_extra_free(&st);
   sinc_resampler.free(front);
}

static void check_direct_bypass(void)
{
   static audio_driver_state_t st;
   static float expected_f[32 * 5];
   static int16_t expected_i[32 * 5];
   unsigned ch, integer, source_float, i, pass;
   const size_t counts[] = {0, 1, 17, 32, 40};
   const uint32_t special[] = {0x00000000u, 0x80000000u, 0x7f800000u,
      0xff800000u, 0x7fc12345u, 0x37800000u, 0xb7800000u};
   for (ch = 1; ch <= 5; ch++)
      for (integer = 0; integer < 2; integer++)
         for (source_float = 0; source_float < 2; source_float++)
         {
            memset(&st, 0, sizeof(st));
            st.resampler = &sinc_resampler;
            st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
            st.src_ratio_orig = 1;
            st.resampler_int16_free = sinc_resampler_int16_free;
            CHECK(audio_driver_extra_prepare(&st, ch, 0, 32, source_float != 0, integer != 0));
            /* Also cover bypass with no front resampler, as in bitstreaming. */
            st.resampler = NULL;
            st.extra.cap_out = 19;
            for (i = 0; i < 32 * ch; i++)
            {
               if (!source_float) st.extra.in_i[i] = (int16_t)((int)(i * 977) - 32768);
               else st.extra.in_f[i] = ((int)(i % 13) - 6) / 4.0f;
            }
            for (i = 0; source_float && i < sizeof(special) / sizeof(special[0]); i++)
               memcpy(st.extra.in_f + i, special + i, sizeof(float));
            for (pass = 0; pass < sizeof(counts) / sizeof(counts[0]); pass++)
            {
               size_t cap = pass == 4 ? 37 : 19;
               size_t n = counts[pass] < cap ? counts[pass] : cap;
               unsigned before = heap_calls;
               if (n > 32) n = 32;
               st.extra.cap_out = cap;
               if (ch != 2)
               {
                  if (st.extra.pair_in) memset(st.extra.pair_in, 0x5a, 32 * 2 * sizeof(float));
                  if (st.extra.pair_in_i) memset(st.extra.pair_in_i, 0x5a, 32 * 2 * sizeof(int16_t));
                  if (st.extra.pair_out) memset(st.extra.pair_out, 0x5a, 32 * 2 * sizeof(float));
                  if (st.extra.pair_out_i) memset(st.extra.pair_out_i, 0x5a, 32 * 2 * sizeof(int16_t));
               }
               if (!integer) memset(st.extra.out_f, 0x5a, 32 * ch * sizeof(float));
               memset(st.extra.out_i, 0x5a, 32 * ch * sizeof(int16_t));
               if (source_float)
               {
                  memcpy(expected_f, st.extra.in_f, n * ch * sizeof(float));
                  convert_float_to_s16(expected_i, st.extra.in_f, n * ch);
               }
               else
               {
                  memcpy(expected_i, st.extra.in_i, n * ch * sizeof(int16_t));
                  convert_s16_to_float(expected_f, st.extra.in_i, n * ch, 1.0f);
               }
               st.extra.pending = true;
               audio_driver_extra_resample(&st, 1, counts[pass], true);
               CHECK(!st.extra.pending && st.extra.out_frames == n);
               CHECK(heap_calls == before);
               CHECK(st.extra.res_int16 == (integer != 0));
               CHECK(st.extra.read_int16 == (integer || !source_float));
               if (integer || !source_float)
                  CHECK(!memcmp(st.extra.read_i, expected_i, n * ch * sizeof(int16_t)));
               else
                  CHECK(!memcmp(st.extra.read_f, expected_f, n * ch * sizeof(float)));
               if (!source_float)
                  CHECK(st.extra.read_i == st.extra.in_i);
               else if (!integer)
                  CHECK(st.extra.read_f == st.extra.in_f);
               if (ch != 2)
               {
                  for (i = 0; !integer && i < 32 * 2 * sizeof(float); i++)
                  {
                     if (st.extra.pair_in) CHECK(((unsigned char*)st.extra.pair_in)[i] == 0x5a);
                     if (ch > 2) CHECK(((unsigned char*)st.extra.pair_out)[i] == 0x5a);
                  }
                  for (i = 0; integer && i < 32 * 2 * sizeof(int16_t); i++)
                  {
                     CHECK(((unsigned char*)st.extra.pair_in_i)[i] == 0x5a);
                     if (ch > 2) CHECK(((unsigned char*)st.extra.pair_out_i)[i] == 0x5a);
                  }
               }
               else
               {
                  CHECK(!st.extra.pair_in && !st.extra.pair_out);
                  CHECK(!st.extra.pair_in_i && !st.extra.pair_out_i);
               }
               for (i = 0; !integer && i < 32 * ch * sizeof(float); i++)
                  CHECK(((unsigned char*)st.extra.out_f)[i] == 0x5a);
               for (i = (integer != source_float || !integer) ? 0 : (unsigned)(n * ch * sizeof(int16_t)); i < 32 * ch * sizeof(int16_t); i++)
                  CHECK(((unsigned char*)st.extra.out_i)[i] == 0x5a);
            }
            st.resampler = &sinc_resampler;
            audio_driver_extra_free(&st);
         }
}

static void check_direct_pair(void)
{
   static audio_driver_state_t st;
   static float expected_f[512 * 2];
   static int16_t expected_i[512 * 2];
   static float reference_f[127 * 2];
   static int16_t reference_i[127 * 2];
   unsigned integer, source_float, pass, i;
   const double ratios[] = {2.0, 1.999, 2.001, 1.0, 2.0};
   const size_t counts[] = {0, 1, 127, 128, 127};
   for (integer = 0; integer < 2; integer++)
      for (source_float = 0; source_float < 2; source_float++)
      {
         void *reference;
         memset(&st, 0, sizeof(st));
         st.resampler = &sinc_resampler;
         st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
         st.src_ratio_orig = 2;
         st.resampler_int16_free = sinc_resampler_int16_free;
         st.resampler_int16_process = sinc_resampler_int16_process;
         CHECK(audio_driver_extra_prepare(&st, 2, 0, 127, source_float != 0, integer != 0));
         reference = integer ? sinc_resampler_int16_init(2, SINC_INT16_QUALITY_NORMAL)
            : sinc_resampler.init(NULL, 2, RESAMPLER_QUALITY_NORMAL, EXTRA_TEST_SIMD);
         if (!reference) exit(2);
         for (pass = 0; pass < sizeof(ratios) / sizeof(ratios[0]); pass++)
         {
            size_t produced;
            size_t frames = counts[pass] > 127 ? 127 : counts[pass];
            unsigned before = heap_calls;
            for (i = 0; i < 127 * 2; i++)
            {
               if (!source_float) st.extra.in_i[i] = (int16_t)((int)(i % 53) * 977 - 25000);
               else st.extra.in_f[i] = ((int)(i % 37) - 18) / 16.0f;
            }
            if (integer)
            {
               struct resampler_data_int16 d;
               if (source_float) convert_float_to_s16(reference_i, st.extra.in_f, frames * 2);
               else memcpy(reference_i, st.extra.in_i, frames * 2 * sizeof(int16_t));
               d.data_in = reference_i; d.data_out = expected_i;
               d.input_frames = frames; d.output_frames = 0; d.ratio = ratios[pass];
               sinc_resampler_int16_process(reference, &d);
               produced = d.output_frames;
            }
            else
            {
               struct resampler_data d;
               if (!source_float) convert_s16_to_float(reference_f, st.extra.in_i, frames * 2, 1.0f);
               else memcpy(reference_f, st.extra.in_f, frames * 2 * sizeof(float));
               d.data_in = reference_f; d.data_out = expected_f;
               d.input_frames = frames; d.output_frames = 0; d.ratio = ratios[pass];
               sinc_resampler.process(reference, &d);
               produced = d.output_frames;
            }
            st.extra.pending = true;
            audio_driver_extra_resample(&st, ratios[pass], counts[pass], false);
            CHECK(!st.extra.pending && st.extra.out_frames == produced);
            CHECK(heap_calls == before);
            CHECK(!st.extra.pair_in && !st.extra.pair_out);
            CHECK(!st.extra.pair_in_i && !st.extra.pair_out_i);
            if (integer) CHECK(memcmp(expected_i, st.extra.out_i, produced * 2 * sizeof(int16_t)) == 0);
            else CHECK(memcmp(expected_f, st.extra.out_f, produced * 2 * sizeof(float)) == 0);
         }
         if (integer) sinc_resampler_int16_free(reference);
         else sinc_resampler.free(reference);
         audio_driver_extra_free(&st);
      }
}

static void check_sparse_packing(void)
{
   uint8_t src[11 * 17 * sizeof(float)], slots[9];
   uint8_t actual[8 * 17 * sizeof(float) + 2], expected[sizeof(actual)];
   unsigned mask, bit, i, n, sample;
   for (i = 0; i < sizeof(src); i++)
      src[i] = (uint8_t)(i * 73);
   for (mask = 0; mask < 512; mask++)
   {
      unsigned ch = 0;
      for (bit = 0; bit < 9; bit++)
         if (mask & (1u << bit))
            slots[ch++] = (uint8_t)(bit + 2);
      if (ch < 3 || ch > 8)
         continue;
      for (sample = sizeof(int16_t); sample <= sizeof(float); sample *= 2)
         for (n = 0; n <= 17; n++)
         {
            const uint8_t *in = src + sizeof(src) - n * 11 * sample;
            memset(actual, 0xa5, sizeof(actual));
            memset(expected, 0xa5, sizeof(expected));
            for (i = 0; i < n * ch; i++)
               memcpy(expected + 1 + i * sample,
                     in + (i / ch * 11 + slots[i % ch]) * sample, sample);
            if (sample == sizeof(float))
               audio_pack_sparse(actual + 1, in, n, 11 * sample, sizeof(float), ch, slots);
            else
               audio_pack_sparse(actual + 1, in, n, 11 * sample, sizeof(int16_t), ch, slots);
            CHECK(!memcmp(actual, expected, sizeof(actual)));
         }
   }
}

static void check_sparse_bypass(void)
{
   static audio_driver_state_t st;
   struct audio_record_source span;
   float data[3 * AUDIO_PIPE_CANON_CHANNELS];
   const unsigned slots[] = {2, 4, 5, 9, 10};
   unsigned i;
   st.resampler = &sinc_resampler;
   st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   st.src_ratio_orig = 2;
   for (i = 0; i < 3 * AUDIO_PIPE_CANON_CHANNELS; i++)
      data[i] = (float)i;
   CHECK(audio_driver_render_extras(&st, &span, data, 3, 3,
         AUDIO_PIPE_CANON_CHANNELS, 0x637u, true, false));
   CHECK(st.extra.render_source == &span);
   CHECK(!st.extra.in_f && st.extra.out_f);
   {
      unsigned before = heap_calls;
      audio_driver_extra_resample(&st, 1.25, 3, false);
      audio_driver_render_extras_done(&st);
      CHECK(audio_driver_render_extras(&st, &span, data, 3, 3,
            AUDIO_PIPE_CANON_CHANNELS, 0x637u, true, false));
      CHECK(heap_calls == before);
   }
   audio_driver_extra_resample(&st, 1, 3, true);
   CHECK(!span.borrow_extras && st.extra.out_frames == 3);
   CHECK(st.extra.read_f == st.extra.out_f);
   for (i = 0; i < 15; i++)
      CHECK(st.extra.read_f[i] == data[i / 5 * AUDIO_PIPE_CANON_CHANNELS + slots[i % 5]]);
   audio_driver_render_extras_done(&st);
   CHECK(!st.extra.render_source);
   audio_driver_extra_free(&st);
}

static void check_wide_bypass(void)
{
   static const unsigned layouts[] = { AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   static audio_driver_state_t st;
   int16_t pcm[33 * AUDIO_PIPE_CANON_CHANNELS];
   float samples[33 * AUDIO_PIPE_CANON_CHANNELS];
   unsigned i, layout, mode;
   for (i = 0; i < ARRAY_SIZE(pcm); i++)
   {
      pcm[i] = (int16_t)(i * 331);
      samples[i] = pcm[i] / 32768.0f;
   }
   for (layout = 0; layout < ARRAY_SIZE(layouts); layout++)
      for (mode = 0; mode < 4; mode++)
      {
         struct audio_record_source span;
         bool packed = (mode & 1) != 0;
         bool floating = mode >= 2;
         unsigned ch = audio_layout_channels(layouts[layout]) - 2;
         unsigned width = packed ? ch + 2 : AUDIO_PIPE_CANON_CHANNELS;
         const void *input = floating ? (const void*)samples : (const void*)pcm;
         memset(&st, 0, sizeof(st));
         st.resampler = &sinc_resampler;
         st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
         st.src_ratio_orig = 2;
         CHECK(audio_driver_render_extras(&st, &span, input, 33, 33,
               width, layouts[layout], floating, packed));
         audio_driver_extra_resample(&st, 1, 33, true);
         CHECK(!span.borrow_extras && st.extra.out_frames == 33);
         CHECK(st.extra.read_int16 == !floating);
         for (i = 0; i < 33 * ch; i++)
         {
            unsigned c = i % ch;
            unsigned pos = i / ch * width + 2 + c;
            if (!packed && layout && c >= ch - 2)
               pos = i / ch * width + 9 + c - (ch - 2);
            if (floating) CHECK(st.extra.read_f[i] == samples[pos]);
            else CHECK(st.extra.read_i[i] == pcm[pos]);
         }
         audio_driver_render_extras_done(&st);
         audio_driver_extra_free(&st);
      }
}

static void check_small_bypass(void)
{
   static audio_driver_state_t st;
   static const unsigned slots[][2] = {{10, 0}, {9, 10}, {2, 10}, {4, 5}};
   int16_t pcm[259 * AUDIO_PIPE_CANON_CHANNELS];
   float samples[259 * AUDIO_PIPE_CANON_CHANNELS];
   unsigned i, layout, floating;
   for (i = 0; i < ARRAY_SIZE(pcm); i++)
   {
      pcm[i] = (int16_t)(i * 997);
      samples[i] = pcm[i] / 32768.0f;
   }
   for (layout = 0; layout < ARRAY_SIZE(slots); layout++)
      for (floating = 0; floating < 2; floating++)
      {
         struct audio_record_source span;
         unsigned ch = slots[layout][1] ? 2 : 1;
         unsigned mask = AUDIO_LAYOUT_STEREO | (1u << slots[layout][0])
               | (1u << slots[layout][1]);
         const void *input = floating ? (const void*)samples : (const void*)pcm;
         memset(&st, 0, sizeof(st));
         st.resampler = &sinc_resampler;
         st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
         st.src_ratio_orig = 2;
         CHECK(audio_driver_render_extras(&st, &span, input, 259, 259,
               AUDIO_PIPE_CANON_CHANNELS, mask, floating, false));
         audio_driver_extra_resample(&st, 1, 259, true);
         CHECK(!span.borrow_extras && st.extra.out_frames == 259);
         CHECK(st.extra.read_int16 == !floating);
         for (i = 0; i < 259 * ch; i++)
         {
            unsigned pos = i / ch * AUDIO_PIPE_CANON_CHANNELS + slots[layout][i % ch];
            if (floating) CHECK(st.extra.read_f[i] == samples[pos]);
            else CHECK(st.extra.read_i[i] == pcm[pos]);
         }
         audio_driver_render_extras_done(&st);
         audio_driver_extra_free(&st);
      }
}

static void check_sparse_pcm_storage(void)
{
   static audio_driver_state_t st;
   int16_t data[17 * AUDIO_PIPE_CANON_CHANNELS];
   float samples[17 * AUDIO_PIPE_CANON_CHANNELS], reference[2 * 64];
   size_t produced = 0;
   unsigned i, mode;
   for (i = 0; i < ARRAY_SIZE(data); i++)
   {
      data[i] = (int16_t)(i * 331 - 30000);
      samples[i] = data[i] / 32768.0f;
   }
   for (mode = 0; mode < 4; mode++)
   {
      struct audio_record_source span;
      bool floating = mode >= 2;
      bool float_device = (mode & 1) != 0;
      const void *input = floating ? (const void*)samples : (const void*)data;
      unsigned before;
      memset(&st, 0, sizeof(st));
      st.resampler = &sinc_resampler;
      st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
      st.src_ratio_orig = 2;
      if (float_device)
         AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      CHECK(audio_driver_render_extras(&st, &span, input, 17, 17,
            AUDIO_PIPE_CANON_CHANNELS, 0x407u, floating, false));
      CHECK(!st.extra.res_int16 && (st.extra.in_f != NULL) == float_device);
      CHECK(!st.extra.in_i);
      before = heap_calls;
      audio_driver_extra_resample(&st, 1.25, 17, false);
      if (!mode)
      {
         produced = st.extra.out_frames;
         if (!produced || produced > 64) exit(2);
         memcpy(reference, st.extra.read_f, produced * 2 * sizeof(float));
      }
      CHECK(st.extra.out_frames == produced);
      CHECK(!memcmp(reference, st.extra.read_f, produced * 2 * sizeof(float)));
      audio_driver_render_extras_done(&st);
      CHECK(audio_driver_render_extras(&st, &span, input, 17, 17,
            AUDIO_PIPE_CANON_CHANNELS, 0x407u, floating, false));
      audio_driver_extra_resample(&st, 1, 17, true);
      CHECK(!span.borrow_extras && st.extra.read_int16 == !floating);
      if (!floating)
         CHECK(st.extra.read_i == (float_device ? (int16_t*)st.extra.out_f : st.extra.out_i));
      else
         CHECK(st.extra.read_f == (float_device ? st.extra.in_f : st.extra.out_f));
      for (i = 0; i < 17; i++)
      {
         unsigned pos = i * AUDIO_PIPE_CANON_CHANNELS;
         if (floating)
         {
            CHECK(st.extra.read_f[2 * i] == samples[pos + 2]);
            CHECK(st.extra.read_f[2 * i + 1] == samples[pos + 10]);
         }
         else
         {
            CHECK(st.extra.read_i[2 * i] == data[pos + 2]);
            CHECK(st.extra.read_i[2 * i + 1] == data[pos + 10]);
         }
      }
      CHECK(heap_calls == before);
      audio_driver_render_extras_done(&st);
      audio_driver_extra_free(&st);
   }
}

static void check_pcm_bypass_storage(void)
{
   static audio_driver_state_t st;
   int16_t data[8 * 17];
   unsigned i, mode;
   for (i = 0; i < 8 * 17; i++)
      data[i] = (int16_t)(i - 64);
   for (mode = 0; mode < 3; mode++)
   {
      struct audio_record_source core = {0};
      unsigned before;
      memset(&st, 0, sizeof(st));
      st.resampler = &sinc_resampler;
      st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
      st.resampler_int16_free = sinc_resampler_int16_free;
      st.resampler_int16_process = sinc_resampler_int16_process;
      st.src_ratio_orig = 2;
      if (mode == 2)
         AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      core.data = data;
      core.channels = 8;
      core.frames = 17;
      core.layout = AUDIO_LAYOUT_7POINT1;
      st.record_source = &core;
      CHECK(audio_driver_extra_prepare_input(&st, 6, core.layout & ~AUDIO_LAYOUT_STEREO,
            17, false, mode == 0, true));
      CHECK(!st.extra.in_i);
      CHECK((st.extra.out_i != NULL) == (mode != 2));
      before = heap_calls;
      st.extra.pending = true;
      audio_driver_extra_resample(&st, 1.25, 17, false);
      st.extra.pending = true;
      audio_driver_extra_resample(&st, 1, 17, true);
      CHECK(!core.borrow_extras && st.extra.read_int16 && st.extra.out_frames == 17);
      CHECK(st.extra.read_i == (mode == 2 ? (int16_t*)st.extra.out_f : st.extra.out_i));
      for (i = 0; i < 17 * 6; i++)
         CHECK(st.extra.read_i[i] == data[i / 6 * 8 + 2 + i % 6]);
      if (mode == 2)
      {
         int16_t silence[8 * 17] = {0};
         core.data = silence;
         st.extra.pending = true;
         audio_driver_extra_resample(&st, 1.25, 17, false);
         CHECK(!st.extra.read_int16 && st.extra.read_f == st.extra.out_f);
         CHECK(st.extra.out_frames > 0);
         for (i = 0; i < st.extra.out_frames * 6; i++)
            CHECK(st.extra.read_f[i] == 0.0f);
      }
      CHECK(heap_calls == before);
      audio_driver_extra_free(&st);
   }
}

static void check_multichannel_alignment(bool hq)
{
   static float core_f[127 * AUDIO_PIPE_CANON_CHANNELS];
   static int16_t core_i[127 * AUDIO_PIPE_CANON_CHANNELS];
   struct audio_record_source core = {0};
   static audio_driver_state_t st;
   static float source_f[8][127], expected_f[8][512];
   static int16_t source_i[8][127], expected_i[8][512];
   static float pair_f[127 * 2], output_f[512 * 2];
   static int16_t pair_i[127 * 2], output_i[512 * 2];
   const size_t counts[] = {0, 1, 31, 127, 128, 63, 17, 127, 8, 4, 9, 6};
   const double ratios[] = {2, 2, 1.999, 2.001, 0.5, 1, 4, 1.25, 1, 2, 1, 2};
   unsigned ch, lane, source_float, pass, c, i, pair;
   for (ch = 1; ch <= 8; ch++)
      for (lane = 0; lane < 2; lane++)
         for (source_float = 0; source_float < 2; source_float++)
         {
            void *reference[4];
            unsigned pairs = (ch + 1) / 2;
            memset(&st, 0, sizeof(st));
            st.resampler = &sinc_resampler;
            st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
            st.src_ratio_orig = 2;
            st.resampler_int16_free = sinc_resampler_int16_free;
            st.resampler_int16_process = sinc_resampler_int16_process;
            CHECK(audio_driver_resampler_realloc(&st, hq));
            CHECK(st.resampler_hq == hq);
            CHECK(audio_driver_extra_prepare(&st, ch, 0, 127, source_float, lane));
            if (!source_float && !lane && ch != 2)
               CHECK(!st.extra.in_f && st.extra.in_i && !st.extra.pair_in && st.extra.out_i);
            for (pair = 0; pair < pairs; pair++)
            {
               reference[pair] = lane
                  ? sinc_resampler_int16_init_hq(2, SINC_INT16_QUALITY_NORMAL, hq)
                  : sinc_resampler_init_hq(2, RESAMPLER_QUALITY_NORMAL, EXTRA_TEST_SIMD, hq);
               if (!reference[pair]) exit(2);
            }
            for (pass = 0; pass < sizeof(counts) / sizeof(counts[0]); pass++)
            {
               size_t frames = counts[pass] > 127 ? 127 : counts[pass];
               size_t produced = 0, bytes, tail;
               unsigned before = heap_calls;
               static const uint8_t sparse_slots[] = {2, 4, 5, 9, 10};
               static const uint8_t sparse_pair[] = {2, 10};
               const uint8_t *map = ch == 2 ? sparse_pair : sparse_slots;
               bool sparse = (ch == 5 && (pass == 3 || pass == 7)) ||
                     (ch == 2 && pass == 7);
               bool canonical = sparse ||
                     ((ch == 2 || ch == 4 || ch == 6) && (pass == 3 || pass == 7));
               core.slots[0] = 0;
               if (sparse)
                  memcpy(core.slots, map, ch);
               core.layout = sparse ? (ch == 2 ? 0x407u : 0x637u) :
                     ch == 2 ? AUDIO_LAYOUT_QUAD :
                     ch == 4 ? AUDIO_LAYOUT_5POINT1_SURROUND : AUDIO_LAYOUT_7POINT1;
               core.channels = canonical ? AUDIO_PIPE_CANON_CHANNELS : ch + 2;
               st.extra.render_source = canonical ? &core : NULL;
               core.frames = frames;
               core.floating = source_float;
               core.data = source_float ? (const void*)core_f : (const void*)core_i;
               st.record_source = !canonical && (pass & 1) ? &core : NULL;
               if (st.extra.in_f) memset(st.extra.in_f, 0x5a, 127 * ch * sizeof(float));
               if (st.extra.in_i) memset(st.extra.in_i, 0x5a, 127 * ch * sizeof(int16_t));
               for (c = 0; c < ch; c++)
                  for (i = 0; i < 127; i++)
                  {
                     int value = (int)((i * 997 + c * 7919 + pass * 3571) % 65536) - 32768;
                     source_i[c][i] = (int16_t)value;
                     source_f[c][i] = value / 24576.0f;
                     if (st.record_source || canonical)
                     {
                        unsigned slot = c + 2;
                        if (sparse)
                           slot = map[c];
                        else if (canonical && c >= ch - 2)
                           slot = ch == 2 ? 4 + c : 9 + c - (ch - 2);
                        core_f[i * core.channels + slot] = source_f[c][i];
                        core_i[i * core.channels + slot] = source_i[c][i];
                     }
                     else if (source_float) st.extra.in_f[i * ch + c] = source_f[c][i];
                     else st.extra.in_i[i * ch + c] = source_i[c][i];
                  }
               /* Separate planar sources keep the oracle independent of
                * any conversion or staging performed by the frontend. */
               for (pair = 0; pair < pairs; pair++)
               {
                  size_t n;
                  unsigned left = pair * 2;
                  unsigned right = left + 1 < ch ? left + 1 : left;
                  for (i = 0; i < frames; i++)
                  {
                     pair_f[2 * i] = source_f[left][i];
                     pair_f[2 * i + 1] = source_f[right][i];
                     pair_i[2 * i] = source_i[left][i];
                     pair_i[2 * i + 1] = source_i[right][i];
                  }
                  if (lane)
                  {
                     struct resampler_data_int16 d;
                     if (source_float) convert_float_to_s16(pair_i, pair_f, frames * 2);
                     d.data_in = pair_i; d.data_out = output_i;
                     d.input_frames = frames; d.output_frames = 0; d.ratio = ratios[pass];
                     sinc_resampler_int16_process(reference[pair], &d);
                     n = d.output_frames;
                  }
                  else
                  {
                     struct resampler_data d;
                     if (!source_float) convert_s16_to_float(pair_f, pair_i, frames * 2, 1.0f);
                     d.data_in = pair_f; d.data_out = output_f;
                     d.input_frames = frames; d.output_frames = 0; d.ratio = ratios[pass];
                     sinc_resampler.process(reference[pair], &d);
                     n = d.output_frames;
                  }
                  CHECK(n <= 512);
                  if (n > 512) exit(2);
                  if (pair) CHECK(n == produced);
                  produced = n;
                  for (i = 0; i < n; i++)
                  {
                     expected_f[left][i] = output_f[2 * i];
                     expected_i[left][i] = output_i[2 * i];
                     if (right != left)
                     {
                        expected_f[right][i] = output_f[2 * i + 1];
                        expected_i[right][i] = output_i[2 * i + 1];
                     }
                  }
               }
               bytes = st.extra.cap_out * (ch == 1 ? 2 : ch) * (lane ? sizeof(int16_t) : sizeof(float));
               memset(lane ? (void*)st.extra.out_i : (void*)st.extra.out_f, 0xa5, bytes);
               st.extra.pending = true;
               audio_driver_extra_resample(&st, ratios[pass], counts[pass], false);
               if ((st.record_source || sparse) && ch == 2 && !source_float)
                  for (i = 0; i < frames * 2; i++)
                  {
                     int16_t pcm = source_i[i % 2][i / 2];
                     if (lane)
                        CHECK(st.extra.in_i[i] == pcm);
                     else
                        CHECK(st.extra.in_f[i] == pcm / 32768.0f);
                  }
               if ((st.record_source || sparse) && !(lane && source_float) &&
                     (ch != 2 || (!lane && !source_float)))
               {
                  const unsigned char *unused = source_float
                        ? (const unsigned char*)st.extra.in_f : (const unsigned char*)st.extra.in_i;
                  for (i = 0; i < frames * ch * (source_float ? sizeof(float) : sizeof(int16_t)); i++)
                     CHECK(unused[i] == 0x5a);
               }
               st.record_source = NULL;
               st.extra.render_source = NULL;
               CHECK(!st.extra.pending && st.extra.out_frames == produced);
               CHECK(heap_calls == before);
               for (c = 0; c < ch; c++)
                  for (i = 0; i < produced; i++)
                  {
                     if (lane) CHECK(st.extra.out_i[i * ch + c] == expected_i[c][i]);
                     else CHECK(memcmp(&st.extra.out_f[i * ch + c], &expected_f[c][i], sizeof(float)) == 0);
                  }
               for (tail = produced * (ch == 1 ? 2 : ch) * (lane ? sizeof(int16_t) : sizeof(float)); tail < bytes; tail++)
                  CHECK(((unsigned char*)(lane ? (void*)st.extra.out_i : (void*)st.extra.out_f))[tail] == 0xa5);
            }
            for (pair = 0; pair < pairs; pair++)
            {
               if (lane) sinc_resampler_int16_free(reference[pair]);
               else sinc_resampler.free(reference[pair]);
            }
            audio_driver_extra_free(&st);
            st.resampler->free(st.resampler_data);
         }
}

static void check_pair_input_after_output_growth(void)
{
   static audio_driver_state_t st;
   unsigned before;
   st.resampler = &sinc_resampler;
   st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   st.src_ratio_orig = 1;
   CHECK(audio_driver_extra_prepare(&st, 1, 0, 65, true, false));
   CHECK(!st.extra.pair_in && st.extra.out_i);
   AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
   st.output_samples_buf_length = (st.extra.cap_out + 1) * 2 * sizeof(float);
   CHECK(audio_driver_extra_prepare(&st, 1, 0, 7, true, false));
   CHECK(!st.extra.out_i && st.extra.pair_in);
   CHECK(allocation_size(st.extra.pair_in) == 65 * 2 * sizeof(float));
   before = heap_calls;
   CHECK(audio_driver_extra_prepare(&st, 1, 0, 65, true, false));
   memset(st.extra.in_f, 0, 65 * sizeof(float));
   st.extra.pending = true;
   audio_driver_extra_resample(&st, 1.25, 65, false);
   CHECK(st.extra.out_frames && heap_calls == before);
   audio_driver_extra_free(&st);
}

static void check_scratch_lifecycle(void)
{
   static audio_driver_state_t st;
   const unsigned layouts[] = {2, 4, 2, 1, 2, 5, 2};
   unsigned mode, step, slot, i, ch, pass;
   for (mode = 0; mode < 4; mode++)
   {
      bool integer = (mode & 1) != 0;
      bool floating = (mode & 2) != 0;
      unsigned outputs = integer || floating ? 1 : 2;
      memset(&st, 0, sizeof(st));
      if (floating)
         AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      st.resampler = &sinc_resampler;
      st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
      st.src_ratio_orig = 1;
      st.resampler_int16_free = sinc_resampler_int16_free;
      st.resampler_int16_process = sinc_resampler_int16_process;
      for (step = 0; step < sizeof(layouts) / sizeof(layouts[0]); step++)
      {
         unsigned ch = layouts[step];
         unsigned before = heap_calls;
         CHECK(audio_driver_extra_prepare(&st, ch, step, 32, !integer, integer));
         CHECK(heap_calls - before == 1 + (ch > 2) + (ch != 2 && (integer || floating)) + outputs);
         CHECK((st.extra.out_f != NULL) == !integer);
         CHECK((st.extra.out_i != NULL) == (integer || !floating));
         CHECK((st.extra.pair_in != NULL) == (ch != 2 && !integer && floating));
         CHECK((st.extra.pair_out != NULL) == (ch > 2 && !integer));
         CHECK((st.extra.pair_in_i != NULL) == (ch != 2 && integer));
         CHECK((st.extra.pair_out_i != NULL) == (ch > 2 && integer));
         if (st.extra.in_f) memset(st.extra.in_f, 0, 32 * ch * sizeof(float));
         if (st.extra.in_i) memset(st.extra.in_i, 0, 32 * ch * sizeof(int16_t));
         st.extra.pending = true;
         audio_driver_extra_resample(&st, 1.25, 32, false);
         CHECK(!st.extra.pending && st.extra.out_frames <= st.extra.cap_out);
         for (i = 0; i < st.extra.out_frames * ch; i++)
         {
            if (integer) CHECK(st.extra.out_i[i] == 0);
            else CHECK(st.extra.out_f[i] == 0.0f);
         }
         before = heap_calls;
         CHECK(audio_driver_extra_prepare(&st, ch, step, 32, !integer, integer));
         CHECK(heap_calls == before);
         /* A smaller batch in the other source format needs a full-capacity
          * conversion buffer. Switching back must reuse the same history. */
         {
            void *history = st.extra.res[0];
            CHECK(audio_driver_extra_prepare(&st, ch, step, 7, integer, integer));
            CHECK(heap_calls == before + 1);
            CHECK(allocation_size(st.extra.in_f) == 32 * ch * sizeof(float));
            CHECK(allocation_size(st.extra.in_i) == 32 * ch * sizeof(int16_t));
            CHECK(audio_driver_extra_prepare(&st, ch, step, 32, !integer, integer));
            CHECK(heap_calls == before + 1 && st.extra.res[0] == history);
         }
         /* Rebuild on a native-lane switch, then grow in that lane. */
         for (pass = 0; pass < 4; pass++)
         {
            bool lane = pass < 2 ? !integer : integer;
            size_t frames = (pass & 1) ? 65 : 33;
            before = heap_calls;
            CHECK(audio_driver_extra_prepare(&st, ch, step, frames, !lane, lane));
            CHECK(heap_calls - before == 1u + (ch > 2) + (ch != 2 && (lane || floating))
                  + (lane || floating ? 1 : 2));
            CHECK((st.extra.out_f != NULL) == !lane);
            CHECK((st.extra.out_i != NULL) == (lane || !floating));
            CHECK((st.extra.pair_in != NULL) == (ch != 2 && !lane && floating));
            CHECK((st.extra.pair_out != NULL) == (ch > 2 && !lane));
            CHECK((st.extra.pair_in_i != NULL) == (ch != 2 && lane));
            CHECK((st.extra.pair_out_i != NULL) == (ch > 2 && lane));
            if (ch != 2)
            {
               size_t sample = lane ? sizeof(int16_t) : sizeof(float);
               if (lane || floating)
                  CHECK(allocation_size(lane ? (void*)st.extra.pair_in_i
                           : (void*)st.extra.pair_in) == frames * 2 * sample);
               else
                  CHECK(allocation_size(st.extra.out_i) >= frames * 2 * sample);
               if (ch == 1)
                  CHECK(allocation_size(lane ? (void*)st.extra.out_i
                           : (void*)st.extra.out_f) == st.extra.cap_out * 2 * sample);
               else
                  CHECK(allocation_size(lane ? (void*)st.extra.pair_out_i
                           : (void*)st.extra.pair_out) == st.extra.cap_out * 2 * sample);
            }
            if (st.extra.in_f) memset(st.extra.in_f, 0, frames * ch * sizeof(float));
            if (st.extra.in_i) memset(st.extra.in_i, 0, frames * ch * sizeof(int16_t));
            st.extra.pending = true;
            before = heap_calls;
            audio_driver_extra_resample(&st, 1.25, frames, false);
            CHECK(!st.extra.pending && st.extra.out_frames <= st.extra.cap_out);
            for (i = 0; i < st.extra.out_frames * ch; i++)
            {
               if (lane) CHECK(st.extra.out_i[i] == 0);
               else CHECK(st.extra.out_f[i] == 0.0f);
            }
            CHECK(audio_driver_extra_prepare(&st, ch, step, frames, !lane, lane));
            CHECK(heap_calls == before);
         }
      }
      audio_driver_extra_free(&st);
      for (ch = 1; ch <= 5; ch++)
         for (slot = 1; slot <= 1 + (ch > 2) + (ch != 2 && (integer || floating)) + outputs; slot++)
         {
            fail_at = heap_calls + slot;
            CHECK(!audio_driver_extra_prepare(&st, ch, 0, 32, !integer, integer));
            fail_at = 0;
            CHECK(live_allocations() == 0);
            CHECK(st.extra.channels == 0 && st.extra.nres == 0);
            CHECK(!st.extra.in_f && !st.extra.in_i && !st.extra.out_f && !st.extra.out_i);
            CHECK(!st.extra.pair_in && !st.extra.pair_out && !st.extra.pair_in_i && !st.extra.pair_out_i);
            CHECK(audio_driver_extra_prepare(&st, ch, 0, 32, !integer, integer));
            fail_at = heap_calls + 1;
            CHECK(!audio_driver_extra_prepare(&st, ch, 0, 32, integer, integer));
            fail_at = 0;
            CHECK(live_allocations() == 0);
            audio_driver_extra_free(&st);
         }
   }
}

#ifdef __SSE2__
static void check_direct_narrow_scratch(void)
{
   static audio_driver_state_t st;
   const uint32_t layouts[] = { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   unsigned i;
   memset(&st, 0, sizeof(st));
   st.resampler = &sinc_resampler;
   st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   st.src_ratio_orig = 1;
   for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++)
   {
      unsigned ch = audio_layout_channels(layouts[i]) - 2;
      uint32_t pos = layouts[i] & ~AUDIO_LAYOUT_STEREO;
      float *output, *pair;
      unsigned before;
      size_t capacity;
      st.out_layout = layouts[i];
      st.out_channels = ch + 2;
      CHECK(audio_upmix_init(&st.upmix, layouts[i], 48000));
      CHECK(audio_driver_extra_prepare(&st, ch, pos, 128, true, false));
      CHECK(st.extra.out_f && !st.extra.out_i);
      capacity = st.extra.cap_out;
      output = st.extra.out_f;
      pair = st.extra.pair_out;
      before = heap_calls;
      /* A smaller fallback batch needs PCM at the retained capacity. */
      st.out_layout = AUDIO_LAYOUT_STEREO;
      st.out_channels = 2;
      CHECK(audio_driver_extra_prepare(&st, ch, pos, 7, true, false));
      CHECK(heap_calls == before + 1);
      CHECK(st.extra.cap_out == capacity && st.extra.out_f == output);
      CHECK(st.extra.pair_out == pair);
      CHECK(allocation_size(st.extra.out_i) == capacity * ch * sizeof(int16_t));
      CHECK(audio_driver_extra_prepare(&st, ch, pos, 128, true, false));
      CHECK(heap_calls == before + 1);
      audio_driver_extra_free(&st);
      CHECK(live_allocations() == 0);
   }
}
#endif

static void check_headphone_scratch(void)
{
   static audio_driver_state_t st;
   unsigned ch;
   st.resampler = &sinc_resampler;
   st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   st.src_ratio_orig = 1;
   for (ch = 1; ch <= 6; ch++)
   {
      unsigned pos = ((1u << ch) - 1) << 2;
      size_t capacity;
      void *history;
      st.virtualize = true;
      st.out_layout = AUDIO_LAYOUT_STEREO;
      st.out_channels = 2;
      CHECK(audio_driver_extra_prepare(&st, ch, pos, 128, true, false));
      CHECK(st.extra.out_f && !st.extra.out_i);
      CHECK((st.extra.pair_in != NULL) == (ch != 2));
      memset(st.extra.in_f, 0, 128 * ch * sizeof(float));
      st.extra.pending = true;
      audio_driver_extra_resample(&st, 1.25, 128, false);
      CHECK(st.extra.out_frames && st.extra.read_f == st.extra.out_f);
      capacity = st.extra.cap_out;
      history = st.extra.res[0];
      /* A shorter speaker batch must still cover the retained capacity. */
      st.virtualize = false;
      st.out_layout = AUDIO_LAYOUT_7POINT1;
      st.out_channels = 8;
      CHECK(audio_driver_extra_prepare(&st, ch, pos, 7, true, false));
      CHECK(allocation_size(st.extra.out_i) == capacity * ch * sizeof(int16_t));
      CHECK(st.extra.res[0] == history);
      audio_driver_extra_free(&st);
      CHECK(live_allocations() == 0);
   }
}

static void check_borrowed_input_storage(void)
{
   static audio_driver_state_t st;
   const uint32_t layouts[] = { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   int16_t pcm[8 * 32] = {0};
   float samples[8 * 32] = {0};
   unsigned i, mode;
   for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++)
      for (mode = 0; mode < 3; mode++)
      {
         struct audio_record_source core = {0};
         unsigned ch = audio_layout_channels(layouts[i]) - 2;
         uint32_t pos = layouts[i] & ~AUDIO_LAYOUT_STEREO;
         bool floating = mode == 2, integer = mode == 0;
         unsigned before;
         memset(&st, 0, sizeof(st));
         st.resampler = &sinc_resampler;
         st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
         st.resampler_int16_free = sinc_resampler_int16_free;
         st.resampler_int16_process = sinc_resampler_int16_process;
         st.src_ratio_orig = 1;
         AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
         st.out_layout = core.layout = layouts[i];
         st.out_channels = core.channels = ch + 2;
         CHECK(audio_upmix_init(&st.upmix, layouts[i], 48000));
         CHECK(audio_driver_extra_prepare_input(&st, ch, pos, 32, floating, integer, true));
         CHECK((st.extra.in_i != NULL) == (ch == 2 && integer));
         CHECK((st.extra.in_f != NULL) == (ch == 2 && !integer));
         core.floating = floating;
         core.data = floating ? (const void*)samples : (const void*)pcm;
         core.frames = 32;
         st.record_source = &core;
         before = heap_calls;
         st.extra.pending = true;
         audio_driver_extra_resample(&st, 1.25, 32, false);
         CHECK(!st.extra.pending && st.extra.out_frames <= st.extra.cap_out);
         st.extra.pending = true;
         audio_driver_extra_resample(&st, 1, 32, true);
         CHECK(core.borrow_extras && heap_calls == before);
         st.record_source = NULL;
         /* A later owned batch can use the entire retained capacity. */
         CHECK(audio_driver_extra_prepare(&st, ch, pos, 7, floating, integer));
         if (floating)
            CHECK(allocation_size(st.extra.in_f) == 32 * ch * sizeof(float));
         else
            CHECK(allocation_size(st.extra.in_i) == 32 * ch * sizeof(int16_t));
         audio_driver_extra_free(&st);
         CHECK(live_allocations() == 0);
      }
}

static void check_size_limits(void)
{
   static audio_driver_state_t st;
   const size_t counts[] = {
      (size_t)-1, ((size_t)-1 - 1024) / 4 + 1,
      (size_t)-1 / (8 * sizeof(float)) + 1,
      ((size_t)-1 / (8 * sizeof(float)) - 1024) / 4 + 1
   };
   const unsigned channels[] = {0, 9, (unsigned)-1};
   unsigned lane, i, before;
   for (lane = 0; lane < 2; lane++)
   {
      memset(&st, 0, sizeof(st));
      st.resampler = &sinc_resampler;
      st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
      st.src_ratio_orig = 1;
      st.resampler_int16_free = sinc_resampler_int16_free;
      st.resampler_int16_process = sinc_resampler_int16_process;
      before = heap_calls;
      CHECK(!audio_driver_extra_prepare(&st, 0, 0, 32, !lane, lane));
      CHECK(heap_calls == before && live_allocations() == 0);
      for (i = 0; i < sizeof(channels) / sizeof(channels[0]); i++)
      {
         CHECK(audio_driver_extra_prepare(&st, 2, 0, 32, !lane, lane));
         before = heap_calls;
         CHECK(!audio_driver_extra_prepare(&st, channels[i], 0, 32, !lane, lane));
         CHECK(heap_calls == before);
         CHECK(st.extra.channels == 0 && live_allocations() == 0);
      }
      for (i = 0; i < sizeof(counts) / sizeof(counts[0]); i++)
      {
         CHECK(audio_driver_extra_prepare(&st, 8, 0, 32, !lane, lane));
         /* Keep the test allocator from attempting enormous requests if
          * this fixture is run against code without the guards. */
         before = heap_calls;
         fail_at = before + 1;
         CHECK(!audio_driver_extra_prepare(&st, 8, 0, counts[i], !lane, lane));
         fail_at = 0;
         CHECK(heap_calls == before);
         CHECK(st.extra.channels == 0 && live_allocations() == 0);
      }
      CHECK(audio_driver_extra_prepare(&st, 8, 0, 32, !lane, lane));
      before = heap_calls;
      st.output_samples_buf_length = (size_t)-1;
      st.output_samples_int16_length = (size_t)-1;
      CHECK(!audio_driver_extra_prepare(&st, 8, 0, 32, !lane, lane));
      CHECK(heap_calls == before);
      CHECK(st.extra.channels == 0 && live_allocations() == 0);
      st.output_samples_buf_length = 0;
      st.output_samples_int16_length = 0;
      CHECK(audio_driver_extra_prepare(&st, 8, 0, 32, !lane, lane));
      before = heap_calls;
      CHECK(audio_driver_extra_prepare(&st, 8, 0, 32, !lane, lane));
      CHECK(heap_calls == before);
      audio_driver_extra_free(&st);
   }
}

static void check_hq_policy(void)
{
   static audio_driver_state_t st;
   static float input[64 * 2], actual[1024 * 2], expected[1024 * 2];
   const double ratios[] = {1, 1.999, 2, 4, 8};
   unsigned enabled, r, i;
   memset(&st, 0, sizeof(st));
   st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   for (i = 0; i < 64 * 2; i++) input[i] = (int)(i % 31) / 32.0f;
   for (enabled = 0; enabled < 2; enabled++)
      for (r = 0; r < sizeof(ratios) / sizeof(ratios[0]); r++)
      {
         struct resampler_data a, b;
         void *reference;
         st.src_ratio_orig = ratios[r];
         CHECK(audio_driver_resampler_realloc(&st, enabled));
         CHECK(st.resampler_hq == (enabled && ratios[r] >= 2));
         reference = sinc_resampler_init_hq(ratios[r], RESAMPLER_QUALITY_NORMAL,
               EXTRA_TEST_SIMD, enabled);
         if (!reference) exit(2);
         a.data_in = input; a.data_out = actual; a.input_frames = 64;
         a.output_frames = 0; a.ratio = ratios[r];
         b = a; b.data_out = expected;
         st.resampler->process(st.resampler_data, &a);
         sinc_resampler.process(reference, &b);
         CHECK(a.output_frames == b.output_frames);
         CHECK(memcmp(actual, expected, a.output_frames * 2 * sizeof(float)) == 0);
         sinc_resampler.free(reference);
      }
   /* The fallback must preserve the resolved policy; failed creation and
    * another backend must not leave software HQ marked active. */
   CHECK(audio_driver_resampler_realloc(&st, st.resampler_hq));
   CHECK(st.resampler_hq);
   strcpy(st.resampler_ident, "fail");
   CHECK(!audio_driver_resampler_realloc(&st, true));
   CHECK(!st.resampler_hq && !st.resampler_data);
   strcpy(st.resampler_ident, "other");
   CHECK(audio_driver_resampler_realloc(&st, true));
   CHECK(!st.resampler_hq);
   st.resampler_ident[0] = '\0';
   CHECK(audio_driver_resampler_realloc(&st, true));
   CHECK(st.resampler_hq);
   CHECK(audio_driver_resampler_realloc(&st, false));
   CHECK(!st.resampler_hq);
   st.resampler->free(st.resampler_data);

   memset(&audio_driver_st, 0, sizeof(audio_driver_st));
   audio_driver_st.src_ratio_orig = 2;
   audio_driver_st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
   CHECK(audio_driver_resampler_realloc(&audio_driver_st, true));
   audio_driver_st.resampler_data_int16 = audio_driver_int16_resampler_new(&audio_driver_st);
   audio_driver_st.resampler_int16_free = sinc_resampler_int16_free;
   CHECK(audio_driver_st.resampler_hq && audio_driver_st.resampler_data_int16);
   audio_driver_deinit_resampler();
   CHECK(!audio_driver_st.resampler_hq && !audio_driver_st.resampler_data
         && !audio_driver_st.resampler_data_int16 && !audio_driver_st.resampler);
}

static void check_wide_stereo(void)
{
   static const uint32_t special[] = {
      0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc12345u,
      0xffc12345u, 0x7f7fffffu, 0xff7fffffu, 1, 0x80000001u
   };
   union { float f[2048]; int16_t i[4096]; uint8_t bytes[8192]; } input, saved, reference;
   union { float align; uint8_t bytes[8192 + 32]; } output;
   const unsigned pc = AUDIO_PIPE_CANON_CHANNELS;
   const size_t pass = AUDIO_PIPE_SLICE_INT16S / pc;
   unsigned from, to, base;
   unsigned before = heap_calls;
   for (from = 0; from < 2; from++)
      for (to = 0; to < 2; to++)
         for (base = 0; base < 65536; )
         {
            size_t frames = (65536 - base) / 2;
            size_t sample = to ? sizeof(float) : sizeof(int16_t);
            size_t f, c;
            if (frames > pass) frames = pass;
            memset(&input, 0x35, sizeof(input));
            for (f = 0; f < frames * 2; f++)
            {
               int32_t value = (int32_t)(base + f) - 32768;
               if (!from) input.i[f] = (int16_t)value;
               else if (base + f < sizeof(special) / sizeof(special[0]))
                  memcpy(&input.f[f], &special[base + f], sizeof(float));
               else input.f[f] = (value + 0.5f) / 32768.0f;
            }
            memcpy(&saved, &input, sizeof(input));
            if (from == to) memcpy(&reference, &input, sizeof(input));
            else if (to) convert_s16_to_float(reference.f, input.i, frames * 2, 1.0f);
            else convert_float_to_s16(reference.i, input.f, frames * 2);
            memset(&output, 0xa5, sizeof(output));
            audio_driver_pipe_widen_stereo(output.bytes + 16, &input, frames, pc, from, to);
            CHECK(!memcmp(&input, &saved, sizeof(input)));
            for (f = 0; f < frames; f++)
            {
               CHECK(!memcmp(output.bytes + 16 + f * pc * sample,
                        reference.bytes + f * 2 * sample, 2 * sample));
               for (c = 2 * sample; c < pc * sample; c++)
                  CHECK(output.bytes[16 + f * pc * sample + c] == 0);
            }
            for (f = 0; f < 16; f++) CHECK(output.bytes[f] == 0xa5);
            for (f = 16 + frames * pc * sample; f < sizeof(output); f++)
               CHECK(output.bytes[f] == 0xa5);
            base += (unsigned)frames * 2;
         }
   CHECK(heap_calls == before);
}

static recording_state_t record_state;
static size_t record_made, record_limit, record_calls;
static const int16_t *record_expected;
static const void *record_direct;
recording_state_t *recording_state_get_ptr(void) { return &record_state; }
static bool record_capture(void *data, const struct record_audio_data *io)
{
   CHECK(data == &record_state);
   CHECK(io->frames <= record_limit);
   if (record_direct) CHECK(io->data == record_direct);
   CHECK(!memcmp(io->data, record_expected + record_made * record_state.channels,
            io->frames * record_state.channels * sizeof(int16_t)));
   record_made += io->frames;
   record_calls++;
   return true;
}
static enum record_audio_convert_result record_capture_convert(void *data, size_t frames, unsigned channels,
      record_audio_fill_t fill, const void *source)
{
   int16_t span[29 * AUDIO_PIPE_CANON_CHANNELS];
   size_t first = 0;
   CHECK(channels == record_state.channels);
   while (first < frames)
   {
      struct record_audio_data block;
      block.frames = frames - first < 29 ? frames - first : 29;
      block.data = span;
      fill(span, source, first, block.frames);
      record_capture(data, &block);
      first += block.frames;
   }
   return RECORD_CONVERT_HANDLED;
}

static void check_record_chunks(void)
{
   static const unsigned layouts[] = { AUDIO_SPEAKER_FRONT_CENTER,
      AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER | AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1,
      AUDIO_LAYOUT_5POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      AUDIO_LAYOUT_7POINT1 & ~AUDIO_SPEAKER_LOW_FREQUENCY,
      (1u << AUDIO_PIPE_CANON_CHANNELS) - 1 };
   static const size_t sizes[] = {1, 31, 1024, 5000};
   static float input_f[5000 * AUDIO_PIPE_CANON_CHANNELS];
   static int16_t input_i[5000 * AUDIO_PIPE_CANON_CHANNELS],
      narrow[5000 * AUDIO_PIPE_CANON_CHANNELS], expected[5000 * AUDIO_PIPE_CANON_CHANNELS];
   static audio_driver_state_t st;
   static record_driver_t driver;
   unsigned from, to, lane, size, before;
   size_t i;
   driver.push_audio = record_capture;
   record_state.driver = &driver; record_state.data = &record_state;
   for (i = 0; i < sizeof(input_i) / sizeof(input_i[0]); i++)
   {
      input_i[i] = (int16_t)((int)(i * 7919 % 65536) - 32768);
      input_f[i] = input_i[i] / 16384.0f;
   }
   for (from = 0; from < sizeof(layouts) / sizeof(layouts[0]); from++)
      for (to = 0; to < sizeof(layouts) / sizeof(layouts[0]); to++)
         for (lane = 0; lane < 2; lane++)
         {
            unsigned channels = audio_layout_channels(layouts[from]);
            const void *input = lane ? (const void*)input_f : (const void*)input_i;
            record_state.layout = layouts[to];
            record_state.channels = audio_layout_channels(layouts[to]);
            record_direct = !lane && from == to ? input : NULL;
            record_expected = expected;
            memset(&st, 0, sizeof(st));
            /* Init carves the remap staging out of the int16 arena; the
             * stand-up carves it here, and the push must never grow it. */
            st.record_remap = (int16_t*)malloc(AUDIO_RECORD_REMAP_INT16S * sizeof(int16_t));
            st.record_remap_frames = AUDIO_RECORD_REMAP_INT16S;
            before = realloc_calls;
            for (size = 0; size < 4; size++)
            {
               size_t frames = sizes[size];
               record_made = record_calls = 0;
               record_limit = record_direct ? frames : 1024;
               if (lane) convert_float_to_s16(narrow, input_f, frames * channels);
               audio_layout_remap_s16(expected, layouts[to], lane ? narrow : input_i, layouts[from], frames);
               audio_driver_record_push(&st, input, frames, channels, layouts[from], lane);
               CHECK(record_made == frames);
               CHECK(record_calls == (record_direct ? 1 : (frames + 1023) / 1024));
               CHECK(realloc_calls == before);
               CHECK(st.record_remap_frames == AUDIO_RECORD_REMAP_INT16S);
            }
            record_made = record_calls = 0;
            audio_driver_record_push(&st, input, 5000, channels, layouts[from], lane);
            CHECK(realloc_calls == before && record_made == 5000);
            free(st.record_remap);
            st.record_remap = NULL;
            st.record_remap_frames = 0;
            driver.push_audio_convert = record_capture_convert;
            record_made = record_calls = 0;
            audio_driver_record_push(&st, input, 5000, channels, layouts[from], lane);
            CHECK(record_made == 5000 && realloc_calls == before);
            driver.push_audio_convert = NULL;
         }
   /* No staging carved (a driver that never initialised): the push
    * drops the audio rather than allocating on the callback. */
   memset(&st, 0, sizeof(st));
   record_state.layout = AUDIO_LAYOUT_STEREO; record_state.channels = 2;
   record_direct = NULL; record_made = record_calls = 0;
   before = realloc_calls;
   audio_driver_record_push(&st, input_f, 5000, 2, AUDIO_LAYOUT_STEREO, true);
   CHECK(!record_calls && !st.record_remap && !st.record_remap_frames && realloc_calls == before);
   /* The int16 same-layout bypass needs no staging at all */
   record_direct = input_i; record_limit = 5000;
   audio_layout_remap_s16(expected, AUDIO_LAYOUT_STEREO, input_i, AUDIO_LAYOUT_STEREO, 5000);
   audio_driver_record_push(&st, input_i, 5000, 2, AUDIO_LAYOUT_STEREO, false);
   CHECK(record_made == 5000 && record_calls == 1);
   record_direct = NULL;
   memset(&st, 0, sizeof(st));
   record_state.data = NULL;
   before = realloc_calls; record_calls = 0;
   audio_driver_record_push(&st, input_f, 5000, 2, AUDIO_LAYOUT_STEREO, true);
   CHECK(!record_calls && realloc_calls == before);
   memset(&record_state, 0, sizeof(record_state));
}

static void check_integer_surround_merge(void)
{
   static audio_driver_state_t st;
   const int16_t pcm[] = {32767, -32768, 0, 100, -500, 300, 24000, -99,
         1234, -4321, -32768, 32767};
   float converted[12], reference[12] = {0}, actual[12] = {0};
   unsigned i;
   st.extra.positions = AUDIO_LAYOUT_5POINT1 & ~AUDIO_LAYOUT_STEREO;
   st.extra.channels = 4;
   for (i = 0; i < 12; i++) converted[i] = pcm[i] / 32768.0f;
   st.extra.read_f = converted;
   audio_driver_extra_merge_layout_f32(&st, reference, 0, 3, AUDIO_LAYOUT_QUAD, 4);
   st.extra.read_f = NULL;
   st.extra.read_i = pcm;
   st.extra.read_int16 = true;
   audio_driver_extra_merge_layout_f32(&st, actual, 0, 1, AUDIO_LAYOUT_QUAD, 4);
   audio_driver_extra_merge_layout_f32(&st, actual + 4, 1, 2, AUDIO_LAYOUT_QUAD, 4);
   CHECK(!memcmp(reference, actual, sizeof(actual)));
}

/* The device's own frame, which is the usual case. */
static void audio_driver_extra_merge_f32(audio_driver_state_t *audio_st,
      float *dev, size_t first, size_t frames)
{
   audio_driver_extra_merge_layout_f32(audio_st, dev, first, frames,
         audio_st->out_layout, audio_st->out_channels);
}

static void check_matching_surround_merge(void)
{
   static audio_driver_state_t st;
   const struct { uint32_t source, device; } layouts[] = {
      { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD },
      { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1 },
      { AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1_SURROUND },
      { AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_7POINT1 },
      { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND },
      { AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_5POINT1 },
      { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1 },
      { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1_SURROUND }
   };
   int16_t input[3 * 6], output[2 * 8];
   float input_f[3 * 6], output_f[2 * 8];
   unsigned i, layout, f;
   for (i = 0; i < 18; i++) input[i] = (int16_t)(31 * i - 250);
   for (i = 0; i < 18; i++) input_f[i] = input[i] / 512.0f;
   st.extra.read_i = input;
   st.extra.read_f = input_f;
   for (layout = 0; layout < sizeof(layouts) / sizeof(layouts[0]); layout++)
   {
      unsigned channels = audio_layout_channels(layouts[layout].device);
      unsigned extras = audio_layout_channels(layouts[layout].source) - 2;
      unsigned prefix = channels - extras;
      st.out_layout = layouts[layout].device;
      st.out_channels = channels;
      st.extra.positions = layouts[layout].source & ~AUDIO_LAYOUT_STEREO;
      st.extra.channels = extras;
      for (i = 0; i < 16; i++) output[i] = (int16_t)(100 + i);
      for (i = 0; i < 16; i++) output_f[i] = output[i] / 512.0f;
      audio_driver_extra_merge_s16(&st, output, 1, 2);
      audio_driver_extra_merge_f32(&st, output_f, 1, 2);
      for (f = 0; f < 2; f++)
      {
         for (i = 0; i < prefix; i++)
         {
            unsigned index = f * channels + i;
            CHECK(output[index] == (int16_t)(100 + index));
            CHECK(output_f[index] == (100 + index) / 512.0f);
         }
         CHECK(!memcmp(output + f * channels + prefix, input + (1 + f) * extras,
                  extras * sizeof(*input)));
         CHECK(!memcmp(output_f + f * channels + prefix, input_f + (1 + f) * extras,
                  extras * sizeof(*input_f)));
      }
      st.extra.read_int16 = true;
      audio_driver_extra_merge_f32(&st, output_f, 1, 2);
      st.extra.read_int16 = false;
      for (f = 0; f < 2; f++)
         for (i = 0; i < channels; i++)
         {
            unsigned index = f * channels + i;
            CHECK(output_f[index] == (i < prefix ? (100 + index) / 512.0f
                     : input[(1 + f) * extras + i - prefix] / 32768.0f));
         }
   }
}

static void check_surround_to_71_merge(void)
{
   const uint32_t layouts[] = { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND };
   static audio_driver_state_t st;
   int16_t input[12], output[16];
   float input_f[12], output_f[16], converted[16];
   unsigned i, layout, frame, slot;
   for (i = 0; i < 12; i++)
   {
      input[i] = (int16_t)(41 * i - 250);
      input_f[i] = input[i] / 512.0f;
   }
   st.out_layout = AUDIO_LAYOUT_7POINT1;
   st.out_channels = 8;
   st.extra.read_i = input;
   st.extra.read_f = input_f;
   for (layout = 0; layout < sizeof(layouts) / sizeof(layouts[0]); layout++)
   {
      unsigned extras = audio_layout_channels(layouts[layout]) - 2;
      unsigned pair = layouts[layout] == AUDIO_LAYOUT_5POINT1_SURROUND ? 6 : 4;
      st.extra.channels = extras;
      st.extra.positions = layouts[layout] & ~AUDIO_LAYOUT_STEREO;
      for (i = 0; i < 16; i++)
      {
         output[i] = (int16_t)(100 + i);
         converted[i] = output_f[i] = output[i] / 512.0f;
      }
      audio_driver_extra_merge_s16(&st, output, 1, 2);
      audio_driver_extra_merge_f32(&st, output_f, 1, 2);
      st.extra.read_int16 = true;
      audio_driver_extra_merge_f32(&st, converted, 1, 2);
      st.extra.read_int16 = false;
      for (frame = 0; frame < 2; frame++)
         for (slot = 0; slot < 8; slot++)
         {
            unsigned index = 8 * frame + slot;
            int16_t expected = (int16_t)(100 + index);
            if (extras == 4 && (slot == 2 || slot == 3))
               expected = input[(frame + 1) * extras + slot - 2];
            if (slot == pair || slot == pair + 1)
               expected = input[(frame + 2) * extras - 2 + slot - pair];
            CHECK(converted[index] == ((extras == 4 && (slot == 2 || slot == 3))
                     || slot == pair || slot == pair + 1
                     ? expected / 32768.0f : (100 + index) / 512.0f));
            CHECK(output[index] == expected);
            CHECK(output_f[index] == expected / 512.0f);
         }
   }
}

static void check_speaker_borrow_routes(void)
{
   static const unsigned layouts[] = { AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   static audio_driver_state_t st;
   unsigned i, mask;
   for (i = 0; i < ARRAY_SIZE(layouts); i++)
   {
      st.out_layout = layouts[i];
      st.out_channels = audio_layout_channels(layouts[i]);
      CHECK(audio_upmix_init(&st.upmix, layouts[i], 48000));
      AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      for (mask = 4; mask < (1u << AUDIO_PIPE_CANON_CHANNELS); mask += 4)
      {
         unsigned layout = mask | AUDIO_LAYOUT_STEREO;
         bool standard = layout == AUDIO_LAYOUT_QUAD || layout == AUDIO_LAYOUT_5POINT1 ||
               layout == AUDIO_LAYOUT_5POINT1_SURROUND || layout == AUDIO_LAYOUT_7POINT1;
         struct audio_record_source span;
         unsigned bit, n = 0;
         for (bit = 2; bit < AUDIO_PIPE_CANON_CHANNELS; bit++)
            if (mask & (1u << bit))
               span.slots[n++] = (uint8_t)bit;
         st.extra.channels = n;
         st.extra.positions = mask;
         CHECK(audio_driver_can_borrow_extras(&st, false, true, NULL));
         CHECK(audio_driver_can_borrow_extras(&st, true, false, NULL));
         CHECK(audio_driver_can_borrow_extras(&st, true, false, span.slots) == !standard);
         CHECK(!audio_driver_can_borrow_extras(&st, true, true, NULL));
      }
      /* Without the matching upmixer, the copy needs packed input. */
      st.upmix.layout = 0;
      st.extra.positions = layouts[i] & ~AUDIO_LAYOUT_STEREO;
      st.extra.channels = st.out_channels - 2;
      CHECK(audio_driver_can_borrow_extras(&st, false, true, NULL) ==
            (layouts[i] == AUDIO_LAYOUT_QUAD));
   }
}

static void check_borrowed_surround_remap(void)
{
   static audio_driver_state_t st, ref;
   int16_t pcm[11 * 7], compact_i[6 * 7];
   float samples[11 * 7], compact_f[6 * 7];
   static const unsigned from[] = { AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_7POINT1,
      AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND,
      AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND,
      AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD,
      AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1,
      AUDIO_LAYOUT_STEREO | AUDIO_SPEAKER_FRONT_CENTER, 0x407u, 0x637u,
      0x007u, 0x407u, 0x637u, 0x637u, 0x637u, 0x637u };
   static const unsigned to[] = { AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND,
      AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_QUAD,
      AUDIO_LAYOUT_7POINT1, AUDIO_LAYOUT_7POINT1,
      AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1,
      AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_STEREO,
      AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_STEREO, AUDIO_LAYOUT_STEREO,
      AUDIO_LAYOUT_QUAD, AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_QUAD,
      AUDIO_LAYOUT_5POINT1, AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   unsigned mode, i;
   for (i = 0; i < ARRAY_SIZE(pcm); i++)
   {
      pcm[i] = (int16_t)(i * 997 - 32768);
      samples[i] = pcm[i] / 32768.0f;
   }
   for (mode = 0; mode < 8 * ARRAY_SIZE(from); mode++)
   {
      struct audio_record_source span;
      bool packed = (mode & 1) != 0, floating = (mode & 2) != 0;
      bool float_device = (mode & 4) != 0;
      unsigned route = mode / 8;
      unsigned ch = audio_layout_channels(from[route]) - 2;
      unsigned width = packed ? ch + 2 : 11;
      unsigned och = audio_layout_channels(to[route]);
      const void *input = floating ? (const void*)samples : (const void*)pcm;
      int16_t actual_i[48], expected_i[48];
      float actual_f[48], expected_f[48];
      for (i = 0; i < ARRAY_SIZE(actual_i); i++)
      {
         actual_i[i] = expected_i[i] = (int16_t)(i * 43 + 1);
         actual_f[i] = expected_f[i] = actual_i[i] / 32768.0f;
      }
      memset(&st, 0, sizeof(st));
      st.resampler = &sinc_resampler;
      st.resampler_quality = RESAMPLER_QUALITY_NORMAL;
      st.src_ratio_orig = 2;
      st.virtualize = och == 2;
      st.out_channels = ref.out_channels = och;
      st.out_layout = ref.out_layout = to[route];
      if (float_device)
         AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      CHECK(audio_driver_render_extras(&st, &span, input, 7, 7, width,
            from[route], floating, packed));
      CHECK(st.extra.channels == ch);
      CHECK(st.extra.positions == (from[route] & ~AUDIO_LAYOUT_STEREO));
      CHECK((span.slots[0] == 0) == (packed || from[route] == AUDIO_LAYOUT_QUAD ||
            from[route] == AUDIO_LAYOUT_5POINT1 || from[route] == AUDIO_LAYOUT_5POINT1_SURROUND ||
            from[route] == AUDIO_LAYOUT_7POINT1));
      audio_driver_extra_resample(&st, 1, 7, true);
      CHECK(span.borrow_extras == (!floating || float_device || st.virtualize));
      if (st.virtualize && !st.extra.res_int16) CHECK(!st.extra.out_i);
      ref.extra.channels = ch;
      ref.extra.positions = from[route] & ~AUDIO_LAYOUT_STEREO;
      ref.extra.read_i = compact_i;
      ref.extra.read_f = compact_f;
      ref.extra.read_int16 = !floating;
      for (i = 0; i < 7 * ch; i++)
      {
         unsigned pos = i / ch * width + i % ch + 2;
         if (!packed)
         {
            unsigned bit, index = 0;
            for (bit = 2; bit < width; bit++)
               if ((from[route] & (1u << bit)) && index++ == i % ch)
                  break;
            CHECK(bit < width);
            pos = i / ch * width + bit;
         }
         compact_i[i] = pcm[pos];
         compact_f[i] = samples[pos];
      }
      if (st.virtualize)
      {
         audio_stage_upmix_src_t u = {NULL, false, false, 2};
         u.in = input;
         u.merge = true;
         u.floating = floating;
         CHECK(audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000));
         CHECK(audio_upmix_init(&ref.upmix, AUDIO_LAYOUT_5POINT1, 48000));
         CHECK(audio_binaural_init(&st.binaural, AUDIO_LAYOUT_5POINT1, 48000));
         CHECK(audio_binaural_init(&ref.binaural, AUDIO_LAYOUT_5POINT1, 48000));
         audio_driver_render_ears(&ref, expected_f, 1, 6, &u);
         audio_driver_render_ears(&st, actual_f, 1, 2, &u);
         audio_driver_render_ears(&st, actual_f + 4, 3, 4, &u);
         CHECK(!memcmp(actual_f, expected_f, sizeof(actual_f)));
         CHECK(!memcmp(st.binaural.delay, ref.binaural.delay, sizeof(st.binaural.delay)));
         CHECK(st.upmix.lfe_state == ref.upmix.lfe_state);
      }
      else if (!float_device)
      {
         if (floating)
         {
            convert_float_to_s16(st.extra.out_i, st.extra.read_f, 7 * ch);
            st.extra.read_i = st.extra.out_i;
            convert_float_to_s16(compact_i, compact_f, 7 * ch);
         }
         audio_driver_extra_merge_s16(&ref, expected_i, 1, 6);
         audio_driver_extra_merge_s16(&st, actual_i, 1, 2);
         audio_driver_extra_merge_s16(&st, actual_i + 2 * och, 3, 4);
         CHECK(!memcmp(actual_i, expected_i, sizeof(actual_i)));
      }
      if (!st.virtualize && (floating || float_device))
      {
         audio_driver_extra_merge_f32(&ref, expected_f, 1, 6);
         audio_driver_extra_merge_f32(&st, actual_f, 1, 2);
         audio_driver_extra_merge_f32(&st, actual_f + 2 * och, 3, 4);
         CHECK(!memcmp(actual_f, expected_f, sizeof(actual_f)));
      }
      audio_driver_render_extras_done(&st);
      CHECK(!st.extra.render_source && (!span.borrow_extras || !st.extra.out_frames));
      audio_driver_extra_free(&st);
   }
}

static void check_71_to_51_merge(void)
{
   static audio_driver_state_t st;
   int16_t input[] = { 12, 34, 128, -128, 512, -512 };
   float input_f[] = { .125f, .25f, .375f, -.375f, .5f, -.5f };
   unsigned sides;
   st.extra.read_i = input;
   st.extra.read_f = input_f;
   st.extra.channels = 6;
   st.extra.positions = AUDIO_LAYOUT_7POINT1 & ~AUDIO_LAYOUT_STEREO;
   st.out_channels = 6;
   for (sides = 0; sides < 2; sides++)
   {
      int16_t out[6] = { 100, -100 };
      float out_f[6] = { .125f, -.125f };
      unsigned keep = sides ? 4 : 2;
      unsigned fold = sides ? 2 : 4;
      int delta = sides ? 91 : 362;
      st.out_layout = sides ? AUDIO_LAYOUT_5POINT1_SURROUND : AUDIO_LAYOUT_5POINT1;
      audio_driver_extra_merge_s16(&st, out, 0, 1);
      audio_driver_extra_merge_f32(&st, out_f, 0, 1);
      CHECK(out[0] == 100 + delta && out[1] == -100 - delta);
      CHECK(fabsf(out_f[0] - (.125f + input_f[fold] * .70710678f)) < .000001f);
      CHECK(fabsf(out_f[1] + out_f[0]) < .000001f);
      CHECK(out[2] == input[0] && out[3] == input[1]);
      CHECK(out_f[2] == input_f[0] && out_f[3] == input_f[1]);
      CHECK(out[4] == input[keep] && out[5] == input[keep + 1]);
      CHECK(out_f[4] == input_f[keep] && out_f[5] == input_f[keep + 1]);
      st.extra.read_int16 = true;
      out_f[0] = .125f;
      out_f[1] = -.125f;
      audio_driver_extra_merge_f32(&st, out_f, 0, 1);
      CHECK(out_f[0] == .125f + (input[fold] / 32768.0f) * .70710678f);
      CHECK(out_f[1] == -out_f[0]);
      CHECK(out_f[2] == input[0] / 32768.0f && out_f[3] == input[1] / 32768.0f);
      CHECK(out_f[4] == input[keep] / 32768.0f && out_f[5] == input[keep + 1] / 32768.0f);
      st.extra.read_int16 = false;
   }
}

static void check_51_to_quad(void)
{
   static audio_driver_state_t st;
   int16_t input[] = { 0, 0, 0, 0, 512, 32767, 11, -22, -512, -32768, 33, -44 };
   const int16_t expected[] = { 32767, 362, 11, -22, -362, -32768, 33, -44 };
   float input_f[12];
   unsigned sides, i;
   for (i = 0; i < 12; i++)
      input_f[i] = input[i] / 32768.0f;
   st.extra.read_f = input_f;
   st.extra.read_i = input;
   st.extra.channels = 4;
   st.out_layout = AUDIO_LAYOUT_QUAD;
   st.out_channels = 4;
   for (sides = 0; sides < 2; sides++)
   {
      int16_t out[] = { 32700, 0, 0, 0, 0, -32700, 0, 0 };
      float native[8] = { .25f, -.25f };
      float converted[8] = { .25f, -.25f };
      float delta = input_f[4] * .70710678f;
      st.extra.positions = (sides ? AUDIO_LAYOUT_5POINT1_SURROUND : AUDIO_LAYOUT_5POINT1)
            & ~AUDIO_LAYOUT_STEREO;
      audio_driver_extra_merge_s16(&st, out, 1, 2);
      CHECK(!memcmp(out, expected, sizeof(expected)));
      st.extra.read_int16 = false;
      audio_driver_extra_merge_f32(&st, native, 1, 2);
      st.extra.read_int16 = true;
      audio_driver_extra_merge_f32(&st, converted, 1, 2);
      CHECK(!memcmp(native, converted, sizeof(native)));
      CHECK(native[0] == .25f + delta && native[1] == -.25f + delta);
      CHECK(native[4] == -delta && native[5] == -delta);
      CHECK(native[2] == input_f[6] && native[3] == input_f[7]);
      CHECK(native[6] == input_f[10] && native[7] == input_f[11]);
   }
}

static void check_71_to_quad(void)
{
   static audio_driver_state_t st;
   int16_t input[] = { 0, 0, 0, 0, 0, 0,
      512, 32767, 11, -22, -512, 512, -512, -32768, 33, -44, -512, 512 };
   int16_t out[] = { 32700, 32200, 0, 0, -32200, -32700, 0, 0 };
   const int16_t expected[] = { 32405, 32767, 11, -22, -32768, -32406, 33, -44 };
   float src[18], native[8] = {0}, converted[8] = {0};
   float delta = (512.0f / 32768.0f) * .70710678f;
   unsigned i;
   for (i = 0; i < 18; i++)
      src[i] = input[i] / 32768.0f;
   st.extra.read_i = input;
   st.extra.read_f = src;
   st.extra.channels = 6;
   st.extra.positions = AUDIO_LAYOUT_7POINT1 & ~AUDIO_LAYOUT_STEREO;
   st.out_layout = AUDIO_LAYOUT_QUAD;
   st.out_channels = 4;
   audio_driver_extra_merge_s16(&st, out, 1, 2);
   CHECK(!memcmp(out, expected, sizeof(expected)));
   audio_driver_extra_merge_f32(&st, native, 1, 2);
   st.extra.read_int16 = true;
   audio_driver_extra_merge_f32(&st, converted, 1, 2);
   CHECK(!memcmp(native, converted, sizeof(native)));
   CHECK(native[0] == 0 && native[1] == 2 * delta);
   CHECK(native[4] == -2 * delta && native[5] == 0);
   CHECK(native[2] == src[8] && native[3] == src[9]);
   CHECK(native[6] == src[14] && native[7] == src[15]);
}

static void check_extra_borrow(uint32_t layout, unsigned ch)
{
   static audio_driver_state_t st;
   struct audio_record_source core = {0};
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   int16_t pcm[24];
   int16_t fronts[] = { -1, -2, -3, -4, -5, -6 };
   int16_t packed[18] = {0}, out[16], ref[16];
   float src[24], packed_f[18] = {0}, out_f[16], ref_f[16];
   unsigned i, mode;
   for (i = 0; i < 24; i++)
   {
      pcm[i] = i + 1;
      src[i] = pcm[i] / 32.0f;
   }
   memset(&st, 0, sizeof(st));
   st.out_channels = core.channels = ch;
   st.out_layout = core.layout = layout;
   st.extra.positions = layout & ~AUDIO_LAYOUT_STEREO;
   st.extra.channels = ch - 2;
   st.extra.in_frames = st.extra.cap_out = core.frames = 3;
   st.extra.in_i = packed;
   st.extra.in_f = packed_f;
   st.record_source = &core;
   u.in = fronts;
   u.floating = false;
   u.merge = true;
   for (mode = 0; mode < 3; mode++)
   {
      audio_upmix_t reference;
      audio_upmix_init(&st.upmix, layout, 48000);
      reference = st.upmix;
      if (mode) AUDIO_FLAGS_SET(&st, AUDIO_FLAG_USE_FLOAT);
      core.floating = st.extra.is_float = mode == 2;
      core.data = core.floating ? (const void*)src : (const void*)pcm;
      st.extra.pending = true;
      audio_driver_extra_resample(&st, 1, 3, true);
      CHECK(core.borrow_extras);
      for (i = 0; i < 18; i++)
         CHECK(!packed[i] && !packed_f[i]);
      if (mode)
         audio_stage_upmix_f32(&st, out_f, 1, 2, &u);
      else
         audio_stage_upmix_s16(&st, out, 1, 2, &u);
      if (ch > 4)
      {
         if (mode)
            audio_upmix_process_s16_to_float(&reference, ref_f, fronts + 2, 2);
         else
            audio_upmix_process_s16(&reference, ref, fronts + 2, 2);
         CHECK(st.upmix.lfe_state == reference.lfe_state);
         CHECK(st.upmix.lfe_state_q30 == reference.lfe_state_q30);
      }
      for (i = 0; i < 2 * ch; i++)
      {
         unsigned front = 2 + (i / ch) * 2 + i % 2;
         int16_t sample = i % ch < 2 ? fronts[front] : pcm[ch + i];
         if (mode)
            CHECK(out_f[i] == (mode == 2 && i % ch >= 2 ? src[ch + i] : sample / 32768.0f));
         else
            CHECK(out[i] == sample);
      }
   }
   st.record_source = NULL;
}

static void check_quad_stages(void)
{
   static audio_driver_state_t st;
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   int16_t front[] = { 0, 0, 1, -2, 3, -4 };
   int16_t rear[] = { 0, 0, 5, -6, 7, -8 };
   float front_f[] = { 0, 0, .1f, -.2f, .3f, -.4f };
   float rear_f[] = { 0, 0, .5f, -.6f, .7f, -.8f };
   int16_t pcm[8];
   float out[8];
   unsigned mode, i;
   st.out_layout = AUDIO_LAYOUT_QUAD;
   st.out_channels = 4;
   st.extra.positions = AUDIO_LAYOUT_QUAD & ~AUDIO_LAYOUT_STEREO;
   st.extra.channels = 2;
   st.extra.read_i = rear;
   st.extra.read_f = rear_f;
   u.in = front;
   u.merge = true;
   u.floating = false;
   st.extra.read_int16 = true;
   audio_stage_upmix_s16(&st, pcm, 1, 2, &u);
   for (mode = 0; mode < 4; mode++)
   {
      u.floating = (mode & 1) != 0;
      u.in = u.floating ? (const void*)front_f : (const void*)front;
      st.extra.read_int16 = (mode & 2) != 0;
      audio_stage_upmix_f32(&st, out, 1, 2, &u);
      for (i = 0; i < 4; i++)
      {
         unsigned d = (i / 2) * 4 + i % 2;
         CHECK(pcm[d] == front[i + 2] && pcm[d + 2] == rear[i + 2]);
         CHECK(out[d] == (u.floating ? front_f[i + 2] : front[i + 2] / 32768.0f));
         CHECK(out[d + 2] == (st.extra.read_int16 ? rear[i + 2] / 32768.0f : rear_f[i + 2]));
      }
   }
}

static void check_mapped_headphone_spans(void)
{
   enum { frames = 99 };
   static audio_driver_state_t st;
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   audio_binaural_t reference;
   float fronts[2 * frames], centers[frames], speakers[6 * frames];
   float expected[2 * frames], actual[2 * frames];
   unsigned i;
   for (i = 0; i < frames; i++)
   {
      fronts[2 * i] = i / 256.0f;
      fronts[2 * i + 1] = (float)(i % 7) / 16.0f;
      centers[i] = (float)(i % 13) / 32.0f;
   }
   CHECK(audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000));
   CHECK(audio_binaural_init(&st.binaural, AUDIO_LAYOUT_5POINT1, 48000));
   reference = st.binaural;
   st.extra.channels = 1;
   st.extra.positions = AUDIO_SPEAKER_FRONT_CENTER;
   st.extra.read_f = centers;
   u.in = fronts;
   u.floating = true;
   u.merge = true;
   audio_driver_render_surround_f32(&st, speakers, 0, frames, &u, AUDIO_LAYOUT_5POINT1, 6);
   audio_binaural_process(&reference, expected, speakers, frames);
   CHECK(audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000));
   audio_stage_binaural_f32(&st, actual, 0, 33, &u);
   audio_stage_binaural_f32(&st, actual + 66, 33, frames - 33, &u);
   CHECK_SAME(actual, expected);
   CHECK(st.upmix.lfe_state == speakers[6 * (frames - 1) + 3]);
}

static void check_mapped_headphone_layouts(void)
{
   enum { frames = 67 };
   static audio_driver_state_t st;
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   audio_binaural_t reference;
   int16_t pcm[frames * 8];
   float samples[frames * 8], speakers[frames * 6];
   float expected[frames * 2], actual[frames * 2];
   unsigned i, mask, mode;
   for (i = 0; i < ARRAY_SIZE(pcm); i++)
   {
      pcm[i] = (int16_t)(i * 997 - 32768);
      samples[i] = pcm[i] / 65536.0f;
   }
   st.extra.read_i = pcm;
   st.extra.read_f = samples;
   u.merge = true;
   for (mask = 1; mask < 511; mask++)
   {
      st.extra.positions = mask << 2;
      st.extra.channels = audio_layout_channels(st.extra.positions);
      if (audio_driver_standard_extras(&st))
         continue;
      for (mode = 0; mode < 4; mode++)
      {
         u.floating = (mode & 1) != 0;
         u.in = u.floating ? (const void*)samples : (const void*)pcm;
         st.extra.read_int16 = (mode & 2) != 0;
         CHECK(audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000));
         CHECK(audio_binaural_init(&st.binaural, AUDIO_LAYOUT_5POINT1, 48000));
         reference = st.binaural;
         audio_driver_render_surround_f32(&st, speakers, 0, frames, &u,
               AUDIO_LAYOUT_5POINT1, 6);
         audio_binaural_process(&reference, expected, speakers, frames);
         CHECK(audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000));
         audio_stage_binaural_f32(&st, actual, 0, 31, &u);
         audio_stage_binaural_f32(&st, actual + 62, 31, frames - 31, &u);
         CHECK_SAME(actual, expected);
         CHECK(!memcmp(st.binaural.delay, reference.delay, sizeof(reference.delay)));
         CHECK(st.binaural.at == reference.at);
      }
   }
}

static void check_virtual_surround_input(void)
{
   static audio_driver_state_t st;
   static audio_driver_state_t direct;
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   audio_upmix_t reference;
   int16_t pcm[12];
   float src[12], expected[12], actual[12];
   unsigned i, mode;
   for (i = 0; i < 12; i++)
   {
      pcm[i] = (int16_t)(i * 1700 - 12000);
      src[i] = pcm[i] / 65536.0f;
   }
   st.out_layout = AUDIO_LAYOUT_STEREO;
   st.out_channels = 2;
   st.extra.read_i = pcm;
   st.extra.read_f = src;
   st.extra.channels = 4;
   st.extra.positions = AUDIO_LAYOUT_5POINT1_SURROUND & ~AUDIO_LAYOUT_STEREO;
   CHECK(audio_upmix_init(&st.upmix, AUDIO_LAYOUT_5POINT1, 48000));
   CHECK(audio_upmix_init(&direct.upmix, AUDIO_LAYOUT_5POINT1, 48000));
   CHECK(audio_binaural_init(&direct.binaural, AUDIO_LAYOUT_5POINT1, 48000));
   CHECK(audio_binaural_init(&st.binaural, AUDIO_LAYOUT_5POINT1, 48000));
   direct.extra.read_i = pcm;
   direct.extra.read_f = src;
   reference = st.upmix;
   for (mode = 0; mode < 204; mode++)
   {
      float ears[4], split[4];
      u.merge = mode < 40 || (mode >= 80 && mode < 200);
      if (mode == 80)
      {
         st.extra.channels = 2;
         st.extra.positions = AUDIO_LAYOUT_QUAD & ~AUDIO_LAYOUT_STEREO;
      }
      if (mode == 120)
      {
         st.extra.channels = 6;
         st.extra.positions = AUDIO_LAYOUT_7POINT1 & ~AUDIO_LAYOUT_STEREO;
      }
      if (mode == 160)
      {
         st.extra.channels = 1;
         st.extra.positions = AUDIO_SPEAKER_FRONT_CENTER;
      }
      u.floating = (mode & 1) != 0;
      u.in = u.floating ? (const void*)src : (const void*)pcm;
      st.extra.read_int16 = (mode & 2) != 0;
      if (u.floating)
         audio_upmix_process(&reference, expected, src, 2);
      else
         audio_upmix_process_s16_to_float(&reference, expected, pcm, 2);
      if (u.merge)
         audio_driver_extra_merge_layout_f32(&st, expected, 0, 2, AUDIO_LAYOUT_5POINT1, 6);
      audio_driver_render_surround_f32(&st, actual, 0, 2, &u, AUDIO_LAYOUT_5POINT1, 6);
      CHECK_SAME(actual, expected);
      CHECK(st.upmix.lfe_state == reference.lfe_state);
      direct.extra.read_int16 = st.extra.read_int16;
      direct.extra.channels = st.extra.channels;
      direct.extra.positions = st.extra.positions;
      CHECK(audio_driver_standard_extras(&direct) == (mode < 160));
      audio_binaural_process(&st.binaural, ears, expected, 2);
      audio_stage_binaural_f32(&direct, split, 0, 1, &u);
      audio_stage_binaural_f32(&direct, split + 2, 1, 1, &u);
      CHECK_SAME(split, ears);
      CHECK(direct.upmix.lfe_state == reference.lfe_state);
   }
}

static void check_discrete_stages(void)
{
   const uint32_t layouts[] = { AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   static audio_driver_state_t st;
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   int16_t pcm[18], actual[16], expected[16];
   float src[18], actual_f[16], expected_f[16];
   unsigned i;
   for (i = 0; i < 18; i++)
   {
      pcm[i] = (int16_t)(i * 1700 - 12000);
      src[i] = pcm[i] / 65536.0f;
   }
   st.extra.read_i = pcm;
   st.extra.read_f = src;
   for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++)
   {
      audio_upmix_t reference;
      unsigned mode, ch = audio_layout_channels(layouts[i]);
      CHECK(audio_upmix_init(&st.upmix, layouts[i], 48000));
      reference = st.upmix;
      st.out_layout = layouts[i];
      st.out_channels = ch;
      st.extra.channels = ch - 2;
      st.extra.positions = layouts[i] & ~AUDIO_LAYOUT_STEREO;
      u.merge = true;
      u.in = pcm;
      u.floating = false;
      st.extra.read_int16 = true;
      audio_upmix_process_s16(&reference, expected, pcm + 2, 2);
      audio_driver_extra_merge_s16(&st, expected, 1, 2);
      audio_stage_upmix_s16(&st, actual, 1, 2, &u);
      CHECK(!memcmp(actual, expected, 2 * ch * sizeof(*actual)));
      for (mode = 0; mode < 4; mode++)
      {
         u.floating = (mode & 1) != 0;
         u.in = u.floating ? (const void*)src : (const void*)pcm;
         st.extra.read_int16 = (mode & 2) != 0;
         if (u.floating)
            audio_upmix_process(&reference, expected_f, src + 2, 2);
         else
            audio_upmix_process_s16_to_float(&reference, expected_f, pcm + 2, 2);
         audio_driver_extra_merge_f32(&st, expected_f, 1, 2);
         audio_stage_upmix_f32(&st, actual_f, 1, 1, &u);
         audio_stage_upmix_f32(&st, actual_f + ch, 2, 1, &u);
         CHECK(!memcmp(actual_f, expected_f, 2 * ch * sizeof(*actual_f)));
      }
      CHECK(st.upmix.lfe_state == reference.lfe_state);
      CHECK(st.upmix.lfe_state_q30 == reference.lfe_state_q30);
      u.merge = false;
      audio_upmix_process(&reference, expected_f, src, 2);
      audio_stage_upmix_f32(&st, actual_f, 0, 2, &u);
      CHECK(!memcmp(actual_f, expected_f, 2 * ch * sizeof(*actual_f)));
      u.in = pcm;
      u.floating = false;
      audio_upmix_process_s16(&reference, expected, pcm, 2);
      audio_stage_upmix_s16(&st, actual, 0, 2, &u);
      CHECK(!memcmp(actual, expected, 2 * ch * sizeof(*actual)));
   }
}

#ifdef __SSE2__
static void check_narrow_quad(void)
{
   static audio_driver_state_t st;
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   int16_t front[16], rear[16], actual[32];
   float extras[] = { NAN, INFINITY, -INFINITY, 0, .5f / 32768, -.5f / 32768,
      1, -1, .125f, -.75f, 2, -2, .3f, -.4f, .5f, -.6f };
   struct audio_record_source core = {0};
   float interleaved[32], canonical[8 * AUDIO_PIPE_CANON_CHANNELS] = {0}, scratch[16] = {0};
   unsigned i, split, borrowed;
   for (i = 0; i < 16; i++)
      front[i] = (int16_t)(100 + i);
   convert_float_to_s16(rear, extras, 16);
   CHECK(audio_upmix_init(&st.upmix, AUDIO_LAYOUT_QUAD, 48000));
   st.extra.channels = 2;
   st.extra.read_f = extras;
   u.in = front;
   u.merge = true;
   u.floating = false;
   for (i = 0; i < 16; i++)
   {
      interleaved[4 * (i / 2) + i % 2] = .25f;
      interleaved[4 * (i / 2) + i % 2 + 2] = extras[i];
      canonical[AUDIO_PIPE_CANON_CHANNELS * (i / 2) + i % 2 + 4] = extras[i];
   }
   for (borrowed = 0; borrowed < 3; borrowed++)
   {
      if (borrowed)
      {
         core.data = borrowed == 2 ? canonical : interleaved;
         st.record_source = borrowed == 1 ? &core : NULL;
         st.extra.render_source = borrowed == 2 ? &core : NULL;
         st.out_layout = core.layout = AUDIO_LAYOUT_QUAD;
         st.out_channels = 4;
         core.channels = borrowed == 2 ? AUDIO_PIPE_CANON_CHANNELS : 4;
         st.extra.positions = AUDIO_LAYOUT_QUAD & ~AUDIO_LAYOUT_STEREO;
         st.extra.in_frames = st.extra.cap_out = core.frames = 8;
         st.extra.pending = st.extra.is_float = core.floating = true;
         st.extra.in_f = scratch;
         audio_driver_extra_resample(&st, 1, 8, true);
         CHECK(core.borrow_extras);
         for (i = 0; i < 16; i++)
            CHECK(scratch[i] == 0);
      }
      for (split = 1; split <= 8; split++)
      {
         memset(actual, 0, sizeof(actual));
         audio_stage_narrow_surround(&st, actual, 0, split, &u);
         if (split < 8)
            audio_stage_narrow_surround(&st, actual + 4 * split, split, 8 - split, &u);
         for (i = 0; i < 8; i++)
         {
            CHECK(!memcmp(actual + 4 * i, front + 2 * i, 2 * sizeof(*actual)));
            CHECK(!memcmp(actual + 4 * i + 2, rear + 2 * i, 2 * sizeof(*actual)));
         }
      }
   }
   st.record_source = NULL;
   st.extra.render_source = NULL;
}

static void check_narrow_surround(void)
{
   static audio_driver_state_t st;
   audio_stage_upmix_src_t u = {NULL, false, false, 2};
   audio_upmix_t reference;
   int16_t front[] = { 1, -2, 300, 400, -500, 60 };
   float extras[] = { NAN, INFINITY, -INFINITY, 0,
      .5f / 32768, -.5f / 32768, 1, -1, .125f, -.75f, 2, -2,
      .3f, -.4f, .5f, -.6f, .7f, -.8f };
   int16_t converted[18], expected[24], actual[24];
   const uint32_t layouts[] = { AUDIO_LAYOUT_5POINT1,
      AUDIO_LAYOUT_5POINT1_SURROUND, AUDIO_LAYOUT_7POINT1 };
   unsigned i;
   u.in = front;
   u.merge = true;
   u.floating = false;

   for (i = 0; i < sizeof(layouts) / sizeof(layouts[0]); i++)
   {
      unsigned ch = audio_layout_channels(layouts[i]);
      struct audio_record_source core = {0};
      float interleaved[24] = {0}, scratch[18] = {0};
      unsigned f;
      st.extra.read_f = extras;
      st.extra.channels = ch - 2;
      convert_float_to_s16(converted, extras, 3 * (ch - 2));
      CHECK(audio_upmix_init(&st.upmix, layouts[i], 48000));
      reference = st.upmix;
      audio_upmix_discrete_s16(&reference, expected, front, converted, ch - 2, ch - 4, 3);
      audio_stage_narrow_surround(&st, actual, 0, 2, &u);
      audio_stage_narrow_surround(&st, actual + 2 * ch, 2, 1, &u);
      CHECK(!memcmp(actual, expected, 3 * ch * sizeof(*actual)));
      CHECK(st.upmix.lfe_state_q30 == reference.lfe_state_q30);

      for (f = 0; f < 3; f++)
         memcpy(interleaved + f * ch + 2, extras + f * (ch - 2),
               (ch - 2) * sizeof(float));
      core.data = interleaved;
      st.record_source = &core;
      st.out_layout = core.layout = layouts[i];
      st.out_channels = core.channels = ch;
      st.extra.positions = layouts[i] & ~AUDIO_LAYOUT_STEREO;
      st.extra.in_frames = st.extra.cap_out = core.frames = 3;
      st.extra.pending = st.extra.is_float = core.floating = true;
      st.extra.in_f = scratch;
      CHECK(audio_upmix_init(&st.upmix, layouts[i], 48000));
      audio_driver_extra_resample(&st, 1, 3, true);
      CHECK(core.borrow_extras);
      CHECK(scratch[0] == 0);
      audio_stage_narrow_surround(&st, actual, 0, 1, &u);
      audio_stage_narrow_surround(&st, actual + ch, 1, 2, &u);
      CHECK(!memcmp(actual, expected, 3 * ch * sizeof(*actual)));
      CHECK(st.upmix.lfe_state_q30 == reference.lfe_state_q30);
      st.record_source = NULL;
      if (ch == 8 || layouts[i] == AUDIO_LAYOUT_5POINT1_SURROUND)
      {
         float canonical[33] = {0};
         for (f = 0; f < 3; f++)
         {
            memcpy(canonical + 11 * f + 2, extras + (ch - 2) * f, (ch - 4) * sizeof(float));
            memcpy(canonical + 11 * f + 9, extras + (ch - 2) * f + ch - 4, 2 * sizeof(float));
         }
         core.data = canonical;
         core.channels = 11;
         st.extra.render_source = &core;
         CHECK(audio_upmix_init(&st.upmix, layouts[i], 48000));
         audio_stage_narrow_surround(&st, actual, 0, 3, &u);
         CHECK(!memcmp(actual, expected, 3 * ch * sizeof(*actual)));
         CHECK(st.upmix.lfe_state_q30 == reference.lfe_state_q30);
         st.extra.render_source = NULL;
      }
   }
}
#endif

static void check_pcm_float_pairs(void)
{
   static const int16_t values[] = { INT16_MIN, INT16_MAX, -1, 0, 1, -32767, 12345 };
   int16_t src[AUDIO_PIPE_CANON_CHANNELS * 35];
   float dst[2 * 35 + 1];
   unsigned i, stride, right, n;
   for (i = 0; i < ARRAY_SIZE(src); i++)
      src[i] = values[i % (sizeof(values) / sizeof(values[0]))];
   for (stride = 3; stride <= AUDIO_PIPE_CANON_CHANNELS; stride++)
      for (right = 0; right < stride; right++)
         for (n = 0; n <= 35; n++)
         {
            /* The last pair (or single channel) ends at the array boundary. */
            const int16_t *p = src + ARRAY_SIZE(src);
            if (n)
               p -= (n - 1) * stride + right + 1;
            dst[2 * n] = 2.0f;
            audio_gather_pcm_f32(dst, p, stride, right, n);
            CHECK(dst[2 * n] == 2.0f);
            for (i = 0; i < n; i++)
            {
               CHECK(dst[2 * i] == p[i * stride] / 32768.0f);
               CHECK(dst[2 * i + 1] == p[i * stride + right] / 32768.0f);
            }
         }
}

static void check_pcm_fronts(void)
{
   int16_t src[8 * 17 + 1], dst[2 * 17 + 2];
   unsigned i, ch, n;
   for (i = 0; i < 8 * 17 + 1; i++)
      src[i] = (int16_t)(i * 997 - 32768);
   for (ch = 3; ch <= 8; ch++)
      for (n = 0; n <= 17; n++)
      {
         dst[0] = dst[2 * n + 1] = -1;
         audio_gather_fronts_s16(dst + 1, src + 1, ch, n);
         CHECK(dst[0] == -1 && dst[2 * n + 1] == -1);
         for (i = 0; i < n; i++)
            CHECK(!memcmp(dst + 1 + 2 * i, src + 1 + ch * i, 2 * sizeof(*src)));
      }
}

static void check_pcm_pair_gather(void)
{
   static const unsigned counts[] = {0, 1, 255, 256, 257, 258, 259, 511, 512};
   int16_t source[11 * 512], output[2 * 512 + 2];
   unsigned i, stride, k;
   for (i = 0; i < ARRAY_SIZE(source); i++)
      source[i] = (int16_t)(i * 997);
   for (stride = 3; stride <= 11; stride++)
      for (k = 0; k < ARRAY_SIZE(counts); k++)
      {
         unsigned n = counts[k];
         const int16_t *src = source + ARRAY_SIZE(source);
         if (n)
            src -= (n - 1) * stride + 2;
         memset(output, 0xff, sizeof(output));
         audio_copy_strided_pair(output + 1, 2 * sizeof(*output), src,
               stride * sizeof(*src), 2 * sizeof(*src), n);
         CHECK(output[0] == -1 && output[2 * n + 1] == -1);
         for (i = 0; i < n; i++)
            CHECK(!memcmp(output + 1 + 2 * i, src + stride * i, 2 * sizeof(*src)));
      }
}

static void check_float_scatter(void)
{
   static const unsigned counts[] = {0, 1, 3, 4, 15, 16, 17, 18, 19, 31, 32, 511, 512};
   float source[2 * 512 + 1], output[8 * 512 + 2], expected[8 * 512 + 2];
   unsigned i, stride, channel, k;
   for (i = 0; i < ARRAY_SIZE(source); i++)
      source[i] = (float)i;
   for (stride = 3; stride <= 8; stride++)
      for (channel = 0; channel + 1 < stride; channel++)
         for (k = 0; k < ARRAY_SIZE(counts); k++)
         {
            unsigned n = counts[k];
            const float *src = source + ARRAY_SIZE(source) - 2 * n;
            memset(output, 0xa5, sizeof(output));
            memset(expected, 0xa5, sizeof(expected));
            for (i = 0; i < n; i++)
               memcpy(expected + 1 + channel + stride * i, src + 2 * i, 2 * sizeof(float));
            audio_scatter_pair_f32(output + 1 + channel, src, stride, n);
            CHECK(!memcmp(output, expected, sizeof(output)));
         }
}

static void check_mono_scatter(void)
{
   uint8_t src[2 * 65 * sizeof(float)];
   uint8_t actual[7 * 65 * sizeof(float) + 2], expected[sizeof(actual)];
   size_t sample, i, ch, n;
   for (i = 0; i < sizeof(src); i++)
      src[i] = (uint8_t)(i * 37);
   for (sample = sizeof(int16_t); sample <= sizeof(float); sample *= 2)
      for (ch = 3; ch <= 7; ch += 2)
         for (n = 0; n <= 65; n++)
         {
            const uint8_t *in = src + sizeof(src) - 2 * n * sample;
            memset(expected, 0xa5, sizeof(expected));
            memset(actual, 0xa5, sizeof(actual));
            for (i = 0; i < n; i++)
               memcpy(expected + 1 + ((i + 1) * ch - 1) * sample,
                     in + 2 * i * sample, sample);
            if (sample == sizeof(float))
               audio_scatter_mono(actual + 1 + (ch - 1) * sample, in, ch, sizeof(float), n);
            else
               audio_scatter_mono(actual + 1 + (ch - 1) * sample, in, ch, sizeof(int16_t), n);
            CHECK(!memcmp(actual, expected, sizeof(actual)));
         }
}

static void check_mono_compaction(void)
{
   int16_t pcm[2 * 65 + 1], expected_i[2 * 65 + 1];
   float samples[2 * 65 + 1], expected_f[2 * 65 + 1];
   unsigned i, n;
   for (n = 0; n <= 65; n++)
   {
      unsigned start = ARRAY_SIZE(pcm) - 2 * n;
      for (i = 0; i < ARRAY_SIZE(pcm); i++)
      {
         pcm[i] = (int16_t)(i * 997 - 32768);
         samples[i] = (float)i - 63.5f;
      }
      if (n)
      {
         pcm[start] = INT16_MIN;
         samples[start] = -0.0f;
      }
      if (n > 1)
         pcm[start + 2] = INT16_MAX;
      memcpy(expected_i, pcm, sizeof(pcm));
      memcpy(expected_f, samples, sizeof(samples));
      for (i = 0; i < n; i++)
      {
         expected_i[start + i] = pcm[start + 2 * i];
         expected_f[start + i] = samples[start + 2 * i];
      }
      audio_compact_mono_s16(pcm + start, n);
      audio_compact_mono_f32(samples + start, n);
      CHECK(!memcmp(pcm, expected_i, sizeof(pcm)));
      CHECK(!memcmp(samples, expected_f, sizeof(samples)));
   }
}

static void check_sparse_pcm_gather(void)
{
   int16_t src[11 * 35], dst[2 * 35 + 2];
   unsigned i, stride, right, n;
   for (i = 0; i < ARRAY_SIZE(src); i++)
      src[i] = (int16_t)(i * 997 - 32768);
   for (stride = 1; stride <= 11; stride++)
      for (right = 0; right < stride; right++)
         for (n = 0; n <= 35; n++)
         {
            const int16_t *p = src + ARRAY_SIZE(src);
            if (n)
               p -= (n - 1) * stride + right + 1;
            dst[0] = dst[2 * n + 1] = -1;
            audio_gather_sparse_s16(dst + 1, p, stride, right, n);
            CHECK(dst[0] == -1 && dst[2 * n + 1] == -1);
            for (i = 0; i < n; i++)
            {
               CHECK(dst[2 * i + 1] == p[i * stride]);
               CHECK(dst[2 * i + 2] == p[i * stride + right]);
            }
         }
}

static void check_sparse_float_gather(void)
{
   static const uint32_t bits[] = {
      0, 0x80000000u, 0x7fc01234u, 0x7f800000u, 1, 0xbf800000u, 0x3f800000u
   };
   float src[11 * 35], dst[2 * 35 + 2];
   unsigned i, stride, right, n;
   for (i = 0; i < ARRAY_SIZE(src); i++)
      memcpy(src + i, &bits[i % ARRAY_SIZE(bits)], sizeof(float));
   for (stride = 1; stride <= 11; stride++)
      for (right = 0; right < stride; right++)
         for (n = 0; n <= 35; n++)
         {
            const float *p = src + ARRAY_SIZE(src);
            if (n)
               p -= (n - 1) * stride + right + 1;
            dst[0] = dst[2 * n + 1] = 9.0f;
            audio_gather_sparse_f32(dst + 1, p, stride, right, n);
            CHECK(dst[0] == 9.0f && dst[2 * n + 1] == 9.0f);
            for (i = 0; i < n; i++)
            {
               CHECK(!memcmp(dst + 2 * i + 1, p + i * stride, sizeof(float)));
               CHECK(!memcmp(dst + 2 * i + 2, p + i * stride + right, sizeof(float)));
            }
         }
}

static void check_float_gather(void)
{
   float source[AUDIO_PIPE_CANON_CHANNELS * 259], output[2 * 259 + 1];
   unsigned i, stride, channel, n;
   for (i = 0; i < AUDIO_PIPE_CANON_CHANNELS * 259; i++)
      source[i] = (float)i;
   for (stride = 3; stride <= AUDIO_PIPE_CANON_CHANNELS; stride++)
      for (channel = 0; channel + 1 < stride; channel++)
         for (n = 0; n <= 259; n++)
         {
            output[2 * n] = -1;
            audio_gather_pair_f32(output, source + channel, stride, n);
            CHECK(output[2 * n] == -1);
            for (i = 0; i < n; i++)
               CHECK(!memcmp(output + 2 * i, source + stride * i + channel,
                     2 * sizeof(float)));
         }
}

static void check_wide_front_clamp(void)
{
   static const uint32_t special[] = {0x7fc12345, 0xffc12345, 0x7f800000,
      0xff800000, 0x80000000, 0, 0x3f800001, 0xbf800001};
   static const float gains[] = {1.0f, 0.375f, 2.0f, 0.0f};
   float wide[17 * 11], expected[34], actual[35];
   unsigned ch, g, n, i;
#ifdef AUDIO_CLAMP_FEATURE
   bool saved = audio_clamp_simd_enabled;
   audio_clamp_simd_enabled = audio_upmix_simd_enabled;
#endif
   for (i = 0; i < ARRAY_SIZE(wide); i++)
      wide[i] = ((int)i - 77) / 61.0f;
   for (ch = 3; ch <= 11; ch++)
   {
      for (i = 0; i < ARRAY_SIZE(special); i++)
         memcpy(wide + i * ch + i % 2, special + i, sizeof(float));
      for (g = 0; g < ARRAY_SIZE(gains); g++)
         for (n = 0; n <= 17; n++)
         {
            for (i = 0; i < n * 2; i++)
               expected[i] = wide[i / 2 * ch + i % 2] * gains[g];
            audio_driver_copy_clamp(expected, expected, n * 2);
            actual[n * 2] = 9.0f;
            audio_driver_gather_clamp(actual, wide, ch, n, gains[g]);
            CHECK(!memcmp(actual, expected, n * 2 * sizeof(float)));
            CHECK(actual[n * 2] == 9.0f);
         }
   }
#ifdef AUDIO_CLAMP_FEATURE
   audio_clamp_simd_enabled = saved;
#endif
}

static void check_float_front_view(void)
{
   const float gains[] = {0.0f, 0.375f, 1.0f, 1.125f};
   float wide[11 * 17], scratch[34], actual[35], synth[34];
   unsigned ch, i, g, mix, n;
   for (i = 0; i < ARRAY_SIZE(wide); i++)
      wide[i] = ((int)i - 77) / 61.0f;
   for (i = 0; i < ARRAY_SIZE(synth); i++)
      synth[i] = ((int)i - 11) / 19.0f;
   for (ch = 4; ch <= 11; ch++)
   {
      struct audio_front_view view;
      memset(scratch, 0, sizeof(scratch));
      audio_driver_render_fronts(&view, scratch, wide, ch);
      for (n = 0; n <= 17; n++)
         for (g = 0; g < ARRAY_SIZE(gains); g++)
            for (mix = 0; mix < 2; mix++)
            {
               actual[2 * n] = 9.0f;
               audio_driver_front_float(actual, &view, n, gains[g], mix ? synth : NULL);
               for (i = 0; i < 2 * n; i++)
               {
                  float expected = wide[(i / 2) * ch + i % 2] * gains[g];
                  if (mix) expected += synth[i] * gains[g];
                  CHECK(actual[i] == expected && scratch[i] == 0.0f);
               }
               CHECK(actual[2 * n] == 9.0f);
            }
   }
}

static void check_front_view(void)
{
   static const float gains[] = { 0.0f, 0.375f, 1.0f, 1.125f };
   static audio_driver_state_t st;
   int16_t wide[11 * 17], packed[34], scratch[34], untouched[34];
   float actual[35], expected[34];
   unsigned i, ch, g;
   st.input_data = actual;
   for (i = 0; i < ARRAY_SIZE(wide); i++)
      wide[i] = (int16_t)(i * 997 - 32768);
   memset(untouched, 0xa5, sizeof(untouched));
   for (ch = 4; ch <= 11; ch++)
   {
      struct audio_front_view view;
      const struct audio_front_view *borrowed;
      memcpy(scratch, untouched, sizeof(scratch));
      audio_gather_fronts_s16(packed, wide, ch, 17);
      borrowed = audio_driver_render_fronts(&view, scratch, wide, ch);
      CHECK(borrowed == &view);
      for (g = 0; g < ARRAY_SIZE(gains); g++)
      {
         actual[34] = 9.0f;
         convert_s16_to_float(expected, packed, 34, gains[g]);
         audio_driver_flush_to_float(&st, scratch, 34, gains[g], borrowed);
         CHECK(!memcmp(expected, actual, sizeof(expected)));
         CHECK(actual[34] == 9.0f);
         CHECK(!memcmp(scratch, untouched, sizeof(scratch)));
      }
      CHECK(audio_driver_front_make(&st, scratch, 17, borrowed) == scratch);
      CHECK(!audio_driver_front_make(&st, packed, 17, borrowed));
      CHECK(!audio_driver_front_make(&st, packed, 17, NULL));
      st.sample_accum = scratch;
      CHECK(audio_driver_front_make(&st, scratch, 17, NULL) == scratch);
      st.sample_accum = NULL;
      CHECK(!memcmp(packed, scratch, sizeof(packed)));
   }
}

int main(void)
{
   check_mono_scatter();
   audio_upmix_init_simd(0);
#ifdef __SSE2__
   check_pcm_float_pairs();
   check_float_gather();
   check_sparse_float_gather();
   check_sparse_pcm_gather();
   check_mono_compaction();
   check_float_scatter();
   check_pcm_pair_gather();
#endif
   check_front_view();
   check_float_front_view();
   check_wide_front_clamp();
#ifdef __SSE2__
   audio_upmix_init_simd(RETRO_SIMD_SSE2);
   check_front_view();
   check_float_front_view();
   check_wide_front_clamp();
#if defined(AUDIO_MIX_HAVE_AVX2_TARGET) && (defined(__GNUC__) || defined(__clang__))
   if (__builtin_cpu_supports("avx2"))
   {
      audio_driver_gather_avx2 = true;
      check_wide_front_clamp();
      audio_driver_gather_avx2 = false;
   }
#endif
#endif
   check_pcm_float_pairs();
   check_pcm_fronts();
   check_float_gather();
   check_sparse_float_gather();
   check_sparse_pcm_gather();
   check_mono_compaction();
   check_float_scatter();
   check_pcm_pair_gather();
#ifdef __SSE2__
   check_narrow_quad();
   check_narrow_surround();
#endif
   check_mapped_headphone_spans();
   check_mapped_headphone_layouts();
   check_virtual_surround_input();
   check_discrete_stages();
   check_extra_borrow(AUDIO_LAYOUT_QUAD, 4);
   check_extra_borrow(AUDIO_LAYOUT_5POINT1, 6);
   check_extra_borrow(AUDIO_LAYOUT_5POINT1_SURROUND, 6);
   check_extra_borrow(AUDIO_LAYOUT_7POINT1, 8);
   check_quad_stages();
   check_71_to_quad();
   check_51_to_quad();
   check_71_to_51_merge();
   check_speaker_borrow_routes();
   check_borrowed_surround_remap();
   check_surround_to_71_merge();
   check_matching_surround_merge();
   check_integer_surround_merge();
   check_record_chunks();
   check_wide_stereo();
   check_lane(0);
   check_lane(1);
   check_bypass();
   check_direct_bypass();
   check_direct_pair();
   check_sparse_packing();
   check_sparse_bypass();
   check_pcm_bypass_storage();
   check_sparse_pcm_storage();
   check_small_bypass();
   check_wide_bypass();
   check_multichannel_alignment(false);
   check_multichannel_alignment(true);
   check_scratch_lifecycle();
   check_pair_input_after_output_growth();
   check_headphone_scratch();
   check_borrowed_input_storage();
#ifdef __SSE2__
   check_direct_narrow_scratch();
#endif
   check_size_limits();
   check_hq_policy();
   CHECK(live_allocations() == 0);
   printf("extra capacity: %u failures\n", failures);
   return failures != 0;
}
