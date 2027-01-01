/* net_smb2.c's QUERY_DIRECTORY entry walk, UTF-16 names and span check
 * against hostile replies, with no server: the file is included so a
 * directory page can be handed to rsmb_readdir as received. Each page
 * sits at the very end of its own allocation, so a read past it is
 * caught under ASan. Then its chains of requests, against a server that
 * has its replies written ahead. */
#include "../../../libretro-common/net/net_smb2.c"

#include <stdio.h>
#include <retro_miscellaneous.h>

static int failures;

#define CHECK(cond, what) do { if (!(cond)) { \
   printf("[FAIL] %s (line %d)\n", what, __LINE__); failures++; } } while (0)

struct page
{
   uint8_t *mem;
   size_t   len;
   size_t   fill;
};

static void page_init(struct page *p, size_t len)
{
   p->mem  = (uint8_t*)calloc(1, len ? len : 1);
   p->len  = len;
   p->fill = 0;
}

/* One FileDirectoryInformation entry at the fill point, padded with
 * zeros to @span octets: @name is ASCII, written as UTF-16LE, and
 * @name_len overrides its length field when not ~0. */
static void page_entry(struct page *p, uint32_t next, uint32_t name_len,
      const char *name, int is_dir, uint64_t size, size_t span)
{
   uint8_t *e = p->mem + p->fill;
   size_t   n = strlen(name), i;
   smb_put32(e, next);
   /* written 1234567 * 100 ns past second 77 of 1970 */
   smb_put64(e + 24, ((uint64_t)11644473600u + 77) * 10000000u + 1234567);
   smb_put64(e + 40, size);
   smb_put32(e + 56, is_dir ? SMB2_FILE_ATTRIBUTE_DIRECTORY : 0);
   smb_put32(e + 60, name_len != 0xFFFFFFFFu ? name_len : (uint32_t)(n * 2));
   for (i = 0; i < n && 64 + i * 2 + 1 < span; i++)
      smb_put16(e + 64 + i * 2, (uint8_t)name[i]);
   p->fill += span;
}

static const struct rsmb_dirent *walk(struct rsmb_dir *d, struct page *p)
{
   d->buf     = p->mem;
   d->buf_len = p->len;
   d->buf_off = 0;
   return rsmb_readdir(NULL, d);
}

/* A malformed page is a read error, not the end of the listing. */
static int refused(struct rsmb_dir *d, struct page *p)
{
   return walk(d, p) == NULL && !rsmb_dir_ended(d);
}

static void test_bad_entries(void)
{
   struct rsmb_dir d;
   struct page     p;
   memset(&d, 0, sizeof(d));

   /* a FileNameLength that wraps 64 + len in 32 bits */
   page_init(&p, 72);
   page_entry(&p, 0, 0xFFFFFFC0u, "ab", 0, 0, 72);
   CHECK(refused(&d, &p), "name length wrapping 32 bits is refused");
   free(p.mem);

   /* a name one octet longer than the page */
   page_init(&p, 72);
   page_entry(&p, 0, 9, "ab", 0, 0, 72);
   CHECK(refused(&d, &p), "name past the page is refused");
   free(p.mem);

   /* next entry inside the current one */
   page_init(&p, 72 * 2);
   page_entry(&p, 1, ~0u, "ab", 0, 0, 72);
   page_entry(&p, 0, ~0u, "cd", 0, 0, 72);
   CHECK(refused(&d, &p), "next offset inside the entry is refused");
   free(p.mem);

   page_init(&p, 72 * 2);
   page_entry(&p, 67, ~0u, "ab", 0, 0, 72);
   page_entry(&p, 0, ~0u, "cd", 0, 0, 72);
   CHECK(refused(&d, &p), "next offset short of the name is refused");
   free(p.mem);

   /* next entry past the page */
   page_init(&p, 72);
   page_entry(&p, 73, ~0u, "ab", 0, 0, 72);
   CHECK(refused(&d, &p), "next offset past the page is refused");
   free(p.mem);

   /* a page shorter than one entry header */
   page_init(&p, 63);
   CHECK(refused(&d, &p), "page shorter than an entry is refused");
   free(p.mem);
}

static void test_good_page(void)
{
   struct rsmb_dir d;
   struct page     p;
   const struct rsmb_dirent *e;
   memset(&d, 0, sizeof(d));
   /* ".", a file whose name ends the page exactly, then a directory */
   page_init(&p, 72 + 80 + 70);
   page_entry(&p, 72, ~0u, ".", 1, 0, 72);
   page_entry(&p, 80, ~0u, "a.bin", 0, 1234, 80);
   page_entry(&p, 0, ~0u, "dir", 1, 0, 70);
   e = walk(&d, &p);
   CHECK(e && !strcmp(e->name, "a.bin") && !e->st.is_dir && e->st.size == 1234,
         "first entry after . is the file");
   CHECK(e && e->st.mtime == 77 && e->st.mtime_nsec == 123456700, "and when it was written");
   e = rsmb_readdir(NULL, &d);
   CHECK(e && !strcmp(e->name, "dir") && e->st.is_dir, "last entry ends the page");
   d.done = 1;                       /* no further QUERY_DIRECTORY */
   CHECK(rsmb_readdir(NULL, &d) == NULL, "listing ends after the last entry");
   free(p.mem);
}

/* A page read, then the next QUERY_DIRECTORY fails: the listing stops
 * there with a read error, so it is not taken for the whole folder. */
static void test_failed_page(void)
{
   struct rsmb_ctx *c = rsmb_new();   /* never connected: calls fail */
   struct rsmb_dir  d;
   struct page      p;
   const struct rsmb_dirent *e;
   memset(&d, 0, sizeof(d));
   page_init(&p, 80);
   page_entry(&p, 0, ~0u, "a.bin", 0, 1234, 80);
   d.buf     = p.mem;
   d.buf_len = p.len;
   e = c ? rsmb_readdir(c, &d) : NULL;
   CHECK(e && !strcmp(e->name, "a.bin"), "first page is read");
   CHECK(c && rsmb_readdir(c, &d) == NULL, "listing stops at the failed page");
   CHECK(!rsmb_dir_ended(&d), "a failed page is a read error");
   free(p.mem);
   rsmb_free(c);
}

/* A connected loopback pair: fd[0] for the context, fd[1] to hand it
 * canned replies. */
static int loop_pair(int fd[2])
{
   struct sockaddr_in a;
   socklen_t          len = sizeof(a);
   int                l   = (int)socket(AF_INET, SOCK_STREAM, 0);
   int                ok;
   fd[0] = fd[1] = -1;
   if (l < 0)
      return -1;
   memset(&a, 0, sizeof(a));
   a.sin_family      = AF_INET;
   a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   ok =  !bind(l, (struct sockaddr*)&a, sizeof(a))
      && !listen(l, 1)
      && !getsockname(l, (struct sockaddr*)&a, &len)
      && (fd[0] = (int)socket(AF_INET, SOCK_STREAM, 0)) >= 0
      && !connect(fd[0], (struct sockaddr*)&a, sizeof(a))
      && (fd[1] = (int)accept(l, NULL, NULL)) >= 0;
   socket_close(l);
   return ok ? 0 : -1;
}

/* The reply to message @mid: @status, and for a success @p as the
 * QUERY_DIRECTORY output (none when NULL). */
static void canned(int fd, uint64_t mid, uint32_t status,
      const struct page *p)
{
   uint8_t m[4 + SMB2_HDR_SIZE + 8 + 128];
   size_t  olen = p ? p->len : 0;
   size_t  len  = SMB2_HDR_SIZE + 8 + olen;
   memset(m, 0, sizeof(m));
   m[1] = (uint8_t)(len >> 16);
   m[2] = (uint8_t)(len >> 8);
   m[3] = (uint8_t)len;
   m[4] = 0xfe; m[5] = 'S'; m[6] = 'M'; m[7] = 'B';
   smb_put16(m + 4 + 4, SMB2_HDR_SIZE);
   smb_put32(m + 4 + 8, status);
   smb_put16(m + 4 + 12, SMB2_QUERY_DIRECTORY);
   smb_put32(m + 4 + 16, 1);                  /* a response */
   smb_put64(m + 4 + 24, mid);
   smb_put16(m + 4 + SMB2_HDR_SIZE, 9);
   smb_put16(m + 4 + SMB2_HDR_SIZE + 2, SMB2_HDR_SIZE + 8);
   smb_put32(m + 4 + SMB2_HDR_SIZE + 4, (uint32_t)olen);
   if (olen)
      memcpy(m + 4 + SMB2_HDR_SIZE + 8, p->mem, olen);
   send(fd, (const char*)m, (int)(4 + len), 0);
}

static void dir_reset(struct rsmb_dir *d)
{
   uint8_t *buf = d->buf;
   memset(d, 0, sizeof(*d));
   d->buf     = buf;
   d->buf_cap = SMB2_MAX_IO;
}

/* What QUERY_DIRECTORY replies end a listing: an empty folder may
 * answer the first with STATUS_NO_SUCH_FILE; after a page that status
 * cuts the listing short. */
static void test_query_replies(void)
{
   struct rsmb_ctx *c = rsmb_new();
   struct rsmb_dir  d;
   struct page      p;
   int              fd[2];
   if (!c || loop_pair(fd) != 0)
   {
      CHECK(0, "loopback pair");
      rsmb_free(c);
      return;
   }
   c->fd           = fd[0];
   c->max_transact = SMB2_MAX_IO;
   c->io_size      = SMB2_MAX_IO;
   page_init(&p, 80);
   page_entry(&p, 0, ~0u, "a.bin", 0, 1234, 80);
   memset(&d, 0, sizeof(d));
   d.buf = (uint8_t*)malloc(SMB2_MAX_IO);
   dir_reset(&d);

   canned(fd[1], c->message_id, STATUS_NO_SUCH_FILE, NULL);
   CHECK(rsmb_readdir(c, &d) == NULL && rsmb_dir_ended(&d),
         "an empty folder's NO_SUCH_FILE ends its listing");

   dir_reset(&d);
   canned(fd[1], c->message_id, STATUS_SUCCESS, &p);
   canned(fd[1], c->message_id + 1, STATUS_NO_SUCH_FILE, NULL);
   CHECK(rsmb_readdir(c, &d) != NULL, "a page is read");
   CHECK(rsmb_readdir(c, &d) == NULL && !rsmb_dir_ended(&d),
         "NO_SUCH_FILE after a page is a read error");

   dir_reset(&d);
   canned(fd[1], c->message_id, STATUS_SUCCESS, &p);
   canned(fd[1], c->message_id + 1, STATUS_NO_MORE_FILES, NULL);
   CHECK(rsmb_readdir(c, &d) != NULL, "a page is read");
   CHECK(rsmb_readdir(c, &d) == NULL && rsmb_dir_ended(&d),
         "the end of the listing is not an error");

   free(d.buf);
   free(p.mem);
   socket_close(fd[1]);
   rsmb_free(c);
}

static void test_utf16(void)
{
   uint8_t in[8];
   char    out[32];

   /* high surrogate then an ordinary unit: U+FFFD then the unit */
   smb_put16(in, 0xD800); smb_put16(in + 2, 'x');
   rsmb_utf8(in, 4, out, sizeof(out));
   CHECK(!strcmp(out, "\xEF\xBF\xBDx"), "unpaired high surrogate");

   /* lone low surrogate */
   smb_put16(in, 0xDC00); smb_put16(in + 2, 'y');
   rsmb_utf8(in, 4, out, sizeof(out));
   CHECK(!strcmp(out, "\xEF\xBF\xBDy"), "lone low surrogate");

   /* high surrogate as the last unit */
   smb_put16(in, 'z'); smb_put16(in + 2, 0xDBFF);
   rsmb_utf8(in, 4, out, sizeof(out));
   CHECK(!strcmp(out, "z\xEF\xBF\xBD"), "high surrogate at the end");

   /* a proper pair: U+1F600 */
   smb_put16(in, 0xD83D); smb_put16(in + 2, 0xDE00);
   rsmb_utf8(in, 4, out, sizeof(out));
   CHECK(!strcmp(out, "\xF0\x9F\x98\x80"), "surrogate pair");

   /* odd length: the stray octet is dropped */
   smb_put16(in, 'q'); in[2] = 'r';
   rsmb_utf8(in, 3, out, sizeof(out));
   CHECK(!strcmp(out, "q"), "odd-length name");
}

static void test_span(void)
{
   CHECK(rsmb_span_ok(0, 0, 0), "empty span at the start");
   CHECK(rsmb_span_ok(10, 5, 15), "span ending at the end");
   CHECK(!rsmb_span_ok(10, 6, 15), "span one past the end");
   CHECK(!rsmb_span_ok(16, 0, 15), "offset past the end");
   CHECK(!rsmb_span_ok((size_t)-8, 16, 100), "offset whose sum would wrap");
   CHECK(!rsmb_span_ok(4, (size_t)-2, 100), "length whose sum would wrap");
}

/* Share names that start as "Saves" and go on in malformed UTF-8 */
static const char * const bad_shares[] = {
   "Saves\x81",
   "Saves\xc3",
   "Saves\xe4\xb8",
   "Saves\xf0\x9f\x98",
   "Saves\xff/2",
   "Saves\xc0\xaf",
   "Saves\xe0\x80\xaf",
   "Saves\xed\xa0\x80",
   "Saves\xf4\x90\x80\x80"
};

/* A share name that cannot be sent whole is refused without a word to the
 * server. */
static void test_share_names(void)
{
   struct sockaddr_in addr;
   socklen_t addrlen = sizeof(addr);
   struct rsmb_ctx *c = rsmb_new();
   char longest[600];
   unsigned i;
   int peer;
   int listener = socket_create("shares", SOCKET_DOMAIN_INET,
         SOCKET_TYPE_STREAM, SOCKET_PROTOCOL_TCP);
   memset(&addr, 0, sizeof(addr));
   addr.sin_family      = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (!c || listener < 0 || bind(listener, (struct sockaddr*)&addr, addrlen) < 0
         || listen(listener, 16) < 0 || !socket_nonblock(listener)
         || getsockname(listener, (struct sockaddr*)&addr, &addrlen) < 0)
   {
      CHECK(false, "share name fixture opens");
      goto done;
   }
   rsmb_set_port(c, ntohs(addr.sin_port));
   rsmb_set_timeout(c, 1);
   memset(longest, 'a', sizeof(longest));
   longest[sizeof(longest) - 1] = '\0';
   for (i = 0; i <= ARRAY_SIZE(bad_shares); i++)
   {
      bool cut = i == ARRAY_SIZE(bad_shares);
      CHECK(rsmb_connect(c, "127.0.0.1", cut ? longest : bad_shares[i]) != 0,
            "a share name that is not whole does not connect");
      CHECK(!strcmp(rsmb_get_error(c), cut ? "name too long" : "bad utf-8"),
            "and the error says so");
      CHECK(rsmb_get_phase(c) == RSMB_PHASE_TREE, "as one of the share");
      CHECK((peer = (int)accept(listener, NULL, NULL)) < 0,
            "and the server is not dialed");
      if (peer >= 0)
         socket_close(peer);
   }
   CHECK(rsmb_connect(c, "127.0.0.1", "S\xc3\xa4ves \xe4\xb8\xad \xf0\x9f\x98\x80") != 0,
         "no answer is a failure");
   CHECK((peer = (int)accept(listener, NULL, NULL)) >= 0,
         "a whole multibyte share name dials");
   if (peer >= 0)
      socket_close(peer);
done:
   if (listener >= 0)
      socket_close(listener);
   rsmb_free(c);
}

static void test_page_size(void)
{
   struct rsmb_ctx c;
   memset(&c, 0, sizeof(c));
   c.max_transact = 256 * 1024;
   c.io_size = SMB2_LARGE_IO;
   c.credits = 8;
   CHECK(rsmb_dir_page_size(&c) == (SMB2_LARGE_IO < 256 * 1024
            ? SMB2_LARGE_IO : 256 * 1024), "directory page uses negotiated capacity");
   c.credits = 1;
   CHECK(rsmb_dir_page_size(&c) == SMB2_MAX_IO, "one credit limits the page");
   c.credits = 2;
   CHECK(rsmb_dir_page_size(&c) == (SMB2_LARGE_IO < 128 * 1024
            ? SMB2_LARGE_IO : 128 * 1024), "two credits limit the page");
   c.max_transact = 32768;
   CHECK(rsmb_dir_page_size(&c) == 32768, "small server transaction limit");
   c.max_transact = SMB2_MAX_IO;
   c.credits = 64;
   CHECK(rsmb_dir_page_size(&c) == SMB2_MAX_IO, "legacy transaction limit");
   c.max_transact = 256 * 1024;
   c.io_size = SMB2_MAX_IO;
   CHECK(rsmb_dir_page_size(&c) == SMB2_MAX_IO, "small connection buffer fallback");
}

static bool cancel_at(void *userdata)
{
   return cpu_features_get_time_usec() >= *(retro_time_t*)userdata;
}

/* A real TCP peer that accepts but never answers. No Samba, sleeps or
 * helper threads: the callback becomes cancelled while the receive waits. */
static void test_cancelled_transport(void)
{
   struct sockaddr_in addr;
   socklen_t addrlen = sizeof(addr);
   struct rsmb_ctx *c = rsmb_new();
   int listener = -1, peer = -1;
   retro_time_t started, cancel_time;
   uint8_t bytes[4] = {0, 0, 0, 64};
   size_t len = 0;
   CHECK(c && network_init(), "cancellation fixture initializes");
   if (!c)
      return;
   listener = socket_create("cancel", SOCKET_DOMAIN_INET, SOCKET_TYPE_STREAM,
         SOCKET_PROTOCOL_TCP);
   memset(&addr, 0, sizeof(addr));
   addr.sin_family = AF_INET;
   addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
   if (listener < 0 || bind(listener, (struct sockaddr*)&addr, addrlen) < 0
         || listen(listener, 1) < 0
         || getsockname(listener, (struct sockaddr*)&addr, &addrlen) < 0)
      goto fail;
   peer = socket_create("peer", SOCKET_DOMAIN_INET, SOCKET_TYPE_STREAM,
         SOCKET_PROTOCOL_TCP);
   if (peer < 0 || connect(peer, (struct sockaddr*)&addr, addrlen) < 0)
      goto fail;
   c->fd = (int)accept(listener, NULL, NULL);
   if (c->fd < 0 || !socket_nonblock(c->fd))
      goto fail;
   socket_close(listener);
   listener = -1;
   rsmb_set_timeout(c, 5);
   /* Leave a valid header followed by only half of its promised body.
    * Cancellation must interrupt the body wait, after consuming the header. */
   CHECK(socket_send_all_blocking(peer, bytes, sizeof(bytes), true), "send frame header");
   CHECK(socket_send_all_blocking(peer, bytes, sizeof(bytes), true), "send partial body");
   started = cpu_features_get_time_usec();
   cancel_time = started + 150000;
   rsmb_set_cancel(c, cancel_at, &cancel_time);
   CHECK(rsmb_recv_raw(c, &len) != 0, "cancelled frame fails");
   CHECK(cpu_features_get_time_usec() - started < 1000000,
         "cancelled frame stops before socket timeout");
   CHECK(rsmb_get_fd(c) < 0, "cancelled partial reply retires transport");
   rsmb_set_cancel(c, NULL, NULL);
   CHECK(!c->cancelled && !c->cancel_data, "callback lifetime ends on clear");
   socket_close(peer);
   rsmb_free(c);
   return;
fail:
   CHECK(false, "cancellation TCP fixture opens");
   if (listener >= 0)
      socket_close(listener);
   if (peer >= 0)
      socket_close(peer);
   rsmb_free(c);
}

#ifndef _WIN32
#include <unistd.h>
#include <sys/socket.h>

/* A server that has said what it will say: its replies are written before
 * the call, and what it was sent is read after */
struct script
{
   struct rsmb_ctx *c;
   int              fd;
   uint8_t          out[2048];   /* the frame being written, after its length */
   size_t           n;
   size_t           last;        /* its last message */
   uint8_t          got[4096];
   size_t           got_len;
   uint64_t         mid;         /* the id that the next request has */
};

static void script_open(struct script *s, int credits)
{
   int fds[2];
   memset(s, 0, sizeof(*s));
   s->c = rsmb_new();
   if (!s->c || socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
   {
      printf("[FAIL] no socket pair\n");
      exit(1);
   }
   s->c->fd         = fds[0];
   s->fd            = fds[1];
   s->c->timeout    = 1;
   s->c->credits    = credits;
   s->c->message_id = 7;
   s->mid           = 7;
}

static void script_close(struct script *s)
{
   close(s->fd);
   rsmb_free(s->c);
}

/* One reply in the frame, for the request @mid; a CREATE's has a file */
static uint8_t *script_reply(struct script *s, unsigned cmd, uint64_t mid,
      uint32_t status, size_t body)
{
   uint8_t *h;
   if (s->n)
   {
      s->n = (s->n + 7) & ~(size_t)7;
      smb_put32(s->out + s->last + 20, (uint32_t)(s->n - s->last));
   }
   s->last = s->n;
   h       = s->out + s->n;
   memset(h, 0, 64 + body);
   h[0] = 0xfe; h[1] = 'S'; h[2] = 'M'; h[3] = 'B';
   smb_put32(h + 8, status);
   smb_put16(h + 12, cmd);
   smb_put16(h + 14, 1);
   smb_put64(h + 24, mid);
   if (cmd == SMB2_CREATE && body >= 88)
   {
      smb_put64(h + 64 + 48, 4321);
      memset(h + 64 + 64, 0xab, 16);
   }
   s->n += 64 + body;
   return h;
}

static void script_send(struct script *s)
{
   uint8_t nb[4];
   nb[0] = 0;
   nb[1] = (uint8_t)(s->n >> 16);
   nb[2] = (uint8_t)(s->n >> 8);
   nb[3] = (uint8_t)s->n;
   if (write(s->fd, nb, 4) != 4 || write(s->fd, s->out, s->n) != (ssize_t)s->n)
      printf("[FAIL] script\n"), failures++;
   s->n = 0;
}

/* The commands that were sent, a chain's in brackets */
static const char *script_sent(struct script *s)
{
   static char text[128];
   size_t      at = 0;
   ssize_t     n  = recv(s->fd, s->got, sizeof(s->got), MSG_DONTWAIT);
   text[0]    = '\0';
   s->got_len = n > 0 ? (size_t)n : 0;
   while (at + 68 <= s->got_len)
   {
      size_t   len  = ((size_t)s->got[at + 2] << 8) | s->got[at + 3];
      uint8_t *h    = s->got + at + 4;
      int      many = smb_get32(h + 20) != 0;
      if (many)
         strlcat(text, "[", sizeof(text));
      for (;;)
      {
         unsigned cmd = smb_get16(h + 12);
         char     one[2];
         one[0] = cmd == SMB2_CREATE ? 'o' : cmd == SMB2_CLOSE ? 'c'
                : cmd == SMB2_WRITE ? 'w' : cmd == SMB2_READ ? 'r' : cmd == SMB2_SET_INFO ? 's' : cmd == SMB2_IOCTL ? 'i' : '?';
         one[1] = '\0';
         strlcat(text, one, sizeof(text));
         if (smb_get64(h + 24) != s->mid)
            strlcat(text, "#", sizeof(text));
         s->mid += smb_get16(h + 6);
         /* the ids it goes by: its own on its own, none in a chain */
         if (cmd == SMB2_CLOSE && h[64 + 8] != (many ? 0xff : 0xab))
            strlcat(text, "!", sizeof(text));
         if (cmd == SMB2_SET_INFO && h[64 + 16] != (many ? 0xff : 0xab))
            strlcat(text, "!", sizeof(text));
         if (((smb_get32(h + 16) & SMB2_FLAGS_RELATED) != 0) != (many && cmd != SMB2_CREATE))
            strlcat(text, "?", sizeof(text));
         if (!smb_get32(h + 20))
            break;
         h += smb_get32(h + 20);
      }
      if (many)
         strlcat(text, "]", sizeof(text));
      at += 4 + len;
   }
   return text;
}

#define SENT(s, what) do { const char *t_ = script_sent(s); \
   if (strcmp(t_, what)) { printf("[FAIL] sent %s, not %s (line %d)\n", t_, what, __LINE__); failures++; } } while (0)

/* What a TREE_CONNECT asks for, from a server that has any share */
static void test_tree_connect(void)
{
   static const char * const whole[] = {
      "Saves", "Saves$", "My Saves", "S\xc3\xa4ves",
      "\xe3\x82\xbb\xe3\x83\xbc\xe3\x83\x96", "\xf0\x9f\x98\x80"
   };
   struct script s;
   char          asked[1024], want[1024], name[600];
   unsigned      i;

   for (i = 0; i <= ARRAY_SIZE(bad_shares); i++)
   {
      if (i < ARRAY_SIZE(bad_shares))
         strlcpy(name, bad_shares[i], sizeof(name));
      else
      {
         memset(name, 'a', sizeof(name));
         name[sizeof(name) - 1] = '\0';
      }
      script_open(&s, 10);
      strlcpy(s.c->server, "nas", sizeof(s.c->server));
      script_reply(&s, SMB2_TREE_CONNECT, 7, 0, 16);
      script_send(&s);
      CHECK(rsmb_tree_connect(s.c, name) != 0, "a cut share name is no share");
      if (*script_sent(&s))
      {
         rsmb_utf8(s.got + 4 + 64 + 8, smb_get16(s.got + 4 + 64 + 6), asked, sizeof(asked));
         printf("[FAIL] share %u asked for as %.40s (%u octets)\n", i, asked,
               smb_get16(s.got + 4 + 64 + 6));
         failures++;
      }
      script_close(&s);
   }
   /* nor is the share that was connected kept in its place, or told */
   script_open(&s, 10);
   s.c->connected = 1;
   shutdown(s.fd, SHUT_WR);
   CHECK(rsmb_connect(s.c, "127.0.0.1", bad_shares[0]) != 0, "refused");
   CHECK(rsmb_get_fd(s.c) < 0 && !s.c->connected, "and nothing left connected");
   SENT(&s, "");
   script_close(&s);

   for (i = 0; i <= ARRAY_SIZE(whole); i++)
   {
      if (i < ARRAY_SIZE(whole))
         strlcpy(name, whole[i], sizeof(name));
      else
      {
         /* the longest a setting or the VFS holds */
         size_t n;
         for (n = 0; n < 255; n += 3)
            memcpy(name + n, "\xe4\xb8\xad", 3);
         name[n] = '\0';
      }
      script_open(&s, 10);
      strlcpy(s.c->server, "nas", sizeof(s.c->server));
      script_reply(&s, SMB2_TREE_CONNECT, 7, 0, 16);
      script_send(&s);
      CHECK(rsmb_tree_connect(s.c, name) == 0, "a whole share name connects");
      SENT(&s, "?");
      rsmb_utf8(s.got + 4 + 64 + 8, smb_get16(s.got + 4 + 64 + 6), asked, sizeof(asked));
      snprintf(want, sizeof(want), "\\\\nas\\%s", name);
      CHECK(!strcmp(asked, want), "and is asked for whole");
      script_close(&s);
   }
}

static void test_chains(void)
{
   struct script    s;
   struct rsmb_stat st;
   unsigned         i;
   const uint32_t   invalid = 0xc000000d;

   /* all in one frame */
   script_open(&s, 10);
   script_reply(&s, SMB2_CREATE, 7, 0, 88);
   script_reply(&s, SMB2_CLOSE, 8, 0, 60);
   script_send(&s);
   CHECK(rsmb_stat(s.c, "a", &st) == 0 && st.size == 4321, "stat in one frame");
   SENT(&s, "[oc]");
   CHECK(s.c->chains == 1 && s.c->message_id == 9 && s.c->credits == 10, "and what is left");

   /* in frames of their own, an interim one and a stray between them */
   script_reply(&s, SMB2_CREATE, 9, 0, 88);
   smb_put32(script_reply(&s, SMB2_SET_INFO, 10, 0x103, 9) + 16, 3);
   script_send(&s);
   script_reply(&s, SMB2_CLOSE, 3, invalid, 9);
   script_send(&s);
   script_reply(&s, SMB2_CLOSE, 11, 0, 60);
   script_send(&s);
   script_reply(&s, SMB2_SET_INFO, 10, 0, 2);
   script_send(&s);
   CHECK(rsmb_rename(s.c, "a", "b", 0) == 0, "rename in frames of their own");
   SENT(&s, "[osc]");

   /* a file that is not there, a name that is taken */
   for (i = 0; i < 3; i++)
      script_reply(&s, i == 0 ? SMB2_CREATE : i == 1 ? SMB2_SET_INFO : SMB2_CLOSE,
            12 + i, STATUS_OBJECT_NAME_NOT_FOUND, 9);
   script_send(&s);
   CHECK(rsmb_rename(s.c, "a", "b", 0) == -ENOENT, "rename of a missing file");
   script_reply(&s, SMB2_CREATE, 15, 0, 88);
   script_reply(&s, SMB2_SET_INFO, 16, STATUS_OBJECT_NAME_COLLISION, 9);
   script_reply(&s, SMB2_CLOSE, 17, 0, 60);
   script_send(&s);
   CHECK(rsmb_rename(s.c, "a", "b", 0) == -EEXIST
         && rsmb_get_status(s.c) == STATUS_OBJECT_NAME_COLLISION, "rename onto a taken name");
   SENT(&s, "[osc][osc]");

   /* one left open is closed */
   script_reply(&s, SMB2_CREATE, 18, 0, 88);
   script_reply(&s, SMB2_SET_INFO, 19, STATUS_OBJECT_NAME_COLLISION, 9);
   script_reply(&s, SMB2_CLOSE, 20, invalid, 9);
   script_send(&s);
   script_reply(&s, SMB2_CLOSE, 21, 0, 60);
   script_send(&s);
   CHECK(rsmb_rename(s.c, "a", "b", 0) == -EEXIST, "a chain that stops at what fails");
   SENT(&s, "[osc]c");
   script_close(&s);

   /* a server that takes no chains: found out once, and none sent after */
   script_open(&s, 10);
   script_reply(&s, SMB2_CREATE, 7, 0, 88);
   script_reply(&s, SMB2_SET_INFO, 8, invalid, 9);
   script_reply(&s, SMB2_CLOSE, 9, invalid, 9);
   script_send(&s);
   for (i = 0; i < 4; i++)
   {
      static const unsigned cmds[] = { SMB2_CLOSE, SMB2_CREATE, SMB2_SET_INFO, SMB2_CLOSE };
      script_reply(&s, cmds[i], 10 + i, 0, 88);
      script_send(&s);
   }
   CHECK(rsmb_rename(s.c, "a", "b", 0) == 0, "rename without chains");
   SENT(&s, "[osc]cosc");
   script_reply(&s, SMB2_CREATE, 14, 0, 88);
   script_send(&s);
   script_reply(&s, SMB2_CLOSE, 15, 0, 60);
   script_send(&s);
   CHECK(rsmb_stat(s.c, "a", &st) == 0 && st.size == 4321, "and stat");
   SENT(&s, "oc");
   script_close(&s);
   script_open(&s, 10);
   script_reply(&s, SMB2_CREATE, 7, 0, 88);
   script_reply(&s, SMB2_CLOSE, 8, invalid, 9);
   script_send(&s);
   script_reply(&s, SMB2_CLOSE, 9, 0, 60);
   script_send(&s);
   CHECK(rsmb_unlink(s.c, "a") == 0, "unlink, found out");
   SENT(&s, "[oc]c");
   script_close(&s);

   /* no credit for a chain */
   script_open(&s, 1);
   script_reply(&s, SMB2_CREATE, 7, STATUS_OBJECT_NAME_NOT_FOUND, 9);
   script_send(&s);
   CHECK(rsmb_unlink(s.c, "a") == -ENOENT, "one at a time, and no file");
   SENT(&s, "o");
   CHECK(s.c->chains == 0, "that says nothing of chains");
   script_close(&s);

   /* replies that do not add up */
   for (i = 0; i < 7; i++)
   {
      uint8_t *h;
      script_open(&s, 10);
      h = script_reply(&s, SMB2_CREATE, 7, 0, 88);
      script_reply(&s, SMB2_CLOSE, 8, 0, 60);
      switch (i)
      {
         case 0: smb_put32(h + 20, 0xfffffff8u); break;
         case 1: smb_put32(h + 20, 8); break;
         case 2: smb_put32(h + 20, 155); break;
         case 3: smb_put32(h + 20, (uint32_t)s.n + 8); break;
         case 4: smb_put32(h + 20, (uint32_t)s.n & ~7u); break;
         case 5: s.out[s.last] = 0xfd; break;
         case 6: s.n = s.last + 63; break;
      }
      script_send(&s);
      if (i == 4)       /* the frame ends where the next would start */
         shutdown(s.fd, SHUT_WR);
      CHECK(rsmb_stat(s.c, "a", &st) == -1, "a frame that does not add up is refused");
      script_close(&s);
   }
   /* a CREATE's reply too short for a file */
   script_open(&s, 10);
   script_reply(&s, SMB2_CREATE, 7, 0, 60);
   script_reply(&s, SMB2_CLOSE, 8, 0, 60);
   script_send(&s);
   CHECK(rsmb_stat(s.c, "a", &st) == -1, "a short CREATE reply is refused");
   script_close(&s);
   script_open(&s, 10);
   script_reply(&s, SMB2_CREATE, 7, 0, 60);
   script_reply(&s, SMB2_CLOSE, 8, invalid, 60);
   script_send(&s);
   CHECK(rsmb_stat(s.c, "a", &st) == -1, "and names no file to close");
   SENT(&s, "[oc]");
   script_close(&s);

   /* a file opened with its content */
   for (i = 0; i < 9; i++)
   {
      /* whole; empty; data past the frame; before its place; more than
       * was asked for; refused; in a frame of its own; CREATE's after it;
       * a large one, for more credits */
      static const size_t lens[] = { 5, 0, 0, 0, 0, 0, 5, 0, 5 };
      struct rsmb_file *f;
      const uint8_t    *data;
      size_t            len;
      int               error, wide = i == 8;
      uint8_t          *h;
      script_open(&s, wide ? 40 : 10);
      s.c->chains   = 1;
      s.c->max_read = wide ? 300000 : 65536;
      s.c->io_size  = wide ? 1 << 20 : 65536;
      if (i != 7)
      {
         script_reply(&s, SMB2_CREATE, 7, 0, 88);
         if (i == 6)
            script_send(&s);
      }
      h = script_reply(&s, SMB2_READ, 8, i == 1 ? STATUS_END_OF_FILE : i == 5 ? invalid : 0, i == 1 || i == 5 ? 9 : 16 + 5);
      if (i != 1 && i != 5)
      {
         h[64 + 2] = i == 3 ? 70 : 80;
         smb_put32(h + 64 + 4, i == 2 ? 6 : i == 4 ? 65537 : 5);
         memcpy(h + 80, "hello", 5);
      }
      script_send(&s);
      if (i == 7)
      {
         script_reply(&s, SMB2_CREATE, 7, 0, 88);
         script_send(&s);
      }
      f = rsmb_open_read(s.c, "a", &st, &data, &len, &error);
      CHECK(f && !error && st.size == 4321 && len == lens[i]
            && (!len || (data && !memcmp(data, "hello", 5))), "what came with it");
      if (!f || len != lens[i])
         printf("[FAIL] open_read %u: %u\n", i, (unsigned)len);
      /* its CLOSE is answered when something else is */
      rsmb_close_later(s.c, f);
      CHECK(!len || !memcmp(data, "hello", 5), "it is there still");
      {
         unsigned after = wide ? 7 + 1 + 5 : 9;
         script_reply(&s, SMB2_CLOSE, after, 0, 60);
         script_send(&s);
         script_reply(&s, SMB2_CREATE, after + 1, 0, 88);
         script_reply(&s, SMB2_CLOSE, after + 2, 0, 60);
         script_send(&s);
      }
      CHECK(rsmb_stat(s.c, "a", &st) == 0, "a stat after it");
      SENT(&s, "[or]c[oc]");
      script_close(&s);
   }
   script_open(&s, 10);
   {
      const uint8_t *data;
      size_t         len;
      int            error;
      s.c->max_read = 65536;
      script_reply(&s, SMB2_CREATE, 7, STATUS_OBJECT_NAME_NOT_FOUND, 9);
      script_reply(&s, SMB2_READ, 8, STATUS_OBJECT_NAME_NOT_FOUND, 9);
      script_send(&s);
      CHECK(!rsmb_open_read(s.c, "a", &st, &data, &len, &error) && error == -ENOENT && !len, "no file");
   }
   script_close(&s);

   /* a file in one message */
   for (i = 0; i < 7; i++)
   {
      static const int rcs[] = { 0, 1, 1, -ENOENT, -ENOSYS, -1, -1 };
      uint8_t *h, *to;
      script_open(&s, 10);
      s.c->max_write = 65536;
      s.c->chains    = 1;
      to = rsmb_put_begin(s.c, "d/a", 5);
      memcpy(to, "hello", 5);
      if (i == 3)
         for (h = NULL; !h || s.n < 200; )
            h = script_reply(&s, SMB2_CREATE, 7 + (s.n > 0) + (s.n > 80), STATUS_OBJECT_PATH_NOT_FOUND, 9);
      else
      {
         script_reply(&s, SMB2_CREATE, 7, 0, 88);
         h = script_reply(&s, SMB2_WRITE, 8, i == 5 ? invalid : 0, 16);
         smb_put32(h + 64 + 4, i == 4 ? 3 : 5);
         h = script_reply(&s, SMB2_CLOSE, 9, i == 6 ? invalid : 0, i == 2 ? 24 : 60);
         if (i == 0 || i == 2 || i == 4)
            h[64 + 2] = 1;
         if (i != 2)
         {
            smb_put64(h + 64 + 24, (uint64_t)11644473600u * 10000000u + 70000001u);
            smb_put64(h + 64 + 48, 5);
         }
      }
      script_send(&s);
      if (i == 6)
      {
         script_reply(&s, SMB2_CLOSE, 10, invalid, 9);
         script_send(&s);
      }
      memset(&st, 0, sizeof(st));
      CHECK(rsmb_put_end(s.c, &st) == rcs[i], "a put comes to what it is told");
      if (!i)
         CHECK(st.size == 5 && st.mtime == 7 && st.mtime_nsec == 100, "and says what the file is");
      SENT(&s, i == 6 ? "[owc]c" : "[owc]");
      script_close(&s);
   }

   /* what a copy is told that is not so */
   for (i = 0; i < 5; i++)
   {
      uint8_t *h;
      script_open(&s, 10);
      script_reply(&s, SMB2_CREATE, 7, 0, 88);
      h = script_reply(&s, SMB2_IOCTL, 8, 0, 80);
      smb_put32(h + 64 + 32, i == 0 ? 0xfffffff0u : i == 1 ? 64 : 112);
      smb_put32(h + 64 + 36, i == 2 ? 23 : 32);
      if (i > 2)
         s.n -= i == 3 ? 60 : 20;     /* cut off before the key, or in it */
      script_send(&s);
      script_reply(&s, SMB2_CLOSE, 9, 0, 60);
      script_send(&s);
      CHECK(rsmb_copy(s.c, "a", "b") == -ENOSYS, "a key that is not there is no copy");
      SENT(&s, "[oi]c");
      script_close(&s);
   }
}

/* A connection that failed a request is not used for another: a late
 * answer would be taken for the next one's */
static void test_dropped(void)
{
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      /* it ends; it says nothing in time; it says what is no frame */
      struct script    s;
      struct rsmb_stat st;
      retro_time_t     start;
      script_open(&s, 10);
      socket_set_block(s.c->fd, false);
      s.c->connected  = 1;
      s.c->session_id = 99;
      memset(s.c->session_key, 1, 16);
      if (!i)
         shutdown(s.fd, SHUT_WR);
      else if (i == 2 && write(s.fd, "\1\2\3\4", 4) != 4)
         failures++;
      CHECK(rsmb_stat(s.c, "a", &st) < 0, "no answer");
      CHECK(rsmb_get_fd(s.c) < 0 && !s.c->connected && !s.c->session_key[0], "and it is over");
      start = cpu_features_get_time_usec();
      CHECK(rsmb_stat(s.c, "a", &st) < 0 && rsmb_unlink(s.c, "a") < 0, "for all that follows");
      CHECK(cpu_features_get_time_usec() - start < 500000, "at once");
      CHECK(rsmb_get_session(s.c) == 99, "which one it was is known");
      CHECK(rsmb_was_cut(s.c) == (i != 2), "and that it was there");
      script_close(&s);
   }
   /* in the middle of what is read, that goes straight to its place */
   {
      static uint8_t    data[3000];
      struct script     s;
      struct rsmb_file *f = (struct rsmb_file*)calloc(1, sizeof(*f));
      uint8_t          *h;
      script_open(&s, 10);
      s.c->connected = 1;
      memset(f->fid, 0xab, 16);
      f->size = 3000;
      h       = script_reply(&s, SMB2_READ, 7, 0, 16 + 3000);
      smb_put16(h + 64, 17);
      h[64 + 2] = 80;
      smb_put32(h + 64 + 4, 3000);
      s.n    -= 1000;
      script_send(&s);
      shutdown(s.fd, SHUT_WR);
      CHECK(rsmb_read(s.c, f, data, 3000) < 0, "not all of it");
      CHECK(rsmb_get_fd(s.c) < 0 && rsmb_was_cut(s.c), "and it is over");
      free(f);
      script_close(&s);
   }
}

/* Writes that are not waited for one by one */
static void test_write_ahead(void)
{
   /* which are answered first, what is wrong, what is said of it, and the
    * credits at first */
   static const struct { const char *order; int bad; int rc; int credits; } t[] = {
      { "12345", 0, 0, 10 }, { "53142", 0, 0, 10 }, { "192345", 0, 0, 10 },
      { "12345", 0, 0, 1 },        /* each has to wait for its credit */
      { "12345", 1, -1, 10 },      /* a short one */
      { "12345", 2, -1, 10 },      /* one refused */
      { "12345", 3, -1, 10 },      /* one cut off */
      { "123",   4, -2, 10 } };    /* and then the connection ends */
   unsigned i, k, n;
   uint8_t  data[2300];
   for (i = 0; i < sizeof(data); i++)
      data[i] = (uint8_t)(i * 7 + (i >> 8));
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      struct script     s;
      struct rsmb_file *f = (struct rsmb_file*)calloc(1, sizeof(*f));
      size_t            at = 0;
      int               rc;
      script_open(&s, t[i].credits);
      s.c->max_write = 500;
      memset(f->fid, 0xab, 16);
      f->offset      = 100;
      f->ra_len      = 9;
      for (k = 0; t[i].order[k]; k++)
      {
         unsigned which = (unsigned)(t[i].order[k] - '1');
         int      bad   = which == 1 ? t[i].bad : 0;
         uint8_t *h     = script_reply(&s, SMB2_WRITE, 7 + which, bad == 2 ? 0xc000007fu : 0,
               bad == 2 ? 9 : 16);
         smb_put32(h + 64 + 4, bad == 1 ? 499 : which == 4 ? 300 : 500);
         if (bad == 3)
            s.n -= 8;
         script_send(&s);
      }
      if (t[i].bad == 4)
         shutdown(s.fd, SHUT_WR);
      for (n = 0; at < sizeof(data); n++)
      {
         size_t   len = sizeof(data) - at;
         uint8_t *to  = rsmb_write_place(s.c, f, &len);
         if (!to)
            break;
         memcpy(to, data + at, len);
         if (rsmb_write_send(s.c, f, len) != 0)
            break;
         at += len;
      }
      rc = rsmb_write_wait(s.c);
      if (rc != t[i].rc || (!rc && at != sizeof(data)) || s.c->behinds || f->ra_len)
      {
         printf("[FAIL] ahead %u: %d, %u of it\n", i, rc, (unsigned)at);
         failures++;
      }
      CHECK(rsmb_write_wait(s.c) == 0, "it is said once");
      if (!rc)
      {
         const uint8_t *p = s.got;
         CHECK(n == 5 && f->offset == 2400 && f->size == 2400, "in five, and where it is then");
         SENT(&s, "wwwww");
         for (k = 0; k < 5; k++, p += 4 + 64 + 48 + 500)
            CHECK(smb_get64(p + 68 + 8) == 100 + 500 * k
                  && smb_get32(p + 68 + 4) == (k == 4 ? 300u : 500u)
                  && !memcmp(p + 68 + 48, data + 500 * k, k == 4 ? 300 : 500), "each at its place");
      }
      free(f);
      script_close(&s);
   }
   /* one refused, and closed without having asked */
   for (i = 0; i < 2; i++)
   {
      struct script     s;
      struct rsmb_file *f = (struct rsmb_file*)calloc(1, sizeof(*f));
      size_t            len = 5;
      uint8_t          *h;
      script_open(&s, 10);
      memset(f->fid, 0xab, 16);
      h = script_reply(&s, SMB2_WRITE, 7, i ? 0xc000007fu : 0, 16);
      smb_put32(h + 64 + 4, 5);
      script_send(&s);
      script_reply(&s, SMB2_CLOSE, 8, 0, 60);
      script_send(&s);
      memcpy(rsmb_write_place(s.c, f, &len), "hello", 5);
      CHECK(rsmb_write_send(s.c, f, 5) == 0, "sent");
      CHECK((rsmb_close(s.c, f) == 0) == !i, "closing says so");
      SENT(&s, "wc");
      script_close(&s);
   }
   /* refused, and then one by one; no answer, and then not */
   for (i = 0; i < 2; i++)
   {
      struct script     s;
      struct rsmb_file *f = (struct rsmb_file*)calloc(1, sizeof(*f));
      script_open(&s, 10);
      s.c->max_write = 500;
      memset(f->fid, 0xab, 16);
      for (k = 0; k < 4; k++)
      {
         uint8_t *h = script_reply(&s, SMB2_WRITE, 7 + k, k ? 0 : 0xc000009au, 16);
         smb_put32(h + 64 + 4, 500);
         if (!i)
            script_send(&s);
      }
      if (i)
         shutdown(s.fd, SHUT_WR);
      CHECK(rsmb_write(s.c, f, data, 1000) == (i ? -1 : 1000), "written or not");
      CHECK(f->offset == (i ? 0u : 1000u), "and where it is");
      SENT(&s, i ? "ww" : "wwww");
      free(f);
      script_close(&s);
   }
}
#endif

int main(void)
{
   network_init();
   test_bad_entries();
   test_good_page();
   test_failed_page();
   test_query_replies();
   test_utf16();
   test_span();
   test_page_size();
   test_share_names();
#ifndef _WIN32
   test_tree_connect();
   test_chains();
   test_write_ahead();
   test_dropped();
#endif
   test_cancelled_transport();
   if (failures)
   {
      printf("smb_dir_bounds_test: %d failure(s)\n", failures);
      return 1;
   }
   printf("[pass] smb_dir_bounds_test\n");
   return 0;
}
