/* Compare ring search against independently gathered candidate windows. */
#include <stdio.h>
#include "../../../audio/audio_stretch.c"

static unsigned failures, cases;
static uint32_t seed = 1;
static int16_t sample_value(unsigned pattern, unsigned index)
{
   seed = seed * UINT32_C(1664525) + UINT32_C(1013904223);
   switch (pattern)
   {
      case 0: return 0;
      case 1: return -32768;
      case 2: return index & 1 ? 32767 : -32768;
      case 3: return index % 17 ? 0 : 32767;
      default: return (int16_t)((int32_t)(seed >> 16) - 32768);
   }
}

static unsigned search_oracle(const audio_stretch_t *s)
{
   float reference_f[512], candidate_f[512];
   int32_t reference_i[512], candidate_i[512];
   unsigned c, f, candidate, selected = 0, distance = 0, best = s->next;
   unsigned begin = s->next > s->radius ? s->next - s->radius : 0;
   unsigned end = s->next + s->radius;
   double energy_f = 0.0, best_f = 0.0;
   uint64_t energy_i = 0;
   int64_t best_i = 0;
   for (c = 0; c < s->channels; c++)
   {
      double ef = 0.0;
      uint64_t ei = 0;
      if (!(s->search_channels & (1u << c))) continue;
      for (f = 0; f < s->hop; f++)
      {
         unsigned at = f * s->channels + c;
         if (s->is_float)
         {
            double v = ((const float*)s->overlap)[at];
            ef += v * v;
         }
         else
         {
            int64_t v = ((const int16_t*)s->overlap)[at];
            ei += (uint64_t)(v * v);
         }
      }
      if (s->is_float ? ef > energy_f : ei > energy_i)
      {
         energy_f = ef; energy_i = ei; selected = c;
      }
   }
   if (s->is_float ? energy_f == 0.0 : energy_i == 0) return best;
   for (f = 0; f < s->hop; f++)
   {
      unsigned at = f * s->channels + selected;
      if (s->is_float) reference_f[f] = ((const float*)s->overlap)[at];
      else reference_i[f] = ((const int16_t*)s->overlap)[at];
   }
   /* Visit the nominal candidate first, then every candidate in order. */
   for (candidate = begin; candidate <= end + 1; candidate++)
   {
      unsigned offset = candidate == begin ? s->next : candidate - 1;
      unsigned d = offset > s->next ? offset - s->next : s->next - offset;
      bool better;
      for (f = 0; f < s->hop; f++)
      {
         unsigned at = ((s->head + offset + f) % s->capacity) * s->channels + selected;
         if (s->is_float) candidate_f[f] = ((const float*)s->ring)[at];
         else candidate_i[f] = ((const int16_t*)s->ring)[at];
      }
      if (s->is_float)
      {
         double score = s->correlation.f32(reference_f, candidate_f, s->hop, energy_f);
         better = candidate == begin || score > best_f || (score == best_f && d < distance);
         if (better) best_f = score;
      }
      else
      {
         int64_t score = wsola_corr_i(reference_i, candidate_i, s->hop);
         better = candidate == begin || score > best_i || (score == best_i && d < distance);
         if (better) best_i = score;
      }
      if (better) { best = offset; distance = d; }
   }
   return best;
}

static void check_energy_roots(void)
{
   uint64_t limit = (uint64_t)512 * 32768 * 32768;
   uint64_t r;
   if (astretch_energy_root(0) || astretch_energy_root(limit) != wsola_isqrt64(limit))
      failures++;
   for (r = 1; r * r <= limit; r++)
   {
      uint64_t square = r * r;
      if (astretch_energy_root(square - 1) != r - 1 ||
          astretch_energy_root(square) != r ||
          astretch_energy_root(square + 1) != r)
      {
         failures++;
         break;
      }
   }
}

#ifdef ASTRETCH_AVX_TARGET
static void check_float_batches(void)
{
   audio_stretch_t state;
   float a[513], b[516];
   unsigned i, n, k;
   uint64_t features = cpu_features_get();
   state.is_float = true;
   astretch_select_kernels(&state, RETRO_SIMD_SSE2);
   if (state.pair_avx)
      failures++;
   astretch_select_kernels(&state, features);
   if (state.pair_avx != ((features & RETRO_SIMD_AVX) != 0))
      failures++;
#ifdef ASTRETCH_AVX512_TARGET
   if (state.quad_avx512 != ((features & RETRO_SIMD_AVX512) != 0))
      failures++;
#endif
   if (!state.pair_avx)
      return;
   for (i = 0; i < 513; i++)
   {
      a[i] = sample_value(4, i) / 32768.0f;
      b[i] = sample_value(4, i) / 32768.0f;
   }
   b[513] = -1.0f;
   b[514] = 0.125f;
   b[515] = 0.75f;
   for (n = 1; n <= 512; n++)
   {
      double scores[4];
      astretch_pair_avx(a + 1, b + 1, n, 17.0, scores);
      for (k = 0; k < 2; k++)
         if (scores[k] != wsola_corr_sse2(a + 1, b + 1 + k, n, 17.0))
            failures++;
#ifdef ASTRETCH_AVX512_TARGET
      if (state.quad_avx512)
      {
         astretch_quad_avx512(a + 1, b + 1, n, 17.0, scores);
         for (k = 0; k < 4; k++)
            if (scores[k] != wsola_corr_sse2(a + 1, b + 1 + k, n, 17.0))
               failures++;
      }
#endif
   }
}
#endif

static void correlation_oracle(void)
{
   audio_stretch_t state;
   uint64_t features = cpu_features_get();
   int32_t a[513], b[513];
   int16_t x[513], y[513];
   unsigned pa, pb, i, n, offset, checked = 0, before = failures;
   state.is_float = true;
   astretch_select_kernels(&state, 0);
   if (state.correlation.f32 != wsola_corr_scalar)
      failures++;
   astretch_select_kernels(&state, features);
#if WSOLA_HAVE_NEON && !defined(AUDIO_STRETCH_SCALAR)
   if ((features & RETRO_SIMD_NEON) && state.correlation.f32 != wsola_corr_neon)
      failures++;
#elif WSOLA_HAVE_SSE2 && !defined(AUDIO_STRETCH_SCALAR)
   if ((features & RETRO_SIMD_SSE2) && state.correlation.f32 != wsola_corr_sse2)
      failures++;
#endif
   state.is_float = false;
   state.hop = 64;
   astretch_select_kernels(&state, 0);
   if (state.correlation.s16 != astretch_corr_i_scalar)
      failures++;
   astretch_select_kernels(&state, features);
#if WSOLA_HAVE_SSE2 && !defined(AUDIO_STRETCH_SCALAR)
   astretch_select_kernels(&state, RETRO_SIMD_SSE2);
   if (state.correlation.s16 != astretch_corr_i_sse2)
      failures++;
   astretch_select_kernels(&state, features);
#ifdef ASTRETCH_AVX2_TARGET
   astretch_select_kernels(&state, RETRO_SIMD_SSE2 | RETRO_SIMD_AVX2);
   if (state.correlation.s16 != astretch_corr_i_avx2)
      failures++;
#ifdef ASTRETCH_AVX512BW_TARGET
   state.hop = 63;
   astretch_select_kernels(&state, RETRO_SIMD_AVX2 | RETRO_SIMD_AVX512);
   if (state.correlation.s16 != astretch_corr_i_avx2)
      failures++;
   state.hop = 64;
#endif
   astretch_select_kernels(&state, features);
#endif
#ifdef ASTRETCH_AVX512BW_TARGET
   if ((features & RETRO_SIMD_AVX512) &&
         state.correlation.s16 != astretch_corr_i_avx512)
      failures++;
#endif
#elif WSOLA_HAVE_NEON && !defined(AUDIO_STRETCH_SCALAR)
   if (state.correlation.s16 != ((features & RETRO_SIMD_NEON)
            ? astretch_corr_i_neon : astretch_corr_i_scalar))
      failures++;
#endif
   for (pa = 0; pa < 5; pa++)
      for (pb = 0; pb < 5; pb++)
      {
         for (i = 0; i < 513; i++)
         {
            a[i] = x[i] = sample_value(pa, i);
            b[i] = y[i] = sample_value(pb, i);
         }
         for (offset = 0; offset < 2; offset++)
            for (n = 0; n <= 512; n++)
            {
               int64_t expected = wsola_corr_i(a + offset, b + offset, n);
               uint64_t energy = 0;
               int64_t actual;
               for (i = 0; i < n; i++)
                  energy += (int64_t)b[i + offset] * b[i + offset];
               actual = state.correlation.s16(x + offset, y + offset, n, energy);
#if WSOLA_HAVE_SSE2 && !defined(AUDIO_STRETCH_SCALAR)
               if ((features & RETRO_SIMD_SSE2) && expected !=
                     astretch_corr_i_sse2(x + offset, y + offset, n, energy))
                  failures++;
#endif
#ifdef ASTRETCH_AVX2_TARGET
               if ((features & RETRO_SIMD_AVX2) && expected !=
                     astretch_corr_i_avx2(x + offset, y + offset, n, energy))
                  failures++;
#endif
               checked++;
               if (expected != actual || expected !=
                     astretch_corr_i_scalar(x + offset, y + offset, n, energy))
               {
                  if (failures < 10)
                     printf("correlation mismatch: patterns=%u/%u offset=%u length=%u\n",
                           pa, pb, offset, n);
                  failures++;
               }
            }
      }
   printf("native correlation: %u score cases, %u failures\n", checked, failures - before);
}

static unsigned score_calls;

static int64_t count_score(const int16_t *a, const int16_t *b,
      unsigned n, uint64_t energy)
{
   unsigned i;
   uint64_t expected = 0;
   (void)a;
   for (i = 0; i < n; i++)
      expected += (int64_t)b[i] * b[i];
   if (expected != energy)
      failures++;
   score_calls++;
   return b[0];
}

static void check_seed_at_wrap(void)
{
   audio_stretch_t *s = audio_stretch_new(48000, 1, false, 1);
   if (!s)
   {
      failures++;
      return;
   }
   s->next = s->radius;
   s->head = s->capacity - s->next;
   s->correlation.s16 = count_score;
   ((int16_t*)s->overlap)[0] = 1;
   ((int16_t*)s->ring)[s->capacity - 1] = INT16_MIN;
   ((int16_t*)s->ring)[0] = INT16_MIN;
   ((int16_t*)s->ring)[s->hop] = 2;
   score_calls = 0;
   if (astretch_search(s) != s->next + s->hop || score_calls != 2 * s->radius + 1)
      failures++;
   audio_stretch_free(s);
}

#if (WSOLA_HAVE_SSE2 || WSOLA_HAVE_NEON) && !defined(AUDIO_STRETCH_SCALAR)
static void check_synthesis(unsigned channels, bool is_float)
{
   static const unsigned rates[] = {8000, 44100, 48000, 192000};
   union
   {
      float f32[512 * 8 + 1];
      int16_t s16[512 * 8 + 1];
   } expected, actual;
   unsigned r, i, j;
   bool enabled = (cpu_features_get() & (WSOLA_HAVE_SSE2 ? RETRO_SIMD_SSE2 : RETRO_SIMD_NEON)) != 0;
   for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
   {
      audio_stretch_t *ref = audio_stretch_new(rates[r], channels, is_float, 1);
      audio_stretch_t *simd = audio_stretch_new(rates[r], channels, is_float, 1);
      if (!ref || !simd)
         failures++;
      else
      {
         size_t bytes = ref->hop * ref->frame_bytes;
         astretch_select_kernels(ref, 0);
         if (ref->synth_simd || simd->synth_simd != enabled)
            failures++;
         for (i = 0; i < ref->capacity * channels; i++)
         {
            int16_t v = sample_value(i % 5, i);
            if (is_float) ((float*)ref->ring)[i] = v / 32768.0f;
            else ((int16_t*)ref->ring)[i] = v;
         }
         memcpy(simd + 1, ref->ring, ref->capacity * ref->frame_bytes);
         for (j = 0; j < 15; j++)
         {
            ref->head = simd->head = (ref->capacity * 2 - (j % 5) * ref->hop / 2 - j / 5) % ref->capacity;
            for (i = 0; i < ref->hop * channels; i++)
            {
               int16_t v = sample_value(j % 5, i);
               if (is_float) ((float*)ref->overlap)[i] = v / 32768.0f;
               else ((int16_t*)ref->overlap)[i] = v;
            }
            memcpy(simd->overlap, ref->overlap, bytes);
            ((unsigned char*)&actual)[bytes] = 0xa5;
            astretch_synthesize(ref, &expected, 0, 0, ref->hop);
            {
               unsigned pos = 0;
               while (pos < simd->hop)
               {
                  unsigned n = 1 + (pos + j) % 17;
                  unsigned char *dst = (unsigned char*)&actual + pos * simd->frame_bytes;
                  if (n > simd->hop - pos)
                     n = simd->hop - pos;
                  dst[n * simd->frame_bytes] = 0xa5;
                  astretch_synthesize(simd, dst, 0, pos, n);
                  if (dst[n * simd->frame_bytes] != 0xa5)
                     failures++;
                  pos += n;
               }
            }
            if (((unsigned char*)&actual)[bytes] != 0xa5 ||
                  memcmp(&expected, &actual, bytes) ||
                  memcmp(ref->overlap, simd->overlap, bytes))
               failures++;
         }
      }
      audio_stretch_free(ref);
      audio_stretch_free(simd);
   }
}
#endif

/* A large skip consumes the first two hops without retaining them.
 * Leave a short suffix, then overwrite the caller storage before drain. */
static void check_input_lifetime(void)
{
   audio_stretch_t *s = audio_stretch_new(48000, 1, false, 1);
   int16_t input[4096], out[4096];
   struct audio_stretch_io io;
   struct audio_stretch_drain_io drain;
   unsigned i;
   if (!s)
   {
      failures++;
      return;
   }
   for (i = 0; i < 4096; i++)
      input[i] = (int16_t)(i + 1);
   io.input = input;
   io.input_frames = 12 * s->hop + 7;
   io.output = out;
   io.output_capacity = 4096;
   if (!audio_stretch_process(s, &io, 16.0) ||
         io.input_used != io.input_frames || io.output_frames != s->hop ||
         s->ring != (const void*)(s + 1) || s->count != 7 ||
         memcmp(out, input, s->hop * sizeof(int16_t)))
      failures++;
   /* Untouched storage beyond the seven retained frames proves the
    * initial hop was not first staged through the owned ring. */
   for (i = 7; i < s->capacity; i++)
      if (((const int16_t*)s->ring)[i] != 0)
      {
         failures++;
         break;
      }
   memset(input, 0, sizeof(input));
   drain.output = out;
   drain.output_capacity = 4096;
   if (!audio_stretch_drain(s, &drain) || !drain.complete ||
         drain.output_frames != s->hop + 7 || drain.gap_offset != s->hop)
      failures++;
   for (i = 0; i < s->hop + 7; i++)
      if (out[i] != (int16_t)((i < s->hop ? s->hop : 11 * s->hop) + i + 1))
         failures++;
   audio_stretch_free(s);
}

/* Compare a borrowed block against byte-aligned input that must be
 * staged. Resume after a partial hop with the original input gone. */
static void check_borrowed_partial(void)
{
   static float input[8192 * 2], out[2][8192 * 2];
   static unsigned char staging[sizeof(input) + 1];
   struct audio_stretch_io io[2];
   struct audio_stretch_drain_io drain[2];
   audio_stretch_t *s[2];
   unsigned i, pass, lane;
   size_t offset = ((uintptr_t)staging % sizeof(float)) ? 0 : 1;
   s[0] = audio_stretch_new(48000, 2, true, 3);
   s[1] = audio_stretch_new(48000, 2, true, 3);
   if (!s[0] || !s[1])
      failures++;
   else
   {
      for (i = 0; i < 8192 * 2; i++)
         input[i] = sample_value(4, i) / 32768.0f;
      memcpy(staging + offset, input, sizeof(input));
      for (pass = 0; pass < 3; pass++)
      {
         for (lane = 0; lane < 2; lane++)
         {
            size_t start = pass == 1 ? 17 : 0;
            io[lane].input = lane ? (const void*)(staging + offset + start * 2 * sizeof(float))
                  : (const void*)(input + start * 2);
            io[lane].input_frames = pass == 0 ? 17 : pass == 1 ? 8192 - 17 : 0;
            io[lane].output = out[lane];
            io[lane].output_capacity = pass == 1 ? 2049 : 8192;
            if (!audio_stretch_process(s[lane], &io[lane], 2.0) ||
                  s[lane]->ring != (const void*)(s[lane] + 1))
               failures++;
         }
         if (io[0].input_used != io[1].input_used ||
               io[0].output_frames != io[1].output_frames ||
               memcmp(out[0], out[1], io[0].output_frames * 2 * sizeof(float)))
            failures++;
         if (pass == 1)
            memset(input, 0, sizeof(input));
      }
      for (lane = 0; lane < 2; lane++)
      {
         drain[lane].output = out[lane];
         drain[lane].output_capacity = 8192;
         if (!audio_stretch_drain(s[lane], &drain[lane]) || !drain[lane].complete)
            failures++;
      }
      if (drain[0].output_frames != drain[1].output_frames ||
            drain[0].gap_offset != drain[1].gap_offset ||
            memcmp(out[0], out[1], drain[0].output_frames * 2 * sizeof(float)))
         failures++;
   }
   audio_stretch_free(s[0]);
   audio_stretch_free(s[1]);
}

/* A drain starting inside a mixed hop must finish that hop before
 * releasing the ring and emitting the next overlap and lookahead. */
static void check_partial_drain(void)
{
   static float input[4096], reference[4096];
   static unsigned char split[sizeof(reference) + 1];
   audio_stretch_t *s = audio_stretch_new(48000, 2, true, 3);
   unsigned i, pass;
   size_t total = 0, used = 0;
   if (!s)
   {
      failures++;
      return;
   }
   for (i = 0; i < 4096; i++)
      input[i] = sample_value(4, i) / 32768.0f;
   for (pass = 0; pass < 2; pass++)
   {
      struct audio_stretch_io io;
      struct audio_stretch_drain_io drain;
      unsigned char *dst = pass ? split + 1 : (unsigned char*)reference;
      size_t made;
      audio_stretch_reset(s);
      io.input = input;
      io.input_frames = 2048;
      io.output = dst;
      io.output_capacity = pass ? s->hop + 1 : 2 * s->hop;
      if (!audio_stretch_process(s, &io, 2.0) ||
            io.output_frames != io.output_capacity)
         failures++;
      made = io.output_frames;
      do
      {
         drain.output = dst + made * s->frame_bytes;
         drain.output_capacity = pass ? 3 : 2048 - made;
         if (!audio_stretch_drain(s, &drain) ||
               (!drain.complete && !drain.output_frames))
         {
            failures++;
            break;
         }
         made += drain.output_frames;
      } while (!drain.complete);
      if (!pass)
      {
         total = made;
         used = io.input_used;
      }
      else if (made != total || used != io.input_used ||
            memcmp(reference, dst, total * s->frame_bytes))
         failures++;
   }
   audio_stretch_free(s);
}

int main(void)
{
   static const unsigned rates[] = {8000, 11025, 32000, 44100, 48000, 96000, 192000};
   static const unsigned channels[] = {1, 2, 6, 8, 11};
   unsigned r, ch, lane, head, next, pattern, f, c;
   check_partial_drain();
   check_input_lifetime();
   check_borrowed_partial();
   check_energy_roots();
#if (WSOLA_HAVE_SSE2 || WSOLA_HAVE_NEON) && !defined(AUDIO_STRETCH_SCALAR)
   check_synthesis(2, false);
#if WSOLA_HAVE_NEON
   check_synthesis(4, false);
   check_synthesis(5, false);
   check_synthesis(7, false);
#endif
   check_synthesis(6, false);
   check_synthesis(8, false);
   check_synthesis(2, true);
   check_synthesis(4, true);
   check_synthesis(6, true);
   check_synthesis(8, true);
#endif
#ifdef ASTRETCH_AVX_TARGET
   check_float_batches();
#endif
   correlation_oracle();
   check_seed_at_wrap();
   for (r = 0; r < sizeof(rates) / sizeof(rates[0]); r++)
      for (ch = 0; ch < sizeof(channels) / sizeof(channels[0]); ch++)
         for (lane = 0; lane < 2; lane++)
         {
            audio_stretch_t *s = audio_stretch_new(rates[r], channels[ch], lane, 1);
            if (!s) return 2;
            for (head = 0; head < 7; head++)
               for (next = 0; next < 3; next++)
                  for (pattern = 0; pattern < 5; pattern++)
                  {
                     unsigned actual, expected;
                     s->head = head ? s->capacity - head : 0;
                     s->next = next * s->radius / 2;
                     if (head >= 3)
                        s->head = s->capacity - (s->next + s->radius + s->hop) + (head - 3);
                     if (head >= 5)
                        s->head = s->capacity - s->next - (head == 5 ? 1 : s->hop);
                     s->search_channels = pattern % 2 ? 1u << (s->channels - 1)
                        : ((1u << s->channels) - 1) & ~(s->channels > 3 ? 8u : 0u);
                     for (f = 0; f < s->capacity + s->hop; f++)
                        for (c = 0; c < s->channels; c++)
                        {
                           int16_t v = sample_value(pattern, f + c);
                           void *buffer = f < s->capacity ? (void*)(s + 1) : s->overlap;
                           unsigned at = (f < s->capacity ? f : f - s->capacity) * s->channels + c;
                           if (lane) ((float*)buffer)[at] = v / 32768.0f;
                           else ((int16_t*)buffer)[at] = v;
                        }
                     expected = search_oracle(s);
                     if (s->channels == 1)
                        memset(s->search, 0xa5, (s->hop - 1) * s->frame_bytes);
                     actual = astretch_search(s);
                     if (s->channels == 1 && (head == 0 || head == 3 || head == 4))
                     {
                        size_t i;
                        for (i = head == 4 ? s->frame_bytes : 0; i < (s->hop - 1) * s->frame_bytes; i++)
                           if (((unsigned char*)s->search)[i] != 0xa5)
                           {
                              failures++;
                              break;
                           }
                     }
                     cases++;
                     if (actual != expected)
                     {
                        if (failures < 10) printf("search mismatch: rate=%u channels=%u float=%u pattern=%u head=%u next=%u expected=%u got=%u\n",
                              rates[r], s->channels, lane, pattern, s->head, s->next, expected, actual);
                        failures++;
                     }
                  }
            audio_stretch_free(s);
         }
   printf("search oracle: %u cases, %u failures\n", cases, failures);
   return failures ? 1 : 0;
}
