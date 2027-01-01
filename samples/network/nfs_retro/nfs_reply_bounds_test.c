/* net_nfs3.c's reply parsers against short and hostile replies, with
 * no server: the file is included so its static decoders are called
 * on crafted buffers. Each reply sits at the very end of its own
 * allocation, so a read past it is caught under ASan, and the walks
 * over server-sent counts are held to a CPU-time bound. */
#include "../../../libretro-common/net/net_nfs3.c"

#include <stdio.h>
#include <time.h>

static int failures;

#define CHECK(cond, what) do { if (!(cond)) { \
   printf("[FAIL] %s (line %d)\n", what, __LINE__); failures++; } } while (0)

/* A reply filled into a buffer of exactly its size, so the octet
 * after its end is outside the allocation. */
struct reply
{
   uint8_t *mem;
   size_t   len;
   size_t   fill;
};

static void reply_init(struct reply *r, size_t len)
{
   r->mem  = (uint8_t*)malloc(len ? len : 1);
   r->len  = len;
   r->fill = 0;
}

static void reply_u32(struct reply *r, uint32_t v)
{
   if (r->len - r->fill < 4)
      return;
   r->mem[r->fill++] = (uint8_t)(v >> 24);
   r->mem[r->fill++] = (uint8_t)(v >> 16);
   r->mem[r->fill++] = (uint8_t)(v >> 8);
   r->mem[r->fill++] = (uint8_t)v;
}

static void reply_bytes(struct reply *r, uint8_t v, size_t n)
{
   while (n-- && r->fill < r->len)
      r->mem[r->fill++] = v;
}

static void reply_xdr(struct reply *r, struct xdr *x)
{
   x->p    = r->mem;
   x->end  = r->mem + r->len;
   x->fail = 0;
}

/* a walk bounded by the bytes received finishes at once; one that
 * spins on a count of 2^32 takes seconds */
#define CPU_BOUND (CLOCKS_PER_SEC / 4)

static void test_nfs4_res(void)
{
   struct reply r;
   struct xdr   x;
   reply_init(&r, 4);
   reply_u32(&r, OP_GETATTR);
   reply_xdr(&r, &x);
   CHECK(nfs4_res(&x) != NFS3_OK, "result cut after its opnum is not NFS4_OK");
   CHECK(nfs4_res(&x) != NFS3_OK, "result past the end is not NFS4_OK");
   free(r.mem);
}

static void test_fattr(void)
{
   struct reply    r;
   struct xdr      x;
   struct rnfs_stat st;
   clock_t         t;
   int             ret;

   /* bitmap count of 2^32 - 1 in a reply of three words */
   reply_init(&r, 12);
   reply_u32(&r, 0xFFFFFFFFu);
   reply_u32(&r, FATTR4_W0_TYPE);
   reply_u32(&r, 0);
   reply_xdr(&r, &x);
   t   = clock();
   ret = nfs4_get_fattr(&x, &st);
   t   = clock() - t;
   CHECK(ret == -1, "fattr4 with a bitmap count past the reply fails");
   CHECK(t < CPU_BOUND, "fattr4 bitmap walk stops at the end of the reply");
   free(r.mem);

   /* a whole one: dir, size, mtime */
   reply_init(&r, 4 * 3 + 4 + 24);
   reply_u32(&r, 2);
   reply_u32(&r, FATTR4_W0_TYPE | FATTR4_W0_SIZE);
   reply_u32(&r, FATTR4_W1_TIME_MODIFY);
   reply_u32(&r, 24);
   reply_u32(&r, NF4DIR);
   reply_u32(&r, 0); reply_u32(&r, 0x1234);
   reply_u32(&r, 0); reply_u32(&r, 77); reply_u32(&r, 123456789);
   reply_xdr(&r, &x);
   CHECK(nfs4_get_fattr(&x, &st) == 0, "whole fattr4 decodes");
   CHECK(st.is_dir && st.size == 0x1234 && st.mtime == 77
         && st.mtime_nsec == 123456789, "fattr4 values");
   free(r.mem);

   /* a fattr3: its 21 words numbered, mtime being the 18th and 19th */
   reply_init(&r, 4 * 21);
   reply_u32(&r, NF3DIR);
   for (ret = 2; ret <= 21; ret++)
      reply_u32(&r, (uint32_t)ret);
   reply_xdr(&r, &x);
   xdr_get_fattr(&x, &st);
   CHECK(!x.fail && st.is_dir && st.size == (((uint64_t)6 << 32) | 7)
         && st.mtime == 18 && st.mtime_nsec == 19, "fattr3 values");
   free(r.mem);
}

/* OPEN4resok: stateid, change_info, rflags, attrset, delegation */
static void open_head(struct reply *r)
{
   reply_bytes(r, 0x5A, 16);
   reply_u32(r, 1); reply_u32(r, 0); reply_u32(r, 1); reply_u32(r, 0); reply_u32(r, 2);
   reply_u32(r, 2);                     /* rflags: CONFIRM */
}

static void test_open_res(void)
{
   struct reply r;
   struct xdr   x;
   uint8_t      sid[16], keep[16];
   uint32_t     rflags = 0;
   clock_t      t;
   int          ret;
   memset(keep, 0xAA, sizeof(keep));

   /* attrset count of 2^32 - 1, reply ends after it */
   reply_init(&r, 16 + 24 + 4);
   open_head(&r);
   reply_u32(&r, 0xFFFFFFFFu);
   reply_xdr(&r, &x);
   memcpy(sid, keep, 16);
   t   = clock();
   ret = nfs4_open_res(&x, sid, &rflags);
   t   = clock() - t;
   CHECK(ret == -1, "OPEN with an attrset count past the reply fails");
   CHECK(t < CPU_BOUND, "OPEN attrset walk stops at the end of the reply");
   CHECK(!memcmp(sid, keep, 16), "failed OPEN leaves the stateid alone");
   free(r.mem);

   /* reply ends where the delegation type should be */
   reply_init(&r, 16 + 24 + 8);
   open_head(&r);
   reply_u32(&r, 1); reply_u32(&r, 0);
   reply_xdr(&r, &x);
   memcpy(sid, keep, 16);
   CHECK(nfs4_open_res(&x, sid, &rflags) == -1, "OPEN cut before its delegation fails");
   CHECK(!memcmp(sid, keep, 16), "OPEN cut before its delegation leaves the stateid alone");
   free(r.mem);

   /* reply ends inside the stateid */
   reply_init(&r, 8);
   reply_bytes(&r, 0x5A, 8);
   reply_xdr(&r, &x);
   memcpy(sid, keep, 16);
   CHECK(nfs4_open_res(&x, sid, &rflags) == -1, "OPEN cut inside its stateid fails");
   CHECK(!memcmp(sid, keep, 16), "OPEN cut inside its stateid leaves the stateid alone");
   free(r.mem);

   /* a delegation granted though none was asked for */
   reply_init(&r, 16 + 24 + 8);
   open_head(&r);
   reply_u32(&r, 0); reply_u32(&r, 1);
   reply_xdr(&r, &x);
   CHECK(nfs4_open_res(&x, sid, &rflags) == -1, "OPEN with a delegation is refused");
   free(r.mem);

   /* whole */
   reply_init(&r, 16 + 24 + 12);
   open_head(&r);
   reply_u32(&r, 1); reply_u32(&r, 0); reply_u32(&r, 0);
   reply_xdr(&r, &x);
   memcpy(sid, keep, 16);
   CHECK(nfs4_open_res(&x, sid, &rflags) == 0, "whole OPEN result decodes");
   CHECK(sid[0] == 0x5A && sid[15] == 0x5A && rflags == 2, "OPEN stateid and rflags");
   CHECK(x.p == x.end, "OPEN result consumed exactly");
   free(r.mem);

   /* OPEN_CONFIRM's stateid, cut short */
   reply_init(&r, 12);
   reply_bytes(&r, 0x33, 12);
   reply_xdr(&r, &x);
   memcpy(sid, keep, 16);
   CHECK(nfs4_get_stateid(&x, sid) == -1, "stateid cut short fails");
   CHECK(!memcmp(sid, keep, 16), "stateid cut short leaves the stateid alone");
   free(r.mem);
}

static void test_readdir_take(void)
{
   struct reply    r;
   struct xdr      x;
   struct rnfs_dir d;
   memset(&d, 0, sizeof(d));
   d.buf     = (uint8_t*)malloc(NFS3_MAX_IO);
   d.buf_len = 99;
   memset(d.cookieverf, 0x77, sizeof(d.cookieverf));

   /* reply ends inside the cookie verifier */
   reply_init(&r, 4);
   reply_bytes(&r, 0x11, 4);
   reply_xdr(&r, &x);
   CHECK(rnfs_readdir_take(&d, &x) == -1, "READDIR cut inside its verifier fails");
   CHECK(d.buf_len == 99 && d.cookieverf[0] == 0x77,
         "failed READDIR leaves the page and verifier alone");
   free(r.mem);

   /* reply already failed before the verifier (status past the end) */
   reply_init(&r, 0);
   reply_xdr(&r, &x);
   xdr_get_u32(&x);
   CHECK(rnfs_readdir_take(&d, &x) == -1, "READDIR after a failed cursor fails");
   free(r.mem);

   /* verifier and an entry list */
   reply_init(&r, 8 + 12);
   reply_bytes(&r, 0x22, 8);
   reply_u32(&r, 1); reply_u32(&r, 2); reply_u32(&r, 3);
   reply_xdr(&r, &x);
   CHECK(rnfs_readdir_take(&d, &x) == 0, "whole READDIR page is taken");
   CHECK(d.cookieverf[0] == 0x22 && d.cookieverf[7] == 0x22, "READDIR verifier");
   CHECK(d.buf_len == 12 && d.buf_off == 0 && d.buf[11] == 3, "READDIR entry list");
   free(r.mem);
   free(d.buf);
}

/* One READDIRPLUS entry list on @d as received, read from the start. */
static void dir_page(struct rnfs_dir *d, struct reply *r)
{
   memset(d, 0, sizeof(*d));
   d->buf     = r->mem;
   d->buf_len = r->fill;
}

/* A READDIRPLUS entry named a.bin, without attributes or handle. */
static void reply_entry(struct reply *r)
{
   reply_u32(r, 1);                     /* value_follows */
   reply_u32(r, 0); reply_u32(r, 7);    /* fileid */
   reply_u32(r, 5);
   if (r->len - r->fill >= 8)
   {
      memcpy(r->mem + r->fill, "a.bin\0\0\0", 8);
      r->fill += 8;
   }
   reply_u32(r, 0); reply_u32(r, 1);    /* cookie */
   reply_u32(r, 0);                     /* no attributes */
   reply_u32(r, 0);                     /* no handle */
}

/* A server would answer the second from what it told the first */
static void test_first_request(void)
{
   struct rnfs_ctx *a = rnfs_new();
   struct rnfs_ctx *b = rnfs_new();
   CHECK(a && b && a->xid != b->xid, "two clients number their requests apart");
   rnfs_free(a);
   rnfs_free(b);
}

/* The end of a listing against a page that fails to arrive or comes
 * malformed: only the end is not a read error. The context was never
 * connected, so asking it for the next page fails at once. */
static void test_readdir_pages(void)
{
   struct rnfs_ctx *c = rnfs_new();
   struct rnfs_dir  d;
   struct reply     r;
   const struct rnfs_dirent *e;
   if (!c)
   {
      CHECK(0, "context");
      return;
   }

   /* an entry, then the list's end with eof set */
   reply_init(&r, 40 + 8);
   reply_entry(&r);
   reply_u32(&r, 0); reply_u32(&r, 1);
   dir_page(&d, &r);
   e = rnfs_readdir(c, &d);
   CHECK(e && !strcmp(e->name, "a.bin"), "entry is read");
   CHECK(rnfs_readdir(c, &d) == NULL && rnfs_dir_ended(&d),
         "the end of the listing is not an error");
   free(r.mem);

   /* an entry, then eof clear and the next page fails */
   reply_init(&r, 40 + 8);
   reply_entry(&r);
   reply_u32(&r, 0); reply_u32(&r, 0);
   dir_page(&d, &r);
   e = rnfs_readdir(c, &d);
   CHECK(e && !strcmp(e->name, "a.bin"), "first page is read");
   CHECK(rnfs_readdir(c, &d) == NULL, "listing stops at the failed page");
   CHECK(!rnfs_dir_ended(&d), "a failed page is a read error");
   free(r.mem);

   /* an entry cut inside its fileid */
   reply_init(&r, 8);
   reply_u32(&r, 1); reply_u32(&r, 0);
   dir_page(&d, &r);
   CHECK(rnfs_readdir(c, &d) == NULL && !rnfs_dir_ended(&d),
         "an entry cut short is a read error");
   free(r.mem);

   /* the list's end with its eof word missing */
   reply_init(&r, 4);
   reply_u32(&r, 0);
   dir_page(&d, &r);
   CHECK(rnfs_readdir(c, &d) == NULL && !rnfs_dir_ended(&d),
         "an end cut short is a read error");
   free(r.mem);

   /* a page cut inside its first value_follows */
   reply_init(&r, 2);
   reply_bytes(&r, 0, 2);
   dir_page(&d, &r);
   CHECK(rnfs_readdir(c, &d) == NULL && !rnfs_dir_ended(&d),
         "a page cut short is a read error");
   free(r.mem);

   rnfs_free(c);
}

static void test_opaque_and_sequence(void)
{
   static struct rnfs_ctx c;
   struct reply r;
   struct xdr   x;
   size_t       len = 1;

   /* a length near 2^32 whose pad would wrap a 32-bit sum */
   reply_init(&r, 8);
   reply_u32(&r, 0xFFFFFFFDu);
   reply_u32(&r, 0);
   reply_xdr(&r, &x);
   CHECK(xdr_get_opaque(&x, &len) == NULL && x.fail && len == 0,
         "opaque longer than the reply fails");
   free(r.mem);

   /* SEQUENCE answered OK, reply ends inside its session id */
   reply_init(&r, 8 + 8);
   reply_u32(&r, OP_SEQUENCE);
   reply_u32(&r, NFS3_OK);
   reply_bytes(&r, 0, 8);
   reply_xdr(&r, &x);
   CHECK(nfs4_sequence_res(&x, &c, 0) != NFS3_OK, "SEQUENCE cut inside its session id fails");
   CHECK(x.p <= x.end, "cursor stays inside the reply");
   free(r.mem);
}

#ifndef _WIN32
#include <unistd.h>
#include <sys/socket.h>

/* A 4.1 server that has said what it will say: its replies are written
 * before the call, and what it was sent is read after */
struct script
{
   struct rnfs_ctx *c;
   int              fd;
   uint8_t          out[2048];
   struct xdr       x;
   uint32_t         xid;
   uint32_t         seq;
   uint8_t          got[8192];
};

static void script_open(struct script *s)
{
   int fds[2];
   memset(s, 0, sizeof(*s));
   s->c = rnfs_new();
   if (!s->c || socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0)
   {
      printf("[FAIL] no socket pair\n");
      exit(1);
   }
   socket_nonblock(fds[0]);
   s->c->fd           = fds[0];
   s->fd              = fds[1];
   s->c->timeout      = 1;
   s->c->connected    = 1;
   s->c->version      = 4;
   s->c->minor        = 1;
   s->c->have_session = 1;
   s->c->slots        = 1;
   s->c->max_ops      = 16;
   s->c->max_request  = 1 << 20;
   s->c->root.len     = 4;
   s->xid             = s->c->xid;
}

static void script_close(struct script *s)
{
   close(s->fd);
   rnfs_free(s->c);
}

/* A reply's head, up to the results after a SEQUENCE */
static void script_reply(struct script *s, uint32_t status, unsigned results)
{
   struct xdr *x = &s->x;
   uint8_t     zero[16];
   memset(zero, 0, sizeof(zero));
   x->p = s->out + 4; x->end = s->out + sizeof(s->out); x->fail = 0;
   xdr_u32(x, ++s->xid);
   xdr_u32(x, 1); xdr_u32(x, 0);                  /* REPLY, accepted */
   xdr_u32(x, 0); xdr_u32(x, 0); xdr_u32(x, 0);   /* no verifier, success */
   xdr_u32(x, status);
   xdr_u32(x, 0);                                 /* tag */
   xdr_u32(x, results + 1);
   xdr_u32(x, OP_SEQUENCE); xdr_u32(x, 0);
   memcpy(x->p, zero, 16); x->p += 16;
   xdr_u32(x, ++s->seq); xdr_u32(x, 0); xdr_u32(x, 0); xdr_u32(x, 0); xdr_u32(x, 0);
}

static void script_ok(struct script *s, uint32_t op, unsigned n)
{
   while (n--)
   {
      xdr_u32(&s->x, op);
      xdr_u32(&s->x, 0);
   }
}

static void script_open_ok(struct script *s)
{
   struct xdr *x = &s->x;
   script_ok(s, OP_OPEN, 1);
   memset(x->p, 0x5a, 16); x->p += 16;            /* stateid */
   xdr_u32(x, 1); xdr_u64(x, 1); xdr_u64(x, 2);   /* change_info */
   xdr_u32(x, 0);                                 /* rflags */
   xdr_u32(x, 0);                                 /* attrset */
   xdr_u32(x, 0);                                 /* no delegation */
   script_ok(s, OP_GETFH, 1);
   xdr_opaque(x, "file", 4);
}

static void script_written(struct script *s, uint32_t count)
{
   script_ok(s, OP_WRITE_OP, 1);
   xdr_u32(&s->x, count); xdr_u32(&s->x, 2); xdr_u64(&s->x, 9);
}

static void script_attrs(struct script *s)
{
   struct xdr *x = &s->x;
   script_ok(s, OP_GETATTR, 1);
   xdr_u32(x, 2); xdr_u32(x, FATTR4_W0_TYPE | FATTR4_W0_SIZE); xdr_u32(x, FATTR4_W1_TIME_MODIFY);
   xdr_u32(x, 4 + 8 + 12);
   xdr_u32(x, 1); xdr_u64(x, 5); xdr_u64(x, 77); xdr_u32(x, 88);
}

static void script_send(struct script *s, size_t cut)
{
   uint32_t n = (uint32_t)(s->x.p - s->out) - 4 - (uint32_t)cut;
   s->x.p     = s->out;
   xdr_u32(&s->x, 0x80000000u | n);
   if (write(s->fd, s->out, n + 4) != (ssize_t)(n + 4))
      printf("[FAIL] script\n"), failures++;
}

/* The calls that were made, by the operations in them after SEQUENCE's
 * and the way there */
static unsigned script_sent(struct script *s, uint32_t *ops, unsigned max)
{
   ssize_t  got = recv(s->fd, s->got, sizeof(s->got), MSG_DONTWAIT);
   size_t   at  = 0;
   unsigned n   = 0;
   while (got > 0 && at + 4 <= (size_t)got && n < max)
   {
      const uint8_t *p = s->got + at;
      ops[n++] = rnfs_peek_u32(p + RNFS_RPC_HEAD + 8);
      at      += 4 + (rnfs_peek_u32(p) & 0x7fffffff);
   }
   return n;
}

static void test_put(void)
{
   struct script    s;
   struct rnfs_stat st;
   uint32_t         ops[4];
   unsigned         i;
   uint8_t         *to;

   for (i = 0; i < 9; i++)
   {
      /* done; short; the state not known by that name; no space; no
       * directory; a delegation; cut off in the attributes; not closed;
       * replied with nothing after the OPEN */
      static const int rcs[]    = { 0, 1, 1, -1, -1, 1, 1, 1, 1 };
      static const int closes[] = { 0, 0, 1, 1, 0, 0, 0, 1, 0 };
      static const int nots[]   = { 0, 0, 1, 0, 0, 1, 0, 1, 1 };
      script_open(&s);
      to = rnfs_put_begin(s.c, "/d/a", 5);
      CHECK(to && to > s.c->tx && to < s.c->tx + s.c->buf_size, "content goes into the request");
      memcpy(to, "hello", 5);
      script_reply(&s, i == 2 ? NFS4ERR_BAD_STATEID : i == 3 ? 28 : i == 4 ? 2
            : i == 7 ? NFS4ERR_OLD_STATEID : 0, 7);
      script_ok(&s, OP_PUTFH, 1);
      if (i == 4)
      {
         xdr_u32(&s.x, OP_LOOKUP); xdr_u32(&s.x, 2);
      }
      else
      {
         script_ok(&s, OP_LOOKUP, 1);
         script_open_ok(&s);
         if (i == 5)
            xdr_u32(&s.x, 0);
         if (i == 2 || i == 3)
         {
            xdr_u32(&s.x, OP_WRITE_OP);
            xdr_u32(&s.x, i == 2 ? NFS4ERR_BAD_STATEID : 28);
         }
         else if (i != 8)
         {
            script_written(&s, i == 1 ? 3 : 5);
            script_attrs(&s);
            if (i == 7)
            {
               xdr_u32(&s.x, OP_CLOSE); xdr_u32(&s.x, NFS4ERR_OLD_STATEID);
            }
            else if (i != 6)
            {
               script_ok(&s, OP_CLOSE, 1);
               memset(s.x.p, 0, 16); s.x.p += 16;
            }
         }
      }
      if (i == 5)
      {
         /* the delegation's kind, four before what follows it: a write one */
         uint8_t *p = s.out + 4 + 9 * 4 + 11 * 4 + 4 * 4 + 2 * 4 + 16 + 20 + 8;
         p[3] = 2;
      }
      script_send(&s, i == 6 ? 8 : i == 8 ? 6 : 0);
      if (closes[i])
      {
         script_reply(&s, 0, 2);
         script_ok(&s, OP_PUTFH, 1);
         script_ok(&s, OP_CLOSE, 1);
         memset(s.x.p, 0, 16); s.x.p += 16;
         script_send(&s, 0);
      }
      memset(&st, 0, sizeof(st));
      {
         int rc = rnfs_put_end(s.c, &st);
         if (rc != rcs[i])
         {
            printf("[FAIL] put %u: %d, not %d\n", i, rc, rcs[i]);
            failures++;
         }
      }
      if (!i)
         CHECK(st.size == 5 && st.mtime == 77 && st.mtime_nsec == 88 && !st.is_dir, "what the file is");
      if (i == 3)
         CHECK(rnfs_get_status(s.c) == 28, "why it was not written, after the close");
      if (i == 4)
         CHECK(rnfs_get_status(s.c) == RNFS_STATUS_NOENT, "no directory");
      if (script_sent(&s, ops, 4) != 1u + (unsigned)closes[i] || ops[0] != 8)
      {
         printf("[FAIL] put %u: calls\n", i);
         failures++;
      }
      if ((rnfs_put_begin(s.c, "/d/a", 5) == NULL) != nots[i])
      {
         printf("[FAIL] put %u: asked again or not\n", i);
         failures++;
      }
      script_close(&s);
   }

   /* what does not go in one */
   script_open(&s);
   CHECK(!rnfs_put_begin(s.c, "/", 5), "the root is no file");
   s.c->max_request = 400;
   CHECK(!rnfs_put_begin(s.c, "a", 400), "more than the session takes");
   CHECK(rnfs_put_begin(s.c, "a", 4) != NULL, "and what it does");
   s.c->max_ops = 7;
   CHECK(rnfs_put_begin(s.c, "a", 4) != NULL, "as many operations as it takes");
   s.c->max_ops = 6;
   CHECK(!rnfs_put_begin(s.c, "a", 4), "more operations than it takes");
   s.c->max_request = 1 << 20;
   s.c->max_ops     = 16;
   s.c->minor       = 0;
   CHECK(!rnfs_put_begin(s.c, "a", 5), "4.0 has no current state");
   script_close(&s);

   /* a connection that went while it was idle is found out before
    * something is changed over it, and one that did not is kept */
   script_open(&s);
   script_reply(&s, 0, 2);
   script_ok(&s, OP_PUTFH, 1);
   script_ok(&s, OP_REMOVE, 1);
   xdr_u32(&s.x, 1); xdr_u64(&s.x, 1); xdr_u64(&s.x, 2);
   CHECK(rnfs_ready(s.c) == 0 && s.c->fd >= 0, "idle and there");
   script_send(&s, 0);
   CHECK(rnfs_ready(s.c) == -1 && s.c->fd < 0, "something to read that was not asked for");
   script_close(&s);
   script_open(&s);
   shutdown(s.fd, SHUT_RDWR);
   CHECK(rnfs_unlink(s.c, "a") == -1 && s.c->fd < 0 && rnfs_get_status(s.c) == RNFS_STATUS_NONE, "gone");
   script_close(&s);
}

static void script_change(struct script *s)
{
   xdr_u32(&s->x, 1); xdr_u64(&s->x, 1); xdr_u64(&s->x, 2);
}

/* The reply of one that stops at @at with @with, 0 for one that does not */
static void script_same(struct script *s, unsigned at, uint32_t with)
{
   static const uint32_t ops[] = { OP_PUTFH, OP_CREATE, OP_PUTFH, OP_LOOKUP, OP_VERIFY,
      OP_SAVEFH, OP_PUTFH, OP_LINK, OP_SAVEFH, OP_RENAME, OP_REMOVE };
   unsigned k;
   script_reply(s, at == 12 ? 5 : with, at && at < 12 ? at : 11);
   for (k = 1; k <= 11; k++)
   {
      if (at == 12 && k == 3)
         break;
      xdr_u32(&s->x, ops[k - 1]);
      xdr_u32(&s->x, k == at ? with : 0);
      if (k == at)
         break;
      if (k == 2)
      {
         script_change(s);
         xdr_u32(&s->x, 2); xdr_u32(&s->x, 0); xdr_u32(&s->x, 2);
      }
      if (k == 8 || k == 10 || k == 11)
         script_change(s);
      if (k == 10)
         script_change(s);
   }
}

static void script_cleared(struct script *s)
{
   script_reply(s, 0, 3);
   script_ok(s, OP_PUTFH, 1);
   script_ok(s, OP_REMOVE, 1);
   script_change(s);
   script_send(s, 0);
}

/* A file replaced only as it is known: where the COMPOUND stops, what that
 * says, and that the lock it made is not left there */
static void test_same(void)
{
   /* the operation it stops at (0 for none), with what; then what is
    * returned and said, and whether there is something to clear away.
    * PUTFH 1, CREATE 2, PUTFH 3, LOOKUP 4, VERIFY 5, SAVEFH 6, PUTFH 7,
    * LINK 8, SAVEFH 9, RENAME 10, REMOVE 11 */
   static const struct { unsigned at; uint32_t with; int rc; uint32_t says; int clears; } t[] = {
      { 0, 0, 0, 0, 0 },          { 2, 17, -1, RNFS_STATUS_LOCKED, 0 },
      { 2, 13, 1, 13, 0 },        { 4, 2, -1, RNFS_STATUS_NOENT, 1 },
      { 5, 10027, -1, RNFS_STATUS_NOT_SAME, 1 }, { 5, 10032, 1, 10032, 1 },
      { 8, 17, -1, RNFS_STATUS_EXIST, 1 },       { 8, 10004, 1, 10004, 1 },
      { 10, 2, -1, 5, 2 },        { 10, 28, -1, 28, 2 },
      { 11, 66, 0, 0, 1 },        { 12, 0, -1, 0, 1 } };
   unsigned i, k;
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      struct script    s;
      struct rnfs_stat was;
      struct rnfs_fh   fh;
      uint32_t         sent[4];
      int              rc;
      script_open(&s);
      memset(&fh, 0, sizeof(fh));
      fh.len = 4;
      rnfs_dcache_put(s.c, "d/", &fh);
      memset(&was, 0, sizeof(was));
      /* 12: it says that it stopped, and nothing of where */
      script_same(&s, t[i].at, t[i].with);
      script_send(&s, 0);
      if (t[i].clears)
         script_cleared(&s);
      /* past rnfs_ready(), to which a reply that is there already is one
       * that was not asked for */
      rc = nfs4_same(s.c, "d/new", "d/a", "d/kept", "d/lock", &was);
      if (rc != t[i].rc || (t[i].at != 12 && rnfs_get_status(s.c) != t[i].says))
      {
         printf("[FAIL] same %u: %d, %u\n", i, rc, (unsigned)rnfs_get_status(s.c));
         failures++;
      }
      k = script_sent(&s, sent, 4);
      /* with a SEQUENCE: 11 and it; the lock, and the name it was given */
      if (     k != (t[i].clears ? 2u : 1u) || sent[0] != 12
            || (t[i].clears && sent[1] != 2u + (unsigned)t[i].clears))
      {
         printf("[FAIL] same %u: %u calls, %u and %u\n", i, k, (unsigned)sent[0], k > 1 ? (unsigned)sent[1] : 0);
         failures++;
      }
      script_close(&s);
   }
   {
      struct script    s;
      struct rnfs_stat was;
      memset(&was, 0, sizeof(was));
      script_open(&s);
      CHECK(rnfs_replace_same(s.c, "e/new", "d/a", NULL, "d/lock", &was) == 1, "in one directory");
      CHECK(rnfs_replace_same(s.c, "d/new", "d/a", "d/e/kept", "d/lock", &was) == 1, "and not below");
      CHECK(rnfs_replace_same(s.c, "d/new", "d/", NULL, "d/lock", &was) == 1, "with a name");
      s.c->max_ops = 11;
      CHECK(rnfs_replace_same(s.c, "d/new", "d/a", NULL, "d/lock", &was) == 1, "in as many operations as it takes");
      s.c->version = 3;
      CHECK(rnfs_replace_same(s.c, "d/new", "d/a", NULL, "d/lock", &was) == 1, "over NFSv4");
      script_close(&s);
   }
}

/* A server that is just back, or busy, puts it off. Before the lock is made
 * the same is asked for again; after, the lock is cleared away first: it
 * would be in the way of that as another device's. */
static void test_same_put_off(void)
{
   static const struct { unsigned at; uint32_t with; } t[] = {
      { 1, NFS4ERR_GRACE }, { 2, NFS4ERR_GRACE }, { 4, NFS4ERR_DELAY },
      { 5, NFS4ERR_DELAY }, { 8, NFS4ERR_DELAY }, { 10, NFS4ERR_GRACE } };
   unsigned i, k;
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      struct script    s;
      struct rnfs_stat was;
      struct rnfs_fh   fh;
      uint32_t         sent[4];
      int              rc;
      bool             clears = t[i].at > 2;
      script_open(&s);
      memset(&fh, 0, sizeof(fh));
      fh.len = 4;
      rnfs_dcache_put(s.c, "d/", &fh);
      memset(&was, 0, sizeof(was));
      script_same(&s, t[i].at, t[i].with);
      script_send(&s, 0);
      if (clears)
         script_cleared(&s);
      script_same(&s, 0, 0);
      script_send(&s, 0);
      rc = nfs4_same(s.c, "d/new", "d/a", "d/kept", "d/lock", &was);
      k  = script_sent(&s, sent, 4);
      if (     rc != 0 || k != (clears ? 3u : 2u) || sent[0] != 12 || sent[k - 1] != 12
            || (clears && sent[1] != (t[i].at == 10 ? 4u : 3u)))
      {
         printf("[FAIL] put off at %u: %d, %u calls\n", t[i].at, rc, k);
         failures++;
      }
      script_close(&s);
   }
}

/* A file opened with its content */
static void test_open_read(void)
{
   unsigned i;
   for (i = 0; i < 5; i++)
   {
      /* whole; empty; not there; cut off in the data, and then it goes
       * the long way, whose first step is refused; a directory, likewise */
      struct script     s;
      struct rnfs_stat  st;
      struct rnfs_file *f;
      const uint8_t    *data;
      size_t            len;
      script_open(&s);
      script_reply(&s, i == 2 ? 2 : i == 4 ? 21 : 0, 6);
      script_ok(&s, OP_PUTFH, 1);
      if (i == 2)
      {
         xdr_u32(&s.x, OP_LOOKUP); xdr_u32(&s.x, 2);
      }
      else
      {
         script_ok(&s, OP_LOOKUP, 1);
         script_ok(&s, OP_GETFH, 1);
         xdr_opaque(&s.x, "file", 4);
         script_attrs(&s);
         xdr_u32(&s.x, OP_READ);
         xdr_u32(&s.x, i == 4 ? 21 : 0);
         if (i != 4)
         {
            xdr_u32(&s.x, 1);
            xdr_opaque(&s.x, "hello", i == 1 ? 0 : 5);
         }
      }
      script_send(&s, i == 3 ? 4 : 0);
      if (i > 2)
      {
         script_reply(&s, 13, 2);
         script_ok(&s, OP_PUTFH, 1);
         xdr_u32(&s.x, OP_LOOKUP); xdr_u32(&s.x, 13);
         script_send(&s, 0);
      }
      f = rnfs_open_read(s.c, "/a", &st, &data, &len);
      CHECK((f != NULL) == (i < 2), "opened or not");
      if (f)
      {
         CHECK(st.size == 5 && st.mtime == 77 && st.mtime_nsec == 88, "what it is");
         CHECK(len == (i ? 0u : 5u) && (!len || !memcmp(data, "hello", 5)), "what came with it");
         CHECK(rnfs_tell(f) == (int64_t)len, "and where it goes on");
         rnfs_close(s.c, f);
      }
      if (i == 2)
         CHECK(rnfs_get_status(s.c) == RNFS_STATUS_NOENT, "not there");
      script_close(&s);
   }
}

/* The reply to a WRITE over NFSv3, and what the file is after it */
static void script_wcc(struct script *s, uint32_t status, int says, uint64_t size,
      uint32_t mtime, uint32_t count)
{
   struct xdr *x = &s->x;
   unsigned    i;
   x->p = s->out + 4; x->end = s->out + sizeof(s->out); x->fail = 0;
   xdr_u32(x, ++s->xid);
   xdr_u32(x, 1); xdr_u32(x, 0);
   xdr_u32(x, 0); xdr_u32(x, 0); xdr_u32(x, 0);
   xdr_u32(x, status);
   xdr_u32(x, 0);                                 /* nothing of before */
   xdr_u32(x, says ? 1 : 0);
   if (says)
   {
      for (i = 0; i < 5; i++)
         xdr_u32(x, 1);
      xdr_u64(x, size);
      for (i = 0; i < 10; i++)
         xdr_u32(x, 0);
      xdr_u32(x, mtime); xdr_u32(x, 5);
      xdr_u64(x, 0);
   }
   if (!status)
   {
      xdr_u32(x, count); xdr_u32(x, 2); xdr_u64(x, 9);
   }
   script_send(s, 0);
}

/* Writes that are not waited for one by one */
static void test_write_ahead(void)
{
   /* which are answered first; and what is wrong */
   static const struct { const char *order; int bad; int ok; } t[] = {
      { "12345", 0, 1 }, { "21435", 0, 1 }, { "192345", 0, 1 },
      { "12345", 1, 0 },           /* a short one */
      { "12345", 2, 0 },           /* one refused */
      { "12345", 3, 0 },           /* one whose SEQUENCE is */
      { "12345", 4, 0 },           /* one cut off before its count */
      { "123",   5, 0 } };         /* and then the connection ends */
   unsigned i, k, n;
   uint8_t  data[4500];
   for (i = 0; i < sizeof(data); i++)
      data[i] = (uint8_t)(i * 7 + (i >> 8));
   for (i = 0; i < sizeof(t) / sizeof(t[0]); i++)
   {
      struct script    s;
      struct rnfs_file f;
      size_t           at = 0;
      ssize_t          got;
      int              rc;
      script_open(&s);
      s.c->io_size = 1000;
      s.c->slots   = 2;
      memset(&f, 0, sizeof(f));
      f.fh.len = 4;
      f.opened = 1;
      f.offset = 100;
      f.ra_len = 9;
      for (k = 0; t[i].order[k]; k++)
      {
         unsigned which = (unsigned)(t[i].order[k] - '1');
         int      bad   = which == 1 ? t[i].bad : 0;
         s.xid = s.c->xid + which;
         script_reply(&s, bad == 2 ? 28 : bad == 3 ? 10052 : 0, 2);
         if (bad == 3)
         {
            s.x.p -= 40;
            xdr_u32(&s.x, 10052);
         }
         else
         {
            script_ok(&s, OP_PUTFH, 1);
            if (bad == 2)
            {
               xdr_u32(&s.x, OP_WRITE_OP); xdr_u32(&s.x, 28);
            }
            else
               script_written(&s, bad == 1 ? 999 : which == 4 ? 500 : 1000);
         }
         script_send(&s, bad == 4 ? 16 : 0);
      }
      if (t[i].bad == 5)
         shutdown(s.fd, SHUT_WR);
      for (n = 0; at < sizeof(data); n++)
      {
         size_t   len = sizeof(data) - at;
         uint8_t *to  = rnfs_write_place(s.c, &f, &len);
         if (!to)
            break;
         memcpy(to, data + at, len);
         if (rnfs_write_send(s.c, &f, len) != 0)
            break;
         at += len;
      }
      rc = rnfs_write_wait(s.c, &f);
      if ((rc == 0 && at == sizeof(data)) != t[i].ok || s.c->behinds || s.c->behind_failed || s.c->behind_slots || f.ra_len)
      {
         printf("[FAIL] ahead %u: %d, %u of it\n", i, rc, (unsigned)at);
         failures++;
      }
      CHECK((s.c->fd < 0) == (t[i].bad == 5), "the connection is kept unless it is lost");
      CHECK(rnfs_write_wait(s.c, &f) == 0, "it is said once");
      if (t[i].ok)
      {
         const uint8_t *p = s.got;
         CHECK(n == 5 && f.offset == 4600 && f.size == 4600, "in five, and where it is then");
         got = recv(s.fd, s.got, sizeof(s.got), MSG_DONTWAIT);
         CHECK(got == 5 * 176 + 4500, "that is all of it");
         for (k = 0; k < 5; k++, p += 176 + (k == 5 ? 500 : 1000))
         {
            unsigned slot = rnfs_peek_u32(p + 116);
            CHECK(rnfs_peek_u32(p + 164) == 100 + 1000 * k, "each at its place");
            CHECK(rnfs_peek_u32(p + 172) == (k == 4 ? 500u : 1000u)
                  && !memcmp(p + 176, data + 1000 * k, k == 4 ? 500 : 1000), "with its data");
            /* the second is answered first: what comes third is on its slot */
            CHECK(slot == (i == 1 ? (k == 1 || k == 2 || k == 4 ? (k != 4) : 0) : k & 1), "on a slot that is free");
         }
         CHECK(s.c->slot_seq[0] + s.c->slot_seq[1] == 5, "and numbered there");
      }
      script_close(&s);
   }
   /* NFSv3 says what the file is each time, the last not last */
   for (i = 0; i < 3; i++)
   {
      struct script    s;
      struct rnfs_file f;
      struct rnfs_stat st;
      script_open(&s);
      s.c->version      = 3;
      s.c->have_session = 0;
      s.c->io_size      = 1000;
      memset(&f, 0, sizeof(f));
      f.fh.len = 4;
      f.said   = 1;
      s.xid = s.c->xid + 1; script_wcc(&s, 0, 1, 2000, 71, 1000);
      s.xid = s.c->xid + 2; script_wcc(&s, i == 2 ? 28 : 0, i != 1, 2500, 72, 500);
      s.xid = s.c->xid; script_wcc(&s, 0, 1, 1000, 70, 1000);
      CHECK(rnfs_write_many(s.c, &f, data, 2500) == (i != 2), "over NFSv3");
      CHECK(f.offset == (i == 2 ? 0u : 2500u), "and where it is");
      if (i != 2)
      {
         struct rnfs_file *g = (struct rnfs_file*)malloc(sizeof(f));
         memcpy(g, &f, sizeof(f));
         memset(&st, 0, sizeof(st));
         CHECK(rnfs_close_stat(s.c, g, &st) == (i == 1), "said, unless one did not");
         CHECK(i == 1 || (st.size == 2500 && st.mtime == 72 && st.mtime_nsec == 5), "the latest of it");
      }
      script_close(&s);
   }
   /* one refused, and closed without having asked */
   for (i = 0; i < 2; i++)
   {
      struct script     s;
      struct rnfs_file *f = (struct rnfs_file*)calloc(1, sizeof(*f));
      size_t            len = 5;
      uint8_t          *to;
      script_open(&s);
      s.c->version      = 3;
      s.c->have_session = 0;
      f->fh.len = 4;
      script_wcc(&s, i ? 28 : 0, 1, 5, 1, 5);
      to = rnfs_write_place(s.c, f, &len);
      memset(to, 0xff, 8);
      CHECK(rnfs_write_send(s.c, f, 5) == 0, "sent");
      CHECK((rnfs_close(s.c, f) == 0) == !i, "closing says so");
      CHECK(recv(s.fd, s.got, sizeof(s.got), MSG_DONTWAIT) == 80 + 8 + 20 + 8
            && s.got[112] == 0xff && !s.got[113] && !s.got[114] && !s.got[115], "nothing in the padding");
      script_close(&s);
   }
   /* refused, and then done one by one; or on a new connection, once */
   for (i = 0; i < 2; i++)
   {
      struct script    s;
      struct rnfs_file f;
      script_open(&s);
      s.c->version      = 3;
      s.c->have_session = 0;
      s.c->io_size      = 1000;
      memset(&f, 0, sizeof(f));
      f.fh.len = 4;
      script_wcc(&s, i ? 0 : 70, 1, 0, 1, 1000);
      if (i)
         shutdown(s.fd, SHUT_WR);
      else
         script_wcc(&s, 0, 1, 2000, 2, 1000);
      CHECK(rnfs_write(s.c, &f, data, 2000) == -1, "with no answer to that either");
      CHECK(!s.c->behinds && !s.c->behind_failed, "nothing is left of it");
      script_close(&s);
   }
}

/* Which directories a move leaves in the cache */
static void test_dcache(void)
{
   static const char *dirs[] = { "a", "a/b", "ab", "a/bc", "c" };
   static const struct { const char *path; const char *left; } moves[] = {
      { "a/x.srm", "11111" }, { "/a//b", "10111" }, { "a", "00101" }, { "a/b/c", "11111" },
      { "c/../a", "00000" }, { "a/b/", "10111" } };
   unsigned i, k;
   for (i = 0; i < sizeof(moves) / sizeof(moves[0]); i++)
   {
      struct rnfs_ctx *c = rnfs_new();
      struct rnfs_fh   fh;
      memset(&fh, 0, sizeof(fh));
      fh.len = 4;
      for (k = 0; k < 5; k++)
         rnfs_dcache_put(c, dirs[k], &fh);
      rnfs_dcache_forget(c, moves[i].path);
      for (k = 0; k < 5; k++)
         if ((rnfs_dcache_get(c, dirs[k]) != NULL) != (moves[i].left[k] == '1'))
         {
            printf("[FAIL] \"%s\" moved, and \"%s\"\n", moves[i].path, dirs[k]);
            failures++;
         }
      rnfs_free(c);
   }
}
#endif

/* A file read twice over: the same one, from its start, each closed on
 * its own */
static void test_dup(void)
{
   struct rnfs_file *d, *f = (struct rnfs_file*)calloc(1, sizeof(*f));
   memcpy(f->fh.data, "file", 4);
   f->fh.len   = 4;
   f->offset   = 7;
   f->size     = 9;
   f->st.size  = 9;
   f->st.mtime = 77;
   f->ra       = (uint8_t*)calloc(1, 16);
   f->ra_len   = f->ra_cap = 16;
   CHECK((d = rnfs_dup(f)) != NULL, "a file open to be read");
   if (d)
   {
      CHECK(d->fh.len == 4 && !memcmp(d->fh.data, "file", 4), "it is the same file");
      CHECK(d->size == 9 && d->st.size == 9 && d->st.mtime == 77, "and what it is");
      CHECK(rnfs_tell(d) == 0 && rnfs_tell(f) == 7, "read from its start");
      CHECK(!d->ra && !d->ra_len, "with a window of its own");
      rnfs_close(NULL, d);
   }
   f->opened = 1;
   CHECK(!rnfs_dup(f), "not one that holds open state");
   rnfs_close(NULL, f);
}

int main(void)
{
#ifndef _WIN32
   test_put();
   test_open_read();
   test_same();
   test_same_put_off();
   test_dcache();
   test_write_ahead();
#endif
   test_dup();
   test_first_request();
   test_nfs4_res();
   test_fattr();
   test_open_res();
   test_readdir_take();
   test_readdir_pages();
   test_opaque_and_sequence();
   if (failures)
   {
      printf("nfs_reply_bounds_test: %d failure(s)\n", failures);
      return 1;
   }
   printf("[pass] nfs_reply_bounds_test\n");
   return 0;
}
