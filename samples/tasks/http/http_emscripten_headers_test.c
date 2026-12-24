/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (http_emscripten_headers_test.c).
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

/* The response headers of tasks/task_http_emscripten.c.
 *
 * The browser hands them over as one blob with lower-cased names. It has
 * to become the "Name: Value" header block that net_http.c produces, so
 * that consumers such as network/cloud_sync/webdav.c see the same shape
 * on both backends.  That is net_http_headers_compact() in net_http.c,
 * which the backend calls and this test links.
 *
 * The request side is tested where the backend itself is built, in
 * samples/tasks/http_emscripten.
 *
 *   make -f Makefile.emsc_headers check SANITIZER=address
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <net/net_http.h>

static int failures;
static int checks;

#define CHECK(cond, ...) \
   do { \
      checks++; \
      if (!(cond)) \
      { \
         printf("    FAIL: "); printf(__VA_ARGS__); printf("\n"); \
         failures++; \
      } \
   } while (0)

/* Response side: the real net_http_headers_compact(), run as the
 * backend runs it (a copy of the blob with one spare byte), and the
 * resulting block indexed into lines that point into it.  The block is
 * returned through *block for the caller to free. */
static char **http_response_headers_split(const char *blob, size_t *count,
      char **block)
{
   static char *lines[64];
   const char *h;
   size_t len = blob ? strlen(blob) : 0;
   size_t n   = 0;

   *count = 0;
   *block = NULL;
   if (!len || !(*block = (char*)malloc(len + 2)))
      return NULL;
   memcpy(*block, blob, len + 1);
   net_http_headers_compact(*block);
   for (h = net_http_header_next(*block, NULL); h && n < 63;
         h = net_http_header_next(*block, h))
      lines[n++] = (char*)h;
   lines[n] = NULL;
   *count   = n;
   return lines;
}

/* ================================================================= */
/* Response header tests                                             */
/* ================================================================= */

static void test_resp_split(void)
{
   size_t n;
   char *block;
   char **lines = http_response_headers_split(
         "content-length: 42\r\n"
         "www-authenticate: Digest realm=\"r\", nonce=\"n\"\r\n"
         "content-type: text/plain\r\n", &n, &block);

   printf("  response: split into \"Name: Value\" lines\n");

   CHECK(n == 3, "expected 3 header lines, got %u", (unsigned)n);
   if (n == 3)
   {
      CHECK(strcmp(lines[0], "content-length: 42") == 0,
            "line 0 mangled: \"%s\"", lines[0]);
      CHECK(strcmp(lines[1],
               "www-authenticate: Digest realm=\"r\", nonce=\"n\"") == 0,
            "line 1 mangled: \"%s\"", lines[1]);
      CHECK(strcmp(lines[2], "content-type: text/plain") == 0,
            "line 2 mangled: \"%s\"", lines[2]);
   }

   free(block);
}

static void test_resp_trailing_and_blank(void)
{
   size_t n;
   char *block;
   char **lines = http_response_headers_split(
         "a: 1\r\n\r\nb: 2\r\nc: 3", &n, &block);

   printf("  response: blank lines dropped, final line kept\n");

   CHECK(n == 3, "expected 3 lines, got %u", (unsigned)n);
   if (n == 3)
      CHECK(strcmp(lines[2], "c: 3") == 0,
            "final line without trailing CRLF was dropped or mangled");

   free(block);
}

/* The browser lower-cases response header names, so consumers that
 * matched them case-sensitively broke on this backend.  webdav.c's
 * digest challenge check is the one that mattered; it now uses
 * string_starts_with_case_insensitive.  This pins the property that
 * made the fix necessary. */
static void test_resp_lowercased_names(void)
{
   size_t n;
   char *block;
   char **lines = http_response_headers_split(
         "www-authenticate: Digest realm=\"r\"\r\n", &n, &block);
   static const char want[] = "WWW-Authenticate: Digest ";

   printf("  response: lower-cased names need case-insensitive matching\n");

   CHECK(n == 1, "expected 1 line, got %u", (unsigned)n);
   if (n == 1)
   {
      CHECK(strncmp(lines[0], want, sizeof(want) - 1) != 0,
            "fixture is not actually lower-cased; test is not testing "
            "what it claims");
      CHECK(strncasecmp(lines[0], want, sizeof(want) - 1) == 0,
            "case-insensitive match failed against the browser's "
            "lower-cased header name");
      /* The digest parser skips a fixed byte count past the prefix,
       * so a case-insensitive match must not shift the offset. */
      CHECK(strlen(lines[0]) > sizeof(want) - 1
            && strncmp(lines[0] + sizeof(want) - 1, "realm=", 6) == 0,
            "fixed-length skip past the prefix no longer lands on the "
            "digest parameters");
   }

   free(block);
}

static void test_resp_degenerate(void)
{
   size_t n;
   char *block;
   printf("  response: degenerate inputs\n");

   CHECK(http_response_headers_split(NULL, &n, &block) == NULL && n == 0,
         "NULL blob must yield NULL/0");
   CHECK(http_response_headers_split("", &n, &block) == NULL && n == 0,
         "empty blob must yield NULL/0");
   CHECK(net_http_headers_compact(NULL) == 0, "compact(NULL) must be 0");
}

/* ================================================================= */

int main(void)
{
   printf("task_http_emscripten header marshalling tests\n\n");

   printf("[response headers]\n");
   test_resp_split();
   test_resp_trailing_and_blank();
   test_resp_lowercased_names();
   test_resp_degenerate();

   printf("\n%s (%d check%s, %d failure%s)\n",
         failures ? "FAILED" : "PASSED",
         checks,   checks   == 1 ? "" : "s",
         failures, failures == 1 ? "" : "s");
   return failures ? 1 : 0;
}
