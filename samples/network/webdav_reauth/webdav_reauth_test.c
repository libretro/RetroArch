/* Harness for the WebDAV Digest re-authentication paths.
 *
 * Every WebDAV request callback retries when the server answers 401
 * with a Digest challenge, rebuilding the Authorization header from
 * the new nonce.  That is right once: the nonce went stale, or the
 * request was the first to meet the challenge.  It is wrong forever:
 * with a wrong password the server answers every retry with another
 * challenge, and the driver used to retry every one of them, so a
 * mistyped password turned the first request of a sync into an
 * endless request loop that never reported anything.
 *
 * The test plays the server.  Each request the driver starts is
 * recorded by the stubs, and the test answers it with the response it
 * wants.  For each request type (OPTIONS, GET, PUT, DELETE, MOVE,
 * MKCOL) it checks that a server which keeps rejecting the credentials
 * gets exactly one retry and then a reported failure, and that a
 * single stale-nonce challenge is still retried and then succeeds.
 *
 * It also checks what a retried PUT sends.  The first attempt reads
 * the upload into memory and leaves the file at its end; the retry
 * read it again from there, got nothing, and sent a buffer of the
 * right length full of uninitialised memory - replacing the save on
 * the server with garbage whenever a nonce expired mid-upload.
 *
 * Includes the driver's translation unit so the paths are tested as
 * shipped rather than as a copy that can drift from them.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <lists/string_list.h>
#include <streams/file_stream.h>
#include <encodings/base64.h>

#include "../../../network/cloud_sync/webdav.c"

#include "stubs_retroarch.h"

/* Enough to catch a loop; a correct driver stops after one. */
#define MAX_ROUNDS 10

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

static const char *digest_header =
   "WWW-Authenticate: Digest realm=\"dav\", nonce=\"6f2a\", "
   "qop=\"auth\", algorithm=MD5";

typedef struct
{
   unsigned calls;
   bool     success;
   RFILE   *file;
} done_t;

static void on_done(void *user_data, const char *path, bool success,
      RFILE *file)
{
   done_t *done = (done_t*)user_data;
   (void)path;
   done->calls++;
   done->success = success;
   done->file    = file;
}

static webdav_cb_state_t *new_cb_state(const char *path, const char *file,
      done_t *done)
{
   webdav_cb_state_t *st = (webdav_cb_state_t*)calloc(1, sizeof(*st));
   strlcpy(st->path, path, sizeof(st->path));
   if (file)
      strlcpy(st->file, file, sizeof(st->file));
   st->cb        = on_done;
   st->user_data = done;
   return st;
}

/* The settings as they are now are the sync's */
static void capture(void)
{
   if (cloud_sync_webdav.cloud_sync_capture)
      cloud_sync_webdav.cloud_sync_capture();
}

static void make_response(http_transfer_data_t *resp, int status,
      char *headers, char *body, size_t len)
{
   memset(resp, 0, sizeof(*resp));
   resp->status  = status;
   resp->headers = headers;
   resp->data    = body;
   resp->len     = len;
}

/* Answers the request the driver just started with @resp, over and
 * over, and returns how many retries it made.  A driver still
 * retrying after MAX_ROUNDS is stopped with a 500 so the harness stays
 * leak-clean either way. */
static unsigned answer_every_retry(http_transfer_data_t *resp)
{
   unsigned retries = 0;

   while (stub_req.count && retries < MAX_ROUNDS)
   {
      retro_task_callback_t cb = stub_req.cb;
      void *user_data          = stub_req.user_data;
      retries++;
      stub_req.count           = 0;
      cb(NULL, resp, user_data, NULL);
   }

   if (stub_req.count)
   {
      http_transfer_data_t stop;
      make_response(&stop, 500, NULL, NULL, 0);
      stub_req.count = 0;
      stub_req.cb(NULL, &stop, stub_req.user_data, NULL);
   }

   return retries;
}

/* The first response to a request is fed in by hand (the request
 * itself went out before the harness took over); the rest go through
 * answer_every_retry(). */
static unsigned reject_credentials(retro_task_callback_t cb, void *st,
      http_transfer_data_t *challenge)
{
   stub_reset();
   cb(NULL, challenge, st, NULL);
   return answer_every_retry(challenge);
}

static void check_gives_up(const char *what, unsigned retries,
      const done_t *done)
{
   CHECK(retries == 1,
         "%s: wrong password must be retried once, was retried %u time(s)%s",
         what, retries, retries >= MAX_ROUNDS ? " (looping)" : "");
   CHECK(done->calls == 1,
         "%s: completion must be reported once, was reported %u time(s)",
         what, done->calls);
   CHECK(!done->success, "%s: rejected credentials must fail", what);
}

static void test_options(http_transfer_data_t *challenge)
{
   done_t done = {0};
   unsigned retries = reject_credentials(webdav_stat_cb,
         new_cb_state("", NULL, &done), challenge);
   check_gives_up("OPTIONS", retries, &done);
}

static void test_get(http_transfer_data_t *challenge, const char *tmp)
{
   done_t done = {0};
   unsigned retries = reject_credentials(webdav_read_cb,
         new_cb_state("saves/a.srm", tmp, &done), challenge);
   check_gives_up("GET", retries, &done);
   if (done.file)
      filestream_close(done.file);
}

/* A download that cannot start calls nobody back: the read that asked
 * for it fails, and the retry reports it.  The state is freed by both,
 * which LeakSanitizer checks. */
static void test_get_not_started(http_transfer_data_t *challenge,
      const char *tmp)
{
   done_t done = {0};
   stub_reset();
   stub_refuse_download = true;
   CHECK(!webdav_read("saves/a.srm", tmp, NULL, on_done, &done) && !done.calls,
         "GET not started: must fail, without a report");
   webdav_read_cb(NULL, challenge, new_cb_state("saves/a.srm", tmp, &done),
         NULL);
   stub_refuse_download = false;
   CHECK(done.calls == 1 && !done.success,
         "GET retry not started: must be reported failed once, was %u time(s)",
         done.calls);
}

static void test_delete(http_transfer_data_t *challenge)
{
   done_t done = {0};
   unsigned retries = reject_credentials(webdav_delete_cb,
         new_cb_state("saves/a.srm", NULL, &done), challenge);
   check_gives_up("DELETE", retries, &done);
}

static void test_move(http_transfer_data_t *challenge)
{
   done_t done = {0};
   unsigned retries = reject_credentials(webdav_backup_cb,
         new_cb_state("saves/a.srm", NULL, &done), challenge);
   check_gives_up("MOVE", retries, &done);
}

static unsigned mkdir_calls;
static bool     mkdir_success;

static void on_mkdir_done(bool success, webdav_cb_state_t *st)
{
   mkdir_calls++;
   mkdir_success = success;
   free(st);
}

static void test_mkcol(http_transfer_data_t *challenge)
{
   done_t done = {0};
   unsigned retries;
   webdav_mkdir_state_t *mk = (webdav_mkdir_state_t*)calloc(1, sizeof(*mk));

   strlcpy(mk->url, "http://127.0.0.1/dav/saves/", sizeof(mk->url));
   mk->last_slash = strrchr(mk->url, '/');
   mk->post_slash = mk->last_slash[1];
   mk->cb         = on_mkdir_done;
   mk->cb_st      = new_cb_state("saves/a.srm", NULL, &done);

   mkdir_calls   = 0;
   mkdir_success = true;
   retries       = reject_credentials(webdav_mkdir_cb, mk, challenge);

   CHECK(retries == 1,
         "MKCOL: wrong password must be retried once, was retried %u time(s)%s",
         retries, retries >= MAX_ROUNDS ? " (looping)" : "");
   CHECK(mkdir_calls == 1,
         "MKCOL: completion must be reported once, was reported %u time(s)",
         mkdir_calls);
   CHECK(!mkdir_success, "MKCOL: rejected credentials must fail");
}

static const char upload[] = "SAVEDATA-0123456789";

static RFILE *open_upload(const char *tmp)
{
   RFILE *f = filestream_open(tmp, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
   filestream_write(f, upload, sizeof(upload) - 1);
   filestream_close(f);
   return filestream_open(tmp, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

static bool put_sent_upload(void)
{
   return stub_req.put_len == sizeof(upload) - 1
       && stub_req.put_data
       && !memcmp(stub_req.put_data, upload, sizeof(upload) - 1);
}

/* PUT starts from webdav_do_update(), as webdav_update() does, so the
 * file is left where a real first attempt leaves it: at its end. */
static void test_put(http_transfer_data_t *challenge, const char *tmp)
{
   done_t   done  = {0};
   RFILE   *rfile = open_upload(tmp);
   unsigned retries = 0;
   webdav_cb_state_t *st = new_cb_state("saves/a.srm", NULL, &done);

   st->rfile = rfile;
   stub_reset();
   webdav_do_update(true, st);
   CHECK(stub_req.count == 1 && put_sent_upload(),
         "PUT: first attempt must send the file");

   while (stub_req.count && retries < MAX_ROUNDS)
   {
      retro_task_callback_t cb = stub_req.cb;
      void *user_data          = stub_req.user_data;
      stub_req.count           = 0;
      cb(NULL, challenge, user_data, NULL);
      if (!stub_req.count)
         break;
      retries++;
      CHECK(put_sent_upload(),
            "PUT: retry %u sent %u byte(s) that are not the file",
            retries, (unsigned)stub_req.put_len);
   }
   if (stub_req.count)
   {
      http_transfer_data_t stop;
      make_response(&stop, 500, NULL, NULL, 0);
      stub_req.count = 0;
      stub_req.cb(NULL, &stop, stub_req.user_data, NULL);
   }

   check_gives_up("PUT", retries, &done);
   filestream_close(rfile);
}

/* An upload is hashed anew for each attempt */
static void test_put_hashes_afresh(http_transfer_data_t *challenge, const char *tmp)
{
   done_t                done  = {0};
   RFILE                *rfile = open_upload(tmp);
   http_transfer_data_t  ok;
   cloud_sync_version_t  v;
   MD5_CTX               md5;
   unsigned char         digest[16];
   char                  want[33];
   retro_task_callback_t cb;
   webdav_cb_state_t    *st = new_cb_state("saves/a.srm", NULL, &done);

   MD5_Init(&md5);
   MD5_Update(&md5, upload, sizeof(upload) - 1);
   MD5_Final(digest, &md5);
   cloud_sync_md5_hex(want, digest);
   memset(&v, 0, sizeof(v));
   make_response(&ok, 201, NULL, NULL, 0);
   st->rfile   = rfile;
   st->version = &v;
   stub_reset();
   webdav_do_update(true, st);
   cb             = stub_req.cb;
   stub_req.count = 0;
   cb(NULL, challenge, stub_req.user_data, NULL);
   CHECK(stub_req.count == 1 && !*v.md5, "PUT: sent again, nothing told yet");
   if (stub_req.count)
   {
      stub_req.count = 0;
      stub_req.cb(NULL, &ok, stub_req.user_data, NULL);
   }
   CHECK(done.calls == 1 && done.success && !strcmp(v.md5, want),
         "PUT: MD5 \"%s\", wanted \"%s\"", v.md5, want);
   filestream_close(rfile);
}

/* A stale nonce is one challenge, then success: still retried. */
static void test_stale_nonce_recovers(http_transfer_data_t *challenge,
      const char *tmp)
{
   static char body[] = "server-copy";
   done_t done = {0};
   http_transfer_data_t ok;
   /* header block: NUL after each line, empty line at the end */
   static char ok_headers[] = "Content-Length: 11\0";
   char got[32] = {0};

   /* A real 200 frames its body; the read callback refuses an unframed
    * one as possibly truncated (net_http_body_is_framed). */
   make_response(&ok, 200, ok_headers, body, sizeof(body) - 1);

   stub_reset();
   webdav_read_cb(NULL, challenge, new_cb_state("saves/a.srm", tmp, &done),
         NULL);
   CHECK(stub_req.count == 1 && !strcmp(stub_req.method, "GET")
         && stub_req.had_auth,
         "stale nonce: one authenticated retry expected");

   if (stub_req.count == 1)
   {
      /* A read is a download to the file (66376b18): the task writes
       * the body there before the callback, which opens it. */
      filestream_write_file(tmp, body, sizeof(body) - 1);
      stub_req.count = 0;
      stub_req.cb(NULL, &ok, stub_req.user_data, NULL);
   }

   CHECK(done.calls == 1 && done.success && done.file,
         "stale nonce: retry answered 200 must succeed with the file");
   if (done.file)
   {
      filestream_read(done.file, got, sizeof(got) - 1);
      CHECK(!strcmp(got, body), "stale nonce: got \"%s\"", got);
      filestream_close(done.file);
   }
}

/* What the refused attempt received is no part of the file's MD5 */
static void test_reauth_hashes_afresh(http_transfer_data_t *challenge,
      const char *tmp)
{
   static char body[]       = "server-copy";
   static char ok_headers[] = "Content-Length: 11\0";
   done_t                done = {0};
   http_transfer_data_t  ok;
   cloud_sync_version_t  v;
   retro_task_callback_t cb;
   void                 *st;

   make_response(&ok, 200, ok_headers, body, sizeof(body) - 1);
   memset(&v, 0, sizeof(v));
   stub_reset();
   filestream_write_file(tmp, body, sizeof(body) - 1);
   CHECK(webdav_read("saves/a.srm", tmp, &v, on_done, &done)
         && stub_req.count == 1 && stub_tap,
         "hash afresh: the read must start, tapped");
   if (stub_req.count != 1 || !stub_tap)
      return;
   stub_tap(stub_tap_data, "Unauthorized", 12);
   cb             = stub_req.cb;
   st             = stub_req.user_data;
   stub_req.count = 0;
   stub_tap       = NULL;
   cb(NULL, challenge, st, NULL);
   CHECK(stub_req.count == 1 && stub_tap && stub_tap_data == st,
         "hash afresh: the retry is tapped as well");
   if (stub_req.count == 1 && stub_tap)
   {
      stub_tap(stub_tap_data, body, sizeof(body) - 1);
      stub_req.count = 0;
      stub_req.cb(NULL, &ok, stub_req.user_data, NULL);
   }
   CHECK(done.calls == 1 && done.success
         && !strcmp(v.md5, "f58e01fd182f9903a00e68efc223ad2d"),
         "hash afresh: MD5 \"%s\" is not that of the file", v.md5);
   if (done.file)
      filestream_close(done.file);
}

/* The challenge is server input.  Each block is allocated to its exact
 * size, so a parser reading past the end of the line is an ASan report,
 * not a silent pass. */
static bool parse_challenge(const char *line)
{
   http_transfer_data_t resp;
   size_t n   = strlen(line);
   char  *blk = (char*)malloc(n + 2);
   bool   ok;
   memcpy(blk, line, n + 1);
   blk[n + 1] = '\0';
   make_response(&resp, 401, blk, NULL, 0);
   ok = webdav_needs_reauth(&resp);
   webdav_cleanup_digest();
   free(blk);
   return ok;
}

static void test_malformed_challenges(void)
{
   CHECK(parse_challenge(digest_header),
         "well-formed challenge: rejected");
   CHECK(parse_challenge("WWW-Authenticate: Digest realm=\"dav\", "
            "nonce=\"6f2a\", qop=\"auth-int, auth\", stale=FALSE"),
         "qop list and a trailing unquoted parameter: rejected");
   CHECK(!parse_challenge("WWW-Authenticate: Digest realm=\"dav"),
         "realm without its closing quote: accepted");
   CHECK(!parse_challenge("WWW-Authenticate: Digest realm=\"dav\", nonce=\"6f2a"),
         "nonce without its closing quote: accepted");
   CHECK(!parse_challenge("WWW-Authenticate: Digest realm=\"dav\", qop=\"auth"),
         "qop without its closing quote: accepted");
   CHECK(!parse_challenge("WWW-Authenticate: Digest realm=\"dav\", x=\"y"),
         "unknown parameter without its closing quote: accepted");
   CHECK(!parse_challenge("WWW-Authenticate: Digest realm=\"dav\", flag"),
         "bare trailing token and no nonce: accepted");
}

/* A challenge the parser rejects, after one it accepted, leaves nothing
 * to answer with, and basic auth stays off once one has been accepted.
 * The next request must go out with no Authorization header, rather
 * than crash on a missing realm or nonce, or answer the rejected
 * challenge with the previous challenge's cnonce. */
static void test_rejected_challenge_after_digest(void)
{
   static const char *rejected[] = {
      "WWW-Authenticate: Digest realm=\"dav\", nonce=\"6f2a\", qop=\"auth-int\"",
      "WWW-Authenticate: Digest realm=\"dav\", nonce=\"6f2a",
      "WWW-Authenticate: Digest realm=\"dav",
      "WWW-Authenticate: Digest realm=\"dav\", x=\"y",
      "WWW-Authenticate: Digest realm=\"dav\""
   };
   static const char url[] = "http://127.0.0.1/dav/saves/a.srm";
   size_t i;

   for (i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++)
   {
      http_transfer_data_t resp;
      char  blk[256];
      const char *h;
      /* one-line header block: the line, its NUL, the closing NUL */
      size_t n = strlcpy(blk, digest_header, sizeof(blk) - 1);

      blk[n + 1] = '\0';
      make_response(&resp, 401, blk, NULL, 0);
      CHECK(webdav_needs_reauth(&resp), "rejected[%u]: setup challenge "
            "not accepted", (unsigned)i);
      h = webdav_get_auth_header("GET", url);
      CHECK(h, "rejected[%u]: no header for an accepted challenge",
            (unsigned)i);

      n = strlcpy(blk, rejected[i], sizeof(blk) - 1);
      blk[n + 1] = '\0';
      CHECK(!webdav_needs_reauth(&resp), "rejected[%u]: accepted",
            (unsigned)i);
      h = webdav_get_auth_header("GET", url);
      CHECK(!h, "rejected[%u]: a digest header was built from a "
            "rejected challenge", (unsigned)i);
   }
   webdav_cleanup_digest();
}

/* The answer to a challenge, whole: RFC 2617 3.5's example, and the same
 * inputs with the challenge changed, the responses worked out apart from
 * the driver. */
static void test_digest_answers(void)
{
#define HEAD "Authorization: Digest username=\"Mufasa\", " \
      "realm=\"testrealm@host.com\", nonce=\"dcd98b7102dd2f0e8b11d0f600bfb0c093\", " \
      "uri=\"/dir/index.html\", "
#define ASK  "WWW-Authenticate: Digest realm=\"testrealm@host.com\", " \
      "nonce=\"dcd98b7102dd2f0e8b11d0f600bfb0c093\""
#define CNONCE "cnonce=\"0a4f113b\", "
#define MD5_QOP "response=\"6629fae49393a05397450978507c4ef1\"\r\n"
   static const struct { const char *user, *ask, *answer; } c[] = {
      { "Mufasa", ASK ", qop=\"auth,auth-int\", opaque=\"5ccc\"",
        HEAD CNONCE "qop=auth, nc=00000001, opaque=\"5ccc\", " MD5_QOP },
      { "Mufasa", ASK ", qop=auth, algorithm=md5",
        HEAD "algorithm=MD5, " CNONCE "qop=auth, nc=00000001, " MD5_QOP },
      { "Mufasa", ASK ", algorithm=MD5-sess , qop=\"auth\"",
        HEAD "algorithm=MD5-sess, " CNONCE "qop=auth, nc=00000001, "
        "response=\"8e3825c57e897f5a0dec6c2d4e5059d0\"\r\n" },
      { "Mufasa", ASK,
        HEAD "response=\"670fd8c2df070c60b045671b8b24ff02\"\r\n" },
      { "Mu\"fa\\sa", "WWW-Authenticate: Digest realm=\"a \\\"b\\\" c\", "
        "nonce=\"dcd98b7102dd2f0e8b11d0f600bfb0c093\"",
        "Authorization: Digest username=\"Mu\\\"fa\\\\sa\", "
        "realm=\"a \\\"b\\\" c\", nonce=\"dcd98b7102dd2f0e8b11d0f600bfb0c093\", "
        "uri=\"/dir/index.html\", "
        "response=\"5d450c3e8d67f78482ff795377929d07\"\r\n" }
   };
   settings_t     *settings  = config_get_ptr();
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   char            saved_user[64], saved_pass[64];
   unsigned        i;

   strlcpy(saved_user, settings->arrays.webdav_username, sizeof(saved_user));
   strlcpy(saved_pass, settings->arrays.webdav_password, sizeof(saved_pass));
   strlcpy(settings->arrays.webdav_password, "Circle Of Life",
         sizeof(settings->arrays.webdav_password));

   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      http_transfer_data_t resp;
      const char          *h;
      char                 blk[512];
      size_t               n = strlcpy(blk, c[i].ask, sizeof(blk) - 1);

      blk[n + 1] = '\0';
      strlcpy(settings->arrays.webdav_username, c[i].user,
            sizeof(settings->arrays.webdav_username));
      capture();
      make_response(&resp, 401, blk, NULL, 0);
      CHECK(webdav_needs_reauth(&resp), "digest[%u]: challenge refused", i);
      strlcpy(webdav_st->cnonce, "0a4f113b", sizeof(webdav_st->cnonce));
      h = webdav_get_auth_header("GET", "http://host.com/dir/index.html");
      CHECK(h && !strcmp(h, c[i].answer), "digest[%u]: sent\n  %swanted\n  %s",
            i, h ? h : "nothing\n", c[i].answer);
      webdav_cleanup_digest();
   }

   /* SHA-256 offered first, MD5 after it */
   {
      static char both[] =
         "WWW-Authenticate: Digest realm=\"r\", nonce=\"n1\", algorithm=SHA-256\0"
         "WWW-Authenticate: Digest realm=\"r\", nonce=\"n2\", algorithm=MD5\0";
      http_transfer_data_t resp;
      make_response(&resp, 401, both, NULL, 0);
      CHECK(webdav_needs_reauth(&resp) && !strcmp(webdav_st->nonce, "n2"),
            "two challenges: the MD5 one must be answered");
      webdav_cleanup_digest();
      CHECK(!parse_challenge("WWW-Authenticate: Digest realm=\"r\", "
               "nonce=\"n1\", algorithm=SHA-256"),
            "SHA-256 alone cannot be answered with MD5");
   }

   strlcpy(settings->arrays.webdav_username, saved_user,
         sizeof(settings->arrays.webdav_username));
   strlcpy(settings->arrays.webdav_password, saved_pass,
         sizeof(settings->arrays.webdav_password));
   capture();
}

/* The account is changed while a sync runs. What is left of that sync asks
 * as the account it began with, on a fresh challenge too. */
static void test_account_changed(void)
{
   static char ask[] = "WWW-Authenticate: Digest realm=\"r\", nonce=\"n1\"\0";
   settings_t           *settings  = config_get_ptr();
   webdav_state_t       *webdav_st = webdav_state_get_ptr();
   http_transfer_data_t  resp;
   char                 *basic[3];
   char                  ha1[2][33];
   const char           *h;
   unsigned              i;

   for (i = 0; i < 3; i++)
   {
      /* 0: before the change, 1: after it, 2: the next sync */
      if (i == 1)
      {
         strlcpy(settings->arrays.webdav_username, "other",
               sizeof(settings->arrays.webdav_username));
         strlcpy(settings->arrays.webdav_password, "secret",
               sizeof(settings->arrays.webdav_password));
      }
      else
         capture();
      basic[i] = webdav_create_basic_auth();
      make_response(&resp, 401, ask, NULL, 0);
      CHECK(webdav_needs_reauth(&resp), "account changed: challenge refused");
      h = webdav_get_auth_header("GET", "http://host.com/dav/a");
      CHECK(h && strstr(h, i == 2 ? "username=\"other\"" : "username=\"user\""),
            "account changed, %u: asked as %s", i, h ? h : "nobody");
      if (i < 2)
         strlcpy(ha1[i], webdav_st->ha1hash ? webdav_st->ha1hash : "",
               sizeof(ha1[i]));
      webdav_cleanup_digest();
   }
   CHECK(*ha1[0] && !strcmp(ha1[0], ha1[1]),
         "account changed: the password's hash must stay the sync's");
   CHECK(basic[0] && basic[1] && basic[2] && !strcmp(basic[0], basic[1])
         && strcmp(basic[0], basic[2]),
         "account changed: basic auth must stay the sync's");
   for (i = 0; i < 3; i++)
      free(basic[i]);

   strlcpy(settings->arrays.webdav_username, "user",
         sizeof(settings->arrays.webdav_username));
   strlcpy(settings->arrays.webdav_password, "wrong",
         sizeof(settings->arrays.webdav_password));
   capture();
}

/* Basic auth with both fields at their configured maximum: the
 * header is the prefix, the Base64 of "user:password" and CRLF. */
static void test_basic_auth_full_length(void)
{
   settings_t     *settings  = config_get_ptr();
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   size_t          ulen      = sizeof(settings->arrays.webdav_username) - 1;
   size_t          plen      = sizeof(settings->arrays.webdav_password) - 1;
   char            saved_user[sizeof(settings->arrays.webdav_username)];
   char            saved_pass[sizeof(settings->arrays.webdav_password)];
   unsigned char  *plain;
   const char     *h;
   int             flen      = 0;
   size_t          n;

   strlcpy(saved_user, settings->arrays.webdav_username, sizeof(saved_user));
   strlcpy(saved_pass, settings->arrays.webdav_password, sizeof(saved_pass));
   memset(settings->arrays.webdav_username, 'u', ulen);
   settings->arrays.webdav_username[ulen] = '\0';
   memset(settings->arrays.webdav_password, 'p', plen);
   settings->arrays.webdav_password[plen] = '\0';
   capture();

   webdav_cleanup_digest();
   free(webdav_st->basic_auth_header);
   webdav_st->basic_auth_header = NULL;
   webdav_st->basic             = true;

   h = webdav_get_auth_header(NULL, NULL);
   CHECK(h, "basic: no header for full-length credentials");
   if (h)
   {
      n = strlen(h);
      CHECK(string_starts_with(h, "Authorization: Basic "), "basic: prefix");
      CHECK(   n > STRLEN_CONST("Authorization: Basic \r\n")
            && h[n - 2] == '\r' && h[n - 1] == '\n',
            "basic: CRLF terminator");
      plain = unbase64(h + STRLEN_CONST("Authorization: Basic "),
            (int)(n - STRLEN_CONST("Authorization: Basic \r\n")), &flen);
      CHECK(plain && (size_t)flen == ulen + 1 + plen
            && plain[ulen] == ':'
            && plain[0] == 'u' && plain[flen - 1] == 'p',
            "basic: Base64 does not decode to user:password (%d bytes)",
            flen);
      free(plain);
   }

   free(webdav_st->basic_auth_header);
   webdav_st->basic_auth_header = NULL;
   webdav_st->basic             = false;
   strlcpy(settings->arrays.webdav_username, saved_user,
         sizeof(settings->arrays.webdav_username));
   strlcpy(settings->arrays.webdav_password, saved_pass,
         sizeof(settings->arrays.webdav_password));
   capture();
}

int main(void)
{
   settings_t           *settings  = config_get_ptr();
   webdav_state_t       *webdav_st = webdav_state_get_ptr();
   static char           headers[512];
   http_transfer_data_t  challenge;
   char tmp[64];

   snprintf(tmp, sizeof(tmp), "/tmp/webdav_reauth_%ld", (long)getpid());

   strlcpy(settings->arrays.webdav_username, "user",
         sizeof(settings->arrays.webdav_username));
   strlcpy(settings->arrays.webdav_password, "wrong",
         sizeof(settings->arrays.webdav_password));
   capture();
   strlcpy(webdav_st->url, "http://127.0.0.1/dav/", sizeof(webdav_st->url));

   /* one-line header block: the line, its NUL, the closing NUL */
   strlcpy(headers, digest_header, sizeof(headers) - 1);
   make_response(&challenge, 401, headers, NULL, 0);

   test_options(&challenge);
   test_get(&challenge, tmp);
   test_get_not_started(&challenge, tmp);
   test_put(&challenge, tmp);
   test_delete(&challenge);
   test_move(&challenge);
   test_mkcol(&challenge);
   test_put_hashes_afresh(&challenge, tmp);
   test_stale_nonce_recovers(&challenge, tmp);
   test_reauth_hashes_afresh(&challenge, tmp);
   test_malformed_challenges();
   test_rejected_challenge_after_digest();
   test_digest_answers();
   test_account_changed();
   test_basic_auth_full_length();

   stub_reset();
   webdav_cleanup_digest();
   remove(tmp);

   if (failures)
   {
      printf("\n%u check(s) failed\n", failures);
      return 1;
   }
   printf("\nall WebDAV re-authentication checks passed\n");
   return 0;
}
