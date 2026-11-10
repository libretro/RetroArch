/* Harness for the Google Drive driver's uploads under non-destructive
 * sync.
 *
 * With destructive sync off, a Google Drive delete keeps the server's
 * copy, renamed in place to <name>-<yymmdd-hhmmss>, but an upload
 * replaced the file's content outright: the setting protected against
 * deletes and not against overwrites.  An upload to an existing file
 * now first asks Drive to copy it (files.copy) to that name in the
 * oldest of its same-named folders, then PATCHes the new content.  The
 * test plays the Drive API and checks, request by request:
 *
 * - the copy comes before the PATCH, is made from the right file, into
 *   the oldest of its same-named folders, under <name>-<yymmdd-hhmmss>;
 * - a failed copy stops the upload, reported once, with no PATCH;
 * - a 401 on the copy refreshes the token and goes round again, and the
 *   PATCH after a successful copy still has its own 401 retry;
 * - destructive sync, a file that does not exist yet (created, nothing
 *   to keep) and the server manifest skip the copy.
 *
 * It also checks lookups when a folder name appears twice (#19244).
 *
 * Includes the driver's translation unit so it is tested as shipped.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <unistd.h>

#include <boolean.h>
#include <streams/file_stream.h>

#include "../../../network/cloud_sync/google_drive.c"

#include "stubs_retroarch.h"

#define MAX_STEPS 24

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

typedef enum { REQ_OTHER, REQ_SEARCH, REQ_COPY, REQ_PATCH, REQ_CREATE, REQ_TOKEN } req_kind_t;

typedef struct
{
   bool exists;          /* search finds the file */
   int  copy_status[4];  /* consumed in order; 0 = 200 */
   int  patch_status[4];
} script_t;

typedef struct
{
   stub_request_t req[MAX_STEPS];
   req_kind_t     kind[MAX_STEPS];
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

static req_kind_t classify(const stub_request_t *req)
{
   if (strstr(req->url, "oauth2.googleapis.com/token"))
      return REQ_TOKEN;
   if (strstr(req->url, "/files?q="))
      return REQ_SEARCH;
   if (strstr(req->url, "/copy"))
      return REQ_COPY;
   if (!strcmp(req->method, "PATCH") && strstr(req->url, "uploadType=media"))
      return REQ_PATCH;
   if (!strcmp(req->method, "POST") && !strcmp(req->url, GDRIVE_API_BASE "/files"))
      return REQ_CREATE;
   return REQ_OTHER;
}

static void run_update(const char *path, bool destructive,
      const script_t *script, run_t *run, const char *tmp)
{
   static char found[]   = "{\"files\":[{\"id\":\"FILE1\"}]}";
   static char none[]    = "{\"files\":[]}";
   static char copied[]  = "{\"id\":\"COPY1\"}";
   static char created[] = "{\"id\":\"NEW1\"}";
   static char token[]   = "{\"access_token\":\"token-2\",\"expires_in\":3599}";
   static char empty[]   = "{}";
   unsigned ncopy = 0, npatch = 0;
   RFILE *rfile;

   memset(run, 0, sizeof(*run));
   config_get_ptr()->bools.cloud_sync_destructive = destructive;
   strlcpy(gdrive_st.access_token, "token-1", sizeof(gdrive_st.access_token));
   stub_has_pending        = false;
   stub_pending.overlapped = false;

   rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   CHECK(gdrive_update(path, rfile, on_done, run), "%s: update must start", path);

   while (stub_has_pending && run->steps < MAX_STEPS)
   {
      http_transfer_data_t resp;
      stub_request_t req = stub_pending;
      req_kind_t kind    = classify(&req);

      stub_has_pending = false;
      run->kind[run->steps]  = kind;
      run->req[run->steps++] = req;

      memset(&resp, 0, sizeof(resp));
      resp.status = 200;
      resp.data   = empty;
      switch (kind)
      {
         case REQ_SEARCH: resp.data = script->exists ? found : none; break;
         case REQ_COPY:
            if (ncopy < 4 && script->copy_status[ncopy])
               resp.status = script->copy_status[ncopy];
            ncopy++;
            resp.data = copied;
            break;
         case REQ_PATCH:
            if (npatch < 4 && script->patch_status[npatch])
               resp.status = script->patch_status[npatch];
            npatch++;
            break;
         case REQ_CREATE: resp.data = created; break;
         case REQ_TOKEN:  resp.data = token;   break;
         default: break;
      }
      resp.len = strlen(resp.data);
      req.cb(NULL, &resp, req.user_data, NULL);
   }

   CHECK(!stub_pending.overlapped, "%s: requests overlapped", path);
   filestream_close(rfile);
}

static int find(const run_t *run, req_kind_t kind, unsigned from)
{
   unsigned i;
   for (i = from; i < run->steps; i++)
      if (run->kind[i] == kind)
         return (int)i;
   return -1;
}

static unsigned count(const run_t *run, req_kind_t kind)
{
   unsigned i, n = 0;
   for (i = 0; i < run->steps; i++)
      n += (run->kind[i] == kind);
   return n;
}

/* {"name":"a.srm-yymmdd-hhmmss","parents":["F_SAVES"]} */
static bool copy_body_ok(const char *body)
{
   static const char want[] = "{\"name\":\"a.srm-";
   const char *p = body + sizeof(want) - 1;
   int i;
   if (strncmp(body, want, sizeof(want) - 1))
      return false;
   for (i = 0; i < 13; i++)
      if (i == 6 ? p[i] != '-' : !isdigit((unsigned char)p[i]))
         return false;
   return !strcmp(p + 13, "\",\"parents\":[\"F_SAVES\"]}");
}

static void test_copy_then_patch(const char *tmp)
{
   script_t script = {true, {0}, {0}};
   run_t    run;
   int      copy, patch;

   run_update("saves/a.srm", false, &script, &run, tmp);
   copy  = find(&run, REQ_COPY, 0);
   patch = find(&run, REQ_PATCH, 0);

   CHECK(copy >= 0, "non-destructive upload must copy the existing file first");
   CHECK(patch >= 0, "non-destructive upload must still upload");
   CHECK(copy < 0 || patch < 0 || copy < patch, "the copy must come before the PATCH");
   if (copy >= 0)
   {
      CHECK(!strcmp(run.req[copy].url, GDRIVE_API_BASE "/files/FILE1/copy"),
            "the copy must be made from the file being replaced, got %s",
            run.req[copy].url);
      CHECK(copy_body_ok(run.req[copy].body),
            "the copy must be named a.srm-<yymmdd-hhmmss> in the same folder, got %s",
            run.req[copy].body);
   }
   if (patch >= 0)
   {
      CHECK(run.req[patch].streamed && run.req[patch].rewound,
            "the upload body must be pulled from the open file and restart");
      CHECK(run.req[patch].body_len == 8
            && !strcmp(run.req[patch].body, "SAVEDATA"),
            "the upload must carry the whole file, got %u bytes \"%s\"",
            (unsigned)run.req[patch].body_len, run.req[patch].body);
   }
   CHECK(run.calls == 1 && run.success, "non-destructive upload must succeed once");
}

static void test_copy_fails(const char *tmp)
{
   script_t script = {true, {500}, {0}};
   run_t    run;

   run_update("saves/a.srm", false, &script, &run, tmp);
   CHECK(!count(&run, REQ_PATCH), "a failed copy must stop the upload");
   CHECK(run.calls == 1 && !run.success, "a failed copy must report failure once");
}

static void test_token_refresh(const char *tmp)
{
   script_t script = {true, {401}, {401}};
   run_t    run;

   run_update("saves/a.srm", false, &script, &run, tmp);
   CHECK(count(&run, REQ_TOKEN) == 2,
         "a 401 on the copy and a 401 on the PATCH must each refresh the token, saw %u",
         count(&run, REQ_TOKEN));
   CHECK(count(&run, REQ_COPY) == 2 && count(&run, REQ_PATCH) == 2,
         "copy and PATCH must each be retried once after the refresh");
   CHECK(run.calls == 1 && run.success, "one 401 each must still succeed, once");
   {
      int first = find(&run, REQ_PATCH, 0);
      int again = first >= 0 ? find(&run, REQ_PATCH, (unsigned)first + 1) : -1;
      CHECK(again >= 0, "the PATCH must be sent a second time");
      if (again >= 0)
      {
         CHECK(!strcmp(run.req[again].body, "SAVEDATA"),
               "the retried PATCH must carry the whole file again, got \"%s\"",
               run.req[again].body);
         CHECK(strstr(run.req[again].headers, "Bearer token-2\r\n") != NULL,
               "the retried PATCH must carry the refreshed token, got %s",
               run.req[again].headers);
      }
   }
   CHECK(!strcmp(gdrive_st.access_token, "token-2"),
         "the refreshed token must be the one held, got %s",
         gdrive_st.access_token);
}

static void test_no_backup_wanted(const char *tmp)
{
   script_t exists  = {true, {0}, {0}};
   script_t missing = {false, {0}, {0}};
   run_t    run;

   run_update("saves/a.srm", true, &exists, &run, tmp);
   CHECK(!count(&run, REQ_COPY) && count(&run, REQ_PATCH) == 1
         && run.calls == 1 && run.success,
         "destructive upload must PATCH without a copy");

   run_update("saves/a.srm", false, &missing, &run, tmp);
   CHECK(!count(&run, REQ_COPY) && count(&run, REQ_CREATE) == 1
         && count(&run, REQ_PATCH) == 1 && run.calls == 1 && run.success,
         "a file that does not exist yet has nothing to keep");

   run_update(CLOUD_SYNC_SERVER_MANIFEST, false, &exists, &run, tmp);
   CHECK(!count(&run, REQ_COPY) && count(&run, REQ_PATCH) == 1
         && run.calls == 1 && run.success,
         "the server manifest must be replaced without a copy");
}

/* Only a whole list says that a file is not there: taken from anything
 * else, a read would call the server empty, an upload would make a second
 * file of the same name and a delete would be called done. */
static void test_answer_without_a_list(const char *tmp)
{
   static const struct { const char *body; bool ok; } c[] = {
      { "{\"files\":[]}", true },
      { "{\"incompleteSearch\":false,\"files\":[]}", true },
      { "", false },
      { "{}", false },
      { "{\"files\":[", false },
      { "{\"files\":[{\"id\":\"FI", false },
      { "<html>Sign in</html>", false }
   };
   unsigned i, op;

   config_get_ptr()->bools.cloud_sync_destructive = true;
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
      for (op = 0; op < 4; op++)
      {
         http_transfer_data_t resp;
         stub_request_t       req;
         run_t                run;
         RFILE               *rfile = NULL;

         memset(&run, 0, sizeof(run));
         stub_has_pending = false;
         if (op == 0)
            gdrive_read("saves/a.srm", tmp, on_done, &run);
         else if (op == 1)
            gdrive_delete("saves/a.srm", on_done, &run);
         else
         {
            rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_NONE);
            gdrive_update(op == 2 ? "saves/a.srm" : "newdir/a.srm",
                  rfile, on_done, &run);
         }
         req = stub_pending;
         CHECK(stub_has_pending && classify(&req) == REQ_SEARCH, "a search comes first");
         stub_has_pending = false;
         memset(&resp, 0, sizeof(resp));
         resp.status = 200;
         resp.data   = (char*)c[i].body;
         resp.len    = strlen(c[i].body);
         req.cb(NULL, &resp, req.user_data, NULL);

         if (!c[i].ok)
            CHECK(run.calls == 1 && !run.success && !stub_has_pending,
                  "op %u, \"%s\": must fail and send nothing more", op, c[i].body);
         else if (op < 2)
            CHECK(run.calls == 1 && run.success && !stub_has_pending,
                  "op %u, \"%s\": no such file is no failure", op, c[i].body);
         else
         {
            CHECK(!run.calls && stub_has_pending
                  && classify(&stub_pending) == REQ_CREATE,
                  "op %u, \"%s\": must go on to create it", op, c[i].body);
            /* let it end */
            req              = stub_pending;
            stub_has_pending = false;
            req.cb(NULL, NULL, req.user_data, NULL);
            CHECK(run.calls == 1 && !run.success, "a failed create is reported");
         }
         if (rfile)
            filestream_close(rfile);
      }
}

/* The same for the folder everything is in: a second one would hide all
 * that the first holds. */
static void test_root_search_without_a_list(void)
{
   static const struct { const char *body; bool create; } c[] = {
      { "{\"files\":[]}", true },
      { "{}", false },
      { "{\"files\":[{\"id\":\"FI", false }
   };
   unsigned i;

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      http_transfer_data_t resp;
      stub_request_t       req;
      run_t                run;
      gdrive_begin_ctx_t  *ctx = (gdrive_begin_ctx_t*)calloc(1, sizeof(*ctx));

      memset(&run, 0, sizeof(run));
      stub_has_pending = false;
      ctx->cb          = on_done;
      ctx->user_data   = &run;
      gdrive_find_folder(ctx);
      req              = stub_pending;
      stub_has_pending = false;
      memset(&resp, 0, sizeof(resp));
      resp.status = 200;
      resp.data   = (char*)c[i].body;
      resp.len    = strlen(c[i].body);
      req.cb(NULL, &resp, req.user_data, NULL);
      if (c[i].create)
      {
         CHECK(stub_has_pending && !run.calls, "no folder yet: must create it");
         req              = stub_pending;
         stub_has_pending = false;
         req.cb(NULL, NULL, req.user_data, NULL);
      }
      CHECK(run.calls == 1 && !run.success && !stub_has_pending
            && !gdrive_st.folder_id[0],
            "root search, \"%s\": must fail and create nothing", c[i].body);
   }
   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
}

/* ---- concurrent folder resolution regression ---- */

typedef struct
{
   unsigned calls;
   bool     success;
   char     parent_id[256];
} resolve_result_t;

static void resolve_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   resolve_result_t *result = (resolve_result_t*)user_data;
   (void)path; (void)file;
   result->calls++;
   result->success = success;
}

static void parent_resolved(gdrive_cb_state_t *cb_st)
{
   resolve_result_t *result = (resolve_result_t*)cb_st->user_data;
   strlcpy(result->parent_id, cb_st->parent_ids, sizeof(result->parent_id));
   gdrive_cb_state_finish(cb_st, true);
}

static gdrive_cb_state_t *new_resolve_state(resolve_result_t *result,
      const char *path)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t*)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return NULL;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   cb_st->cb        = resolve_done;
   cb_st->user_data = result;
   return cb_st;
}

static unsigned multi_count_kind(req_kind_t kind)
{
   unsigned i, count = 0;
   for (i = 0; i < stub_multi_count; i++)
      if (!stub_multi_requests[i].completed
            && classify(&stub_multi_requests[i]) == kind)
         count++;
   return count;
}

static int multi_find_kind(req_kind_t kind, unsigned occurrence)
{
   unsigned i, found = 0;
   for (i = 0; i < stub_multi_count; i++)
      if (!stub_multi_requests[i].completed
            && classify(&stub_multi_requests[i]) == kind)
      {
         if (found++ == occurrence)
            return (int)i;
      }
   return -1;
}

static void test_concurrent_folder_resolution(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created_a[]  = "{\"id\":\"F_CORE1_A\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;
   int create_a;
   int folders_before = gdrive_st.folder_count;

   printf("[concurrent folder resolution]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   strlcpy(gdrive_st.access_token, "test-token",
         sizeof(gdrive_st.access_token));

   a_st = new_resolve_state(&a, "saves/core1/a.srm");
   b_st = new_resolve_state(&b, "saves/core1/b.srm");
   CHECK(a_st && b_st, "allocate both folder-resolution contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   CHECK(stub_multi_count == 2 && multi_count_kind(REQ_SEARCH) == 2,
         "both independent resolutions should begin with a search");

   stub_multi_complete(0, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "Search A should queue Create A");

   stub_multi_complete(1, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "Search B must join the in-flight create, not queue Create B");

   create_a = multi_find_kind(REQ_CREATE, 0);
   if (create_a >= 0)
      stub_multi_complete((unsigned)create_a, 200, created_a);

   CHECK(a.calls == 1 && a.success,
         "first waiting operation completes successfully exactly once");
   CHECK(b.calls == 1 && b.success,
         "second waiting operation completes successfully exactly once");
   CHECK(a.parent_id[0] && !strcmp(a.parent_id, b.parent_id),
         "both operations must receive the same canonical folder ID");
   CHECK(gdrive_st.folder_count == folders_before + 1,
         "shared waiters should add only one completed-folder cache entry");

   stub_multi_mode = false;
}


#define STRESS_WAITER_COUNT 32

static void test_concurrent_folder_stress(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[]    = "{\"id\":\"F_STRESS_SHARED\"}";
   resolve_result_t results[STRESS_WAITER_COUNT];
   gdrive_cb_state_t *states[STRESS_WAITER_COUNT];
   char paths[STRESS_WAITER_COUNT][64];
   unsigned i;
   int create_index;
   int folders_before = gdrive_st.folder_count;

   printf("[concurrent folder stress: %u waiters]\n",
         (unsigned)STRESS_WAITER_COUNT);
   memset(results, 0, sizeof(results));
   memset(states, 0, sizeof(states));
   stub_multi_reset();
   stub_multi_mode = true;
   strlcpy(gdrive_st.access_token, "stress-test-token",
         sizeof(gdrive_st.access_token));

   for (i = 0; i < STRESS_WAITER_COUNT; i++)
   {
      snprintf(paths[i], sizeof(paths[i]),
            "saves/stress_shared/file_%02u.srm", i);
      states[i] = new_resolve_state(&results[i], paths[i]);
      CHECK(states[i] != NULL,
            "allocate stress waiter %u", i);
      if (!states[i])
         break;
   }

   if (i != STRESS_WAITER_COUNT)
   {
      unsigned j;
      for (j = 0; j < i; j++)
         free(states[j]);
      stub_multi_mode = false;
      return;
   }

   /* Queue every search before answering any of them. */
   for (i = 0; i < STRESS_WAITER_COUNT; i++)
      gdrive_resolve_parent(states[i]->path, parent_resolved, states[i]);

   CHECK(stub_multi_count == STRESS_WAITER_COUNT,
         "all %u simultaneous lookups should be queued, got %u",
         (unsigned)STRESS_WAITER_COUNT, stub_multi_count);

   /* Every search reports the same missing child folder. */
   for (i = 0; i < STRESS_WAITER_COUNT; i++)
      stub_multi_complete(i, 200, no_folders);

   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "%u simultaneous misses for one key must queue exactly one create",
         (unsigned)STRESS_WAITER_COUNT);
   CHECK(multi_count_kind(REQ_SEARCH) == 0,
         "all stress searches should have completed");

   create_index = multi_find_kind(REQ_CREATE, 0);
   if (create_index >= 0)
   {
      CHECK(stub_multi_requests[create_index].body_len > 0,
            "the shared create request should include a request body");
      stub_multi_complete((unsigned)create_index, 200, created);
   }

   for (i = 0; i < STRESS_WAITER_COUNT; i++)
   {
      CHECK(results[i].calls == 1 && results[i].success,
            "stress waiter %u must complete successfully exactly once", i);
      CHECK(results[i].parent_id[0]
            && !strcmp(results[i].parent_id, "F_STRESS_SHARED"),
            "stress waiter %u must receive the shared folder ID", i);
   }

   CHECK(gdrive_st.folder_count == folders_before + 1,
         "32 waiters must add exactly one completed-folder cache entry");
   CHECK(multi_count_kind(REQ_CREATE) == 0,
         "no duplicate create request should remain pending");
   stub_multi_mode = false;
}

static void test_create_failure_and_retry(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[] = "{\"id\":\"F_CORE4_RETRY\"}";
   resolve_result_t a, b, retry;
   gdrive_cb_state_t *a_st, *b_st, *retry_st;
   int create_index;

   printf("[create failure and retry]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   memset(&retry, 0, sizeof(retry));
   stub_multi_reset();
   stub_multi_mode = true;

   a_st = new_resolve_state(&a, "saves/core4/a.srm");
   b_st = new_resolve_state(&b, "saves/core4/b.srm");
   CHECK(a_st && b_st, "allocate failure-path contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   stub_multi_complete(1, 200, no_folders);
   create_index = multi_find_kind(REQ_CREATE, 0);
   CHECK(create_index >= 0, "one shared create should be pending before failure");
   if (create_index >= 0)
      stub_multi_complete((unsigned)create_index, 500, "{}");

   CHECK(a.calls == 1 && !a.success, "first waiter must fail exactly once");
   CHECK(b.calls == 1 && !b.success, "second waiter must fail exactly once");
   CHECK(gdrive_st.pending_folders == NULL,
         "failed create must remove its pending registry entry");

   retry_st = new_resolve_state(&retry, "saves/core4/c.srm");
   CHECK(retry_st != NULL, "allocate retry context");
   if (retry_st)
   {
      gdrive_resolve_parent(retry_st->path, parent_resolved, retry_st);
      CHECK(stub_multi_count == 4,
            "a later operation must start a fresh search after failure");
      stub_multi_complete(3, 200, no_folders);
      create_index = multi_find_kind(REQ_CREATE, 0);
      CHECK(create_index >= 0, "retry must be allowed to create the folder");
      if (create_index >= 0)
         stub_multi_complete((unsigned)create_index, 200, created);
      CHECK(retry.calls == 1 && retry.success
            && !strcmp(retry.parent_id, "F_CORE4_RETRY"),
            "retry must complete successfully with the new folder ID");
   }
   stub_multi_mode = false;
}

static void test_malformed_create_response(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;
   int create_index;

   printf("[malformed create response]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core2/a.srm");
   CHECK(state != NULL, "allocate malformed-response context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_multi_complete(0, 200, no_folders);
   create_index = multi_find_kind(REQ_CREATE, 0);
   CHECK(create_index >= 0, "malformed-response test should queue create");
   if (create_index >= 0)
      stub_multi_complete((unsigned)create_index, 200, "{}");
   CHECK(result.calls == 1 && !result.success,
         "missing folder ID must fail the operation exactly once");
   CHECK(gdrive_st.pending_folders == NULL,
         "malformed response must clear pending registry state");
   stub_multi_mode = false;
}

static void test_immediate_create_push_failure(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[immediate create push failure]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core3/a.srm");
   CHECK(state != NULL, "allocate immediate-push-failure context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_fail_next_push = true;
   stub_multi_complete(0, 200, no_folders);
   CHECK(result.calls == 1 && !result.success,
         "failed POST enqueue must fail the operation exactly once");
   CHECK(gdrive_st.pending_folders == NULL,
         "failed POST enqueue must remove pending registry state");
   CHECK(multi_count_kind(REQ_CREATE) == 0,
         "a rejected POST must not be recorded as an active request");
   stub_multi_mode = false;
}

static void test_search_after_cache_fill(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[] = "{\"id\":\"F_CORE7\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;

   printf("[search after cache fill]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   a_st = new_resolve_state(&a, "saves/core7/a.srm");
   b_st = new_resolve_state(&b, "saves/core7/b.srm");
   CHECK(a_st && b_st, "allocate cache-race contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "first empty search should start one create");
   stub_multi_complete(2, 200, created);
   CHECK(a.calls == 1 && a.success, "first operation should resolve from create");

   stub_multi_complete(1, 200, no_folders);
   CHECK(b.calls == 1 && b.success,
         "late empty search should resolve from completed-folder cache");
   CHECK(!strcmp(a.parent_id, b.parent_id),
         "late search should reuse the cached canonical folder ID");
   CHECK(stub_multi_count == 3,
         "late search must not issue another create or search");
   stub_multi_mode = false;
}

static void test_existing_folder_resolution(void)
{
   static const char existing[] = "{\"files\":[{\"id\":\"F_EXISTING_CORE8\"}]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[existing folder resolution]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core8/a.srm");
   CHECK(state != NULL, "allocate existing-folder context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_multi_complete(0, 200, existing);
   CHECK(result.calls == 1 && result.success,
         "an existing folder search result should resolve successfully");
   CHECK(!strcmp(result.parent_id, "F_EXISTING_CORE8"),
         "existing folder ID should be passed to the operation");
   CHECK(stub_multi_count == 1,
         "existing folder resolution must not issue a create request");
   stub_multi_mode = false;
}

static void test_distinct_pending_keys(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char left_created[] = "{\"id\":\"F_CORE9\"}";
   static const char right_created[] = "{\"id\":\"F_CORE10\"}";
   resolve_result_t left, right;
   gdrive_cb_state_t *left_st, *right_st;

   printf("[distinct pending keys]\n");
   memset(&left, 0, sizeof(left));
   memset(&right, 0, sizeof(right));
   stub_multi_reset();
   stub_multi_mode = true;
   left_st = new_resolve_state(&left, "saves/core9/a.srm");
   right_st = new_resolve_state(&right, "saves/core10/b.srm");
   CHECK(left_st && right_st, "allocate distinct-key contexts");
   if (!left_st || !right_st)
   {
      free(left_st);
      free(right_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(left_st->path, parent_resolved, left_st);
   gdrive_resolve_parent(right_st->path, parent_resolved, right_st);
   stub_multi_complete(0, 200, no_folders);
   stub_multi_complete(1, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 2,
         "different child names must keep independent create requests");
   stub_multi_complete(2, 200, left_created);
   stub_multi_complete(3, 200, right_created);
   CHECK(left.calls == 1 && left.success
         && right.calls == 1 && right.success,
         "both distinct-key operations should complete successfully");
   CHECK(strcmp(left.parent_id, right.parent_id) != 0,
         "different child folders should retain their separate IDs");
   stub_multi_mode = false;
}

static void test_nested_folder_waiters(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char core_created[] = "{\"id\":\"F_CORE11\"}";
   static const char roms_created[] = "{\"id\":\"F_ROMS11\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;
   int folders_before = gdrive_st.folder_count;

   printf("[nested folder waiters]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   a_st = new_resolve_state(&a, "saves/core11/roms/a.srm");
   b_st = new_resolve_state(&b, "saves/core11/roms/b.srm");
   CHECK(a_st && b_st, "allocate nested-path contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   stub_multi_complete(1, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "both walks should share the first nested folder create");
   stub_multi_complete(2, 200, core_created);
   CHECK(stub_multi_count == 5 && multi_count_kind(REQ_SEARCH) == 2,
         "each waiter should continue its own remaining nested path");
   stub_multi_complete(3, 200, no_folders);
   stub_multi_complete(4, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "the second nested folder should also have one shared create");
   stub_multi_complete(5, 200, roms_created);
   CHECK(a.calls == 1 && a.success && b.calls == 1 && b.success,
         "both nested operations should complete once");
   CHECK(!strcmp(a.parent_id, "F_ROMS11")
         && !strcmp(a.parent_id, b.parent_id),
         "both nested walks should resolve to the shared nested parent ID");
   CHECK(gdrive_st.folder_count == folders_before + 2,
         "nested shared waiters should cache each folder path only once");
   stub_multi_mode = false;
}


static void test_overlong_folder_segment(void)
{
   resolve_result_t result;
   gdrive_cb_state_t *state;
   char path[320];

   printf("[overlong folder segment]\n");
   memset(&result, 0, sizeof(result));
   memset(path, 'x', 256);
   memcpy(path + 256, "/file.srm", sizeof("/file.srm"));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, path);
   CHECK(state != NULL, "allocate overlong-segment context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   CHECK(result.calls == 1 && !result.success,
         "overlong folder segment should fail cleanly");
   CHECK(stub_multi_count == 0,
         "overlong folder segment must not issue a truncated search/create");
   stub_multi_mode = false;
}

static void test_folder_name_json_escaping(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char expected[] =
      "{\"name\":\"core\\u000912\","
      "\"mimeType\":\"application/vnd.google-apps.folder\","
      "\"parents\":[\"F_SAVES\"]}";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[folder name JSON escaping]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   state = new_resolve_state(&result, "saves/core\t12/a.srm");
   CHECK(state != NULL, "allocate JSON-escaping context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   stub_multi_complete(0, 200, no_folders);
   CHECK(stub_multi_count == 2 && classify(&stub_multi_requests[1]) == REQ_CREATE,
         "missing folder should queue one create request");
   if (stub_multi_count > 1)
      CHECK(!strcmp(stub_multi_requests[1].body, expected),
            "folder create JSON must escape control characters, got %s",
            stub_multi_requests[1].body);
   stub_multi_complete(1, 200, "{\"id\":\"F_CORE_TAB\"}");
   CHECK(result.calls == 1 && result.success,
         "control-character folder name should resolve after create");
   stub_multi_mode = false;
}

static void test_full_cache_keeps_new_folder(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[]    = "{\"id\":\"F_FULL\"}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;
   char path[32];
   unsigned i;

   printf("[full cache keeps a new folder]\n");
   for (i = 0; gdrive_st.folder_count < GDRIVE_MAX_FOLDERS; i++)
   {
      snprintf(path, sizeof(path), "filler/%u", i);
      gdrive_folder_cache_add(path, strlen(path), "F_FILLER");
   }

   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   a_st = new_resolve_state(&a, "full/a.srm");
   b_st = new_resolve_state(&b, "full/b.srm");
   CHECK(a_st && b_st, "allocate full-cache contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   stub_multi_complete(2, 200, created);
   stub_multi_complete(1, 200, no_folders);
   CHECK(stub_multi_count == 3,
         "a search answered after the create must not create again");
   CHECK(a.calls == 1 && a.success && b.calls == 1 && b.success
         && !strcmp(a.parent_id, "F_FULL") && !strcmp(b.parent_id, "F_FULL"),
         "both operations must resolve to the one created folder");
   CHECK(gdrive_st.folder_count == GDRIVE_MAX_FOLDERS,
         "a full cache must stay at its capacity");
   stub_multi_mode = false;
}

static void test_folder_search_url_encoding(void)
{
   static const char expected[] =
      GDRIVE_API_BASE "/files?"
      "q=name='it%5C%27s%20a%5C%5Cb%C3%A9_1.x'+and+('F_SAVES'+in+parents)"
      "+and+mimeType='application/vnd.google-apps.folder'"
      "+and+trashed=false"
      "&fields=files(id)&orderBy=createdTime&pageSize=10";
   resolve_result_t result;
   gdrive_cb_state_t *state;

   printf("[folder search URL encoding]\n");
   memset(&result, 0, sizeof(result));
   stub_multi_reset();
   stub_multi_mode = true;
   strlcpy(gdrive_st.access_token, "test-token",
         sizeof(gdrive_st.access_token));
   state = new_resolve_state(&result, "saves/it's a\\b\xC3\xA9_1.x/a.srm");
   CHECK(state != NULL, "allocate URL-encoding context");
   if (!state)
   {
      stub_multi_mode = false;
      return;
   }
   gdrive_resolve_parent(state->path, parent_resolved, state);
   CHECK(stub_multi_count == 1,
         "an uncached folder should queue one search");
   if (stub_multi_count > 0)
   {
      CHECK(!strcmp(stub_multi_requests[0].url, expected),
            "folder search URL must escape and encode the name, got %s",
            stub_multi_requests[0].url);
      CHECK(!strcmp(stub_multi_requests[0].headers,
               "Authorization: Bearer test-token\r\n"),
            "folder search must carry the bearer token alone");
      stub_multi_complete(0, 200, "{\"files\":[{\"id\":\"F_QUOTED\"}]}");
   }
   CHECK(result.calls == 1 && result.success
         && !strcmp(result.parent_id, "F_QUOTED"),
         "quoted folder name should resolve to the found folder");
   stub_multi_mode = false;
}

static void test_cached_prefix_resolution(void)
{
   resolve_result_t whole, deeper;
   gdrive_cb_state_t *whole_st, *deeper_st;

   printf("[cached prefix resolution]\n");
   memset(&whole, 0, sizeof(whole));
   memset(&deeper, 0, sizeof(deeper));
   stub_multi_reset();
   stub_multi_mode = true;
   whole_st  = new_resolve_state(&whole, "saves/core11/roms/c.srm");
   deeper_st = new_resolve_state(&deeper, "saves/core11/roms/sub/d.srm");
   CHECK(whole_st && deeper_st, "allocate cached-prefix contexts");
   if (!whole_st || !deeper_st)
   {
      free(whole_st);
      free(deeper_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_resolve_parent(whole_st->path, parent_resolved, whole_st);
   CHECK(whole.calls == 1 && whole.success
         && !strcmp(whole.parent_id, "F_ROMS11") && stub_multi_count == 0,
         "a cached directory should resolve without a request");

   gdrive_resolve_parent(deeper_st->path, parent_resolved, deeper_st);
   CHECK(stub_multi_count == 1,
         "a cached prefix should leave one search for the last level");
   if (stub_multi_count > 0)
   {
      CHECK(strstr(stub_multi_requests[0].url,
               "q=name='sub'+and+('F_ROMS11'+in+parents)") != NULL,
            "the search should start below the longest cached prefix, got %s",
            stub_multi_requests[0].url);
      stub_multi_complete(0, 200, "{\"files\":[{\"id\":\"F_SUB11\"}]}");
   }
   CHECK(deeper.calls == 1 && deeper.success
         && !strcmp(deeper.parent_id, "F_SUB11"),
         "the remaining level should resolve from its search");
   stub_multi_mode = false;
}

/* Two walks can hold different lists for one parent, as after its
 * cache entry was recycled and looked up again. A create goes in the
 * first ID, so walks whose lists start with the same folder share it. */
static void test_pending_key_oldest_parent(void)
{
   static const char no_folders[] = "{\"files\":[]}";
   static const char created[]    = "{\"id\":\"F_KID\"}";
   static const char expected[]   =
      "{\"name\":\"kid\","
      "\"mimeType\":\"application/vnd.google-apps.folder\","
      "\"parents\":[\"K_OLD\"]}";
   resolve_result_t a, b;
   gdrive_cb_state_t *a_st, *b_st;
   int create_index;

   printf("[pending create keyed by the oldest parent]\n");
   memset(&a, 0, sizeof(a));
   memset(&b, 0, sizeof(b));
   stub_multi_reset();
   stub_multi_mode = true;
   a_st = new_resolve_state(&a, "keyed/kid/a.srm");
   b_st = new_resolve_state(&b, "keyed/kid/b.srm");
   CHECK(a_st && b_st, "allocate parent-list contexts");
   if (!a_st || !b_st)
   {
      free(a_st);
      free(b_st);
      stub_multi_mode = false;
      return;
   }

   gdrive_folder_cache_add("keyed", 5, "K_OLD,K_NEW");
   gdrive_resolve_parent(a_st->path, parent_resolved, a_st);
   gdrive_folder_cache_add("keyed", 5, "K_OLD,K_NEW,K_3");
   gdrive_resolve_parent(b_st->path, parent_resolved, b_st);
   stub_multi_complete(0, 200, no_folders);
   stub_multi_complete(1, 200, no_folders);
   CHECK(multi_count_kind(REQ_CREATE) == 1,
         "walks whose parent lists start with one folder must share its create");
   create_index = multi_find_kind(REQ_CREATE, 0);
   if (create_index >= 0)
   {
      CHECK(!strcmp(stub_multi_requests[create_index].body, expected),
            "the create must go in the oldest parent, got %s",
            stub_multi_requests[create_index].body);
      stub_multi_complete((unsigned)create_index, 200, created);
   }
   CHECK(a.calls == 1 && a.success && b.calls == 1 && b.success
         && !strcmp(a.parent_id, "F_KID") && !strcmp(b.parent_id, "F_KID"),
         "both operations must resolve to the one created folder");
   stub_multi_mode = false;
}

/* ---- OAuth device flow ---- */

static unsigned oauth_calls;
static bool     oauth_success;

static void oauth_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   (void)user_data; (void)path; (void)file;
   oauth_calls++;
   oauth_success = success;
}

static void oauth_reply(const char *json)
{
   static char body[256];
   http_transfer_data_t resp;
   stub_request_t req = stub_pending;

   stub_has_pending = false;
   strlcpy(body, json, sizeof(body));
   memset(&resp, 0, sizeof(resp));
   resp.status = 200;
   resp.data   = body;
   resp.len    = strlen(body);
   req.cb(NULL, &resp, req.user_data, NULL);
}

/* While a token poll is in flight the polling task parks, and does not
 * end - cancelled or not - since the poll's callback writes into its
 * context.  A pending reply leaves it to its interval; an outcome wakes
 * it, and a cancel with nothing in flight ends it. */
static void test_oauth_poll(void)
{
   retro_task_t        task;
   gdrive_oauth_ctx_t *ctx = (gdrive_oauth_ctx_t*)calloc(1, sizeof(*ctx));
   unsigned            had = failures;

   printf("[oauth poll]\n");
   memset(&task, 0, sizeof(task));
   ctx->cb         = oauth_done;
   ctx->interval   = 5;
   ctx->max_polls  = 10;
   ctx->task_ident = 42;
   retro_atomic_int_init(&ctx->poll_pending, 0);
   retro_atomic_int_init(&ctx->auth_done, 0);
   task.user_data  = ctx;
   task.ident      = 42;
   oauth_calls     = 0;
   stub_parks      = 0;
   stub_wakes      = 0;
   stub_has_pending = false;

   gdrive_oauth_task_handler(&task);
   CHECK(stub_has_pending && classify(&stub_pending) == REQ_TOKEN,
         "the first pass posts a token poll");
   CHECK(task.when > 0, "the next poll is an interval away");

   gdrive_oauth_task_handler(&task);
   CHECK(stub_parks == 1, "a pass with the poll in flight parks");
   CHECK(!(task.flags & RETRO_TASK_FLG_FINISHED), "and does not finish");

   task.flags |= RETRO_TASK_FLG_CANCELLED;
   gdrive_oauth_task_handler(&task);
   CHECK(!(task.flags & RETRO_TASK_FLG_FINISHED) && oauth_calls == 0,
         "a cancel waits for the poll in flight");

   oauth_reply("{\"error\":\"authorization_pending\"}");
   CHECK(stub_wakes == 0, "a pending reply does not wake the task");

   gdrive_oauth_task_handler(&task);
   CHECK((task.flags & RETRO_TASK_FLG_FINISHED) && oauth_calls == 1
         && !oauth_success, "the cancel ends it once the poll is in");
   CHECK(!stub_has_pending, "and no further poll is posted");

   /* An outcome wakes it. */
   memset(&task, 0, sizeof(task));
   retro_atomic_int_init(&ctx->poll_pending, 0);
   retro_atomic_int_init(&ctx->auth_done, 0);
   ctx->polls     = 0;
   task.user_data = ctx;
   task.ident     = 42;
   oauth_calls    = 0;
   gdrive_oauth_task_handler(&task);
   oauth_reply("{\"error\":\"access_denied\"}");
   CHECK(stub_wakes == 1 && stub_woken_ident == 42,
         "a final reply wakes the polling task");
   gdrive_oauth_task_handler(&task);
   CHECK((task.flags & RETRO_TASK_FLG_FINISHED) && oauth_calls == 1
         && !oauth_success, "which ends with the failure");

   free(ctx);
   if (failures == had)
      printf("  ok   oauth poll\n");
}

/* ---- Duplicate folders (#19244) ----
 *
 * Two clients creating the same folder at once leave two folders of
 * that name, each with the files its creator uploaded.  Lookups must
 * search every same-named folder, and new files and folders go in the
 * oldest, so no file hides and racing clients converge.  A name in
 * several of them is the copy modified last.  The fake Drive lists
 * newest first unless asked to order by createdTime or modifiedTime
 * desc, and honours pageSize. */

typedef struct
{
   const char *id;
   const char *name;
   const char *parent; /* NULL: top level */
   unsigned    created;
   unsigned    modified;
   bool        folder;
} drive_item_t;

/* Newest first.  s.srm is in three duplicates: the newest copy
 * (F_S2), the oldest (F_S1) and the one modified last (F_S3) are
 * three different files. */
static const drive_item_t drive_items[] = {
   { "F_S2",  "s.srm",     "D_R",   15, 17, false },
   { "F_S3",  "s.srm",     "D_NEW", 14, 21, false },
   { "F_S1",  "s.srm",     "D_OLD", 13, 16, false },
   { "F_C",   "c.srm",     "S_SUB", 12, 12, false },
   { "S_SUB", "sub",       "D_NEW", 11, 11, true  },
   { "F_B",   "b.srm",     "D_NEW", 10, 10, false },
   { "F_A",   "a.srm",     "D_OLD",  9,  9, false },
   { "F_R",   "r.srm",     "R_NEW",  8,  8, false },
   { "F_O",   "o.srm",     "R_OLD",  7,  7, false },
   { "D_NEW", "dup",       "R_OLD",  6,  6, true  },
   { "D_R",   "dup",       "R_NEW",  5,  5, true  },
   { "D_OLD", "dup",       "R_OLD",  4,  4, true  },
   { "R_NEW", "RetroArch", NULL,     2,  2, true  },
   { "R_OLD", "RetroArch", NULL,     1,  1, true  }
};

#define DRIVE_ITEMS (sizeof(drive_items) / sizeof(drive_items[0]))

static void drive_list(const char *url, char *out, size_t out_size)
{
   const drive_item_t *hits[DRIVE_ITEMS];
   const char *p     = strstr(url, "name='");
   bool folders_only = strstr(url, "mimeType=") != NULL;
   bool any_parent   = strstr(url, "+in+parents") == NULL;
   unsigned page     = 100;
   unsigned n        = 0;
   unsigned i, j;
   size_t _len;
   char name[64];

   name[0] = '\0';
   if (p)
   {
      p += 6;
      for (i = 0; p[i] && p[i] != '\'' && i + 1 < sizeof(name); i++)
         name[i] = p[i];
      name[i] = '\0';
   }
   if ((p = strstr(url, "pageSize=")))
      page = (unsigned)atoi(p + 9);

   for (i = 0; i < DRIVE_ITEMS; i++)
   {
      char clause[64];
      const drive_item_t *it = &drive_items[i];
      if (strcmp(it->name, name) || (folders_only && !it->folder))
         continue;
      if (!any_parent)
      {
         if (!it->parent)
            continue;
         snprintf(clause, sizeof(clause), "'%s'+in+parents", it->parent);
         if (!strstr(url, clause))
            continue;
      }
      hits[n++] = it;
   }

   if (strstr(url, "orderBy=createdTime"))
      for (i = 1; i < n; i++)
         for (j = i; j > 0 && hits[j - 1]->created > hits[j]->created; j--)
         {
            const drive_item_t *t = hits[j];
            hits[j]     = hits[j - 1];
            hits[j - 1] = t;
         }
   else if (strstr(url, "orderBy=modifiedTime+desc"))
      for (i = 1; i < n; i++)
         for (j = i; j > 0 && hits[j - 1]->modified < hits[j]->modified; j--)
         {
            const drive_item_t *t = hits[j];
            hits[j]     = hits[j - 1];
            hits[j - 1] = t;
         }

   _len = strlcpy(out, "{\"files\":[", out_size);
   for (i = 0; i < n && i < page && _len < out_size; i++)
      _len += snprintf(out + _len, out_size - _len, "%s{\"id\":\"%s\"}",
            i ? "," : "", hits[i]->id);
   strlcat(out, "]}", out_size);
}

static stub_request_t dup_reqs[16];
static unsigned       dup_steps;

static void drive_serve(void)
{
   static char listing[512];
   static char created[] = "{\"id\":\"NEW_ID\"}";
   static char empty[]   = "{}";

   dup_steps = 0;
   while (stub_has_pending && dup_steps < 16)
   {
      http_transfer_data_t resp;
      stub_request_t req = stub_pending;

      stub_has_pending      = false;
      dup_reqs[dup_steps++] = req;
      memset(&resp, 0, sizeof(resp));
      resp.status = 200;
      resp.data   = empty;
      if (strstr(req.url, "/files?q="))
      {
         drive_list(req.url, listing, sizeof(listing));
         resp.data = listing;
      }
      /* The lanes check only which file a read fetches. */
      else if (strstr(req.url, "?alt=media"))
         resp.status = 404;
      else if (!strcmp(req.method, "POST")
            && !strcmp(req.url, GDRIVE_API_BASE "/files"))
         resp.data = created;
      resp.len = strlen(resp.data);
      req.cb(NULL, &resp, req.user_data, NULL);
   }
   CHECK(!stub_has_pending, "the driver kept asking");
}

/* The ID a read of path downloads; "" when it fetches nothing. */
static const char *dup_fetched(const char *path, const char *tmp)
{
   static char id[64];
   run_t    run;
   unsigned i;

   memset(&run, 0, sizeof(run));
   id[0] = '\0';
   CHECK(gdrive_read(path, tmp, on_done, &run), "%s: read must start", path);
   drive_serve();
   CHECK(run.calls == 1, "%s: read must finish once", path);
   for (i = 0; i < dup_steps; i++)
   {
      const char *p = strstr(dup_reqs[i].url, "/files/");
      if (p && strstr(p, "?alt=media"))
      {
         size_t _len = strcspn(p + 7, "?");
         strlcpy(id, p + 7, _len + 1 < sizeof(id) ? _len + 1 : sizeof(id));
      }
   }
   return id;
}

/* The last request with that method whose URL holds part; n counts
 * them. */
static const stub_request_t *dup_req(const char *method,
      const char *part, unsigned *n)
{
   const stub_request_t *req = NULL;
   unsigned i;

   *n = 0;
   for (i = 0; i < dup_steps; i++)
      if (     !strcmp(dup_reqs[i].method, method)
            && strstr(dup_reqs[i].url, part))
      {
         req = &dup_reqs[i];
         (*n)++;
      }
   return req;
}

/* The body of the request an upload of path makes to create name. */
static const char *dup_created(const char *path, const char *name,
      const char *tmp)
{
   static char body[1024];
   char     prefix[128];
   run_t    run;
   unsigned i;
   RFILE   *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   memset(&run, 0, sizeof(run));
   body[0] = '\0';
   snprintf(prefix, sizeof(prefix), "{\"name\":\"%s\"", name);
   CHECK(gdrive_update(path, rfile, on_done, &run), "%s: upload must start", path);
   drive_serve();
   CHECK(run.calls == 1 && run.success, "%s: upload must succeed once", path);
   for (i = 0; i < dup_steps; i++)
      if (     !strcmp(dup_reqs[i].url, GDRIVE_API_BASE "/files")
            && !strncmp(dup_reqs[i].body, prefix, strlen(prefix)))
         strlcpy(body, dup_reqs[i].body, sizeof(body));
   filestream_close(rfile);
   return body;
}

/* Eight 33-character IDs overflow a 256-byte list: the eighth is left
 * out whole and the oldest stays first. */
static void test_id_list(void)
{
   char     listing[512];
   char     ids[256];
   unsigned had  = failures;
   unsigned i;
   size_t   _len = strlcpy(listing, "{\"files\":[", sizeof(listing));

   printf("[folder ID list]\n");
   for (i = 0; i < 8; i++)
      _len += snprintf(listing + _len, sizeof(listing) - _len,
            "%s{\"id\":\"%c%032u\"}", i ? "," : "", "ABCDEFGH"[i], i);
   strlcat(listing, "]}", sizeof(listing));
   gdrive_extract_ids(listing, strlen(listing), ids, sizeof(ids), true);
   CHECK(strlen(ids) == 7 * 34 - 1 && ids[0] == 'A' && !strchr(ids, 'H'),
         "seven whole IDs, oldest first, and no part of the eighth, got %s",
         ids);

   if (failures == had)
      printf("  ok   folder ID list\n");
}

static void test_duplicates(const char *tmp)
{
   run_t    run;
   unsigned had = failures;

   printf("[duplicate folders]\n");
   config_get_ptr()->bools.cloud_sync_destructive = true;
   strlcpy(gdrive_st.access_token, "token-1", sizeof(gdrive_st.access_token));
   gdrive_st.folder_id[0]  = '\0';
   gdrive_st.folder_count  = 0;
   stub_has_pending        = false;
   stub_pending.overlapped = false;
   memset(&run, 0, sizeof(run));

   gdrive_begin_with_token(on_done, &run);
   drive_serve();
   CHECK(run.calls == 1 && run.success, "the sync must begin");
   /* The fake Drive matches clauses loosely; pin the queries. */
   CHECK(!strcmp(dup_reqs[0].url, GDRIVE_API_BASE "/files?q="
         "name='RetroArch'+and+mimeType='application/vnd.google-apps.folder'"
         "+and+trashed=false&fields=files(id,name)&orderBy=createdTime"
         "&pageSize=10"),
         "the RetroArch folders must be listed oldest first, got %s",
         dup_reqs[0].url);

   CHECK(!strcmp(dup_fetched("o.srm", tmp), "F_O"),
         "a file in the oldest RetroArch folder must be found");
   CHECK(!strcmp(dup_fetched("r.srm", tmp), "F_R"),
         "a file in a newer RetroArch folder must be found");
   CHECK(!strcmp(dup_fetched("dup/a.srm", tmp), "F_A"),
         "a file in the oldest of three duplicates must be found");
   CHECK(!strcmp(dup_reqs[0].url, GDRIVE_API_BASE "/files?q="
         "name='dup'+and+('R_OLD'+in+parents+or+'R_NEW'+in+parents)"
         "+and+mimeType='application/vnd.google-apps.folder'+and+trashed=false"
         "&fields=files(id)&orderBy=createdTime&pageSize=10"),
         "dup must be looked up in either RetroArch folder, oldest first, got %s",
         dup_reqs[0].url);
   CHECK(!strcmp(dup_reqs[1].url, GDRIVE_API_BASE "/files?q="
         "name='a.srm'+and+('D_OLD'+in+parents+or+'D_R'+in+parents"
         "+or+'D_NEW'+in+parents)+and+trashed=false&fields=files(id)"
         "&orderBy=modifiedTime+desc&pageSize=10"),
         "a.srm must be looked up in every duplicate, modified last first, got %s",
         dup_reqs[1].url);
   CHECK(!strcmp(dup_fetched("dup/b.srm", tmp), "F_B"),
         "a file in a newer duplicate must be found");
   CHECK(!strcmp(dup_fetched("dup/sub/c.srm", tmp), "F_C"),
         "a folder only in a newer duplicate must be found");
   CHECK(!strcmp(dup_created("n.srm", "n.srm", tmp),
         "{\"name\":\"n.srm\",\"parents\":[\"R_OLD\"]}"),
         "a new file must go in the oldest RetroArch folder");
   CHECK(!strcmp(dup_created("dup/n.srm", "n.srm", tmp),
         "{\"name\":\"n.srm\",\"parents\":[\"D_OLD\"]}"),
         "a new file must go in the oldest duplicate");
   CHECK(!strcmp(dup_created("dup/new/x.srm", "new", tmp),
         "{\"name\":\"new\","
         "\"mimeType\":\"application/vnd.google-apps.folder\","
         "\"parents\":[\"D_OLD\"]}"),
         "a new folder must go in the oldest duplicate");

   CHECK(!strcmp(dup_fetched("dup/s.srm", tmp), "F_S3"),
         "of a name in several duplicates, the copy modified last must be read");
   {
      const stub_request_t *req;
      unsigned n;
      RFILE   *rfile = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
            RETRO_VFS_FILE_ACCESS_HINT_NONE);

      config_get_ptr()->bools.cloud_sync_destructive = false;
      memset(&run, 0, sizeof(run));
      CHECK(gdrive_update("dup/s.srm", rfile, on_done, &run),
            "dup/s.srm: upload must start");
      drive_serve();
      CHECK(run.calls == 1 && run.success, "dup/s.srm: upload must succeed once");
      req = dup_req("PATCH", "uploadType=media", &n);
      CHECK(n == 1 && strstr(req->url, "/files/F_S3?"),
            "the copy modified last must be the one replaced, got %s",
            req ? req->url : "nothing");
      req = dup_req("POST", "/copy", &n);
      CHECK(n == 1 && strstr(req->url, "/files/F_S3/copy")
            && strstr(req->body, "\"parents\":[\"D_OLD\"]"),
            "its backup must be copied from it into the oldest duplicate, got %s %s",
            req ? req->url : "nothing", req ? req->body : "");
      filestream_close(rfile);
      config_get_ptr()->bools.cloud_sync_destructive = true;

      memset(&run, 0, sizeof(run));
      CHECK(gdrive_delete("dup/s.srm", on_done, &run),
            "dup/s.srm: delete must start");
      drive_serve();
      CHECK(run.calls == 1 && run.success, "dup/s.srm: delete must succeed once");
      req = dup_req("DELETE", "/files/", &n);
      CHECK(n == 1 && !strcmp(req->url, GDRIVE_API_BASE "/files/F_S3"),
            "only the copy modified last must be deleted, got %u, %s",
            n, req ? req->url : "nothing");
   }
   CHECK(!stub_pending.overlapped, "requests overlapped");

   if (failures == had)
      printf("  ok   duplicate folders\n");
}

int main(void)
{
   char  tmp[64];
   FILE *f;

   snprintf(tmp, sizeof(tmp), "/tmp/gdrive_backup_%ld", (long)getpid());
   if ((f = fopen(tmp, "wb")))
   {
      fputs("SAVEDATA", f);
      fclose(f);
   }

   strlcpy(gdrive_st.folder_id, "ROOT", sizeof(gdrive_st.folder_id));
   gdrive_folder_cache_add("saves", 5, "F_SAVES");

   test_copy_then_patch(tmp);
   test_copy_fails(tmp);
   test_token_refresh(tmp);
   test_no_backup_wanted(tmp);
   test_answer_without_a_list(tmp);
   test_root_search_without_a_list();
   test_concurrent_folder_resolution();
   test_concurrent_folder_stress();
   test_create_failure_and_retry();
   test_malformed_create_response();
   test_immediate_create_push_failure();
   test_search_after_cache_fill();
   test_existing_folder_resolution();
   test_distinct_pending_keys();
   test_nested_folder_waiters();
   test_overlong_folder_segment();
   test_folder_name_json_escaping();
   test_folder_search_url_encoding();
   test_cached_prefix_resolution();
   test_pending_key_oldest_parent();
   test_full_cache_keeps_new_folder();
   test_oauth_poll();
   test_id_list();
   test_duplicates(tmp);

   free(gdrive_st.folders);
   gdrive_st.folders = NULL;
   remove(tmp);

   if (failures)
   {
      printf("\n%u check(s) failed\n", failures);
      return 1;
   }
   printf("\nall Google Drive regression checks passed\n");
   return 0;
}
