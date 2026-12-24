/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (http_method_match_test.c).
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

/* Which requests task_push_http_transfer_generic() in tasks/task_http.c
 * takes for a GET, refusing a second one of a URL already in flight.
 *
 * The method is a copy of exactly strlen + 1 bytes, and the test for it
 * used to be
 *
 *     if (memcmp(method, "GET", 3) == 0 && method[3] == '\0')
 *
 * which reads past a shorter one, and through a NULL one:
 * net_http_connection_new() allows both.  Any method but "GET" goes out
 * however many of its URL are in flight.
 *
 * Links the real task_http.c, net_http.c and task_queue.c.  Every
 * transfer is cancelled before its first pass, so nothing is sent.
 * Under AddressSanitizer an over-read of the method is reported too:
 *
 *   make clean all SANITIZER=address && ./http_method_match_test
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <net/net_http.h>
#include <queues/task_queue.h>

#include "../../../tasks/tasks_internal.h"
#include "../../../tasks/task_file_transfer.h"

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

const char *msg_hash_to_str(enum msg_hash_enums msg) { (void)msg; return "msg"; }
void task_window_progress_cb(retro_task_t *task) { (void)task; }

#define URL "http://127.0.0.1:9/file"

static int g_retired;

static void done_cb(retro_task_t *task, void *task_data, void *user_data,
      const char *err)
{
   (void)task; (void)task_data; (void)user_data; (void)err;
   g_retired++;
}

/* Two pushes of one URL: the second is refused for a GET alone. */
static void expect(const char *method, bool is_get)
{
   void *first  = task_push_http_transfer_no_redirect(URL, method, NULL,
         NULL, true, done_cb, NULL);
   void *second = task_push_http_transfer_no_redirect(URL, method, NULL,
         NULL, true, done_cb, NULL);

   printf("  \"%s\"\n", method);
   g_retired = 0;
   CHECK(first != NULL, "\"%s\": the first request was refused", method);
   CHECK(!second == is_get, "\"%s\": the second request was %s", method,
         second ? "queued" : "refused");
   if (first)
      task_queue_cancel_task(first);
   if (second)
      task_queue_cancel_task(second);
   task_queue_wait(NULL, NULL);
   CHECK(g_retired == (first != NULL) + (second != NULL),
         "\"%s\": %d requests retired", method, g_retired);
}

int main(void)
{
   printf("task_http request methods\n\n");
   task_queue_init(false, NULL);

   expect("GET",     true);

   expect("POST",    false);
   expect("PUT",     false);
   expect("DELETE",  false);
   expect("OPTIONS", false);
   expect("MKCOL",   false);
   expect("MOVE",    false);

   /* Shorter than "GET" */
   expect("",        false);
   expect("X",       false);
   expect("GE",      false);

   /* Nearly it */
   expect("GETx",    false);
   expect("get",     false);

   /* None at all: refused, and the connection freed */
   CHECK(!task_push_http_transfer_with_content(URL, NULL, NULL, 0, NULL,
            true, false, NULL, done_cb, NULL),
         "a request without a method was queued");

   task_queue_deinit();
   printf("\n%s (%d checks, %d failures)\n",
         failures ? "FAILED" : "PASSED", checks, failures);
   return failures ? 1 : 0;
}
