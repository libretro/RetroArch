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

/* dir_paths_sort() and dir_paths_sort_ignore_ext() leave out the folder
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

#define SUITE_NAME "dir_paths_sort"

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

static int ref_cmp_plain(const struct dir_listing_entry *a,
      const struct dir_listing_entry *b)
{
   return ref_casecmp(a->name, b->name, (size_t)-1);
}

static int ref_cmp_noext(const struct dir_listing_entry *a,
      const struct dir_listing_entry *b)
{
   const char *ea = ref_ext_dot(a->name);
   const char *eb = ref_ext_dot(b->name);
   size_t la      = (size_t)(ea - a->name);
   size_t lb      = (size_t)(eb - b->name);
   int rv         = ref_casecmp(a->name, b->name, la < lb ? la : lb);
   if (rv != 0)
      return rv;
   if (la != lb)
      return (la < lb) ? -1 : 1;
   return 0;
}

static int ref_dir(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   if (a->type != b->type)
      return b->type - a->type;
   return ref_cmp_plain(a, b);
}

static int ref_dir_noext(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   if (a->type != b->type)
      return b->type - a->type;
   return ref_cmp_noext(a, b);
}

static int ref_plain(const void *a, const void *b)
{
   return ref_cmp_plain((const struct dir_listing_entry*)a,
         (const struct dir_listing_entry*)b);
}

static int ref_noext_plain(const void *a, const void *b)
{
   return ref_cmp_noext((const struct dir_listing_entry*)a,
         (const struct dir_listing_entry*)b);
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
static void fill(struct dir_listing *list, unsigned kind, unsigned n)
{
   static const char *dirs[] = { "/mnt/roms/", "/mnt/roms/sub/",
      "/mnt/Roms/", "/mnt/roms.old/" };
   static const char *names[] = { "game", "Game", "GAME", "game.v1",
      "a.b.c", "zeta", "Alpha", "alpha", "", ".hidden", "x.SFC", "x.sfc",
      "Game.v1", "b", "\xc3\x89t\xc3\xa9", "\xc3\xa9t\xc3\xa9", "~z" };
   unsigned i;
   int type;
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
      type = rnd(3) ? 2 : 1;
      dir_listing_add(list, path, strlen(path), type);
   }
}

static void check_same(const struct dir_listing *got,
      const struct dir_listing *want, const char *what, unsigned kind)
{
   size_t i;
   ck_assert_uint_eq(got->size, want->size);
   for (i = 0; i < got->size; i++)
   {
      ck_assert_msg(got->entries[i].name == want->entries[i].name,
            "%s, kind %u: entry %u is \"%s\", wanted \"%s\"", what, kind,
            (unsigned)i, got->entries[i].name, want->entries[i].name);
   }
}

/* The same strings in both lists, so the order compares by pointer */
static void run(unsigned kind, unsigned n)
{
   struct dir_listing got, want;
   size_t i;
   unsigned mode;
   for (mode = 0; mode < 3; mode++)
   {
      memset(&got, 0, sizeof(got));
      fill(&got, kind, n);
      want.entries = (struct dir_listing_entry*)malloc(
            got.size * sizeof(*want.entries));
      ck_assert_ptr_nonnull(want.entries);
      memcpy(want.entries, got.entries, got.size * sizeof(*want.entries));
      want.size = got.size;
      want.capacity  = 0;
      switch (mode)
      {
         case 0:
            qsort(want.entries, want.size, sizeof(*want.entries), ref_dir);
            dir_paths_sort(&got, true);
            break;
         case 1:
            qsort(want.entries, want.size, sizeof(*want.entries), ref_plain);
            dir_paths_sort(&got, false);
            break;
         default:
            qsort(want.entries, want.size, sizeof(*want.entries), ref_dir_noext);
            dir_paths_sort_ignore_ext(&got, true);
            break;
      }
      check_same(&got, &want, mode == 0 ? "dir first"
            : mode == 1 ? "plain" : "ignore ext", kind);
      for (i = 0; i < got.size; i++)
         ck_assert_ptr_nonnull(strstr(got.entries[i].name,
               kind == 0 ? "/mnt/roms/" : ""));
      free(want.entries);
      dir_listing_clear(&got);
   }
}

START_TEST(test_sort_matches_plain)
{
   unsigned kind, round;
   struct dir_listing empty = { 0 };
   dir_paths_sort(&empty, false);
   dir_paths_sort_ignore_ext(&empty, true);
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
         struct dir_listing list;
         struct dir_listing_entry *names;
         dir_list_sort_keys_t *keys;
         size_t i, j, n, shift;
         unsigned mode;
         rng = kind * 7000u + round + 1;
         memset(&list, 0, sizeof(list));
         fill(&list, kind, 2 + rnd(120));
         n     = list.size;
         names = (struct dir_listing_entry*)malloc(n * sizeof(*names));
         ck_assert_ptr_nonnull(names);
         shift = dir_paths_sort_shift(&list);
         memcpy(names, list.entries, n * sizeof(*names));
         keys = NULL;
         for (mode = 0; mode < 8; mode++)
         {
            unsigned order = mode & 3;
            dir_list_sort_cmp_t kc = dir_paths_sort_keys_cmp(order & 1,
                  mode < 4 && (order & 2) != 0);
            int (*rc)(const void*, const void*) = order == 0 ? ref_plain
               : order == 1 ? ref_dir : order == 2 ? ref_noext_plain
               : ref_dir_noext;
            /* Dual-purpose keys first, then dedicated names and stems. */
            if (mode == 0 || mode == 4 || mode == 6)
            {
               unsigned steps = 0;
               dir_paths_sort_keys_free(&list, keys);
               keys = mode == 0 ? dir_paths_sort_keys_new(&list)
                  : dir_paths_sort_keys_new_for_sort(&list, mode == 6);
               ck_assert_ptr_nonnull(keys);
               while (!dir_paths_sort_keys_fill(&list, keys, no_budget, NULL))
                  steps++;
               ck_assert_uint_eq(steps, (unsigned)((n - 1) / 64));
            }
            for (i = 0; i < n; i++)
               for (j = 0; j < n; j++)
               {
                  int k = kc(&list.entries[i], &list.entries[j]);
                  int r = rc(&names[i], &names[j]);
                  /* Check records a location even for a passing assertion.
                   * Only report mismatches in this all-pairs loop. */
                  if ((k > 0) != (r > 0) || (k < 0) != (r < 0))
                     ck_abort_msg("mode %u: \"%s\" vs \"%s\" %d, wanted %d",
                           mode, names[i].name, names[j].name, k, r);
               }
         }
         /* Shuffled while keyed, as a stopped sort leaves them */
         for (i = n - 1; i > 0; i--)
         {
            struct dir_listing_entry t;
            j = rnd((unsigned)i + 1);
            t             = list.entries[i];
            list.entries[i] = list.entries[j];
            list.entries[j] = t;
            t             = names[i];
            names[i]      = names[j];
            names[j]      = t;
         }
         dir_paths_sort_keys_free(&list, keys);
         for (i = 0; i < n; i++)
            ck_assert_ptr_eq(list.entries[i].name, names[i].name);
         dir_paths_sort_unshift(&list, shift);
         free(names);
         dir_listing_clear(&list);
      }
   /* Freed part way through making them: the names come back */
   {
      struct dir_listing list;
      dir_list_sort_keys_t *keys;
      char **names;
      size_t i;
      rng = 99;
      memset(&list, 0, sizeof(list));
      fill(&list, 2, 200);
      names = (char**)malloc(list.size * sizeof(*names));
      ck_assert_ptr_nonnull(names);
      for (i = 0; i < list.size; i++)
         names[i] = list.entries[i].name;
      keys = dir_paths_sort_keys_new(&list);
      ck_assert(!dir_paths_sort_keys_fill(&list, keys, no_budget, NULL));
      ck_assert(list.entries[0].name != names[0]);
      ck_assert(list.entries[100].name == names[100]);
      dir_paths_sort_keys_free(&list, keys);
      for (i = 0; i < list.size; i++)
         ck_assert_ptr_eq(list.entries[i].name, names[i]);
      free(names);
      dir_listing_clear(&list);
   }
   ck_assert_ptr_null(dir_paths_sort_keys_new(NULL));
   dir_paths_sort_keys_free(NULL, NULL);
}
END_TEST

START_TEST(test_shift_round_trip)
{
   struct dir_listing list;
   int type;
   size_t shift;
   type = 0;
   memset(&list, 0, sizeof(list));
   dir_listing_add(&list, "/a/b/one", strlen("/a/b/one"), type);
   dir_listing_add(&list, "/a/b/two", strlen("/a/b/two"), type);
   dir_listing_add(&list, "/a/bc/three", strlen("/a/bc/three"), type);
   /* The folder both share ends at the separator before "b" */
   shift = dir_paths_sort_shift(&list);
   ck_assert_uint_eq(shift, 3);
   ck_assert_str_eq(list.entries[0].name, "b/one");
   ck_assert_str_eq(list.entries[2].name, "bc/three");
   dir_paths_sort_unshift(&list, shift);
   ck_assert_str_eq(list.entries[2].name, "/a/bc/three");
   dir_listing_clear(&list);

   /* Nothing shared, one entry, none: nothing moves */
   memset(&list, 0, sizeof(list));
   dir_listing_add(&list, "x/one", strlen("x/one"), type);
   dir_listing_add(&list, "y/two", strlen("y/two"), type);
   ck_assert_uint_eq(dir_paths_sort_shift(&list), 0);
   dir_listing_clear(&list);
   memset(&list, 0, sizeof(list));
   dir_listing_add(&list, "/only/one", strlen("/only/one"), type);
   ck_assert_uint_eq(dir_paths_sort_shift(&list), 0);
   dir_listing_clear(&list);
   ck_assert_uint_eq(dir_paths_sort_shift(NULL), 0);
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
