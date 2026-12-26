/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (retro_msort.h).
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

#ifndef __LIBRETRO_SDK_RETRO_MSORT_H
#define __LIBRETRO_SDK_RETRO_MSORT_H

#include <stddef.h>

#include <boolean.h>
#include <retro_common_api.h>

RETRO_BEGIN_DECLS

/* A sort that can stop and go on later, for a caller that must not
 * hold a frame for a large array: fixed-length runs are qsorted, then
 * merged bottom-up, pairs of runs at a time, with a budget consulted
 * between runs and every batch of merged elements. Merging takes the
 * earlier run's element on a tie, so elements that compare equal keep
 * the order the runs left them in.
 *
 * retro_msort_new() sorts @count elements of @size bytes at @base by
 * @cmp; @run_len and @batch are the qsorted run length and the
 * elements merged between budget checks (0 for 2048 and 1024). NULL
 * when out of memory: qsort() the array instead.
 *
 * retro_msort_step() sorts, consulting @budget_cb between slices of
 * the work (at least one a call; NULL for none): 1 when @base is
 * sorted, 0 to be called again. @base must not be touched in between.
 *
 * retro_msort_free() frees the sort, done or not. Stopped part way,
 * @base still holds every element exactly once, in some order. */
typedef struct retro_msort retro_msort_t;

retro_msort_t *retro_msort_new(void *base, size_t count, size_t size,
      int (*cmp)(const void *a, const void *b),
      size_t run_len, size_t batch);

int retro_msort_step(retro_msort_t *s,
      bool (*budget_cb)(void *userdata), void *userdata);

/* Like retro_msort_step(), but consume *sort and set it to NULL on
 * completion. If the sorted rows end up in scratch, transfer that
 * malloc allocation to *result instead of copying back. The caller
 * then owns both arrays and must discard the original storage without
 * freeing individual rows. Otherwise *result is NULL. On a yield the
 * sort remains cancellable with retro_msort_free(). */
int retro_msort_step_take(retro_msort_t **sort, void **result,
      bool (*budget_cb)(void *userdata), void *userdata);

void retro_msort_free(retro_msort_t *s);

/* Cancel without restoring base. Only for callers discarding base
 * wholesale, without inspecting or destroying its individual elements. */
void retro_msort_discard(retro_msort_t *s);

RETRO_END_DECLS

#endif
