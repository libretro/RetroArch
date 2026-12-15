/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (test_string_split.c).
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


/* string_split_packed() splits on a table of the delimiter's octets
 * rather than strchr() per character: the same tokens as the strchr()
 * split kept here as the reference, over random strings with runs of
 * delimiters at either end, octets above 0x7f, and one-, two- and
 * many-octet delimiter sets. */

#include <check.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lists/string_list.h>

#define SUITE_NAME "string_split"

/* The tokens joined with '\n', as the strchr() split found them */
static size_t ref_split(const char *str, const char *delim, char *out)
{
   size_t n = 0, count = 0;
   const char *p = str;
   while (*p)
   {
      const char *tok;
      while (*p && strchr(delim, *p))
         p++;
      if (!*p)
         break;
      tok = p;
      while (*p && !strchr(delim, *p))
         p++;
      memcpy(out + n, tok, (size_t)(p - tok));
      n += (size_t)(p - tok);
      out[n++] = '\n';
      count++;
   }
   out[n] = '\0';
   return count;
}

static uint32_t rng = 1;
static unsigned rnd(unsigned n)
{
   rng = rng * 1664525u + 1013904223u;
   return (rng >> 8) % n;
}

START_TEST(test_split_packed_matches_strchr)
{
   static const char *delims[] = { "|", "|,", " \t", "\xe9|",
      ",;:/ |", "a" };
   static const char pool[] = "ab|c,;:/ \t\xe9\xff\x80zZ09|||";
   unsigned d, round;
   for (d = 0; d < sizeof(delims) / sizeof(delims[0]); d++)
      for (round = 0; round < 300; round++)
      {
         char str[200], want[400], got[400];
         size_t i, len = rnd(sizeof(str) - 1), n = 0, count;
         struct string_list *list;
         for (i = 0; i < len; i++)
            str[i] = pool[rnd(sizeof(pool) - 1)];
         str[len] = '\0';
         count = ref_split(str, delims[d], want);
         list  = string_split_packed(str, delims[d]);
         ck_assert_ptr_nonnull(list);
         ck_assert_uint_eq(list->size, count);
         for (i = 0; i < list->size; i++)
         {
            size_t l = strlen(list->elems[i].data);
            memcpy(got + n, list->elems[i].data, l);
            n += l;
            got[n++] = '\n';
         }
         got[n] = '\0';
         ck_assert_msg(!strcmp(got, want), "delim %u round %u: \"%s\"",
               d, round, str);
         string_list_free(list);
      }
   ck_assert_ptr_null(string_split_packed(NULL, "|"));
   ck_assert_ptr_null(string_split_packed("a|b", NULL));
}
END_TEST

static Suite *create_suite(void)
{
   Suite *s = suite_create(SUITE_NAME);
   TCase *tc_core = tcase_create("Core");
   tcase_add_test(tc_core, test_split_packed_matches_strchr);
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
