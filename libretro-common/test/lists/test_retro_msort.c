/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (test_retro_msort.c).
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

/* retro_msort: a sort that stops and goes on, against qsort. The keys
 * carry their first position, so the order is total and both sorts
 * must give the same array; stopped part way and freed, the array
 * still holds every element once. Sizes: one word, the two-word fast
 * path, and an odd size through memcpy. */

#include <check.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lists/retro_msort.h>

#define SUITE_NAME "retro_msort"

typedef struct { uint32_t key; uint32_t pos; } elem8_t;
typedef struct { void *key; size_t pos; } elem16_t;
typedef struct { uint32_t key; uint32_t pos; char pad[13]; } elem21_t;

static uint32_t rng;
static unsigned rnd(unsigned n)
{
   rng = rng * 1664525u + 1013904223u;
   return (rng >> 8) % n;
}

static int cmp8(const void *a_, const void *b_)
{
   const elem8_t *a = (const elem8_t*)a_, *b = (const elem8_t*)b_;
   if (a->key != b->key)
      return a->key < b->key ? -1 : 1;
   return a->pos < b->pos ? -1 : (a->pos > b->pos);
}

static int cmp16(const void *a_, const void *b_)
{
   const elem16_t *a = (const elem16_t*)a_, *b = (const elem16_t*)b_;
   if (a->key != b->key)
      return (uintptr_t)a->key < (uintptr_t)b->key ? -1 : 1;
   return a->pos < b->pos ? -1 : (a->pos > b->pos);
}

static int cmp21(const void *a_, const void *b_)
{
   elem21_t a, b;
   memcpy(&a, a_, sizeof(a));
   memcpy(&b, b_, sizeof(b));
   if (a.key != b.key)
      return a.key < b.key ? -1 : 1;
   return a.pos < b.pos ? -1 : (a.pos > b.pos);
}

static bool budget_random(void *ud)
{
   (void)ud;
   return rnd(4) != 0;
}

static bool budget_never(void *ud)
{
   (void)ud;
   return false;
}

/* Fills @n elements of @size with keys from a small range (ties) */
static void *make(size_t n, size_t size)
{
   size_t i;
   unsigned char *base = (unsigned char*)malloc(n ? n * size : 1);
   ck_assert_ptr_nonnull(base);
   for (i = 0; i < n; i++)
   {
      unsigned char *e = base + i * size;
      uint32_t key     = rnd(n / 3 + 2);
      memset(e, (int)(i & 0xff), size);
      if (size == sizeof(elem16_t))
      {
         elem16_t v;
         v.key = (void*)(uintptr_t)(key + 1);
         v.pos = i;
         memcpy(e, &v, sizeof(v));
      }
      else
      {
         elem8_t v;
         v.key = key;
         v.pos = (uint32_t)i;
         memcpy(e, &v, sizeof(v));
      }
   }
   return base;
}

static void run(size_t n, size_t size, int (*cmp)(const void*, const void*),
      size_t run_len, size_t batch)
{
   unsigned char *got  = (unsigned char*)make(n, size);
   unsigned char *want = (unsigned char*)malloc(n ? n * size : 1);
   retro_msort_t *s;
   unsigned calls = 0;
   memcpy(want, got, n * size);
   qsort(want, n, size, cmp);
   s = retro_msort_new(got, n, size, cmp, run_len, batch);
   ck_assert_ptr_nonnull(s);
   while (!retro_msort_step(s, budget_random, NULL))
      ck_assert_uint_lt(++calls, 1000000);
   /* Done: further steps change nothing */
   ck_assert_int_eq(retro_msort_step(s, budget_random, NULL), 1);
   retro_msort_free(s);
   ck_assert_msg(!memcmp(got, want, n * size),
         "size %u count %u run %u batch %u: differs from qsort",
         (unsigned)size, (unsigned)n, (unsigned)run_len, (unsigned)batch);
   free(got);
   free(want);
}

START_TEST(test_msort_matches_qsort)
{
   static const size_t counts[] = { 0, 1, 2, 3, 7, 8, 9, 31, 32, 33, 100,
      255, 1000, 4099 };
   static const size_t runs[] = { 1, 2, 8, 0 };
   size_t c, r;
   rng = 12345;
   for (c = 0; c < sizeof(counts) / sizeof(counts[0]); c++)
      for (r = 0; r < sizeof(runs) / sizeof(runs[0]); r++)
      {
         run(counts[c], sizeof(elem8_t),  cmp8,  runs[r], 3);
         run(counts[c], sizeof(elem16_t), cmp16, runs[r], 1);
         run(counts[c], 3 * sizeof(void*), cmp8, runs[r], 7);
         run(counts[c], sizeof(elem21_t), cmp21, runs[r], 0);
      }
}
END_TEST

/* Freed after every number of steps: the array holds what it held */
START_TEST(test_msort_abandoned)
{
   size_t n = 300, stop;
   rng = 777;
   for (stop = 0; stop < 200; stop++)
   {
      unsigned char *got  = (unsigned char*)make(n, sizeof(elem16_t));
      unsigned char *want = (unsigned char*)malloc(n * sizeof(elem16_t));
      retro_msort_t *s;
      size_t k;
      int done = 0;
      memcpy(want, got, n * sizeof(elem16_t));
      s = retro_msort_new(got, n, sizeof(elem16_t), cmp16, 8, 5);
      ck_assert_ptr_nonnull(s);
      for (k = 0; k < stop && !done; k++)
         done = retro_msort_step(s, budget_never, NULL);
      retro_msort_free(s);
      /* Same elements: sorted, both are the same array */
      qsort(got,  n, sizeof(elem16_t), cmp16);
      qsort(want, n, sizeof(elem16_t), cmp16);
      ck_assert_msg(!memcmp(got, want, n * sizeof(elem16_t)),
            "stopped after %u steps: elements lost or doubled",
            (unsigned)stop);
      free(got);
      free(want);
      if (done)
         break;
   }
   ck_assert(stop > 20);
}
END_TEST

START_TEST(test_msort_run_boundaries)
{
   elem8_t rows[] = {
      {3, 0}, {1, 0}, {2, 0}, {6, 0}, {4, 0}, {5, 0}, {7, 0}
   };
   retro_msort_t *s;
   unsigned i, yields = 0;

   /* Three locally disordered runs already line up after qsort. */
   s = retro_msort_new(rows, 7, sizeof(*rows), cmp8, 3, 2);
   ck_assert_ptr_nonnull(s);
   while (!retro_msort_step(s, budget_never, NULL))
      yields++;
   retro_msort_free(s);
   ck_assert_uint_eq(yields, 2);
   for (i = 0; i < 7; i++)
      ck_assert_uint_eq(rows[i].key, i + 1);

   /* Only the last boundary is out of order. The unpaired row
    * moves to the front, leaving a long tail across three batches. */
   rows[6].key = 0;
   yields = 0;
   s = retro_msort_new(rows, 7, sizeof(*rows), cmp8, 3, 2);
   ck_assert_ptr_nonnull(s);
   while (!retro_msort_step(s, budget_never, NULL))
      yields++;
   retro_msort_free(s);
   /* Three run checks and three merge batches. The first six rows
    * form a single run without a separate merge pass. */
   ck_assert_uint_eq(yields, 6);
   for (i = 0; i < 7; i++)
      ck_assert_uint_eq(rows[i].key, i);
}
END_TEST

START_TEST(test_msort_wide_runs)
{
   unsigned i, pass;
   for (pass = 0; pass < 2; pass++)
   {
      elem8_t rows[12], want[12];
      retro_msort_t *s;
      /* Four-row groups line up with a doubled run. Moving the
       * second break to row six requires the original width. */
      for (i = 0; i < 12; i++)
      {
         rows[i].key = pass && i >= 6 ? i - 6 : i % 4;
         rows[i].pos = i;
      }
      memcpy(want, rows, sizeof(rows));
      qsort(want, 12, sizeof(*want), cmp8);
      s = retro_msort_new(rows, 12, sizeof(*rows), cmp8, 2, 1);
      ck_assert_ptr_nonnull(s);
      while (!retro_msort_step(s, budget_never, NULL))
         ;
      retro_msort_free(s);
      ck_assert(!memcmp(rows, want, sizeof(rows)));
   }
}
END_TEST

/* A single merge ends in scratch, two end in the original array.
 * Both arrays must remain independently releasable after a handoff. */
START_TEST(test_msort_take)
{
   unsigned pass;
   for (pass = 0; pass < 3; pass++)
   {
      unsigned i, n = pass == 1 ? 8 : 4;
      elem8_t *base = (elem8_t*)malloc(n * sizeof(*base));
      elem8_t *rows;
      void *result;
      retro_msort_t *s;
      ck_assert_ptr_nonnull(base);
      for (i = 0; i < n; i++)
      {
         base[i].key = pass == 2 ? i : n - 1 - i;
         base[i].pos = i;
      }
      s = retro_msort_new(base, n, sizeof(*base), cmp8, 2, 1);
      ck_assert_ptr_nonnull(s);
      while (!retro_msort_step_take(&s, &result, budget_never, NULL))
      {
         ck_assert_ptr_nonnull(s);
         ck_assert_ptr_null(result);
      }
      ck_assert_ptr_null(s);
      ck_assert((result != NULL) == (pass == 0));
      rows = result ? (elem8_t*)result : base;
      for (i = 0; i < n; i++)
         ck_assert_uint_eq(rows[i].key, i);
      free(base);
      free(result);
   }
}
END_TEST

START_TEST(test_msort_refuses)
{
   int x = 0;
   ck_assert_ptr_null(retro_msort_new(&x, 1, 0, cmp8, 0, 0));
   ck_assert_ptr_null(retro_msort_new(&x, 1, 4, NULL, 0, 0));
   ck_assert_ptr_null(retro_msort_new(NULL, 1, 4, cmp8, 0, 0));
   ck_assert_ptr_null(retro_msort_new(&x, (size_t)-1, 16, cmp8, 0, 0));
   /* The scratch alone fits, but adding the sort state would wrap. */
   ck_assert_ptr_null(retro_msort_new(&x, (size_t)-1, 1, cmp8, 0, 0));
   ck_assert_int_eq(retro_msort_step(NULL, NULL, NULL), 1);
   retro_msort_free(NULL);
}
END_TEST

static Suite *create_suite(void)
{
   Suite *s = suite_create(SUITE_NAME);
   TCase *tc_core = tcase_create("Core");
   tcase_add_test(tc_core, test_msort_matches_qsort);
   tcase_add_test(tc_core, test_msort_abandoned);
   tcase_add_test(tc_core, test_msort_run_boundaries);
   tcase_add_test(tc_core, test_msort_wide_runs);
   tcase_add_test(tc_core, test_msort_take);
   tcase_add_test(tc_core, test_msort_refuses);
   suite_add_tcase(s, tc_core);
   return s;
}

int main(void)
{
   int num_fail;
   Suite *s = create_suite();
   SRunner *sr = srunner_create(s);
   srunner_run_all(sr, CK_NORMAL);
   num_fail = srunner_ntests_failed(sr);
   srunner_free(sr);
   return (num_fail == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
