/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (retro_msort.c).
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

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include <lists/retro_msort.h>

#define RETRO_MSORT_RUN   2048
#define RETRO_MSORT_BATCH 1024

/* Two-word key-and-index records. */
typedef struct retro_msort_pair
{
   void *msort_a;
   void *msort_b;
} retro_msort_pair_t;

struct retro_msort
{
   unsigned char *msort_base;
   unsigned char *msort_scratch;
   int (*msort_cmp)(const void *a, const void *b);
   size_t msort_count;
   size_t msort_size;
   size_t msort_run;
   size_t msort_batch;
   size_t msort_run_pos;    /* runs: next run's start */
   size_t msort_width;      /* merge: the runs' width this pass */
   size_t msort_pair;       /* merge: the pair being merged */
   size_t msort_a_pos;      /* merge: cursors in the pair */
   size_t msort_b_pos;
   size_t msort_o_pos;
   bool msort_merging;
   bool msort_from_scratch; /* which array this pass reads */
   bool msort_done;
};

retro_msort_t *retro_msort_new(void *base, size_t count, size_t size,
      int (*cmp)(const void *a, const void *b),
      size_t run_len, size_t batch)
{
   struct msort_alignment { char pad; retro_msort_t state; };
   const size_t align = offsetof(struct msort_alignment, state);
   size_t offset = 0;
   unsigned char *storage;
   retro_msort_t *s;

   if (!size || !cmp || (count && !base)
         || (count && size > (size_t)-1 / count))
      return NULL;

   /* Keep scratch at the malloc address for arbitrary element alignment.
    * The state follows it, or stands alone for a single qsort run. */
   if (!run_len)
      run_len = RETRO_MSORT_RUN;
   if (count > run_len)
   {
      size_t bytes = count * size;
      if (bytes > (size_t)-1 - sizeof(*s) - (align - 1))
         return NULL;
      offset = (bytes + align - 1) / align * align;
   }
   if (!(storage = (unsigned char*)malloc(offset + sizeof(*s))))
      return NULL;
   s = (retro_msort_t*)(storage + offset);
   memset(s, 0, sizeof(*s));
   s->msort_scratch = storage;
   s->msort_base    = (unsigned char*)base;
   s->msort_cmp     = cmp;
   s->msort_count   = count;
   s->msort_size    = size;
   s->msort_run     = run_len;
   s->msort_batch   = batch ? batch : RETRO_MSORT_BATCH;
   return s;
}

static void retro_msort_copy(const retro_msort_t *s, unsigned char *dst,
      size_t d, const unsigned char *src, size_t i)
{
   if (s->msort_size == sizeof(retro_msort_pair_t))
      memcpy(dst + d * sizeof(retro_msort_pair_t),
            src + i * sizeof(retro_msort_pair_t), sizeof(retro_msort_pair_t));
   /* Let the compiler inline copies of three-word string list rows. */
   else if (s->msort_size == 3 * sizeof(void*))
      memcpy(dst + d * (3 * sizeof(void*)), src + i * (3 * sizeof(void*)),
            3 * sizeof(void*));
   else
      memcpy(dst + d * s->msort_size, src + i * s->msort_size,
            s->msort_size);
}

static int retro_msort_step_internal(retro_msort_t *s, void **result,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   size_t n;
   size_t size;

   if (!s || s->msort_done)
      return 1;
   n    = s->msort_count;
   size = s->msort_size;

   if (!s->msort_merging)
   {
      /* qsort fixed-length runs in place; each run is bounded work */
      while (s->msort_run_pos < n)
      {
         size_t run = n - s->msort_run_pos;
         if (run > s->msort_run)
            run = s->msort_run;
         qsort(s->msort_base + s->msort_run_pos * size, run, size,
               s->msort_cmp);
         /* The first inverted boundary gives a wider starting run.
          * Keep it only if every later inversion also falls between
          * runs of that width. Otherwise use the original run size. */
         if (s->msort_run_pos && s->msort_width != s->msort_run)
         {
            const unsigned char *first = s->msort_base + s->msort_run_pos * size;
            if (s->msort_cmp(first - size, first) > 0)
            {
               if (!s->msort_width)
                  s->msort_width = s->msort_run_pos;
               else if (s->msort_run_pos % s->msort_width)
                  s->msort_width = s->msort_run;
            }
         }
         s->msort_run_pos += run;
         if (s->msort_run_pos < n && budget_cb && !budget_cb(userdata))
            return 0;
      }
      if (!s->msort_width)
      {
         s->msort_done = true;
         return 1;
      }
      s->msort_merging = true;
      if (budget_cb && !budget_cb(userdata))
         return 0;
   }

   /* Bottom-up merge passes, resumable at element granularity */
   for (;;)
   {
      const unsigned char *src = s->msort_from_scratch
         ? s->msort_scratch : s->msort_base;
      unsigned char *dst       = s->msort_from_scratch
         ? s->msort_base : s->msort_scratch;

      while (s->msort_pair < n)
      {
         size_t a_end = s->msort_pair + s->msort_width;
         size_t b_end = s->msort_pair + (s->msort_width << 1);

         if (a_end > n)
            a_end = n;
         if (b_end > n)
            b_end = n;

         /* Fresh pair: set the cursors */
         if (!s->msort_o_pos && !s->msort_a_pos && !s->msort_b_pos)
         {
            s->msort_a_pos = s->msort_pair;
            s->msort_b_pos = a_end;
            s->msort_o_pos = s->msort_pair;
            /* An ordered pair is one contiguous tail. Mark the left
             * run consumed and let the right cursor span both runs,
             * including across budget yields. */
            if (a_end < b_end && s->msort_cmp(src + (a_end - 1) * size,
                     src + a_end * size) <= 0)
            {
               s->msort_a_pos = a_end;
               s->msort_b_pos = s->msort_pair;
            }
         }

         while (s->msort_o_pos < b_end)
         {
            size_t count = b_end - s->msort_o_pos;
            size_t limit;
            if (count > s->msort_batch)
               count = s->msort_batch;
            limit = s->msort_o_pos + count;

            while (s->msort_o_pos < limit && s->msort_a_pos < a_end
                  && s->msort_b_pos < b_end)
            {
               if (s->msort_cmp(src + s->msort_a_pos * size,
                        src + s->msort_b_pos * size) <= 0)
                  retro_msort_copy(s, dst, s->msort_o_pos++, src,
                        s->msort_a_pos++);
               else
                  retro_msort_copy(s, dst, s->msort_o_pos++, src,
                        s->msort_b_pos++);
            }

            /* One run is exhausted. Copy the other up to the same
             * budget boundary, including an unpaired final run. */
            if (s->msort_o_pos < limit)
            {
               size_t *pos = s->msort_a_pos < a_end
                     ? &s->msort_a_pos : &s->msort_b_pos;
               size_t left = limit - s->msort_o_pos;
               memcpy(dst + s->msort_o_pos * size, src + *pos * size,
                     left * size);
               *pos += left;
               s->msort_o_pos = limit;
            }
            if (count == s->msort_batch && budget_cb && !budget_cb(userdata))
               return 0;
         }

         s->msort_pair  = b_end;
         s->msort_a_pos = 0;
         s->msort_b_pos = 0;
         s->msort_o_pos = 0;

         if (s->msort_pair < n && budget_cb && !budget_cb(userdata))
            return 0;
      }

      s->msort_from_scratch = !s->msort_from_scratch;
      s->msort_width      <<= 1;
      s->msort_pair         = 0;

      if (s->msort_width >= n)
      {
         if (s->msort_from_scratch)
         {
            if (result)
            {
               /* Scratch starts at the allocation base. The state at
                * its end is dead once the caller takes the array. */
               *result = s->msort_scratch;
               return 1;
            }
            memcpy(s->msort_base, s->msort_scratch, n * size);
         }
         s->msort_from_scratch = false;
         s->msort_done         = true;
         return 1;
      }

      if (budget_cb && !budget_cb(userdata))
         return 0;
   }
}

int retro_msort_step(retro_msort_t *s,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   return retro_msort_step_internal(s, NULL, budget_cb, userdata);
}

int retro_msort_step_take(retro_msort_t **sort, void **result,
      bool (*budget_cb)(void *userdata), void *userdata)
{
   *result = NULL;
   if (!retro_msort_step_internal(*sort, result, budget_cb, userdata))
      return 0;
   if (!*result)
      retro_msort_free(*sort);
   *sort = NULL;
   return 1;
}

void retro_msort_free(retro_msort_t *s)
{
   if (!s)
      return;
   /* A pass stopped while writing back into the caller's array left
    * it half overwritten; the pass's source holds every element
    * exactly once */
   if (s->msort_merging && s->msort_from_scratch && !s->msort_done)
      memcpy(s->msort_base, s->msort_scratch,
            s->msort_count * s->msort_size);
   free(s->msort_scratch);
}

void retro_msort_discard(retro_msort_t *s)
{
   if (s)
      free(s->msort_scratch);
}
