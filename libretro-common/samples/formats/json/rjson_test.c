/* Regression tests for libretro-common/formats/json/rjson.c
 *
 * Exercises the parser and writer on inputs that previously
 * triggered the following bugs (all fixed in the adjoining
 * patch):
 *
 *  1. _rjson_grow_string: size_t doubling overflow on ~2 GiB
 *     inputs on 32-bit.  Not reproducible in a CI sample, so
 *     the cap is validated indirectly via a happy-path parse
 *     that repeatedly grows string_cap and verifies the output
 *     is intact.
 *
 *  2. _rjsonwriter_memory_io: int overflow on buf_num + len + 512
 *     when the writer's in-memory buffer approaches 2 GiB.  Also
 *     not reproducible in CI; the rewritten arithmetic is
 *     exercised by a happy-path write/read-back.
 *
 *  3. rjsonwriter_raw: did not guard a negative len parameter.
 *     A caller passing a negative len could pre-patch advance
 *     buf_num past buf_cap through the signed-overflow path.
 *     This is directly testable and IS a true discriminator.
 *
 *  4. rjson_open_user: no lower bound on io_block_size.  A very
 *     small (or negative) block size underallocated input_buf
 *     and the first read overran it.  Directly testable.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>

#include <formats/rjson.h>
#include <formats/rjson_helpers.h>

static int failures = 0;

/* ------------------------------------------------------------------ */
/* Parser smoke tests                                                 */
/* ------------------------------------------------------------------ */

struct count_ctx { int strings; int numbers; int objects; int arrays; };

static bool cb_string(void *ctx, const char *s, size_t n)
{ (void)s; (void)n; ((struct count_ctx*)ctx)->strings++; return true; }
static bool cb_number(void *ctx, const char *s, size_t n)
{ (void)s; (void)n; ((struct count_ctx*)ctx)->numbers++; return true; }
static bool cb_start_obj(void *ctx)
{ ((struct count_ctx*)ctx)->objects++; return true; }
static bool cb_start_arr(void *ctx)
{ ((struct count_ctx*)ctx)->arrays++; return true; }
static bool cb_ignore_default(void *ctx) { (void)ctx; return true; }
static bool cb_ignore_bool(void *ctx, bool v) { (void)ctx; (void)v; return true; }

static void test_parser_happy_path(void)
{
   const char *json = "{\"name\":\"libretro\",\"version\":42,\"tags\":[\"a\",\"b\",\"c\"],\"nested\":{\"x\":1}}";
   struct count_ctx ctx;
   bool rc;

   memset(&ctx, 0, sizeof(ctx));
   rc = rjson_parse_quick(json, strlen(json), &ctx, 0,
         cb_string, cb_string, cb_number,
         cb_start_obj, cb_ignore_default,
         cb_start_arr, cb_ignore_default,
         cb_ignore_bool, cb_ignore_default, NULL);

   if (!rc)
   {
      printf("[ERROR] happy path: parse failed\n");
      failures++;
      return;
   }
   /* "name", "libretro", "version", "tags", "a", "b", "c", "nested", "x"
    * => member-or-value strings = 9 */
   if (ctx.strings != 9)
   {
      printf("[ERROR] happy path: strings=%d, want 9\n", ctx.strings);
      failures++;
      return;
   }
   if (ctx.numbers != 2)
   {
      printf("[ERROR] happy path: numbers=%d, want 2\n", ctx.numbers);
      failures++;
      return;
   }
   if (ctx.objects != 2 || ctx.arrays != 1)
   {
      printf("[ERROR] happy path: objects=%d arrays=%d\n",
             ctx.objects, ctx.arrays);
      failures++;
      return;
   }
   printf("[SUCCESS] parser happy path\n");
}

static void test_parser_deep_nesting_at(size_t depth, bool want_ok,
      const char *what)
{
   size_t i;
   size_t len   = depth * 2;
   char  *input = (char*)malloc(len + 1);
   struct count_ctx ctx;
   bool   rc;

   if (!input)
   {
      printf("[ERROR] %s: OOM\n", what);
      failures++;
      return;
    }

   for (i = 0; i < depth; ++i)
      input[i] = '[';
   for (i = 0; i < depth; ++i)
      input[depth + i] = ']';
   input[len] = '\0';

   memset(&ctx, 0, sizeof(ctx));
   rc = rjson_parse_quick(input, len, &ctx, 0,
         cb_string, cb_string, cb_number,
         cb_start_obj, cb_ignore_default,
         cb_start_arr, cb_ignore_default,
         cb_ignore_bool, cb_ignore_default, NULL);
   free(input);

   if (rc != want_ok)
   {
      printf("[ERROR] %s: parse returned %d, expected %d\n",
            what, (int)rc, (int)want_ok);
      failures++;
      return;
   }
   printf("[SUCCESS] %s\n", what);
}

/* rjson_parse_quick() keeps its handle on the stack but not the two
 * buffers inside it, and either can outgrow its inline storage onto
 * the heap: the string buffer above, and the nesting stack here.
 * Both leaked until _rjson_free_buffers() was split out of
 * rjson_free().  test_parser_long_string() is what found the string
 * half; this is the other one, which nothing exercised - the inline
 * stack holds 10 levels, so anything shallower never allocates and
 * never shows the leak.
 *
 * Both of parse_quick's returns are covered, because both leaked:
 * 40 levels grows the stack and parses (the success return), and 200
 * grows it to the 50-level ceiling and then fails (the error
 * return), which is the path a hostile input takes.
 *
 * The only caller in the tree parses netplay lobby responses, so the
 * nesting depth is a remote server's choice.  Run under
 * LeakSanitizer to make this meaningful; without it, it only checks
 * that the depth limit behaves. */
static void test_parser_deep_nesting(void)
{
   test_parser_deep_nesting_at(40, true,
         "deep nesting parsed and grown stack released");
   test_parser_deep_nesting_at(200, false,
         "over-deep nesting refused and grown stack released");
}

static void test_parser_long_string(void)
{
   /* Forces multiple _rjson_grow_string growths: start from the
    * inline 512-byte string and grow to > 8 KiB.  Post-patch the
    * cap logic must not interfere with legitimate growth. */
   size_t N = 9000;
   size_t i;
   char *input;
   struct count_ctx ctx;
   bool rc;

   input = (char*)malloc(N + 16);
   if (!input) { printf("[ERROR] long string: OOM\n"); failures++; return; }

   input[0] = '"';
   for (i = 1; i <= N; ++i)
      input[i] = 'x';
   input[N + 1] = '"';
   input[N + 2] = '\0';

   memset(&ctx, 0, sizeof(ctx));
   rc = rjson_parse_quick(input, N + 2, &ctx, 0,
         cb_string, cb_string, cb_number,
         cb_start_obj, cb_ignore_default,
         cb_start_arr, cb_ignore_default,
         cb_ignore_bool, cb_ignore_default, NULL);
   free(input);

   if (!rc || ctx.strings != 1)
   {
      printf("[ERROR] long string: rc=%d strings=%d\n",
            (int)rc, ctx.strings);
      failures++;
      return;
   }
   printf("[SUCCESS] long-string parse (grew past inline buffer)\n");
}

static void test_parser_malformed(void)
{
   /* A handful of malformed inputs that must NOT crash. */
   static const char *bad[] = {
      "",
      "{",
      "[",
      "[,",
      "{\"x\":",
      "[1,2,",
      "\"unterminated",
      "\\u",
      "{\"\\uD800\":1}",  /* dangling high surrogate */
      "1e",
      "0.",
      "-",
      NULL
   };
   int i;
   for (i = 0; bad[i]; ++i)
   {
      struct count_ctx ctx;
      memset(&ctx, 0, sizeof(ctx));
      /* We don't care about rc; we care that this returns rather
       * than crashing.  Post-patch all error paths are clean. */
      (void)rjson_parse_quick(bad[i], strlen(bad[i]), &ctx, 0,
            cb_string, cb_string, cb_number,
            cb_start_obj, cb_ignore_default,
            cb_start_arr, cb_ignore_default,
            cb_ignore_bool, cb_ignore_default, NULL);
   }
   printf("[SUCCESS] malformed inputs did not crash (%d variants)\n", i);
}

/* ------------------------------------------------------------------ */
/* Writer tests                                                       */
/* ------------------------------------------------------------------ */

static void test_writer_happy_path(void)
{
   rjsonwriter_t *w = rjsonwriter_open_memory();
   const char *out;
   int outlen = 0;

   if (!w) { printf("[ERROR] writer open failed\n"); failures++; return; }

   rjsonwriter_add_start_object(w);
   rjsonwriter_add_string(w, "key");
   rjsonwriter_raw(w, ":", 1);
   rjsonwriter_add_string(w, "value");
   rjsonwriter_add_end_object(w);

   out = rjsonwriter_get_memory_buffer(w, &outlen);
   if (!out || outlen <= 0 || strcmp(out, "{\"key\":\"value\"}") != 0)
   {
      printf("[ERROR] writer happy path: out='%s' len=%d\n",
            out ? out : "(null)", outlen);
      failures++;
      rjsonwriter_free(w);
      return;
   }
   printf("[SUCCESS] writer happy path: '%s'\n", out);
   rjsonwriter_free(w);
}

static void test_writer_negative_len(void)
{
   /* Pre-patch: rjsonwriter_raw with a negative len performed
    *    (buf_num + NEG > buf_cap)
    * in signed int, which may be FALSE for large negative NEG
    * (skipping the flush), then memcpy(buf+buf_num, buf_src, NEG)
    * was called with a huge size_t.
    * Post-patch: negative len is rejected at the top of the
    * function and the call is a no-op.
    *
    * We validate by writing a bunch of sane bytes around a
    * negative-len call and confirming the output is exactly the
    * sane bytes. */
   rjsonwriter_t *w = rjsonwriter_open_memory();
   const char *out;
   int outlen = 0;

   if (!w) { printf("[ERROR] open memory writer failed\n"); failures++; return; }

   rjsonwriter_raw(w, "AAA", 3);
   rjsonwriter_raw(w, "SHOULDBEIGNORED", -99);
   rjsonwriter_raw(w, "BBB", 3);

   out = rjsonwriter_get_memory_buffer(w, &outlen);
   if (!out || outlen != 6 || memcmp(out, "AAABBB", 6) != 0)
   {
      printf("[ERROR] negative len: out='%.*s' len=%d\n",
            outlen, out ? out : "", outlen);
      failures++;
      rjsonwriter_free(w);
      return;
   }
   printf("[SUCCESS] negative-len raw() ignored (out='%.*s')\n",
         outlen, out);
   rjsonwriter_free(w);
}

/* ------------------------------------------------------------------ */
/* open_user floor                                                    */
/* ------------------------------------------------------------------ */

static int dummy_io(void *buf, int len, void *user)
{
   /* Pretend EOF immediately.  Just needs to not crash. */
   (void)buf; (void)len; (void)user;
   return 0;
}

static void test_open_user_tiny_block(void)
{
   /* Pre-patch: io_block_size = 0 allocated only the fixed part
    * of rjson_t, zero bytes for input_buf.  The first read into
    * input_buf was OOB.
    * Post-patch: io_block_size is floored at 16.  This opens
    * and frees without crashing. */
   rjson_t *json;
   int i;
   for (i = -10; i <= 8; ++i)
   {
      json = rjson_open_user(dummy_io, NULL, i);
      if (!json)
      {
         printf("[ERROR] open_user(%d) returned NULL\n", i);
         failures++;
         continue;
      }
      (void)rjson_next(json);  /* triggers a read into input_buf */
      rjson_free(json);
   }
   printf("[SUCCESS] open_user with tiny io_block_size floors cleanly\n");
}

int rjson_span_test(void);

/* A document written in small pieces comes out whole, and taking it
 * hands the buffer over: from the heap as written, or a copy of a short
 * one the writer held inline; the writer goes on empty after either. */
static void test_writer_take(void)
{
   rjsonwriter_t *w = rjsonwriter_open_memory();
   char *out;
   int   outlen = 0;
   int   i;
   bool  ok     = true;

   if (!w) { printf("[ERROR] writer open failed\n"); failures++; return; }
   for (i = 0; i < 20000; i++)
      rjsonwriter_raw(w, "0123456789", 10);
   out = rjsonwriter_take_memory_buffer(w, &outlen);
   if (!out || outlen != 200000 || out[outlen] != '\0')
      ok = false;
   for (i = 0; ok && i < outlen; i++)
      if (out[i] != '0' + i % 10)
         ok = false;
   free(out);
   if (ok && rjsonwriter_count_memory_buffer(w) != 0)
      ok = false;
   /* short, so still in the writer's own buffer */
   rjsonwriter_add_string(w, "after");
   out = rjsonwriter_take_memory_buffer(w, &outlen);
   if (!out || outlen != 7 || strcmp(out, "\"after\""))
      ok = false;
   free(out);
   rjsonwriter_add_string(w, "again");
   out = rjsonwriter_take_memory_buffer(w, &outlen);
   if (!out || strcmp(out, "\"again\""))
      ok = false;
   free(out);
   rjsonwriter_free(w);
   if (!ok)
   {
      printf("[ERROR] writer take\n");
      failures++;
      return;
   }
   printf("[SUCCESS] writer take\n");
}

struct json_output_probe
{
   char *bytes;
   const char *input;
   size_t used, capacity, input_size, borrowed;
   unsigned calls, fail_call;
};

static int json_probe_output(const void *data, int len, void *user)
{
   struct json_output_probe *p = (struct json_output_probe*)user;
   uintptr_t offset = (uintptr_t)data - (uintptr_t)p->input;
   p->calls++;
   if (offset <= p->input_size && (size_t)len <= p->input_size - offset)
      p->borrowed += (size_t)len;
   if (p->calls == p->fail_call) return len - 1;
   if (len < 0 || (size_t)len > p->capacity - p->used) return 0;
   memcpy(p->bytes + p->used, data, (size_t)len);
   p->used += (size_t)len;
   return len;
}

static void test_formatted_callback(void)
{
   struct json_output_probe p;
   char bytes[4102], input[4097];
   rjsonwriter_t *w;
   memset(&p, 0, sizeof(p));
   memset(input, 'x', sizeof(input) - 1);
   input[sizeof(input) - 1] = 0;
   p.bytes = bytes;
   p.capacity = sizeof(bytes);
   p.input = input;
   p.input_size = sizeof(input);
   w = rjsonwriter_open_user(json_probe_output, &p);
   if (!w) { failures++; return; }
   rjsonwriter_raw(w, "prefix", 6);
   rjsonwriter_rawf(w, "%s", input);
   if (!rjsonwriter_free(w) || p.used != sizeof(bytes) || p.calls != 2
         || memcmp(bytes, "prefix", 6) || memcmp(bytes + 6, input, 4096))
   {
      printf("[ERROR] formatted callback output\n");
      failures++;
   }
}

static void test_writer_spans(unsigned length, unsigned fail_call, bool escaped)
{
   struct json_output_probe p;
   rjsonwriter_t *w, *memory;
   char *input = (char*)malloc((size_t)length + 1);
   const char *expected;
   int expected_size;
   bool ok, flushed, freed;
   memset(&p, 0, sizeof(p));
   p.capacity = (size_t)length * 2 + 128;
   p.bytes = (char*)malloc(p.capacity);
   if (!input || !p.bytes) { free(input); free(p.bytes); failures++; return; }
   memset(input, 'x', length); input[length] = 0;
   if (escaped) { input[20] = '"'; input[3000] = '\n'; input[5000] = '\\'; }
   p.input = input; p.input_size = length; p.fail_call = fail_call;
   memory = rjsonwriter_open_memory(); w = rjsonwriter_open_user(json_probe_output, &p);
   if (!memory || !w)
   {
      if (memory) rjsonwriter_free(memory);
      if (w) rjsonwriter_free(w);
      free(input); free(p.bytes); failures++; return;
   }
   rjsonwriter_add_string_len(memory, input, (int)length);
   expected = rjsonwriter_get_memory_buffer(memory, &expected_size);
   rjsonwriter_add_string_len(w, input, (int)length);
   flushed = rjsonwriter_flush(w);
   if (fail_call)
   {
      unsigned calls = p.calls;
      rjsonwriter_raw(w, input, (int)length);
      rjsonwriter_rawf(w, "%s", input);
      ok = !flushed && *rjsonwriter_get_error(w) && p.calls == calls && calls == fail_call;
   }
   else
   {
      size_t borrowed = length < 1024 ? 0 : escaped ? length - 23 : length;
      ok = flushed && expected && p.used == (size_t)expected_size
         && !memcmp(p.bytes, expected, p.used) && p.borrowed == borrowed;
   }
   freed = rjsonwriter_free(w);
   if (freed != !fail_call || (fail_call && p.calls != fail_call)) ok = false;
   if (!ok) { printf("[ERROR] callback span %u failure %u escaped %d\n", length, fail_call, escaped); failures++; }
   rjsonwriter_free(memory); free(input); free(p.bytes);
}

static void test_writer_inline_source(void)
{
   rjsonwriter_t *w = rjsonwriter_open_memory();
   char source[800];
   const char *view;
   int len;
   bool ok;
   if (!w) { failures++; return; }
   memset(source, 'x', sizeof(source));
   rjsonwriter_raw(w, source, sizeof(source));
   view = rjsonwriter_get_memory_buffer(w, &len);
   if (!view || len != sizeof(source)) { failures++; rjsonwriter_free(w); return; }
   /* The source view still lives in the writer object when output grows
    * from inline storage. Do not mistake this for an external append. */
   rjsonwriter_raw(w, view, len);
   view = rjsonwriter_get_memory_buffer(w, &len);
   ok = view && len == 2 * sizeof(source)
      && !memcmp(view, source, sizeof(source))
      && !memcmp(view + sizeof(source), source, sizeof(source));
   if (!rjsonwriter_free(w)) ok = false;
   if (!ok) { printf("[ERROR] inline source across growth\n"); failures++; }
}

static void test_writer_memory_whitespace(void)
{
   rjsonwriter_t *w = rjsonwriter_open_memory();
   char source[1024];
   const char *view;
   int len;
   bool ok;
   if (!w) { failures++; return; }
   memset(source, 'x', sizeof(source));
   rjsonwriter_set_options(w, RJSONWRITER_OPTION_SKIP_WHITESPACE);
   rjsonwriter_raw(w, source, sizeof(source));
   rjsonwriter_raw(w, " ", 1);
   view = rjsonwriter_get_memory_buffer(w, &len);
   ok = view && len == sizeof(source) && !memcmp(view, source, sizeof(source));
   if (!rjsonwriter_free(w)) ok = false;
   if (!ok) { printf("[ERROR] skipped whitespace at memory boundary\n"); failures++; }
}

static void test_writer_memory_limits(void)
{
   /* The current memory ceiling is 256 MiB, with 512 bytes reserved by
    * its growth callback. These requests must fail before reading input
    * or attempting a large allocation; NULL makes that observable. */
   static const int lengths[] = { INT_MAX, 256 * 1024 * 1024 + 1,
      256 * 1024 * 1024 - 511, 256 * 1024 * 1024 - 517 };
   size_t i;
   for (i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++)
   {
      rjsonwriter_t *w = rjsonwriter_open_memory();
      int prefix = i == 3 ? 6 : 0;
      bool ok;
      if (!w) { failures++; return; }
      if (prefix) rjsonwriter_raw(w, "prefix", prefix);
      rjsonwriter_raw(w, NULL, lengths[i]);
      ok = !strcmp(rjsonwriter_get_error(w), "output buffer too large")
         && rjsonwriter_count_memory_buffer(w) == prefix
         && !rjsonwriter_get_memory_buffer(w, NULL);
      rjsonwriter_raw(w, "after", 5);
      if (rjsonwriter_count_memory_buffer(w) != prefix) ok = false;
      if (rjsonwriter_free(w)) ok = false;
      if (!ok) { printf("[ERROR] memory limit case %u\n", (unsigned)i); failures++; }
   }
   if (!failures) printf("[SUCCESS] oversized memory appends rejected before input reads\n");
}

int main(void)
{
   failures += rjson_span_test();
   test_parser_happy_path();
   test_parser_long_string();
   test_parser_deep_nesting();
   test_parser_malformed();
   test_writer_happy_path();
   test_writer_negative_len();
   test_open_user_tiny_block();
   test_writer_take();
   test_formatted_callback();
   test_writer_inline_source();
   test_writer_memory_whitespace();
   test_writer_memory_limits();
   test_writer_spans(1023, 0, false); test_writer_spans(1024, 0, false);
   test_writer_spans(1025, 0, false); test_writer_spans(8193, 0, false);
   test_writer_spans(8193, 0, true);
   test_writer_spans(8193, 1, false); test_writer_spans(8193, 2, false);
   test_writer_spans(8193, 3, false);

   if (failures)
   {
      printf("\n%d rjson test(s) failed\n", failures);
      return 1;
   }
   printf("\nAll rjson regression tests passed.\n");
   return 0;
}
