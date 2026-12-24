/* Copyright  (C) 2010-2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (http_url_dedup_test.c).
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

/* A GET of a URL already in flight is refused (task_http_finder() in
 * tasks/task_http.c), whatever the URL's length.
 *
 * The URL was once kept in a char[NAME_MAX_LENGTH], cut to fit, and
 * compared with the whole one asked for: from NAME_MAX_LENGTH bytes on
 * the two never matched, and nothing was refused.  Two downloads of one
 * file then wrote it at once.  Playlist thumbnail URLs, a long server
 * path and a percent-encoded title, are often that long.
 *
 * Cutting both sides, or hashing them to a fixed width, would refuse
 * URLs that differ: long ones apart in their last byte alone are both
 * queued.
 *
 * Links the real task_http.c, net_http.c and task_queue.c.  Every
 * transfer is cancelled before its first pass, so nothing is sent.  The
 * web backend's finder has its own check in
 * samples/tasks/http_emscripten.
 *
 *   make -f Makefile.dedup check SANITIZER=address
 *   make -f Makefile.dedup check CFLAGS_EXTRA=-DNAME_MAX_LENGTH=128
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_miscellaneous.h>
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

static int   g_retired;
/* Asks for its own URL again from the callback */
static char *g_again;
static void *g_again_task;

static void done_cb(retro_task_t *task, void *task_data, void *user_data,
      const char *err)
{
   (void)task; (void)task_data; (void)user_data; (void)err;
   g_retired++;
   if (g_again)
   {
      char *url    = g_again;
      g_again      = NULL;
      g_again_task = task_push_http_transfer(url, true, NULL, done_cb, NULL);
      if (g_again_task)
         task_queue_cancel_task(g_again_task);
   }
}

static void check_length(size_t len)
{
   static const char base[] = "http://127.0.0.1:9/";
   char *a = (char*)malloc(len + 1);
   char *b = (char*)malloc(len + 1);
   void *first, *same, *other;

   if (!a || !b || len <= sizeof(base))
   {
      CHECK(0, "%u bytes: no URL", (unsigned)len);
      free(a);
      free(b);
      return;
   }
   memset(a, 'u', len);
   memcpy(a, base, sizeof(base) - 1);
   a[len] = '\0';
   memcpy(b, a, len + 1);
   b[len - 1] = 'v';

   g_retired    = 0;
   first        = task_push_http_transfer(a, true, NULL, done_cb, NULL);
   other        = task_push_http_transfer(b, true, NULL, done_cb, NULL);
   /* The task has a copy of its own */
   b[len - 1]   = 'u';
   same         = task_push_http_transfer(b, true, NULL, done_cb, NULL);
   CHECK(first != NULL, "%u bytes: refused", (unsigned)len);
   CHECK(other != NULL, "%u bytes: refused as another URL's duplicate",
         (unsigned)len);
   CHECK(!same, "%u bytes: queued twice", (unsigned)len);

   if (first)
      task_queue_cancel_task(first);
   if (other)
      task_queue_cancel_task(other);
   if (same)
      task_queue_cancel_task(same);
   task_queue_wait(NULL, NULL);
   CHECK(g_retired == 2 + (same != NULL), "%u bytes: %d requests retired",
         (unsigned)len, g_retired);
   free(a);
   free(b);
}

static void check_again_when_finished(void)
{
   char  url[] = "http://127.0.0.1:9/again";
   void *t;

   g_retired    = 0;
   g_again_task = NULL;
   g_again      = url;
   t            = task_push_http_transfer(url, true, NULL, done_cb, NULL);
   CHECK(t != NULL, "threaded: refused");
   task_queue_wait(NULL, NULL);
   CHECK(g_again_task != NULL && g_retired == 2,
         "threaded: refused from its own callback, %d retired", g_retired);
}

int main(void)
{
   size_t len;

   printf("task_http duplicate requests (NAME_MAX_LENGTH %u)\n\n",
         (unsigned)NAME_MAX_LENGTH);
   task_queue_init(false, NULL);

   check_length(40);
   for (len = NAME_MAX_LENGTH - 4; len <= NAME_MAX_LENGTH + 4; len++)
      check_length(len);
   check_length(NAME_MAX_LENGTH * 2);
   check_length(8192);

   task_queue_deinit();

   /* The threaded queue still finds a finished task until its callback
    * has run */
   task_queue_init(true, NULL);
   check_again_when_finished();
   task_queue_deinit();

   printf("\n%s (%d checks, %d failures)\n",
         failures ? "FAILED" : "PASSED", checks, failures);
   return failures ? 1 : 0;
}
