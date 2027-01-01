/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (net_nfs3.c).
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

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <time.h>

#include <net/net_nfs3.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include <compat/strl.h>
#ifdef RARCH_CONSOLE
#include <retro_timers.h>
#endif
#include <string/stdstring.h>
#include <retro_miscellaneous.h>
#include <features/features_cpu.h>

#if !defined(_WIN32) && !defined(__WINRT__) && !defined(_XBOX) && !defined(RARCH_CONSOLE)
#include <unistd.h>
#include <sys/types.h>
#define RNFS_HAVE_GETUID 1
#endif

/* ---- ONC RPC ------------------------------------------------------ */

#define PMAP_PROG   100000
#define PMAP_VERS   2
#define PMAP_GETPORT 3
#define MOUNT_PROG  100005
#define MOUNT_VERS  3
#define MOUNT_MNT   1
#define MOUNT_UMNT  3
#define NFS_PROG    100003
#define NFS_VERS    3

#define NFS_NULL        0
#define NFS_GETATTR     1
#define NFS_SETATTR     2
#define NFS_LOOKUP      3
#define NFS_ACCESS      4
#define NFS_READ        6
#define NFS_WRITE       7
#define NFS_CREATE      8
#define NFS_MKDIR       9
#define NFS_REMOVE      12
#define NFS_RMDIR       13
#define NFS_RENAME      14
#define NFS_LINK        15
#define NFS_READDIR     16
#define NFS_READDIRPLUS 17

/* NFSv4.0 (RFC 7530): everything is one COMPOUND procedure */
#define NFS4_COMPOUND     1
#define OP_ACCESS         3
#define OP_CLOSE          4
#define OP_CREATE         6
#define OP_GETATTR        9
#define OP_GETFH          10
#define OP_LINK           11
#define OP_LOOKUP         15
#define OP_OPEN           18
#define OP_OPEN_CONFIRM   20
#define OP_PUTFH          22
#define OP_PUTROOTFH      24
#define OP_READ           25
/* NFSv4.2 (RFC 7862): a read that says which runs are holes */
#define OP_READ_PLUS      68
#define NFS4_CONTENT_DATA 0
#define NFS4_CONTENT_HOLE 1
#define OP_ILLEGAL        10044
#define OP_READDIR        26
#define OP_REMOVE         28
#define OP_RENAME         29
#define OP_RENEW          30
#define OP_SAVEFH         32
#define OP_SETATTR        34
#define OP_SETCLIENTID    35
#define OP_SETCLIENTID_CONFIRM 36
#define OP_RESTOREFH      31
#define OP_VERIFY         37
#define OP_WRITE_OP       38
/* NFSv4.1 (RFC 8881): sessions */
#define OP_EXCHANGE_ID    42
#define OP_CREATE_SESSION 43
#define OP_DESTROY_SESSION 44
#define OP_SEQUENCE       53
#define OP_DESTROY_CLIENTID 57
#define OP_RECLAIM_COMPLETE 58
#define NFS4ERR_STALE_CLIENTID 10022
#define NFS4ERR_EXPIRED        10011
#define NFS4ERR_BAD_STATEID    10025
#define NFS4ERR_OLD_STATEID    10024
#define NFS4ERR_GRACE          10013
#define NFS4ERR_DELAY          10008
#define NFS4ERR_STALE_STATEID  10023
#define NFS4ERR_ADMIN_REVOKED  10047
#define NFS4ERR_MINOR_VERS_MISMATCH 10021
#define NFS4ERR_BADSESSION     10052
#define NFS4ERR_COMPLETE_ALREADY 10054
#define NFS4ERR_DEADSESSION    10078
#define NFS4ERR_BADXDR         10036
#define NF4DIR            2
/* attribute bits: type(1) size(4) in word 0, time_modify(53) in word 1 */
#define FATTR4_W0_TYPE    (1u << 1)
#define FATTR4_W0_SIZE    (1u << 4)
#define FATTR4_W1_MODE    (1u << (33 - 32))
#define FATTR4_W1_TIME_MODIFY (1u << (53 - 32))

#define NFS3_OK          0
#define NFS3ERR_NOENT    2
#define NFS3ERR_INVAL    22
#define NFS3ERR_IO       5
#define NFS3ERR_STALE    70
#define NFS3ERR_BADHANDLE 10001
#define NFS3ERR_NOTSUPP  10004
#define NFS3_FHSIZE      64
/* Default transfer size; FSINFO raises it to what the server allows,
 * up to NFS3_LARGE_IO, and the buffers grow with it. */
#define NFS3_MAX_IO      (64 * 1024)
/* The largest transfer asked for once the server allows it. The 3DS
 * keeps the 64 KiB start: its RAM is small, four connections at 1 MiB
 * would hold 8 MiB of buffers, and its Wi-Fi gains nothing from them. */
#ifdef _3DS
#define NFS3_LARGE_IO    (64 * 1024)
#else
#define NFS3_LARGE_IO    (1024 * 1024)
#endif
#define RNFS_BUF_SIZE(io) ((io) + 4096)
#define RNFS_RX_SIZE     RNFS_BUF_SIZE(NFS3_MAX_IO)
#define NFS_FSINFO       19

#define NF3REG 1
#define NF3DIR 2

struct rnfs_fh
{
   uint8_t  data[NFS3_FHSIZE];
   uint32_t len;
};

struct rnfs_file
{
   struct rnfs_fh fh;
   uint64_t offset;
   uint64_t size;
   uint8_t  stateid[16];     /* v4: from OPEN, all-zero for the anonymous one */
   uint8_t  opened;          /* v4: an OPEN state to CLOSE */
   /* what it was when it was opened to read; v3: what the last reply to
    * a write said that it is, if @said */
   uint8_t  said;
   struct rnfs_stat st;
   char    *path;            /* v4, opened: to open again if the server lost it */
   /* v4, opened: on its context's list of files holding open state,
    * which the context takes back whenever it identifies itself anew */
   struct rnfs_ctx  *owner;
   struct rnfs_file *next, *prev;
   /* read-ahead: the last fetched window, so a run of small
    * sequential reads costs one round trip per window */
   uint8_t *ra;
   uint64_t ra_off;
   size_t   ra_len;
   size_t   ra_cap;
};

struct rnfs_dir
{
   struct rnfs_dirent ent;
   struct rnfs_fh fh;
   uint8_t *buf;         /* one READDIRPLUS reply's entry list */
   size_t   buf_len;
   size_t   buf_off;
   uint64_t cookie;
   uint8_t  cookieverf[8];
   uint8_t  done;
   uint8_t  plain;       /* server has no READDIRPLUS: READDIR + LOOKUP */
   int      cut;                    /* what came is not a listing */
};

#define RNFS_DCACHE_SIZE 16
/* NFSv4.1 session slots asked for: one per READ the pipeline keeps in
 * flight (RNFS_PIPELINE). */
#define RNFS_SLOTS 8
/* Up to this many READ or WRITE calls in flight at once. */
#define RNFS_PIPELINE 8
#define RNFS_DCACHE_PATH 256

struct rnfs_ctx
{
   uint8_t *rx;
   uint8_t *tx;
   struct rnfs_fh root;
   uint32_t xid;
   uint32_t status;
   uint32_t io_size;         /* largest read or write, from FSINFO */
   uint32_t readahead;       /* window per file, 0 = off */
   size_t   buf_size;        /* rx and tx capacity */
   uint32_t uid;
   uint32_t gid;
   unsigned timeout;
   int      fd;              /* NFS connection */
   uint16_t nfs_port;
   uint16_t mount_port;
   uint8_t  connected;
   uint8_t  version;         /* 3 or 4 */
   /* NFSv4 client state: a client id from SETCLIENTID, and one
    * open-owner whose seqid advances with each OPEN / CLOSE */
   uint64_t clientid;
   uint32_t open_seq;
   uint8_t  owner[8];
   /* NFSv4.1 and later: the minor version in use, and the session every
    * request after its setup runs in - one slot per request in flight,
    * each with its own sequence number */
   uint8_t  minor;
   uint8_t  have_session;
   /* the client's identity, made once per context and kept across
    * reconnects, so a server that held on to this client's state (a
    * courteous server, or one that lost only the session) gives it
    * back instead of starting a stranger */
   uint8_t  verf[8];
   uint8_t  have_identity;
   struct rnfs_file *stateful;      /* v4 files holding open state */
   uint8_t  reclaiming;
   uint8_t  redialing;
   uint8_t  timed_out;          /* the last dial or call had no answer */
   bool   (*cancelled)(void *); /* rnfs_set_cancel() */
   void    *cancel_data;
   size_t   sent;               /* about the largest call on its way */
   uint8_t  one_try;            /* a walk is not walked again after that */
   /* why the last READ or WRITE failed, for its one retry */
   uint8_t  lost_session;
   uint8_t  stale_state;
   uint8_t  sessionid[16];
   uint32_t slots;                  /* granted, at most RNFS_SLOTS */
   uint8_t  read_plus;              /* 4.2: READ_PLUS, until the server refuses it */
   uint32_t slot_seq[RNFS_SLOTS];
   uint32_t max_request;            /* what the session takes at once: octets */
   uint32_t max_ops;                /* ... and operations */
   /* WRITEs sent and not answered yet, rnfs_write_send()'s */
   struct
   {
      uint32_t xid;
      uint32_t len;
      unsigned slot;                /* the session slot it is on */
   } behind[RNFS_PIPELINE];
   unsigned behinds;
   uint32_t behind_slots;           /* the slots in use */
   uint8_t  behind_failed;
   uint8_t  answered;               /* the call that failed was, with no result */
   unsigned unanswered;             /* rnfs_get_unanswered()'s */
   /* rnfs_put_begin()'s, for rnfs_put_end() */
   uint8_t  no_put;                 /* this server does not */
   uint8_t *put_ops;
   size_t   put_ops_len;
   size_t   put_len;
   unsigned put_walk;               /* operations before the OPEN */
   char     server[256];
   char     export_path[512];
   char     error[128];
   /* NFSv3: directories walked through recently, so an open in one of
    * them is a single LOOKUP instead of one per path component. Handles
    * are stable; one the server calls stale empties the cache and the
    * walk starts again from the root. */
   struct rnfs_dent
   {
      struct rnfs_fh fh;
      uint32_t       use;           /* last touched, for eviction */
      char           path[RNFS_DCACHE_PATH];
   } dcache[RNFS_DCACHE_SIZE];
   uint32_t dcache_tick;
   uint32_t calls;                  /* RPCs made, for tests */
   uint64_t rx_bytes;               /* RPC replies received, for tests */
};

static void rnfs_err(struct rnfs_ctx *c, const char *msg)
{
   strlcpy(c->error, msg, sizeof(c->error));
}

/* v3, MOUNT and v4 share these numbers. */
static const char *rnfs_status_name(uint32_t st)
{
   switch (st)
   {
      case 1:     return "PERM";
      case 2:     return "NOENT";
      case 5:     return "IO";
      case 13:    return "ACCESS";
      case 20:    return "NOTDIR";
      case 22:    return "INVAL";
      case 63:    return "NAMETOOLONG";
      case 70:    return "STALE";
      case 10001: return "BADHANDLE";
      case 10004: return "NOTSUPP";
      case 10006: return "SERVERFAULT";
      case 10016: return "WRONGSEC";
      case 10018: return "RESOURCE";
      case 10020: return "NOFILEHANDLE";
      case 10021: return "MINOR_VERS_MISMATCH";
      case 10036: return "BADXDR";
      case 10044: return "OP_ILLEGAL";
      default:    break;
   }
   return NULL;
}

/* Component @n of @path, cut to fit @out. */
static void rnfs_component(const char *path, int n, char *out, size_t len)
{
   size_t l;
   for (;;)
   {
      const char *e;
      while (*path == '/')
         path++;
      e = strchr(path, '/');
      l = e ? (size_t)(e - path) : strlen(path);
      if (n-- <= 0 || !*path)
         break;
      path += l;
   }
   if (l >= len)
      l = len - 1;
   memcpy(out, path, l);
   out[l] = '\0';
}

/* @step answered @st (on component @comp of @path, given one). A Linux
 * server refuses a client on a port above 1023, as this one always is,
 * unless the export says 'insecure'; its mountd also answers ACCES for
 * a path it does not export. */
static void rnfs_err_status(struct rnfs_ctx *c, const char *step,
      const char *path, int comp, uint32_t st)
{
   char        name[25];
   char        num[24];
   int         mnt  = c->version != 4 && !strcmp(step, "MOUNT");
   const char *pfx  = c->version == 4 ? "NFS4ERR_" : mnt ? "MNT3ERR_" : "NFS3ERR_";
   const char *sn   = (st == 13 && c->version != 4) ? "ACCES" : rnfs_status_name(st);
   const char *hint = "";

   if (!sn)
   {
      snprintf(num, sizeof(num), "status %u", (unsigned)st);
      sn  = num;
      pfx = "";
   }
   if (mnt && st == 13)
      hint = "; not exported to us, or a Linux export needs 'insecure' (client port >1023)";
   else if (st == 1 || (c->version == 4 && (st == 13 || st == 10016)))
      hint = "; a Linux export needs 'insecure' (client port >1023)";
   name[0] = '\0';
   if (path)
      rnfs_component(path, comp, name, sizeof(name));
   if (c->version == 4)
      snprintf(c->error, sizeof(c->error), "v4.%u %s%s%s: %s%s%s",
            (unsigned)c->minor, step, *name ? " " : "", name, pfx, sn, hint);
   else
      snprintf(c->error, sizeof(c->error), "v3 %s%s%s: %s%s%s",
            step, *name ? " " : "", name, pfx, sn, hint);
}

/* The OS error the socket call that just failed left, where the
 * platform keeps one; else 0. */
static int rnfs_socket_error(void)
{
#if defined(_WIN32)
   return WSAGetLastError();
#elif defined(__PS3__) || defined(VITA) || defined(WIIU) \
      || (defined(GEKKO) && !defined(GEKKO_NATIVE)) || defined(_3DS)
   return 0;
#else
   return errno;
#endif
}

static bool rnfs_cancelled(void *data)
{
   const struct rnfs_ctx *c = (const struct rnfs_ctx*)data;
   return c->cancelled && c->cancelled(c->cancel_data);
}

/* A second try that is given up says nothing of the server. That the wait
 * of the first ran out, as @silent, still does. */
static void rnfs_keep_silence(struct rnfs_ctx *c, uint8_t silent)
{
   if (silent && rnfs_cancelled(c))
      c->timed_out = 1;
}

/* A connect to @port that failed with @err after @waited usec. */
static void rnfs_err_connect(struct rnfs_ctx *c, uint16_t port, int err,
      retro_time_t waited)
{
   const char *why = NULL;
#if defined(_WIN32)
   if (err == WSAECONNREFUSED)
      why = "refused";
   else if (err == WSAEHOSTUNREACH || err == WSAENETUNREACH)
      why = "unreachable";
#else
#ifdef ECONNREFUSED
   if (err == ECONNREFUSED)
      why = "refused";
#endif
#if defined(EHOSTUNREACH) && defined(ENETUNREACH)
   if (err == EHOSTUNREACH || err == ENETUNREACH)
      why = "unreachable";
#endif
#endif
   if (rnfs_cancelled(c))
      snprintf(c->error, sizeof(c->error), "connect cancelled");
   else if (!why && waited >= (retro_time_t)c->timeout * 900000)
   {
      c->timed_out = 1;
      snprintf(c->error, sizeof(c->error), "connect to %.64s:%u timed out after %us",
            c->server, (unsigned)port, c->timeout);
   }
   else if (!why)
      snprintf(c->error, sizeof(c->error), "connect to %.64s:%u failed (error %d)",
            c->server, (unsigned)port, err);
   else
      snprintf(c->error, sizeof(c->error), "connect to %.64s:%u %s",
            c->server, (unsigned)port, why);
}

/* The timeout is of silence: a WRITE of 1 MiB takes a slow link longer.
 * Only a call that can be cancelled waits in short turns. */
static bool rnfs_transfer(struct rnfs_ctx *c, int fd, void *data, size_t len,
      bool send)
{
   return socket_transfer_moving(fd, data, len, send,
         (int)c->timeout * 1000, c->sent,
         c->cancelled ? rnfs_cancelled : NULL, c);
}

/* A reply that did not come: silence for the whole timeout, or the
 * server hanging up, which there is to read then. */
static void rnfs_err_recv(struct rnfs_ctx *c, int fd)
{
   bool ready = true;
   if (rnfs_cancelled(c))
      snprintf(c->error, sizeof(c->error), "request cancelled");
   else if (socket_wait(fd, &ready, NULL, 0) && !ready)
   {
      c->timed_out = 1;
      snprintf(c->error, sizeof(c->error), "no reply from %.64s in %us",
            c->server, c->timeout);
   }
   else
      snprintf(c->error, sizeof(c->error), "%.64s closed the connection",
            c->server);
}

/* XDR writer / reader over a byte buffer. */
struct xdr
{
   uint8_t *p;
   uint8_t *end;
   int      fail;
};

static void xdr_u32(struct xdr *x, uint32_t v)
{
   if (x->end - x->p < 4) { x->fail = 1; return; }
   x->p[0] = (uint8_t)(v >> 24); x->p[1] = (uint8_t)(v >> 16);
   x->p[2] = (uint8_t)(v >> 8);  x->p[3] = (uint8_t)v;
   x->p += 4;
}

static void xdr_u64(struct xdr *x, uint64_t v)
{
   xdr_u32(x, (uint32_t)(v >> 32));
   xdr_u32(x, (uint32_t)v);
}

static void xdr_opaque(struct xdr *x, const void *d, size_t len)
{
   size_t pad = (4 - (len & 3)) & 3;
   xdr_u32(x, (uint32_t)len);
   if ((size_t)(x->end - x->p) < len + pad) { x->fail = 1; return; }
   memcpy(x->p, d, len);
   memset(x->p + len, 0, pad);
   x->p += len + pad;
}

static void xdr_string(struct xdr *x, const char *s)
{
   xdr_opaque(x, s, strlen(s));
}

static void xdr_fh(struct xdr *x, const struct rnfs_fh *fh)
{
   xdr_opaque(x, fh->data, fh->len);
}

static uint32_t xdr_get_u32(struct xdr *x)
{
   uint32_t v;
   if (x->end - x->p < 4) { x->fail = 1; return 0; }
   v = ((uint32_t)x->p[0] << 24) | ((uint32_t)x->p[1] << 16)
     | ((uint32_t)x->p[2] << 8) | x->p[3];
   x->p += 4;
   return v;
}

static uint64_t xdr_get_u64(struct xdr *x)
{
   uint64_t hi = xdr_get_u32(x);
   return (hi << 32) | xdr_get_u32(x);
}

/* Returns a pointer into the buffer; *len the octet count. The
 * length and its pad are checked apart so a server-sent count near
 * 2^32 cannot wrap the sum on 32-bit targets. */
static const uint8_t *xdr_get_opaque(struct xdr *x, size_t *len)
{
   const uint8_t *d;
   size_t n = xdr_get_u32(x);
   size_t pad = (4 - (n & 3)) & 3;
   size_t avail;
   if (x->fail || (avail = (size_t)(x->end - x->p)) < n || avail - n < pad)
   {
      x->fail = 1;
      *len    = 0;
      return NULL;
   }
   d = x->p;
   x->p += n + pad;
   *len = n;
   return d;
}

/* @n fixed octets (a stateid, a verifier, a session id): copied to
 * @dst when the reply holds them, else the cursor fails and @dst is
 * zeroed. Every raw read goes through here or xdr_skip, so the cursor
 * never passes the end. */
static void xdr_get_fixed(struct xdr *x, void *dst, size_t n)
{
   if (x->fail || (size_t)(x->end - x->p) < n)
   {
      x->fail = 1;
      memset(dst, 0, n);
      return;
   }
   memcpy(dst, x->p, n);
   x->p += n;
}

static void xdr_skip(struct xdr *x, size_t n)
{
   if (x->fail || (size_t)(x->end - x->p) < n)
      x->fail = 1;
   else
      x->p += n;
}

static int xdr_get_fh(struct xdr *x, struct rnfs_fh *fh)
{
   size_t n;
   const uint8_t *d = xdr_get_opaque(x, &n);
   if (!d || n > NFS3_FHSIZE || n == 0)
      return -1;
   memcpy(fh->data, d, n);
   fh->len = (uint32_t)n;
   return 0;
}

/* fattr3: keeps size, mtime and the type. */
static void xdr_get_fattr(struct xdr *x, struct rnfs_stat *st)
{
   uint32_t type = xdr_get_u32(x);
   xdr_get_u32(x); xdr_get_u32(x); xdr_get_u32(x); xdr_get_u32(x); /* mode nlink uid gid */
   st->size = xdr_get_u64(x);
   xdr_get_u64(x);                            /* used */
   xdr_get_u32(x); xdr_get_u32(x);            /* rdev */
   xdr_get_u64(x); xdr_get_u64(x);            /* fsid fileid */
   xdr_get_u32(x); xdr_get_u32(x);            /* atime */
   st->mtime      = xdr_get_u32(x);
   st->mtime_nsec = xdr_get_u32(x);
   xdr_get_u32(x); xdr_get_u32(x);            /* ctime */
   st->is_dir = (type == NF3DIR);
}

static int xdr_get_post_op_attr(struct xdr *x, struct rnfs_stat *st)
{
   if (!xdr_get_u32(x))
      return 0;
   xdr_get_fattr(x, st);
   return 1;
}

/* 1 when it has the attributes after, in @st */
static int xdr_get_wcc_data(struct xdr *x, struct rnfs_stat *st)
{
   if (xdr_get_u32(x))                        /* pre_op_attr */
   {
      xdr_get_u64(x); xdr_get_u32(x); xdr_get_u32(x); xdr_get_u32(x); xdr_get_u32(x);
   }
   return xdr_get_post_op_attr(x, st);
}

/* ---- transport ---------------------------------------------------- */

/* Within the timeout, or until it is cancelled */
static bool rnfs_socket_connect(struct rnfs_ctx *c, int fd,
      struct addrinfo *addr, retro_time_t start)
{
   int result;
   if (!c->cancelled)
      return socket_connect_with_timeout(fd, addr, (int)c->timeout * 1000);
   if (rnfs_cancelled(c))
      return false;
   result = socket_connect_begin(fd, addr);
   while (result == SOCKET_CONNECT_PENDING && !rnfs_cancelled(c))
   {
      bool ready    = true;
      int remaining = (int)c->timeout * 1000
            - (int)((cpu_features_get_time_usec() - start) / 1000);
      if (remaining <= 0)
         break;
      if (!socket_wait(fd, NULL, &ready, remaining > 50 ? 50 : remaining))
         break;
      result = socket_connect_step(fd, addr);
   }
   return result == SOCKET_CONNECT_READY;
}

static int rnfs_tcp_connect(struct rnfs_ctx *c, uint16_t port)
{
   struct addrinfo *addr = NULL;
   retro_time_t start;
   int fd = socket_init((void**)&addr, port, c->server, SOCKET_TYPE_STREAM, AF_UNSPEC);
   c->timed_out = 0;
   if (fd < 0 || !addr)
   {
      if (addr)
         freeaddrinfo_retro(addr);
      snprintf(c->error, sizeof(c->error), "cannot resolve %.64s", c->server);
      return -1;
   }
   start = cpu_features_get_time_usec();
   if (!rnfs_socket_connect(c, fd, addr, start))
   {
      int err = rnfs_socket_error();
      rnfs_err_connect(c, port, err, cpu_features_get_time_usec() - start);
      freeaddrinfo_retro(addr);
      socket_close(fd);
      return -1;
   }
   freeaddrinfo_retro(addr);
   socket_set_block(fd, false);
#ifdef TCP_NODELAY
   /* Every request is one write. Several go out together, the READs of a
    * window, and the later ones are not to be held back until the first is
    * acknowledged. */
   {
      int one = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
   }
#endif
   return fd;
}

/* One RPC call on @fd: builds the header, sends the record, reads the
 * reply record into c->rx and positions @reply at the results. */
/* Build and send one call; its xid is returned. */
/* Where a request's arguments go in c->tx: the record mark and the call
 * header rnfs_rpc_send() writes are as long every time. Arguments made
 * there are sent from there, and others are copied. */
#define RNFS_RPC_HEAD 80
#define RNFS_ARGS(c)  ((c)->tx + RNFS_RPC_HEAD)

static int rnfs_rpc_send(struct rnfs_ctx *c, int fd, uint32_t prog, uint32_t vers,
      uint32_t proc, const uint8_t *args, size_t args_len, uint32_t *xid_out)
{
   struct xdr x;
   uint8_t   *msg = c->tx;
   uint32_t   xid = ++c->xid;
   uint32_t   len;
   bool       ready = true;
   static const char machine[] = "retroarch";

   /* the reply to this request is the only status that may stand */
   c->status    = RNFS_STATUS_NONE;
   c->timed_out = 0;
   *xid_out     = xid;
   x.p = msg + 4; x.end = msg + c->buf_size; x.fail = 0;
   xdr_u32(&x, xid);
   xdr_u32(&x, 0);                            /* CALL */
   xdr_u32(&x, 2);                            /* RPC version */
   xdr_u32(&x, prog);
   xdr_u32(&x, vers);
   xdr_u32(&x, proc);
   /* AUTH_UNIX credentials */
   xdr_u32(&x, 1);
   xdr_u32(&x, 4 + 4 + 12 + 4 + 4 + 4 + 4);   /* stamp machine(9->12) uid gid gids[1] */
   xdr_u32(&x, 0);                            /* stamp */
   xdr_string(&x, machine);
   xdr_u32(&x, c->uid);
   xdr_u32(&x, c->gid);
   xdr_u32(&x, 1);
   xdr_u32(&x, c->gid);
   xdr_u32(&x, 0); xdr_u32(&x, 0);            /* AUTH_NULL verifier */
   if (args_len)
   {
      if ((size_t)(x.end - x.p) < args_len) { x.fail = 1; }
      else
      {
         if (args != x.p)
            memmove(x.p, args, args_len);
         x.p += args_len;
      }
   }
   if (x.fail)
   {
      rnfs_err(c, "request too large");
      return -1;
   }
   len = (uint32_t)(x.p - (msg + 4));
   msg[0] = (uint8_t)(0x80 | (len >> 24)); msg[1] = (uint8_t)(len >> 16);
   msg[2] = (uint8_t)(len >> 8); msg[3] = (uint8_t)len;
   c->sent = len > c->sent / 2 ? len : c->sent / 2;
   if (!rnfs_transfer(c, fd, msg, 4 + len, true))
   {
      /* still no room for it, where one that was closed would say so */
      c->timed_out = !rnfs_cancelled(c)
            && socket_wait(fd, NULL, &ready, 0) && !ready;
      rnfs_err(c, "send failed or timed out");
      return -1;
   }
   return 0;
}

/* A whole reply record at @reply: its xid in @xid_out, and the cursor
 * placed after the accepted-reply header; -1, with the reason, for a
 * reply that was denied or not accepted. */
static int rnfs_rpc_reply(struct rnfs_ctx *c, uint32_t *xid_out,
      struct xdr *reply)
{
   static const char *const rpc_auth[] = { "AUTH_OK", "AUTH_BADCRED",
      "AUTH_REJECTEDCRED", "AUTH_BADVERF", "AUTH_REJECTEDVERF",
      "AUTH_TOOWEAK" };
   static const char *const rpc_accept[] = { "SUCCESS", "PROG_UNAVAIL",
      "PROG_MISMATCH", "PROC_UNAVAIL", "GARBAGE_ARGS", "SYSTEM_ERR" };
   uint32_t st;
   *xid_out = xdr_get_u32(reply);
   if (xdr_get_u32(reply) != 1)               /* REPLY */
   {
      rnfs_err(c, "rpc reply malformed");
      return -1;
   }
   if (xdr_get_u32(reply) != 0)               /* MSG_DENIED */
   {
      if (xdr_get_u32(reply) != 1)            /* RPC_MISMATCH */
         rnfs_err(c, "rpc denied: RPC_MISMATCH");
      else if ((st = xdr_get_u32(reply)) < 6)
         snprintf(c->error, sizeof(c->error), "rpc denied: %s", rpc_auth[st]);
      else
         snprintf(c->error, sizeof(c->error), "rpc denied: auth error %u",
               (unsigned)st);
      return -1;
   }
   xdr_get_u32(reply);                        /* verifier flavor */
   {
      size_t vl;
      xdr_get_opaque(reply, &vl);
   }
   if ((st = xdr_get_u32(reply)) != 0 || reply->fail)
   {
      if (st == 2)
      {
         uint32_t lo = xdr_get_u32(reply);
         uint32_t hi = xdr_get_u32(reply);
         snprintf(c->error, sizeof(c->error),
               "rpc PROG_MISMATCH: server offers v%u-%u", (unsigned)lo, (unsigned)hi);
      }
      else if (st > 0 && st < 6)
         snprintf(c->error, sizeof(c->error), "rpc %s", rpc_accept[st]);
      else
         rnfs_err(c, "rpc call not accepted");
      return -1;
   }
   return 0;
}

/* Receive one reply record into c->rx; its xid in @xid_out and the
 * reply cursor placed after the accepted-reply header. */
static int rnfs_rpc_recv(struct rnfs_ctx *c, int fd, uint32_t *xid_out, struct xdr *reply)
{
   uint32_t rlen;

   /* reply: one or more fragments, concatenated */
   rlen = 0;
   for (;;)
   {
      uint8_t  hdr[4];
      uint32_t frag, last;
      if (!rnfs_transfer(c, fd, hdr, 4, false))
      {
         rnfs_err_recv(c, fd);
         return -1;
      }
      last = hdr[0] & 0x80;
      frag = ((uint32_t)(hdr[0] & 0x7f) << 24) | ((uint32_t)hdr[1] << 16)
           | ((uint32_t)hdr[2] << 8) | hdr[3];
      if (rlen + frag > c->buf_size)
      {
         c->answered = 1;
         rnfs_err(c, "reply too large");
         return -1;
      }
      if (!rnfs_transfer(c, fd, c->rx + rlen, frag, false))
      {
         rnfs_err_recv(c, fd);
         return -1;
      }
      rlen += frag;
      c->rx_bytes += frag;
      if (last)
         break;
   }

   reply->p = c->rx; reply->end = c->rx + rlen; reply->fail = 0;
   if (rnfs_rpc_reply(c, xid_out, reply) == 0)
      return 0;
   c->answered = 1;
   return -1;
}

static void rnfs_drop(struct rnfs_ctx *c);

static int rnfs_rpc(struct rnfs_ctx *c, int fd, uint32_t prog, uint32_t vers,
      uint32_t proc, const uint8_t *args, size_t args_len, struct xdr *reply)
{
   uint32_t xid, got;
   c->answered = 0;
   if (rnfs_rpc_send(c, fd, prog, vers, proc, args, args_len, &xid) != 0)
      goto fail;
   do
   {
      if (rnfs_rpc_recv(c, fd, &got, reply) != 0)
         goto fail;
   } while (got != xid);
   return 0;
fail:
   /* a connection that failed a call is not trusted again: a reply
    * arriving late would answer the next call. The next call dials
    * afresh. */
   if (fd == c->fd)
      rnfs_drop(c);
   if (!c->answered)
      c->unanswered++;
   return -1;
}

/* NFS call; on success the nfsstat3 is in c->status and @reply sits
 * after it. */
static void rnfs_dcache_flush(struct rnfs_ctx *c);

static int rnfs_redial(struct rnfs_ctx *c);
static int rnfs_walk(struct rnfs_ctx *c, const char *path, struct rnfs_fh *fh,
      struct rnfs_stat *st, int parent, char *last, size_t last_len);

static int rnfs_call(struct rnfs_ctx *c, uint32_t proc,
      const uint8_t *args, size_t args_len, struct xdr *reply)
{
   uint8_t *held = NULL;
   int      ret  = 0;
   c->calls++;
   if (c->fd < 0)
   {
      /* dialling again talks through c->rx and c->tx: arguments a
       * caller built there (WRITE builds in place, saving a copy) are
       * set aside first, or they go out as whatever the dial left */
      if (     (args >= c->rx && args < c->rx + c->buf_size)
            || (args >= c->tx && args < c->tx + c->buf_size))
      {
         if (!(held = (uint8_t*)malloc(args_len)))
            return -1;
         memcpy(held, args, args_len);
         args = held;
      }
      if (rnfs_redial(c) != 0)
      {
         free(held);
         /* what the failed mount answered is not this call's status */
         c->status = RNFS_STATUS_NONE;
         return -1;
      }
   }
   if (rnfs_rpc(c, c->fd, NFS_PROG, NFS_VERS, proc, args, args_len, reply) != 0)
      ret = -1;
   else
   {
      c->status = xdr_get_u32(reply);
      ret       = reply->fail ? -1 : 0;
   }
   free(held);
   return ret;
}

static uint16_t rnfs_getport(struct rnfs_ctx *c, uint32_t prog, uint32_t vers)
{
   uint8_t  args[16];
   struct xdr x, reply;
   uint16_t port = 0;
   int fd = rnfs_tcp_connect(c, 111);
   if (fd < 0)
      return 0;
   x.p = args; x.end = args + sizeof(args); x.fail = 0;
   xdr_u32(&x, prog); xdr_u32(&x, vers); xdr_u32(&x, 6); xdr_u32(&x, 0);
   if (rnfs_rpc(c, fd, PMAP_PROG, PMAP_VERS, PMAP_GETPORT, args, 16, &reply) == 0
         && !(port = (uint16_t)xdr_get_u32(&reply)))
      rnfs_err(c, prog == MOUNT_PROG ? "portmapper: no MOUNT v3 service"
            : "portmapper: no NFS v3 service");
   socket_close(fd);
   return port;
}

/* ---- context ------------------------------------------------------ */


/* ---- NFSv4.0 -------------------------------------------------------- */

/* A short wait. On a desktop an empty select with a timeout, without
 * dragging in the timer header (which pulls platform threading
 * includes); the consoles' socket layers do not all sleep in a select
 * with no descriptors, so there the platform's own sleep. */
static void nfs4_wait_ms(unsigned ms)
{
#ifdef RARCH_CONSOLE
   retro_sleep(ms);
#else
   struct timeval tv;
   tv.tv_sec  = ms / 1000;
   tv.tv_usec = (ms % 1000) * 1000;
   select(0, NULL, NULL, NULL, &tv);
#endif
}

/* Client verifier, open-owner and first request id: these need to be
 * unique per client instance, not secret, and the NFS client must not
 * depend on the crypto module (consoles build it without) - so a
 * clock-and-counter mix does. Each clock may count from the boot, and a
 * console may have the same addresses after every one. */
static void nfs4_unique(uint8_t *out, size_t len)
{
   /* No shared mutable state: two threads seeding at once still differ
    * because each has its own @out and stack-local addresses. */
   size_t   i;
   uint64_t v = (uint64_t)cpu_features_get_time_usec();
   v += (uint64_t)cpu_features_get_perf_counter() * 2685821657736338717ull;
   v ^= (uint64_t)time(NULL) << 32;
   v ^= (uint64_t)(uintptr_t)out << 17;
   v ^= (uint64_t)(uintptr_t)&i << 3;
   v ^= (uint64_t)(uintptr_t)&v >> 5;
   for (i = 0; i < len; i++)
   {
      v ^= v >> 12; v ^= v << 25; v ^= v >> 27;
      out[i] = (uint8_t)((v * 2685821657736338717ull) >> 56);
   }
}

static int nfs4_session_setup(struct rnfs_ctx *c);

/* The COMPOUND header: an empty tag, the minor version in use, and the
 * operation count - one more when a SEQUENCE leads. */
static void nfs4_head(struct xdr *x, const struct rnfs_ctx *c, unsigned nops,
      int sequenced)
{
   xdr_u32(x, 0);                       /* tag: empty */
   xdr_u32(x, c->minor);
   xdr_u32(x, nops + (sequenced ? 1 : 0));
}

/* SEQUENCE on @slot, whose sequence number advances; the server holds
 * each slot's last request, so a number reused is answered from that
 * reply instead of carried out. */
static void nfs4_sequence(struct xdr *x, struct rnfs_ctx *c, unsigned slot)
{
   xdr_u32(x, OP_SEQUENCE);
   memcpy(x->p, c->sessionid, 16); x->p += 16;
   xdr_u32(x, ++c->slot_seq[slot]);
   xdr_u32(x, slot);
   xdr_u32(x, c->slots - 1);            /* highest slot in use */
   xdr_u32(x, 0);                       /* cachethis: no */
}

/* The SEQUENCE result: its status. When the server refused the
 * SEQUENCE itself it did not take the number, so it is given back. */
static uint32_t nfs4_sequence_res(struct xdr *r, struct rnfs_ctx *c,
      unsigned slot)
{
   uint32_t st;
   xdr_get_u32(r);                      /* opnum */
   st = xdr_get_u32(r);
   if (st != NFS3_OK)
   {
      c->slot_seq[slot]--;
      return st;
   }
   xdr_skip(r, 16);                     /* sessionid */
   xdr_get_u32(r); xdr_get_u32(r);      /* sequenceid, slotid */
   xdr_get_u32(r); xdr_get_u32(r);      /* highest, target highest */
   xdr_get_u32(r);                      /* status flags */
   return r->fail ? 1 : NFS3_OK;
}

/* Session setup operations run outside a session; everything else in
 * one, once there is one. */
static int nfs4_sequenced(const struct rnfs_ctx *c, const uint8_t *ops)
{
   uint32_t op;
   if (!c->have_session)
      return 0;
   op = ((uint32_t)ops[0] << 24) | ((uint32_t)ops[1] << 16)
      | ((uint32_t)ops[2] << 8) | ops[3];
   return op != OP_EXCHANGE_ID && op != OP_CREATE_SESSION
       && op != OP_DESTROY_SESSION && op != OP_DESTROY_CLIENTID;
}

/* Where the operations of a COMPOUND go in c->tx, after what
 * nfs4_compound() writes before them; made there they are not copied */
static uint8_t *nfs4_ops_place(const struct rnfs_ctx *c)
{
   return RNFS_ARGS(c) + 12 + (c->have_session ? 36 : 0);
}

/* Operations in c->tx, aside: something else is to be sent first */
static const uint8_t *nfs4_ops_hold(struct rnfs_ctx *c, const uint8_t *ops,
      size_t len, uint8_t **held)
{
   if (ops < c->tx || ops >= c->tx + c->buf_size)
      return ops;
   if ((*held = (uint8_t*)malloc(len)))
      memcpy(*held, ops, len);
   return *held;
}

/* One COMPOUND: @ops is the body after tag / minorversion / numops.
 * The reply is positioned after the tag and numres - and, in a session,
 * after the SEQUENCE result, so callers read their own results the same
 * in every minor version with nfs4_res(). One that is put off is asked
 * for again if that was by one of the first @until operations: whatever
 * those after them come after has been done. */
static int nfs4_compound_until(struct rnfs_ctx *c, const uint8_t *ops,
      size_t ops_len, unsigned nops, unsigned until, struct xdr *reply)
{
   /* NFS4ERR_GRACE while the server recovers after a restart and
    * NFS4ERR_DELAY are "ask again shortly", not failures: the request
    * is repeated a second apart, on a fixed bound so a stuck server
    * still cannot block a caller forever - the one wait a v4 client
    * cannot avoid, and only ever right after a server came up. A lost
    * session (the lease ran out while idle) is set up again, once. */
   unsigned tries   = 15;
   int      renewed = 0;
   int      ret     = -1;
   uint8_t *held    = NULL;

   if (c->fd < 0)
   {
      if (!(ops = nfs4_ops_hold(c, ops, ops_len, &held)) || rnfs_redial(c) != 0)
      {
         c->status = RNFS_STATUS_NONE;
         goto done;
      }
   }
   for (;;)
   {
      unsigned numres;
      int      sequenced = nfs4_sequenced(c, ops);
      int      in_place  = ops == nfs4_ops_place(c)
         && sequenced == (c->have_session != 0);
      /* free until the reply lands */
      uint8_t *args      = in_place ? RNFS_ARGS(c) : c->rx;
      struct xdr x;
      size_t   tl;
      uint32_t sst       = NFS3_OK;

      x.p = args; x.fail = 0;
      x.end = (in_place ? c->tx : c->rx) + c->buf_size;
      nfs4_head(&x, c, nops, sequenced);
      if (sequenced)
         nfs4_sequence(&x, c, 0);
      if (x.fail || (size_t)(x.end - x.p) < ops_len)
      {
         rnfs_err(c, "request too large");
         goto done;
      }
      if (!in_place)
         memcpy(x.p, ops, ops_len);
      x.p += ops_len;

      if (rnfs_rpc(c, c->fd, NFS_PROG, 4, NFS4_COMPOUND, args,
               (size_t)(x.p - args), reply) != 0)
         goto done;
      c->status = xdr_get_u32(reply);   /* overall status */
      xdr_get_opaque(reply, &tl);       /* tag */
      numres = xdr_get_u32(reply);
      if (sequenced)
         sst = nfs4_sequence_res(reply, c, 0);

      if (     sequenced && !renewed
            && (sst == NFS4ERR_BADSESSION || sst == NFS4ERR_DEADSESSION
               || sst == NFS4ERR_EXPIRED  || sst == NFS4ERR_STALE_CLIENTID))
      {
         renewed          = 1;
         if (!(ops = nfs4_ops_hold(c, ops, ops_len, &held)))
            goto done;
         c->have_session  = 0;
         if (nfs4_session_setup(c) != 0)
            goto done;
         continue;
      }
      if (     (c->status == NFS4ERR_GRACE || c->status == NFS4ERR_DELAY)
            && numres <= until + (sequenced ? 1 : 0) && tries--)
      {
         nfs4_wait_ms(1000);
         continue;
      }
      break;
   }
   ret = reply->fail ? -1 : 0;
done:
   free(held);
   return ret;
}

static int nfs4_compound(struct rnfs_ctx *c, const uint8_t *ops, size_t ops_len,
      unsigned nops, struct xdr *reply)
{
   return nfs4_compound_until(c, ops, ops_len, nops, nops, reply);
}

/* Next result: its status, positioned at the body. A reply that
 * ended before it is a decode error, never NFS4_OK. */
static uint32_t nfs4_res(struct xdr *r)
{
   uint32_t st;
   xdr_get_u32(r);                      /* opnum */
   st = xdr_get_u32(r);
   return r->fail ? NFS4ERR_BADXDR : st;
}

static void nfs4_put_fh(struct xdr *x, const struct rnfs_fh *fh)
{
   xdr_u32(x, OP_PUTFH);
   xdr_fh(x, fh);
}

/* GETATTR request for type, size, time_modify */
static void nfs4_getattr_req(struct xdr *x)
{
   xdr_u32(x, OP_GETATTR);
   xdr_u32(x, 2);
   xdr_u32(x, FATTR4_W0_TYPE | FATTR4_W0_SIZE);
   xdr_u32(x, FATTR4_W1_TIME_MODIFY);
}

/* fattr4 reply: only the bits the request named can be set; each
 * present attribute follows in bit order. */
static int nfs4_get_fattr(struct xdr *r, struct rnfs_stat *st)
{
   uint32_t n = xdr_get_u32(r), w0 = 0, w1 = 0;
   size_t vl;
   const uint8_t *v;
   struct xdr a;
   if (n >= 1) w0 = xdr_get_u32(r);
   if (n >= 2) w1 = xdr_get_u32(r);
   while (n > 2 && !r->fail) { xdr_get_u32(r); n--; }
   v = xdr_get_opaque(r, &vl);
   if (!v)
      return -1;
   a.p = (uint8_t*)v; a.end = (uint8_t*)v + vl; a.fail = 0;
   memset(st, 0, sizeof(*st));
   if (w0 & FATTR4_W0_TYPE)
      st->is_dir = xdr_get_u32(&a) == NF4DIR;
   if (w0 & FATTR4_W0_SIZE)
      st->size = xdr_get_u64(&a);
   if (w1 & FATTR4_W1_TIME_MODIFY)
   {
      st->mtime      = xdr_get_u64(&a);
      st->mtime_nsec = xdr_get_u32(&a);
   }
   return a.fail ? -1 : 0;
}

/* Client id for this connection: SETCLIENTID then its CONFIRM. */
static void nfs4_state_link(struct rnfs_ctx *c, struct rnfs_file *f)
{
   if (f->owner)
      return;
   f->owner = c;
   f->prev  = NULL;
   f->next  = c->stateful;
   if (c->stateful)
      c->stateful->prev = f;
   c->stateful = f;
}

static void nfs4_state_unlink(struct rnfs_file *f)
{
   struct rnfs_ctx *c = f->owner;
   if (!c)
      return;
   if (f->prev)
      f->prev->next = f->next;
   else
      c->stateful = f->next;
   if (f->next)
      f->next->prev = f->prev;
   f->owner = NULL;
   f->next  = f->prev = NULL;
}

static int nfs4_open_reclaim(struct rnfs_ctx *c, struct rnfs_file *f);

/* After a restart the server grants a client it knew its opens back
 * during its grace period - and refuses new ones until grace ends
 * (90 seconds on Linux). Each file holding open state is claimed back
 * as soon as the client has identified itself again; where the server
 * did not restart this fails harmlessly (NO_GRACE) and the state it
 * kept goes on working. */
static void nfs4_reclaim_all(struct rnfs_ctx *c)
{
   struct rnfs_file *f;
   if (c->reclaiming)
      return;                          /* a session set up again mid-reclaim */
   c->reclaiming = 1;
   for (f = c->stateful; f; f = f->next)
      nfs4_open_reclaim(c, f);
   c->reclaiming = 0;
}

/* The verifier and open-owner, made the first time this context
 * identifies itself and kept for its life. */
static void nfs4_identity(struct rnfs_ctx *c)
{
   if (c->have_identity)
      return;
   nfs4_unique(c->verf, 8);
   nfs4_unique(c->owner, 8);
   c->have_identity = 1;
}

static int nfs4_setclientid(struct rnfs_ctx *c)
{
   uint8_t ops[256];
   struct xdr x, r;
   uint8_t verf[8];
   uint64_t clientid;
   char id[32];
   uint32_t st;
   unsigned i;
   static const char hex[] = "0123456789abcdef";

   nfs4_identity(c);
   memcpy(verf, c->verf, 8);
   /* client id string: "retroarch-" and the verifier in hex, unique
    * per context, no secrecy needed */
   memcpy(id, "retroarch-", 10);
   for (i = 0; i < 8; i++)
   {
      id[10 + i * 2]     = hex[verf[i] >> 4];
      id[10 + i * 2 + 1] = hex[verf[i] & 15];
   }
   id[26] = '\0';
   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   xdr_u32(&x, OP_SETCLIENTID);
   memcpy(x.p, verf, 8); x.p += 8;
   xdr_string(&x, id);
   xdr_u32(&x, 0x40000000);             /* callback program: none we serve */
   xdr_string(&x, "tcp");
   xdr_string(&x, "0.0.0.0.0.0");
   xdr_u32(&x, 1);                      /* callback_ident */
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), 1, &r) != 0)
      return -1;
   st = nfs4_res(&r);
   if (c->status != NFS3_OK || st != NFS3_OK)
   {
      rnfs_err_status(c, "SETCLIENTID", NULL, 0,
            c->status != NFS3_OK ? c->status : st);
      return -1;
   }
   clientid = xdr_get_u64(&r);
   xdr_get_fixed(&r, verf, 8);
   if (r.fail)
   {
      rnfs_err(c, "setclientid reply truncated");
      return -1;
   }
   x.p = ops; x.fail = 0;
   xdr_u32(&x, OP_SETCLIENTID_CONFIRM);
   xdr_u64(&x, clientid);
   memcpy(x.p, verf, 8); x.p += 8;
   if (nfs4_compound(c, ops, (size_t)(x.p - ops), 1, &r) != 0)
      return -1;
   st = nfs4_res(&r);
   if (c->status != NFS3_OK || st != NFS3_OK)
   {
      rnfs_err_status(c, "SETCLIENTID_CONFIRM", NULL, 0,
            c->status != NFS3_OK ? c->status : st);
      return -1;
   }
   c->clientid = clientid;
   c->open_seq = 0;
   nfs4_reclaim_all(c);
   return 0;
}

/* NFSv4.1+: the client's identity (EXCHANGE_ID), a session to run in
 * (CREATE_SESSION) and the word that it reclaims nothing from before
 * (RECLAIM_COMPLETE, which servers wait for before new opens).
 *
 * Returns: 0; 1 when the server does not speak this minor version;
 * -1 on any other failure. */
static int nfs4_session_setup(struct rnfs_ctx *c)
{
   uint8_t  ops[256];
   struct xdr x, r;
   uint8_t  verf[8];
   char     id[32];
   uint32_t seq, st, i;
   size_t   n;
   static const char hex[] = "0123456789abcdef";

   c->have_session = 0;
   nfs4_identity(c);
   memcpy(verf, c->verf, 8);
   memcpy(id, "retroarch-", 10);
   for (i = 0; i < 8; i++)
   {
      id[10 + i * 2]     = hex[verf[i] >> 4];
      id[10 + i * 2 + 1] = hex[verf[i] & 15];
   }
   id[26] = '\0';

   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   xdr_u32(&x, OP_EXCHANGE_ID);
   memcpy(x.p, verf, 8); x.p += 8;      /* co_verifier */
   xdr_string(&x, id);                  /* co_ownerid */
   xdr_u32(&x, 0x00010000);             /* EXCHGID4_FLAG_USE_NON_PNFS */
   xdr_u32(&x, 0);                      /* state protection: none */
   xdr_u32(&x, 0);                      /* client implementation id: none */
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), 1, &r) != 0)
      return -1;
   if (c->status == NFS4ERR_MINOR_VERS_MISMATCH)
      return 1;
   st = nfs4_res(&r);
   if (c->status != NFS3_OK || st != NFS3_OK)
   {
      rnfs_err_status(c, "EXCHANGE_ID", NULL, 0,
            c->status != NFS3_OK ? c->status : st);
      return -1;
   }
   c->clientid = xdr_get_u64(&r);
   seq         = xdr_get_u32(&r);

   x.p = ops; x.fail = 0;
   xdr_u32(&x, OP_CREATE_SESSION);
   xdr_u64(&x, c->clientid);
   xdr_u32(&x, seq);
   xdr_u32(&x, 0);                      /* flags: no persistence, no back channel use */
   /* fore channel: this client's buffers, one slot per pipelined READ */
   xdr_u32(&x, 0);                      /* header padding */
   xdr_u32(&x, (uint32_t)c->buf_size);  /* max request */
   xdr_u32(&x, (uint32_t)c->buf_size);  /* max response */
   xdr_u32(&x, 4096);                   /* max response cached */
   xdr_u32(&x, 16);                     /* max operations */
   xdr_u32(&x, RNFS_SLOTS);             /* max requests */
   xdr_u32(&x, 0);                      /* no RDMA */
   /* back channel: not served, kept small */
   xdr_u32(&x, 0);
   xdr_u32(&x, 4096);
   xdr_u32(&x, 4096);
   xdr_u32(&x, 0);
   xdr_u32(&x, 2);
   xdr_u32(&x, 1);
   xdr_u32(&x, 0);
   xdr_u32(&x, 0x40000000);             /* callback program: none we serve */
   xdr_u32(&x, 1);                      /* one callback security flavor: */
   xdr_u32(&x, 0);                      /* AUTH_NONE */
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), 1, &r) != 0)
      return -1;
   st = nfs4_res(&r);
   if (c->status != NFS3_OK || st != NFS3_OK)
   {
      rnfs_err_status(c, "CREATE_SESSION", NULL, 0,
            c->status != NFS3_OK ? c->status : st);
      return -1;
   }
   xdr_get_fixed(&r, c->sessionid, 16);
   xdr_get_u32(&r);                     /* sequence */
   xdr_get_u32(&r);                     /* flags */
   xdr_get_u32(&r);                     /* fore: header padding */
   c->max_request = xdr_get_u32(&r);
   xdr_get_u32(&r);                     /* max response */
   xdr_get_u32(&r);                     /* max cached */
   c->max_ops     = xdr_get_u32(&r);
   n = xdr_get_u32(&r);                 /* max requests: the slots granted */
   if (r.fail || !n)
   {
      rnfs_err(c, "v4 CREATE_SESSION: bad reply");
      return -1;
   }
   c->slots     = (uint32_t)(n < RNFS_SLOTS ? n : RNFS_SLOTS);
   c->read_plus = c->minor >= 2;
   for (i = 0; i < RNFS_SLOTS; i++)
      c->slot_seq[i] = 0;
   c->have_session = 1;
   c->open_seq     = 0;
   /* opens this client held are claimed back before it says it has
    * reclaimed all it will */
   nfs4_reclaim_all(c);

   x.p = ops; x.fail = 0;
   xdr_u32(&x, OP_RECLAIM_COMPLETE);
   xdr_u32(&x, 0);                      /* for every file system */
   if (nfs4_compound(c, ops, (size_t)(x.p - ops), 1, &r) != 0)
      return -1;
   st = nfs4_res(&r);
   if (st != NFS3_OK && st != NFS4ERR_COMPLETE_ALREADY)
   {
      rnfs_err_status(c, "RECLAIM_COMPLETE", NULL, 0, st);
      return -1;
   }
   return 0;
}

/* The newest minor version the server speaks, down to 4.0. */
static int nfs4_establish(struct rnfs_ctx *c)
{
   static const uint8_t minors[] = { 2, 1 };
   unsigned i;
   for (i = 0; i < sizeof(minors); i++)
   {
      int ret;
      c->minor = minors[i];
      if ((ret = nfs4_session_setup(c)) == 0)
         return 0;
      if (ret < 0)
         return -1;
   }
   c->minor = 0;
   return nfs4_setclientid(c);
}

/* The export root: PUTROOTFH then LOOKUP down the pseudo path. */
/* PUTROOTFH, a LOOKUP per component of @path, GETFH: the handle of
 * @path in the server's pseudo-filesystem into c->root. With @note,
 * a refusal says which operation the server refused, and how.
 *
 * Returns: 0; -1 when the path is not there; -2 when the call itself
 * failed, which no other path would change. */
static int nfs4_mount_path(struct rnfs_ctx *c, const char *path, int note)
{
   size_t   cap = NFS3_FHSIZE + 64 + strlen(path) * 2 + 32;
   uint8_t *ops = (uint8_t*)malloc(cap);
   struct xdr x, r;
   const char *p = path;
   unsigned n = 1, i;
   uint32_t st = NFS3_OK;
   int ret = -1;

   if (!ops)
   {
      rnfs_err(c, "out of memory");
      return -2;
   }
   x.p = ops; x.end = ops + cap; x.fail = 0;
   xdr_u32(&x, OP_PUTROOTFH);
   for (;;)
   {
      const char *e;
      size_t len;
      while (*p == '/')
         p++;
      if (!*p)
         break;
      e   = strchr(p, '/');
      len = e ? (size_t)(e - p) : strlen(p);
      xdr_u32(&x, OP_LOOKUP);
      xdr_opaque(&x, p, len);
      n++;
      p = e ? e : p + len;
   }
   xdr_u32(&x, OP_GETFH); n++;
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), n, &r) != 0)
   {
      ret = -2;
      goto done;
   }
   for (i = 0; i < n; i++)
      if ((st = nfs4_res(&r)) != NFS3_OK)
         break;
   if (st == NFS3_OK && xdr_get_fh(&r, &c->root) == 0)
      ret = 0;
   else if (note && st == NFS3_OK)
      rnfs_err(c, "v4 mount: bad GETFH reply");
   else if (note)
   {
      const char *step = "mount: LOOKUP";
      if (i == 0)
         step = "mount: PUTROOTFH";
      else if (i == n - 1)
         step = "mount: GETFH";
      rnfs_err_status(c, step, (i == 0 || i == n - 1) ? NULL : path,
            (int)i - 1, st);
   }
done:
   free(ops);
   return ret;
}

/* The export as a v4 path. Servers may root the v4 namespace below the
 * v3 export paths (Linux's fsid=0, a Ganesha Pseudo of /): /media
 * exported as the root is "/" to v4, and /media/user is "/user". When
 * the export as given is not there and its first component is not in
 * the namespace either, that component is taken to lie above the v4
 * root and is dropped, down to the root itself, so the path a user
 * knows from v3 or another client finds its directory. A first
 * component the namespace does have means the path is simply wrong:
 * that is refused. */
static int nfs4_mount(struct rnfs_ctx *c)
{
   const char *p = c->export_path;

   for (;;)
   {
      char        first[256];
      const char *e;
      size_t      len;
      int         ret = nfs4_mount_path(c, p, 1);
      if (ret == 0)
         return 0;
      if (ret == -2)
         return -1;                    /* the call failed, not the path */
      while (*p == '/')
         p++;
      if (!*p)
         break;                        /* the root itself was not there */
      e   = strchr(p, '/');
      len = e ? (size_t)(e - p) : strlen(p);
      if (!e || len >= sizeof(first))
      {
         /* one component left and not found: the namespace root is
          * all that remains to try */
         p = "";
         continue;
      }
      memcpy(first, p, len);
      first[len] = '\0';
      if ((ret = nfs4_mount_path(c, first, 0)) == 0)
         break;                        /* it is there: the rest is wrong */
      if (ret == -2)
         return -1;
      p = e;
   }
   /* the last whole path tried has said why */
   return -1;
}

static int nfs4_walk(struct rnfs_ctx *c, const char *path, struct rnfs_fh *fh,
      struct rnfs_stat *st, int parent, char *last, size_t last_len);

/* Walk @path from the root with LOOKUPs in one COMPOUND, ending with
 * GETFH and GETATTR; with @parent the last component is left for the
 * caller in @last. */
static int nfs4_walk_once(struct rnfs_ctx *c, const char *path, struct rnfs_fh *fh,
      struct rnfs_stat *st, int parent, char *last, size_t last_len)
{
   /* PUTFH, a LOOKUP per path component, GETFH, GETATTR: sized for the
    * path on the heap rather than a large stack frame */
   size_t   cap = NFS3_FHSIZE + 64 + strlen(path) * 2 + 300;
   uint8_t *ops = (uint8_t*)malloc(cap);
   struct xdr x, r;
   const char *p = path;
   unsigned n = 1, i;
   uint32_t rs;
   int ret = -1;

   if (!ops)
   {
      rnfs_err(c, "out of memory");
      return -1;
   }
   if (last)
      last[0] = '\0';
   x.p = ops; x.end = ops + cap; x.fail = 0;
   nfs4_put_fh(&x, &c->root);
   for (;;)
   {
      const char *e, *q;
      size_t len;
      while (*p == '/')
         p++;
      if (!*p)
         break;
      e   = strchr(p, '/');
      len = e ? (size_t)(e - p) : strlen(p);
      if (len >= 256)
      {
         rnfs_err(c, "name too long");
         goto done;
      }
      if (parent)
      {
         q = e;
         while (q && *q == '/')
            q++;
         if (!q || !*q)
         {
            if (len + 1 > last_len)
               goto done;
            memcpy(last, p, len);
            last[len] = '\0';
            break;
         }
      }
      xdr_u32(&x, OP_LOOKUP);
      xdr_opaque(&x, p, len);
      n++;
      p = e ? e : p + len;
   }
   xdr_u32(&x, OP_GETFH); n++;
   nfs4_getattr_req(&x); n++;
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), n, &r) != 0)
      goto done;
   for (i = 0; i < n - 2; i++)
      if ((rs = nfs4_res(&r)) != NFS3_OK)
      {
         rnfs_err_status(c, i == 0 ? "PUTFH" : "LOOKUP",
               i == 0 ? NULL : path, (int)i - 1, rs);
         goto done;
      }
   if ((rs = nfs4_res(&r)) != NFS3_OK)
   {
      rnfs_err_status(c, "GETFH", NULL, 0, rs);
      goto done;
   }
   if (xdr_get_fh(&r, fh) != 0)
   {
      rnfs_err(c, "v4 GETFH: bad reply");
      goto done;
   }
   if ((rs = nfs4_res(&r)) != NFS3_OK)
   {
      rnfs_err_status(c, "GETATTR", NULL, 0, rs);
      goto done;
   }
   {
      struct rnfs_stat tmp;
      if (nfs4_get_fattr(&r, &tmp) != 0)
      {
         rnfs_err(c, "v4 GETATTR: bad reply");
         goto done;
      }
      if (st)
         *st = tmp;
   }
   ret = 0;
done:
   free(ops);
   return ret;
}

/* Where a file is, for a COMPOUND that does something with it to say how
 * to get there: LOOKUPs from the root, or for a deep one the handle of
 * its directory, as a server takes only so many operations at once. */
#define NFS4_LOOKUPS 4
/* PUTFH, the LOOKUPs */
#define NFS4_WHERE_SIZE (8 + NFS3_FHSIZE + NFS4_LOOKUPS * (8 + 256))

struct nfs4_where
{
   struct rnfs_fh fh;
   const char    *path;
   unsigned       n;         /* LOOKUPs from @fh on */
   char           last[256]; /* with @parent, the name in there */
};

/* The next component at *@p, which is moved past it; its length */
static size_t nfs4_component(const char **p, const char **name)
{
   const char *q = *p;
   while (*q == '/')
      q++;
   *name = q;
   while (*q && *q != '/')
      q++;
   *p = q;
   return (size_t)(q - *name);
}

static int nfs4_find(struct rnfs_ctx *c, struct nfs4_where *w,
      const char *path, int parent)
{
   const char *p = path, *name, *last = NULL;
   size_t      len, last_len = 0;
   unsigned    n = 0;

   c->status  = RNFS_STATUS_NONE;
   w->last[0] = '\0';
   w->path    = path;
   while ((len = nfs4_component(&p, &name)))
   {
      if (len >= 256)
      {
         rnfs_err(c, "name too long");
         return -1;
      }
      last     = name;
      last_len = len;
      n++;
   }
   if (parent && n)
   {
      memcpy(w->last, last, last_len);
      w->last[last_len] = '\0';
      n--;
   }
   /* the most there is around two of these is a RENAME with its SAVEFH and
    * a SEQUENCE: 13 with these LOOKUPs */
   if (!n || (n <= NFS4_LOOKUPS && (!c->have_session || c->max_ops >= 13)))
   {
      w->fh = c->root;
      w->n  = n;
      return 0;
   }
   w->n = 0;
   return nfs4_walk(c, path, &w->fh, NULL, parent, parent ? w->last : NULL,
         parent ? sizeof(w->last) : 0);
}

/* 1 + w->n operations */
static void nfs4_put_where(struct xdr *x, const struct nfs4_where *w)
{
   const char *p = w->path, *name;
   unsigned    i;
   nfs4_put_fh(x, &w->fh);
   for (i = 0; i < w->n; i++)
   {
      size_t len = nfs4_component(&p, &name);
      xdr_u32(x, OP_LOOKUP);
      xdr_opaque(x, name, len);
   }
}

/* Their results; 0 when they got there */
static int nfs4_where_res(struct rnfs_ctx *c, struct xdr *r,
      const struct nfs4_where *w)
{
   unsigned i;
   for (i = 0; i <= w->n; i++)
   {
      uint32_t rs = nfs4_res(r);
      if (rs != NFS3_OK)
      {
         rnfs_err_status(c, i ? "LOOKUP" : "PUTFH", i ? w->path : NULL,
               (int)i - 1, rs);
         return -1;
      }
   }
   return 0;
}

/* A stateid in a reply, written to @stateid only when whole. */
static int nfs4_get_stateid(struct xdr *r, uint8_t *stateid)
{
   uint8_t sid[16];
   xdr_get_fixed(r, sid, 16);
   if (r->fail)
      return -1;
   memcpy(stateid, sid, 16);
   return 0;
}

/* OPEN4resok up to its delegation: stateid, change_info (atomic +
 * 2 x u64), rflags, attrset. No delegation is asked for, so a granted
 * one is refused. @stateid is written only for a whole result. */
static int nfs4_open_res(struct xdr *r, uint8_t *stateid, uint32_t *rflags)
{
   uint8_t  sid[16];
   uint32_t nb;
   xdr_get_fixed(r, sid, 16);
   xdr_get_u32(r); xdr_get_u64(r); xdr_get_u64(r);
   *rflags = xdr_get_u32(r);
   nb      = xdr_get_u32(r);            /* attrset */
   while (nb-- && !r->fail)
      xdr_get_u32(r);
   if (xdr_get_u32(r) != 0 || r->fail)  /* delegation type */
      return -1;
   memcpy(stateid, sid, 16);
   return 0;
}

/* OPEN for writing of @name in the current directory, which makes it */
static void nfs4_put_open(struct rnfs_ctx *c, struct xdr *x,
      const char *name, int truncate)
{
   xdr_u32(x, OP_OPEN);
   xdr_u32(x, c->open_seq);
   xdr_u32(x, 2);                       /* OPEN4_SHARE_ACCESS_WRITE */
   xdr_u32(x, 0);                       /* share_deny none */
   xdr_u64(x, c->clientid);
   xdr_opaque(x, c->owner, 8);          /* open_owner */
   xdr_u32(x, 1);                       /* OPEN4_CREATE */
   xdr_u32(x, 0);                       /* UNCHECKED4 */
   xdr_u32(x, 2); xdr_u32(x, truncate ? FATTR4_W0_SIZE : 0); xdr_u32(x, FATTR4_W1_MODE);
   if (truncate)
   {
      xdr_u32(x, 12);
      xdr_u64(x, 0);
      xdr_u32(x, 0644);
   }
   else
   {
      xdr_u32(x, 4);
      xdr_u32(x, 0644);
   }
   xdr_u32(x, 0);                       /* CLAIM_NULL */
   xdr_string(x, name);
}

/* OPEN with create at @w, then OPEN_CONFIRM when asked; the result
 * stateid is CLOSEd by rnfs_close. */
static int nfs4_open_create(struct rnfs_ctx *c, const struct nfs4_where *w,
      int truncate, struct rnfs_file *f)
{
   uint8_t ops[NFS4_WHERE_SIZE + 400];
   struct xdr x, r;
   uint32_t rflags;

   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   nfs4_put_where(&x, w);
   nfs4_put_open(c, &x, w->last, truncate);
   xdr_u32(&x, OP_GETFH);
   nfs4_getattr_req(&x);
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), w->n + 4, &r) != 0
         || nfs4_where_res(c, &r, w) != 0)
      return -1;
   if (nfs4_res(&r) != NFS3_OK)
   {
      rnfs_err(c, "create failed");
      return -1;
   }
   c->open_seq++;
   if (nfs4_open_res(&r, f->stateid, &rflags) != 0)
      return -1;
   if (nfs4_res(&r) != NFS3_OK || xdr_get_fh(&r, &f->fh) != 0)
      return -1;
   if (nfs4_res(&r) == NFS3_OK)
   {
      struct rnfs_stat st;
      if (nfs4_get_fattr(&r, &st) == 0)
         f->size = st.size;
   }
   f->opened = 1;
   nfs4_state_link(c, f);
   if (rflags & 2)                      /* OPEN4_RESULT_CONFIRM */
   {
      x.p = ops; x.fail = 0;
      nfs4_put_fh(&x, &f->fh);
      xdr_u32(&x, OP_OPEN_CONFIRM);
      memcpy(x.p, f->stateid, 16); x.p += 16;
      xdr_u32(&x, c->open_seq);
      if (nfs4_compound(c, ops, (size_t)(x.p - ops), 2, &r) != 0)
         return -1;
      if (nfs4_res(&r) != NFS3_OK || nfs4_res(&r) != NFS3_OK)
      {
         rnfs_err(c, "open confirm failed");
         return -1;
      }
      c->open_seq++;
      if (nfs4_get_stateid(&r, f->stateid) != 0)
         return -1;
   }
   return 0;
}

/* Open state the server no longer has: its lease ran out on a server
 * that reclaims, or it restarted. Read-only files carry none. */
static int nfs4_state_lost(uint32_t st)
{
   return st == NFS4ERR_STALE_STATEID || st == NFS4ERR_BAD_STATEID
       || st == NFS4ERR_EXPIRED       || st == NFS4ERR_ADMIN_REVOKED;
}

/* NFSv4.0 after a server restart: take the open back (CLAIM_PREVIOUS)
 * by its handle, as the same client the server knew before, which it
 * grants during its grace period - when an ordinary open is refused
 * until grace ends, which on Linux is 90 seconds.
 *
 * Returns: 0; -1 with c->status NFS4ERR_NO_GRACE when the server is
 * not in grace (the open goes by path then), or another failure. */
static int nfs4_open_reclaim(struct rnfs_ctx *c, struct rnfs_file *f)
{
   uint8_t  ops[NFS3_FHSIZE + 96];
   struct xdr x, r;
   uint32_t rflags, st;

   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   nfs4_put_fh(&x, &f->fh);
   xdr_u32(&x, OP_OPEN);
   xdr_u32(&x, c->open_seq);
   xdr_u32(&x, 2);                      /* OPEN4_SHARE_ACCESS_WRITE, as opened */
   xdr_u32(&x, 0);                      /* share_deny none */
   xdr_u64(&x, c->clientid);
   xdr_opaque(&x, c->owner, 8);         /* open_owner */
   xdr_u32(&x, 0);                      /* OPEN4_NOCREATE */
   xdr_u32(&x, 1);                      /* CLAIM_PREVIOUS */
   xdr_u32(&x, 0);                      /* delegation: none */
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), 2, &r) != 0)
      return -1;
   if (nfs4_res(&r) != NFS3_OK || (st = nfs4_res(&r)) != NFS3_OK)
      return -1;
   c->open_seq++;
   if (nfs4_open_res(&r, f->stateid, &rflags) != 0)
      return -1;
   f->opened = 1;
   nfs4_state_link(c, f);
   if (rflags & 2)                      /* OPEN4_RESULT_CONFIRM */
   {
      x.p = ops; x.fail = 0;
      nfs4_put_fh(&x, &f->fh);
      xdr_u32(&x, OP_OPEN_CONFIRM);
      memcpy(x.p, f->stateid, 16); x.p += 16;
      xdr_u32(&x, c->open_seq);
      if (nfs4_compound(c, ops, (size_t)(x.p - ops), 2, &r) != 0
            || nfs4_res(&r) != NFS3_OK || nfs4_res(&r) != NFS3_OK)
         return -1;
      c->open_seq++;
      if (nfs4_get_stateid(&r, f->stateid) != 0)
         return -1;
   }
   return 0;
}

/* Open @f again by the path it was opened with, keeping its position:
 * a fresh OPEN state for one the server lost. */
static int nfs4_reopen(struct rnfs_ctx *c, struct rnfs_file *f)
{
   struct nfs4_where w;
   uint64_t offset = f->offset, size = f->size;
   if (!f->path)
      return -1;
   /* 4.0 after a restart: the server is in grace and refuses a new
    * open until it ends, but grants this client its old ones back. A
    * server that restarted knows the client no more until it says who
    * it is again - the same identity, which the server remembers. 4.1
    * says RECLAIM_COMPLETE when it sets up a session, so its server
    * can end grace for it at once and the open below goes through. */
   if (!c->minor)
   {
      if (nfs4_open_reclaim(c, f) == 0)
         goto done;
      if (     (c->status == NFS4ERR_STALE_CLIENTID || c->status == NFS4ERR_EXPIRED)
            && nfs4_setclientid(c) == 0 && nfs4_open_reclaim(c, f) == 0)
         goto done;
   }
   if (nfs4_find(c, &w, f->path, 1) != 0 || !w.last[0])
      return -1;
   if (nfs4_open_create(c, &w, 0, f) != 0)
   {
      /* the client itself expired, not only its open: identify again
       * - the same identity, so a server that kept anything keeps it -
       * then open */
      if (c->status != NFS4ERR_EXPIRED && c->status != NFS4ERR_STALE_CLIENTID)
         return -1;
      if ((c->minor ? nfs4_session_setup(c) : nfs4_setclientid(c)) != 0
            || nfs4_open_create(c, &w, 0, f) != 0)
         return -1;
   }
done:
   f->offset = offset;
   if (size > f->size)
      f->size = size;
   return 0;
}

/* As rnfs_walk(): walked again on a new connection when the old one
 * went. */
static int nfs4_walk(struct rnfs_ctx *c, const char *path, struct rnfs_fh *fh,
      struct rnfs_stat *st, int parent, char *last, size_t last_len)
{
   uint8_t silent;
   /* a path refused before any request is sent has no status */
   c->status = RNFS_STATUS_NONE;
   if (nfs4_walk_once(c, path, fh, st, parent, last, last_len) == 0)
      return 0;
   if (c->fd >= 0 || c->redialing || (c->one_try && c->timed_out))
      return -1;
   silent = c->timed_out;
   if (nfs4_walk_once(c, path, fh, st, parent, last, last_len) == 0)
      return 0;
   rnfs_keep_silence(c, silent);
   return -1;
}

/* With @st, what the file is then as well */
static int nfs4_close(struct rnfs_ctx *c, struct rnfs_file *f,
      struct rnfs_stat *st)
{
   uint8_t ops[NFS3_FHSIZE + 64];
   int     ret = 0;
   struct xdr x, r;
   if (!f->opened)
      return 0;
   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   nfs4_put_fh(&x, &f->fh);
   if (st)
      nfs4_getattr_req(&x);
   xdr_u32(&x, OP_CLOSE);
   xdr_u32(&x, c->open_seq);
   memcpy(x.p, f->stateid, 16); x.p += 16;
   if (nfs4_compound(c, ops, (size_t)(x.p - ops), st ? 3 : 2, &r) != 0)
      return -1;
   if (nfs4_res(&r) != NFS3_OK)
      return -1;
   if (st)
   {
      if (nfs4_res(&r) != NFS3_OK)
         return nfs4_close(c, f, NULL) == 0 ? 1 : -1;
      if (nfs4_get_fattr(&r, st) != 0)
         ret = 1;
   }
   if (nfs4_res(&r) != NFS3_OK)
      return -1;
   c->open_seq++;
   f->opened = 0;
   return ret;
}


static int64_t nfs4_write(struct rnfs_ctx *c, struct rnfs_file *f, const void *buf, size_t len)
{
   const uint8_t *in = (const uint8_t*)buf;
   size_t done = 0;
   while (done < len)
   {
      uint8_t *ops = nfs4_ops_place(c);
      uint8_t  sid[16];                 /* the state this WRITE goes with */
      struct xdr x, r;
      uint32_t count;
      size_t n = len - done;
      if (n > c->io_size)
         n = c->io_size;
      x.p = ops; x.end = c->tx + c->buf_size; x.fail = 0;
      nfs4_put_fh(&x, &f->fh);
      xdr_u32(&x, OP_WRITE_OP);
      memcpy(sid, f->stateid, 16);
      memcpy(x.p, sid, 16); x.p += 16;
      xdr_u64(&x, f->offset);
      xdr_u32(&x, 2);                   /* FILE_SYNC4 */
      xdr_opaque(&x, in + done, n);
      if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), 2, &r) != 0)
         return -1;
      if (     f->opened && nfs4_state_lost(c->status) && !c->stale_state
            && memcmp(sid, f->stateid, 16) != 0)
      {
         /* the call found the connection gone and the dial that mended
          * it took the open back (a reclaim): the state is fresh, only
          * this WRITE carried the old one */
         c->stale_state = 1;
         continue;
      }
      if (f->opened && nfs4_state_lost(c->status) && !c->stale_state)
      {
         /* the same octets at the same offset, FILE_SYNC: safe to send
          * again once the file is open again */
         c->stale_state = 1;
         if (nfs4_reopen(c, f) != 0)
         {
            c->stale_state = 0;
            rnfs_err(c, "write: open state lost");
            return -1;
         }
         continue;
      }
      c->stale_state = 0;
      if (nfs4_res(&r) != NFS3_OK || nfs4_res(&r) != NFS3_OK)
      {
         rnfs_err(c, "write failed");
         return -1;
      }
      count = xdr_get_u32(&r);
      if (r.fail || count > n)
      {
         rnfs_err(c, "bad write reply");
         return -1;
      }
      done      += count;
      f->offset += count;
      if (f->offset > f->size)
         f->size = f->offset;
      if (count == 0)
         break;
   }
   return (int64_t)done;
}

static int nfs4_set_size(struct rnfs_ctx *c, const struct rnfs_file *f, uint64_t size)
{
   uint8_t ops[NFS3_FHSIZE + 64];
   struct xdr x, r;
   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   nfs4_put_fh(&x, &f->fh);
   xdr_u32(&x, OP_SETATTR);
   memcpy(x.p, f->stateid, 16); x.p += 16;
   xdr_u32(&x, 2); xdr_u32(&x, FATTR4_W0_SIZE); xdr_u32(&x, 0);
   xdr_u32(&x, 8); xdr_u64(&x, size);
   if (nfs4_compound(c, ops, (size_t)(x.p - ops), 2, &r) != 0)
      return -1;
   if (nfs4_res(&r) != NFS3_OK || nfs4_res(&r) != NFS3_OK)
   {
      rnfs_err(c, "setattr failed");
      return -1;
   }
   return 0;
}

/* CREATE of the directory @name in the current one */
static void nfs4_put_mkdir(struct xdr *x, const char *name)
{
   xdr_u32(x, OP_CREATE);
   xdr_u32(x, NF4DIR);
   xdr_string(x, name);
   xdr_u32(x, 2); xdr_u32(x, 0); xdr_u32(x, FATTR4_W1_MODE);
   xdr_u32(x, 4); xdr_u32(x, 0755);
}

static void nfs4_put_remove(struct xdr *x, const char *name)
{
   xdr_u32(x, OP_REMOVE);
   xdr_string(x, name);
}

/* REMOVE or CREATE(directory) of the last component under its parent. */
static int nfs4_dirop(struct rnfs_ctx *c, int mkdir, const char *path)
{
   struct nfs4_where w;
   uint8_t ops[NFS4_WHERE_SIZE + 300];
   struct xdr x, r;
   if (nfs4_find(c, &w, path, 1) != 0 || !w.last[0])
      return -1;
   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   nfs4_put_where(&x, &w);
   if (mkdir)
      nfs4_put_mkdir(&x, w.last);
   else
      nfs4_put_remove(&x, w.last);
   if (x.fail || nfs4_compound(c, ops, (size_t)(x.p - ops), w.n + 2, &r) != 0
         || nfs4_where_res(c, &r, &w) != 0)
      return -1;
   if (nfs4_res(&r) != NFS3_OK)
   {
      rnfs_err(c, mkdir ? "mkdir failed" : "remove failed");
      return -1;
   }
   return 0;
}

/* What nfs4_rename() works in: too much for a console thread's stack */
struct nfs4_rename_buf
{
   struct nfs4_where from;
   struct nfs4_where to;
   uint8_t           ops[2 * NFS4_WHERE_SIZE + 600];
};

static int nfs4_rename_in(struct rnfs_ctx *c, struct nfs4_rename_buf *b,
      const char *from, const char *to, int link)
{
   struct xdr x, r;
   if (     nfs4_find(c, &b->from, from, !link) != 0
         || (!link && !b->from.last[0])
         || nfs4_find(c, &b->to, to, 1) != 0 || !b->to.last[0])
      return -1;
   /* saved fh = source dir, or the file to link; current fh = target dir */
   x.p = b->ops; x.end = b->ops + sizeof(b->ops); x.fail = 0;
   nfs4_put_where(&x, &b->from);
   xdr_u32(&x, OP_SAVEFH);
   nfs4_put_where(&x, &b->to);
   xdr_u32(&x, link ? OP_LINK : OP_RENAME);
   if (!link)
      xdr_string(&x, b->from.last);
   xdr_string(&x, b->to.last);
   if (     x.fail
         || nfs4_compound(c, b->ops, (size_t)(x.p - b->ops),
               b->from.n + b->to.n + 4, &r) != 0
         || nfs4_where_res(c, &r, &b->from) != 0)
      return -1;
   if (     nfs4_res(&r) != NFS3_OK || nfs4_where_res(c, &r, &b->to) != 0
         || nfs4_res(&r) != NFS3_OK)
   {
      rnfs_err(c, link ? "link failed" : "rename failed");
      return -1;
   }
   return 0;
}

/* RENAME, or LINK of a file under a second name */
static int nfs4_rename(struct rnfs_ctx *c, const char *from, const char *to,
      int link)
{
   int ret;
   struct nfs4_rename_buf *b = (struct nfs4_rename_buf*)malloc(sizeof(*b));
   if (!b)
   {
      rnfs_err(c, "out of memory");
      return -1;
   }
   ret = nfs4_rename_in(c, b, from, to, link);
   free(b);
   return ret;
}

static const struct rnfs_fh *rnfs_dcache_get(struct rnfs_ctx *c, const char *key);
static void rnfs_dcache_put(struct rnfs_ctx *c, const char *key,
      const struct rnfs_fh *fh);
static void rnfs_dcache_flush(struct rnfs_ctx *c);

/* change_info: atomic, before and after */
static void nfs4_skip_change(struct xdr *r)
{
   xdr_get_u32(r); xdr_get_u64(r); xdr_get_u64(r);
}

/* As rnfs_replace_same(), or with no @from as rnfs_remove_same(), @keep
 * being its @aside. The names but for @to are in the directory @dir. One
 * COMPOUND: the lock is made, the file looked at (VERIFY, which stops it
 * all when it is another), and once that is done the lock removed. @ops
 * holds NFS4_IF_SAME_SIZE bytes. */
#define NFS4_IF_SAME_SIZE (4 * (NFS3_FHSIZE + 8) + 6 * 264 + 160)
static int nfs4_if_same(struct rnfs_ctx *c, uint8_t *ops,
      const struct rnfs_fh *dir,
      const char *from, const char *name, const char *keep,
      const char *lock, const struct rnfs_stat *was)
{
   struct xdr        x, r;
   struct xdr        end;
   unsigned          n      = 7;
   uint32_t          status;
   int               ret    = -1;
   int               linked = 0;

   x.p = ops; x.end = ops + NFS4_IF_SAME_SIZE; x.fail = 0;
   nfs4_put_fh(&x, dir);
   nfs4_put_mkdir(&x, lock);
   nfs4_put_fh(&x, dir);
   xdr_u32(&x, OP_LOOKUP);
   xdr_string(&x, name);
   xdr_u32(&x, OP_VERIFY);
   xdr_u32(&x, 2); xdr_u32(&x, FATTR4_W0_SIZE); xdr_u32(&x, FATTR4_W1_TIME_MODIFY);
   xdr_u32(&x, 8 + 12);
   xdr_u64(&x, was->size);
   xdr_u64(&x, was->mtime);
   xdr_u32(&x, was->mtime_nsec);
   if (from && keep)
   {
      xdr_u32(&x, OP_SAVEFH);
      nfs4_put_fh(&x, dir);
      xdr_u32(&x, OP_LINK);
      xdr_string(&x, keep);
      n += 2;
   }
   else
      nfs4_put_fh(&x, dir);
   if (from || keep)
   {
      xdr_u32(&x, OP_SAVEFH);
      xdr_u32(&x, OP_RENAME);
      xdr_string(&x, from ? from : name);
      xdr_string(&x, from ? name : keep);
      n += 2;
   }
   else
   {
      nfs4_put_remove(&x, name);
      n++;
   }
   nfs4_put_remove(&x, lock);
   /* Once the lock is made it is not to be made again */
   if (x.fail || nfs4_compound_until(c, ops, (size_t)(x.p - ops), n, 2, &r) != 0)
      return -1;
   if (c->status == NFS3_OK)
      return 0;
   if (nfs4_res(&r) != NFS3_OK)                            /* PUTFH */
      return -1;
   if (nfs4_res(&r) != NFS3_OK)                            /* CREATE */
   {
      if (c->status != RNFS_STATUS_EXIST)
         return c->status == NFS3ERR_STALE ? -1 : 1;
      c->status = RNFS_STATUS_LOCKED;
      return -1;
   }
   nfs4_skip_change(&r);
   {
      uint32_t words = xdr_get_u32(&r);
      while (words-- && !r.fail)
         xdr_get_u32(&r);
   }
   status = c->status;
   if (nfs4_res(&r) != NFS3_OK || nfs4_res(&r) != NFS3_OK) /* PUTFH, LOOKUP */
      goto unlock;
   if (nfs4_res(&r) != NFS3_OK)                            /* VERIFY */
   {
      if (status != RNFS_STATUS_NOT_SAME)
         ret = 1;
      goto unlock;
   }
   if (from && keep)
   {
      if (     nfs4_res(&r) != NFS3_OK || nfs4_res(&r) != NFS3_OK
            || nfs4_res(&r) != NFS3_OK)                    /* LINK */
      {
         if (status != RNFS_STATUS_EXIST)
            ret = 1;
         goto unlock;
      }
      nfs4_skip_change(&r);
      linked = 1;
   }
   else if (nfs4_res(&r) != NFS3_OK)
      goto unlock;
   if (from || keep)
   {
      if (nfs4_res(&r) != NFS3_OK || nfs4_res(&r) != NFS3_OK)
         goto last;
      nfs4_skip_change(&r);
   }
   else if (nfs4_res(&r) != NFS3_OK)
      goto last;
   /* All but the end of the lock */
   ret    = 0;
   linked = 0;
last:
   /* A file that is not there is not the one at @to, by now */
   if (status == NFS3ERR_NOENT)
      status = NFS3ERR_IO;
unlock:
   end.p = ops; end.end = ops + NFS4_IF_SAME_SIZE; end.fail = 0;
   nfs4_put_fh(&end, dir);
   nfs4_put_remove(&end, lock);
   if (linked)
      nfs4_put_remove(&end, keep);
   nfs4_compound(c, ops, (size_t)(end.p - ops), linked ? 3 : 2, &r);
   if (ret == 1 && (status == NFS4ERR_GRACE || status == NFS4ERR_DELAY))
      ret    = -1;
   c->status = ret == 0 ? NFS3_OK : status;
   if (ret != 0)
      rnfs_err(c, "not replaced");
   return ret;
}

/* As rnfs_place_new(), the names being in the directory @dir. @ops as for
 * nfs4_if_same() */
static int nfs4_if_none(struct rnfs_ctx *c, uint8_t *ops,
      const struct rnfs_fh *dir, const char *from, const char *name)
{
   struct xdr x, r;
   unsigned   i;

   x.p = ops; x.end = ops + NFS4_IF_SAME_SIZE; x.fail = 0;
   nfs4_put_fh(&x, dir);
   xdr_u32(&x, OP_LOOKUP);
   xdr_string(&x, from);
   xdr_u32(&x, OP_SAVEFH);
   nfs4_put_fh(&x, dir);
   xdr_u32(&x, OP_LINK);
   xdr_string(&x, name);
   nfs4_put_remove(&x, from);
   /* Once the link is made it is not to be made again */
   if (x.fail || nfs4_compound_until(c, ops, (size_t)(x.p - ops), 6, 5, &r) != 0)
      return -1;
   if (c->status == NFS3_OK)
      return 0;
   for (i = 0; i < 5; i++)
   {
      if (nfs4_res(&r) == NFS3_OK)
         continue;
      rnfs_err(c, "link failed");
      /* Of the link itself: that there are none is for rnfs_link() to say */
      return i == 4 && c->status != RNFS_STATUS_EXIST
         && c->status != NFS4ERR_GRACE && c->status != NFS4ERR_DELAY ? 1 : -1;
   }
   c->status = NFS3_OK;
   return 2;
}

/* The name of @path in the directory that is the first @dir octets of @to,
 * or NULL when it is in another or too long for one */
static const char *nfs4_beside(const char *path, const char *to, size_t dir)
{
   return !strncmp(path, to, dir) && !strchr(path + dir, '/')
      && path[dir] && strlen(path + dir) < 256 ? path + dir : NULL;
}

/* Those with the directory's handle, which is kept: the way there is not
 * asked for with every file. With no @was, there is to be none at @to. */
static int nfs4_same(struct rnfs_ctx *c, const char *from, const char *to,
      const char *keep, const char *lock, const struct rnfs_stat *was)
{
   char        key[RNFS_DCACHE_PATH];
   const char *slash = strrchr(to, '/');
   size_t      dir   = slash ? (size_t)(slash + 1 - to) : 0;
   const char *name  = nfs4_beside(to, to, dir);
   unsigned    tries = 15;
   int         again;
   int         ret;
   uint8_t    *ops;

   /* 11 at most, and a SEQUENCE */
   if (     !name || dir >= sizeof(key) || (c->have_session && c->max_ops < 12)
         || (from && !(from = nfs4_beside(from, to, dir)))
         || (keep && !(keep = nfs4_beside(keep, to, dir)))
         || (was && !(lock = nfs4_beside(lock, to, dir))))
      return 1;
   if (!(ops = (uint8_t*)malloc(NFS4_IF_SAME_SIZE)))
   {
      rnfs_err(c, "out of memory");
      return -1;
   }
   memcpy(key, to, dir);
   key[dir] = '\0';
   for (again = 0; ; again++)
   {
      const struct rnfs_fh *known = rnfs_dcache_get(c, key);
      struct rnfs_fh        fh;
      if (known)
         fh = *known;
      else
      {
         if (nfs4_walk(c, key, &fh, NULL, 0, NULL, 0) != 0)
         {
            ret = -1;
            break;
         }
         rnfs_dcache_put(c, key, &fh);
      }
      if (!was)
         ret = nfs4_if_none(c, ops, &fh, from, name);
      else
         ret = nfs4_if_same(c, ops, &fh, from, name, keep, lock, was);
      /* put off after the lock was made, which is gone again: from the
       * start, as nfs4_compound() does */
      while (  was && ret == -1 && tries
            && (c->status == NFS4ERR_GRACE || c->status == NFS4ERR_DELAY))
      {
         tries--;
         nfs4_wait_ms(1000);
         ret = nfs4_if_same(c, ops, &fh, from, name, keep, lock, was);
      }
      if (     ret != -1 || !known || again
            || (c->status != NFS3ERR_STALE && c->status != NFS3ERR_BADHANDLE))
         break;
      rnfs_dcache_flush(c);
   }
   free(ops);
   return ret;
}

/* The rest of a READDIR reply at @r: its cookie verifier, then the
 * entry list taken into d->buf as received. @d is left as it was for
 * a reply cut short. */
static int rnfs_readdir_take(struct rnfs_dir *d, struct xdr *r)
{
   uint8_t verf[8];
   size_t  n;
   xdr_get_fixed(r, verf, 8);
   if (r->fail)
      return -1;
   memcpy(d->cookieverf, verf, 8);
   n = (size_t)(r->end - r->p);
   if (n > NFS3_MAX_IO)
      n = NFS3_MAX_IO;
   memcpy(d->buf, r->p, n);
   d->buf_len = n;
   d->buf_off = 0;
   return 0;
}

/* One READDIR page into d->buf: entries of cookie, name, fattr4. */
static int nfs4_readdir_fill(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   uint8_t ops[NFS3_FHSIZE + 64];
   struct xdr x, r;
   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   nfs4_put_fh(&x, &d->fh);
   xdr_u32(&x, OP_READDIR);
   xdr_u64(&x, d->cookie);
   memcpy(x.p, d->cookieverf, 8); x.p += 8;
   xdr_u32(&x, 8192);                   /* dircount */
   xdr_u32(&x, NFS3_MAX_IO);            /* maxcount */
   xdr_u32(&x, 2); xdr_u32(&x, FATTR4_W0_TYPE | FATTR4_W0_SIZE); xdr_u32(&x, FATTR4_W1_TIME_MODIFY);
   if (nfs4_compound(c, ops, (size_t)(x.p - ops), 2, &r) != 0)
      return -1;
   {
      uint32_t st;
      if ((st = nfs4_res(&r)) != NFS3_OK || (st = nfs4_res(&r)) != NFS3_OK)
      {
         rnfs_err_status(c, "READDIR", NULL, 0, st);
         return -1;
      }
   }
   return rnfs_readdir_take(d, &r);
}

struct rnfs_ctx *rnfs_new(void)
{
   struct rnfs_ctx *c = (struct rnfs_ctx*)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->rx = (uint8_t*)malloc(RNFS_RX_SIZE);
   c->tx = (uint8_t*)malloc(RNFS_RX_SIZE);
   if (!c->rx || !c->tx)
   {
      free(c->rx); free(c->tx); free(c);
      return NULL;
   }
   c->fd       = -1;
   c->timeout  = 10;
   c->version  = 3;
   c->io_size  = NFS3_MAX_IO;
   c->buf_size = RNFS_RX_SIZE;
#ifdef RNFS_HAVE_GETUID
   c->uid = (uint32_t)getuid();
   c->gid = (uint32_t)getgid();
#else
   c->uid = 1000;
   c->gid = 1000;
#endif
   c->readahead = 1024 * 1024;         /* one window of small reads per round trip */
   /* A server answers an id it has seen from this address and port from
    * memory, and does nothing: not to be an earlier session's */
   nfs4_unique((uint8_t*)&c->xid, sizeof(c->xid));
   return c;
}

void rnfs_free(struct rnfs_ctx *c)
{
   if (!c)
      return;
   /* files still open are the caller's: they only leave this list */
   while (c->stateful)
      nfs4_state_unlink(c->stateful);
   rnfs_disconnect(c);
   free(c->rx);
   free(c->tx);
   free(c);
}

void rnfs_set_timeout(struct rnfs_ctx *c, unsigned seconds) { c->timeout = seconds ? seconds : 10; }
int  rnfs_timed_out(const struct rnfs_ctx *c) { return c->timed_out; }
void rnfs_set_cancel(struct rnfs_ctx *c, bool (*cancelled)(void *),
      void *userdata)
{
   c->cancelled   = cancelled;
   c->cancel_data = userdata;
}
void rnfs_forget_dirs(struct rnfs_ctx *c) { rnfs_dcache_flush(c); }
void rnfs_set_change(struct rnfs_ctx *c, int on)
{
   if (on)
      rnfs_dcache_flush(c);
   c->one_try = on != 0;
}
void rnfs_set_identity(struct rnfs_ctx *c, uint32_t uid, uint32_t gid) { c->uid = uid; c->gid = gid; }
unsigned rnfs_get_version(const struct rnfs_ctx *c) { return c->version; }
void rnfs_set_version(struct rnfs_ctx *c, unsigned version)
{
   c->version = (uint8_t)(version == 4 ? 4 : 3);
}

void rnfs_set_ports(struct rnfs_ctx *c, uint16_t nfs_port, uint16_t mount_port)
{
   c->nfs_port   = nfs_port;
   c->mount_port = mount_port;
}
const char *rnfs_get_error(const struct rnfs_ctx *c) { return c->error; }
unsigned    rnfs_get_unanswered(const struct rnfs_ctx *c) { return c->unanswered; }
uint32_t    rnfs_get_status(const struct rnfs_ctx *c) { return c->status; }
int         rnfs_get_fd(const struct rnfs_ctx *c)     { return c->fd; }
const char *rnfs_get_export(const struct rnfs_ctx *c) { return c->export_path; }

int rnfs_connect(struct rnfs_ctx *c, const char *server, const char *export_path)
{
   uint16_t mport, nport;
   int      mfd;
   uint8_t  args[600];
   struct xdr x, reply;
   c->status = RNFS_STATUS_NONE;
   rnfs_dcache_flush(c);   /* handles belong to the export mounted before */

   rnfs_disconnect(c);
   strlcpy(c->server, server, sizeof(c->server));
   strlcpy(c->export_path, export_path, sizeof(c->export_path));

   if (c->version == 4)
   {
      /* v4: no MOUNT protocol; the export is a pseudo-filesystem path
       * looked up from the root handle, and the client identifies
       * itself first. 2049 unless told otherwise, portmapper or not. */
      nport = c->nfs_port ? c->nfs_port : 2049;
      if ((c->fd = rnfs_tcp_connect(c, nport)) < 0)
         return -1;
      c->connected = 1;
      c->io_size   = NFS3_MAX_IO;
      if (nfs4_establish(c) != 0 || nfs4_mount(c) != 0)
      {
         rnfs_disconnect(c);
         return -1;
      }
      return 0;
   }

   mport = c->mount_port ? c->mount_port : rnfs_getport(c, MOUNT_PROG, MOUNT_VERS);
   if (!mport)
      return -1;
   nport = c->nfs_port ? c->nfs_port : rnfs_getport(c, NFS_PROG, NFS_VERS);
   if (!nport)
      return -1;

   /* MOUNT: root file handle for the export */
   if ((mfd = rnfs_tcp_connect(c, mport)) < 0)
      return -1;
   x.p = args; x.end = args + sizeof(args); x.fail = 0;
   xdr_string(&x, export_path);
   if (x.fail || rnfs_rpc(c, mfd, MOUNT_PROG, MOUNT_VERS, MOUNT_MNT, args,
            (size_t)(x.p - args), &reply) != 0)
   {
      socket_close(mfd);
      return -1;
   }
   socket_close(mfd);
   c->status = xdr_get_u32(&reply);
   if (c->status != NFS3_OK)
   {
      rnfs_err_status(c, "MOUNT", NULL, 0, c->status);
      return -1;
   }
   if (xdr_get_fh(&reply, &c->root) != 0)
   {
      rnfs_err(c, "v3 MOUNT: bad reply");
      return -1;
   }

   if ((c->fd = rnfs_tcp_connect(c, nport)) < 0)
      return -1;
   c->connected = 1;

   /* FSINFO: the transfer sizes the server prefers; buffers follow */
   c->io_size = NFS3_MAX_IO;
   {
      uint8_t  fargs[NFS3_FHSIZE + 4];
      struct rnfs_stat st;
      x.p = fargs; x.end = fargs + sizeof(fargs); x.fail = 0;
      xdr_fh(&x, &c->root);
      if (rnfs_call(c, NFS_FSINFO, fargs, (size_t)(x.p - fargs), &reply) != 0)
      {
         /* Waited for in vain: the call this is for would dial and wait
          * once more. After a cut it dials, and is answered. */
         if (c->fd < 0 && rnfs_timed_out(c))
            return -1;
      }
      else if (c->status == NFS3_OK)
      {
         uint32_t rtmax, wtmax, io;
         xdr_get_post_op_attr(&reply, &st);
         rtmax = xdr_get_u32(&reply); xdr_get_u32(&reply); xdr_get_u32(&reply);
         wtmax = xdr_get_u32(&reply);
         io = rtmax < wtmax ? rtmax : wtmax;
         if (!reply.fail && io > NFS3_MAX_IO)
         {
            uint8_t *nrx, *ntx;
            if (io > NFS3_LARGE_IO)
               io = NFS3_LARGE_IO;
            nrx = (uint8_t*)realloc(c->rx, RNFS_BUF_SIZE(io));
            if (nrx)
               c->rx = nrx;
            ntx = (uint8_t*)realloc(c->tx, RNFS_BUF_SIZE(io));
            if (ntx)
               c->tx = ntx;
            if (nrx && ntx)
            {
               c->io_size  = io;
               c->buf_size = RNFS_BUF_SIZE(io);
            }
         }
      }
   }
   return 0;
}

/* The connection is gone; the server and export stay, so the next
 * call can dial again. */
static void rnfs_drop(struct rnfs_ctx *c)
{
   if (c->fd >= 0)
      socket_close(c->fd);
   c->fd           = -1;
   c->connected    = 0;
   c->have_session = 0;
}

/* Dial the server and export this context last connected to - after a
 * server restart, a dropped link, a timeout. Not from inside a dial. */
static int rnfs_redial(struct rnfs_ctx *c)
{
   char server[256];
   char export_path[512];
   int  ret;
   /* a dial that failed inside a dial has said why */
   if (c->redialing)
      return -1;
   if (!c->server[0])
   {
      rnfs_err(c, "not connected");
      return -1;
   }
   strlcpy(server, c->server, sizeof(server));
   strlcpy(export_path, c->export_path, sizeof(export_path));
   c->redialing = 1;
   ret          = rnfs_connect(c, server, export_path);
   c->redialing = 0;
   if (ret != 0)
      c->unanswered++;
   return ret;
}

void rnfs_disconnect(struct rnfs_ctx *c)
{
   if (c->fd >= 0)
      socket_close(c->fd);
   c->fd           = -1;
   c->connected    = 0;
   c->have_session = 0;   /* the server lets it lapse with the lease */
}

/* The connection as something to change things over. A request that fails
 * because it went can be sent again only when it changes nothing, so one
 * that went while it was idle is found out first: there is something to
 * read when nothing was asked. */
static int rnfs_ready(struct rnfs_ctx *c)
{
   if (c->fd >= 0)
   {
      bool readable = true;
      if (socket_wait(c->fd, &readable, NULL, 0) && !readable)
         return 0;
      rnfs_drop(c);
   }
   if (rnfs_redial(c) == 0)
      return 0;
   c->status = RNFS_STATUS_NONE;
   return -1;
}

/* ---- path resolution ---------------------------------------------- */

/* Walks @path from the export root with LOOKUP, one component at a
 * time. With @parent set, stops before the last component and returns
 * it in @last (for CREATE / MKDIR / REMOVE). */
static void rnfs_dcache_flush(struct rnfs_ctx *c)
{
   unsigned i;
   for (i = 0; i < RNFS_DCACHE_SIZE; i++)
      c->dcache[i].path[0] = '\0';
}

/* The cached handle of directory @key (normalised, no leading '/'). */
static const struct rnfs_fh *rnfs_dcache_get(struct rnfs_ctx *c, const char *key)
{
   unsigned i;
   for (i = 0; i < RNFS_DCACHE_SIZE; i++)
      if (c->dcache[i].path[0] && string_is_equal(c->dcache[i].path, key))
      {
         c->dcache[i].use = ++c->dcache_tick;
         return &c->dcache[i].fh;
      }
   return NULL;
}

static void rnfs_dcache_put(struct rnfs_ctx *c, const char *key,
      const struct rnfs_fh *fh)
{
   unsigned i, victim = 0;
   if (!*key || strlen(key) >= RNFS_DCACHE_PATH)
      return;
   for (i = 0; i < RNFS_DCACHE_SIZE; i++)
   {
      if (c->dcache[i].path[0] && string_is_equal(c->dcache[i].path, key))
      {
         victim = i;
         break;
      }
      if (!c->dcache[i].path[0] || c->dcache[i].use < c->dcache[victim].use)
         victim = i;
      if (!c->dcache[i].path[0])
         break;
   }
   c->dcache[victim].fh  = *fh;
   c->dcache[victim].use = ++c->dcache_tick;
   strlcpy(c->dcache[victim].path, key, RNFS_DCACHE_PATH);
}

/* Whether what was refused was a directory's cached handle; there is none
 * then, and the request, which changed nothing, can be made again */
static int rnfs_dcache_stale(struct rnfs_ctx *c)
{
   if (     c->version == 4
         || (c->status != NFS3ERR_STALE && c->status != NFS3ERR_BADHANDLE))
      return 0;
   rnfs_dcache_flush(c);
   return 1;
}

/* @path as components joined by single '/', into @out; the length of
 * the directory part (all but the last component) into *@dir_len. */
static int rnfs_normalise(const char *path, char *out, size_t size,
      size_t *dir_len)
{
   size_t o = 0;
   *dir_len = 0;
   for (;;)
   {
      const char *e;
      size_t      n;
      while (*path == '/')
         path++;
      if (!*path)
         break;
      e = strchr(path, '/');
      n = e ? (size_t)(e - path) : strlen(path);
      if (o + n + 2 > size)
         return -1;
      if (o)
         out[o++] = '/';
      *dir_len = o ? o - 1 : 0;
      memcpy(out + o, path, n);
      o   += n;
      path = e ? e : path + n;
   }
   out[o] = '\0';
   return 0;
}

/* The directory at @path, and those in it, are not what they were */
static void rnfs_dcache_forget(struct rnfs_ctx *c, const char *path)
{
   char     norm[RNFS_DCACHE_PATH + 256];
   size_t   dir_len, len;
   unsigned i;
   /* by another way than its own name, or too long to tell */
   if (     rnfs_normalise(path, norm, sizeof(norm), &dir_len) != 0
         || strstr(norm, ".."))
   {
      rnfs_dcache_flush(c);
      return;
   }
   len = strlen(norm);
   for (i = 0; i < RNFS_DCACHE_SIZE; i++)
      if (     !strncmp(c->dcache[i].path, norm, len)
            && (c->dcache[i].path[len] == '/' || c->dcache[i].path[len] == '\0'))
         c->dcache[i].path[0] = '\0';
}

static int rnfs_walk_from(struct rnfs_ctx *c, const char *norm, size_t start,
      struct rnfs_fh *fh, struct rnfs_stat *st, int parent,
      char *last, size_t last_len, int *stale)
{
   const char *p = norm + start;
   struct rnfs_stat tmp;
   uint8_t args[NFS3_FHSIZE + 4 + 260];
   struct xdr x, reply;
   int have_attr = 0;

   memset(&tmp, 0, sizeof(tmp));
   tmp.is_dir = 1;
   if (last)
      last[0] = '\0';

   for (;;)
   {
      const char *e;
      size_t n;
      while (*p == '/')
         p++;
      if (!*p)
         break;
      e = strchr(p, '/');
      n = e ? (size_t)(e - p) : strlen(p);
      if (n >= 256)
      {
         rnfs_err(c, "name too long");
         return -1;
      }
      if (parent && !e)
      {
         /* last component */
         if (n + 1 > last_len)
            return -1;
         memcpy(last, p, n);
         last[n] = '\0';
         break;
      }
      x.p = args; x.end = args + sizeof(args); x.fail = 0;
      xdr_fh(&x, fh);
      xdr_opaque(&x, p, n);
      if (x.fail || rnfs_call(c, NFS_LOOKUP, args, (size_t)(x.p - args), &reply) != 0)
         return -1;
      if (c->status != NFS3_OK)
      {
         /* a cached handle the server no longer knows */
         if (start && (c->status == NFS3ERR_STALE || c->status == NFS3ERR_BADHANDLE))
            *stale = 1;
         rnfs_err_status(c, "LOOKUP", p, 0, c->status);
         return -1;
      }
      if (xdr_get_fh(&reply, fh) != 0)
         return -1;
      have_attr = xdr_get_post_op_attr(&reply, &tmp);
      p = e ? e : p + n;
      /* remember directories on the way, and the target if it is one */
      if (have_attr && tmp.is_dir)
      {
         char key[RNFS_DCACHE_PATH];
         size_t k = (size_t)(p - norm);
         if (k < sizeof(key))
         {
            memcpy(key, norm, k);
            key[k] = '\0';
            rnfs_dcache_put(c, key, fh);
         }
      }
   }
   if (st)
   {
      /* LOOKUP's own attributes are the target's when they came; ask
       * only when the walk did not deliver them */
      if (have_attr)
         *st = tmp;
      else
      {
         x.p = args; x.end = args + sizeof(args); x.fail = 0;
         xdr_fh(&x, fh);
         if (rnfs_call(c, NFS_GETATTR, args, (size_t)(x.p - args), &reply) != 0
               || c->status != NFS3_OK)
         {
            rnfs_err(c, "getattr failed");
            return -1;
         }
         xdr_get_fattr(&reply, st);
      }
   }
   return 0;
}

/* Walk @path from the root (or the nearest directory cached on the
 * way) with LOOKUPs; with @parent the last component is left for the
 * caller in @last. */
static int rnfs_walk_once(struct rnfs_ctx *c, const char *path, struct rnfs_fh *fh,
      struct rnfs_stat *st, int parent, char *last, size_t last_len)
{
   char   norm[RNFS_DCACHE_PATH + 256];
   size_t dir_len, k;
   int    stale = 0;

   if (rnfs_normalise(path, norm, sizeof(norm), &dir_len) != 0)
   {
      rnfs_err(c, "path too long");
      return -1;
   }
   /* the deepest cached directory the path passes through: its own
    * directory part, else a shorter prefix at a component boundary */
   for (k = parent ? dir_len : strlen(norm); k > 0; k--)
   {
      if (norm[k] == '/' || norm[k] == '\0')
      {
         const struct rnfs_fh *hit;
         char save = norm[k];
         norm[k]   = '\0';
         hit       = rnfs_dcache_get(c, norm);
         norm[k]   = save;
         if (hit)
         {
            *fh = *hit;
            if (rnfs_walk_from(c, norm, k, fh, st, parent, last, last_len, &stale) == 0)
               return 0;
            if (!stale)
               return -1;
            rnfs_dcache_flush(c);   /* the server moved on: start over */
            break;
         }
      }
   }
   *fh = c->root;
   return rnfs_walk_from(c, norm, 0, fh, st, parent, last, last_len, &stale);
}

/* The NFSv4 minor version the connection settled on (0, 1 or 2). */
unsigned rnfs_get_minor_version(const struct rnfs_ctx *c)
{
   return c->minor;
}

/* A walk looks things up and changes nothing: one that failed because
 * the connection went is walked again on a new one. */
static int rnfs_walk(struct rnfs_ctx *c, const char *path, struct rnfs_fh *fh,
      struct rnfs_stat *st, int parent, char *last, size_t last_len)
{
   uint8_t silent;
   /* a path refused before any request is sent has no status */
   c->status = RNFS_STATUS_NONE;
   if (rnfs_walk_once(c, path, fh, st, parent, last, last_len) == 0)
      return 0;
   if (c->fd >= 0 || c->redialing || (c->one_try && c->timed_out))
      return -1;
   silent = c->timed_out;
   if (rnfs_walk_once(c, path, fh, st, parent, last, last_len) == 0)
      return 0;
   rnfs_keep_silence(c, silent);
   return -1;
}

/* Octets of RPC replies this connection has received: for tests that
 * check what crossed the network. */
uint64_t rnfs_get_rx_bytes(const struct rnfs_ctx *c)
{
   return c->rx_bytes;
}

/* READ_PLUS in use for reads (NFSv4.2, until a server refuses it). */
int rnfs_get_read_plus(const struct rnfs_ctx *c)
{
   return c->read_plus;
}

/* RPCs this connection has made: for tests that count round trips. */
uint32_t rnfs_get_call_count(const struct rnfs_ctx *c)
{
   return c->calls;
}

/* ---- files -------------------------------------------------------- */

static int rnfs_set_size(struct rnfs_ctx *c, const struct rnfs_fh *fh, uint64_t size)
{
   uint8_t args[NFS3_FHSIZE + 64];
   struct xdr x, reply;
   x.p = args; x.end = args + sizeof(args); x.fail = 0;
   xdr_fh(&x, fh);
   xdr_u32(&x, 0); xdr_u32(&x, 0); xdr_u32(&x, 0);   /* mode uid gid: no change */
   xdr_u32(&x, 1); xdr_u64(&x, size);                 /* size */
   xdr_u32(&x, 0); xdr_u32(&x, 0);                    /* atime mtime: don't change */
   xdr_u32(&x, 0);                                    /* guard: none */
   if (rnfs_call(c, NFS_SETATTR, args, (size_t)(x.p - args), &reply) != 0
         || c->status != NFS3_OK)
   {
      rnfs_err(c, "setattr failed");
      return -1;
   }
   return 0;
}

static struct rnfs_file *rnfs_open_once(struct rnfs_ctx *c, const char *path, int flags)
{
   struct rnfs_file *f = (struct rnfs_file*)calloc(1, sizeof(*f));
   struct rnfs_stat st;
   char last[256];
   struct rnfs_fh dir;

   c->error[0] = '\0';
   if (!f)
   {
      rnfs_err(c, "out of memory");
      return NULL;
   }
   memset(&st, 0, sizeof(st));

   if (c->version == 4)
   {
      if (flags & RNFS_O_CREAT)
      {
         struct nfs4_where w;
         if (rnfs_ready(c) != 0 || nfs4_find(c, &w, path, 1) != 0)
         {
            free(f);
            return NULL;
         }
         if (!w.last[0])
         {
            rnfs_err(c, "is a directory");
            free(f);
            return NULL;
         }
         if (nfs4_open_create(c, &w, (flags & RNFS_O_TRUNC) != 0, f) != 0)
         {
            nfs4_state_unlink(f);
            free(f);
            return NULL;
         }
         {
            size_t plen = strlen(path) + 1;
            if ((f->path = (char*)malloc(plen)))
               memcpy(f->path, path, plen);
         }
         return f;
      }
      /* reads go with the anonymous stateid: no OPEN state to keep */
      if (nfs4_walk(c, path, &f->fh, &st, 0, NULL, 0) != 0)
      {
         free(f);
         return NULL;
      }
      if (st.is_dir)
      {
         rnfs_err(c, "is a directory");
         free(f);
         return NULL;
      }
      if ((flags & RNFS_O_TRUNC) && st.size && nfs4_set_size(c, f, 0) != 0)
      {
         free(f);
         return NULL;
      }
      f->size = (flags & RNFS_O_TRUNC) ? 0 : st.size;
      f->st   = st;
      return f;
   }

   if (flags & RNFS_O_CREAT)
   {
      uint8_t args[NFS3_FHSIZE + 4 + 260 + 40];
      struct xdr x, reply;
      if (     rnfs_ready(c) != 0
            || rnfs_walk(c, path, &dir, NULL, 1, last, sizeof(last)) != 0)
      {
         free(f);
         return NULL;
      }
      if (!last[0])
      {
         rnfs_err(c, "is a directory");
         free(f);
         return NULL;
      }
      x.p = args; x.end = args + sizeof(args); x.fail = 0;
      xdr_fh(&x, &dir);
      xdr_string(&x, last);
      xdr_u32(&x, 0);                                 /* UNCHECKED */
      xdr_u32(&x, 1); xdr_u32(&x, 0644);              /* mode */
      xdr_u32(&x, 0); xdr_u32(&x, 0);                 /* uid gid */
      xdr_u32(&x, (flags & RNFS_O_TRUNC) ? 1 : 0);    /* size */
      if (flags & RNFS_O_TRUNC)
         xdr_u64(&x, 0);
      xdr_u32(&x, 0); xdr_u32(&x, 0);                 /* times */
      if (x.fail || rnfs_call(c, NFS_CREATE, args, (size_t)(x.p - args), &reply) != 0
            || c->status != NFS3_OK)
      {
         rnfs_err(c, "create failed");
         free(f);
         return NULL;
      }
      if (!xdr_get_u32(&reply) || xdr_get_fh(&reply, &f->fh) != 0)
      {
         /* no handle came back: look it up */
         if (rnfs_walk(c, path, &f->fh, &st, 0, NULL, 0) != 0)
         {
            free(f);
            return NULL;
         }
      }
      else if (xdr_get_post_op_attr(&reply, &f->st) && !reply.fail)
      {
         st      = f->st;
         f->said = !st.size;
      }
      if ((flags & RNFS_O_TRUNC) && st.size)
      {
         rnfs_set_size(c, &f->fh, 0);
         st.size = 0;
      }
   }
   else
   {
      if (rnfs_walk(c, path, &f->fh, &st, 0, NULL, 0) != 0)
      {
         free(f);
         return NULL;
      }
      if (st.is_dir)
      {
         rnfs_err(c, "is a directory");
         free(f);
         return NULL;
      }
      if ((flags & RNFS_O_TRUNC) && st.size)
      {
         if (rnfs_set_size(c, &f->fh, 0) != 0)
         {
            free(f);
            return NULL;
         }
         st.size = 0;
      }
      f->st = st;
   }
   f->size = st.size;
   return f;
}

/* PUTFH, the LOOKUPs, GETFH, GETATTR and a READ. 1 when it is to be done
 * by rnfs_open() and rnfs_read(): this one answers nothing but success and
 * a file that is not there */
static int nfs4_open_read(struct rnfs_ctx *c, const char *path,
      struct rnfs_file *f, struct rnfs_stat *st,
      const uint8_t **data, size_t *len)
{
   struct nfs4_where w;
   uint8_t           ops[NFS4_WHERE_SIZE + 80];
   struct xdr        x, r;
   const uint8_t    *d;
   size_t            n;

   if (nfs4_find(c, &w, path, 0) != 0)
      return c->status == NFS3ERR_NOENT ? -1 : 1;
   x.p = ops; x.end = ops + sizeof(ops); x.fail = 0;
   nfs4_put_where(&x, &w);
   xdr_u32(&x, OP_GETFH);
   nfs4_getattr_req(&x);
   xdr_u32(&x, OP_READ);
   memset(x.p, 0, 16); x.p += 16;       /* the anonymous state */
   xdr_u64(&x, 0);
   xdr_u32(&x, c->io_size);
   if (nfs4_compound(c, ops, (size_t)(x.p - ops), w.n + 4, &r) != 0)
      return 1;
   if (nfs4_where_res(c, &r, &w) != 0)
      return c->status == NFS3ERR_NOENT ? -1 : 1;
   if (     nfs4_res(&r) != NFS3_OK || xdr_get_fh(&r, &f->fh) != 0
         || nfs4_res(&r) != NFS3_OK || nfs4_get_fattr(&r, st) != 0
         || nfs4_res(&r) != NFS3_OK)
      return 1;
   xdr_get_u32(&r);                     /* eof */
   d = xdr_get_opaque(&r, &n);
   if (r.fail || st->is_dir)
      return 1;
   *data = d;
   *len  = n;
   return 0;
}

struct rnfs_file *rnfs_open_read(struct rnfs_ctx *c, const char *path,
      struct rnfs_stat *st, const uint8_t **data, size_t *len)
{
   struct rnfs_file *f;
   *data = NULL;
   *len  = 0;
   if (c->version == 4)
   {
      int ret;
      c->error[0] = '\0';
      if (!(f = (struct rnfs_file*)calloc(1, sizeof(*f))))
      {
         rnfs_err(c, "out of memory");
         return NULL;
      }
      /* It changes nothing, and can be asked again over a new connection */
      ret = nfs4_open_read(c, path, f, st, data, len);
      if (ret > 0 && c->fd < 0 && !c->redialing)
         ret = nfs4_open_read(c, path, f, st, data, len);
      if (ret == 0)
      {
         f->size   = st->size;
         f->offset = *len;
         return f;
      }
      free(f);
      if (ret < 0)
         return NULL;
   }
   if ((f = rnfs_open(c, path, RNFS_O_RDONLY)))
      *st = f->st;
   return f;
}

struct rnfs_file *rnfs_open(struct rnfs_ctx *c, const char *path, int flags)
{
   struct rnfs_file *f = rnfs_open_once(c, path, flags);
   return !f && (flags & RNFS_O_CREAT) && rnfs_dcache_stale(c)
      ? rnfs_open_once(c, path, flags) : f;
}

struct rnfs_file *rnfs_dup(const struct rnfs_file *f)
{
   struct rnfs_file *d;
   /* NFSv4: open state is one connection's, to close once */
   if (f->opened || !(d = (struct rnfs_file*)calloc(1, sizeof(*d))))
      return NULL;
   d->fh   = f->fh;
   d->size = f->size;
   d->st   = f->st;
   return d;
}

/* A small file in one COMPOUND: OPEN, WRITE and CLOSE, the last two by
 * the state that the first leaves (NFSv4.1's current stateid) */
static const uint8_t NFS4_CURRENT_STATE[16] = { 0, 0, 0, 1 };

uint8_t *rnfs_put_begin(struct rnfs_ctx *c, const char *path, size_t len)
{
   struct nfs4_where w;
   struct xdr        x;
   uint8_t          *data;

   if (     c->version != 4 || !c->minor || c->no_put || len > RNFS_PUT_MAX
         || len > c->io_size || rnfs_ready(c) != 0 || !c->have_session
         || nfs4_find(c, &w, path, 1) != 0 || !w.last[0]
         /* with a SEQUENCE */
         || w.n + 7 > c->max_ops)
      return NULL;
   c->put_ops  = nfs4_ops_place(c);
   c->put_len  = len;
   c->put_walk = w.n + 1;
   x.p = c->put_ops; x.end = c->tx + c->buf_size; x.fail = 0;
   nfs4_put_where(&x, &w);
   nfs4_put_open(c, &x, w.last, 1);
   xdr_u32(&x, OP_GETFH);
   data = x.p;
   if (len)
   {
      size_t whole = (len + 3) & ~(size_t)3;
      xdr_u32(&x, OP_WRITE_OP);
      memcpy(x.p, NFS4_CURRENT_STATE, 16); x.p += 16;
      xdr_u64(&x, 0);
      xdr_u32(&x, 2);                   /* FILE_SYNC4 */
      xdr_u32(&x, (uint32_t)len);
      data = x.p;
      if ((size_t)(x.end - x.p) < whole + 64)
         return NULL;
      memset(data + (whole - 4), 0, 4);
      x.p += whole;
   }
   nfs4_getattr_req(&x);
   xdr_u32(&x, OP_CLOSE);
   xdr_u32(&x, c->open_seq);
   memcpy(x.p, NFS4_CURRENT_STATE, 16); x.p += 16;
   c->put_ops_len = (size_t)(x.p - c->put_ops);
   /* the record mark is no part of the message */
   if (x.fail || (size_t)(x.p - c->tx) - 4 > c->max_request)
      return NULL;
   return data;
}

int rnfs_put_end(struct rnfs_ctx *c, struct rnfs_stat *st)
{
   struct rnfs_file f;
   struct xdr       r;
   uint32_t         rflags, status;
   unsigned         i;

   memset(&f, 0, sizeof(f));
   if (nfs4_compound(c, c->put_ops, c->put_ops_len,
            c->put_walk + (c->put_len ? 5 : 4), &r) != 0)
      return -1;
   for (i = 0; i <= c->put_walk; i++)
      if (nfs4_res(&r) != NFS3_OK)
      {
         rnfs_err(c, "create failed");
         return -1;
      }
   if (     nfs4_open_res(&r, f.stateid, &rflags) != 0
         || nfs4_res(&r) != NFS3_OK || xdr_get_fh(&r, &f.fh) != 0)
   {
      c->no_put = 1;
      return 1;
   }
   if (c->status == NFS3_OK)
   {
      uint32_t count = 0;
      if (c->put_len && nfs4_res(&r) == NFS3_OK)
      {
         count = xdr_get_u32(&r);
         xdr_get_u32(&r);               /* committed */
         xdr_get_u64(&r);               /* verifier */
      }
      /* it takes less at a time, or does not say: with the others, then */
      return count == c->put_len && nfs4_res(&r) == NFS3_OK
         && nfs4_get_fattr(&r, st) == 0 ? 0 : 1;
   }
   /* It stopped at one after the OPEN, and the file is open */
   status   = c->status;
   f.opened = 1;
   nfs4_close(c, &f, NULL);
   c->status = status;
   rnfs_err(c, "write failed");
   if (     !nfs4_state_lost(status) && status != NFS4ERR_OLD_STATEID
         && status != NFS3ERR_NOTSUPP && status != NFS3ERR_INVAL)
      return -1;
   /* It does not know the state by that name */
   c->no_put = 1;
   return 1;
}


/* Send one READ for @n octets at @off: v3 as its own call, v4 as a
 * PUTFH+READ compound - in a session led by a SEQUENCE on @slot. */
static int rnfs_send_read(struct rnfs_ctx *c, struct rnfs_file *f,
      uint64_t off, size_t n, unsigned slot, uint32_t *xid)
{
   uint8_t args[NFS3_FHSIZE + 128];
   struct xdr x;
   x.p = args; x.end = args + sizeof(args); x.fail = 0;
   if (c->version == 4)
   {
      nfs4_head(&x, c, 2, c->have_session);   /* PUTFH, READ */
      if (c->have_session)
         nfs4_sequence(&x, c, slot);
      nfs4_put_fh(&x, &f->fh);
      /* READ_PLUS takes READ's arguments; its reply sends holes as
       * their extent rather than as zeros */
      xdr_u32(&x, c->read_plus ? OP_READ_PLUS : OP_READ);
      memcpy(x.p, f->stateid, 16); x.p += 16;
      xdr_u64(&x, off);
      xdr_u32(&x, (uint32_t)n);
      if (x.fail)
         return -1;
      return rnfs_rpc_send(c, c->fd, NFS_PROG, 4, NFS4_COMPOUND, args, (size_t)(x.p - args), xid);
   }
   xdr_fh(&x, &f->fh);
   xdr_u64(&x, off);
   xdr_u32(&x, (uint32_t)n);
   if (x.fail)
      return -1;
   return rnfs_rpc_send(c, c->fd, NFS_PROG, NFS_VERS, NFS_READ, args, (size_t)(x.p - args), xid);
}

/* Parse a READ reply at the cursor: data span in @d/@dl, @eof; 1 on
 * success, 0 for a v4 GRACE/DELAY (ask again), -1 on failure. */
static int rnfs_parse_read(struct rnfs_ctx *c, struct xdr *r, unsigned slot,
      uint64_t at, uint64_t size, uint8_t *dst, size_t want, size_t *got,
      uint32_t *eof)
{
   struct rnfs_stat st;
   const uint8_t *d;
   size_t   dl;
   uint32_t count;
   if (c->version == 4)
   {
      size_t   tl;
      uint32_t op, ost;
      c->status = xdr_get_u32(r);
      xdr_get_opaque(r, &tl);              /* tag */
      xdr_get_u32(r);                      /* numres */
      if (c->have_session)
      {
         uint32_t sst = nfs4_sequence_res(r, c, slot);
         if (sst == NFS4ERR_DELAY)
            return 0;
         if (sst != NFS3_OK)
         {
            if (sst == NFS4ERR_BADSESSION || sst == NFS4ERR_DEADSESSION)
               c->lost_session = 1;
            rnfs_err(c, "read: session refused");
            return -1;
         }
      }
      if (nfs4_state_lost(c->status))
         c->stale_state = 1;
      if (c->status == NFS4ERR_GRACE || c->status == NFS4ERR_DELAY)
         return 0;
      if (nfs4_res(r) != NFS3_OK)          /* PUTFH */
      {
         rnfs_err(c, "read failed");
         return -1;
      }
      op  = xdr_get_u32(r);
      ost = xdr_get_u32(r);
      /* a server that has no READ_PLUS after all: plain READ from
       * here on, and this one asked again as that */
      if (     (op == OP_READ_PLUS || op == OP_ILLEGAL)
            && (ost == NFS3ERR_NOTSUPP || ost == OP_ILLEGAL))
      {
         c->read_plus = 0;
         return 2;
      }
      if (c->status != NFS3_OK || ost != NFS3_OK)
      {
         rnfs_err(c, "read failed");
         return -1;
      }
      *eof = xdr_get_u32(r);
      if (op == OP_READ_PLUS)
      {
         /* runs of data and holes, in order from @at: data copied in,
          * holes zeroed here instead of crossing the network */
         uint32_t n     = xdr_get_u32(r);
         size_t   pos   = 0;
         while (n-- && !r->fail)
         {
            uint32_t type = xdr_get_u32(r);
            uint64_t sof  = xdr_get_u64(r);
            uint64_t slen;
            if (sof != at + pos)
               goto broken;               /* runs out of order */
            if (type == NFS4_CONTENT_DATA)
            {
               if (!(d = xdr_get_opaque(r, &dl)) || dl > want - pos)
                  goto broken;
               memcpy(dst + pos, d, dl);
               pos += dl;
            }
            else if (type == NFS4_CONTENT_HOLE)
            {
               slen = xdr_get_u64(r);
               if (slen > want - pos)
                  slen = want - pos;         /* a hole may run on past the request */
               memset(dst + pos, 0, (size_t)slen);
               pos += (size_t)slen;
            }
            else
               goto broken;
         }
         /* nothing read and not at the end: no progress to make; or the
          * end claimed short of the size the file was opened with */
         if (     r->fail || (!pos && want && !*eof)
               || (*eof && at + pos < size))
            goto broken;
         *got = pos;
         return 1;
broken:
         /* a reply no READ could have given - servers exist whose
          * READ_PLUS is broken (nfs-ganesha 4.3 answers every range
          * with one empty data run): plain READ from here on, and this
          * range asked again as that */
         c->read_plus = 0;
         return 2;
      }
      if (!(d = xdr_get_opaque(r, &dl)) || dl > want)
         return -1;
      memcpy(dst, d, dl);
      *got = dl;
      return 1;
   }
   c->status = xdr_get_u32(r);
   if (c->status != NFS3_OK)
   {
      rnfs_err(c, "read failed");
      return -1;
   }
   xdr_get_post_op_attr(r, &st);
   count = xdr_get_u32(r);
   *eof  = xdr_get_u32(r);
   d     = xdr_get_opaque(r, &dl);
   if (!d || dl != count || dl > want)
      return -1;
   memcpy(dst, d, dl);
   *got = dl;
   return 1;
}

/* One READ reply's record, read as it is parsed: what precedes the
 * data into c->rx, the data itself straight to where the READ's octets
 * go. Nothing is asked of the socket that the reply has not promised
 * by then, so a short reply fails rather than waits. */
struct rnfs_rd
{
   struct rnfs_ctx *c;
   size_t have;     /* octets of the record in c->rx */
   uint32_t frag;   /* octets left in the fragment being read */
   int fd;
   int last;        /* that fragment is the record's last */
};

/* The next fragment's mark; a record that ends before it is broken */
static int rnfs_rd_mark(struct rnfs_rd *s)
{
   uint8_t hdr[4];
   if (s->last)
   {
      rnfs_err(s->c, "bad read reply");
      return -1;
   }
   if (!rnfs_transfer(s->c, s->fd, hdr, 4, false))
   {
      rnfs_err_recv(s->c, s->fd);
      return -1;
   }
   s->last = hdr[0] & 0x80;
   s->frag = ((uint32_t)(hdr[0] & 0x7f) << 24)
           | ((uint32_t)hdr[1] << 16) | ((uint32_t)hdr[2] << 8) | hdr[3];
   return 0;
}

/* @n octets of the record into @dst, across fragment marks */
static int rnfs_rd_take(struct rnfs_rd *s, uint8_t *dst, size_t n)
{
   while (n)
   {
      size_t k;
      while (!s->frag)
         if (rnfs_rd_mark(s) != 0)
            return -1;
      k = n < s->frag ? n : s->frag;
      if (!rnfs_transfer(s->c, s->fd, dst, k, false))
      {
         rnfs_err_recv(s->c, s->fd);
         return -1;
      }
      s->frag        -= (uint32_t)k;
      s->c->rx_bytes += k;
      dst            += k;
      n              -= k;
   }
   return 0;
}

/* At least @n octets past the cursor in c->rx */
static int rnfs_rd_need(struct rnfs_rd *s, struct xdr *r, size_t n)
{
   size_t in = (size_t)(r->end - r->p);
   if (in >= n)
      return 0;
   n -= in;
   if (n > s->c->buf_size - s->have)
   {
      rnfs_err(s->c, "reply too large");
      return -1;
   }
   if (rnfs_rd_take(s, s->c->rx + s->have, n) != 0)
      return -1;
   s->have += n;
   r->end   = s->c->rx + s->have;
   return 0;
}

/* The rest of the record into c->rx, for the parsers that take one
 * whole */
static int rnfs_rd_rest(struct rnfs_rd *s, struct xdr *r)
{
   while (s->frag || !s->last)
   {
      if (!s->frag)
      {
         if (rnfs_rd_mark(s) != 0)
            return -1;
         continue;
      }
      if (rnfs_rd_need(s, r, (size_t)(r->end - r->p) + s->frag) != 0)
         return -1;
   }
   return 0;
}

static uint32_t rnfs_peek_u32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | p[3];
}

/* Receives one READ reply. @slot gets the in-flight index its xid
 * names, RNFS_PIPELINE for none; the rest is rnfs_parse_read's, whose
 * returns it gives, the reply's data going straight to @out at its
 * offset. -2 when the connection can not be trusted on: the caller
 * drops it. A reply the fast path does not take - an error, a GRACE,
 * READ_PLUS refused - is read whole and parsed as ever. */
static int rnfs_recv_read(struct rnfs_ctx *c, struct rnfs_file *f,
      uint64_t off, uint8_t *out, const uint32_t *xids, const size_t *offs,
      const size_t *lens, const unsigned *sslot, unsigned inflight,
      unsigned *slot, size_t *got, uint32_t *eof)
{
   struct rnfs_rd s;
   struct xdr r;
   uint8_t *res;
   uint8_t *dst;
   size_t   want, pad, dl;
   uint64_t at;
   uint32_t xid, vlen, op;
   unsigned i;

   s.c     = c;
   s.have  = 0;
   s.frag  = 0;
   s.fd    = c->fd;
   s.last  = 0;
   r.p     = r.end = c->rx;
   r.fail  = 0;
   *slot   = RNFS_PIPELINE;

   /* xid, REPLY, reply_stat and two more: every reply has them */
   if (rnfs_rd_need(&s, &r, 20) != 0)
      return -2;
   xid = rnfs_peek_u32(r.p);
   for (i = 0; i < inflight; i++)
      if (xids[i] == xid)
         *slot = i;
   vlen = rnfs_peek_u32(r.p + 16);
   if (     *slot == RNFS_PIPELINE
         || rnfs_peek_u32(r.p + 4) != 1 || rnfs_peek_u32(r.p + 8) != 0
         || vlen > 400
         || rnfs_rd_need(&s, &r, 20 + ((vlen + 3) & ~3u) + 4) != 0
         || rnfs_peek_u32(r.p + 20 + ((vlen + 3) & ~3u)) != 0)
   {
      /* not ours, or not accepted: read to its end, as ever */
      if (rnfs_rd_rest(&s, &r) != 0)
         return -2;
      if (rnfs_rpc_reply(c, &xid, &r) != 0)
         return -2;
      if (*slot == RNFS_PIPELINE)
         return 1;
      goto whole;
   }
   r.p += 20 + ((vlen + 3) & ~3u) + 4;

   want = lens[*slot];
   dst  = out + offs[*slot];
   at   = off + offs[*slot];
   res  = r.p;                          /* where the NFS result starts */

   if (c->version == 4)
   {
      uint32_t tl;
      if (     rnfs_rd_need(&s, &r, 8) != 0)
         return -2;
      tl = rnfs_peek_u32(r.p + 4);
      /* any status but OK, and any tag past what a client sends, the
       * slow way */
      if (rnfs_peek_u32(r.p) != NFS3_OK || tl > 64)
         goto rest;
      /* status, tag, numres, SEQUENCE, PUTFH, READ's op and status,
       * eof, and READ's length or READ_PLUS's count */
      if (rnfs_rd_need(&s, &r, 8 + ((tl + 3) & ~3u) + 4
               + (c->have_session ? 8 + 36 : 0) + 8 + 8 + 4 + 4) != 0)
         return -2;
      c->status = xdr_get_u32(&r);
      xdr_skip(&r, 4 + ((tl + 3) & ~3u));  /* tag */
      xdr_get_u32(&r);                     /* numres */
      if (     c->have_session
            && nfs4_sequence_res(&r, c, sslot[*slot]) != NFS3_OK)
         return -2;   /* a status OK compound has its SEQUENCE OK */
      if (nfs4_res(&r) != NFS3_OK)         /* PUTFH */
         return -2;
      op = xdr_get_u32(&r);
      if (xdr_get_u32(&r) != NFS3_OK || r.fail)
         return -2;
      *eof = xdr_get_u32(&r);
      if (op == OP_READ_PLUS)
      {
         uint32_t n   = xdr_get_u32(&r);
         size_t   pos = 0;
         while (n--)
         {
            uint32_t type;
            /* type, offset, and a data run's length - or the first
             * half of a hole's, which is longer still */
            if (rnfs_rd_need(&s, &r, 16) != 0)
               return -2;
            type = xdr_get_u32(&r);
            if (xdr_get_u64(&r) != at + pos)
               goto broken;               /* runs out of order */
            if (type == NFS4_CONTENT_DATA)
            {
               dl = xdr_get_u32(&r);
               if (dl > want - pos)
                  goto broken;
               pad = (4 - (dl & 3)) & 3;
               if (rnfs_rd_take(&s, dst + pos, dl) != 0)
                  return -2;
               pos += dl;
               if (rnfs_rd_need(&s, &r, pad) != 0)
                  return -2;
               r.p += pad;
            }
            else if (type == NFS4_CONTENT_HOLE)
            {
               uint64_t slen;
               if (rnfs_rd_need(&s, &r, 8) != 0)
                  return -2;
               slen = xdr_get_u64(&r);
               if (slen > want - pos)
                  slen = want - pos;       /* a hole may run on past the request */
               memset(dst + pos, 0, (size_t)slen);
               pos += (size_t)slen;
            }
            else
               goto broken;
         }
         if (     (!pos && want && !*eof)
               || (*eof && at + pos < f->size))
            goto broken;
         if (rnfs_rd_rest(&s, &r) != 0)
            return -2;
         *got = pos;
         return 1;
broken:
         /* a reply no READ could have given: plain READ from here on,
          * and this range asked again as that */
         if (rnfs_rd_rest(&s, &r) != 0)
            return -2;
         c->read_plus = 0;
         return 2;
      }
      dl = xdr_get_u32(&r);
   }
   else
   {
      uint32_t follows;
      if (rnfs_rd_need(&s, &r, 8) != 0)
         return -2;
      follows = rnfs_peek_u32(r.p + 4);
      if (rnfs_peek_u32(r.p) != NFS3_OK || follows > 1)
         goto rest;
      if (rnfs_rd_need(&s, &r, 8 + (follows ? 84 : 0) + 12) != 0)
         return -2;
      {
         struct rnfs_stat st;
         uint32_t count;
         c->status = xdr_get_u32(&r);
         xdr_get_post_op_attr(&r, &st);
         count = xdr_get_u32(&r);
         *eof  = xdr_get_u32(&r);
         dl    = xdr_get_u32(&r);
         if (r.fail || dl != count)
         {
            rnfs_err(c, "bad read reply");
            return -2;
         }
      }
   }
   /* the data, last in the reply, where it goes */
   if (dl > want)
   {
      rnfs_err(c, "bad read reply");
      return -2;
   }
   pad = (4 - (dl & 3)) & 3;
   if (     rnfs_rd_take(&s, dst, dl) != 0
         || rnfs_rd_need(&s, &r, pad) != 0)
      return -2;
   r.p += pad;
   if (rnfs_rd_rest(&s, &r) != 0)
      return -2;
   *got = dl;
   return 1;

rest:
   if (rnfs_rd_rest(&s, &r) != 0)
      return -2;
   r.p = res;
whole:
   return rnfs_parse_read(c, &r, sslot[*slot], off + offs[*slot],
         f->size, out + offs[*slot], lens[*slot], got, eof);
}

/* Fetch @len octets at @off into @out with pipelined READs; the
 * octets read (short at end of file), -1 on failure. */
static int64_t rnfs_fetch_once(struct rnfs_ctx *c, struct rnfs_file *f,
      uint64_t off, uint8_t *out, size_t len)
{
   uint32_t xids[RNFS_PIPELINE];
   size_t   offs[RNFS_PIPELINE], lens[RNFS_PIPELINE];
   unsigned sslot[RNFS_PIPELINE];       /* the session slot each READ is on */
   unsigned inflight = 0, grace = 0, short_at = 0;
   /* in a session no more READs than slots, each on its own */
   unsigned depth    = (c->version == 4 && c->have_session && c->slots < RNFS_PIPELINE)
      ? c->slots : RNFS_PIPELINE;
   uint32_t busy     = 0;
   size_t   sent = 0, end = 0;     /* contiguous data: up to the first short reply */
   int      eof = 0, fail = 0;

   if (c->fd < 0)
   {
      rnfs_err(c, "not connected");
      return -1;
   }
   while ((sent < len && !eof && !fail) || inflight)
   {
      while (inflight < depth && sent < len && !eof && !fail)
      {
         size_t   n  = len - sent;
         unsigned sl = 0;
         if (n > c->io_size)
            n = c->io_size;
         while (sl < RNFS_PIPELINE - 1 && (busy & (1u << sl)))
            sl++;
         if (rnfs_send_read(c, f, off + sent, n, sl, &xids[inflight]) != 0)
         {
            rnfs_drop(c);                /* the link went: dial again */
            c->unanswered++;
            fail = 1;
            break;
         }
         busy            |= 1u << sl;
         sslot[inflight]  = sl;
         offs[inflight] = sent;
         lens[inflight] = n;
         inflight++;
         sent += n;
      }
      if (!inflight)
         break;
      {
         uint32_t reof = 0;
         size_t dl = 0;
         unsigned slot = RNFS_PIPELINE;
         /* the data lands where it goes, not in c->rx */
         int pr = rnfs_recv_read(c, f, off, out, xids, offs, lens, sslot,
               inflight, &slot, &dl, &reof);
         if (pr == -2)
         {
            rnfs_drop(c);                /* the link went: dial again */
            c->unanswered++;
            return -1;
         }
         if (slot == RNFS_PIPELINE)
            continue;
         if (pr == 2)
         {
            /* READ_PLUS refused: this chunk again, now as READ */
            if (rnfs_send_read(c, f, off + offs[slot], lens[slot],
                     sslot[slot], &xids[slot]) != 0)
            {
               rnfs_drop(c);
               c->unanswered++;
               fail = 1;
            }
            continue;
         }
         if (pr == 0)
         {
            /* v4 GRACE/DELAY: wait and reissue this chunk, bounded */
            if (++grace > 15)
            {
               rnfs_err(c, "server in grace period");
               fail = 1;
            }
            else
            {
               nfs4_wait_ms(1000);
               if (rnfs_send_read(c, f, off + offs[slot], lens[slot],
                        sslot[slot], &xids[slot]) != 0)
               {
                  rnfs_drop(c);
                  c->unanswered++;
                  fail = 1;
               }
               continue;
            }
         }
         else if (pr < 0 || dl > lens[slot])
         {
            rnfs_err(c, "bad read reply");
            fail = 1;
         }
         else
         {
            /* the data is in place: the parser wrote it there */
            /* a short or empty reply ends the contiguous run there,
             * whatever later chunks answered; only the run counts */
            if (reof || dl < lens[slot])
            {
               eof = 1;
               if (!short_at || offs[slot] + dl < end)
               {
                  end      = offs[slot] + dl;
                  short_at = 1;
               }
            }
         }
         busy       &= ~(1u << sslot[slot]);
         xids[slot]  = xids[inflight - 1];
         offs[slot]  = offs[inflight - 1];
         lens[slot]  = lens[inflight - 1];
         sslot[slot] = sslot[inflight - 1];
         inflight--;
      }
   }
   if (fail)
      return -1;
   return (int64_t)(short_at ? end : sent);
}

/* rnfs_fetch_once(), and again after what broke it is mended - READ
 * changes nothing, so asking twice is safe: a dropped connection is
 * dialled again (a server restart, a timeout), a lost session set up
 * again, a lost open state opened again. At most twice, since a new
 * connection can show the open state went with the old one. */
static int64_t rnfs_fetch(struct rnfs_ctx *c, struct rnfs_file *f,
      uint64_t off, uint8_t *out, size_t len)
{
   unsigned mend;
   int64_t  r = -1;
   for (mend = 0; mend <= 2; mend++)
   {
      c->lost_session = 0;
      c->stale_state  = 0;
      if (c->fd < 0 && rnfs_redial(c) != 0)
      {
         c->status = RNFS_STATUS_NONE;
         return -1;
      }
      if ((r = rnfs_fetch_once(c, f, off, out, len)) >= 0 || c->redialing)
         break;
      if (c->fd >= 0 && c->lost_session)
      {
         if (nfs4_session_setup(c) != 0)
            break;
      }
      else if (c->fd >= 0 && c->stale_state && f->opened)
      {
         if (nfs4_reopen(c, f) != 0)
            break;
      }
      else if (c->fd >= 0)
         break;                         /* the server said no: final */
   }
   c->lost_session = 0;
   c->stale_state  = 0;
   return r;
}

static int64_t rnfs_write_once(struct rnfs_ctx *c, struct rnfs_file *f,
      const void *buf, size_t len);

/* Where a WRITE's data goes in c->tx, after all that is ahead of it: the
 * call's header, the COMPOUND's, the file, the state and the place */
static size_t rnfs_write_head(const struct rnfs_ctx *c, const struct rnfs_file *f)
{
   size_t fh = 4 + ((f->fh.len + 3) & ~(size_t)3);
   return c->version == 4
      ? (size_t)(nfs4_ops_place(c) - c->tx) + 4 + fh + 4 + 16 + 8 + 4 + 4
      : RNFS_RPC_HEAD + fh + 8 + 4 + 4 + 4;
}

/* The answer to one of the WRITEs that were not waited for */
static int rnfs_write_behind_one(struct rnfs_ctx *c, struct rnfs_file *f)
{
   struct xdr r;
   uint32_t   xid, count = 0;
   uint32_t   len;
   unsigned   i, slot;
   int        ok = 0;
   do
   {
      if (rnfs_rpc_recv(c, c->fd, &xid, &r) != 0)
      {
         rnfs_drop(c);
         c->unanswered++;
         c->behinds       = 0;
         c->behind_slots  = 0;
         c->behind_failed = 1;
         return -1;
      }
      for (i = 0; i < c->behinds && c->behind[i].xid != xid; i++);
   } while (i == c->behinds);                 /* not one of them: a stray */
   len          = c->behind[i].len;
   slot         = c->behind[i].slot;
   c->behind[i] = c->behind[--c->behinds];
   c->behind_slots &= ~(1u << slot);
   c->status    = xdr_get_u32(&r);
   if (c->version == 4)
   {
      size_t tl;
      xdr_get_opaque(&r, &tl);                /* tag */
      xdr_get_u32(&r);                        /* numres */
      ok = (!c->have_session || nfs4_sequence_res(&r, c, slot) == NFS3_OK)
         && c->status == NFS3_OK
         && nfs4_res(&r) == NFS3_OK && nfs4_res(&r) == NFS3_OK;
   }
   else
   {
      struct rnfs_stat st;
      int              said = xdr_get_wcc_data(&r, &st);
      ok      = c->status == NFS3_OK;
      f->said = f->said && said;
      /* They are not answered in the order they were done in: of what they
       * say, the last is the latest and the largest */
      if (said && (st.mtime > f->st.mtime
               || (st.mtime == f->st.mtime && st.mtime_nsec > f->st.mtime_nsec)))
      {
         f->st.mtime      = st.mtime;
         f->st.mtime_nsec = st.mtime_nsec;
      }
      if (said && st.size > f->st.size)
         f->st.size       = st.size;
   }
   if (ok)
      count = xdr_get_u32(&r);
   if (!ok || r.fail || count != len)
   {
      rnfs_err(c, "write failed");
      c->behind_failed = 1;
   }
   return 0;
}

uint8_t *rnfs_write_place(struct rnfs_ctx *c, struct rnfs_file *f, size_t *len)
{
   unsigned depth = c->version == 4 && c->have_session && c->slots < RNFS_PIPELINE
      ? c->slots : RNFS_PIPELINE;
   if (c->fd < 0 || c->behind_failed || (c->version == 4 && !f->opened))
      return NULL;
   while (c->behinds >= depth)
      if (rnfs_write_behind_one(c, f) != 0)
         return NULL;
   if (*len > c->io_size)
      *len = c->io_size;
   f->ra_len = 0;                  /* the window is stale past a write */
   return c->tx + rnfs_write_head(c, f);
}

int rnfs_write_send(struct rnfs_ctx *c, struct rnfs_file *f, size_t len)
{
   struct xdr x;
   uint8_t   *args = RNFS_ARGS(c);
   uint8_t   *data = c->tx + rnfs_write_head(c, f);
   size_t     pad  = (4 - (len & 3)) & 3;
   unsigned   slot = 0;
   uint32_t   xid;

   if (!len)
      return 0;
   while (c->behind_slots & (1u << slot))
      slot++;
   x.p = args; x.end = c->tx + c->buf_size; x.fail = 0;
   if (c->version == 4)
   {
      nfs4_head(&x, c, 2, c->have_session);   /* PUTFH, WRITE */
      if (c->have_session)
         nfs4_sequence(&x, c, slot);
      nfs4_put_fh(&x, &f->fh);
      xdr_u32(&x, OP_WRITE_OP);
      memcpy(x.p, f->stateid, 16); x.p += 16;
      xdr_u64(&x, f->offset);
   }
   else
   {
      xdr_fh(&x, &f->fh);
      xdr_u64(&x, f->offset);
      xdr_u32(&x, (uint32_t)len);
   }
   xdr_u32(&x, 2);                            /* FILE_SYNC */
   xdr_u32(&x, (uint32_t)len);
   memset(data + len, 0, pad);
   if (     x.fail || x.p != data
         || rnfs_rpc_send(c, c->fd, NFS_PROG, c->version == 4 ? 4 : NFS_VERS,
            c->version == 4 ? NFS4_COMPOUND : NFS_WRITE, args,
            (size_t)(data + len + pad - args), &xid) != 0)
   {
      rnfs_drop(c);
      c->unanswered++;
      c->behinds       = 0;
      c->behind_slots  = 0;
      c->behind_failed = 1;
      return -1;
   }
   c->behind[c->behinds].xid    = xid;
   c->behind[c->behinds].len    = (uint32_t)len;
   c->behind[c->behinds++].slot = slot;
   c->behind_slots |= 1u << slot;
   f->offset       += len;
   if (f->offset > f->size)
      f->size = f->offset;
   return 0;
}

int rnfs_write_wait(struct rnfs_ctx *c, struct rnfs_file *f)
{
   int failed;
   while (c->behinds && rnfs_write_behind_one(c, f) == 0);
   failed           = c->behind_failed;
   c->behind_failed = 0;
   return failed ? -1 : 0;
}

/* Several calls' worth at once. False when that did not do: @f is where it
 * was, for it to be written again one after the other. */
static bool rnfs_write_many(struct rnfs_ctx *c, struct rnfs_file *f,
      const uint8_t *in, size_t len)
{
   uint64_t start = f->offset;
   size_t   done  = 0;
   while (done < len)
   {
      size_t   n  = len - done;
      uint8_t *to = rnfs_write_place(c, f, &n);
      if (!to)
         break;
      memcpy(to, in + done, n);
      if (rnfs_write_send(c, f, n) != 0)
         break;
      done += n;
   }
   if (rnfs_write_wait(c, f) == 0 && done == len)
      return true;
   f->offset = start;
   return false;
}

/* A write goes to an explicit offset, so sending the same octets there
 * again changes nothing: one that failed because the connection went
 * is written again, from where it began, on a new one. */
int64_t rnfs_write(struct rnfs_ctx *c, struct rnfs_file *f, const void *buf, size_t len)
{
   uint64_t start = f->offset;
   int64_t  r;
   bool     lost = false;
   if (len > c->io_size && c->fd >= 0)
   {
      if (rnfs_write_many(c, f, (const uint8_t*)buf, len))
         return (int64_t)len;
      lost = c->fd < 0;             /* this is on a new connection then */
   }
   r = rnfs_write_once(c, f, buf, len);
   if (r >= 0 || c->fd >= 0 || c->redialing || lost)
      return r;
   f->offset = start;
   return rnfs_write_once(c, f, buf, len);
}

int64_t rnfs_read(struct rnfs_ctx *c, struct rnfs_file *f, void *buf, size_t len)
{
   uint8_t *out = (uint8_t*)buf;
   int64_t  n;

   if (!len)
      return 0;
   if (!c->readahead || len >= c->readahead)
   {
      f->ra_len = 0;
      n = rnfs_fetch(c, f, f->offset, out, len);
      if (n > 0)
         f->offset += (uint64_t)n;
      return n;
   }
   if (f->ra_len && f->offset >= f->ra_off && f->offset + len <= f->ra_off + f->ra_len)
   {
      memcpy(out, f->ra + (f->offset - f->ra_off), len);
      f->offset += len;
      return (int64_t)len;
   }
   if (!f->ra)
   {
      f->ra_cap = c->readahead;
      if (!(f->ra = (uint8_t*)malloc(f->ra_cap)))
      {
         n = rnfs_fetch(c, f, f->offset, out, len);
         if (n > 0)
            f->offset += (uint64_t)n;
         return n;
      }
   }
   n = rnfs_fetch(c, f, f->offset, f->ra, f->ra_cap);
   if (n < 0)
   {
      f->ra_len = 0;
      return -1;
   }
   f->ra_off = f->offset;
   f->ra_len = (size_t)n;
   if ((size_t)n < len)
      len = (size_t)n;
   memcpy(out, f->ra, len);
   f->offset += len;
   return (int64_t)len;
}

static int64_t rnfs_write_once(struct rnfs_ctx *c, struct rnfs_file *f,
      const void *buf, size_t len)
{
   const uint8_t *in = (const uint8_t*)buf;
   size_t done = 0;
   f->ra_len = 0;                  /* the window is stale past a write */
   if (c->version == 4)
      return nfs4_write(c, f, buf, len);
   while (done < len)
   {
      uint8_t *args = RNFS_ARGS(c);
      struct xdr x, reply;
      uint32_t count;
      size_t   n = len - done;
      if (n > c->io_size)
         n = c->io_size;
      x.p = args; x.end = c->tx + c->buf_size; x.fail = 0;
      xdr_fh(&x, &f->fh);
      xdr_u64(&x, f->offset);
      xdr_u32(&x, (uint32_t)n);
      xdr_u32(&x, 2);                            /* FILE_SYNC */
      xdr_opaque(&x, in + done, n);
      if (x.fail)
         return -1;
      if (rnfs_call(c, NFS_WRITE, args, (size_t)(x.p - args), &reply) != 0)
         return -1;
      if (c->status != NFS3_OK)
      {
         rnfs_err(c, "write failed");
         return -1;
      }
      f->said = xdr_get_wcc_data(&reply, &f->st);
      count   = xdr_get_u32(&reply);
      if (reply.fail || count > n)
         return -1;
      done      += count;
      f->offset += count;
      if (f->offset > f->size)
         f->size = f->offset;
      if (count == 0)
         break;
   }
   return (int64_t)done;
}

int64_t rnfs_seek(struct rnfs_ctx *c, struct rnfs_file *f, int64_t off, int whence)
{
   int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)f->offset : (int64_t)f->size;
   (void)c;
   if (whence < 0 || whence > 2 || base + off < 0)
      return -1;
   f->offset = (uint64_t)(base + off);
   return (int64_t)f->offset;
}

int64_t rnfs_tell(const struct rnfs_file *f) { return (int64_t)f->offset; }

int rnfs_ftruncate(struct rnfs_ctx *c, struct rnfs_file *f, uint64_t size)
{
   if (c->version == 4 ? nfs4_set_size(c, f, size) != 0 : rnfs_set_size(c, &f->fh, size) != 0)
      return -1;
   f->ra_len = 0;
   f->size = size;
   if (f->offset > size)
      f->offset = size;
   return 0;
}

int rnfs_close(struct rnfs_ctx *c, struct rnfs_file *f)
{
   return rnfs_close_stat(c, f, NULL);
}

int rnfs_close_stat(struct rnfs_ctx *c, struct rnfs_file *f,
      struct rnfs_stat *st)
{
   int ret    = st ? 1 : 0;
   int behind = c && f ? rnfs_write_wait(c, f) : 0;
   if (c && f && c->version == 4 && f->opened)
      ret = nfs4_close(c, f, st);
   else if (f && st && f->said)
   {
      *st = f->st;
      ret = 0;
   }
   if (f)
   {
      free(f->ra);
      free(f->path);
      nfs4_state_unlink(f);
   }
   free(f);
   return behind != 0 ? -1 : ret;
}

int rnfs_stat(struct rnfs_ctx *c, const char *path, struct rnfs_stat *st)
{
   struct rnfs_fh fh;
   if (c->version == 4)
      return nfs4_walk(c, path, &fh, st, 0, NULL, 0);
   return rnfs_walk(c, path, &fh, st, 0, NULL, 0);
}

/* diropargs3 call with no results to keep: REMOVE, MKDIR (with sattr3). */
static int rnfs_dirop_once(struct rnfs_ctx *c, uint32_t proc, const char *path, int mkdir_attrs)
{
   struct rnfs_fh dir;
   char last[256];
   uint8_t args[NFS3_FHSIZE + 4 + 260 + 40];
   struct xdr x, reply;
   if (rnfs_walk(c, path, &dir, NULL, 1, last, sizeof(last)) != 0 || !last[0])
      return -1;
   x.p = args; x.end = args + sizeof(args); x.fail = 0;
   xdr_fh(&x, &dir);
   xdr_string(&x, last);
   if (mkdir_attrs)
   {
      xdr_u32(&x, 1); xdr_u32(&x, 0755);
      xdr_u32(&x, 0); xdr_u32(&x, 0); xdr_u32(&x, 0); xdr_u32(&x, 0); xdr_u32(&x, 0);
   }
   if (x.fail || rnfs_call(c, proc, args, (size_t)(x.p - args), &reply) != 0)
      return -1;
   if (c->status != NFS3_OK)
   {
      rnfs_err(c, proc == NFS_REMOVE ? "remove failed" : "mkdir failed");
      return -1;
   }
   return 0;
}

static int rnfs_dirop(struct rnfs_ctx *c, uint32_t proc, const char *path, int mkdir_attrs)
{
   int ret = rnfs_dirop_once(c, proc, path, mkdir_attrs);
   return ret != 0 && rnfs_dcache_stale(c)
      ? rnfs_dirop_once(c, proc, path, mkdir_attrs) : ret;
}

int rnfs_unlink(struct rnfs_ctx *c, const char *path)
{
   int ret;
   if (rnfs_ready(c) != 0)
      return -1;
   c->one_try = 1;
   ret        = c->version == 4 ? nfs4_dirop(c, 0, path)
                                : rnfs_dirop(c, NFS_REMOVE, path, 0);
   c->one_try = 0;
   return ret;
}
int rnfs_mkdir(struct rnfs_ctx *c, const char *path)
{
   if (rnfs_ready(c) != 0)
      return -1;
   return c->version == 4 ? nfs4_dirop(c, 1, path) : rnfs_dirop(c, NFS_MKDIR, path, 1);
}

/* RENAME, or LINK of a file under a second name */
static int rnfs_rename_once(struct rnfs_ctx *c, const char *from,
      const char *to, int link)
{
   struct rnfs_fh ffh, tdir;
   char flast[256], tlast[256];
   uint8_t args[2 * (NFS3_FHSIZE + 4 + 260)];
   struct xdr x, reply;
   flast[0] = '\0';
   if (     rnfs_walk(c, from, &ffh, NULL, !link, flast, sizeof(flast)) != 0
         || (!link && !flast[0])
         || rnfs_walk(c, to, &tdir, NULL, 1, tlast, sizeof(tlast)) != 0
         || !tlast[0])
      return -1;
   x.p = args; x.end = args + sizeof(args); x.fail = 0;
   xdr_fh(&x, &ffh);
   if (!link)
      xdr_string(&x, flast);
   xdr_fh(&x, &tdir); xdr_string(&x, tlast);
   if (x.fail || rnfs_call(c, link ? NFS_LINK : NFS_RENAME, args,
            (size_t)(x.p - args), &reply) != 0
         || c->status != NFS3_OK)
   {
      rnfs_err(c, link ? "link failed" : "rename failed");
      return -1;
   }
   return 0;
}

static int rnfs_rename_or_link(struct rnfs_ctx *c, const char *from,
      const char *to, int link)
{
   int ret;
   if (rnfs_ready(c) != 0)
      return -1;
   c->one_try = 1;
   ret        = c->version == 4 ? nfs4_rename(c, from, to, link)
                                : rnfs_rename_once(c, from, to, link);
   if (ret != 0 && rnfs_dcache_stale(c))
      ret     = rnfs_rename_once(c, from, to, link);
   c->one_try = 0;
   if (!link && c->version != 4)
   {
      /* a directory may have moved, or be replaced by one that did */
      rnfs_dcache_forget(c, from);
      rnfs_dcache_forget(c, to);
   }
   return ret;
}

int rnfs_rename(struct rnfs_ctx *c, const char *from, const char *to)
{
   return rnfs_rename_or_link(c, from, to, 0);
}

int rnfs_link(struct rnfs_ctx *c, const char *from, const char *to)
{
   return rnfs_rename_or_link(c, from, to, 1);
}

int rnfs_rmdir(struct rnfs_ctx *c, const char *path)
{
   int ret;
   if (rnfs_ready(c) != 0)
      return -1;
   if (c->version == 4)
      return nfs4_dirop(c, 0, path);
   ret = rnfs_dirop(c, NFS_RMDIR, path, 0);
   rnfs_dcache_forget(c, path);
   return ret;
}

int rnfs_replace_same(struct rnfs_ctx *c, const char *from, const char *to,
      const char *keep, const char *lock, const struct rnfs_stat *was)
{
   if (c->version != 4)
      return 1;
   return rnfs_ready(c) == 0 ? nfs4_same(c, from, to, keep, lock, was) : -1;
}

int rnfs_place_new(struct rnfs_ctx *c, const char *from, const char *to)
{
   if (c->version != 4)
      return 1;
   return rnfs_ready(c) == 0 ? nfs4_same(c, from, to, NULL, NULL, NULL) : -1;
}

int rnfs_remove_same(struct rnfs_ctx *c, const char *path,
      const char *aside, const char *lock, const struct rnfs_stat *was)
{
   if (c->version != 4)
      return 1;
   return rnfs_ready(c) == 0 ? nfs4_same(c, NULL, path, aside, lock, was) : -1;
}

/* ---- directories -------------------------------------------------- */

struct rnfs_dir *rnfs_opendir(struct rnfs_ctx *c, const char *path)
{
   struct rnfs_dir *d = (struct rnfs_dir*)calloc(1, sizeof(*d));
   struct rnfs_stat st;
   int walked;
   c->error[0] = '\0';
   if (!d)
   {
      rnfs_err(c, "out of memory");
      return NULL;
   }
   walked = c->version == 4 ? nfs4_walk(c, path, &d->fh, &st, 0, NULL, 0)
                            : rnfs_walk(c, path, &d->fh, &st, 0, NULL, 0);
   if (walked != 0 || !st.is_dir)
   {
      /* a failed walk has said why */
      if (walked == 0 || !c->error[0])
         rnfs_err(c, "not a directory");
      free(d);
      return NULL;
   }
   if (!(d->buf = (uint8_t*)malloc(NFS3_MAX_IO)))
   {
      rnfs_err(c, "out of memory");
      free(d);
      return NULL;
   }
   return d;
}

/* One READDIRPLUS round into d->buf: the raw entry list, kept as XDR.
 * A server without READDIRPLUS (unfs3, some embedded ones) answers
 * NOTSUPP; from then on plain READDIR is used and each entry's
 * attributes come from a LOOKUP. */
static int rnfs_readdir_fill(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   uint8_t args[NFS3_FHSIZE + 32];
   struct xdr x, reply;
   struct rnfs_stat st;

   for (;;)
   {
      x.p = args; x.end = args + sizeof(args); x.fail = 0;
      xdr_fh(&x, &d->fh);
      xdr_u64(&x, d->cookie);
      memcpy(x.p, d->cookieverf, 8); x.p += 8;   /* fixed 8 octets, no length */
      if (!d->plain)
         xdr_u32(&x, 8192);                       /* dircount */
      xdr_u32(&x, NFS3_MAX_IO);                   /* (max)count */
      if (rnfs_call(c, d->plain ? NFS_READDIR : NFS_READDIRPLUS, args,
               (size_t)(x.p - args), &reply) != 0)
         return -1;
      if (c->status == NFS3ERR_NOTSUPP && !d->plain)
      {
         d->plain = 1;
         continue;
      }
      break;
   }
   if (c->status != NFS3_OK)
   {
      rnfs_err_status(c, d->plain ? "READDIR" : "READDIRPLUS", NULL, 0, c->status);
      return -1;
   }
   xdr_get_post_op_attr(&reply, &st);
   return rnfs_readdir_take(d, &reply);
}

/* Attributes of one entry by LOOKUP, for the plain READDIR path. */
static void rnfs_entry_attrs(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   uint8_t args[NFS3_FHSIZE + 4 + 260];
   struct xdr x, reply;
   struct rnfs_fh fh;
   x.p = args; x.end = args + sizeof(args); x.fail = 0;
   xdr_fh(&x, &d->fh);
   xdr_string(&x, d->ent.name);
   if (x.fail || rnfs_call(c, NFS_LOOKUP, args, (size_t)(x.p - args), &reply) != 0
         || c->status != NFS3_OK || xdr_get_fh(&reply, &fh) != 0)
   {
      /* with no answer it may be a directory */
      if (x.fail || c->status == RNFS_STATUS_NONE)
         d->cut = 1;
      return;
   }
   xdr_get_post_op_attr(&reply, &d->ent.st);
}

const struct rnfs_dirent *rnfs_readdir(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   for (;;)
   {
      struct xdr x;
      const uint8_t *name;
      size_t name_len;
      if (d->done)
         return NULL;
      if (d->buf_off >= d->buf_len)
      {
         if ((c->version == 4 ? nfs4_readdir_fill(c, d) : rnfs_readdir_fill(c, d)) != 0)
            return NULL;
      }
      x.p = d->buf + d->buf_off; x.end = d->buf + d->buf_len; x.fail = 0;
      if (!xdr_get_u32(&x))                    /* value_follows */
      {
         d->done = 1;                          /* then eof flag; either way the list ended */
         d->cut |= x.fail;
         if (!x.fail && xdr_get_u32(&x) == 0)
         {
            /* eof false: more to fetch */
            d->done = 0;
            d->buf_off = d->buf_len;
            if ((c->version == 4 ? nfs4_readdir_fill(c, d) : rnfs_readdir_fill(c, d)) != 0)
               return NULL;
            continue;
         }
         return NULL;
      }
      memset(&d->ent.st, 0, sizeof(d->ent.st));
      if (c->version == 4)
      {
         /* entry4: cookie, name, fattr4 */
         d->cookie = xdr_get_u64(&x);
         name = xdr_get_opaque(&x, &name_len);
         if (nfs4_get_fattr(&x, &d->ent.st) != 0)
            x.fail = 1;
      }
      else
      {
      xdr_get_u64(&x);                         /* fileid */
      name = xdr_get_opaque(&x, &name_len);
      d->cookie = xdr_get_u64(&x);
      }
      if (c->version != 4 && !d->plain)
      {
         xdr_get_post_op_attr(&x, &d->ent.st);
         if (xdr_get_u32(&x))                  /* name_handle present */
         {
            size_t hl;
            xdr_get_opaque(&x, &hl);
         }
      }
      if (x.fail || !name)
      {
         d->done = 1;
         d->cut  = 1;
         return NULL;
      }
      d->buf_off = (size_t)(x.p - d->buf);
      if (name_len >= sizeof(d->ent.name))
         name_len = sizeof(d->ent.name) - 1;
      memcpy(d->ent.name, name, name_len);
      d->ent.name[name_len] = '\0';
      if (strcmp(d->ent.name, ".") == 0 || strcmp(d->ent.name, "..") == 0)
         continue;
      if (c->version != 4 && d->plain)
         rnfs_entry_attrs(c, d);
      return &d->ent;
   }
}

int rnfs_dir_ended(const struct rnfs_dir *d) { return d->done && !d->cut; }

void rnfs_closedir(struct rnfs_ctx *c, struct rnfs_dir *d)
{
   (void)c;
   if (!d)
      return;
   free(d->buf);
   free(d);
}

int rnfs_ping(struct rnfs_ctx *c)
{
   struct xdr reply;
   if (c->fd < 0)
      return -1;
   return rnfs_rpc(c, c->fd, NFS_PROG, c->version == 4 ? 4 : NFS_VERS, NFS_NULL, NULL, 0, &reply);
}

void rnfs_set_readahead(struct rnfs_ctx *c, uint32_t bytes)
{
   c->readahead = bytes;
}
