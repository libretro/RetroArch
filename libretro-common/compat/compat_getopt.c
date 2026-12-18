/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (compat_getopt.c).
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

#include <stdio.h>
#include <ctype.h>

#include <string.h>
#include <boolean.h>
#include <stddef.h>
#include <stdlib.h>

#include <retro_miscellaneous.h>

#include <compat/getopt.h>
#include <compat/strl.h>
#include <compat/strcasestr.h>
#include <compat/posix_string.h>

char *optarg;
int optind, opterr, optopt;

static bool is_short_option(const char *str)
{
   return str[0] == '-' && str[1] != '-';
}

static bool is_long_option(const char *str)
{
   return str[0] == '-' && str[1] == '-';
}

/* Bounded by count, not by a NULL past the last argument: a real
 * main() has one, an argv a caller built may not. */
static int find_short_index(char * const *argv, int count)
{
   int idx;
   for (idx = 0; idx < count && argv[idx]; idx++)
   {
      if (is_short_option(argv[idx]))
         return idx;
   }

   return -1;
}

static int find_long_index(char * const *argv, int count)
{
   int idx;
   for (idx = 0; idx < count && argv[idx]; idx++)
   {
      if (is_long_option(argv[idx]))
         return idx;
   }

   return -1;
}

static int parse_short(const char *optstring, char * const *argv, int count)
{
   bool extra_opt, takes_arg, embedded_arg;
   const char *opt = NULL;
   char        arg = argv[0][1];

   if (arg == ':')
      return '?';

   opt = strchr(optstring, arg);
   if (!opt)
      return '?';

   extra_opt = argv[0][2];
   takes_arg = opt[1] == ':';

   /* If we take an argument, and we see additional characters,
    * this is in fact the argument (i.e. -cfoo is same as -c foo). */
   embedded_arg = extra_opt && takes_arg;

   if (takes_arg)
   {
      if (embedded_arg)
      {
         optarg = argv[0] + 2;
         optind++;
      }
      else
      {
         optarg = count > 1 ? argv[1] : NULL;
         optind += 2;
      }

      return optarg ? opt[0] : '?';
   }

   /* If we see additional characters,
    * and they don't take arguments, this
    * means we have multiple flags in one. */
   if (embedded_arg)
      memmove(&argv[0][1], &argv[0][2], strlen(&argv[0][2]) + 1);
   else
      optind++;

   return opt[0];
}

static int parse_long(const struct option *longopts, char * const *argv, int count)
{
   const char *arg = &argv[0][2];
   const char *eq  = strchr(arg, '=');
   size_t len      = eq ? (size_t)(eq - arg) : strlen(arg);

   for (; longopts->name; longopts++)
   {
      const char *n = longopts->name;
      const char *a = arg;
      size_t rem    = len;

      while (rem && *n == *a)
      {
         n++;
         a++;
         rem--;
      }

      if (rem || *n)
         continue;

      if (longopts->has_arg)
      {
         if (eq)
         {
            optarg = (char *)(eq + 1);
            optind++;
         }
         else if (count > 1 && argv[1])
         {
            optarg = argv[1];
            optind += 2;
         }
         else
            return '?';
      }
      else
         optind++;

      if (longopts->flag)
      {
         *longopts->flag = longopts->val;
         return 0;
      }
      return longopts->val;
   }

   return '?';
}

static void reverse_block(char **begin, char **end)
{
   while (begin < --end)
   {
      char *tmp = *begin;
      *begin++  = *end;
      *end      = tmp;
   }
}

/* Rotates [begin, end) so that last comes first, in place. */
static void shuffle_block(char **begin, char **last, char **end)
{
   reverse_block(begin, last);
   reverse_block(last, end);
   reverse_block(begin, end);
}

/* Index of the "--" that ends the options, or count without one. */
static int find_terminator(char * const *argv, int count)
{
   int idx;
   for (idx = 0; idx < count && argv[idx]; idx++)
   {
      if (argv[idx][0] == '-' && argv[idx][1] == '-' && !argv[idx][2])
         return idx;
   }
   return count;
}

int getopt_long(int argc, char *argv[],
      const char *optstring, const struct option *longopts, int *longindex)
{
   int short_index, long_index, limit;

   if (optind == 0)
      optind = 1;

   if (argc < 2)
      return -1;

   if (optind >= argc)
      return -1;

   /* Nothing after "--" is an option, and it stays in its order */
   limit       = find_terminator(&argv[optind], argc - optind);
   short_index = find_short_index(&argv[optind], limit);
   long_index  = find_long_index(&argv[optind], limit);

   /* We're done here. */
   if (short_index == -1 && long_index == -1)
   {
      /* Step over the "--", the operands before it moved behind it */
      if (optind + limit < argc)
      {
         shuffle_block(&argv[optind], &argv[optind + limit],
               &argv[optind + limit + 1]);
         optind++;
      }
      return -1;
   }

   /* Reorder argv so that non-options come last.
    * Non-POSIXy, but that's what getopt does by default. */
   if ((short_index > 0) && ((short_index < long_index) || (long_index == -1)))
   {
      shuffle_block(&argv[optind], &argv[optind + short_index],
            &argv[optind + limit]);
      short_index = 0;
   }
   else if ((long_index > 0) && ((long_index < short_index)
            || (short_index == -1)))
   {
      shuffle_block(&argv[optind], &argv[optind + long_index],
            &argv[optind + limit]);
      long_index = 0;
   }

   if (short_index == 0)
      return parse_short(optstring, &argv[optind], argc - optind);
   if (long_index == 0)
      return parse_long(longopts, &argv[optind], argc - optind);

   return '?';
}
