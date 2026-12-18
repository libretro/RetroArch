/* rjson_open_lent parses a caller's buffer in place: same tokens as
 * rjson_open_buffer, nothing read past the end, error context taken
 * from the buffer itself. rjsonwriter_open_lent writes into one: the
 * same text as a memory writer, nothing written past its end. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <formats/rjson.h>

static int failures;

#define CHECK(cond, what) do { if (!(cond)) { \
   fprintf(stderr, "rjson_lent_test: %s (%s:%d)\n", what, __FILE__, __LINE__); \
   failures++; } } while (0)

/* An exact-size heap copy, so ASan flags any byte read past @len. */
static char *dup_exact(const char *text, size_t len)
{
   char *buf = (char *)malloc(len ? len : 1);
   if (buf && len)
      memcpy(buf, text, len);
   return buf;
}

/* One token's type and text, as a line. */
static size_t describe(rjson_t *json, enum rjson_type type,
      char *out, size_t size)
{
   size_t _len = 0;
   if (type == RJSON_STRING || type == RJSON_NUMBER)
   {
      const char *s = rjson_get_string(json, &_len);
      if (_len + 4 > size)
         return 0;
      out[0] = (char)('0' + type);
      out[1] = ':';
      memcpy(out + 2, s, _len);
      _len  += 2;
   }
   else
      out[_len++] = (char)('0' + type);
   out[_len++] = '\n';
   return _len;
}

/* Every token of @text, with options, read through either open call. */
static char *walk(const char *text, size_t len, int lent, char options,
      size_t *out_len)
{
   size_t cap = 4096 + len * 4, n = 0;
   char *out  = (char *)malloc(cap);
   char *buf  = dup_exact(text, len);
   rjson_t *json;
   enum rjson_type type;
   if (!out || !buf)
      exit(1);
   json = lent ? rjson_open_lent(buf, len) : rjson_open_buffer(buf, len);
   if (!json)
      exit(1);
   rjson_set_options(json, options);
   do
   {
      type = rjson_next(json);
      n   += describe(json, type, out + n, cap - n);
   } while (type != RJSON_DONE && type != RJSON_ERROR);
   if (type == RJSON_ERROR)
   {
      const char *err = rjson_get_error(json);
      size_t       el = strlen(err);
      memcpy(out + n, err, el);
      n += el;
   }
   rjson_free(json);
   free(buf);
   *out_len = n;
   return out;
}

static void same_tokens(const char *text, char options)
{
   size_t a_len, b_len;
   char *a = walk(text, strlen(text), 0, options, &a_len);
   char *b = walk(text, strlen(text), 1, options, &b_len);
   if (a_len != b_len || memcmp(a, b, a_len))
   {
      fprintf(stderr, "rjson_lent_test: tokens differ for %s\n", text);
      failures++;
   }
   free(a);
   free(b);
}

/* Reads @len bytes in blocks of whatever size the parser asks for */
struct scan_io { const char *p; size_t left; };

static int scan_read(void *buf, int len, void *user)
{
   struct scan_io *io = (struct scan_io *)user;
   size_t n           = io->left < (size_t)len ? io->left : (size_t)len;
   memcpy(buf, io->p, n);
   io->p    += n;
   io->left -= n;
   return (int)n;
}

/* One string of @run plain bytes with @special at @at, read every way:
 * the string must come back as @want, or as an error if @want is NULL.
 * The plain bytes are skipped a word at a time, so this puts the
 * special byte at every place within and across words and blocks. */
static void scan_case(size_t run, size_t at, const char *special,
      const char *decoded, char options)
{
   char doc[96], want[64];
   size_t n = 0, w = 0, i;
   int way;
   doc[n++] = '[';
   doc[n++] = '"';
   for (i = 0; i <= run; i++)
   {
      if (i == at)
      {
         memcpy(doc + n, special, strlen(special));
         n += strlen(special);
         if (decoded)
         {
            memcpy(want + w, decoded, strlen(decoded));
            w += strlen(decoded);
         }
      }
      if (i < run)
      {
         doc[n++]  = (char)('a' + i % 26);
         want[w++] = (char)('a' + i % 26);
      }
   }
   doc[n++] = '"';
   doc[n++] = ']';
   for (way = 0; way < 2 + 12; way++)
   {
      struct scan_io io;
      char *buf = dup_exact(doc, n);
      rjson_t *json;
      enum rjson_type type;
      io.p    = buf;
      io.left = n;
      json    = way == 0 ? rjson_open_buffer(buf, n)
              : way == 1 ? rjson_open_lent(buf, n)
              : rjson_open_user(scan_read, &io, way - 1);
      CHECK(json, "scan: open failed");
      if (!json)
      {
         free(buf);
         continue;
      }
      rjson_set_options(json, options);
      CHECK(rjson_next(json) == RJSON_ARRAY, "scan: array");
      type = rjson_next(json);
      if (!decoded)
         CHECK(type == RJSON_ERROR, "scan: error expected");
      else
      {
         size_t _len = 0;
         const char *s;
         CHECK(type == RJSON_STRING, "scan: string expected");
         s = type == RJSON_STRING ? rjson_get_string(json, &_len) : "";
         if (_len != w || memcmp(s, want, w))
         {
            fprintf(stderr, "rjson_lent_test: scan run %u at %u way %d "
                  "read wrong\n", (unsigned)run, (unsigned)at, way);
            failures++;
         }
         CHECK(rjson_next(json) == RJSON_ARRAY_END, "scan: array end");
      }
      rjson_free(json);
      free(buf);
   }
}

/* A document touching every write path: raw, rawf, escaped strings,
 * long spans and numbers. */
static void write_doc(rjsonwriter_t *w)
{
   int i;
   rjsonwriter_raw(w, "{", 1);
   rjsonwriter_add_string(w, "name");
   rjsonwriter_raw(w, ":", 1);
   rjsonwriter_add_string(w, "a\"b\\c</d\n\x01");
   rjsonwriter_raw(w, ",", 1);
   rjsonwriter_add_string(w, "list");
   rjsonwriter_raw(w, ":[", 2);
   for (i = 0; i < 40; i++)
   {
      if (i)
         rjsonwriter_raw(w, ",", 1);
      rjsonwriter_rawf(w, "%d", i * 7919);
   }
   rjsonwriter_raw(w, "],", 2);
   rjsonwriter_add_string(w, "pi");
   rjsonwriter_raw(w, ":", 1);
   rjsonwriter_add_double(w, 3.25);
   rjsonwriter_raw(w, ",\"long\":\"", 9);
   for (i = 0; i < 3; i++)
      rjsonwriter_raw(w, "0123456789abcdefghijklmnopqrstuvwxyz"
            "0123456789abcdefghijklmnopqrstuvwxyz", 72);
   rjsonwriter_raw(w, "\"}", 2);
}

static void writer_cases(void)
{
   rjsonwriter_t *mem = rjsonwriter_open_memory();
   char          *want;
   int            want_len = 0;
   int            len;

   write_doc(mem);
   want = rjsonwriter_get_memory_buffer(mem, &want_len);
   CHECK(want && want_len > 0, "memory writer output");
   if (!want)
   {
      rjsonwriter_free(mem);
      return;
   }

   /* Fits only with room for the terminator; never written past. */
   for (len = 1; len <= want_len + 2; len++)
   {
      char          *buf = (char *)malloc((size_t)len);
      rjsonwriter_t *w   = rjsonwriter_open_lent(buf, len);
      char          *out;
      int            out_len = -1;
      CHECK(w != NULL, "open_lent");
      if (!w)
      {
         free(buf);
         continue;
      }
      write_doc(w);
      out = rjsonwriter_get_memory_buffer(w, &out_len);
      if (len > want_len)
      {
         CHECK(out == buf, "lent output is the caller's buffer");
         CHECK(out_len == want_len
               && !memcmp(buf, want, (size_t)want_len)
               && buf[want_len] == '\0', "lent output matches memory");
         CHECK(rjsonwriter_count_memory_buffer(w) == want_len,
               "lent count");
      }
      else
      {
         CHECK(!out, "overflow reported");
         CHECK(*rjsonwriter_get_error(w), "overflow error text");
      }
      CHECK(!rjsonwriter_free(w) == (len <= want_len), "free result");
      free(buf);
   }

   /* One writer, lent buffer after buffer, recovers from an error. */
   {
      char           tiny[8];
      char          *big = (char *)malloc((size_t)want_len + 1);
      rjsonwriter_t *w   = rjsonwriter_open_lent(tiny, sizeof(tiny));
      char          *out;
      int            out_len = 0;
      write_doc(w);
      CHECK(!rjsonwriter_get_memory_buffer(w, NULL), "tiny overflows");
      CHECK(rjsonwriter_lend(w, big, want_len + 1), "lend");
      write_doc(w);
      out = rjsonwriter_get_memory_buffer(w, &out_len);
      CHECK(out == big && out_len == want_len
            && !memcmp(big, want, (size_t)want_len), "relent output");
      CHECK(!rjsonwriter_take_memory_buffer(w, NULL), "lent is not taken");
      rjsonwriter_free(w);
      free(big);
   }

   CHECK(!rjsonwriter_lend(mem, want, want_len), "lend needs a lent writer");
   CHECK(!rjsonwriter_open_lent(NULL, 8), "open_lent without a buffer");
   rjsonwriter_free(mem);
}

int main(void)
{
   static const char *docs[] = {
      "{\"a\":\"x\",\"b\":[1,-2.5e3,true,false,null],\"c\":{\"d\":\"\"}}",
      "\"ends on the last byte\"",
      "[\"esc \\\" \\\\ \\n \\u00e9 \\ud83d\\ude00\",\"plain\"]",
      "  42  ",
      "-0.125",
      "[\"caf\xc3\xa9\",\"\xe2\x82\xac\"]",
      "{\"open\":",
      "[1,2",
      "\"unterminated",
      "[\"bad \x01 control\"]",
      "{\"k\" 1}",
      "",
   };
   size_t i;
   static char big[2048];

   for (i = 0; i < sizeof(docs) / sizeof(docs[0]); i++)
      same_tokens(docs[i], 0);

   /* invalid UTF-8: an error by default, '?' with the replace option */
   same_tokens("[\"a\xff" "b\"]", 0);
   same_tokens("[\"a\xff" "b\"]", RJSON_OPTION_REPLACE_INVALID_ENCODING);

   /* strings longer than the old 512-byte read block and the inline
    * string buffer */
   memset(big, 'q', sizeof(big));
   big[0]               = '[';
   big[1]               = '"';
   big[sizeof(big) - 3] = '"';
   big[sizeof(big) - 2] = ']';
   big[sizeof(big) - 1] = '\0';
   same_tokens(big, 0);

   /* the lent buffer is the parser's input and its strings' storage */
   {
      static const char text[] = "{\"name\":\"value\"}";
      char *buf     = dup_exact(text, sizeof(text) - 1);
      rjson_t *json = rjson_open_lent(buf, sizeof(text) - 1);
      const char *s;
      CHECK(json, "open_lent failed");
      CHECK(rjson_next(json) == RJSON_OBJECT, "object");
      CHECK(rjson_next(json) == RJSON_STRING, "name");
      s = rjson_get_string(json, NULL);
      CHECK(s >= buf && s < buf + sizeof(text) - 1, "name not lent");
      CHECK(!strcmp(s, "name"), "name text");
      CHECK(rjson_next(json) == RJSON_STRING, "value");
      CHECK(!strcmp(rjson_get_string(json, NULL), "value"), "value text");
      rjson_free(json);
      free(buf);
   }

   /* error context comes from the buffer, quotes restored */
   {
      static char doc[1200];
      char *buf;
      size_t n = 0, ctx_len;
      const char *ctx;
      rjson_t *json;
      enum rjson_type type;
      n += sprintf(doc, "[");
      for (i = 0; i < 60; i++)
         n += sprintf(doc + n, "\"item%02u\",", (unsigned)i);
      n += sprintf(doc + n, "oops]");
      buf  = dup_exact(doc, n);
      json = rjson_open_lent(buf, n);
      CHECK(json, "open_lent failed");
      do
      {
         type = rjson_next(json);
         if (type == RJSON_STRING)
            rjson_get_string(json, NULL);
      } while (type != RJSON_DONE && type != RJSON_ERROR);
      CHECK(type == RJSON_ERROR, "error expected");
      ctx_len = (size_t)rjson_get_source_context_len(json);
      ctx     = rjson_get_source_context_buf(json);
      CHECK(ctx >= buf && ctx + ctx_len <= buf + n, "context out of buffer");
      CHECK(ctx_len > 256 && ctx_len <= 512, "context window");
      CHECK(!memcmp(ctx, doc + (ctx - buf), ctx_len), "context text");
      CHECK(rjson_get_source_column(json) > 500, "column");
      rjson_free(json);
      free(buf);
   }

   /* string runs read a word at a time stop at the right byte */
   {
      size_t run, at;
      for (run = 0; run <= 20; run++)
         for (at = 0; at <= run; at++)
         {
            scan_case(run, at, "\\n", "\n", 0);
            scan_case(run, at, "\\\"", "\"", 0);
            scan_case(run, at, "\\\\", "\\", 0);
            scan_case(run, at, "\xc3\xa9", "\xc3\xa9", 0);
            scan_case(run, at, "\x01", "\x01",
                  RJSON_OPTION_ALLOW_UNESCAPED_CONTROL_CHARACTERS);
            scan_case(run, at, "\x01", NULL, 0);
            scan_case(run, at, "\xff", "?",
                  RJSON_OPTION_REPLACE_INVALID_ENCODING);
            scan_case(run, at, "\xff", NULL, 0);
         }
   }

   writer_cases();

   if (failures)
      return 1;
   puts("rjson_lent_test: ok");
   return 0;
}
