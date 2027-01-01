/* Harness for the S3 driver's backups under non-destructive sync.
 *
 * With destructive sync off, cloud sync promises not to throw away the
 * server's copy of a file.  The S3 driver never read the setting: a
 * delete removed the object for good and an upload overwrote it, so
 * for S3 users the setting did nothing at all.
 *
 * Both now copy the object to deleted/<path>-<yymmdd-hhmmss> first
 * (CopyObject: a PUT on the new key naming the source in
 * x-amz-copy-source), and only then delete or upload.  The test plays
 * the server and checks, request by request:
 *
 * - the copy comes first, targets deleted/, and names the right source
 *   for both addressing styles - /<bucket>/<key> whether the bucket is
 *   in the host (virtual-hosted) or the path (path-style);
 * - x-amz-copy-source is signed, as S3 requires of every x-amz-*
 *   header;
 * - a 404 (nothing to keep) is not an error;
 * - a failed copy - including a 200 carrying an <Error> body, which
 *   CopyObject can answer - stops the delete or upload, reported once;
 * - destructive sync and the server manifest skip the copy.
 *
 * Every upload body is streamed from the file and drained here the way
 * net_http does it, a replay from the start included: it must be all of
 * the file (or of a part's own range of it, for a multipart upload, and
 * for the single PUT it falls back to) and what was signed.
 *
 * It also calls the signer directly: query parameters sort as SigV4
 * requires, and out of memory the signer returns no signature rather
 * than a wrong one.
 *
 * The signature itself was cross-checked against botocore's SigV4 for
 * the same request when this was written; here the test checks the
 * header set that goes into it.
 *
 * Includes the driver's translation unit so it is tested as shipped.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <utime.h>
#include <unistd.h>
#include <ctype.h>
#include <unistd.h>

#include <boolean.h>
#include <retro_timers.h>
#include <streams/file_stream.h>

/* Set to N to fail the driver's Nth allocation from here on, counting
 * malloc, realloc and strdup together.  Zero fails none. */
static unsigned fail_alloc = 0;

static bool alloc_fails(void)
{
   return fail_alloc && --fail_alloc == 0;
}

static void *test_malloc(size_t size)
{
   return alloc_fails() ? NULL : malloc(size);
}

static void *test_realloc(void *p, size_t size)
{
   return alloc_fails() ? NULL : realloc(p, size);
}

static char *test_strdup(const char *s)
{
   return alloc_fails() ? NULL : strdup(s);
}

#define malloc test_malloc
#define realloc test_realloc
#define strdup test_strdup

/* Parts of 5 MiB, the least S3 takes, so a multipart upload is 11 MiB
 * rather than the 64 the driver waits for */
#define S3_MULTIPART_NOMINAL_THRESHOLD_BYTES (5ULL * 1024ULL * 1024ULL)

#include "../../../network/cloud_sync/s3.c"

#include "stubs_retroarch.h"

#define MAX_STEPS 16

static unsigned failures = 0;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         printf("FAIL %s:%d: ", __FILE__, __LINE__); \
         printf(__VA_ARGS__); \
         printf("\n"); \
         failures++; \
      } \
   } while (0)

typedef struct
{
   const char *copy_body;
   int         copy_status;
   /* what HEAD answers: a copy with a 400 asks for the object */
   int         head_status;
   /* nonzero: what CreateMultipartUpload answers, -1 a transport error */
   int         initiate_status;
   /* what CompleteMultipartUpload answers, each time it is asked */
   int         complete_status[2];
   const char *complete_body;
   unsigned    completes;
   /* from this part on, counted from 1, so many get part_status */
   unsigned    part_fails;
   unsigned    part_failing;
   int         part_status;
   /* one sent whole gets this */
   int         put_status;
} script_t;

/* The version run_op()'s upload names */
static cloud_sync_version_t *run_version;

typedef struct
{
   stub_request_t req[MAX_STEPS];
   unsigned       steps;
   unsigned       calls;
   bool           success;
} run_t;

static void on_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   run_t *run = (run_t*)user_data;
   (void)path; (void)file;
   run->calls++;
   run->success = success;
}

static bool is_copy(const stub_request_t *req)
{
   return strstr(req->headers, "x-amz-copy-source:") != NULL;
}

static void use_endpoint(const char *url)
{
   s3_state_t *s3_st = s3_state_get_ptr();
   memset(s3_st, 0, sizeof(*s3_st));
   strlcpy(s3_st->url, url, sizeof(s3_st->url));
   strlcpy(s3_st->access_key_id, "AKIDEXAMPLE", sizeof(s3_st->access_key_id));
   strlcpy(s3_st->secret_access_key, "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY",
         sizeof(s3_st->secret_access_key));
   s3_parse_url(s3_st->url, s3_st->bucket, s3_st->region, s3_st->host, NULL);
}

static bool header_is(const stub_request_t *req, const char *name,
      const char *value);

static void serve(script_t *script, run_t *run)
{
   static char initiated[] =
      "<InitiateMultipartUploadResult><UploadId>up1</UploadId>"
      "</InitiateMultipartUploadResult>";
   static char etag[] = "ETag: \"part\"\0";

   while (stub_has_pending && run->steps < MAX_STEPS)
   {
      http_transfer_data_t resp;
      stub_request_t req = stub_pending;

      stub_has_pending = false;
      run->req[run->steps++] = req;

      /* Every body is streamed from the file, all of it, and is what
       * was signed */
      if (!strcmp(req.method, "PUT") && req.body_len)
         CHECK(req.body_streamed, "%s: the body was handed over whole, not streamed",
               req.url);
      if (req.body_streamed)
      {
         CHECK(req.body_whole, "%s: the body did not stream %u bytes, replay included",
               req.url, (unsigned)req.body_len);
         CHECK(header_is(&req, "x-amz-content-sha256", req.body_sha),
               "%s: signed for another body than the %s it sent",
               req.url, req.body_sha);
      }

      memset(&resp, 0, sizeof(resp));
      resp.status = 200;
      if (!strcmp(req.method, "POST") && strstr(req.url, "?uploads="))
      {
         if (script->initiate_status)
            resp.status = script->initiate_status;
         else
         {
            resp.data = initiated;
            resp.len  = strlen(initiated);
         }
      }
      else if (!strcmp(req.method, "POST") && strstr(req.url, "?uploadId="))
      {
         if (script->completes < 2 && script->complete_status[script->completes])
            resp.status = script->complete_status[script->completes];
         resp.lost = resp.status == -1;
         resp.silent = resp.lost && script->completes;
         script->completes++;
         if (script->complete_body && resp.status == 200)
         {
            resp.data = (char*)script->complete_body;
            resp.len  = strlen(script->complete_body);
         }
      }
      else if (!strcmp(req.method, "PUT") && strstr(req.url, "partNumber="))
      {
         if (     script->part_failing
               && (unsigned)atoi(strstr(req.url, "partNumber=") + 11) >= script->part_fails)
         {
            script->part_failing--;
            resp.status = script->part_status;
         }
         else
            resp.headers = etag;
      }
      else if (!strcmp(req.method, "PUT") && !is_copy(&req) && script->put_status)
         resp.status = script->put_status;
      else if (is_copy(&req))
      {
         if (script->copy_status)
            resp.status = script->copy_status;
         if (script->copy_body)
         {
            resp.data = (char*)script->copy_body;
            resp.len  = strlen(script->copy_body);
         }
      }
      else if (!strcmp(req.method, "HEAD"))
         resp.status = script->head_status;
      else if (!strcmp(req.method, "DELETE"))
         resp.status = 204;
      req.cb(NULL, &resp, req.user_data, NULL);
   }
}

static void run_op(bool is_delete, const char *path, bool destructive,
      script_t *script, run_t *run, const char *tmp)
{
   RFILE *rfile = NULL;
   bool   started;

   memset(run, 0, sizeof(*run));
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   stub_has_pending        = false;
   stub_pending.overlapped = false;

   if (is_delete)
      started = s3_free(path, NULL, on_done, run);
   else
   {
      rfile   = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);
      started = s3_update(path, rfile, run_version, on_done, run);
   }

   CHECK(started, "%s %s: request must start", is_delete ? "delete" : "update", path);
   serve(script, run);
   CHECK(!stub_pending.overlapped, "%s: requests overlapped", path);
   if (rfile)
      filestream_close(rfile);
}

static int find(const run_t *run, bool copy, const char *method)
{
   unsigned i;
   for (i = 0; i < run->steps; i++)
      if (   is_copy(&run->req[i]) == copy
          && !strcmp(run->req[i].method, method))
         return (int)i;
   return -1;
}

static unsigned count_copies(const run_t *run)
{
   unsigned i, n = 0;
   for (i = 0; i < run->steps; i++)
      n += is_copy(&run->req[i]);
   return n;
}

static bool header_is(const stub_request_t *req, const char *name,
      const char *value)
{
   char want[1200];
   snprintf(want, sizeof(want), "%s: %s\r\n", name, value);
   return strstr(req->headers, want) != NULL;
}

/* <base>deleted/saves/a.srm-yymmdd-hhmmss-mmm */
static bool backup_url(const char *url, const char *base)
{
   char want[512];
   const char *p;
   int i;
   snprintf(want, sizeof(want), "%sdeleted/saves/a.srm-", base);
   if (strncmp(url, want, strlen(want)))
      return false;
   p = url + strlen(want);
   for (i = 0; i < 17; i++)
      if (i == 6 || i == 13 ? p[i] != '-' : !isdigit((unsigned char)p[i]))
         return false;
   return p[17] == '\0';
}

static void check_backup_first(const char *what, const run_t *run,
      const char *base, const char *source, const char *then_method)
{
   int copy = find(run, true, "PUT");
   int then = find(run, false, then_method);

   CHECK(copy >= 0, "%s: must copy the object to deleted/ first", what);
   CHECK(then >= 0, "%s: must still %s", what, then_method);
   CHECK(copy < 0 || then < 0 || copy < then, "%s: copy must come first", what);
   if (copy < 0)
      return;
   CHECK(backup_url(run->req[copy].url, base),
         "%s: copy must target deleted/saves/a.srm-<yymmdd-hhmmss>-<ms>, got %s",
         what, run->req[copy].url);
   CHECK(header_is(&run->req[copy], "x-amz-copy-source", source),
         "%s: x-amz-copy-source must be %s", what, source);
   CHECK(strstr(run->req[copy].headers,
         "SignedHeaders=host;x-amz-content-sha256;x-amz-copy-source;x-amz-date,") != NULL,
         "%s: x-amz-copy-source must be signed", what);
   CHECK(run->req[copy].body_len == 0, "%s: copy must have an empty body", what);
   CHECK(run->calls == 1 && run->success, "%s: must report success once", what);
}

static void test_update_virtual_hosted(const char *tmp)
{
   static const char base[] = "https://bucket.s3.us-east-1.amazonaws.com/retroarch/";
   script_t script = {0};
   run_t    run;

   use_endpoint(base);
   run_op(false, "saves/a.srm", false, &script, &run, tmp);
   check_backup_first("update, virtual-hosted", &run, base,
         "/bucket/retroarch/saves/a.srm", "PUT");
   CHECK(find(&run, false, "PUT") < 0
         || !strcmp(run.req[find(&run, false, "PUT")].url, "https://bucket.s3.us-east-1.amazonaws.com/retroarch/saves/a.srm"),
         "update, virtual-hosted: upload must go to the object itself");
}

static void test_update_path_style(const char *tmp)
{
   static const char base[] = "http://127.0.0.1:9000/bucket/retroarch/";
   script_t script = {0};
   run_t    run;

   use_endpoint(base);
   run_op(false, "saves/a.srm", false, &script, &run, tmp);
   check_backup_first("update, path-style", &run, base,
         "/bucket/retroarch/saves/a.srm", "PUT");
}

static void test_delete(const char *tmp)
{
   static const char base[] = "https://bucket.s3.us-east-1.amazonaws.com/retroarch/";
   script_t script = {0};
   run_t    run;

   use_endpoint(base);
   run_op(true, "saves/a.srm", false, &script, &run, tmp);
   check_backup_first("delete", &run, base,
         "/bucket/retroarch/saves/a.srm", "DELETE");
}

/* Backups of one file within a second have names of their own */
static void test_backup_names_differ(void)
{
   char     name[8][64];
   unsigned i, j;

   for (i = 0; i < 8; i++)
   {
      CHECK(s3_backup_key(name[i], sizeof(name[i]), "saves/a.srm"), "name %u", i);
      for (j = 0; j < i; j++)
         CHECK(strcmp(name[i], name[j]), "backups %u and %u are both %s", j, i, name[i]);
      retro_sleep(2);
   }
   CHECK(!s3_backup_key(name[0], sizeof("deleted/saves/a.srm-yymmdd-hhmmss-mm"), "saves/a.srm"),
         "a name that does not fit whole must be refused");
}

static void test_nothing_to_keep(const char *tmp)
{
   script_t script = {NULL, 404};
   run_t    run;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   run_op(false, "saves/a.srm", false, &script, &run, tmp);
   CHECK(find(&run, false, "PUT") >= 0 && run.calls == 1 && run.success,
         "update: 404 on the copy (no server copy yet) must still upload");
   run_op(true, "saves/a.srm", false, &script, &run, tmp);
   CHECK(find(&run, false, "DELETE") >= 0 && run.calls == 1 && run.success,
         "delete: 404 on the copy must still delete");
}

/* SeaweedFS calls a source that is not there a bad name for one: only
 * where the object is not there is there nothing to keep */
static void test_copy_source_refused(const char *tmp)
{
   static const char body[] = "<Error><Code>InvalidArgument</Code><Message>Copy "
      "Source must mention the source bucket and key: sourcebucket/sourcekey."
      "</Message></Error>";
   static const int  head[] = { 404, 200, 403, 400, 503 };
   unsigned i, is_delete;
   run_t    run;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   for (i = 0; i < 2 * sizeof(head) / sizeof(head[0]); i++)
   {
      script_t script    = {body, 400};
      bool     want;
      is_delete          = i & 1;
      script.head_status = head[i / 2];
      want               = script.head_status == 404;
      run_op(is_delete != 0, "saves/a.srm", false, &script, &run, tmp);
      CHECK(find(&run, false, "HEAD") == 1 && strstr(run.req[1].url, "/saves/a.srm")
            && strstr(run.req[1].headers, "Authorization: AWS4-HMAC-SHA256"),
            "a copy refused with 400: the object is asked for, signed");
      CHECK((find(&run, false, is_delete ? "DELETE" : "PUT") == 2) == want
            && run.steps == (want ? 3u : 2u) && run.calls == 1 && run.success == want,
            "%s, the object being %d: %u requests, success %d",
            is_delete ? "delete" : "update", script.head_status, run.steps, run.success);
   }
}

/* Answers the one request pending with @status and @body */
static void answer(int status, const char *body)
{
   http_transfer_data_t resp;
   stub_request_t       req = stub_pending;

   memset(&resp, 0, sizeof(resp));
   resp.status      = status;
   resp.data        = (char*)body;
   resp.len         = body ? strlen(body) : 0;
   CHECK(stub_has_pending, "a request must be waiting for its answer");
   stub_has_pending = false;
   req.cb(NULL, &resp, req.user_data, NULL);
}

/* One that was to be new and is there is found by its backup, and stays */
static void test_new_is_there(const char *tmp)
{
   cloud_sync_version_t v;
   unsigned             i;
   run_t                run;

   for (i = 0; i < 3; i++)
   {
      RFILE *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
      use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
      config_get_ptr()->bools.cloud_sync_destructive = false;
      memset(&run, 0, sizeof(run));
      memset(&v, 0, sizeof(v));
      v.known = i < 2;
      if (i == 1)
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      CHECK(s3_update("saves/a.srm", rfile, &v, on_done, &run), "%u: must start", i);
      CHECK(stub_has_pending && is_copy(&stub_pending), "%u: backed up first", i);
      answer(201, NULL);
      if (i)
      {
         CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT") && !is_copy(&stub_pending), "%u: replaced", i);
         answer(201, NULL);
         CHECK(!stub_has_pending && run.calls == 1 && run.success && !v.refused, "%u: done", i);
      }
      else
         CHECK(!stub_has_pending && run.calls == 1 && !run.success && v.refused && !v.known,
               "%u: another's is left there", i);
      filestream_close(rfile);
   }
}

/* The request pending gets no answer */
static void no_answer(void)
{
   stub_request_t req = stub_pending;
   CHECK(stub_has_pending, "a request must be pending");
   stub_has_pending = false;
   req.cb(NULL, NULL, req.user_data, NULL);
}

static bool to_trial(const char *method)
{
   return stub_has_pending && !strcmp(stub_pending.method, method)
       && strstr(stub_pending.url, "/" CLOUD_SYNC_TRIAL_NAME) != NULL;
}

/* A file that is new to a server is not backed up once that is known to
 * refuse one it has, which is found out once and by its refusal alone */
static void test_new_files(const char *tmp)
{
   /* What the two uploads of the trial are answered, 0 for not at all */
   static const struct { int first, again; bool refuses; } c[] = {
      { 201, 412, true }, { 412, -1, true }, { 200, 412, true },
      { 201, 201, false }, { 201, 204, false }, { 201, 409, false },
      { 201, 500, false }, { 201, 0, false }, { 403, -1, false },
      { 409, -1, false }, { 501, -1, false }, { 0, -1, false } };
   cloud_sync_version_t v;
   unsigned             i, n;
   run_t                run;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
      config_get_ptr()->bools.cloud_sync_destructive = false;
      stub_has_pending        = false;
      stub_pending.overlapped = false;
      /* five that are new, the fifth with the trial, and after it one that
       * is new, one that is not and one nothing is known of */
      for (n = 0; n < 8; n++)
      {
         bool   keeps = n < 4 || n > 5 || !c[i].refuses;
         RFILE *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
         memset(&run, 0, sizeof(run));
         memset(&v, 0, sizeof(v));
         v.known = n != 7;
         if (n == 6)
            strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
         CHECK(s3_update("saves/a.srm", rfile, &v, on_done, &run), "%u, %u: must start", i, n);
         if (n == 4)
         {
            CHECK(to_trial("PUT") && !stub_pending.body_len
                  && strstr(stub_pending.headers, "If-None-Match: *\r\n"), "%u: tried, got %s %s",
                  i, stub_pending.method, stub_pending.url);
            if (c[i].first)
            {
               answer(c[i].first, NULL);
               if (c[i].again >= 0)
               {
                  CHECK(to_trial("PUT") && strstr(stub_pending.headers, "If-None-Match: *\r\n"), "%u: and again", i);
                  if (c[i].again)
                     answer(c[i].again, NULL);
                  else
                     no_answer();
               }
               if (c[i].again)
               {
                  CHECK(to_trial("DELETE") && !strstr(stub_pending.headers, "If-"), "%u: nothing is left, got %s",
                        i, stub_pending.method);
                  answer(204, NULL);
               }
            }
            else
               no_answer();
         }
         CHECK(!to_trial("PUT") && !to_trial("DELETE"), "%u, %u: no trial", i, n);
         if (keeps)
         {
            CHECK(stub_has_pending && is_copy(&stub_pending), "%u, %u: backed up first, got %s", i, n, stub_pending.method);
            answer(n > 5 ? 201 : 404, NULL);
         }
         CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT") && !is_copy(&stub_pending)
               && strstr(stub_pending.url, "/saves/a.srm") && !run.calls
               && (n > 5 || strstr(stub_pending.headers, "If-None-Match: *\r\n")),
               "%u, %u: the upload, got %s %s", i, n, stub_pending.method, stub_pending.url);
         answer(201, NULL);
         CHECK(!stub_has_pending && run.calls == 1 && run.success, "%u, %u: done", i, n);
         filestream_close(rfile);
      }
   }
   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
}

/* What counts as "no such object": for a read, success with no file, on
 * which cloud sync takes the server for empty; for a delete, done. */
static void test_missing_or_failed(const char *tmp)
{
   static const struct { int status; const char *body; bool missing; } c[] = {
      { 404, NULL, true },
      { 404, "<Error><Code>NoSuchKey</Code></Error>", true },
      { 400, "<Error><Code>NoSuchKey</Code></Error>", true },
      { 404, "<Error><Code>NoSuchBucket</Code></Error>", false },
      { 400, NULL, false },
      { 400, "<Error><Code>RequestTimeout</Code></Error>", false },
      { 400, "<Error><Code>ExpiredToken</Code></Error>", false },
      { 403, "<Error><Code>AccessDenied</Code></Error>", false },
      { 503, NULL, false }
   };
   unsigned i;
   run_t    run;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   config_get_ptr()->bools.cloud_sync_destructive = true;
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      const char *body = c[i].body ? c[i].body : "no body";

      memset(&run, 0, sizeof(run));
      stub_has_pending = false;
      CHECK(s3_read(CLOUD_SYNC_SERVER_MANIFEST, tmp, NULL, on_done, &run), "read must start");
      answer(c[i].status, c[i].body);
      CHECK(run.calls == 1 && run.success == c[i].missing,
            "read: %d, %s: must %s", c[i].status, body,
            c[i].missing ? "count as no such object" : "fail");

      memset(&run, 0, sizeof(run));
      CHECK(s3_free("saves/a.srm", NULL, on_done, &run), "delete must start");
      answer(c[i].status, c[i].body);
      CHECK(run.calls == 1 && run.success == c[i].missing,
            "delete: %d, %s: must %s", c[i].status, body,
            c[i].missing ? "count as removed" : "fail");
   }
}

static void test_copy_fails(const char *tmp)
{
   static const char error_body[] =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      "<Error><Code>InternalError</Code><Message>We encountered an internal error.</Message></Error>";
   script_t failed  = {NULL, 500};
   script_t errored = {error_body, 200};
   run_t    run;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");

   run_op(false, "saves/a.srm", false, &failed, &run, tmp);
   CHECK(find(&run, false, "PUT") < 0 && run.calls == 1 && !run.success,
         "update: a failed copy must stop the upload and fail once");

   run_op(true, "saves/a.srm", false, &failed, &run, tmp);
   CHECK(find(&run, false, "DELETE") < 0 && run.calls == 1 && !run.success,
         "delete: a failed copy must stop the delete and fail once");

   run_op(true, "saves/a.srm", false, &errored, &run, tmp);
   CHECK(find(&run, false, "DELETE") < 0 && run.calls == 1 && !run.success,
         "delete: a 200 with an <Error> body is a failed copy");
}

static void test_no_backup_wanted(const char *tmp)
{
   script_t script = {0};
   run_t    run;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");

   run_op(false, "saves/a.srm", true, &script, &run, tmp);
   CHECK(!count_copies(&run) && find(&run, false, "PUT") >= 0
         && run.calls == 1 && run.success,
         "destructive update must upload without a copy");

   run_op(true, "saves/a.srm", true, &script, &run, tmp);
   CHECK(!count_copies(&run) && find(&run, false, "DELETE") >= 0
         && run.calls == 1 && run.success,
         "destructive delete must delete without a copy");

   run_op(false, CLOUD_SYNC_SERVER_MANIFEST, false, &script, &run, tmp);
   CHECK(!count_copies(&run) && find(&run, false, "PUT") >= 0
         && run.calls == 1 && run.success,
         "the server manifest must upload without a copy");
}

#define BIG_PART  (5u * 1024u * 1024u)
#define BIG_SIZE  (2u * BIG_PART + 4099u)

/* The SHA-256 of @len bytes of @path from @start, read here on its own */
static void sha_of(char *out, const char *path, long start, size_t len)
{
   static const char hex[] = "0123456789abcdef";
   static uint8_t     run[65536];
   struct sha256_state st;
   uint8_t digest[32];
   FILE   *f = fopen(path, "rb");
   unsigned i;

   sha256_stream_init(&st, 0);
   if (f && !fseek(f, start, SEEK_SET))
      while (len)
      {
         size_t n = len < sizeof(run) ? len : sizeof(run);
         if (fread(run, 1, n, f) != n)
            break;
         sha256_stream_update(&st, run, n);
         len -= n;
      }
   if (f)
      fclose(f);
   sha256_stream_final(&st, digest);
   for (i = 0; i < 32; i++)
   {
      out[2 * i]     = hex[digest[i] >> 4];
      out[2 * i + 1] = hex[digest[i] & 15];
   }
   out[64] = '\0';
}

/* The MD5 of the file @path, as hex */
static void md5_of(const char *path, char *out)
{
   static uint8_t run[65536];
   unsigned char  digest[16];
   MD5_CTX        md5;
   size_t         n;
   FILE          *f = fopen(path, "rb");
   MD5_Init(&md5);
   while (f && (n = fread(run, 1, sizeof(run), f)))
      MD5_Update(&md5, run, (unsigned long)n);
   if (f)
      fclose(f);
   MD5_Final(digest, &md5);
   cloud_sync_md5_hex(out, digest);
}

/* What a run asked, a letter for each: Initiate, a part's number, Complete,
 * Delete of the parts, Whole */
static const char *asked(const run_t *run)
{
   static char s[MAX_STEPS + 1];
   unsigned    i;
   for (i = 0; i < run->steps; i++)
   {
      const char *u = run->req[i].url;
      const char *n = strstr(u, "partNumber=");
      s[i] = n ? n[11] : strstr(u, "?uploads=") ? 'I'
         : !strstr(u, "?uploadId=") ? 'W'
         : !strcmp(run->req[i].method, "DELETE") ? 'D' : 'C';
   }
   s[i] = '\0';
   return s;
}

/* Cut off, the parts stay there, and the next sync sends the others */
static void test_multipart_noted(const char *big)
{
   static const struct
   {
      unsigned    fails, failing;
      int         status;
      const char *first;     /* what is asked, then and in the next sync */
      bool        ok;
      int         then;      /* what a part gets then, once */
      const char *next;
   } c[] = {
      /* no answer, once or for good */
      { 2, 1,  -1, "I1223C", true, 0, "I123C" },
      { 2, 99, -1, "I1222", false, 0, "23C" },
      { 1, 99, -1, "I111",  false, 0, "123C" },
      { 3, 99, -1, "I12333", false, 0, "3C" },
      { 3, 99, 503, "I123", false, 0, "3C" },
      /* the server says no */
      { 2, 99, 403, "I12D", false, 0, "I123C" },
      /* by then it has let go of them */
      { 3, 99, -1, "I12333", false, 404, "3I123C" }
   };
   char                 dir[96], md5[33];
   char                *note;
   unsigned             i;
   cloud_sync_version_t v;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   snprintf(dir, sizeof(dir), "%s_notes", big);
   path_mkdir(dir);
   strlcpy(s3_state_get_ptr()->notes, dir, sizeof(s3_state_get_ptr()->notes));
   note = s3_note_path("saves/big.srm");
   md5_of(big, md5);
   run_version = &v;
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      script_t script = {0};
      run_t    run;
      memset(&v, 0, sizeof(v));
      strlcpy(v.have, md5, sizeof(v.have));
      script.part_fails   = c[i].fails;
      script.part_failing = c[i].failing;
      script.part_status  = c[i].status;
      run_op(false, "saves/big.srm", true, &script, &run, big);
      CHECK(!strcmp(asked(&run), c[i].first), "noted %u: asked %s, wanted %s", i, asked(&run), c[i].first);
      CHECK(run.calls == 1 && run.success == c[i].ok, "noted %u: reported", i);
      memset(&script, 0, sizeof(script));
      memset(&v, 0, sizeof(v));
      strlcpy(v.have, md5, sizeof(v.have));
      script.part_fails   = 1;
      script.part_failing = c[i].then ? 1 : 0;
      script.part_status  = c[i].then;
      run_op(false, "saves/big.srm", true, &script, &run, big);
      CHECK(!strcmp(asked(&run), c[i].next), "noted %u: then asked %s, wanted %s", i, asked(&run), c[i].next);
      CHECK(run.calls == 1 && run.success && !strcmp(v.md5, md5), "noted %u: it is there, \"%s\"", i, v.md5);
      CHECK(!path_is_valid(note), "noted %u: and no note", i);
   }

   /* One that is sent whole goes in parts once it was cut off */
   {
      script_t script = {0};
      run_t    run;
      memset(&v, 0, sizeof(v));
      strlcpy(v.have, md5, sizeof(v.have));
      s3_note_whole("saves/big.srm", &v, BIG_SIZE);
      run_op(false, "saves/big.srm", true, &script, &run, big);
      CHECK(!strcmp(asked(&run), "I123C") && run.success, "whole: asked %s", asked(&run));
      CHECK(!path_is_valid(note), "whole: and no note");
   }

   /* A note of a week ago goes, and what it is of */
   for (i = 0; i < 2; i++)
   {
      run_t          run;
      script_t       script = {0};
      struct utimbuf t;
      memset(&run, 0, sizeof(run));
      cloud_sync_note_write(note, "saves/big.srm", md5, 5, i ? "-\n" : "up7\n");
      t.actime = t.modtime = time(NULL) - 8 * 24 * 60 * 60;
      utime(note, &t);
      stub_has_pending = false;
      cloud_sync_note_old(dir, S3_NOTE_PREFIX, s3_multipart_forget);
      CHECK(!path_is_valid(note) && stub_has_pending == !i, "old %u", i);
      if (stub_has_pending)
         CHECK(!strcmp(stub_pending.method, "DELETE") && strstr(stub_pending.url, "?uploadId=up7"),
               "old: %s %s", stub_pending.method, stub_pending.url);
      serve(&script, &run);
   }
   free(note);
   run_version = NULL;
   s3_state_get_ptr()->notes[0] = '\0';
   rmdir(dir);
}

/* A file past the multipart threshold goes up in parts, each streamed
 * from its own range of the file and signed for those bytes; when the
 * multipart start fails in transport, the whole file goes up in one
 * PUT, streamed the same way. */
static void test_multipart_streamed(const char *big)
{
   static const char base[] = "https://bucket.s3.us-east-1.amazonaws.com/retroarch/";
   static const size_t want_len[3] = { BIG_PART, BIG_PART, 4099u };
   script_t script = {0};
   run_t    run;
   char     sha[65];
   unsigned i;
   int      part = 0;

   use_endpoint(base);
   run_op(false, "saves/big.srm", true, &script, &run, big);
   CHECK(run.steps == 5, "multipart: wanted start, 3 parts, complete; got %u requests",
         run.steps);
   CHECK(run.calls == 1 && run.success, "multipart: must report success once");
   for (i = 0; i < run.steps; i++)
   {
      const stub_request_t *req = &run.req[i];
      char want[64];
      if (strcmp(req->method, "PUT"))
         continue;
      snprintf(want, sizeof(want), "partNumber=%d&uploadId=up1", part + 1);
      CHECK(strstr(req->url, want) != NULL, "multipart: part %d went to %s",
            part + 1, req->url);
      if (part < 3)
      {
         sha_of(sha, big, (long)part * (long)BIG_PART, want_len[part]);
         CHECK(req->body_len == want_len[part], "multipart: part %d is %u bytes, wanted %u",
               part + 1, (unsigned)req->body_len, (unsigned)want_len[part]);
         CHECK(!strcmp(req->body_sha, sha),
               "multipart: part %d sent other bytes than its range of the file", part + 1);
      }
      part++;
   }
   CHECK(part == 3, "multipart: %d parts went up, wanted 3", part);

   script.initiate_status = -1;
   run_op(false, "saves/big.srm", true, &script, &run, big);
   sha_of(sha, big, 0, BIG_SIZE);
   i = (unsigned)find(&run, false, "PUT");
   CHECK(run.steps == 2 && find(&run, false, "PUT") == 1,
         "multipart fallback: wanted the start, then one PUT; got %u requests", run.steps);
   if (run.steps == 2 && i == 1)
   {
      CHECK(run.req[1].body_len == BIG_SIZE && !strcmp(run.req[1].body_sha, sha),
            "multipart fallback: the single PUT must send the whole file");
      CHECK(!strstr(run.req[1].url, "partNumber="),
            "multipart fallback: the single PUT must go to the object itself");
   }
   CHECK(run.calls == 1 && run.success, "multipart fallback: must report success once");

   /* A version to replace is named where the parts become the object, and
    * nowhere before; the new one is in the answer's body */
   {
      static const char *done[] = {
         "<CompleteMultipartUploadResult><Key>k</Key><ETag>\"abc-3\"</ETag></CompleteMultipartUploadResult>",
         "<CompleteMultipartUploadResult><ETag>&quot;abc-3&quot;</ETag></CompleteMultipartUploadResult>",
         "<CompleteMultipartUploadResult><ETag>abc-3</ETag></CompleteMultipartUploadResult>",
         "<CompleteMultipartUploadResult><ETag>\"abc-3\"",
         NULL };
      cloud_sync_version_t v;
      char md5[33];
      unsigned c;
      for (c = 0; c < 5; c++)
      {
         memset(&script, 0, sizeof(script));
         script.complete_body = done[c];
         memset(&v, 0, sizeof(v));
         v.known = true;
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
         run_version = &v;
         run_op(false, "saves/big.srm", true, &script, &run, big);
         CHECK(run.steps == 5 && run.calls == 1 && run.success, "multipart, named: goes up");
         for (i = 0; i + 1 < run.steps; i++)
            CHECK(!strstr(run.req[i].headers, "If-"), "multipart: request %u asks for nothing", i);
         CHECK(strstr(run.req[run.steps - 1].headers, "If-Match: \"v1\"\r\n") != NULL,
               "multipart: the completion names the version");
         if (c < 2)
            CHECK(v.known && !v.refused && !strcmp(v.etag, "\"abc-3\""),
                  "multipart %u: the new version is \"%s\"", c, v.etag);
         else
            CHECK(!v.known && !v.refused && !*v.etag, "multipart %u: no version named", c);
         /* of all parts together, each of them replayed */
         md5_of(big, md5);
         CHECK(!strcmp(v.md5, md5), "multipart: MD5 \"%s\", wanted \"%s\"", v.md5, md5);
      }
      /* Refused: the parts are given up, and nothing is known */
      memset(&script, 0, sizeof(script));
      script.complete_status[0] = 412;
      v.known = true;
      strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      run_op(false, "saves/big.srm", true, &script, &run, big);
      CHECK(run.calls == 1 && !run.success && v.refused && !v.known,
            "multipart: a refused completion is reported as refused");
      CHECK(run.steps == 6 && !strcmp(run.req[5].method, "DELETE"),
            "multipart: and its parts are given up");
      /* Another failure refuses nothing */
      script.completes          = 0;
      script.complete_status[0] = 500;
      v.refused = false;
      v.known   = true;
      stub_heards = 0;
      run_op(false, "saves/big.srm", true, &script, &run, big);
      CHECK(stub_heards == 1, "multipart: a server that fails a call is heard");
      CHECK(run.calls == 1 && !run.success && !v.refused && !v.known,
            "multipart: a server error refuses nothing");
      /* No answer: asked for again, once. An upload that is no more may be
       * the object, whoever asked for it before */
      for (c = 0; c < 4; c++)
      {
         static const int  st[4][2] = { { -1, 200 }, { -1, 404 }, { 404, 0 }, { -1, -1 } };
         memset(&script, 0, sizeof(script));
         script.complete_status[0] = st[c][0];
         script.complete_status[1] = st[c][1];
         v.refused = false;
         v.known   = true;
         strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
         stub_silences = 0;
         run_op(false, "saves/big.srm", true, &script, &run, big);
         CHECK(stub_silences == (c == 3), "multipart: a silent server is told of %u times", stub_silences);
         CHECK(script.completes == (c == 2 ? 1 : 2) && run.calls == 1
               && run.success == (c == 0) && v.refused == (c == 1 || c == 2),
               "multipart: completion %u: asked %u times, %d, refused %d",
               c, script.completes, run.success, v.refused);
      }
      memset(&script, 0, sizeof(script));
      /* No conditional writes: completed again without */
      script.completes          = 0;
      script.complete_status[0] = 501;
      v.known = true;
      strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      run_op(false, "saves/big.srm", true, &script, &run, big);
      CHECK(run.steps == 6 && run.calls == 1 && run.success && !v.refused
            && strstr(run.req[4].headers, "If-Match")
            && !strstr(run.req[5].headers, "If-")
            && strstr(run.req[5].url, "?uploadId="),
            "multipart: completed again without the condition");
      /* The start failing, the one PUT names it */
      use_endpoint(base);
      memset(&script, 0, sizeof(script));
      script.initiate_status = -1;
      v.known = true;
      strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
      run_op(false, "saves/big.srm", true, &script, &run, big);
      CHECK(run.steps == 2 && strstr(run.req[1].headers, "If-Match: \"v1\"\r\n"),
            "multipart fallback: the single PUT names the version");
      run_version = NULL;
   }
}

/* One sent in parts is backed up all the same: it is the last request that
 * has the condition */
static void test_new_in_parts(const char *big)
{
   cloud_sync_version_t v;
   run_t                run;
   RFILE               *rfile = filestream_open(big, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   config_get_ptr()->bools.cloud_sync_destructive = false;
   s3_state_get_ptr()->refuses = CLOUD_SYNC_REFUSES;
   memset(&run, 0, sizeof(run));
   memset(&v, 0, sizeof(v));
   v.known = true;
   CHECK(s3_update("saves/big.srm", rfile, &v, on_done, &run), "must start");
   CHECK(stub_has_pending && is_copy(&stub_pending), "backed up first, got %s %s",
         stub_pending.method, stub_pending.url);
   answer(500, NULL);
   CHECK(!stub_has_pending && run.calls == 1 && !run.success, "and not sent without");
   if (rfile)
      filestream_close(rfile);
   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
}

/* An upload of nothing still goes up, with the empty payload hash */
static void test_upload_empty(const char *empty)
{
   script_t script = {0};
   run_t    run;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   run_op(false, "saves/empty.srm", true, &script, &run, empty);
   CHECK(run.steps == 1 && run.req[0].body_len == 0
         && header_is(&run.req[0], "x-amz-content-sha256", S3_EMPTY_PAYLOAD_SHA256),
         "empty upload: one PUT, no body, the empty payload hash");
   CHECK(run.calls == 1 && run.success, "empty upload: must report success once");
}

/* The URLs and the backup's names are on the heap now, not 4 to 12 KiB
 * of stack: out of memory for them, nothing starts, nothing is
 * reported, and nothing leaks. */
static void test_names_out_of_memory(const char *tmp)
{
   static const char *const what[5] = {
      "backup then upload", "backup then delete", "upload", "delete", "read"
   };
   run_t    run;
   unsigned i;

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   for (i = 0; i < 5; i++)
   {
      RFILE *rfile = NULL;
      bool   started;

      memset(&run, 0, sizeof(run));
      config_get_ptr()->bools.cloud_sync_destructive = i >= 2;
      stub_has_pending = false;
      if (i == 0 || i == 2)
         rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE);
      fail_alloc = 1;
      if (i == 0 || i == 2)
         started = s3_update("saves/a.srm", rfile, NULL, on_done, &run);
      else if (i == 4)
         started = s3_read("saves/a.srm", tmp, NULL, on_done, &run);
      else
         started = s3_free("saves/a.srm", NULL, on_done, &run);
      fail_alloc = 0;
      CHECK(!started && !stub_has_pending && !run.calls,
            "%s, out of memory: it started anyway", what[i]);
      if (rfile)
         filestream_close(rfile);
   }
}

static char *sign_failing_alloc(unsigned nth)
{
   char *sig;

   fail_alloc = nth;
   sig        = s3_calculate_signature_v4_with_time("PUT", "/key", "uploadId=x",
         "host;x-amz-content-sha256;x-amz-date", S3_EMPTY_PAYLOAD_SHA256,
         "us-east-1", S3_SERVICE, "access", "secret", "example.com",
         NULL, 0);
   fail_alloc = 0;
   return sig;
}

/* The signer allocates nothing but its result, and the index of a query
 * with more parameters than it sorts in place.  Losing either must give
 * no signature: one made without the query only shows up later, as a
 * 403 from S3. */
static void test_signer_out_of_memory(void)
{
   static char many[128];
   char       *sig = sign_failing_alloc(0);
   int         n;
   int         i;

   CHECK(sig, "the signer must sign when memory is available");
   free(sig);

   sig = sign_failing_alloc(1);
   CHECK(!sig, "no memory for the signature, but it signed: %s", sig);
   free(sig);

   sig = sign_failing_alloc(2);
   CHECK(sig, "a short query must sign without another allocation");
   free(sig);

   for (n = 0, i = 0; i < 17; i++)
      n += snprintf(many + n, sizeof(many) - n, "%sq%02d=v", i ? "&" : "", i);
   fail_alloc = 2;
   sig        = s3_calculate_signature_v4_with_time("GET", "/", many,
         "host;x-amz-content-sha256;x-amz-date", S3_EMPTY_PAYLOAD_SHA256,
         "us-east-1", S3_SERVICE, "access", "secret", "example.com",
         NULL, 0);
   fail_alloc = 0;
   CHECK(!sig, "no memory for the query index, but it signed: %s", sig);
   free(sig);
}

struct query_sink
{
   size_t len;
   char   buf[512];
};

static void query_sink_emit(void *data, const char *s, size_t len)
{
   struct query_sink *q = (struct query_sink*)data;
   if (q->len + len < sizeof(q->buf))
   {
      memcpy(q->buf + q->len, s, len);
      q->len += len;
   }
   q->buf[q->len] = '\0';
}

/* SigV4 sorts query parameters by name, then by value.  Sorting the
 * whole "name=value" string would put "a1=2" before "a=1", because '1'
 * sorts below '='. */
static void test_query_order(void)
{
   static const char *cases[][2] = {
      { "a1=2&a=1",                  "a=1&a1=2" },
      { "a-b=1&a=2",                 "a=2&a-b=1" },
      { "uploadId=x&partNumber=3",   "partNumber=3&uploadId=x" },
      { "k=2&k=1",                   "k=1&k=2" },
      { "k=10&k=1",                  "k=1&k=10" },
      { "uploads=",                  "uploads=" },
      { "",                          "" },
      { "b=2&c=3&a=1&b=1",           "a=1&b=1&b=2&c=3" }
   };
   size_t i;

   for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
   {
      struct query_sink q;
      bool              ok;
      q.len    = 0;
      q.buf[0] = '\0';
      ok       = s3_query_emit(cases[i][0], query_sink_emit, &q);
      CHECK(ok && !strcmp(q.buf, cases[i][1]),
            "query \"%s\": sorted to \"%s\", SigV4 wants \"%s\"",
            cases[i][0], q.buf, cases[i][1]);
   }
}

/* Signatures against an independent SigV4 computation (Python's
 * hashlib and hmac over the same canonical request), at time 0: the
 * plain requests, a CopyObject, a query too long for the signer's own
 * index, a URI past 4 KiB and a 150-octet secret, both signed whole. */
static void test_signature_known(void)
{
   static char many[256];
   static char long_uri[5002];
   static char long_secret[151];
   static const char *const E  = S3_EMPTY_PAYLOAD_SHA256;
   static const char *const HD = "host;x-amz-content-sha256;x-amz-date";
   struct
   {
      const char *method, *uri, *query, *region, *ak, *sk, *host, *copy;
      const char *want;
   } c[7];
   size_t i, n = 0;

   for (i = 20; i-- > 0;)
      n += (size_t)snprintf(many + n, sizeof(many) - n, "%sp%02u=%u",
            n ? "&" : "", (unsigned)i, (unsigned)(i % 3));
   long_uri[0] = '/';
   memset(long_uri + 1, 'k', 5000);
   long_uri[5001] = '\0';
   memset(long_secret, 'S', 150);
   long_secret[150] = '\0';

   c[0].method = "PUT";  c[0].uri = "/key"; c[0].query = "uploadId=x";
   c[0].region = "us-east-1"; c[0].ak = "access"; c[0].sk = "secret";
   c[0].host = "example.com"; c[0].copy = NULL;
   c[0].want = "d808fe25cbc9179929e8278876efe7eafa74c6f8e61b5fcd48f336e049b05f09";
   c[1].method = "GET";  c[1].uri = "/retroarch/saves/a.srm"; c[1].query = "";
   c[1].region = "eu-west-2"; c[1].ak = "AKIDEXAMPLE";
   c[1].sk = "wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY";
   c[1].host = "bucket.s3.eu-west-2.amazonaws.com"; c[1].copy = NULL;
   c[1].want = "88628b3cd21ef9099ec3e65c4206ffdbfbdcb1c8bcea85788f1369b50c8dce9c";
   c[2] = c[0]; c[2].uri = "/dst"; c[2].query = "partNumber=3&uploadId=abc";
   c[2].copy = "bucket/src%20name";
   c[2].want = "3b1f9dc7df0aa60e39acdbb7e83ffe00eff9d1dc48a31b667155c7728bc090c7";
   c[3] = c[0]; c[3].method = "POST"; c[3].uri = "/k"; c[3].query = "uploads=";
   c[3].want = "ea8e6b2d0d077940803de2f7528709ee5051d071c3dd9abff1cb2f2547b27456";
   c[4] = c[0]; c[4].method = "GET"; c[4].uri = "/"; c[4].query = many;
   c[4].want = "f3afef1486dc1ad64f77dc483359a0e40c69fcb4ffba1efc623f9735dc1a700d";
   c[5] = c[0]; c[5].uri = long_uri; c[5].query = "";
   c[5].want = "d5e860eac53dd460cea810f05454bbd084c3a37166a2a059ad362592f0efc2d3";
   c[6] = c[0]; c[6].query = ""; c[6].sk = long_secret;
   c[6].want = "789d5f99519bb1bc6cd055d8f9d60eaee5204e62d093b432428e7e80b77beb16";

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      char *sig = s3_calculate_signature_v4_with_time(c[i].method, c[i].uri,
            c[i].query, HD, E, c[i].region, S3_SERVICE, c[i].ak, c[i].sk,
            c[i].host, c[i].copy, 0);
      CHECK(sig && !strcmp(sig, c[i].want),
            "signature %u: %s, SigV4 gives %s", (unsigned)i,
            sig ? sig : "(none)", c[i].want);
      free(sig);
   }
}

static void on_read(void *user_data, const char *path, bool success,
      RFILE *file)
{
   (void)user_data; (void)path; (void)success;
   if (file)
      filestream_close(file);
}

/* A file is replaced only as its caller last saw it; an endpoint without
 * conditional writes gets it without, from then on. */
static void test_version_condition(const char *tmp)
{
   static char v1[]  = "ETag: \"v1\"\0";
   static char v2[]  = "ETag: \"v2\"\0";
   static const char *paths[] = { CLOUD_SYNC_SERVER_MANIFEST, "saves/a.srm" };
   http_transfer_data_t resp;
   stub_request_t       req;
   run_t                run;
   cloud_sync_version_t v;
   RFILE               *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   unsigned             i, p;
#define REPLY(st, h, b) do { req = stub_pending; stub_has_pending = false; \
      memset(&resp, 0, sizeof(resp)); resp.status = st; resp.headers = h; \
      resp.data = (char*)b; resp.len = strlen(b); \
      req.cb(NULL, &resp, req.user_data, NULL); } while (0)
#define READ(path, st, h) do { stub_has_pending = false; memset(&v, 0xff, sizeof(v)); v.keep = false; \
      v.refused = v.same = false; v.have[0] = '\0'; \
      s3_read(path, tmp, &v, on_read, NULL); REPLY(st, h, ""); } while (0)
#define PUT(path, ver) do { memset(&run, 0, sizeof(run)); stub_has_pending = false; \
      CHECK(s3_update_upload(path, rfile, ver, on_done, &run), "upload must start"); } while (0)

   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   config_get_ptr()->bools.cloud_sync_destructive = true;

   for (p = 0; p < 2; p++)
   {
      READ(paths[p], 200, v1);
      CHECK(v.known && !strcmp(v.etag, "\"v1\""), "read at v1");
      PUT(paths[p], NULL);
      CHECK(!strstr(stub_pending.headers, "If-"), "no version, no condition");
      REPLY(200, v2, "");
      PUT(paths[p], &v);
      CHECK(strstr(stub_pending.headers, "\r\nIf-Match: \"v1\"\r\n") != NULL
            && !strstr(stub_pending.headers, "if-match"),
            "wanted If-Match v1, unsigned, in %s", stub_pending.headers);
      REPLY(200, v2, "");
      CHECK(run.calls == 1 && run.success && v.known && !v.refused
            && !strcmp(v.etag, "\"v2\""), "the write succeeds, and leaves v2");
      PUT(paths[p], &v);
      CHECK(strstr(stub_pending.headers, "If-Match: \"v2\"\r\n") != NULL, "then v2");
      REPLY(412, NULL, "<Error><Code>PreconditionFailed</Code></Error>");
      CHECK(run.calls == 1 && !run.success && v.refused && !v.known,
            "a refused write fails, once, as refused");
      v.refused = false;
      v.known   = true;
      strlcpy(v.etag, "\"v2\"", sizeof(v.etag));
      PUT(paths[p], &v);
      REPLY(409, NULL, "<Error><Code>ConditionalRequestConflict</Code></Error>");
      CHECK(run.calls == 1 && !run.success && v.refused, "another write under way refuses too");
      v.refused = false;
      PUT(paths[p], &v);
      CHECK(!strstr(stub_pending.headers, "If-"), "nothing known, nothing asked");
      REPLY(503, NULL, "");
      CHECK(!v.refused, "a server error refuses nothing");
      /* unconditional, a 409 is not about the version */
      PUT(paths[p], &v);
      REPLY(409, NULL, "<Error><Code>OperationAborted</Code></Error>");
      CHECK(!v.refused, "nor a conflict nobody asked about");

      READ(paths[p], 404, NULL);
      CHECK(v.known && !*v.etag, "read as not there");
      PUT(paths[p], &v);
      CHECK(strstr(stub_pending.headers, "If-None-Match: *\r\n") != NULL, "none there: must stay so");
      REPLY(200, v1, "");
      READ(paths[p], 503, NULL);
      CHECK(!v.known, "not read, not known");
      PUT(paths[p], &v);
      CHECK(!strstr(stub_pending.headers, "If-"), "not read: no condition");
      REPLY(200, v1, "");
   }

   /* The copy kept of the file replaced is asked for nothing; the upload
    * after it is */
   config_get_ptr()->bools.cloud_sync_destructive = false;
   READ("saves/a.srm", 200, v1);
   memset(&run, 0, sizeof(run));
   stub_has_pending = false;
   v.md5[0]         = '\0';
   CHECK(s3_update("saves/a.srm", rfile, &v, on_done, &run), "update must start");
   for (i = 0; i < 4 && stub_has_pending
         && (strcmp(stub_pending.method, "PUT") || strstr(stub_pending.url, "deleted/")); i++)
   {
      CHECK(!strstr(stub_pending.headers ? stub_pending.headers : "", "If-"),
            "%s asks for no version", stub_pending.method);
      REPLY(200, NULL, "");
   }
   CHECK(i > 0, "a copy is kept first");
   CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT")
         && strstr(stub_pending.headers, "If-Match: \"v1\"\r\n")
         && !strstr(stub_pending.url, "deleted/"),
         "the upload after the backup names the version");
   REPLY(412, NULL, "");
   CHECK(run.calls == 1 && !run.success && v.refused, "and is refused as any other");
   CHECK(!*v.md5, "one refused was not stored");
   config_get_ptr()->bools.cloud_sync_destructive = true;

   /* What was sent is told by its MD5 */
   {
      char md5[33];
      md5_of(tmp, md5);
      PUT("saves/a.srm", &v);
      REPLY(200, v1, "");
      CHECK(!strcmp(v.md5, md5), "sent: MD5 \"%s\", wanted \"%s\"", v.md5, md5);
      v.md5[0] = '\0';
      PUT("saves/a.srm", &v);
      REPLY(500, NULL, "");
      CHECK(!*v.md5, "not stored: none");
      v.known = false;
   }

   /* No conditional writes: sent again without, and reported once */
   for (i = 0; i < 2; i++)
   {
      READ(CLOUD_SYNC_SERVER_MANIFEST, 200, v1);
      PUT(CLOUD_SYNC_SERVER_MANIFEST, &v);
      if (!i)
      {
         CHECK(strstr(stub_pending.headers, "If-Match") != NULL, "asked for at first");
         REPLY(501, NULL, "<Error><Code>NotImplemented</Code></Error>");
         CHECK(!run.calls && stub_has_pending, "sent again");
      }
      CHECK(!strstr(stub_pending.headers, "If-"), "try %u: without the condition", i);
      REPLY(200, v2, "");
      CHECK(run.calls == 1 && run.success && !v.refused, "and reported once");
   }
   /* until the endpoint is another */
   strlcpy(config_get_ptr()->arrays.s3_url, "https://other.s3.us-east-1.amazonaws.com/",
         sizeof(config_get_ptr()->arrays.s3_url));
   strlcpy(config_get_ptr()->arrays.access_key_id, "k", sizeof(config_get_ptr()->arrays.access_key_id));
   strlcpy(config_get_ptr()->arrays.secret_access_key, "s", sizeof(config_get_ptr()->arrays.secret_access_key));
   s3_sync_begin(NULL, NULL);
   READ(CLOUD_SYNC_SERVER_MANIFEST, 200, v1);
   PUT(CLOUD_SYNC_SERVER_MANIFEST, &v);
   CHECK(strstr(stub_pending.headers, "If-Match") != NULL, "another endpoint is asked again");
   REPLY(200, v2, "");
   filestream_close(rfile);

   /* A delete removes only the version named, and none is known after */
   {
      static const struct { int status; const char *body; bool ok, refused, known; } d[] = {
         { 204, "", true,  false, false },
         { 404, "<Error><Code>NoSuchKey</Code></Error>", true, false, false },
         { 412, "<Error><Code>PreconditionFailed</Code></Error>", false, true, false },
         { 409, "<Error><Code>ConditionalRequestConflict</Code></Error>", false, true, false },
         { 500, "", false, false, true }
      };
#define FREE(ver) do { memset(&run, 0, sizeof(run)); stub_has_pending = false; \
      CHECK(s3_free("saves/a.srm", ver, on_done, &run), "delete must start"); } while (0)
#define NAMED() do { memset(&v, 0, sizeof(v)); v.known = true; \
      strlcpy(v.etag, "\"v1\"", sizeof(v.etag)); } while (0)
      use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
      config_get_ptr()->bools.cloud_sync_destructive = true;
      for (i = 0; i < sizeof(d) / sizeof(d[0]); i++)
      {
         NAMED();
         FREE(&v);
         CHECK(!strcmp(stub_pending.method, "DELETE")
               && strstr(stub_pending.headers, "\r\nIf-Match: \"v1\"\r\n")
               && !strstr(stub_pending.headers, "if-match"),
               "delete names the version, unsigned, got %s", stub_pending.headers);
         REPLY(d[i].status, NULL, d[i].body);
         CHECK(run.calls == 1 && run.success == d[i].ok && v.refused == d[i].refused
               && v.known == d[i].known, "delete answered %d: ok %d refused %d known %d",
               d[i].status, run.success, v.refused, v.known);
      }
      /* Nothing to name: whatever is there goes */
      for (i = 0; i < 3; i++)
      {
         memset(&v, 0, sizeof(v));
         v.known = i == 1;
         FREE(i == 2 ? NULL : &v);
         CHECK(!strstr(stub_pending.headers, "If-"), "delete %u asks for nothing", i);
         REPLY(409, NULL, "");
         CHECK(!v.refused, "and an answer it did not ask for refuses nothing");
      }
      /* The copy kept of it is asked for nothing; the delete after it is */
      config_get_ptr()->bools.cloud_sync_destructive = false;
      NAMED();
      FREE(&v);
      CHECK(stub_has_pending && !strcmp(stub_pending.method, "PUT")
            && !strstr(stub_pending.headers, "If-"), "the copy asks for nothing");
      REPLY(200, NULL, "");
      CHECK(stub_has_pending && !strcmp(stub_pending.method, "DELETE")
            && strstr(stub_pending.headers, "If-Match: \"v1\"\r\n"),
            "the delete after the backup names the version");
      REPLY(412, NULL, "");
      CHECK(run.calls == 1 && !run.success && v.refused, "and is refused as any other");
      config_get_ptr()->bools.cloud_sync_destructive = true;
      /* No conditional requests: sent again without, and from then on */
      for (i = 0; i < 2; i++)
      {
         NAMED();
         FREE(&v);
         if (!i)
         {
            CHECK(strstr(stub_pending.headers, "If-Match") != NULL, "asked for at first");
            REPLY(501, NULL, "<Error><Code>NotImplemented</Code></Error>");
            CHECK(!run.calls && stub_has_pending, "sent again");
         }
         CHECK(!strstr(stub_pending.headers, "If-"), "delete %u: without the condition", i);
         REPLY(204, NULL, "");
         CHECK(run.calls == 1 && run.success && !v.refused, "and reported once");
      }
#undef FREE
#undef NAMED
   }

   /* A reader that has a file is not sent it again: asked by its MD5,
    * which is the version of an object sent whole */
   {
      static const char *have[] = { "0123456789abcdef0123456789abcdef", "",
         "0123456789abcdef", "0123456789abcdef0123456789abcde\"" };
      use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
      for (i = 0; i < 4; i++)
      {
         memset(&v, 0, sizeof(v));
         strlcpy(v.have, have[i], sizeof(v.have));
         memset(&run, 0, sizeof(run));
         stub_has_pending = false;
         CHECK(s3_read("saves/a.srm", tmp, &v, on_done, &run), "read must start");
         if (i)
         {
            CHECK(!strstr(stub_pending.headers, "If-"), "read %u names nothing", i);
            REPLY(304, NULL, "");
            CHECK(run.calls == 1 && !run.success && !v.same && !v.known,
                  "and an answer it did not ask for is a failure");
            continue;
         }
         CHECK(strstr(stub_pending.headers,
                  "\r\nIf-None-Match: \"0123456789abcdef0123456789abcdef\"\r\n")
               && !strstr(stub_pending.headers, "if-none-match"),
               "read names the file had, unsigned, got %s", stub_pending.headers);
         REPLY(304, NULL, "");
         CHECK(run.calls == 1 && run.success && v.same && v.known && !v.refused
               && !strcmp(v.etag, "\"0123456789abcdef0123456789abcdef\""),
               "the server has it: ok %d same %d \"%s\"", run.success, v.same, v.etag);
      }
      /* Another file is sent as ever */
      memset(&v, 0, sizeof(v));
      strlcpy(v.have, have[0], sizeof(v.have));
      stub_has_pending = false;
      s3_read("saves/a.srm", tmp, &v, on_read, NULL);
      REPLY(200, v1, "");
      CHECK(!v.same && v.known && !strcmp(v.etag, "\"v1\""), "another file: its own version");
      stub_has_pending = false;
      s3_read("saves/a.srm", tmp, &v, on_read, NULL);
      REPLY(404, NULL, "<Error><Code>NoSuchKey</Code></Error>");
      CHECK(!v.same && v.known && !*v.etag, "no file: none");
   }
}

/* Hands the tap of the download begun @plan: a letter is that byte, a '|'
 * ends a run, and a '<' is the file starting over */
static void feed(const char *plan)
{
   const char *run = plan;
   for (;; plan++)
   {
      if (*plan && *plan != '|' && *plan != '<')
         continue;
      if (plan > run)
         stub_tap(stub_tap_data, run, (size_t)(plan - run));
      if (*plan == '<')
         stub_tap(stub_tap_data, NULL, 0);
      if (!*plan)
         break;
      run = plan + 1;
   }
}

/* A file read comes with the MD5 of what was received: hashed as it came,
 * so nobody reads the file back for it.  Only of a file that is handed
 * over, and of nothing an earlier request or attempt received. */
static void test_read_hashes(const char *tmp)
{
   static char v1[]   = "ETag: \"v1\"\0";
   static char gone[] = "<Error><Code>NoSuchKey</Code></Error>";
   static const struct { const char *plan; int status; const char *body;
      bool file; const char *have; const char *want; } c[] = {
      { "hel|lo",      200, "",   true,  "", "5d41402abc4b2a76b9719d911017c592" },
      { "hello",       200, "",   true,  "", "5d41402abc4b2a76b9719d911017c592" },
      { "junk<hello",  200, "",   true,  "", "5d41402abc4b2a76b9719d911017c592" },
      { "junk<he|llo", 200, "",   true,  "", "5d41402abc4b2a76b9719d911017c592" },
      { "",            200, "",   true,  "", "d41d8cd98f00b204e9800998ecf8427e" },
      { "junk<",       200, "",   true,  "", "d41d8cd98f00b204e9800998ecf8427e" },
      { "hello",       500, "",   true,  "", "" },
      { "hello",       404, gone, true,  "", "" },
      { "hello",       200, "",   false, "", "" },
      { "",            304, "",   true,  "5d41402abc4b2a76b9719d911017c592", "" }
   };
   http_transfer_data_t resp;
   stub_request_t       req;
   cloud_sync_version_t v;
   unsigned             i;

   CHECK((cloud_sync_s3.flags & CLOUD_SYNC_DRIVER_FLG_HASHES) != 0,
         "the driver says it hashes what it reads");
   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   for (i = 0; i <= sizeof(c) / sizeof(c[0]); i++)
   {
      /* the last time round, with nobody to tell */
      bool told = i < sizeof(c) / sizeof(c[0]);
      unsigned k = told ? i : 0;
      remove(tmp);
      if (c[k].file)
         filestream_write_file(tmp, "hello", 5);
      memset(&v, 0, sizeof(v));
      strlcpy(v.have, c[k].have, sizeof(v.have));
      stub_has_pending = false;
      stub_tap         = NULL;
      CHECK(s3_read("saves/a.srm", tmp, told ? &v : NULL, on_read, NULL) && stub_tap
            && stub_tap_data == stub_pending.user_data,
            "read %u: the download is tapped, for its own request", i);
      if (!stub_tap)
         continue;
      feed(c[k].plan);
      req              = stub_pending;
      stub_has_pending = false;
      memset(&resp, 0, sizeof(resp));
      resp.status  = c[k].status;
      resp.headers = c[k].status == 200 ? v1 : NULL;
      resp.data    = (char*)c[k].body;
      resp.len     = strlen(c[k].body);
      req.cb(NULL, &resp, req.user_data, NULL);
      CHECK(!strcmp(v.md5, told ? c[k].want : ""),
            "read %u (\"%s\", %d): MD5 \"%s\", wanted \"%s\"",
            i, c[k].plan, c[k].status, v.md5, c[k].want);
   }
   filestream_write_file(tmp, "SAVEDATA", 8);
}

/* What a list handed over, and how */
static char listed[512];
static bool listed_file;
static void on_list(void *user_data, const char *path, bool success, RFILE *file)
{
   run_t  *run = (run_t*)user_data;
   int64_t n   = file ? filestream_read(file, listed, sizeof(listed) - 1) : 0;
   (void)path;
   listed[n > 0 ? n : 0] = '\0';
   listed_file           = file != NULL;
   if (file)
      filestream_close(file);
   run->calls++;
   run->success = success;
}

/* The bucket lists the objects under the sync's prefix, a page at a time */
static void test_list(const char *tmp)
{
#define MD5 "0123456789abcdef0123456789abcdef"
#define OBJ(k, e) "<Contents><Key>" k "</Key><LastModified>2026-12-25T00:00:00.000Z</LastModified>" \
      "<ETag>&quot;" e "&quot;</ETag><Size>3</Size></Contents>"
#define HEAD "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n" \
      "<ListBucketResult xmlns=\"http://s3.amazonaws.com/doc/2006-03-01/\"><Name>bucket</Name>" \
      "<Prefix>retroarch/</Prefix><EncodingType>url</EncodingType>"
   static const char page1[] = HEAD "<IsTruncated>true</IsTruncated>"
      "<NextContinuationToken>tok/1=</NextContinuationToken>"
      OBJ("retroarch/manifest.server", MD5)
      OBJ("retroarch/saves/it%27s+a+%231%2B.srm", MD5)
      OBJ("retroarch/deleted/saves/a.srm-261225-000000-000", MD5)
      OBJ("retroarch/saves/", MD5)
      OBJ("other/x.srm", MD5)
      "</ListBucketResult>";
   static const char page2[] = HEAD "<IsTruncated>false</IsTruncated>"
      OBJ("retroarch/saves/big.srm", "0123456789abcdef0123456789abcdef-3")
      OBJ("retroarch/saves/UP.srm", "0123456789ABCDEF0123456789abcdef")
      "<Contents><Key>retroarch/saves/bare.srm</Key></Contents>"
      "</ListBucketResult>";
   static const char *bad[] = {
      HEAD "<IsTruncated>true</IsTruncated>" OBJ("retroarch/saves/a.srm", MD5) "</ListBucketResult>",
      HEAD "<IsTruncated>false</IsTruncated>" OBJ("retroarch/saves/a.srm", MD5),
      "<Error><Code>AccessDenied</Code></Error>", "" };
   static const struct { const char *url, *first; } shape[] = {
      { "https://bucket.s3.us-east-1.amazonaws.com/retroarch/",
        "https://bucket.s3.us-east-1.amazonaws.com/?encoding-type=url&list-type=2&prefix=retroarch%2F" },
      { "https://s3.us-east-1.amazonaws.com/bucket/retroarch",
        "https://s3.us-east-1.amazonaws.com/bucket?encoding-type=url&list-type=2&prefix=retroarch%2F" },
      { "https://bucket.s3.us-east-1.amazonaws.com",
        "https://bucket.s3.us-east-1.amazonaws.com/?encoding-type=url&list-type=2&prefix=" } };
   http_transfer_data_t resp;
   stub_request_t       req;
   run_t                run;
   unsigned             i;

   for (i = 0; i < 3; i++)
   {
      use_endpoint(shape[i].url);
      memset(&run, 0, sizeof(run));
      stub_has_pending = false;
      CHECK(s3_list(tmp, on_list, &run), "the list must start for %s", shape[i].url);
      CHECK(stub_has_pending && !strcmp(stub_pending.method, "GET")
            && !strcmp(stub_pending.url, shape[i].first),
            "the bucket is asked, got %s", stub_pending.url);
      CHECK(strstr(stub_pending.headers, "Authorization: AWS4-HMAC-SHA256 "),
            "and the request is signed");
      if (i == 2)
      {
         /* no prefix: every key is the sync's */
         REPLY(200, NULL, HEAD "<IsTruncated>false</IsTruncated>" OBJ("saves/a.srm", MD5) "</ListBucketResult>");
         CHECK(run.calls == 1 && run.success && !strcmp(listed, "saves/a.srm\t\"" MD5 "\"\t" MD5 "\n"),
               "no prefix: got \"%s\"", listed);
         continue;
      }
      REPLY(200, NULL, page1);
      CHECK(stub_has_pending && strstr(stub_pending.url,
               "?continuation-token=tok%2F1%3D&encoding-type=url&list-type=2&prefix=retroarch%2F"),
            "the next page is asked for from where the first ended, got %s", stub_pending.url);
      REPLY(200, NULL, page2);
      CHECK(!stub_has_pending && run.calls == 1 && run.success && listed_file, "and that is all");
      CHECK(!strcmp(listed, "saves/it's a #1+.srm\t\"" MD5 "\"\t" MD5 "\n"
               "saves/big.srm\t\"" MD5 "-3\"\nsaves/UP.srm\t\"0123456789ABCDEF0123456789abcdef\"\n"
               "saves/bare.srm\n"),
            "the objects, each with its version, and its MD5 where that is it: got \"%s\"", listed);
   }
   /* A URL the bucket cannot be told from has no list */
   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   strlcpy(s3_state_get_ptr()->bucket, "another", sizeof(s3_state_get_ptr()->bucket));
   stub_has_pending = false;
   CHECK(!s3_list(tmp, on_list, &run) && !stub_has_pending, "no bucket in the URL, no list");
   use_endpoint("https://bucketeer.s3.us-east-1.amazonaws.com/retroarch/");
   strlcpy(s3_state_get_ptr()->bucket, "bucket", sizeof(s3_state_get_ptr()->bucket));
   CHECK(!s3_list(tmp, on_list, &run) && !stub_has_pending, "nor with one that only starts the host's name");

   /* Nothing there is an empty list, and one that cannot be whole is none */
   use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
   memset(&run, 0, sizeof(run));
   s3_list(tmp, on_list, &run);
   REPLY(200, NULL, HEAD "<KeyCount>0</KeyCount><IsTruncated>false</IsTruncated></ListBucketResult>");
   CHECK(run.calls == 1 && run.success && !listed_file && access(tmp, F_OK) != 0,
         "no objects: an empty list, and no file");
   for (i = 0; i < 6; i++)
   {
      memset(&run, 0, sizeof(run));
      stub_has_pending = false;
      s3_list(tmp, on_list, &run);
      if (i < 4)
         REPLY(200, NULL, bad[i]);
      else if (i == 4)
         REPLY(403, NULL, "<Error><Code>AccessDenied</Code></Error>");
      else
      {
         REPLY(200, NULL, page1);
         REPLY(500, NULL, "");
      }
      CHECK(!stub_has_pending && run.calls == 1 && !run.success && !listed_file
            && access(tmp, F_OK) != 0, "list %u: must fail, once, and leave no file", i);
   }
   {
      FILE *f = fopen(tmp, "wb");
      if (f)
      {
         fputs("SAVEDATA", f);
         fclose(f);
      }
   }
#undef MD5
#undef OBJ
#undef HEAD
}

/* What a URL is signed for */
static void test_regions(void)
{
   static const struct { const char *url, *bucket, *region; } c[] = {
      { "https://b.s3.eu-west-1.amazonaws.com/ra/",           "b", "eu-west-1" },
      { "https://b.s3-eu-west-1.amazonaws.com/ra/",           "b", "eu-west-1" },
      { "https://b.s3.amazonaws.com/ra/",                     "b", "us-east-1" },
      { "https://b.s3-external-1.amazonaws.com/ra/",          "b", "us-east-1" },
      { "https://b.s3.dualstack.eu-west-1.amazonaws.com/ra/", "b", "eu-west-1" },
      { "https://b.s3-fips.dualstack.us-west-2.amazonaws.com/", "b", "us-west-2" },
      { "https://b.s3.cn-north-1.amazonaws.com.cn/ra/",       "b", "cn-north-1" },
      { "https://b.s3-accelerate.amazonaws.com/ra/",          "b", "us-east-1" },
      { "https://s3.eu-west-1.amazonaws.com/b/ra/",           "b", "eu-west-1" },
      { "https://s3-eu-west-1.amazonaws.com/b/ra/",           "b", "eu-west-1" },
      { "https://s3.dualstack.eu-west-1.amazonaws.com/b/",    "b", "eu-west-1" },
      { "https://s3.amazonaws.com/b/ra/",                     "b", "us-east-1" },
      { "https://b.nyc3.digitaloceanspaces.com/ra/",          "b", "nyc3" },
      { "https://nyc3.digitaloceanspaces.com/b/ra/",          "b", "nyc3" },
      { "https://b.us-east-1.linodeobjects.com/ra/",          "b", "us-east-1" },
      { "https://eu-central-1.linodeobjects.com/b/ra/",       "b", "eu-central-1" },
      { "https://b.s3.us-west-004.backblazeb2.com/ra/",       "b", "us-west-004" },
      { "https://s3.us-west-004.backblazeb2.com/b/ra/",       "b", "us-west-004" },
      { "https://acct.r2.cloudflarestorage.com/b/ra/",        "b", "auto" },
      { "http://127.0.0.1:9000/b/ra/",                        "b", "us-east-1" }
   };
   unsigned i;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      const s3_state_t *s3_st = s3_state_get_ptr();
      use_endpoint(c[i].url);
      CHECK(!strcmp(s3_st->bucket, c[i].bucket) && !strcmp(s3_st->region, c[i].region),
            "%s: bucket \"%s\", region \"%s\"; wanted \"%s\", \"%s\"", c[i].url,
            s3_st->bucket, s3_st->region, c[i].bucket, c[i].region);
   }
}

/* Whichever allocation fails, no request goes without its condition */
static void test_condition_out_of_memory(const char *tmp)
{
   cloud_sync_version_t v;
   unsigned             i, n, sent = 0, not_sent = 0;
   run_t                run;

   for (i = 0; i < 3; i++)
      for (n = 1; n <= 40; n++)
      {
         bool   started;
         RFILE *rfile = i < 2 ? filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE) : NULL;
         use_endpoint("https://bucket.s3.us-east-1.amazonaws.com/retroarch/");
         config_get_ptr()->bools.cloud_sync_destructive = true;
         stub_has_pending = false;
         memset(&run, 0, sizeof(run));
         memset(&v, 0, sizeof(v));
         v.known = true;
         if (i)
            strlcpy(v.etag, "\"v1\"", sizeof(v.etag));
         fail_alloc = n;
         started    = i < 2 ? s3_update("saves/a.srm", rfile, &v, on_done, &run)
            : s3_free("saves/a.srm", &v, on_done, &run);
         fail_alloc = 0;
         CHECK(started == stub_has_pending && !run.calls, "%u, %u: started %d", i, n, started);
         if (stub_has_pending)
         {
            sent++;
            CHECK(strstr(stub_pending.headers, i ? "If-Match: \"v1\"\r\n" : "If-None-Match: *\r\n"),
                  "%u, allocation %u failed: sent without its condition", i, n);
            answer(200, NULL);
         }
         else
            not_sent++;
         if (rfile)
            filestream_close(rfile);
      }
   CHECK(sent && not_sent > 3, "%u sent, %u not", sent, not_sent);
}

int main(void)
{
   char  tmp[64];
   char  big[80];
   FILE *f;

   /* in the current directory: a native Windows build has no /tmp */
   snprintf(tmp, sizeof(tmp), "s3_backup_%ld", (long)getpid());
   if ((f = fopen(tmp, "wb")))
   {
      fputs("SAVEDATA", f);
      fclose(f);
   }

   test_update_virtual_hosted(tmp);
   test_update_path_style(tmp);
   test_delete(tmp);
   test_nothing_to_keep(tmp);
   test_copy_source_refused(tmp);
   test_backup_names_differ();
   test_copy_fails(tmp);
   test_missing_or_failed(tmp);
   test_new_files(tmp);
   test_new_is_there(tmp);
   test_no_backup_wanted(tmp);
   test_names_out_of_memory(tmp);
   test_condition_out_of_memory(tmp);

   snprintf(big, sizeof(big), "%s.big", tmp);
   if ((f = fopen(big, "wb")))
   {
      unsigned i;
      for (i = 0; i < BIG_SIZE; i++)
         fputc((int)((i * 31u + (i >> 13)) % 251u), f);
      fclose(f);
   }
   test_multipart_streamed(big);
   test_multipart_noted(big);
   test_new_in_parts(big);
   remove(big);

   snprintf(big, sizeof(big), "%s.empty", tmp);
   if ((f = fopen(big, "wb")))
      fclose(f);
   test_upload_empty(big);
   remove(big);

   test_signer_out_of_memory();
   test_query_order();
   test_signature_known();
   test_version_condition(tmp);
   test_list(tmp);
   test_read_hashes(tmp);
   test_regions();

   remove(tmp);

   if (failures)
   {
      printf("\n%u check(s) failed\n", failures);
      return 1;
   }
   printf("\nall S3 backup checks passed\n");
   return 0;
}
