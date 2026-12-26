/* net_http request options against a server on the loopback interface:
 * a 3xx handed back unfollowed, a body on a method other than POST/PUT
 * carrying its Content-Length, the caller's Accept-Encoding and
 * User-Agent standing in for net_http's own, an address of the caller's
 * to connect to, the head as it was sent, HTTP/1.0, and a cancel. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <net/net_compat.h>
#include <net/net_http.h>
#include <net/net_socket.h>
#include <rthreads/rthreads.h>

static int fails;

#define CHECK(cond, what) \
   do { if (!(cond)) { printf("FAIL: %s\n", what); fails++; } } while (0)

static const char interim[] = "HTTP/1.1 100 Continue\r\nX-Early: 1\r\n\r\n";
static const char odd_head[] =
   "HTTP/1.1 200  Fine \r\ncontent-LENGTH:3\r\nX-Odd:  a  \nX-Odd: b\r\n\r\n";

struct server
{
   unsigned port;
   int  cancel;
   int  fd;
   int  requests;
   char last[4096]; /* the last request, head and body */
};

static void respond(int fd, const char *status, const char *extra,
      const char *body)
{
   char head[512];
   int  n = snprintf(head, sizeof(head),
         "HTTP/1.1 %s\r\n%sContent-Length: %u\r\nConnection: close\r\n\r\n",
         status, extra, (unsigned)strlen(body));
   send(fd, head, n, 0);
   send(fd, body, (int)strlen(body), 0);
}

static void server_thread(void *data)
{
   struct server *s = (struct server*)data;
   int i;
   for (i = 0; i < s->requests; i++)
   {
      char        req[4096];
      size_t      got = 0;
      const char *body, *cl;
      int         c = (int)accept(s->fd, NULL, NULL);
      if (c < 0)
         return;
      for (;;)
      {
         int n = (int)recv(c, req + got, (int)(sizeof(req) - 1 - got), 0);
         if (n <= 0)
            break;
         got += (size_t)n;
         req[got] = '\0';
         if ((body = strstr(req, "\r\n\r\n")))
         {
            size_t want;
            body += 4;
            cl    = strstr(req, "Content-Length: ");
            want  = cl ? (size_t)atoi(cl + 16) : 0;
            if (got - (size_t)(body - req) >= want)
               break;
         }
      }
      req[got] = '\0';
      memcpy(s->last, req, got + 1);
      if (!strncmp(req, "GET /odd ", 9))
      {
         send(c, interim, (int)strlen(interim), 0);
         send(c, odd_head, (int)strlen(odd_head), 0);
         send(c, "odd", 3, 0);
         socket_close(c);
         continue;
      }
      if (!strncmp(req, "GET /silent ", 12))
      {
         /* The client waits by now: end that, and see it go. */
         send(s->cancel, "x", 1, 0);
         while (recv(c, req, sizeof(req), 0) > 0) { }
         socket_close(c);
         continue;
      }
      if (!strncmp(req, "GET /away ", 10))
      {
         char where[96];
         snprintf(where, sizeof(where),
               "Location: http://127.0.0.2:%u/elsewhere\r\n", s->port);
         respond(c, "302 Found", where, "moved");
         socket_close(c);
         continue;
      }
      if (!strncmp(req, "GET /redirect ", 14))
         respond(c, "302 Found", "Location: /elsewhere\r\n", "moved");
      else if (!strncmp(req, "GET /elsewhere ", 15))
         respond(c, "200 OK", "", "here");
      else
         respond(c, "200 OK", "", "ok");
      socket_close(c);
   }
}

/* Runs one request to the end. Returns the status, the body in body. */
static int fetch(const char *url, const char *method, const char *headers,
      const char *content, bool follow, char *body, size_t body_len,
      char **resp_headers)
{
   bool owned = content && !strcmp(method, "POST");
   struct http_connection_t *conn = owned
         ? net_http_connection_new_owned(url, method, strdup(content), strlen(content))
         : net_http_connection_new(url, method, NULL);
   struct http_t            *http;
   uint8_t                  *data;
   size_t                    len = 0;
   int                       status;
   if (!conn)
      return -1;
   while (!net_http_connection_iterate(conn)) { }
   if (!net_http_connection_done(conn))
   {
      net_http_connection_free(conn);
      return -1;
   }
   if (headers)
      net_http_connection_set_headers(conn, headers);
   if (content && !owned)
      net_http_connection_set_content(conn, "text/plain", strlen(content),
            content);
   net_http_connection_set_redirects(conn, follow);
   http = net_http_new(conn);
   net_http_connection_free(conn);
   if (!http)
      return -1;
   while (!net_http_update(http, NULL, NULL))
      net_http_wait(http, 100);
   status = net_http_status(http);
   data   = net_http_data(http, &len, true);
   body[0] = '\0';
   if (data && len < body_len)
   {
      memcpy(body, data, len);
      body[len] = '\0';
   }
   free(data); /* the body is the caller's */
   if (resp_headers)
      *resp_headers = net_http_headers_take(http, true);
   net_http_delete(http);
   return status;
}

/* A connected pair would do, but Winsock has none: a socket connected to
 * itself can be read once something is sent on it. */
static int make_cancel(void)
{
   struct sockaddr_in addr;
   socklen_t          alen = sizeof(addr);
   int                fd   = (int)socket(AF_INET, SOCK_DGRAM, 0);
   memset(&addr, 0, sizeof(addr));
   addr.sin_family      = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (     bind(fd, (struct sockaddr*)&addr, sizeof(addr))
         || getsockname(fd, (struct sockaddr*)&addr, &alen)
         || connect(fd, (struct sockaddr*)&addr, sizeof(addr)))
      return -1;
   return fd;
}

struct special
{
   const char *address;
   const char *head;       /* expected */
   const char *stage;      /* of the failure */
   int         cancel;
   bool        http10;
   bool        isolated;
};

/* Runs a GET with those options. Returns the status. */
static int fetch_special(const char *url, struct special *what,
      char *body, size_t body_len)
{
   struct http_connection_t *conn = net_http_connection_new(url, "GET", NULL);
   struct http_t            *http;
   uint8_t                  *data;
   const char               *head;
   size_t                    len = 0;
   int                       status;
   if (!conn)
      return -2;
   while (!net_http_connection_iterate(conn)) { }
   if (!net_http_connection_done(conn))
      return -2;
   net_http_connection_set_address(conn, what->address);
   net_http_connection_set_http10(conn, what->http10);
   net_http_connection_set_cancel(conn, what->cancel);
   net_http_connection_keep_head(conn, what->head != NULL);
   http = what->isolated ? net_http_new_isolated(conn) : net_http_new(conn);
   net_http_connection_free(conn);
   while (!net_http_update(http, NULL, NULL))
      net_http_wait(http, 20000);
   status      = net_http_status(http);
   what->stage = net_http_failure(http, NULL);
   head        = net_http_head(http, &len);
   if (what->head)
      CHECK(head && len == strlen(what->head)
            && !memcmp(head, what->head, len), "the head as it was sent");
   else
      CHECK(!head && !len, "no head unless asked for");
   data    = net_http_data(http, &len, true);
   body[0] = '\0';
   if (data && len < body_len)
   {
      memcpy(body, data, len);
      body[len] = '\0';
   }
   free(data);
   net_http_delete(http);
   return status;
}

static void cancel_thread(void *data)
{
   send(*(int*)data, "x", 1, 0);
}

static void test_special(struct server *s)
{
   struct special what;
   char           url[128], host[64], body[256];
   sthread_t     *t;
   int            fd = make_cancel();
   int            i;

   CHECK(fd >= 0, "a cancel descriptor");
   s->cancel = fd;
   for (i = 0; i < 2; i++)
   {
      memset(&what, 0, sizeof(what));
      what.isolated = i == 1;
      what.address  = "127.0.0.1";
      what.cancel   = -1;

      /* 1: another address than the name's, which nothing can resolve */
      snprintf(url, sizeof(url), "http://name.invalid:%u/item", s->port);
      snprintf(host, sizeof(host), "\r\nHost: name.invalid:%u\r\n", s->port);
      CHECK(fetch_special(url, &what, body, sizeof(body)) == 200
            && !strcmp(body, "ok"), "own address: reached");
      CHECK(strstr(s->last, host) && strstr(s->last, "GET /item HTTP/1.1\r\n"),
            "own address: the URL's Host");

      /* 2 and 3: a redirect on the same host keeps to it */
      snprintf(url, sizeof(url), "http://name.invalid:%u/redirect", s->port);
      CHECK(fetch_special(url, &what, body, sizeof(body)) == 200
            && !strcmp(body, "here") && strstr(s->last, host),
            "own address: same host after a redirect");

      /* 4: and one to another host doesn't */
      snprintf(url, sizeof(url), "http://name.invalid:%u/away", s->port);
      CHECK(fetch_special(url, &what, body, sizeof(body)) == -1,
            "own address: not for another host");

      /* 5: the head, odd as it is, without the interim one */
      snprintf(url, sizeof(url), "http://name.invalid:%u/odd", s->port);
      what.head   = odd_head;
      what.http10 = true;
      CHECK(fetch_special(url, &what, body, sizeof(body)) == 200
            && !strcmp(body, "odd"), "kept head: the response");
      CHECK(!strncmp(s->last, "GET /odd HTTP/1.0\r\n", 19), "HTTP/1.0");
      what.head   = NULL;
      what.http10 = false;

      /* 6: a server that cancels instead of answering */
      snprintf(url, sizeof(url), "http://name.invalid:%u/silent", s->port);
      what.cancel = fd;
      CHECK(fetch_special(url, &what, body, sizeof(body)) == -1
            && what.stage && !strcmp(what.stage, "cancelled"),
            "cancelled while waiting");

      /* Cancelled for good */
      CHECK(fetch_special(url, &what, body, sizeof(body)) == -1
            && what.stage && !strcmp(what.stage, "cancelled"),
            "cancelled before it starts");
      recv(fd, body, sizeof(body), 0);

      /* Nothing answers there: a connect ends, too. */
      what.address = "10.255.255.1";
      t            = sthread_create(cancel_thread, &fd);
      CHECK(fetch_special(url, &what, body, sizeof(body)) == -1,
            "cancelled while connecting");
      sthread_join(t);
      recv(fd, body, sizeof(body), 0);
   }
   socket_close(fd);
}

/* Lines of the request head starting with @name, in any case. */
static int count_lines(const char *req, const char *name)
{
   int         n   = 0;
   size_t      len = strlen(name);
   const char *end = strstr(req, "\r\n\r\n");
   const char *p;
   for (p = req; p && (!end || p < end); )
   {
      if (!strncasecmp(p, name, len))
         n++;
      p = strstr(p, "\r\n");
      if (p)
         p += 2;
   }
   return n;
}

/* net_http_urlencode_to: what net_http_urlencode makes, in place;
 * truncated whole escapes at a time, and its length reported. */
static void test_urlencode_to(void)
{
   static const char src[] = "saves/A b#c\xc3\xa9.srm";
   static const char enc[] = "saves/A%20b%23c%C3%A9.srm";
   char  buf[64];
   char *dup = NULL;

   net_http_urlencode(&dup, src);
   CHECK(dup && !strcmp(dup, enc), "urlencode: escapes");
   free(dup);
   CHECK(net_http_urlencode_to(buf, sizeof(buf), src) == sizeof(enc) - 1
         && !strcmp(buf, enc), "urlencode_to: whole");
   /* "saves/A%20b" fits 12, the %23 after it does not */
   CHECK(net_http_urlencode_to(buf, 13, src) == sizeof(enc) - 1
         && !strcmp(buf, "saves/A%20b"), "urlencode_to: no half escape");
   CHECK(net_http_urlencode_to(buf, 9, src) == sizeof(enc) - 1
         && !strcmp(buf, "saves/A"), "urlencode_to: cut before an escape");
   CHECK(net_http_urlencode_to(NULL, 0, src) == sizeof(enc) - 1,
         "urlencode_to: length only");
}

int main(void)
{
   struct server      s;
   struct sockaddr_in addr;
   socklen_t          alen = sizeof(addr);
   sthread_t         *t;
   char               url[128], body[256];
   char              *hdrs = NULL;
   unsigned           port;
   int                status;

   test_urlencode_to();

   if (!network_init())
   {
      printf("net_http_options_test: SKIP (no network)\n");
      return 0;
   }
   net_http_init();
   memset(&s, 0, sizeof(s));
   s.fd = (int)socket(AF_INET, SOCK_STREAM, 0);
   memset(&addr, 0, sizeof(addr));
   addr.sin_family      = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (s.fd < 0 || bind(s.fd, (struct sockaddr*)&addr, sizeof(addr))
         || getsockname(s.fd, (struct sockaddr*)&addr, &alen)
         || listen(s.fd, 4))
   {
      printf("net_http_options_test: FAIL (no loopback listener)\n");
      return 1;
   }
   port       = ntohs(addr.sin_port);
   s.port     = port;
   s.requests = 7;
   t          = sthread_create(server_thread, &s);

   /* 1: a redirect handed back as it is */
   snprintf(url, sizeof(url), "http://127.0.0.1:%u/redirect", port);
   status = fetch(url, "GET", NULL, NULL, false, body, sizeof(body), &hdrs);
   CHECK(status == 302, "unfollowed redirect: its status");
   CHECK(!strcmp(body, "moved"), "unfollowed redirect: its body");
   CHECK(hdrs && net_http_header_value(hdrs, "Location")
         && !strcmp(net_http_header_value(hdrs, "Location"), "/elsewhere"),
         "unfollowed redirect: its Location");
   free(hdrs);

   /* 2 and 3: followed by default */
   status = fetch(url, "GET", NULL, NULL, true, body, sizeof(body), NULL);
   CHECK(status == 200 && !strcmp(body, "here"), "followed redirect");

   /* 4: a DELETE with a body */
   snprintf(url, sizeof(url), "http://127.0.0.1:%u/item", port);
   status = fetch(url, "DELETE", NULL, "abc", true, body, sizeof(body), NULL);
   CHECK(status == 200, "DELETE with a body: status");
   CHECK(strstr(s.last, "Content-Length: 3\r\n") != NULL,
         "DELETE with a body: its Content-Length");
   CHECK(!strcmp(strstr(s.last, "\r\n\r\n") + 4, "abc"),
         "DELETE with a body: the body");

   /* 5: the caller's Accept-Encoding and User-Agent */
   status = fetch(url, "GET",
         "Accept-Encoding: gzip\r\nuser-agent: Game/1.0\r\n", NULL, true,
         body, sizeof(body), NULL);
   CHECK(status == 200, "own headers: status");
   CHECK(count_lines(s.last, "Accept-Encoding:") == 1
         && strstr(s.last, "Accept-Encoding: gzip\r\n"),
         "own Accept-Encoding alone");
   CHECK(count_lines(s.last, "User-Agent:") == 1
         && strstr(s.last, "user-agent: Game/1.0\r\n"),
         "own User-Agent alone");

   /* 6: net_http's own, when the caller sends none */
   status = fetch(url, "GET", NULL, NULL, true, body, sizeof(body), NULL);
   CHECK(strstr(s.last, "Accept-Encoding: identity\r\n")
         && strstr(s.last, "User-Agent: libretro\r\n"),
         "default Accept-Encoding and User-Agent");

   /* 7: the connection takes ownership, even on a bad URL. */
   CHECK(!net_http_connection_new_owned("invalid", "POST", strdup("abc"), 3),
         "invalid URL rejected");
   status = fetch(url, "POST", NULL, "aW1hZ2U=", true, body, sizeof(body), NULL);
   CHECK(status == 200 && strstr(s.last, "Content-Length: 8\r\n")
         && strstr(s.last, "\r\n\r\naW1hZ2U="), "owned POST body");

   sthread_join(t);

   /* Those that get to the server */
   s.requests = 2 * 6;
   t          = sthread_create(server_thread, &s);
   test_special(&s);
   sthread_join(t);
   socket_close(s.fd);
   net_http_deinit();
   printf("net_http_options_test: %s (%d failures)\n",
         fails ? "FAIL" : "PASS", fails);
   return fails ? 1 : 0;
}
