/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (label_sanitization.c).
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

#include <retro_posix_source.h>

#include <string.h>

#include <retro_miscellaneous.h>

#include <playlists/label_sanitization.h>

/* Keep the literal and its comparison length together without a
 * pointer relocation per entry. Disc markers are prefix matches. */
struct label_exclusion
{
   unsigned char len;
   char text[sizeof("(Japan, Europe)")];
};

#define LABEL_EXCLUSION(s) { sizeof(s) - 1, s }

static const struct label_exclusion disc_strings[] = {
   LABEL_EXCLUSION("(CD"),
   LABEL_EXCLUSION("(Disc"),
   LABEL_EXCLUSION("(Disk"),
   LABEL_EXCLUSION("(Side"),
   LABEL_EXCLUSION("(Tape")
};

/*
 * We'll use the standard No-Intro regions for now.
 */
static const struct label_exclusion region_strings[] = {
   LABEL_EXCLUSION("(Australia)"), /* Don’t use with Europe */
   LABEL_EXCLUSION("(Brazil)"),
   LABEL_EXCLUSION("(Canada)"),    /* Don’t use with USA */
   LABEL_EXCLUSION("(China)"),
   LABEL_EXCLUSION("(France)"),
   LABEL_EXCLUSION("(Germany)"),
   LABEL_EXCLUSION("(Hong Kong)"),
   LABEL_EXCLUSION("(Italy)"),
   LABEL_EXCLUSION("(Japan)"),
   LABEL_EXCLUSION("(Korea)"),
   LABEL_EXCLUSION("(Netherlands)"),
   LABEL_EXCLUSION("(Spain)"),
   LABEL_EXCLUSION("(Sweden)"),
   LABEL_EXCLUSION("(USA)"),       /* Includes Canada */
   LABEL_EXCLUSION("(World)"),
   LABEL_EXCLUSION("(Europe)"),    /* Includes Australia */
   LABEL_EXCLUSION("(Asia)"),
   LABEL_EXCLUSION("(Japan, USA)"),
   LABEL_EXCLUSION("(Japan, Europe)"),
   LABEL_EXCLUSION("(USA, Europe)")
};

#undef LABEL_EXCLUSION

/**
 * label_sanitize:
 *
 * Compacts @label in place: the write cursor never passes the read
 * cursor, and the predicates only look at or ahead of the read cursor.
 * Returns the new length.
 *
 * NOTE: Does not work with nested blocks.
 **/
size_t label_sanitize(char *label, bool (*left)(char*), bool (*right)(char*))
{
   bool copy     = true;
   size_t rindex = 0;
   size_t lindex = 0;

   for (; label[lindex] != '\0'; lindex++)
   {
      if (copy)
      {
         /* check for the start of the range */
         if ((*left)(&label[lindex]))
            copy = false;
         /* Simplify consecutive whitespaces */
         else if (!(label[lindex] == ' '
               && (rindex == 0 || label[rindex - 1] == ' ')))
            label[rindex++] = label[lindex];
      }
      else if ((*right)(&label[lindex]))
         copy = true;
   }

   /* Trim trailing whitespace */
   if (rindex > 0 && label[rindex - 1] == ' ')
      rindex--;
   label[rindex] = '\0';
   return rindex;
}

static bool left_parens(char *left)
{
   return left[0] == '(';
}

static bool right_parens(char *right)
{
   return right[0] == ')';
}

static bool left_brackets(char *left)
{
   return left[0] == '[';
}

static bool right_brackets(char *right)
{
   return right[0] == ']';
}

static bool left_parens_or_brackets(char *left)
{
   return left[0] == '(' || left[0] == '[';
}

static bool right_parens_or_brackets(char *right)
{
   return right[0] == ')' || right[0] == ']';
}

static bool left_exclusion(const char *left,
      const struct label_exclusion *strings, size_t count)
{
   size_t i;
   unsigned char initial;
   /* All retained markers start with a parenthesis. */
   if (*left != '(')
      return false;
   /* Rule out different ASCII initials before the full comparison.
    * Leave non-ASCII input to the platform's case folding. */
   initial = (unsigned char)left[1] | 0x20;
   for (i = 0; i < count; i++)
   {
      if (initial < 128 && initial != (strings[i].text[1] | 0x20))
         continue;
      if (!strncasecmp(left, strings[i].text, strings[i].len))
         return true;
   }
   return false;
}

static bool left_parens_or_brackets_excluding_region(char *left)
{
   return left_parens_or_brackets(left)
      && !left_exclusion(left, region_strings, ARRAY_SIZE(region_strings));
}

static bool left_parens_or_brackets_excluding_disc(char *left)
{
   return left_parens_or_brackets(left)
      && !left_exclusion(left, disc_strings, ARRAY_SIZE(disc_strings));
}

static bool left_parens_or_brackets_excluding_region_or_disc(char *left)
{
   return left_parens_or_brackets(left)
      && !left_exclusion(left, region_strings, ARRAY_SIZE(region_strings))
      && !left_exclusion(left, disc_strings, ARRAY_SIZE(disc_strings));
}

size_t label_remove_parens(char *label)
{
   return label_sanitize(label, left_parens, right_parens);
}

size_t label_remove_brackets(char *label)
{
   return label_sanitize(label, left_brackets, right_brackets);
}

size_t label_remove_parens_and_brackets(char *label)
{
   return label_sanitize(label, left_parens_or_brackets,
         right_parens_or_brackets);
}

size_t label_keep_region(char *label)
{
   return label_sanitize(label, left_parens_or_brackets_excluding_region,
         right_parens_or_brackets);
}

size_t label_keep_disc(char *label)
{
   return label_sanitize(label, left_parens_or_brackets_excluding_disc,
         right_parens_or_brackets);
}

size_t label_keep_region_and_disc(char *label)
{
   return label_sanitize(label, left_parens_or_brackets_excluding_region_or_disc,
         right_parens_or_brackets);
}
