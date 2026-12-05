/* rjson_open_lent parses a caller's buffer in place: same tokens as
 * rjson_open_buffer, nothing read past the end, error context taken
 * from the buffer itself. */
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

   if (failures)
      return 1;
   puts("rjson_lent_test: ok");
   return 0;
}
