/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (test_dir_list_sort.c).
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

/* dir_list_sort() and dir_list_sort_ignore_ext() leave out the folder
 * path every entry shares, and compare equal bytes without folding
 * case. Both must give exactly the order the plain comparators gave:
 * the same qsort sees the same answer to every compare, so even
 * entries that compare equal end up in the same places. The plain
 * comparators are kept here as they were, as the reference. */

#include <check.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lists/dir_list.h>
#include <lists/string_list.h>

#define SUITE_NAME "dir_list_sort"

static int ref_casecmp(const char *s1, const char *s2, size_t n)
{
   for (; n; n--)
   {
      int c1 = tolower((unsigned char)*s1);
      int c2 = tolower((unsigned char)*s2);
      if (c1 != c2)
         return c1 - c2;
      if (c1 == '\0')
         return 0;
      s1++;
      s2++;
   }
   return 0;
}

static const char *ref_ext_dot(const char *path)
{
   const char *last_slash = strrchr(path, '/');
   const char *start      = last_slash ? last_slash + 1 : path;
   const char *dot        = strrchr(start, '.');
   return dot ? dot : path + strlen(path);
}

static int ref_cmp_plain(const struct string_list_elem *a,
      const struct string_list_elem *b)
{
   return ref_casecmp(a->data, b->data, (size_t)-1);
}

static int ref_cmp_noext(const struct string_list_elem *a,
      const struct string_list_elem *b)
{
   const char *ea = ref_ext_dot(a->data);
   const char *eb = ref_ext_dot(b->data);
   size_t la      = (size_t)(ea - a->data);
   size_t lb      = (size_t)(eb - b->data);
   int rv         = ref_casecmp(a->data, b->data, la < lb ? la : lb);
   if (rv != 0)
      return rv;
   if (la != lb)
      return (la < lb) ? -1 : 1;
   return 0;
}

static int ref_dir(const void *a_, const void *b_)
{
   const struct string_list_elem *a = (const struct string_list_elem*)a_;
   const struct string_list_elem *b = (const struct string_list_elem*)b_;
   if (a->attr.i != b->attr.i)
      return b->attr.i - a->attr.i;
   return ref_cmp_plain(a, b);
}

static int ref_dir_noext(const void *a_, const void *b_)
{
   const struct string_list_elem *a = (const struct string_list_elem*)a_;
   const struct string_list_elem *b = (const struct string_list_elem*)b_;
   if (a->attr.i != b->attr.i)
      return b->attr.i - a->attr.i;
   return ref_cmp_noext(a, b);
}

static int ref_plain(const void *a, const void *b)
{
   return ref_cmp_plain((const struct string_list_elem*)a,
         (const struct string_list_elem*)b);
}

static int ref_noext_plain(const void *a, const void *b)
{
   return ref_cmp_noext((const struct string_list_elem*)a,
         (const struct string_list_elem*)b);
}

static uint32_t rng;
static unsigned rnd(unsigned n)
{
   rng = rng * 1664525u + 1013904223u;
   return (rng >> 8) % n;
}

/* Folders that are shared whole, shared in part, by a name prefix
 * only (a dot in it, so the extension rule is tested), or not at all;
 * names with case-only differences, dots, repeats and no name */
static void fill(struct string_list *list, unsigned kind, unsigned n)
{
   static const char *dirs[] = { "/mnt/roms/", "/mnt/roms/sub/",
      "/mnt/Roms/", "/mnt/roms.old/" };
   static const char *names[] = { "game", "Game", "GAME", "game.v1",
      "a.b.c", "zeta", "Alpha", "alpha", "", ".hidden", "x.SFC", "x.sfc",
      "Game.v1", "b", "\xc3\x89t\xc3\xa9", "\xc3\xa9t\xc3\xa9", "~z" };
   unsigned i;
   union string_list_elem_attr attr;
   for (i = 0; i < n; i++)
   {
      char path[256];
      const char *dir;
      switch (kind)
      {
         case 0:  dir = dirs[0]; break;
         case 1:  dir = dirs[rnd(2)]; break;
         case 2:  dir = dirs[rnd(4)]; break;
         case 3:  dir = "/mnt/roms/Game.v"; break;
         case 5:  dir = "/mnt/roms/Shared title - "; break;
         case 6:  dir = i < 2 ? "/mnt/roms/Shared title - "
                              : "/mnt/roms/Shared track - "; break;
         default: dir = ""; break;
      }
      snprintf(path, sizeof(path), "%s%s%s%u%s", dir,
            names[rnd(sizeof(names) / sizeof(names[0]))],
            rnd(3) ? "" : " ", rnd(4), rnd(2) ? ".zip" : (rnd(2) ? ".Bin" : ""));
      attr.i = rnd(3) ? 2 : 1;
      string_list_append(list, path, attr);
   }
}

static void check_same(const struct string_list *got,
      const struct string_list *want, const char *what, unsigned kind)
{
   size_t i;
   ck_assert_uint_eq(got->size, want->size);
   for (i = 0; i < got->size; i++)
   {
      ck_assert_msg(got->elems[i].data == want->elems[i].data,
            "%s, kind %u: entry %u is \"%s\", wanted \"%s\"", what, kind,
            (unsigned)i, got->elems[i].data, want->elems[i].data);
   }
}

/* The same strings in both lists, so the order compares by pointer */
static void run(unsigned kind, unsigned n)
{
   struct string_list got, want;
   size_t i;
   unsigned mode;
   for (mode = 0; mode < 3; mode++)
   {
      string_list_initialize(&got);
      fill(&got, kind, n);
      want.elems = (struct string_list_elem*)malloc(
            got.size * sizeof(*want.elems));
      ck_assert_ptr_nonnull(want.elems);
      memcpy(want.elems, got.elems, got.size * sizeof(*want.elems));
      want.size = got.size;
      want.cap  = 0;
      switch (mode)
      {
         case 0:
            qsort(want.elems, want.size, sizeof(*want.elems), ref_dir);
            dir_list_sort(&got, true);
            break;
         case 1:
            qsort(want.elems, want.size, sizeof(*want.elems), ref_plain);
            dir_list_sort(&got, false);
            break;
         default:
            qsort(want.elems, want.size, sizeof(*want.elems), ref_dir_noext);
            dir_list_sort_ignore_ext(&got, true);
            break;
      }
      check_same(&got, &want, mode == 0 ? "dir first"
            : mode == 1 ? "plain" : "ignore ext", kind);
      for (i = 0; i < got.size; i++)
         ck_assert_ptr_nonnull(strstr(got.elems[i].data,
               kind == 0 ? "/mnt/roms/" : ""));
      free(want.elems);
      string_list_deinitialize(&got);
   }
}

START_TEST(test_sort_matches_plain)
{
   unsigned kind, round;
   struct string_list empty = { 0 };
   dir_list_sort(&empty, false);
   dir_list_sort_ignore_ext(&empty, true);
   ck_assert_uint_eq(empty.size, 0);
   /* Exercise both sides of the direct comparison thresholds with
    * a shared folder and title. check_same also checks restoration. */
   for (round = 2; round <= 7; round++)
      run(5, round);
   for (kind = 0; kind < 7; kind++)
      for (round = 0; round < 40; round++)
      {
         rng = kind * 1000u + round + 1;
         run(kind, 1 + rnd(300));
      }
}
END_TEST

static bool no_budget(void *ud) { (void)ud; return false; }

/* The keys' comparators answer every pair as the plain ones do, and
 * freeing the keys puts each entry's name back wherever the entries
 * have moved to */
START_TEST(test_keys_match_plain)
{
   unsigned kind, round;
   for (kind = 0; kind < 7; kind++)
      for (round = 0; round < 10; round++)
      {
         struct string_list list;
         struct string_list_elem *names;
         dir_list_sort_keys_t *keys;
         size_t i, j, n, shift;
         unsigned mode;
         rng = kind * 7000u + round + 1;
         string_list_initialize(&list);
         fill(&list, kind, 2 + rnd(120));
         n     = list.size;
         names = (struct string_list_elem*)malloc(n * sizeof(*names));
         ck_assert_ptr_nonnull(names);
         shift = dir_list_sort_shift(&list);
         memcpy(names, list.elems, n * sizeof(*names));
         keys = NULL;
         for (mode = 0; mode < 8; mode++)
         {
            unsigned order = mode & 3;
            dir_list_sort_cmp_t kc = dir_list_sort_keys_cmp(order & 1,
                  mode < 4 && (order & 2) != 0);
            int (*rc)(const void*, const void*) = order == 0 ? ref_plain
               : order == 1 ? ref_dir : order == 2 ? ref_noext_plain
               : ref_dir_noext;
            /* Dual-purpose keys first, then dedicated names and stems. */
            if (mode == 0 || mode == 4 || mode == 6)
            {
               unsigned steps = 0;
               dir_list_sort_keys_free(&list, keys);
               keys = mode == 0 ? dir_list_sort_keys_new(&list)
                  : dir_list_sort_keys_new_for_sort(&list, mode == 6);
               ck_assert_ptr_nonnull(keys);
               while (!dir_list_sort_keys_fill(&list, keys, no_budget, NULL))
                  steps++;
               ck_assert_uint_eq(steps, (unsigned)((n - 1) / 64));
            }
            for (i = 0; i < n; i++)
               for (j = 0; j < n; j++)
               {
                  int k = kc(&list.elems[i], &list.elems[j]);
                  int r = rc(&names[i], &names[j]);
                  ck_assert_msg((k > 0) == (r > 0) && (k < 0) == (r < 0),
                        "mode %u: \"%s\" vs \"%s\" %d, wanted %d", mode,
                        names[i].data, names[j].data, k, r);
               }
         }
         /* Shuffled while keyed, as a stopped sort leaves them */
         for (i = n - 1; i > 0; i--)
         {
            struct string_list_elem t;
            j = rnd((unsigned)i + 1);
            t             = list.elems[i];
            list.elems[i] = list.elems[j];
            list.elems[j] = t;
            t             = names[i];
            names[i]      = names[j];
            names[j]      = t;
         }
         dir_list_sort_keys_free(&list, keys);
         for (i = 0; i < n; i++)
            ck_assert_ptr_eq(list.elems[i].data, names[i].data);
         dir_list_sort_unshift(&list, shift);
         free(names);
         string_list_deinitialize(&list);
      }
   /* Freed part way through making them: the names come back */
   {
      struct string_list list;
      dir_list_sort_keys_t *keys;
      char **names;
      size_t i;
      rng = 99;
      string_list_initialize(&list);
      fill(&list, 2, 200);
      names = (char**)malloc(list.size * sizeof(*names));
      ck_assert_ptr_nonnull(names);
      for (i = 0; i < list.size; i++)
         names[i] = list.elems[i].data;
      keys = dir_list_sort_keys_new(&list);
      ck_assert(!dir_list_sort_keys_fill(&list, keys, no_budget, NULL));
      ck_assert(list.elems[0].data != names[0]);
      ck_assert(list.elems[100].data == names[100]);
      dir_list_sort_keys_free(&list, keys);
      for (i = 0; i < list.size; i++)
         ck_assert_ptr_eq(list.elems[i].data, names[i]);
      free(names);
      string_list_deinitialize(&list);
   }
   ck_assert_ptr_null(dir_list_sort_keys_new(NULL));
   dir_list_sort_keys_free(NULL, NULL);
}
END_TEST

START_TEST(test_shift_round_trip)
{
   struct string_list list;
   union string_list_elem_attr attr;
   size_t shift;
   attr.i = 0;
   string_list_initialize(&list);
   string_list_append(&list, "/a/b/one", attr);
   string_list_append(&list, "/a/b/two", attr);
   string_list_append(&list, "/a/bc/three", attr);
   /* The folder both share ends at the separator before "b" */
   shift = dir_list_sort_shift(&list);
   ck_assert_uint_eq(shift, 3);
   ck_assert_str_eq(list.elems[0].data, "b/one");
   ck_assert_str_eq(list.elems[2].data, "bc/three");
   dir_list_sort_unshift(&list, shift);
   ck_assert_str_eq(list.elems[2].data, "/a/bc/three");
   string_list_deinitialize(&list);

   /* Nothing shared, one entry, none: nothing moves */
   string_list_initialize(&list);
   string_list_append(&list, "x/one", attr);
   string_list_append(&list, "y/two", attr);
   ck_assert_uint_eq(dir_list_sort_shift(&list), 0);
   string_list_deinitialize(&list);
   string_list_initialize(&list);
   string_list_append(&list, "/only/one", attr);
   ck_assert_uint_eq(dir_list_sort_shift(&list), 0);
   string_list_deinitialize(&list);
   ck_assert_uint_eq(dir_list_sort_shift(NULL), 0);
}
END_TEST

static Suite *create_suite(void)
{
   Suite *s = suite_create(SUITE_NAME);
   TCase *tc_core = tcase_create("Core");
   tcase_add_test(tc_core, test_sort_matches_plain);
   tcase_add_test(tc_core, test_keys_match_plain);
   tcase_add_test(tc_core, test_shift_round_trip);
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
