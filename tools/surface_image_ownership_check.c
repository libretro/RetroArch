/* gfx_surface_submit_image ownership check.
 *
 * gfx_surface_submit_image takes the texture_image it is given - the
 * struct as well as its pixels - and free()s it once the upload has
 * landed (gfx_surface_image_free), so what it is given has to come
 * from the heap.  A struct on the stack, or a static or a member,
 * reaches free() and corrupts the heap: the load content animation's
 * icon did exactly that, and RetroArch died in RtlFreeHeap
 * (0xC0000374) as content started.
 *
 * Flagged, in every .c/.m/.cpp outside deps/:
 *   - a call whose image argument takes an address (&img, &x->img);
 *   - a call whose image argument names a variable the file declares
 *     as a struct texture_image itself, not a pointer to one.
 * A definition or prototype of the function (a stub in a test) is
 * not a call.
 *
 * Usage:
 *   tools/check.sh surface_image_ownership_check [--root DIR]
 *   tools/check.sh surface_image_ownership_check --selftest
 *
 * Exit status: 0 clean, 1 findings (or self-test failure). */

#include "check_common.h"

static const char *const takers[] = {
   "gfx_surface_submit_image"
};

/* The line @p is on, counted from 1 */
static unsigned line_of(const char *t, const char *p)
{
   unsigned n = 1;
   for (; t < p; t++)
      if (*t == '\n')
         n++;
   return n;
}

static void finding(struct ck_strv *errs, const char *rel,
      const char *t, const char *at, const char *fn, const char *ab,
      const char *ae, const char *why)
{
   struct ck_sb sb = {0};
   ck_sb_puts(&sb, rel);
   ck_sb_putc(&sb, ':');
   ck_sb_putu(&sb, line_of(t, at));
   ck_sb_puts(&sb, ": ");
   ck_sb_puts(&sb, fn);
   ck_sb_puts(&sb, "() is given '");
   ck_sb_add(&sb, ab, (size_t)(ae - ab));
   ck_sb_puts(&sb, "', ");
   ck_sb_puts(&sb, why);
   ck_sb_puts(&sb, ": it free()s the struct it is given, which must be"
         " heap-allocated");
   ck_strv_push(errs, ck_strdup(sb.p));
   ck_sb_free(&sb);
}

/* Brace depth at @p, counted from the file's start */
static int depth_at(const char *t, const char *p)
{
   int d = 0;
   for (; t < p; t++)
   {
      if (*t == '{')
         d++;
      else if (*t == '}' && d)
         d--;
   }
   return d;
}

/* Whether [@from, @to) declares @name as a struct texture_image value:
 * "struct texture_image" then, with no '*' between, the name as a
 * declarator ("struct texture_image a, name;" counts).  With @t, only
 * declarations at file scope (brace depth 0) count: a member of a
 * struct type is not a variable. */
static int declares_value(const char *t, const char *from,
      const char *to, const char *name, size_t nl)
{
   static const char kw[] = "struct texture_image";
   const char *p = from, *e = to;
   while ((p = strstr(p, kw)) && p < e)
   {
      const char *q = p + sizeof(kw) - 1;
      if ((p > from && CK_IS_WORD(p[-1])) || CK_IS_WORD(*q)
            || (t && depth_at(t, p)))
      {
         p = q;
         continue;
      }
      /* the declarators, to the ';' or a '(' (a prototype) or '{' */
      while (q < e && *q != ';' && *q != '(' && *q != '{' && *q != ')')
      {
         int star = 0;
         while (q < e && (CK_IS_SPACE(*q) || *q == ',' || *q == '*'))
         {
            if (*q == '*')
               star = 1;
            if (*q == ',')
               star = 0;
            q++;
         }
         if (q < e && CK_IS_IDENT0(*q))
         {
            const char *b = q;
            while (q < e && CK_IS_WORD(*q))
               q++;
            if (!star && (size_t)(q - b) == nl && !memcmp(b, name, nl))
               return 1;
            /* past an initialiser or an array bound */
            while (q < e && *q != ',' && *q != ';' && *q != '('
                  && *q != '{' && *q != ')')
               q++;
         }
         else if (q < e && *q != ';' && *q != '(' && *q != '{'
               && *q != ')')
            q++;
      }
      p = q;
   }
   return 0;
}

static void check_text(const char *src, size_t len, const char *rel,
      struct ck_strv *errs)
{
   size_t n, k;
   char *t = ck_blank_code(src, len, &n);
   for (k = 0; k < sizeof(takers) / sizeof(takers[0]); k++)
   {
      const char *fn = takers[k];
      size_t fl      = strlen(fn);
      const char *p  = t;
      while ((p = strstr(p, fn)))
      {
         const char *q = p + fl, *b, *s, *ab, *ae;
         int depth = 0;
         if ((p > t && CK_IS_WORD(p[-1])) || CK_IS_WORD(*q))
         {
            p = q;
            continue;
         }
         while (CK_IS_SPACE(*q))
            q++;
         if (*q != '(')
         {
            p = q;
            continue;
         }
         /* a definition or prototype: a type word before the name on
          * its own line ("bool gfx_surface_submit_image(") */
         for (b = p; b > t && b[-1] != '\n'; b--);
         for (s = b; s < p && CK_IS_SPACE(*s); s++);
         if (s < p && CK_IS_IDENT0(*s) && !memchr(s, '=', (size_t)(p - s))
               && !memchr(s, '(', (size_t)(p - s))
               && strncmp(s, "return", 6) && strncmp(s, "if", 2))
         {
            const char *w = p;
            while (w > s && CK_IS_SPACE(w[-1]))
               w--;
            if (w > s && (CK_IS_WORD(w[-1]) || w[-1] == '*'))
            {
               p = q;
               continue;
            }
         }
         /* the second argument: after the first top-level ',' */
         q++;
         ab = NULL;
         for (; *q; q++)
         {
            if (*q == '(' || *q == '[' || *q == '{')
               depth++;
            else if (*q == ')' || *q == ']' || *q == '}')
            {
               if (!depth)
                  break;
               depth--;
            }
            else if (*q == ',' && !depth && !ab)
               ab = q + 1;
         }
         if (!ab || !*q)
         {
            p = q;
            continue;
         }
         ae = q;
         while (ab < ae && CK_IS_SPACE(*ab))
            ab++;
         while (ae > ab && CK_IS_SPACE(ae[-1]))
            ae--;
         /* casts are looked through: (struct texture_image*)&x */
         while (ab < ae && *ab == '(')
         {
            const char *c = ab + 1;
            int d = 1;
            while (c < ae && d)
            {
               if (*c == '(')
                  d++;
               else if (*c == ')')
                  d--;
               c++;
            }
            if (c < ae && memchr(ab, '*', (size_t)(c - ab))
                  && !memchr(ab, '&', (size_t)(c - ab)))
            {
               ab = c;
               while (ab < ae && CK_IS_SPACE(*ab))
                  ab++;
            }
            else
               break;
         }
         if (ab < ae && *ab == '&')
            finding(errs, rel, t, p, fn, ab, ae, "an address");
         else
         {
            const char *c  = ab;
            /* the call's own function (from the '{' that opens it at
             * the start of a line) or file scope */
            const char *fb = p;
            while (c < ae && CK_IS_WORD(*c))
               c++;
            while (fb > t && !(fb[-1] == '\n' && fb[0] == '{'))
               fb--;
            if (c == ae && ab < ae && CK_IS_IDENT0(*ab)
                  && (     declares_value(NULL, fb, p, ab,
                              (size_t)(ae - ab))
                        || declares_value(t, t, t + n, ab,
                              (size_t)(ae - ab))))
               finding(errs, rel, t, p, fn, ab, ae,
                     "a struct texture_image that is not a pointer");
         }
         p = q;
      }
   }
   free(t);
}

static int skip_dir(const char *name, const char *rel, void *ud)
{
   (void)rel;
   (void)ud;
   return name[0] == '.' || !strcmp(name, "deps") || !strcmp(name, "obj")
      || !strcmp(name, "pkg");
}

static void on_file(const char *path, const char *rel, void *ud)
{
   size_t len;
   char *src;
   if (!ck_ends_with(rel, ".c") && !ck_ends_with(rel, ".m")
         && !ck_ends_with(rel, ".cpp"))
      return;
   if (ck_ends_with(rel, "surface_image_ownership_check.c"))
      return;
   if (!(src = ck_read_file(path, &len)))
      return;
   check_text(src, len, rel, (struct ck_strv*)ud);
   free(src);
}

static int expect(const char *code, size_t want, const char *what)
{
   struct ck_strv errs = {0};
   size_t got;
   check_text(code, strlen(code), "fixture.c", &errs);
   got = errs.n;
   ck_strv_free(&errs);
   if (got != want)
   {
      printf("  selftest: %s: %lu finding(s), wanted %lu\n", what,
            (unsigned long)got, (unsigned long)want);
      return 1;
   }
   return 0;
}

static int selftest(void)
{
   int bad = 0;
   /* the load content animation's icon, as it crashed */
   bad |= expect(
      "static void f(void)\n{\n"
      "   struct texture_image img;\n"
      "   gfx_surface_submit_image(s, &img);\n}\n", 1, "stack address");
   bad |= expect(
      "static void f(void)\n{\n   struct texture_image a, img;\n"
      "   gfx_surface_submit_image(s,\n         img);\n}\n", 1,
      "struct value by name");
   bad |= expect(
      "static struct texture_image cached;\n"
      "void f(void)\n{\n   gfx_surface_submit_image(s, cached);\n}\n",
      1, "file-scope struct value");
   /* a member called img is not a variable of the function */
   bad |= expect(
      "typedef struct\n{\n   struct texture_image img;\n} parked_t;\n"
      "void f(struct texture_image *img)\n{\n"
      "   gfx_surface_submit_image(s, img);\n}\n", 0, "member of a type");
   bad |= expect(
      "void f(st_t *st)\n{\n"
      "   gfx_surface_submit_image(st->tex, &st->img);\n}\n", 1,
      "member address");
   bad |= expect(
      "void f(void)\n{\n   static struct texture_image img;\n"
      "   gfx_surface_submit_image(s, (struct texture_image*)&img);\n}\n",
      1, "cast address");
   /* fine: heap images, and the function's own definition and stubs */
   bad |= expect(
      "static void f(void)\n{\n"
      "   struct texture_image *img = calloc(1, sizeof(*img));\n"
      "   gfx_surface_submit_image(s, img);\n"
      "   if (!gfx_surface_submit_image(s, st_image(8)))\n      return;\n"
      "   return gfx_surface_submit_image(s, own);\n}\n", 0, "heap images");
   bad |= expect(
      "bool gfx_surface_submit_image(gfx_surface_t *s, struct texture_image *img)\n"
      "{ (void)s; free(img); return true; }\n"
      "bool gfx_surface_submit_image(gfx_surface_t *s,\n"
      "      struct texture_image *img);\n", 0, "definitions");
   bad |= expect(
      "/* gfx_surface_submit_image(s, &img) in a comment */\n"
      "static const char *m = \"gfx_surface_submit_image(s, &img)\";\n",
      0, "comments and strings");
   if (bad)
   {
      printf("surface_image_ownership_check: selftest FAILED\n");
      return 1;
   }
   printf("surface_image_ownership_check: selftest ok\n");
   return 0;
}

int main(int argc, char **argv)
{
   const char *root = ".";
   struct ck_strv errs = {0};
   size_t i;
   int a;
   for (a = 1; a < argc; a++)
   {
      if (!strcmp(argv[a], "--selftest"))
         return selftest();
      if (!strcmp(argv[a], "--root") && a + 1 < argc)
         root = argv[++a];
      else
      {
         fprintf(stderr,
               "usage: surface_image_ownership_check [--root DIR] [--selftest]\n");
         return 2;
      }
   }
   ck_walk(root, skip_dir, on_file, &errs);
   ck_strv_sort(&errs);
   for (i = 0; i < errs.n; i++)
      printf("%s\n", errs.v[i]);
   if (errs.n)
   {
      printf("surface_image_ownership_check: %lu finding(s)\n",
            (unsigned long)errs.n);
      ck_strv_free(&errs);
      return 1;
   }
   printf("surface_image_ownership_check: clean\n");
   ck_strv_free(&errs);
   return 0;
}
