/* Copyright  (C) 2026 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (net_smb2.c).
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
#include <time.h>
#include <errno.h>

#include <net/net_smb2.h>
#include <net/net_krb5.h>
#include <net/net_compat.h>
#include <net/net_socket.h>
#include <crypto/crypto.h>
#include <crypto/kdf.h>
#include <lrc_hash.h>
#include <encodings/utf.h>
#include <compat/strl.h>
#include <features/features_cpu.h>

/* ---- constants ---------------------------------------------------- */

#define SMB2_PORT 445

#define SMB2_NEGOTIATE        0x0000
#define SMB2_SESSION_SETUP    0x0001
#define SMB2_LOGOFF           0x0002
#define SMB2_TREE_CONNECT     0x0003
#define SMB2_TREE_DISCONNECT  0x0004
#define SMB2_CREATE           0x0005
#define SMB2_CLOSE            0x0006
#define SMB2_FLUSH            0x0007
#define SMB2_READ             0x0008
#define SMB2_WRITE            0x0009
#define SMB2_IOCTL            0x000b
#define SMB2_ECHO             0x000d
#define SMB2_QUERY_DIRECTORY  0x000e
#define SMB2_QUERY_INFO       0x0010
#define SMB2_SET_INFO         0x0011

#define SMB2_FLAGS_SIGNED     0x00000008
#define SMB2_FLAGS_RELATED    0x00000004

#define STATUS_SUCCESS                  0x00000000
#define STATUS_MORE_PROCESSING_REQUIRED 0xc0000016
#define STATUS_END_OF_FILE              0xc0000011
#define STATUS_NO_MORE_FILES            0x80000006
#define STATUS_NO_SUCH_FILE             0xc000000f
#define STATUS_OBJECT_NAME_NOT_FOUND    0xc0000034
#define STATUS_OBJECT_NAME_COLLISION    0xc0000035
#define STATUS_OBJECT_PATH_NOT_FOUND    0xc000003a
#define STATUS_LOGON_FAILURE            0xc000006d
#define STATUS_SHARING_VIOLATION        0xc0000043
#define STATUS_DELETE_PENDING           0xc0000056

#define DIALECT_202 0x0202
#define DIALECT_210 0x0210
#define DIALECT_300 0x0300
#define DIALECT_302 0x0302
#define DIALECT_311 0x0311

#define CIPHER_AES128_CCM 0x0001
#define CIPHER_AES128_GCM 0x0002
/* 3.1.1 signing algorithms (SIGNING_CAPABILITIES) */
#define SIGN_AES_CMAC     0x0001
#define SIGN_AES_GMAC     0x0002
#define SMB2_CANCEL_CMD   0x000C

#define SMB2_HDR_SIZE 64
#define FSCTL_SRV_REQUEST_RESUME_KEY 0x00140078
#define FSCTL_SRV_COPYCHUNK_WRITE    0x001480f2
#define SMB2_TRANSFORM_HDR_SIZE 52
/* One credit's worth of data, and the unit of the small buffers
 * (directory pages, the srvsvc pipe). Reads and writes go up to
 * SMB2_LARGE_IO once the server has granted the credits; the
 * connection's buffers are sized to what it negotiated. */
#define SMB2_MAX_IO   (64 * 1024)
/* The 3DS keeps the 64 KiB start: its RAM is small, four connections
 * at 1 MiB would hold 8 MiB of buffers, and its Wi-Fi gains nothing. */
#ifdef _3DS
#define SMB2_LARGE_IO (64 * 1024)
#else
#define SMB2_LARGE_IO (1024 * 1024)
#endif
#define SMB2_BUF_SIZE(io) (SMB2_TRANSFORM_HDR_SIZE + SMB2_HDR_SIZE + (io) + 4096)
#define SMB2_RX_SIZE  SMB2_BUF_SIZE(SMB2_MAX_IO)

/* FILE_* access, attributes and create options, prefixed so they
 * do not collide with the Win32 headers' own definitions. */
#define SMB2_FILE_READ_DATA        0x00000001
#define SMB2_FILE_WRITE_DATA       0x00000002
#define SMB2_FILE_APPEND_DATA      0x00000004
#define SMB2_FILE_READ_EA          0x00000008
#define SMB2_FILE_READ_ATTRIBUTES  0x00000080
#define SMB2_FILE_WRITE_ATTRIBUTES 0x00000100
#define SMB2_FILE_LIST_DIRECTORY   0x00000001
#define SMB2_SYNCHRONIZE           0x00100000
#define SMB2_FILE_ATTRIBUTE_DIRECTORY 0x00000010
#define SMB2_FILE_SHARE_ALL        0x00000007
#define SMB2_FILE_OPEN             0x00000001
#define SMB2_FILE_CREATE           0x00000002
#define SMB2_FILE_OPEN_IF          0x00000003
#define SMB2_FILE_OVERWRITE_IF     0x00000005
#define SMB2_FILE_DIRECTORY_FILE     0x00000001
#define SMB2_FILE_NON_DIRECTORY_FILE 0x00000040
#define SMB2_FILE_DELETE_ON_CLOSE    0x00001000
#define SMB2_DELETE                  0x00010000

/* NTLMSSP */
#define NTLMSSP_NEGOTIATE_UNICODE        0x00000001
#define NTLMSSP_REQUEST_TARGET           0x00000004
#define NTLMSSP_NEGOTIATE_SIGN           0x00000010
#define NTLMSSP_NEGOTIATE_NTLM           0x00000200
#define NTLMSSP_NEGOTIATE_ALWAYS_SIGN    0x00008000
#define NTLMSSP_NEGOTIATE_EXT_SESSSEC    0x00080000
#define NTLMSSP_NEGOTIATE_TARGET_INFO    0x00800000
#define NTLMSSP_NEGOTIATE_128            0x20000000
#define NTLMSSP_NEGOTIATE_56             0x80000000

struct rsmb_file
{
   struct rsmb_file *next, *prev;   /* the context's open files */
   uint64_t offset;
   uint64_t size;
   uint8_t  fid[16];
   /* read-ahead: the last fetched window, so a run of small
    * sequential reads costs one round trip per window */
   uint8_t *ra;
   uint64_t ra_off;
   size_t   ra_len;
   size_t   ra_cap;
};

struct rsmb_dir
{
   struct rsmb_dirent ent;
   uint8_t  *buf;       /* one QUERY_DIRECTORY response's entries */
   size_t    buf_len;
   size_t    buf_off;
   uint32_t  buf_cap;
   uint8_t   fid[16];
   uint8_t   done;
};

/* Up to this many READ or WRITE requests in flight at once: a window's
 * worth runs near line rate instead of one round trip per chunk. */
#define RSMB_PIPELINE 8

/* Requests on one file that go out as one message (a compound of related
 * operations), for one round trip: the first is a CREATE, or names the
 * file, and the ones after it take RSMB_RELATED for its id. */
#define RSMB_CHAIN 3

struct rsmb_op
{
   uint8_t *out;                /* the reply's body, up to @cap of it */
   size_t   cap;
   size_t   len;                /* how much there is in @out */
   size_t   at;                 /* the message in c->tx, after the slot */
   size_t   body;               /* its body's octets */
   uint32_t status;
   unsigned fid_at;             /* the file's id in the body; 0 in a CREATE */
   unsigned charge;             /* the credits it takes, and the ids */
   unsigned mid;                /* its id, from the first one's on */
   /* the whole reply's body where it was received, for one that is large:
    * until something else is, and NULL when something was */
   const uint8_t *view;
   size_t   view_len;
};

struct rsmb_chain
{
   struct rsmb_op op[RSMB_CHAIN];
   unsigned       n;
};

struct rsmb_ctx
{
   /* files open on this context: freed with it, as libsmb2 frees a
    * context's handles, so a caller dropping a dead connection does
    * not have to close each one over it first */
   struct rsmb_file *files;
   uint8_t *rx;                 /* SMB2_RX_SIZE */
   uint8_t *tx;                 /* SMB2_RX_SIZE */
   char    *user;
   char    *password;
   char    *domain;
   uint64_t session_id;
   uint8_t  cut;              /* rsmb_was_cut()'s */
   uint8_t  timed_out;        /* rsmb_timed_out()'s */
   size_t   sent;             /* about the largest request on its way */
   uint64_t previous;         /* PreviousSessionId: rsmb_set_previous() */
   uint64_t message_id;
   uint32_t tree_id;
   uint32_t max_read;
   uint32_t readahead;          /* window per file, 0 = off */
   uint8_t  readahead_set;      /* the caller chose; keep it at negotiate */
   uint32_t max_write;
   uint32_t max_transact;
   uint32_t io_size;            /* largest single read or write */
   size_t   buf_size;           /* rx and tx capacity */
   int      credits;            /* granted by the server, unspent */
   /* WRITEs sent and not answered yet, rsmb_write_send()'s */
   struct
   {
      uint64_t mid;
      size_t   len;
   } behind[RSMB_PIPELINE];
   unsigned behinds;
   int8_t   behind_failed;          /* -1 one was refused, -2 no more answers */
   /* rsmb_put_begin()'s, for rsmb_put_end() */
   struct rsmb_chain put;
   size_t   put_len;
   uint8_t  put_created[88];
   uint8_t  put_written[16];
   uint8_t  put_closed[60];
   int      chains;             /* 1: it has carried one out; -1: it does not */
   unsigned charge;             /* CreditCharge of the next message */
   uint32_t status;
   unsigned dialect;
   unsigned cipher;             /* 0, CIPHER_AES128_CCM or _GCM */
   unsigned timeout;
   bool   (*cancelled)(void *);
   void    *cancel_data;
   uint16_t port;
   int      fd;
   uint8_t  session_key[16];
   uint8_t  signing_key[16];
   /* 3.1.1: the algorithm the server chose, SIGN_AES_CMAC unless it
    * took GMAC; the GMAC key schedule, set up with the keys */
   unsigned sign_alg;
   struct aes_gcm_ctx sign_gcm;
   uint8_t  enc_key[16];        /* client -> server */
   uint8_t  dec_key[16];        /* server -> client */
   uint8_t  preauth[64];        /* 3.1.1 hash chain */
   uint64_t nonce_counter;
   uint8_t  signing;            /* sign requests once the session is up */
   uint8_t  session_ready;      /* keys derived: sign / verify from here */
   uint8_t  encrypt;            /* seal everything after setup */
   uint8_t  connected;
   char     server[256];
   char     error[128];
   /* a send or receive that fails is RSMB_PHASE_CONNECT, whatever
    * step the connect was on */
   enum rsmb_phase phase;
   /* Kerberos: set, the session is authenticated with a ticket for
    * cifs/@server from @krb_kdc, falling back to NTLMSSP when the
    * KDC cannot be reached or refuses */
   char     krb_realm[128];
   char     krb_kdc[256];
   uint16_t krb_port;
   uint8_t  krb_used;           /* the session came from Kerberos */
};

/* ---- little-endian helpers ---------------------------------------- */

static void smb_put16(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void smb_put32(uint8_t *p, uint32_t v) { crypto_store32_le(p, v); }
static void smb_put64(uint8_t *p, uint64_t v) { crypto_store64_le(p, v); }
static unsigned smb_get16(const uint8_t *p)   { return p[0] | ((unsigned)p[1] << 8); }
static uint32_t smb_get32(const uint8_t *p)   { return crypto_load32_le(p); }
static uint64_t smb_get64(const uint8_t *p)
{
   return (uint64_t)crypto_load32_le(p) | ((uint64_t)crypto_load32_le(p + 4) << 32);
}

static void rsmb_err(struct rsmb_ctx *c, const char *msg)
{
   strlcpy(c->error, msg, sizeof(c->error));
}

/* The octets of a path's name in a request */
#define RSMB_NAME_MAX 2048

static bool rsmb_utf8_step(const unsigned char **sp, uint32_t *out)
{
   const unsigned char *s = *sp;
   unsigned char b0       = s[0];
   uint32_t cp;

   if (!b0)
      return false;
   if (b0 < 0x80)
   {
      *out = b0;
      *sp  = s + 1;
      return true;
   }
   if (b0 >= 0xc2 && b0 <= 0xdf)
   {
      if ((s[1] & 0xc0) != 0x80)
         return false;
      *out = ((uint32_t)(b0 & 0x1f) << 6) | (uint32_t)(s[1] & 0x3f);
      *sp  = s + 2;
      return true;
   }
   if (b0 >= 0xe0 && b0 <= 0xef)
   {
      if ((s[1] & 0xc0) != 0x80 || (s[2] & 0xc0) != 0x80)
         return false;
      cp = ((uint32_t)(b0 & 0x0f) << 12)
         | ((uint32_t)(s[1] & 0x3f) << 6)
         |  (uint32_t)(s[2] & 0x3f);
      if (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))
         return false;
      *out = cp;
      *sp  = s + 3;
      return true;
   }
   if (b0 >= 0xf0 && b0 <= 0xf4)
   {
      if (     (s[1] & 0xc0) != 0x80
            || (s[2] & 0xc0) != 0x80
            || (s[3] & 0xc0) != 0x80)
         return false;
      cp = ((uint32_t)(b0 & 0x07) << 18)
         | ((uint32_t)(s[1] & 0x3f) << 12)
         | ((uint32_t)(s[2] & 0x3f) << 6)
         |  (uint32_t)(s[3] & 0x3f);
      if (cp < 0x10000 || cp > 0x10ffff)
         return false;
      *out = cp;
      *sp  = s + 4;
      return true;
   }
   return false;
}

static int rsmb_path_octets(const char *path, size_t *out)
{
   const unsigned char *s = (const unsigned char*)path;
   size_t n = 0;

   if (!s)
      return -1;
   while (*s == '/' || *s == '\\')
      s++;
   while (*s)
   {
      uint32_t cp;
      if (!rsmb_utf8_step(&s, &cp))
         return -1;
      n += cp >= 0x10000 ? 4 : 2;
      if (n > RSMB_NAME_MAX)
         return 0;
   }
   *out = n;
   return 1;
}

bool rsmb_path_fits(const char *path)
{
   size_t n;
   return rsmb_path_octets(path, &n) > 0;
}

/* Whether rsmb_utf16() has room for all of @path: cut, it would name
 * another file */
static bool rsmb_name_fits(struct rsmb_ctx *c, const char *path)
{
   size_t n;
   int ok = rsmb_path_octets(path, &n);
   if (ok > 0)
      return true;
   rsmb_err(c, ok < 0 ? "bad utf-8" : "name too long");
   c->status = 0;
   return false;
}

/* UTF-8 to UTF-16LE; returns octets written, or 0 for empty. Path
 * separators become backslashes when @path is set. */
static size_t rsmb_utf16(const char *s, uint8_t *out, size_t cap, int path)
{
   const unsigned char *p = (const unsigned char*)s;
   size_t n = 0;
   while (p && *p)
   {
      uint32_t cp;
      if (!rsmb_utf8_step(&p, &cp))
         break;
      if (path && cp == '/')
         cp = '\\';
      if (cp >= 0x10000)
      {
         if (n + 4 > cap)
            break;
         cp -= 0x10000;
         smb_put16(out + n,     0xd800 | (cp >> 10));
         smb_put16(out + n + 2, 0xdc00 | (cp & 0x3ff));
         n += 4;
      }
      else
      {
         if (n + 2 > cap)
            break;
         smb_put16(out + n, cp);
         n += 2;
      }
   }
   return n;
}

/* UTF-16LE to UTF-8 into a NUL-terminated buffer. */
/* @off + @len lies within @total, checked so neither sum can wrap a
 * 32-bit size_t. */
static int rsmb_span_ok(size_t off, size_t len, size_t total)
{
   return off <= total && len <= total - off;
}

/* UTF-16LE to UTF-8; a surrogate without its pair becomes U+FFFD. */
static void rsmb_utf8(const uint8_t *in, size_t in_len, char *out, size_t cap)
{
   size_t i = 0, o = 0;
   while (i + 1 < in_len && o + 4 < cap)
   {
      uint32_t cp = smb_get16(in + i);
      i += 2;
      if (cp >= 0xd800 && cp < 0xe000)
      {
         uint32_t lo = (cp < 0xdc00 && i + 1 < in_len) ? smb_get16(in + i) : 0;
         if (lo >= 0xdc00 && lo < 0xe000)
         {
            i += 2;
            cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
         }
         else
            cp = 0xfffd;
      }
      if (cp < 0x80)
         out[o++] = (char)cp;
      else if (cp < 0x800)
      {
         out[o++] = (char)(0xc0 | (cp >> 6));
         out[o++] = (char)(0x80 | (cp & 0x3f));
      }
      else if (cp < 0x10000)
      {
         out[o++] = (char)(0xe0 | (cp >> 12));
         out[o++] = (char)(0x80 | ((cp >> 6) & 0x3f));
         out[o++] = (char)(0x80 | (cp & 0x3f));
      }
      else
      {
         out[o++] = (char)(0xf0 | (cp >> 18));
         out[o++] = (char)(0x80 | ((cp >> 12) & 0x3f));
         out[o++] = (char)(0x80 | ((cp >> 6) & 0x3f));
         out[o++] = (char)(0x80 | (cp & 0x3f));
      }
   }
   out[o] = '\0';
}

/* Windows FILETIME (100 ns since 1601) to Unix time. */
static void rsmb_filetime(struct rsmb_stat *st, uint64_t ft)
{
   const uint64_t epoch = (uint64_t)116444736u * 1000000000u;
   ft             = ft < epoch ? 0 : ft - epoch;
   st->mtime      = ft / 10000000u;
   st->mtime_nsec = (uint32_t)(ft % 10000000u) * 100;
}

/* ---- transport ---------------------------------------------------- */

/* The connection is over: nothing sent on it from here would be answered,
 * and a late answer would be taken for the next one's. All else fails at
 * once then, with no wait of its own. */
static void rsmb_drop(struct rsmb_ctx *c)
{
   if (c->fd >= 0)
      socket_close(c->fd);
   c->fd        = -1;
   c->connected = 0;
   crypto_memzero(c->session_key, 16);
   crypto_memzero(c->signing_key, 16);
   crypto_memzero(&c->sign_gcm, sizeof(c->sign_gcm));
   crypto_memzero(c->enc_key, 16);
   crypto_memzero(c->dec_key, 16);
}

static bool rsmb_cancelled(struct rsmb_ctx *c)
{
   if (!c->cancelled || !c->cancelled(c->cancel_data))
      return false;
   rsmb_drop(c);
   rsmb_err(c, "request cancelled");
   return true;
}

static bool rsmb_stop(void *data)
{
   struct rsmb_ctx *c = (struct rsmb_ctx*)data;
   return rsmb_cancelled(c) || c->fd < 0;
}

/* The timeout is of silence: a write of 1 MiB takes a slow link longer.
 * Only cancellable operations use short waits. */
static bool rsmb_transfer_once(struct rsmb_ctx *c, void *data, size_t len, bool send)
{
   if (c->fd < 0)
      return false;
   if (!socket_transfer_moving(c->fd, data, len, send,
            (int)c->timeout * 1000, c->sent, c->cancelled ? rsmb_stop : NULL, c))
      return false;
   return !rsmb_cancelled(c);
}

/* Notes a wait of the whole timeout: the caller hangs up, and one that
 * dials again would wait as long. */
static bool rsmb_transfer(struct rsmb_ctx *c, void *data, size_t len, bool send)
{
   bool ready = true;
   if (rsmb_transfer_once(c, data, len, send))
      return true;
   /* One that was closed or refused has that to tell; one that was waited
    * for in vain has nothing */
   if (     c->fd >= 0
         && socket_wait(c->fd, send ? NULL : &ready, send ? &ready : NULL, 0)
         && !ready)
      c->timed_out = 1;
   return false;
}

/* Sends one NetBIOS-framed message. @msg lives in c->tx, which keeps
 * four spare octets ahead of it for the length prefix, so frame and
 * prefix leave in a single write: as two, the frame sat in Nagle's
 * algorithm behind the unacknowledged prefix until the server's
 * delayed ACK, 40 ms on every request. */
static int rsmb_send_raw(struct rsmb_ctx *c, const uint8_t *msg, size_t len)
{
   uint8_t *nb = (uint8_t*)msg - 4;
   nb[0] = 0;
   nb[1] = (uint8_t)(len >> 16);
   nb[2] = (uint8_t)(len >> 8);
   nb[3] = (uint8_t)len;
   c->sent = len > c->sent / 2 ? len : c->sent / 2;
   if (!rsmb_transfer(c, nb, 4 + len, true))
   {
      rsmb_err(c, "send failed or timed out");
      c->cut  |= c->fd >= 0;
      c->phase = RSMB_PHASE_CONNECT;
      rsmb_drop(c);
      return -1;
   }
   return 0;
}

/* Reads one NetBIOS-framed message into c->rx; returns its length. */
static int rsmb_recv_raw(struct rsmb_ctx *c, size_t *len)
{
   uint8_t nb[4];
   size_t  n;
   if (!rsmb_transfer(c, nb, 4, false))
   {
      rsmb_err(c, "receive failed or timed out");
      c->cut  |= c->fd >= 0;
      c->phase = RSMB_PHASE_CONNECT;
      rsmb_drop(c);
      return -1;
   }
   n = ((size_t)nb[1] << 16) | ((size_t)nb[2] << 8) | nb[3];
   if (nb[0] != 0 || n < SMB2_HDR_SIZE || n > c->buf_size)
   {
      rsmb_err(c, "bad frame");
      c->phase = RSMB_PHASE_CONNECT;
      rsmb_drop(c);
      return -1;
   }
   if (!rsmb_transfer(c, c->rx, n, false))
   {
      rsmb_err(c, "receive failed or timed out");
      c->cut  |= c->fd >= 0;
      c->phase = RSMB_PHASE_CONNECT;
      rsmb_drop(c);
      return -1;
   }
   *len = n;
   return 0;
}

/* ---- signing and sealing ------------------------------------------ */

/* A message in pieces: a READ reply's payload received where the
 * caller wants it, its header and any trailer in c->rx. */
struct rsmb_seg
{
   const uint8_t *p;
   size_t         len;
};

/* The 16-octet signature of a message (its signature field zeroed),
 * by the connection's algorithm: HMAC-SHA256 on 2.x, AES-CMAC on 3.x,
 * AES-GMAC on 3.1.1 when the server chose it - the nonce being the
 * MessageId and then the sender (1 for the server) and CANCEL bits.
 * The header is in the first piece; one piece takes the one-shot. */
static void rsmb_mac(struct rsmb_ctx *c, const struct rsmb_seg *seg,
      unsigned n, int from_server, uint8_t *mac)
{
   const uint8_t *msg = seg[0].p;
   unsigned       i;

   if (c->dialect == DIALECT_311 && c->sign_alg == SIGN_AES_GMAC)
   {
      uint8_t nonce[12];
      memcpy(nonce, msg + 24, 8);
      smb_put32(nonce + 8, (from_server ? 1u : 0u)
            | (smb_get16(msg + 12) == SMB2_CANCEL_CMD ? 2u : 0u));
      if (n == 1)
         aes_gcm_encrypt(&c->sign_gcm, nonce, 12, msg, seg[0].len,
               NULL, 0, NULL, mac);
      else
      {
         struct aes_gcm_stream gs;
         aes_gcm_stream_init(&gs, &c->sign_gcm, nonce, 12);
         for (i = 0; i < n; i++)
            aes_gcm_stream_aad(&gs, seg[i].p, seg[i].len);
         aes_gcm_stream_tag(&gs, mac);
         crypto_memzero(&gs, sizeof(gs));
      }
   }
   else if (c->dialect >= DIALECT_300)
   {
      struct aes_ctx a;
      aes_init(&a, c->signing_key, 16);
      if (n == 1)
         aes_cmac(&a, msg, seg[0].len, mac);
      else
      {
         struct aes_cmac_ctx m;
         aes_cmac_init(&m, &a);
         for (i = 0; i < n; i++)
            aes_cmac_update(&m, seg[i].p, seg[i].len);
         aes_cmac_final(&m, mac);
      }
      crypto_memzero(&a, sizeof(a));
   }
   else if (n == 1)
      hmac_sha256(c->signing_key, 16, msg, seg[0].len, mac);
   else
   {
      struct hmac_sha256_ctx h;
      hmac_sha256_init(&h, c->signing_key, 16);
      for (i = 0; i < n; i++)
         hmac_sha256_update(&h, seg[i].p, seg[i].len);
      hmac_sha256_final(&h, mac);
   }
}

static void rsmb_sign(struct rsmb_ctx *c, uint8_t *msg, size_t len)
{
   uint8_t         mac[32];
   struct rsmb_seg seg;
   smb_put32(msg + 16, smb_get32(msg + 16) | SMB2_FLAGS_SIGNED);
   memset(msg + 48, 0, 16);
   seg.p   = msg;
   seg.len = len;
   rsmb_mac(c, &seg, 1, 0, mac);
   memcpy(msg + 48, mac, 16);
}

/* @hdr is the first piece's octets, writable: the signature field is
 * zeroed for the MAC and put back. */
static int rsmb_verify_segs(struct rsmb_ctx *c, uint8_t *hdr,
      const struct rsmb_seg *seg, unsigned n)
{
   uint8_t got[16], mac[32];
   if (!(smb_get32(hdr + 16) & SMB2_FLAGS_SIGNED))
      return -1;
   memcpy(got, hdr + 48, 16);
   memset(hdr + 48, 0, 16);
   rsmb_mac(c, seg, n, 1, mac);
   memcpy(hdr + 48, got, 16);
   return crypto_memeq_ct(got, mac, 16) ? 0 : -1;
}

static int rsmb_verify_sig(struct rsmb_ctx *c, uint8_t *msg, size_t len)
{
   struct rsmb_seg seg;
   seg.p   = msg;
   seg.len = len;
   return rsmb_verify_segs(c, msg, &seg, 1);
}

/* Wraps msg (len octets, in c->tx after the transform header slot)
 * in a TRANSFORM_HEADER; the sealed message is written in place. */
static int rsmb_seal(struct rsmb_ctx *c, uint8_t *frame, size_t msg_len)
{
   uint8_t *th  = frame;
   uint8_t *msg = frame + SMB2_TRANSFORM_HDR_SIZE;
   struct aes_ctx a;
   uint8_t tag[16];
   int r;

   memset(th, 0, SMB2_TRANSFORM_HDR_SIZE);
   th[0] = 0xfd; th[1] = 'S'; th[2] = 'M'; th[3] = 'B';
   /* nonce: counter, 11 or 12 octets used */
   smb_put64(th + 20, ++c->nonce_counter);
   smb_put32(th + 36, (uint32_t)msg_len);
   smb_put16(th + 42, 1);                      /* Flags / EncryptionAlgorithm */
   smb_put64(th + 44, c->session_id);

   if (aes_init(&a, c->enc_key, 16) != 0)
      return -1;
   if (c->cipher == CIPHER_AES128_GCM)
   {
      struct aes_gcm_ctx g;
      aes_gcm_init(&g, c->enc_key, 16);
      r = aes_gcm_encrypt(&g, th + 20, 12, th + 20, 32, msg, msg_len, msg, tag);
      crypto_memzero(&g, sizeof(g));
   }
   else
      r = aes_ccm_encrypt(&a, th + 20, 11, th + 20, 32, msg, msg_len, msg, tag, 16);
   crypto_memzero(&a, sizeof(a));
   if (r != 0)
      return -1;
   memcpy(th + 4, tag, 16);
   return 0;
}

/* Unseals c->rx in place; returns the plain message length. */
static int rsmb_unseal(struct rsmb_ctx *c, size_t *len)
{
   uint8_t *th  = c->rx;
   uint8_t *msg = c->rx + SMB2_TRANSFORM_HDR_SIZE;
   size_t   mlen;
   struct aes_ctx a;
   int r;

   if (*len < SMB2_TRANSFORM_HDR_SIZE)
      return -1;
   mlen = smb_get32(th + 36);
   if (mlen != *len - SMB2_TRANSFORM_HDR_SIZE || smb_get64(th + 44) != c->session_id)
      return -1;
   if (aes_init(&a, c->dec_key, 16) != 0)
      return -1;
   if (c->cipher == CIPHER_AES128_GCM)
   {
      struct aes_gcm_ctx g;
      aes_gcm_init(&g, c->dec_key, 16);
      r = aes_gcm_decrypt(&g, th + 20, 12, th + 20, 32, msg, mlen, th + 4, msg);
      crypto_memzero(&g, sizeof(g));
   }
   else
      r = aes_ccm_decrypt(&a, th + 20, 11, th + 20, 32, msg, mlen, th + 4, 16, msg);
   crypto_memzero(&a, sizeof(a));
   if (r != 0)
      return -1;
   memmove(c->rx, msg, mlen);
   *len = mlen;
   return 0;
}

/* ---- request / response ------------------------------------------- */

/* Builds a header for @cmd at c->tx (after the transform slot) and
 * returns a pointer to the body. */
static uint8_t *rsmb_begin(struct rsmb_ctx *c, unsigned cmd)
{
   uint8_t *h = c->tx + SMB2_TRANSFORM_HDR_SIZE;
   memset(h, 0, SMB2_HDR_SIZE);
   h[0] = 0xfe; h[1] = 'S'; h[2] = 'M'; h[3] = 'B';
   smb_put16(h + 4, 64);
   smb_put16(h + 6, (unsigned)(c->charge ? c->charge : 1));   /* CreditCharge */
   smb_put16(h + 12, cmd);
   smb_put16(h + 14, 64);                      /* CreditRequest: keep a pool */
   smb_put64(h + 24, c->message_id);
   smb_put32(h + 32, 0xfeff);                  /* ProcessId */
   smb_put32(h + 36, c->tree_id);
   smb_put64(h + 40, c->session_id);
   return h + SMB2_HDR_SIZE;
}

/* Sends the message built by rsmb_begin() with @body_len body octets
 * and reads the reply into c->rx; *body / *body_len describe the
 * reply body, c->status the NT status. Signs and seals per session
 * state; the preauth chain is fed when @preauth is set. */
/* Sign, seal and send the message in @c->tx; returns its id in @mid
 * and spends its credit charge, which is cleared. */
static int rsmb_send_msg(struct rsmb_ctx *c, size_t body_len, int preauth,
      uint64_t *mid, unsigned *charge)
{
   uint8_t *msg  = c->tx + SMB2_TRANSFORM_HDR_SIZE;
   size_t   len  = SMB2_HDR_SIZE + body_len;

   *mid    = c->message_id;
   *charge = c->charge ? c->charge : 1;
   if (c->signing && c->session_ready && !c->encrypt)
      rsmb_sign(c, msg, len);
   if (preauth && c->dialect == DIALECT_311)
   {
      struct sha512_state s;
      sha512_stream_init(&s, 0);
      sha512_stream_update(&s, c->preauth, 64);
      sha512_stream_update(&s, msg, len);
      sha512_stream_final(&s, c->preauth);
   }
   /* a multi-credit message consumes as many ids as its charge */
   c->message_id += *charge;
   c->credits    -= (int)*charge;
   c->charge      = 0;

   if (c->encrypt)
   {
      if (rsmb_seal(c, c->tx, len) != 0)
      {
         rsmb_err(c, "seal failed");
         return -1;
      }
      return rsmb_send_raw(c, c->tx, SMB2_TRANSFORM_HDR_SIZE + len);
   }
   return rsmb_send_raw(c, msg, len);
}

/* What a fetch has in flight: a READ reply to one of these requests
 * is received with its data at out + offs[slot], where the caller
 * wants it, rather than in c->rx. */
struct rsmb_route
{
   const uint64_t *mids;
   const size_t   *offs;
   const size_t   *lens;
   uint8_t        *out;
   unsigned        n;
   unsigned        slot;      /* the request a reply's data went to; n if none */
   uint32_t        placed;    /* how much went there */
};

/* the header and a READ response up to its Buffer */
#define RSMB_READ_HEAD (SMB2_HDR_SIZE + 16)

static int rsmb_recv_bytes(struct rsmb_ctx *c, uint8_t *dst, size_t len)
{
   if (len && !rsmb_transfer(c, dst, len, false))
   {
      rsmb_err(c, "receive failed or timed out");
      c->cut  |= c->fd >= 0;
      c->phase = RSMB_PHASE_CONNECT;
      rsmb_drop(c);
      return -1;
   }
   return 0;
}

/* The request a plain header @h of an @len-octet message answers, if
 * it is a successful READ whose data can be placed; its data's offset
 * and length. -1 when the message is to be received whole. */
static int rsmb_route_find(const struct rsmb_route *rt, const uint8_t *h,
      size_t len, uint32_t *doff, uint32_t *dlen)
{
   const uint8_t *r = h + SMB2_HDR_SIZE;
   uint64_t       mid;
   unsigned       i;

   if (     h[0] != 0xfe
         || smb_get16(h + 12) != SMB2_READ
         || smb_get32(h + 8)  != STATUS_SUCCESS
         || smb_get32(h + 20) != 0                 /* NextCommand */
         || smb_get16(r)      != 17)
      return -1;
   *doff = r[2];
   *dlen = smb_get32(r + 4);
   if (*doff < RSMB_READ_HEAD || !*dlen || *doff > len || *dlen > len - *doff)
      return -1;
   mid = smb_get64(h + 24);
   for (i = 0; i < rt->n; i++)
      if (rt->mids[i] == mid)
         break;
   if (i == rt->n || *dlen > rt->lens[i])
      return -1;
   return (int)i;
}

/* A sealed message of @n octets, its first four in c->rx: received,
 * authenticated and unsealed, a placeable READ reply's data straight
 * into its request's place - decrypted there in place, after the tag
 * (GCM) or with the MAC (CCM). c->rx is left with the plain header
 * and any trailer after it. */
static int rsmb_recv_sealed(struct rsmb_ctx *c, size_t n, size_t *len,
      struct rsmb_route *rt)
{
   uint8_t *th  = c->rx;
   uint8_t *msg = c->rx + SMB2_TRANSFORM_HDR_SIZE;
   uint8_t *dst = NULL;
   size_t   mlen, head, tail = 0;
   uint32_t doff = 0, dlen = 0;
   uint8_t  tag[16];
   int      slot = -1, ok;

   if (     !c->encrypt || n < SMB2_TRANSFORM_HDR_SIZE + SMB2_HDR_SIZE
         || rsmb_recv_bytes(c, th + 4, SMB2_TRANSFORM_HDR_SIZE - 4) != 0)
      goto bad;
   mlen = smb_get32(th + 36);
   if (mlen != n - SMB2_TRANSFORM_HDR_SIZE || smb_get64(th + 44) != c->session_id)
      goto bad;
   head = mlen < RSMB_READ_HEAD ? mlen : RSMB_READ_HEAD;
   if (rsmb_recv_bytes(c, msg, head) != 0)
      return -1;

   if (c->cipher == CIPHER_AES128_GCM)
   {
      struct aes_gcm_ctx    g;
      struct aes_gcm_stream gs;
      uint8_t               plain[256];   /* doff is one octet */

      aes_gcm_init(&g, c->dec_key, 16);
      aes_gcm_stream_init(&gs, &g, th + 20, 12);
      aes_gcm_stream_aad(&gs, th + 20, 32);
      /* the header decrypted aside to route by; the ciphertext stays
       * for the tag */
      aes_gcm_stream_crypt(&gs, 0, msg, plain, head);
      if (head < mlen)
         slot = rsmb_route_find(rt, plain, mlen, &doff, &dlen);
      if (slot < 0)
      {
         crypto_memzero(&g, sizeof(g));
         crypto_memzero(&gs, sizeof(gs));
         crypto_memzero(plain, sizeof(plain));
         if (rsmb_recv_bytes(c, msg + head, mlen - head) != 0)
            return -1;
         *len = n;
         if (rsmb_unseal(c, len) != 0)
            goto bad;
         return 0;
      }
      dst  = rt->out + rt->offs[slot];
      tail = mlen - doff - dlen;
      if (     rsmb_recv_bytes(c, msg + head, doff - head) != 0
            || rsmb_recv_bytes(c, dst, dlen) != 0
            || rsmb_recv_bytes(c, msg + doff, tail) != 0)
         return -1;
      aes_gcm_stream_hash_ct(&gs, msg, doff);
      aes_gcm_stream_hash_ct(&gs, dst, dlen);
      aes_gcm_stream_hash_ct(&gs, msg + doff, tail);
      aes_gcm_stream_tag(&gs, tag);
      ok = crypto_memeq_ct(tag, th + 4, 16);
      if (ok)
      {
         aes_gcm_stream_crypt(&gs, 0, msg, plain, doff);
         aes_gcm_stream_crypt(&gs, doff, dst, dst, dlen);
         aes_gcm_stream_crypt(&gs, (uint64_t)doff + dlen,
               msg + doff, msg + doff, tail);
         memcpy(c->rx, plain, doff);
         memmove(c->rx + doff, msg + doff, tail);
      }
      crypto_memzero(&g, sizeof(g));
      crypto_memzero(&gs, sizeof(gs));
      crypto_memzero(plain, sizeof(plain));
   }
   else
   {
      /* CCM authenticates the plaintext, so the message is decrypted
       * in order as it arrives, the data in its place */
      struct aes_ctx        a;
      struct aes_ccm_stream cs;

      if (     aes_init(&a, c->dec_key, 16) != 0
            || aes_ccm_stream_init(&cs, &a, th + 20, 11, th + 20, 32,
               mlen, 16) != 0)
         goto bad;
      aes_ccm_stream_decrypt(&cs, msg, msg, head);
      if (head < mlen)
         slot = rsmb_route_find(rt, msg, mlen, &doff, &dlen);
      if (slot < 0)
      {
         if (rsmb_recv_bytes(c, msg + head, mlen - head) != 0)
            return -1;
         aes_ccm_stream_decrypt(&cs, msg + head, msg + head, mlen - head);
         doff = (uint32_t)mlen;
      }
      else
      {
         dst  = rt->out + rt->offs[slot];
         tail = mlen - doff - dlen;
         if (rsmb_recv_bytes(c, msg + head, doff - head) != 0)
            return -1;
         aes_ccm_stream_decrypt(&cs, msg + head, msg + head, doff - head);
         if (rsmb_recv_bytes(c, dst, dlen) != 0)
            return -1;
         aes_ccm_stream_decrypt(&cs, dst, dst, dlen);
         if (rsmb_recv_bytes(c, msg + doff, tail) != 0)
            return -1;
         aes_ccm_stream_decrypt(&cs, msg + doff, msg + doff, tail);
      }
      aes_ccm_stream_tag(&cs, tag);
      ok = crypto_memeq_ct(tag, th + 4, 16);
      crypto_memzero(&a, sizeof(a));
      if (ok)
         memmove(c->rx, msg, doff + tail);
      else if (dst)
         crypto_memzero(dst, dlen);
   }
   crypto_memzero(tag, sizeof(tag));
   if (!ok)
      goto bad;
   if (slot < 0)
   {
      *len = mlen;
      return 0;
   }
   rt->slot   = (unsigned)slot;
   rt->placed = dlen;
   *len       = doff + tail;
   return 0;

bad:
   rsmb_err(c, "unseal failed");
   return -1;
}

/* rsmb_recv_raw() for a fetch: one message, a placeable READ reply's
 * data received straight into its request's place, its signature
 * checked over the pieces (*checked set). Sealed messages come back
 * unsealed. */
static int rsmb_recv_routed(struct rsmb_ctx *c, size_t *len,
      struct rsmb_route *rt, int *checked)
{
   uint8_t  nb[8];
   size_t   n, head;
   uint32_t doff, dlen;
   int      slot;

   *checked = 0;
   rt->slot = rt->n;
   /* the length and the first octets of the message, which say
    * whether it is sealed: every frame is longer than these */
   if (rsmb_recv_bytes(c, nb, 8) != 0)
      return -1;
   n = ((size_t)nb[1] << 16) | ((size_t)nb[2] << 8) | nb[3];
   if (nb[0] != 0 || n < SMB2_HDR_SIZE || n > c->buf_size)
   {
      rsmb_err(c, "bad frame");
      return -1;
   }
   memcpy(c->rx, nb + 4, 4);
   if (c->rx[0] == 0xfd)
   {
      if (rsmb_recv_sealed(c, n, len, rt) != 0)
         return -1;
      *checked = rt->slot != rt->n;
      return 0;
   }

   head = n < RSMB_READ_HEAD ? n : RSMB_READ_HEAD;
   if (rsmb_recv_bytes(c, c->rx + 4, head - 4) != 0)
      return -1;
   if (head < n && (slot = rsmb_route_find(rt, c->rx, n, &doff, &dlen)) >= 0)
   {
      uint8_t *dst  = rt->out + rt->offs[slot];
      size_t   tail = n - doff - dlen;
      if (     rsmb_recv_bytes(c, c->rx + head, doff - head) != 0
            || rsmb_recv_bytes(c, dst, dlen) != 0
            || rsmb_recv_bytes(c, c->rx + doff, tail) != 0)
         return -1;
      if (c->signing && c->session_ready && !c->encrypt)
      {
         struct rsmb_seg seg[3];
         seg[0].p = c->rx;        seg[0].len = doff;
         seg[1].p = dst;          seg[1].len = dlen;
         seg[2].p = c->rx + doff; seg[2].len = tail;
         if (rsmb_verify_segs(c, c->rx, seg, tail ? 3 : 2) != 0)
         {
            rsmb_err(c, "bad signature");
            return -1;
         }
      }
      *checked   = 1;
      rt->slot   = (unsigned)slot;
      rt->placed = dlen;
      *len       = doff + tail;
      return 0;
   }
   if (rsmb_recv_bytes(c, c->rx + head, n - head) != 0)
      return -1;
   *len = n;
   return 0;
}

/* The next frame into c->rx, unsealed */
static int rsmb_recv_plain(struct rsmb_ctx *c, size_t *len)
{
   if (rsmb_recv_raw(c, len) != 0)
      return -1;
   if (c->rx[0] == 0xfd && (!c->encrypt || rsmb_unseal(c, len) != 0))
   {
      rsmb_err(c, "unseal failed");
      return -1;
   }
   return 0;
}

/* Receive the next real reply (interim STATUS_PENDING ones are
 * skipped) into @c->rx, unsealed and verified; its id in @mid, its
 * status in c->status, its credit grant added to the balance. With
 * @rt, a READ reply's data is received where @rt says instead. */
static int rsmb_recv_msg(struct rsmb_ctx *c, size_t *rlen, uint64_t *mid,
      struct rsmb_route *rt)
{
   int checked = 0;
   for (;;)
   {
      if (rt)
      {
         if (rsmb_recv_routed(c, rlen, rt, &checked) != 0)
            return -1;
      }
      else if (rsmb_recv_plain(c, rlen) != 0)
         return -1;
      if (*rlen < SMB2_HDR_SIZE || c->rx[0] != 0xfe)
      {
         rsmb_err(c, "bad response");
         return -1;
      }
      if (smb_get32(c->rx + 8) == 0x00000103 && (smb_get32(c->rx + 16) & 0x2))
         continue;
      break;
   }
   *mid      = smb_get64(c->rx + 24);
   c->status = smb_get32(c->rx + 8);
   c->credits += (int)smb_get16(c->rx + 14);
   if (c->signing && c->session_ready && !c->encrypt && !checked
         && rsmb_verify_sig(c, c->rx, *rlen) != 0)
   {
      rsmb_err(c, "bad signature");
      return -1;
   }
   return 0;
}

static int rsmb_call(struct rsmb_ctx *c, size_t body_len,
      uint8_t **body, size_t *body_len_out, int preauth)
{
   size_t   rlen;
   uint64_t mid, got;
   unsigned charge;

   if (rsmb_send_msg(c, body_len, preauth, &mid, &charge) != 0)
      return -1;
   do
   {
      if (rsmb_recv_msg(c, &rlen, &got, NULL) != 0)
         return -1;
   } while (got != mid);
   if (preauth && c->dialect == DIALECT_311
         && c->status == STATUS_MORE_PROCESSING_REQUIRED)
   {
      struct sha512_state s;
      sha512_stream_init(&s, 0);
      sha512_stream_update(&s, c->preauth, 64);
      sha512_stream_update(&s, c->rx, rlen);
      sha512_stream_final(&s, c->preauth);
   }
   *body         = c->rx + SMB2_HDR_SIZE;
   *body_len_out = rlen - SMB2_HDR_SIZE;
   return 0;
}

/* ---- chains ------------------------------------------------------- */

static const uint8_t RSMB_RELATED[16] = {
   0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
   0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };

/* One more request, whose body is the caller's to write where this says,
 * and its length to give in op->body before the next. */
static uint8_t *rsmb_chain_add_charge(struct rsmb_ctx *c, struct rsmb_chain *ch,
      unsigned cmd, unsigned fid_at, uint8_t *out, size_t cap, unsigned charge)
{
   struct rsmb_op *op = &ch->op[ch->n];
   uint8_t *base = c->tx + SMB2_TRANSFORM_HDR_SIZE;
   uint8_t *h;
   memset(op, 0, sizeof(*op));
   op->out    = out;
   op->cap    = cap;
   op->fid_at = fid_at;
   op->charge = charge;
   if (ch->n)
   {
      const struct rsmb_op *prev = op - 1;
      size_t end = prev->at + SMB2_HDR_SIZE + prev->body;
      op->mid    = prev->mid + prev->charge;
      op->at     = (end + 7) & ~(size_t)7;
      memset(base + end, 0, op->at - end);
      smb_put32(base + prev->at + 20, (uint32_t)(op->at - prev->at)); /* NextCommand */
   }
   h = base + op->at;
   /* the header as rsmb_begin() makes it, further on */
   memset(h, 0, SMB2_HDR_SIZE);
   h[0] = 0xfe; h[1] = 'S'; h[2] = 'M'; h[3] = 'B';
   smb_put16(h + 4, 64);
   smb_put16(h + 6, charge);
   smb_put16(h + 12, cmd);
   smb_put16(h + 14, 64);
   smb_put32(h + 16, ch->n ? SMB2_FLAGS_RELATED : 0);
   smb_put64(h + 24, c->message_id + op->mid);
   smb_put32(h + 32, 0xfeff);
   smb_put32(h + 36, c->tree_id);
   smb_put64(h + 40, c->session_id);
   ch->n++;
   return h + SMB2_HDR_SIZE;
}

static uint8_t *rsmb_chain_add(struct rsmb_ctx *c, struct rsmb_chain *ch,
      unsigned cmd, unsigned fid_at, uint8_t *out, size_t cap)
{
   return rsmb_chain_add_charge(c, ch, cmd, fid_at, out, cap, 1);
}

static void rsmb_op_reply(struct rsmb_op *op, uint32_t status,
      const uint8_t *body, size_t len)
{
   op->status   = status;
   op->view     = body;
   op->view_len = len;
   op->len    = len < op->cap ? len : op->cap;
   if (op->len)
      memcpy(op->out, body, op->len);
}

/* The replies to the @n requests from id @first on: in one frame or in
 * several, each with a signature of its own. */
static int rsmb_chain_recv(struct rsmb_ctx *c, struct rsmb_chain *ch,
      uint64_t first)
{
   unsigned got = 0;
   while (got != (1u << ch->n) - 1)
   {
      size_t   left;
      uint8_t *p = c->rx;
      unsigned i;
      if (rsmb_recv_plain(c, &left) != 0)
         return -1;
      for (i = 0; i < ch->n; i++)
         ch->op[i].view = NULL;
      for (;;)
      {
         size_t   next, len;
         uint32_t status;
         uint64_t mid;
         if (left < SMB2_HDR_SIZE || p[0] != 0xfe)
            break;
         next = smb_get32(p + 20);
         if (next && (next < SMB2_HDR_SIZE || (next & 7) || next > left))
            break;
         len    = next ? next : left;
         status = smb_get32(p + 8);
         mid    = smb_get64(p + 24) - first;
         /* not the interim one that says to wait */
         if (status != 0x00000103 || !(smb_get32(p + 16) & 0x2))
         {
            if (c->signing && c->session_ready && !c->encrypt
                  && rsmb_verify_sig(c, p, len) != 0)
            {
               rsmb_err(c, "bad signature");
               return -1;
            }
            c->credits += (int)smb_get16(p + 14);
            for (i = 0; i < ch->n; i++)
               if (mid == ch->op[i].mid && !(got & (1u << i)))
               {
                  got |= 1u << i;
                  rsmb_op_reply(&ch->op[i], status, p + SMB2_HDR_SIZE,
                        len - SMB2_HDR_SIZE);
               }
         }
         left -= len;
         if (!next)
            break;
         p    += len;
      }
      if (left)
      {
         rsmb_err(c, "bad response");
         return -1;
      }
   }
   return 0;
}

/* The requests of @ch one at a time: for a server that has not granted
 * the credits for all, or does not take a chain. */
static int rsmb_chain_apart(struct rsmb_ctx *c, struct rsmb_chain *ch)
{
   uint8_t *base = c->tx + SMB2_TRANSFORM_HDR_SIZE;
   uint8_t  fid[16];
   unsigned i;
   if (ch->op[0].fid_at)
      memcpy(fid, base + SMB2_HDR_SIZE + ch->op[0].fid_at, 16);
   for (i = 0; i < ch->n; i++)
   {
      struct rsmb_op *op = &ch->op[i];
      uint8_t        *r;
      size_t          rlen;
      op->view  = NULL;
      c->charge = op->charge;
      /* down to where a message is sent from, over ones that are gone */
      memmove(base, base + op->at, SMB2_HDR_SIZE + op->body);
      smb_put32(base + 16, 0);
      smb_put32(base + 20, 0);
      smb_put64(base + 24, c->message_id);
      if (i)
         memcpy(base + SMB2_HDR_SIZE + op->fid_at, fid, 16);
      if (rsmb_call(c, op->body, &r, &rlen, 0) != 0)
         return -1;
      rsmb_op_reply(op, c->status, r, rlen);
      if (!i && !op->fid_at)
      {
         if (c->status != STATUS_SUCCESS || rlen < 88)
         {
            /* no file for the others */
            for (i = 1; i < ch->n; i++)
               ch->op[i].status = c->status;
            return 0;
         }
         memcpy(fid, r + 64, 16);
      }
   }
   return 0;
}

static int rsmb_close_fid(struct rsmb_ctx *c, const uint8_t *fid);

/* Sends @ch and has each request's status and reply in it. 0, or -1 when
 * there was no answer, or 1 when this server does not take chains: it is
 * to be built again, and will go in pieces. A CREATE's reply is wanted
 * whole, for the file to be closed whatever happens to the others. */
static int rsmb_chain_run(struct rsmb_ctx *c, struct rsmb_chain *ch)
{
   uint8_t       *base  = c->tx + SMB2_TRANSFORM_HDR_SIZE;
   struct rsmb_op *first = &ch->op[0];
   struct rsmb_op *last  = &ch->op[ch->n - 1];
   size_t   total  = last->at + SMB2_HDR_SIZE + last->body;
   uint64_t mid    = c->message_id;
   int      closes = smb_get16(base + last->at + 12) == SMB2_CLOSE;
   int      sent;
   unsigned i, failed = 0;
   unsigned charge    = last->mid + last->charge;

   if (c->chains < 0 || c->credits < (int)charge)
      return rsmb_chain_apart(c, ch);

   if (c->signing && c->session_ready && !c->encrypt)
      for (i = 0; i < ch->n; i++)
         rsmb_sign(c, base + ch->op[i].at,
               (i + 1 < ch->n ? ch->op[i + 1].at : total) - ch->op[i].at);
   c->message_id += charge;
   c->credits    -= (int)charge;
   if (!c->encrypt)
      sent = rsmb_send_raw(c, base, total);
   else if (rsmb_seal(c, c->tx, total) != 0)
   {
      rsmb_err(c, "seal failed");
      return -1;
   }
   else
      sent = rsmb_send_raw(c, c->tx, SMB2_TRANSFORM_HDR_SIZE + total);
   if (sent != 0 || rsmb_chain_recv(c, ch, mid) != 0)
      return -1;

   if (first->fid_at || first->status != STATUS_SUCCESS || first->len < 88)
      return 0;
   for (i = 1; i < ch->n; i++)
      failed += ch->op[i].status != STATUS_SUCCESS;
   if (!failed)
      c->chains = 1;
   else if (!c->chains && failed == ch->n - 1)
   {
      /* It opened the file and did nothing with it, as nothing says that
       * it can: on its own it may */
      c->chains = -1;
      if (rsmb_close_fid(c, first->out + 64) != 0)
         return -1;
      if (ch->n > 2 || !closes)
         return 1;
      last->status = STATUS_SUCCESS;
   }
   else if (closes && last->status != STATUS_SUCCESS)
      last->status = rsmb_close_fid(c, first->out + 64) == 0
         ? STATUS_SUCCESS : c->status;
   return 0;
}

/* ---- negotiate ---------------------------------------------------- */

static int rsmb_negotiate(struct rsmb_ctx *c)
{
   uint8_t *b = rsmb_begin(c, SMB2_NEGOTIATE);
   uint8_t *r;
   size_t   rlen, off;
   static const unsigned dialects[] = { DIALECT_202, DIALECT_210, DIALECT_300, DIALECT_302, DIALECT_311 };
   unsigned i;

   memset(b, 0, 36);
   smb_put16(b, 36);
   smb_put16(b + 2, 5);                        /* DialectCount */
   smb_put16(b + 4, 1);                        /* SecurityMode: signing enabled */
   smb_put32(b + 8, 0x44);                     /* LARGE_MTU | ENCRYPTION */
   crypto_random_bytes(b + 12, 16);        /* ClientGuid */
   for (i = 0; i < 5; i++)
      smb_put16(b + 36 + 2 * i, dialects[i]);
   off = 36 + 10;
   /* 3.1.1 contexts, 8-byte aligned from the header start */
   while ((SMB2_HDR_SIZE + off) & 7)
      b[off++] = 0;
   smb_put32(b + 28, (uint32_t)(SMB2_HDR_SIZE + off));   /* NegotiateContextOffset */
   smb_put16(b + 32, 3);                                 /* NegotiateContextCount */
   /* PREAUTH_INTEGRITY_CAPABILITIES */
   smb_put16(b + off, 1); smb_put16(b + off + 2, 38); smb_put32(b + off + 4, 0);
   smb_put16(b + off + 8, 1); smb_put16(b + off + 10, 32); smb_put16(b + off + 12, 1);
   crypto_random_bytes(b + off + 14, 32);
   off += 8 + 38;
   while ((SMB2_HDR_SIZE + off) & 7)
      b[off++] = 0;
   /* ENCRYPTION_CAPABILITIES: GCM preferred, CCM */
   smb_put16(b + off, 2); smb_put16(b + off + 2, 6); smb_put32(b + off + 4, 0);
   smb_put16(b + off + 8, 2); smb_put16(b + off + 10, CIPHER_AES128_GCM); smb_put16(b + off + 12, CIPHER_AES128_CCM);
   off += 8 + 6;
   while ((SMB2_HDR_SIZE + off) & 7)
      b[off++] = 0;
   /* SIGNING_CAPABILITIES: GMAC preferred - it runs on the GCM code,
    * blocks in parallel, where CMAC chains every block on the last */
   smb_put16(b + off, 8); smb_put16(b + off + 2, 6); smb_put32(b + off + 4, 0);
   smb_put16(b + off + 8, 2); smb_put16(b + off + 10, SIGN_AES_GMAC); smb_put16(b + off + 12, SIGN_AES_CMAC);
   off += 8 + 6;

   memset(c->preauth, 0, 64);
   c->dialect = DIALECT_311;   /* so the chain is fed; corrected below */
   if (rsmb_call(c, off, &r, &rlen, 1) != 0)
      return -1;
   if (c->status != STATUS_SUCCESS || rlen < 65)
   {
      rsmb_err(c, "negotiate refused");
      return -1;
   }
   c->dialect   = smb_get16(r + 4);
   c->max_read  = smb_get32(r + 32);
   if (!c->readahead_set)
      c->readahead = SMB2_LARGE_IO;
   c->max_write = smb_get32(r + 36);
   c->max_transact = smb_get32(r + 28);
   {
      uint32_t cap = c->dialect == DIALECT_202
            || !(smb_get32(r + 24) & 4) ? SMB2_MAX_IO : 256 * 1024;
      if (!c->max_transact)
      {
         rsmb_err(c, "invalid transaction limit");
         return -1;
      }
      if (c->max_transact > cap)
         c->max_transact = cap;
   }
   /* Large I/O needs multi-credit requests, which 2.0.2 does not have. */
   {
      uint32_t cap = c->dialect == DIALECT_202 ? SMB2_MAX_IO : SMB2_LARGE_IO;
      if (c->max_read > cap)  c->max_read  = cap;
      if (c->max_write > cap) c->max_write = cap;
      if (c->max_read < SMB2_MAX_IO)  c->max_read  = SMB2_MAX_IO;
      if (c->max_write < SMB2_MAX_IO) c->max_write = SMB2_MAX_IO;
      c->io_size = c->max_read > c->max_write ? c->max_read : c->max_write;
   }
   c->signing   = 1;
   c->cipher    = 0;
   c->sign_alg  = SIGN_AES_CMAC;
   if (c->dialect == DIALECT_300 || c->dialect == DIALECT_302)
      c->cipher = CIPHER_AES128_CCM;
   if (c->dialect == DIALECT_311)
   {
      /* preauth: the response is chained too (status was SUCCESS so
       * rsmb_call did not do it) */
      struct sha512_state s;
      unsigned n = smb_get16(r + 6);
      size_t   coff = smb_get32(r + 60);
      sha512_stream_init(&s, 0);
      sha512_stream_update(&s, c->preauth, 64);
      sha512_stream_update(&s, c->rx, rlen + SMB2_HDR_SIZE);
      sha512_stream_final(&s, c->preauth);
      for (i = 0; i < n && coff + 8 <= rlen + SMB2_HDR_SIZE; i++)
      {
         const uint8_t *ctx = c->rx + coff;
         unsigned type = smb_get16(ctx), dlen = smb_get16(ctx + 2);
         if (type == 2 && dlen >= 4)
            c->cipher = smb_get16(ctx + 10);
         else if (type == 8 && dlen >= 4
               && (smb_get16(ctx + 10) == SIGN_AES_GMAC
                  || smb_get16(ctx + 10) == SIGN_AES_CMAC))
            c->sign_alg = smb_get16(ctx + 10);
         coff += 8 + dlen;
         while (coff & 7)
            coff++;
      }
   }
   if (c->dialect != DIALECT_202 && c->dialect != DIALECT_210
         && c->dialect != DIALECT_300 && c->dialect != DIALECT_302
         && c->dialect != DIALECT_311)
   {
      rsmb_err(c, "unsupported dialect");
      return -1;
   }
   c->io_size = c->max_read > c->max_write ? c->max_read : c->max_write;
   /* The reply in c->rx is done with: grow the buffers to the
    * negotiated size (r pointed into the old one). */
   if (c->io_size > SMB2_MAX_IO)
   {
      /* grow the buffers to the negotiated size */
      size_t   need = SMB2_BUF_SIZE(c->io_size);
      uint8_t *nrx  = (uint8_t*)realloc(c->rx, need);
      uint8_t *ntx  = (uint8_t*)realloc(c->tx - 4, need + 4);
      if (nrx)
         c->rx = nrx;
      if (ntx)
         c->tx = ntx + 4;
      if (!nrx || !ntx)
      {
         /* stay at one credit per message */
         c->max_read = c->max_write = c->io_size = SMB2_MAX_IO;
      }
      else
         c->buf_size = need;
   }
   return 0;
}

/* ---- SPNEGO + NTLMSSP --------------------------------------------- */

static const uint8_t oid_spnego[] = {0x06,0x06,0x2b,0x06,0x01,0x05,0x05,0x02};
static const uint8_t oid_ntlmssp[] = {0x06,0x0a,0x2b,0x06,0x01,0x04,0x01,0x82,0x37,0x02,0x02,0x0a};
static const uint8_t oid_krb5[]    = {0x06,0x09,0x2a,0x86,0x48,0x86,0xf7,0x12,0x01,0x02,0x02};

/* DER length: short form or 0x82 nn nn (nothing here exceeds 64K). */
static size_t der_len(uint8_t *p, size_t n)
{
   if (n < 0x80) { p[0] = (uint8_t)n; return 1; }
   if (n < 0x100) { p[0] = 0x81; p[1] = (uint8_t)n; return 2; }
   p[0] = 0x82; p[1] = (uint8_t)(n >> 8); p[2] = (uint8_t)n; return 3;
}

/* NegTokenInit: [APPLICATION 0] { OID spnego, [0] { SEQ { [0] mechTypes
 * { OID mech }, [2] mechToken OCTET STRING } } }; @mech is ntlmssp or
 * krb5 (the token being NTLMSSP NEGOTIATE or the RFC 4121 AP-REQ). */
static size_t spnego_init_mech(uint8_t *out, const uint8_t *mech, size_t mech_len,
      const uint8_t *tok, size_t tok_len)
{
   uint8_t  tmp[16];
   size_t   mech_types = 2 + mech_len;                     /* 30 len OID */
   size_t   a0 = 2 + mech_types;                           /* a0 len SEQ */
   size_t   octet = 1 + der_len(tmp, tok_len) + tok_len;   /* 04 len tok */
   size_t   a2 = 1 + der_len(tmp, octet) + octet;
   size_t   seq = a0 + a2;
   size_t   inner = 1 + der_len(tmp, seq) + seq;           /* 30 len ... */
   size_t   ctx0 = 1 + der_len(tmp, inner) + inner;        /* a0 len 30 */
   size_t   app = sizeof(oid_spnego) + ctx0;
   uint8_t *p = out;

   *p++ = 0x60; p += der_len(p, app);
   memcpy(p, oid_spnego, sizeof(oid_spnego)); p += sizeof(oid_spnego);
   *p++ = 0xa0; p += der_len(p, inner);
   *p++ = 0x30; p += der_len(p, seq);
   *p++ = 0xa0; *p++ = (uint8_t)mech_types;
   *p++ = 0x30; *p++ = (uint8_t)mech_len;
   memcpy(p, mech, mech_len); p += mech_len;
   *p++ = 0xa2; p += der_len(p, octet);
   *p++ = 0x04; p += der_len(p, tok_len);
   memcpy(p, tok, tok_len); p += tok_len;
   return (size_t)(p - out);
}

static size_t spnego_init(uint8_t *out, const uint8_t *tok, size_t tok_len)
{
   return spnego_init_mech(out, oid_ntlmssp, sizeof(oid_ntlmssp), tok, tok_len);
}

/* The Kerberos reply inside a NegTokenResp: the responseToken is the
 * RFC 4121 AP-REP token, 0x60 len { OID krb5, 02 00, ... }; find it by
 * its OID and TOK_ID. */
static const uint8_t *spnego_find_krb5_rep(const uint8_t *blob, size_t len, size_t *tok_len)
{
   size_t i;
   for (i = 0; i + 4 + sizeof(oid_krb5) + 2 <= len; i++)
   {
      size_t h, n;
      if (blob[i] != 0x60)
         continue;
      n = blob[i + 1];
      if (n & 0x80)
      {
         unsigned k = n & 0x7f, j;
         if (k > 2 || i + 2 + k > len)
            continue;
         n = 0;
         for (j = 0; j < k; j++)
            n = (n << 8) | blob[i + 2 + j];
         h = 2 + k;
      }
      else
         h = 2;
      if (i + h + n > len || n < sizeof(oid_krb5) + 2)
         continue;
      if (memcmp(blob + i + h, oid_krb5, sizeof(oid_krb5)) != 0
            || blob[i + h + sizeof(oid_krb5)] != 0x02 || blob[i + h + sizeof(oid_krb5) + 1] != 0x00)
         continue;
      *tok_len = h + n;
      return blob + i;
   }
   return NULL;
}

/* Signing and sealing keys from the 16-octet session key, per dialect. */
static void rsmb_derive_session_keys(struct rsmb_ctx *c)
{
   if (c->dialect == DIALECT_311)
   {
      kbkdf_hmac_sha256(c->session_key, 16, (const uint8_t*)"SMBSigningKey", 14, c->preauth, 64, c->signing_key, 16);
      if (c->sign_alg == SIGN_AES_GMAC)
         aes_gcm_init(&c->sign_gcm, c->signing_key, 16);
      kbkdf_hmac_sha256(c->session_key, 16, (const uint8_t*)"SMBC2SCipherKey", 16, c->preauth, 64, c->enc_key, 16);
      kbkdf_hmac_sha256(c->session_key, 16, (const uint8_t*)"SMBS2CCipherKey", 16, c->preauth, 64, c->dec_key, 16);
   }
   else if (c->dialect >= DIALECT_300)
   {
      kbkdf_hmac_sha256(c->session_key, 16, (const uint8_t*)"SMB2AESCMAC", 12, (const uint8_t*)"SmbSign", 8, c->signing_key, 16);
      kbkdf_hmac_sha256(c->session_key, 16, (const uint8_t*)"SMB2AESCCM", 11, (const uint8_t*)"ServerIn ", 10, c->enc_key, 16);
      kbkdf_hmac_sha256(c->session_key, 16, (const uint8_t*)"SMB2AESCCM", 11, (const uint8_t*)"ServerOut", 10, c->dec_key, 16);
   }
   else
      memcpy(c->signing_key, c->session_key, 16);
}

/* One SESSION_SETUP with a Kerberos ticket. Returns 0 with the session
 * key set, 1 when Kerberos could not be used (the caller falls back to
 * NTLMSSP), -1 on a transport failure. */
static int rsmb_session_setup_krb5(struct rsmb_ctx *c)
{
   struct krb5_ctx *k;
   uint8_t *b, *r, *tok;
   size_t   rlen, blen, tok_len = 0;
   char     service[300];
   uint8_t  key[32];
   size_t   key_len;
   int      rc = 1;

   if (!(k = krb5_new()))
      return 1;
   if (!(tok = (uint8_t*)malloc(4096)))
   {
      krb5_free(k);
      return 1;
   }
   krb5_set_kdc(k, c->krb_realm, c->krb_kdc[0] ? c->krb_kdc : c->server, c->krb_port);
   krb5_set_timeout(k, c->timeout);
   strlcpy(service, "cifs/", sizeof(service));
   strlcat(service, c->server, sizeof(service));
   if (krb5_get_tgt(k, c->user ? c->user : "", c->password ? c->password : "") != 0
         || krb5_get_service_ticket(k, service) != 0
         || krb5_gss_init_token(k, tok, 4096, &tok_len) != 0)
   {
      rsmb_err(c, krb5_get_error(k));
      goto out;
   }

   b = rsmb_begin(c, SMB2_SESSION_SETUP);
   memset(b, 0, 24);
   smb_put16(b, 25);
   b[3] = 1;
   smb_put16(b + 12, SMB2_HDR_SIZE + 24);
   smb_put64(b + 16, c->previous);
   blen = spnego_init_mech(b + 24, oid_krb5, sizeof(oid_krb5), tok, tok_len);
   smb_put16(b + 14, (unsigned)blen);
   if (rsmb_call(c, 24 + blen, &r, &rlen, 1) != 0)
   {
      rc = -1;
      goto out;
   }
   if (c->status != STATUS_SUCCESS || rlen < 8)
   {
      rsmb_err(c, c->status == STATUS_LOGON_FAILURE ? "Kerberos logon refused" : "Kerberos session setup failed");
      goto out;
   }
   c->session_id = smb_get64(c->rx + 40);
   {
      size_t boff = smb_get16(r + 4), bl = smb_get16(r + 6);
      const uint8_t *rep;
      size_t rep_len;
      if (boff < SMB2_HDR_SIZE || boff + bl > rlen + SMB2_HDR_SIZE
            || !(rep = spnego_find_krb5_rep(c->rx + boff, bl, &rep_len))
            || krb5_gss_accept_token(k, rep, rep_len) != 0
            || krb5_gss_session_key(k, key, &key_len) != 0)
      {
         rsmb_err(c, "server did not prove itself (no valid AP-REP)");
         goto out;
      }
   }
   /* MS-SMB2 3.2.5.3.1: the first 16 octets of the GSS key */
   memcpy(c->session_key, key, 16);
   crypto_memzero(key, sizeof(key));
   c->krb_used = 1;
   rc = 0;
out:
   crypto_memzero(tok, 4096);
   free(tok);
   krb5_free(k);
   return rc;
}

/* NegTokenResp: [1] { SEQ { [2] responseToken OCTET STRING } } */
static size_t spnego_resp(uint8_t *out, const uint8_t *tok, size_t tok_len)
{
   uint8_t  tmp[16];
   size_t   octet = 1 + der_len(tmp, tok_len) + tok_len;
   size_t   a2 = 1 + der_len(tmp, octet) + octet;
   size_t   seq = 1 + der_len(tmp, a2) + a2;
   uint8_t *p = out;
   *p++ = 0xa1; p += der_len(p, seq);
   *p++ = 0x30; p += der_len(p, a2);
   *p++ = 0xa2; p += der_len(p, octet);
   *p++ = 0x04; p += der_len(p, tok_len);
   memcpy(p, tok, tok_len); p += tok_len;
   return (size_t)(p - out);
}

/* Finds the NTLMSSP token inside whatever SPNEGO wrapping the server
 * used, by its signature; the token runs to the end of the blob's
 * enclosing OCTET STRING, which is the end of the blob in practice. */
static const uint8_t *spnego_find_ntlm(const uint8_t *blob, size_t len, size_t *tok_len)
{
   size_t i;
   for (i = 0; i + 8 <= len; i++)
      if (memcmp(blob + i, "NTLMSSP", 8) == 0)
      {
         *tok_len = len - i;
         return blob + i;
      }
   return NULL;
}

static int rsmb_session_setup_ntlm(struct rsmb_ctx *c);

/* Kerberos first when a realm is configured; a KDC that cannot be
 * reached or a refused ticket falls through to NTLMSSP, and if that
 * fails too the error names both reasons. */
static int rsmb_session_setup(struct rsmb_ctx *c)
{
   char krb_err[128];
   int  kr, nr;

   if (!c->krb_realm[0])
      return rsmb_session_setup_ntlm(c);
   kr = rsmb_session_setup_krb5(c);
   if (kr == 0)
   {
      rsmb_derive_session_keys(c);
      c->session_ready = 1;
      return 0;
   }
   if (kr < 0)
      return -1;
   strlcpy(krb_err, c->error, sizeof(krb_err));
   c->session_id = 0;
   nr = rsmb_session_setup_ntlm(c);
   if (nr != 0)
   {
      char both[128];
      strlcpy(both, "Kerberos: ", sizeof(both));
      strlcat(both, krb_err, sizeof(both));
      strlcat(both, "; NTLMSSP: ", sizeof(both));
      strlcat(both, c->error, sizeof(both));
      strlcpy(c->error, both, sizeof(c->error));
   }
   return nr;
}

static int rsmb_session_setup_ntlm(struct rsmb_ctx *c)
{
   uint8_t *b, *r;
   size_t   rlen, blen;
   uint8_t  neg[40];
   uint8_t *chal = NULL;
   size_t   chal_len = 0;
   uint8_t  server_chal[8];
   uint32_t chal_flags;
   const uint8_t *tinfo = NULL;
   size_t   tinfo_len = 0;
   uint8_t  ntowf[16];
   uint8_t  ntproof[16];
   uint8_t  session_base[16];
   uint8_t  client_chal[8];
   uint8_t *auth, *blob, *nt_resp;
   size_t   auth_len, nt_len, user_len, dom_len, blob_len;
   uint8_t  mic[16];
   uint64_t ft;
   int      ret = -1;

   /* --- NEGOTIATE_MESSAGE --- */
   memset(neg, 0, sizeof(neg));
   memcpy(neg, "NTLMSSP", 8);
   smb_put32(neg + 8, 1);
   /* No NTLMSSP_NEGOTIATE_SIGN: SMB2 signs with the session key
    * itself, and asking NTLMSSP for integrity makes SPNEGO demand a
    * third leg carrying a mechListMIC (NTLMSSP signatures, RC4). */
   smb_put32(neg + 12, NTLMSSP_NEGOTIATE_UNICODE | NTLMSSP_REQUEST_TARGET
         | NTLMSSP_NEGOTIATE_NTLM | NTLMSSP_NEGOTIATE_ALWAYS_SIGN | NTLMSSP_NEGOTIATE_EXT_SESSSEC
         | NTLMSSP_NEGOTIATE_128 | NTLMSSP_NEGOTIATE_56);
   smb_put32(neg + 20, 40); smb_put32(neg + 28, 40);   /* empty domain / workstation at offset 40 */

   b = rsmb_begin(c, SMB2_SESSION_SETUP);
   memset(b, 0, 24);
   smb_put16(b, 25);
   b[3] = 1;                                   /* SecurityMode: signing enabled */
   smb_put16(b + 12, SMB2_HDR_SIZE + 24);
   smb_put64(b + 16, c->previous);
   blen = spnego_init(b + 24, neg, 32);
   smb_put16(b + 14, (unsigned)blen);
   if (rsmb_call(c, 24 + blen, &r, &rlen, 1) != 0)
      return -1;
   if (c->status != STATUS_MORE_PROCESSING_REQUIRED || rlen < 8)
   {
      rsmb_err(c, "session setup refused");
      return -1;
   }
   c->session_id = smb_get64(c->rx + 40);
   {
      size_t boff = smb_get16(r + 4), bl = smb_get16(r + 6);
      if (boff < SMB2_HDR_SIZE || boff + bl > rlen + SMB2_HDR_SIZE)
      {
         rsmb_err(c, "bad challenge");
         return -1;
      }
      chal = (uint8_t*)spnego_find_ntlm(c->rx + boff, bl, &chal_len);
   }
   if (!chal || chal_len < 56 || smb_get32(chal + 8) != 2)
   {
      rsmb_err(c, "bad challenge");
      return -1;
   }
   /* --- CHALLENGE_MESSAGE --- */
   memcpy(server_chal, chal + 24, 8);
   chal_flags = smb_get32(chal + 20);
   if (chal_flags & NTLMSSP_NEGOTIATE_TARGET_INFO)
   {
      tinfo_len = smb_get16(chal + 40);
      {
         size_t toff = smb_get32(chal + 44);
         if (!rsmb_span_ok(toff, tinfo_len, chal_len))
         {
            rsmb_err(c, "bad challenge");
            return -1;
         }
         tinfo = chal + toff;
      }
   }
   /* keep a copy: the AUTHENTICATE build reuses c->tx */
   {
      uint8_t *keep = (uint8_t*)malloc(chal_len + tinfo_len + 1);
      if (!keep)
         return -1;
      memcpy(keep, chal, chal_len);
      chal = keep;
   }
   /* tinfo pointed into c->rx; point it at the copy */
   if (tinfo_len)
      tinfo = chal + smb_get32(chal + 44);

   /* --- AUTHENTICATE_MESSAGE --- */
   if (ntlm_ntowf_v2(c->password ? c->password : "", c->user ? c->user : "",
            c->domain ? c->domain : "", ntowf) != 0)
   {
      free(chal);
      rsmb_err(c, "bad credentials");
      return -1;
   }
   crypto_random_bytes(client_chal, 8);
   ft = ((uint64_t)time(NULL) + (uint64_t)11644473600u) * 10000000u;

   /* NTLMv2 blob: 01 01 00000000 time(8) clientchal(8) 00000000 targetinfo [+ AV_FLAGS MIC] 00000000 */
   {
      size_t bl = 28 + tinfo_len + 8 + 4;   /* + MsvAvFlags(4+4) before EOL, + trailing 4 */
      auth = (uint8_t*)malloc(88 + 24 + 16 + bl + 1024);
      if (!auth)
      {
         free(chal);
         return -1;
      }
      blob = auth + 88 + 24 + 16;  /* NT response goes right after LM (24) and NTProof (16) */
      memset(blob, 0, bl);
      blob[0] = 1; blob[1] = 1;
      smb_put64(blob + 8, ft);
      memcpy(blob + 16, client_chal, 8);
      /* target info with MsvAvFlags (0x0002 = MIC present) inserted before MsvAvEOL */
      if (tinfo_len >= 4)
      {
         memcpy(blob + 28, tinfo, tinfo_len - 4);        /* all but EOL */
         smb_put16(blob + 28 + tinfo_len - 4, 6);              /* MsvAvFlags */
         smb_put16(blob + 28 + tinfo_len - 2, 4);
         smb_put32(blob + 28 + tinfo_len, 0x2);
         smb_put32(blob + 28 + tinfo_len + 4, 0);              /* MsvAvEOL */
         blob_len = 28 + tinfo_len + 8 + 4;
      }
      else
      {
         smb_put32(blob + 28, 0);
         blob_len = 28 + 4 + 4;
      }
      /* NTProofStr = HMAC-MD5(ntowf, serverchal || blob) */
      {
         uint8_t *tmp = (uint8_t*)malloc(8 + blob_len);
         if (!tmp)
         {
            free(auth); free(chal);
            return -1;
         }
         memcpy(tmp, server_chal, 8);
         memcpy(tmp + 8, blob, blob_len);
         hmac_md5(ntowf, 16, tmp, 8 + blob_len, ntproof);
         free(tmp);
      }
      hmac_md5(ntowf, 16, ntproof, 16, session_base);
      memcpy(c->session_key, session_base, 16);
   }

   /* message layout: header 88 (with MIC), LM 24 zeros, NT = proof+blob, domain, user, workstation */
   nt_resp = auth + 88 + 24;
   memcpy(nt_resp, ntproof, 16);
   nt_len = 16 + blob_len;
   {
      uint8_t *p = auth + 88 + 24 + nt_len;
      size_t  off = 88 + 24 + nt_len;
      dom_len  = rsmb_utf16(c->domain, p, 512, 0);  p += dom_len;  off += dom_len;
      user_len = rsmb_utf16(c->user, p, 512, 0);    p += user_len; off += user_len;
      auth_len = off;

      memset(auth, 0, 88);
      memcpy(auth, "NTLMSSP", 8);
      smb_put32(auth + 8, 3);
      smb_put16(auth + 12, 24); smb_put16(auth + 14, 24); smb_put32(auth + 16, 88);            /* LM */
      smb_put16(auth + 20, (unsigned)nt_len); smb_put16(auth + 22, (unsigned)nt_len); smb_put32(auth + 24, 88 + 24);
      smb_put16(auth + 28, (unsigned)dom_len); smb_put16(auth + 30, (unsigned)dom_len); smb_put32(auth + 32, (uint32_t)(88 + 24 + nt_len));
      smb_put16(auth + 36, (unsigned)user_len); smb_put16(auth + 38, (unsigned)user_len); smb_put32(auth + 40, (uint32_t)(88 + 24 + nt_len + dom_len));
      smb_put16(auth + 44, 0); smb_put16(auth + 46, 0); smb_put32(auth + 48, (uint32_t)auth_len);   /* workstation */
      smb_put16(auth + 52, 0); smb_put16(auth + 54, 0); smb_put32(auth + 56, (uint32_t)auth_len);   /* session key */
      smb_put32(auth + 60, (chal_flags & ~(uint32_t)0x40000000) | NTLMSSP_NEGOTIATE_UNICODE);
      memset(auth + 88, 0, 24);   /* LM response: zeros */
      /* MIC over NEGOTIATE || CHALLENGE || AUTHENTICATE(MIC = 0) */
      {
         uint8_t *tmp = (uint8_t*)malloc(32 + chal_len + auth_len);
         if (!tmp)
         {
            free(auth); free(chal);
            return -1;
         }
         memcpy(tmp, neg, 32);
         memcpy(tmp + 32, chal, chal_len);
         memcpy(tmp + 32 + chal_len, auth, auth_len);
         hmac_md5(c->session_key, 16, tmp, 32 + chal_len + auth_len, mic);
         free(tmp);
         memcpy(auth + 72, mic, 16);
      }
   }

   b = rsmb_begin(c, SMB2_SESSION_SETUP);
   memset(b, 0, 24);
   smb_put16(b, 25);
   b[3] = 1;
   smb_put16(b + 12, SMB2_HDR_SIZE + 24);
   smb_put64(b + 16, c->previous);
   blen = spnego_resp(b + 24, auth, auth_len);
   smb_put16(b + 14, (unsigned)blen);
   free(auth);
   free(chal);
   crypto_memzero(ntowf, sizeof(ntowf));

   if (rsmb_call(c, 24 + blen, &r, &rlen, 1) != 0)
      goto done;
   if (c->status == STATUS_LOGON_FAILURE)
   {
      rsmb_err(c, "logon failure");
      goto done;
   }
   if (c->status != STATUS_SUCCESS || rlen < 8)
   {
      rsmb_err(c, "session setup failed");
      goto done;
   }

   rsmb_derive_session_keys(c);
   c->session_ready = 1;

   /* SessionFlags. A guest (0x0001) or anonymous/null (0x0002) session
    * is not signed even when the server requires signing, so signing
    * is turned off for it and the final response is not checked - the
    * server returns SUCCESS on it unsigned, which would otherwise read
    * as a bad signature (MS-SMB2 3.2.5.3.1). */
   if (smb_get16(r + 2) & 0x3)
      c->signing = 0;
   if ((smb_get16(r + 2) & 0x4) && c->cipher)
      c->encrypt = 1;

   /* the final response is signed with the new key: check it now */
   if (c->signing && rsmb_verify_sig(c, c->rx, rlen + SMB2_HDR_SIZE) != 0)
   {
      rsmb_err(c, "bad signature");
      goto done;
   }
   ret = 0;
done:
   crypto_memzero(session_base, sizeof(session_base));
   return ret;
}

/* ---- tree connect ------------------------------------------------- */

/* \\server\share in UTF-16LE at @out: its octets, or 0 when it does not
 * go whole, as what is left of it can name another share */
static size_t rsmb_put_unc(struct rsmb_ctx *c, const char *share, uint8_t *out)
{
   char path[512];

   strlcpy(path, "\\\\", sizeof(path));
   strlcat(path, c->server, sizeof(path));
   strlcat(path, "\\", sizeof(path));
   if (strlcat(path, share, sizeof(path)) >= sizeof(path))
   {
      rsmb_err(c, "name too long");
      c->status = 0;
      return 0;
   }
   if (!rsmb_name_fits(c, path))
      return 0;
   return rsmb_utf16(path, out, 1024, 0);
}

static int rsmb_tree_connect(struct rsmb_ctx *c, const char *share)
{
   uint8_t *b = rsmb_begin(c, SMB2_TREE_CONNECT);
   uint8_t *r;
   size_t   rlen, plen;

   memset(b, 0, 8);
   smb_put16(b, 9);
   smb_put16(b + 4, SMB2_HDR_SIZE + 8);
   if (!(plen = rsmb_put_unc(c, share, b + 8)))
      return -1;
   smb_put16(b + 6, (unsigned)plen);
   if (rsmb_call(c, 8 + plen, &r, &rlen, 0) != 0)
      return -1;
   if (c->status != STATUS_SUCCESS || rlen < 16)
   {
      rsmb_err(c, "tree connect refused");
      return -1;
   }
   c->tree_id = smb_get32(c->rx + 36);
   if ((smb_get32(r + 4) & 0x8000) && c->cipher)   /* SMB2_SHAREFLAG_ENCRYPT_DATA */
      c->encrypt = 1;
   return 0;
}

/* ---- public: context and connection ------------------------------- */

struct rsmb_ctx *rsmb_new(void)
{
   struct rsmb_ctx *c = (struct rsmb_ctx*)calloc(1, sizeof(*c));
   if (!c)
      return NULL;
   c->buf_size = SMB2_RX_SIZE;
   c->credits  = 1;
   c->rx = (uint8_t*)malloc(SMB2_RX_SIZE);
   /* four octets ahead of the frame for the NetBIOS length prefix */
   c->tx = (uint8_t*)malloc(SMB2_RX_SIZE + 4);
   if (c->tx)
      c->tx += 4;
   if (!c->rx || !c->tx)
   {
      rsmb_free(c);
      return NULL;
   }
   c->fd      = -1;
   c->timeout = 10;
   return c;
}

static char *rsmb_dup(const char *s)
{
   size_t n;
   char  *d;
   if (!s)
      return NULL;
   n = strlen(s);
   d = (char*)malloc(n + 1);
   if (d)
      memcpy(d, s, n + 1);
   return d;
}

void rsmb_set_credentials(struct rsmb_ctx *c, const char *user,
      const char *password, const char *domain)
{
   free(c->user);
   if (c->password)
      crypto_memzero(c->password, strlen(c->password));
   free(c->password);
   free(c->domain);
   c->user     = rsmb_dup(user);
   c->password = rsmb_dup(password);
   c->domain   = rsmb_dup(domain);
}

static void rsmb_set_str(char **slot, const char *v, int secret)
{
   if (*slot && secret)
      crypto_memzero(*slot, strlen(*slot));
   free(*slot);
   *slot = rsmb_dup(v);
}

void rsmb_set_user(struct rsmb_ctx *c, const char *user)         { rsmb_set_str(&c->user, user, 0); }
void rsmb_set_password(struct rsmb_ctx *c, const char *password) { rsmb_set_str(&c->password, password, 1); }
void rsmb_set_domain(struct rsmb_ctx *c, const char *domain)     { rsmb_set_str(&c->domain, domain, 0); }

void rsmb_set_port(struct rsmb_ctx *c, uint16_t port) { c->port = port; }

int rsmb_was_cut(const struct rsmb_ctx *c) { return c->cut; }
uint64_t rsmb_get_session(const struct rsmb_ctx *c) { return c->session_id; }
void rsmb_set_previous(struct rsmb_ctx *c, uint64_t session) { c->previous = session; }

void rsmb_set_kerberos(struct rsmb_ctx *c, const char *realm, const char *kdc, uint16_t port)
{
   strlcpy(c->krb_realm, realm ? realm : "", sizeof(c->krb_realm));
   strlcpy(c->krb_kdc, kdc ? kdc : "", sizeof(c->krb_kdc));
   c->krb_port = port;
}

int rsmb_used_kerberos(const struct rsmb_ctx *c) { return c->krb_used; }

void rsmb_set_timeout(struct rsmb_ctx *c, unsigned seconds)
{
   c->timeout = seconds ? seconds : 10;
}

void rsmb_set_cancel(struct rsmb_ctx *c, bool (*cancelled)(void *),
      void *userdata)
{
   /* Returning an idle context must also honour a cancellation that
    * arrived just after its final reply. */
   rsmb_cancelled(c);
   c->cancelled = cancelled;
   c->cancel_data = userdata;
}

int rsmb_connect(struct rsmb_ctx *c, const char *server, const char *share)
{
   struct addrinfo *addr = NULL;
   bool whole;
   int fd;

   if (rsmb_cancelled(c))
      return -1;
   strlcpy(c->server, server, sizeof(c->server));
   whole = rsmb_put_unc(c, share, c->tx) != 0;
   /* A share that cannot be asked for: nothing is sent, not even a goodbye */
   if (whole)
      rsmb_disconnect(c);
   else
      rsmb_drop(c);
   c->cut       = 0;
   c->timed_out = 0;
   c->phase     = whole ? RSMB_PHASE_RESOLVE : RSMB_PHASE_TREE;
   if (!whole)
      return -1;
   fd = socket_init((void**)&addr, c->port ? c->port : SMB2_PORT, server, SOCKET_TYPE_STREAM, AF_UNSPEC);
   if (fd < 0 || !addr)
   {
      rsmb_err(c, "cannot resolve server");
      if (addr)
         freeaddrinfo_retro(addr);
      return -1;
   }
   c->phase = RSMB_PHASE_CONNECT;
   if (c->cancelled)
   {
      int result = socket_connect_begin(fd, addr);
      retro_time_t deadline = cpu_features_get_time_usec()
            + (retro_time_t)c->timeout * 1000000;
      while (result == SOCKET_CONNECT_PENDING && !rsmb_cancelled(c))
      {
         bool ready = true;
         int remaining = (int)((deadline - cpu_features_get_time_usec()) / 1000);
         if (remaining <= 0)
            break;
         if (remaining > 50)
            remaining = 50;
         if (!socket_wait(fd, NULL, &ready, remaining))
            break;
         result = socket_connect_step(fd, addr);
      }
      if (result != SOCKET_CONNECT_READY || rsmb_cancelled(c))
      {
         freeaddrinfo_retro(addr);
         socket_close(fd);
         rsmb_err(c, "connect failed or cancelled");
         return -1;
      }
   }
   else if (!socket_connect_with_timeout(fd, addr, (int)c->timeout * 1000))
   {
      freeaddrinfo_retro(addr);
      socket_close(fd);
      rsmb_err(c, "connect failed");
      return -1;
   }
   freeaddrinfo_retro(addr);
   /* Non-blocking, so every send and receive is bounded by the
    * context timeout instead of waiting on a server forever. */
   socket_set_block(fd, false);
#ifdef TCP_NODELAY
   /* Every message is one write. Several go out together - the READs of a
    * window, a CLOSE nobody waits for - and the later ones are not to be
    * held back until the first is acknowledged. */
   {
      int one = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
   }
#endif
   c->fd            = fd;
   c->message_id    = 0;
   c->credits       = 1;
   c->chains        = 0;
   c->behinds       = 0;
   c->behind_failed = 0;
   c->charge        = 0;
   c->io_size       = SMB2_MAX_IO;
   c->session_id    = 0;
   c->tree_id       = 0;
   c->signing       = 0;
   c->session_ready = 0;
   c->encrypt       = 0;
   c->nonce_counter = 0;

   if (rsmb_negotiate(c) != 0)
      goto fail;
   c->phase = RSMB_PHASE_SESSION;
   if (rsmb_session_setup(c) != 0)
      goto fail;
   c->phase = RSMB_PHASE_TREE;
   if (rsmb_tree_connect(c, share) != 0)
      goto fail;
   c->phase     = RSMB_PHASE_NONE;
   c->connected = 1;
   return 0;

fail:
   rsmb_drop(c);
   return -1;
}

void rsmb_disconnect(struct rsmb_ctx *c)
{
   uint8_t *r;
   size_t   rlen;
   if (c->fd < 0)
      return;
   if (c->connected)
   {
      uint8_t *b = rsmb_begin(c, SMB2_TREE_DISCONNECT);
      smb_put16(b, 4); smb_put16(b + 2, 0);
      rsmb_call(c, 4, &r, &rlen, 0);
      c->tree_id = 0;
      b = rsmb_begin(c, SMB2_LOGOFF);
      smb_put16(b, 4); smb_put16(b + 2, 0);
      rsmb_call(c, 4, &r, &rlen, 0);
   }
   rsmb_drop(c);
}

void rsmb_hang_up(struct rsmb_ctx *c)
{
   rsmb_drop(c);
}

void rsmb_free(struct rsmb_ctx *c)
{
   if (!c)
      return;
   /* files still open go with the context, without a word to the
    * server: it is gone, or the caller has given the connection up */
   while (c->files)
   {
      struct rsmb_file *f = c->files;
      c->files = f->next;
      free(f->ra);
      free(f);
   }
   rsmb_disconnect(c);
   rsmb_set_credentials(c, NULL, NULL, NULL);
   free(c->rx);
   if (c->tx)
      free(c->tx - 4);
   free(c);
}

const char *rsmb_get_error(const struct rsmb_ctx *c) { return c->error; }
uint32_t    rsmb_get_status(const struct rsmb_ctx *c) { return c->status; }
enum rsmb_phase rsmb_get_phase(const struct rsmb_ctx *c) { return c->phase; }
unsigned    rsmb_get_sign_alg(const struct rsmb_ctx *c)
{
   if (c->dialect < DIALECT_300)
      return 0;
   return c->dialect == DIALECT_311 ? c->sign_alg : SIGN_AES_CMAC;
}
int         rsmb_get_fd(const struct rsmb_ctx *c)     { return c->fd; }
int         rsmb_timed_out(const struct rsmb_ctx *c)  { return c->timed_out; }

/* ---- files -------------------------------------------------------- */

/* The body of a CREATE at @b; its length */
static size_t rsmb_put_create(uint8_t *b, const char *path,
      uint32_t access, uint32_t disposition, uint32_t options)
{
   size_t nlen;
   while (*path == '/' || *path == '\\')
      path++;
   memset(b, 0, 56);
   smb_put16(b, 57);
   b[3] = 0;                                 /* oplock: none */
   smb_put32(b + 4, 2);                          /* impersonation: impersonation */
   smb_put32(b + 24, access);
   smb_put32(b + 28, 0x80);                      /* FILE_ATTRIBUTE_NORMAL */
   smb_put32(b + 32, SMB2_FILE_SHARE_ALL);
   smb_put32(b + 36, disposition);
   smb_put32(b + 40, options);
   smb_put16(b + 44, SMB2_HDR_SIZE + 56);
   nlen = rsmb_utf16(path, b + 56, RSMB_NAME_MAX, 1);
   smb_put16(b + 46, (unsigned)nlen);
   if (!nlen)
      b[56] = 0;                             /* empty name: the share root */
   return 56 + (nlen ? nlen : 1);
}

/* What a CREATE's @status and @rlen octets of reply come to */
static int rsmb_created(struct rsmb_ctx *c, uint32_t status, size_t rlen)
{
   int missing =  status == STATUS_OBJECT_NAME_NOT_FOUND
               || status == STATUS_OBJECT_PATH_NOT_FOUND;
   c->status   = status;
   if (status == STATUS_SUCCESS && rlen >= 88)
      return 0;
   rsmb_err(c, missing ? "not found" : "open refused");
   if (missing)
      return -ENOENT;
   return status == STATUS_OBJECT_NAME_COLLISION ? -EEXIST : -1;
}

/* CREATE; on success fills @fid and @size / @is_dir / @mtime when wanted. */
static int rsmb_create(struct rsmb_ctx *c, const char *path,
      uint32_t access, uint32_t disposition, uint32_t options,
      uint8_t *fid, uint64_t *size, int *is_dir, uint64_t *mtime)
{
   uint8_t *r;
   size_t   rlen;
   int      ret;

   if (!rsmb_name_fits(c, path))
      return -1;
   if (rsmb_call(c, rsmb_put_create(rsmb_begin(c, SMB2_CREATE), path,
               access, disposition, options), &r, &rlen, 0) != 0)
      return -1;
   if ((ret = rsmb_created(c, c->status, rlen)) != 0)
      return ret;
   memcpy(fid, r + 64, 16);
   if (size)
      *size = smb_get64(r + 48);
   if (is_dir)
      *is_dir = (smb_get32(r + 56) & SMB2_FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
   if (mtime)
      *mtime = smb_get64(r + 24);
   return 0;
}

static size_t rsmb_put_close(uint8_t *b, const uint8_t *fid)
{
   memset(b, 0, 24);
   smb_put16(b, 24);
   memcpy(b + 8, fid, 16);
   return 24;
}

static int rsmb_close_fid(struct rsmb_ctx *c, const uint8_t *fid)
{
   uint8_t *r;
   size_t   rlen;
   if (rsmb_call(c, rsmb_put_close(rsmb_begin(c, SMB2_CLOSE), fid),
            &r, &rlen, 0) != 0)
      return -1;
   return c->status == STATUS_SUCCESS ? 0 : -1;
}

/* The body of a WRITE at @b but for its data, which is at @b + 48 */
static void rsmb_put_write(uint8_t *b, const uint8_t *fid, uint64_t off, size_t len)
{
   memset(b, 0, 48);
   smb_put16(b, 49);
   smb_put16(b + 2, SMB2_HDR_SIZE + 48);
   smb_put32(b + 4, (uint32_t)len);
   smb_put64(b + 8, off);
   memcpy(b + 16, fid, 16);
}

/* A CREATE that starts @ch, its reply into @reply (88 octets) */
static void rsmb_chain_create(struct rsmb_ctx *c, struct rsmb_chain *ch,
      const char *path, uint32_t access, uint32_t disposition,
      uint32_t options, uint8_t *reply)
{
   uint8_t *b;
   ch->n          = 0;
   b              = rsmb_chain_add(c, ch, SMB2_CREATE, 0, reply, 88);
   ch->op[0].body = rsmb_put_create(b, path, access, disposition, options);
}

/* With @reply (60 octets), the file's attributes are asked for as well */
static void rsmb_chain_close(struct rsmb_ctx *c, struct rsmb_chain *ch,
      uint8_t *reply)
{
   uint8_t *b            = rsmb_chain_add(c, ch, SMB2_CLOSE, 8, reply,
         reply ? 60 : 0);
   ch->op[ch->n - 1].body = rsmb_put_close(b, RSMB_RELATED);
   if (reply)
      b[2] = 1;                              /* POSTQUERY_ATTRIB */
}

/* The attributes in @len octets of a CLOSE's reply; 1 when it has none */
static int rsmb_closed_stat(struct rsmb_stat *st, const uint8_t *r, size_t len)
{
   if (len < 60 || !(r[2] & 1) || !smb_get64(r + 24))
      return 1;
   rsmb_filetime(st, smb_get64(r + 24));     /* LastWriteTime */
   st->size   = smb_get64(r + 48);
   st->is_dir = (smb_get32(r + 56) & SMB2_FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
   return 0;
}

/* Opens @path and closes it: for what the reply says (@reply, 88 octets),
 * or for what the opening or the closing does */
static int rsmb_touch(struct rsmb_ctx *c, const char *path, uint32_t access,
      uint32_t disposition, uint32_t options, uint8_t *reply)
{
   struct rsmb_chain ch;
   int               ret;
   if (!rsmb_name_fits(c, path))
      return -1;
   rsmb_chain_create(c, &ch, path, access, disposition, options, reply);
   rsmb_chain_close(c, &ch, NULL);
   if (rsmb_chain_run(c, &ch) != 0)
      return -1;
   if ((ret = rsmb_created(c, ch.op[0].status, ch.op[0].len)) != 0)
      return ret;
   c->status = ch.op[1].status;
   return c->status == STATUS_SUCCESS ? 0 : -1;
}

struct rsmb_file *rsmb_open(struct rsmb_ctx *c, const char *path, int flags)
{
   struct rsmb_file *f;
   uint32_t access = SMB2_FILE_READ_ATTRIBUTES | SMB2_SYNCHRONIZE;
   uint32_t disp   = SMB2_FILE_OPEN;
   uint64_t size   = 0;

   if ((flags & 3) == RSMB_O_RDONLY || (flags & 3) == RSMB_O_RDWR)
      access |= SMB2_FILE_READ_DATA | SMB2_FILE_READ_EA;
   if ((flags & 3) == RSMB_O_WRONLY || (flags & 3) == RSMB_O_RDWR)
      access |= SMB2_FILE_WRITE_DATA | SMB2_FILE_APPEND_DATA | SMB2_FILE_WRITE_ATTRIBUTES;
   if (flags & RSMB_O_CREAT)
      disp = (flags & RSMB_O_TRUNC) ? SMB2_FILE_OVERWRITE_IF : SMB2_FILE_OPEN_IF;
   else if (flags & RSMB_O_TRUNC)
      disp = SMB2_FILE_OVERWRITE_IF;

   if (!(f = (struct rsmb_file*)calloc(1, sizeof(*f))))
      return NULL;
   if (rsmb_create(c, path, access, disp, SMB2_FILE_NON_DIRECTORY_FILE, f->fid, &size, NULL, NULL) != 0)
   {
      free(f);
      return NULL;
   }
   f->size = size;
   f->next = c->files;
   if (c->files)
      c->files->prev = f;
   c->files = f;
   return f;
}

struct rsmb_file *rsmb_open_read(struct rsmb_ctx *c, const char *path,
      struct rsmb_stat *st, const uint8_t **data, size_t *len, int *error)
{
   uint8_t           r[88];
   struct rsmb_chain ch;
   struct rsmb_file *f   = (struct rsmb_file*)calloc(1, sizeof(*f));
   size_t            n   = c->max_read < c->io_size ? c->max_read : c->io_size;
   int               ret = -1;

   *data = NULL;
   *len  = 0;
   if (!f)
   {
      rsmb_err(c, "out of memory");
      goto done;
   }
   if (!rsmb_name_fits(c, path))
      goto done;
   /* as much as there are credits for beside the CREATE, and room for its
    * reply in the same frame */
   if (n > SMB2_MAX_IO && c->credits - 1 < (int)((n + SMB2_MAX_IO - 1) / SMB2_MAX_IO))
      n = c->credits > 2 ? (size_t)(c->credits - 1) * SMB2_MAX_IO : SMB2_MAX_IO;
   do
   {
      uint8_t *b;
      rsmb_chain_create(c, &ch, path, SMB2_FILE_READ_ATTRIBUTES
            | SMB2_SYNCHRONIZE | SMB2_FILE_READ_DATA | SMB2_FILE_READ_EA,
            SMB2_FILE_OPEN, SMB2_FILE_NON_DIRECTORY_FILE, r);
      b = rsmb_chain_add_charge(c, &ch, SMB2_READ, 16, NULL, 0,
            (unsigned)((n + SMB2_MAX_IO - 1) / SMB2_MAX_IO));
      memset(b, 0, 49);
      smb_put16(b, 49);
      b[2]          = 0x50;                      /* Padding */
      smb_put32(b + 4, (uint32_t)n);
      memcpy(b + 16, RSMB_RELATED, 16);
      ch.op[1].body = 49;
   } while ((ret = rsmb_chain_run(c, &ch)) > 0);
   if (ret != 0)
      goto done;
   if ((ret = rsmb_created(c, ch.op[0].status, ch.op[0].len)) != 0)
      goto done;
   memcpy(f->fid, r + 64, 16);
   f->size    = smb_get64(r + 48);
   st->size   = f->size;
   st->is_dir = 0;
   rsmb_filetime(st, smb_get64(r + 24));         /* LastWriteTime */
   f->next = c->files;
   if (c->files)
      c->files->prev = f;
   c->files = f;
   /* What came of it. Without, the reads that follow say why. */
   if (     ch.op[1].status == STATUS_SUCCESS && ch.op[1].view
         && ch.op[1].view_len >= 16)
   {
      const uint8_t *v    = ch.op[1].view;
      size_t         doff = v[2], dlen = smb_get32(v + 4);
      if (     doff >= SMB2_HDR_SIZE + 16 && dlen <= n
            && doff - SMB2_HDR_SIZE <= ch.op[1].view_len
            && dlen <= ch.op[1].view_len - (doff - SMB2_HDR_SIZE))
      {
         *data      = v + (doff - SMB2_HDR_SIZE);
         *len       = dlen;
         f->offset  = dlen;
      }
   }
   *error = 0;
   return f;

done:
   free(f);
   *error = ret < 0 ? ret : -1;
   return NULL;
}

/* Fetch @len octets at @off into @out with pipelined READs. Returns
 * the octets read (short at end of file), -1 on a failure. Requests
 * are issued while credits last and replies matched by id, so a
 * server answering out of order is fine. */
static int64_t rsmb_fetch(struct rsmb_ctx *c, struct rsmb_file *f,
      uint64_t off, uint8_t *out, size_t len)
{
   uint64_t mids[RSMB_PIPELINE];
   size_t   offs[RSMB_PIPELINE], lens[RSMB_PIPELINE];
   unsigned inflight = 0, i;
   size_t   sent = 0, end = 0;     /* contiguous data: up to the first short reply */
   int      eof = 0, fail = 0, short_at = 0;

   while ((sent < len && !eof && !fail) || inflight)
   {
      /* issue while there is room, work and credit */
      while (inflight < RSMB_PIPELINE && sent < len && !eof && !fail)
      {
         size_t   n = len - sent;
         unsigned charge;
         uint8_t *b;
         if (n > c->max_read)
            n = c->max_read;
         charge = (unsigned)((n + SMB2_MAX_IO - 1) / SMB2_MAX_IO);
         if (charge > 1 && c->credits < (int)charge)
         {
            if (inflight)
               break;                        /* wait for grants */
            charge = c->credits > 0 ? (unsigned)c->credits : 1;
            n = (size_t)charge * SMB2_MAX_IO;
            if (n > len - sent)
               n = len - sent;
         }
         else if (charge <= 1 && c->credits < 1 && inflight)
            break;
         c->charge = charge;
         b = rsmb_begin(c, SMB2_READ);
         memset(b, 0, 49);
         smb_put16(b, 49);
         b[2] = 0x50;                          /* Padding */
         smb_put32(b + 4, (uint32_t)n);
         smb_put64(b + 8, off + sent);
         memcpy(b + 16, f->fid, 16);
         if (rsmb_send_msg(c, 49, 0, &mids[inflight], &charge) != 0)
         {
            fail = 1;
            break;
         }
         offs[inflight] = sent;
         lens[inflight] = n;
         inflight++;
         sent += n;
      }
      if (!inflight)
         break;
      /* take one reply and match it; a READ's data is received
       * straight into its place in @out */
      {
         size_t            rlen;
         uint64_t          mid;
         unsigned          slot = RSMB_PIPELINE;
         struct rsmb_route rt;
         rt.mids = mids;
         rt.offs = offs;
         rt.lens = lens;
         rt.out  = out;
         rt.n    = inflight;
         if (rsmb_recv_msg(c, &rlen, &mid, &rt) != 0)
            return -1;
         for (i = 0; i < inflight; i++)
            if (mids[i] == mid)
               slot = i;
         if (slot == RSMB_PIPELINE)
            continue;                          /* not ours: a stray */
         if (c->status == STATUS_END_OF_FILE)
         {
            eof = 1;
            if (!short_at || offs[slot] < end)
            {
               end      = offs[slot];
               short_at = 1;
            }
         }
         else if (c->status != STATUS_SUCCESS || rlen < SMB2_HDR_SIZE + 16)
         {
            rsmb_err(c, "read failed");
            fail = 1;
         }
         else
         {
            const uint8_t *r = c->rx + SMB2_HDR_SIZE;
            uint32_t doff = r[2], got = smb_get32(r + 4);
            if (rt.slot == slot)
               got = rt.placed;
            else if (doff < SMB2_HDR_SIZE || doff + got > rlen || got > lens[slot])
            {
               rsmb_err(c, "bad read reply");
               fail = 1;
            }
            else
               memcpy(out + offs[slot], c->rx + doff, got);
            if (!fail)
            {
               /* a short or empty reply ends the contiguous run
                * there, whatever later chunks answered */
               if (got < lens[slot])
               {
                  eof = 1;
                  if (!short_at || offs[slot] + got < end)
                  {
                     end      = offs[slot] + got;
                     short_at = 1;
                  }
               }
            }
         }
         /* drop the slot; order among the rest is irrelevant */
         mids[slot] = mids[inflight - 1];
         offs[slot] = offs[inflight - 1];
         lens[slot] = lens[inflight - 1];
         inflight--;
      }
   }
   if (fail)
      return -1;
   return (int64_t)(short_at ? end : sent);
}

int64_t rsmb_read(struct rsmb_ctx *c, struct rsmb_file *f, void *buf, size_t len)
{
   uint8_t *out = (uint8_t*)buf;
   int64_t  n;

   if (!len)
      return 0;
   /* large reads go straight to the caller's buffer */
   if (!c->readahead || len >= c->readahead)
   {
      f->ra_len = 0;
      n = rsmb_fetch(c, f, f->offset, out, len);
      if (n > 0)
         f->offset += (uint64_t)n;
      return n;
   }
   /* served from the window when it holds the range */
   if (f->ra_len && f->offset >= f->ra_off && f->offset + len <= f->ra_off + f->ra_len)
   {
      memcpy(out, f->ra + (f->offset - f->ra_off), len);
      f->offset += len;
      return (int64_t)len;
   }
   /* otherwise refill the window from here; the tail of a previous
    * window is not reused, one fetch is cheaper than the bookkeeping */
   if (!f->ra)
   {
      f->ra_cap = c->readahead;
      if (!(f->ra = (uint8_t*)malloc(f->ra_cap)))
      {
         n = rsmb_fetch(c, f, f->offset, out, len);
         if (n > 0)
            f->offset += (uint64_t)n;
         return n;
      }
   }
   n = rsmb_fetch(c, f, f->offset, f->ra, f->ra_cap);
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

/* The answer to one of the WRITEs that were not waited for */
static int rsmb_write_behind_one(struct rsmb_ctx *c)
{
   size_t   rlen;
   uint64_t mid;
   unsigned i;
   do
   {
      if (rsmb_recv_msg(c, &rlen, &mid, NULL) != 0)
      {
         c->behinds       = 0;
         c->behind_failed = -2;
         return -1;
      }
      for (i = 0; i < c->behinds && c->behind[i].mid != mid; i++);
   } while (i == c->behinds);                 /* not one of them: a stray */
   if (     c->status != STATUS_SUCCESS || rlen < SMB2_HDR_SIZE + 16
         || smb_get32(c->rx + SMB2_HDR_SIZE + 4) != c->behind[i].len)
   {
      rsmb_err(c, "write failed");
      c->behind_failed = -1;
   }
   c->behind[i] = c->behind[--c->behinds];
   return 0;
}

uint8_t *rsmb_write_place(struct rsmb_ctx *c, struct rsmb_file *f, size_t *len)
{
   size_t n = *len < c->max_write ? *len : c->max_write;
   if (c->behind_failed)
      return NULL;
   while (     c->behinds == RSMB_PIPELINE
         || (c->behinds && c->credits < (int)((n + SMB2_MAX_IO - 1) / SMB2_MAX_IO)))
      if (rsmb_write_behind_one(c) != 0)
         return NULL;
   if (c->credits < 1)
      return NULL;
   if (n > (size_t)c->credits * SMB2_MAX_IO)
      n = (size_t)c->credits * SMB2_MAX_IO;
   f->ra_len = 0;                  /* the window is stale past a write */
   *len      = n;
   return c->tx + SMB2_TRANSFORM_HDR_SIZE + SMB2_HDR_SIZE + 48;
}

int rsmb_write_send(struct rsmb_ctx *c, struct rsmb_file *f, size_t len)
{
   unsigned charge = (unsigned)((len + SMB2_MAX_IO - 1) / SMB2_MAX_IO);
   if (!len)
      return 0;
   c->charge = charge;
   rsmb_put_write(rsmb_begin(c, SMB2_WRITE), f->fid, f->offset, len);
   if (rsmb_send_msg(c, 48 + len, 0, &c->behind[c->behinds].mid, &charge) != 0)
   {
      c->behinds       = 0;
      c->behind_failed = -2;
      return -1;
   }
   c->behind[c->behinds++].len = len;
   f->offset += len;
   if (f->offset > f->size)
      f->size = f->offset;
   return 0;
}

int rsmb_write_wait(struct rsmb_ctx *c)
{
   int failed;
   while (c->behinds && rsmb_write_behind_one(c) == 0);
   failed           = c->behind_failed;
   c->behind_failed = 0;
   return failed;
}

/* Several requests' worth at once. 0, or as rsmb_write_wait(): @f is where
 * it was then, for it to be written again one after the other. */
static int rsmb_write_many(struct rsmb_ctx *c, struct rsmb_file *f,
      const uint8_t *in, size_t len)
{
   uint64_t start = f->offset;
   size_t   done  = 0;
   int      failed;
   while (done < len)
   {
      size_t   n  = len - done;
      uint8_t *to = rsmb_write_place(c, f, &n);
      if (!to)
         break;
      memcpy(to, in + done, n);
      if (rsmb_write_send(c, f, n) != 0)
         break;
      done += n;
   }
   if (!(failed = rsmb_write_wait(c)) && done == len)
      return 0;
   f->offset = start;
   return failed ? failed : -1;
}

int64_t rsmb_write(struct rsmb_ctx *c, struct rsmb_file *f, const void *buf, size_t len)
{
   const uint8_t *in = (const uint8_t*)buf;
   size_t done = 0;

   f->ra_len = 0;                  /* the window is stale past a write */

   if (len > c->max_write)
   {
      switch (rsmb_write_many(c, f, in, len))
      {
         case 0:
            return (int64_t)len;
         case -2:
            return -1;
      }
   }

   while (done < len)
   {
      uint8_t *b;
      uint8_t *r;
      size_t   rlen, n = len - done;
      uint32_t count;
      if (n > c->max_write)
         n = c->max_write;
      c->charge = (unsigned)((n + SMB2_MAX_IO - 1) / SMB2_MAX_IO);
      if (c->charge > 1 && c->credits < (int)c->charge)
      {
         c->charge = c->credits > 0 ? (unsigned)c->credits : 1;
         n = (size_t)c->charge * SMB2_MAX_IO;
      }
      b = rsmb_begin(c, SMB2_WRITE);
      rsmb_put_write(b, f->fid, f->offset, n);
      memcpy(b + 48, in + done, n);
      if (rsmb_call(c, 48 + n, &r, &rlen, 0) != 0)
         return -1;
      if (c->status != STATUS_SUCCESS || rlen < 16)
      {
         rsmb_err(c, "write failed");
         return -1;
      }
      count      = smb_get32(r + 4);
      done      += count;
      f->offset += count;
      if (f->offset > f->size)
         f->size = f->offset;
      if (count < n)
         break;
   }
   return (int64_t)done;
}

int64_t rsmb_seek(struct rsmb_ctx *c, struct rsmb_file *f, int64_t off, int whence)
{
   int64_t base = whence == 0 ? 0 : whence == 1 ? (int64_t)f->offset : (int64_t)f->size;
   (void)c;
   if (whence < 0 || whence > 2 || base + off < 0)
      return -1;
   f->offset = (uint64_t)(base + off);
   return (int64_t)f->offset;
}

int64_t rsmb_tell(const struct rsmb_file *f)
{
   return (int64_t)f->offset;
}

static void rsmb_file_unlink(struct rsmb_ctx *c, struct rsmb_file *f)
{
   if (f->prev)
      f->prev->next = f->next;
   else if (c->files == f)
      c->files = f->next;
   if (f->next)
      f->next->prev = f->prev;
   f->next = f->prev = NULL;
}

int rsmb_close(struct rsmb_ctx *c, struct rsmb_file *f)
{
   return rsmb_close_stat(c, f, NULL);
}

int rsmb_close_stat(struct rsmb_ctx *c, struct rsmb_file *f,
      struct rsmb_stat *st)
{
   uint8_t *b, *reply;
   size_t   rlen;
   int      r = -1;
   int      behind;
   if (!f)
      return -1;
   behind = rsmb_write_wait(c);
   b      = rsmb_begin(c, SMB2_CLOSE);
   rsmb_put_close(b, f->fid);
   if (st)
      b[2] = 1;                              /* POSTQUERY_ATTRIB */
   if (rsmb_call(c, 24, &reply, &rlen, 0) == 0 && c->status == STATUS_SUCCESS)
      r = behind != 0 ? -1 : st ? rsmb_closed_stat(st, reply, rlen) : 0;
   rsmb_file_unlink(c, f);
   free(f->ra);
   free(f);
   return r;
}

/* A CLOSE whose reply is not waited for: a call skips it when it comes, as
 * it does any that is not its own */
/* Its answer is passed over when it comes */
static void rsmb_close_fid_later(struct rsmb_ctx *c, const uint8_t *fid)
{
   uint64_t mid;
   unsigned charge;
   if (c->credits > 1)
      rsmb_send_msg(c, rsmb_put_close(rsmb_begin(c, SMB2_CLOSE), fid), 0,
            &mid, &charge);
   else
      rsmb_close_fid(c, fid);
}

void rsmb_close_later(struct rsmb_ctx *c, struct rsmb_file *f)
{
   if (!f)
      return;
   rsmb_close_fid_later(c, f->fid);
   rsmb_file_unlink(c, f);
   free(f->ra);
   free(f);
}

int rsmb_flush(struct rsmb_ctx *c, struct rsmb_file *f)
{
   uint8_t *b, *r;
   size_t   rlen;
   if (rsmb_write_wait(c) != 0)
      return -1;
   b = rsmb_begin(c, SMB2_FLUSH);
   memset(b, 0, 24);
   smb_put16(b, 24);
   memcpy(b + 8, f->fid, 16);
   if (rsmb_call(c, 24, &r, &rlen, 0) != 0 || c->status != STATUS_SUCCESS)
   {
      rsmb_err(c, "flush failed");
      return -1;
   }
   return 0;
}

int rsmb_ftruncate(struct rsmb_ctx *c, struct rsmb_file *f, uint64_t size)
{
   /* SET_INFO FileEndOfFileInformation (class 20) */
   uint8_t *b = rsmb_begin(c, SMB2_SET_INFO);
   uint8_t *r;
   size_t   rlen;
   memset(b, 0, 40);
   smb_put16(b, 33);
   b[2] = 1;
   b[3] = 20;
   smb_put32(b + 4, 8);
   smb_put16(b + 8, SMB2_HDR_SIZE + 32);
   memcpy(b + 16, f->fid, 16);
   smb_put64(b + 32, size);
   if (rsmb_call(c, 40, &r, &rlen, 0) != 0 || c->status != STATUS_SUCCESS)
   {
      rsmb_err(c, "truncate failed");
      return -1;
   }
   f->size   = size;
   f->ra_len = 0;
   if (f->offset > size)
      f->offset = size;
   return 0;
}

uint32_t rsmb_max_read(const struct rsmb_ctx *c)  { return c->max_read; }

void rsmb_set_readahead(struct rsmb_ctx *c, uint32_t bytes)
{
   c->readahead     = bytes;
   c->readahead_set = 1;
}

uint32_t rsmb_get_readahead(const struct rsmb_ctx *c) { return c->readahead; }
uint32_t rsmb_max_write(const struct rsmb_ctx *c) { return c->max_write; }

int rsmb_stat(struct rsmb_ctx *c, const char *path, struct rsmb_stat *st)
{
   uint8_t r[88];
   int     rc = rsmb_touch(c, path, SMB2_FILE_READ_ATTRIBUTES
         | SMB2_SYNCHRONIZE, SMB2_FILE_OPEN, 0, r);
   if (rc != 0)
      return rc;
   st->size   = smb_get64(r + 48);
   st->is_dir = (smb_get32(r + 56) & SMB2_FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
   rsmb_filetime(st, smb_get64(r + 24));                  /* LastWriteTime */
   return 0;
}

struct rsmb_file *rsmb_mkdir_held(struct rsmb_ctx *c, const char *path,
      struct rsmb_stat *st, int *error)
{
   uint64_t          mtime = 0;
   struct rsmb_file *f = (struct rsmb_file*)calloc(1, sizeof(*f));
   if (!f)
   {
      rsmb_err(c, "out of memory");
      *error = -1;
      return NULL;
   }
   if ((*error = rsmb_create(c, path, SMB2_FILE_READ_ATTRIBUTES | SMB2_DELETE
               | SMB2_SYNCHRONIZE, SMB2_FILE_CREATE, SMB2_FILE_DIRECTORY_FILE
               | SMB2_FILE_DELETE_ON_CLOSE, f->fid, NULL, NULL, &mtime)) != 0)
   {
      /* one that is on its way out is there, still */
      if (     c->status == STATUS_DELETE_PENDING
            || c->status == STATUS_SHARING_VIOLATION)
         *error = -EEXIST;
      free(f);
      return NULL;
   }
   if (st)
   {
      memset(st, 0, sizeof(*st));
      st->is_dir = 1;
      rsmb_filetime(st, mtime);
   }
   f->next = c->files;
   if (c->files)
      c->files->prev = f;
   c->files = f;
   return f;
}

/* A small file in one message: CREATE, WRITE, CLOSE */
uint8_t *rsmb_put_begin(struct rsmb_ctx *c, const char *path, size_t len)
{
   struct rsmb_chain *ch = &c->put;
   uint8_t           *b  = NULL;
   if (len > RSMB_PUT_MAX || len > c->max_write || !rsmb_name_fits(c, path))
      return NULL;
   c->put_len = len;
   rsmb_chain_create(c, ch, path, SMB2_FILE_READ_ATTRIBUTES | SMB2_SYNCHRONIZE
         | SMB2_FILE_WRITE_DATA | SMB2_FILE_APPEND_DATA
         | SMB2_FILE_WRITE_ATTRIBUTES, SMB2_FILE_OVERWRITE_IF,
         SMB2_FILE_NON_DIRECTORY_FILE, c->put_created);
   if (len)
   {
      b = rsmb_chain_add(c, ch, SMB2_WRITE, 16, c->put_written,
            sizeof(c->put_written));
      rsmb_put_write(b, RSMB_RELATED, 0, len);
      ch->op[1].body = 48 + len;
   }
   rsmb_chain_close(c, ch, c->put_closed);
   /* with nothing to put there, somewhere all the same */
   return b ? b + 48 : c->put_written;
}

int rsmb_put_end(struct rsmb_ctx *c, struct rsmb_stat *st)
{
   struct rsmb_chain *ch   = &c->put;
   struct rsmb_op    *last = &ch->op[ch->n - 1];
   int                ret  = rsmb_chain_run(c, ch);
   if (ret != 0)
      return ret < 0 ? -1 : -ENOSYS;
   if ((ret = rsmb_created(c, ch->op[0].status, ch->op[0].len)) != 0)
      return ret;
   if (c->put_len)
   {
      c->status = ch->op[1].status;
      if (c->status != STATUS_SUCCESS || ch->op[1].len < 16)
      {
         rsmb_err(c, "write failed");
         return -1;
      }
      /* it takes less at a time */
      if (smb_get32(c->put_written + 4) != c->put_len)
         return -ENOSYS;
   }
   c->status = last->status;
   if (c->status != STATUS_SUCCESS)
   {
      rsmb_err(c, "close failed");
      return -1;
   }
   return rsmb_closed_stat(st, c->put_closed, last->len);
}

int rsmb_unlink(struct rsmb_ctx *c, const char *path)
{
   uint8_t r[88];
   return rsmb_touch(c, path, SMB2_DELETE | SMB2_SYNCHRONIZE,
         SMB2_FILE_OPEN, SMB2_FILE_DELETE_ON_CLOSE, r);
}

int rsmb_mkdir(struct rsmb_ctx *c, const char *path)
{
   uint8_t r[88];
   return rsmb_touch(c, path, SMB2_FILE_READ_ATTRIBUTES | SMB2_SYNCHRONIZE,
         SMB2_FILE_CREATE, SMB2_FILE_DIRECTORY_FILE, r);
}

/* The body of a SET_INFO of file information @level, @len octets of it
 * that are at @b + 32 or to go there; its length */
static size_t rsmb_put_set_info(uint8_t *b, const uint8_t *fid,
      unsigned level, size_t len)
{
   memset(b, 0, 32);
   smb_put16(b, 33);
   b[2] = 1;                                     /* InfoType: FILE */
   b[3] = (uint8_t)level;
   smb_put32(b + 4, (uint32_t)len);              /* BufferLength */
   smb_put16(b + 8, SMB2_HDR_SIZE + 32);         /* BufferOffset */
   memcpy(b + 16, fid, 16);
   return 32 + len;
}

/* One in @ch */
static void rsmb_chain_set_info(struct rsmb_ctx *c, struct rsmb_chain *ch,
      const uint8_t *fid, unsigned level, const uint8_t *info, size_t len)
{
   uint8_t *b = rsmb_chain_add(c, ch, SMB2_SET_INFO, 16, NULL, 0);
   ch->op[ch->n - 1].body = rsmb_put_set_info(b, fid, level, len);
   memcpy(b + 32, info, len);
}

/* A folder with something in it opens for a delete on close, and is then
 * left without a word: this has the server refuse it */
int rsmb_rmdir(struct rsmb_ctx *c, const char *path)
{
   uint8_t           r[88];
   uint8_t           info = 1;                   /* DeletePending */
   struct rsmb_chain ch;
   int               ret;

   if (!rsmb_name_fits(c, path))
      return -1;
   do
   {
      rsmb_chain_create(c, &ch, path, SMB2_DELETE | SMB2_SYNCHRONIZE,
            SMB2_FILE_OPEN, SMB2_FILE_DIRECTORY_FILE, r);
      rsmb_chain_set_info(c, &ch, RSMB_RELATED, 13, &info, 1);
      rsmb_chain_close(c, &ch, NULL);
   } while ((ret = rsmb_chain_run(c, &ch)) > 0);
   if (ret != 0)
      return -1;
   if ((ret = rsmb_created(c, ch.op[0].status, ch.op[0].len)) != 0)
      return ret;
   c->status = ch.op[1].status;
   if (c->status == STATUS_SUCCESS)
      return 0;
   rsmb_err(c, "rmdir failed");
   return -1;
}

int rsmb_rename(struct rsmb_ctx *c, const char *from, const char *to,
      int replace)
{
   /* SET_INFO FileRenameInformation on a handle opened with DELETE */
   uint8_t           r[88];
   struct rsmb_chain ch;
   int               ret;

   if (!rsmb_name_fits(c, from) || !rsmb_name_fits(c, to))
      return -1;
   while (*to == '/' || *to == '\\')
      to++;
   do
   {
      uint8_t *b;
      size_t   nlen;
      rsmb_chain_create(c, &ch, from, SMB2_DELETE | SMB2_SYNCHRONIZE,
            SMB2_FILE_OPEN, 0, r);
      b    = rsmb_chain_add(c, &ch, SMB2_SET_INFO, 16, NULL, 0);
      memset(b + 32, 0, 20);
      b[32] = replace ? 1 : 0;                   /* ReplaceIfExists */
      nlen = rsmb_utf16(to, b + 52, RSMB_NAME_MAX, 1);
      smb_put32(b + 48, (uint32_t)nlen);
      ch.op[1].body = rsmb_put_set_info(b, RSMB_RELATED,
            10 /* FileRenameInformation */, 20 + nlen);
      rsmb_chain_close(c, &ch, NULL);
   } while ((ret = rsmb_chain_run(c, &ch)) > 0);
   if (ret != 0)
      return -1;
   if ((ret = rsmb_created(c, ch.op[0].status, ch.op[0].len)) != 0)
      return ret;
   c->status = ch.op[1].status;
   if (c->status == STATUS_SUCCESS)
      return 0;
   ret = c->status == STATUS_OBJECT_NAME_COLLISION ? -EEXIST : -1;
   rsmb_err(c, ret == -EEXIST ? "name taken" : "rename failed");
   return ret;
}

/* The body of an FSCTL on @fid, with @in_len octets of input that are at
 * @b + 56 or to go there, for at most @max_out of output; its length */
static size_t rsmb_put_fsctl(uint8_t *b, const uint8_t *fid, uint32_t code,
      size_t in_len, uint32_t max_out)
{
   memset(b, 0, 56);
   smb_put16(b, 57);
   smb_put32(b + 4, code);
   memcpy(b + 8, fid, 16);
   if (in_len)
      smb_put32(b + 24, SMB2_HDR_SIZE + 56);     /* InputOffset */
   else
      b[56] = 0;
   smb_put32(b + 28, (uint32_t)in_len);          /* InputCount */
   smb_put32(b + 44, max_out);                   /* MaxOutputResponse */
   smb_put32(b + 48, 1);                         /* Flags: FSCTL */
   return 56 + (in_len ? in_len : 1);
}

/* The output of one in its reply's body, of @want octets or more; NULL
 * when it is not there */
static const uint8_t *rsmb_fsctl_out(uint32_t status, const uint8_t *r,
      size_t rlen, size_t want)
{
   size_t off;
   if (status != STATUS_SUCCESS || rlen < 48)
      return NULL;
   off = smb_get32(r + 32);
   if (     smb_get32(r + 36) < want || off < SMB2_HDR_SIZE + 48
         || off - SMB2_HDR_SIZE > rlen
         || want > rlen - (off - SMB2_HDR_SIZE))
      return NULL;
   return r + (off - SMB2_HDR_SIZE);
}

/* What every server copies for one request: 16 chunks of 1 MiB */
#define RSMB_COPY_CHUNK 0x100000
#define RSMB_COPY_MAX   16

/* The body of an FSCTL_SRV_COPYCHUNK_WRITE into @fid of the file that has
 * @key, from @at on. Its length; *@sum is what it is to copy. */
static size_t rsmb_put_copychunk(uint8_t *b, const uint8_t *fid,
      const uint8_t *key, uint64_t at, uint64_t size, uint32_t *sum)
{
   uint8_t *p     = b + 56;
   uint32_t count = 0;
   memcpy(p, key, 24);
   for (*sum = 0; count < RSMB_COPY_MAX && at + *sum < size; count++)
   {
      uint64_t left = size - at - *sum;
      uint32_t len  = left < RSMB_COPY_CHUNK ? (uint32_t)left : RSMB_COPY_CHUNK;
      uint8_t *e    = p + 32 + count * 24;
      smb_put64(e, at + *sum);                   /* SourceOffset */
      smb_put64(e + 8, at + *sum);               /* TargetOffset */
      smb_put32(e + 16, len);
      smb_put32(e + 20, 0);
      *sum += len;
   }
   smb_put32(p + 24, count);
   smb_put32(p + 28, 0);
   return rsmb_put_fsctl(b, fid, FSCTL_SRV_COPYCHUNK_WRITE,
         32 + count * 24, 12);
}

static int rsmb_copychunk_done(uint32_t status, const uint8_t *r,
      size_t rlen, uint32_t sum)
{
   const uint8_t *out = rsmb_fsctl_out(status, r, rlen, 12);
   return out && smb_get32(out + 8) == sum;
}

int rsmb_copy(struct rsmb_ctx *c, const char *from, const char *to)
{
   uint8_t           src[88], dst[88], info[40], key[80], done[60];
   const uint8_t    *out;
   struct rsmb_chain ch;
   uint8_t          *b;
   uint64_t          size, at = 0;
   uint32_t          sum      = 0;
   int               ret, doomed;

   if (!rsmb_name_fits(c, from) || !rsmb_name_fits(c, to))
      return -1;
   /* The file, and a key to it for the other one's request */
   do
   {
      rsmb_chain_create(c, &ch, from, SMB2_FILE_READ_DATA
            | SMB2_FILE_READ_ATTRIBUTES | SMB2_SYNCHRONIZE, SMB2_FILE_OPEN,
            SMB2_FILE_NON_DIRECTORY_FILE, src);
      b = rsmb_chain_add(c, &ch, SMB2_IOCTL, 8, key, sizeof(key));
      ch.op[1].body = rsmb_put_fsctl(b, RSMB_RELATED,
            FSCTL_SRV_REQUEST_RESUME_KEY, 0, 32);
   } while ((ret = rsmb_chain_run(c, &ch)) > 0);
   if (ret != 0)
      return -1;
   if ((ret = rsmb_created(c, ch.op[0].status, ch.op[0].len)) != 0)
      return ret;
   size = smb_get64(src + 48);
   if (!(out = rsmb_fsctl_out(ch.op[1].status, key, ch.op[1].len, 24)))
   {
      rsmb_err(c, "copy failed");
      return rsmb_close_fid(c, src + 64) == 0 ? -ENOSYS : -1;
   }

   /* The other one, to be deleted when it is closed until it is whole:
    * also when that is the server's doing, the connection having gone */
   info[0] = 1;                                  /* DeletePending */
   do
   {
      rsmb_chain_create(c, &ch, to, SMB2_FILE_WRITE_DATA
            | SMB2_FILE_APPEND_DATA | SMB2_FILE_READ_ATTRIBUTES
            | SMB2_FILE_WRITE_ATTRIBUTES | SMB2_DELETE | SMB2_SYNCHRONIZE,
            SMB2_FILE_CREATE, SMB2_FILE_NON_DIRECTORY_FILE, dst);
      rsmb_chain_set_info(c, &ch, RSMB_RELATED, 13, info, 1);
      if (size)
      {
         b = rsmb_chain_add(c, &ch, SMB2_IOCTL, 8, done, sizeof(done));
         ch.op[2].body = rsmb_put_copychunk(b, RSMB_RELATED, out, 0, size, &sum);
      }
   } while ((ret = rsmb_chain_run(c, &ch)) > 0);
   if (ret != 0)
      return -1;
   if ((ret = rsmb_created(c, ch.op[0].status, ch.op[0].len)) != 0)
   {
      uint32_t status = c->status;
      rsmb_close_fid(c, src + 64);
      c->status = status;
      return ret;
   }
   doomed = ch.op[1].status == STATUS_SUCCESS;
   ret    = doomed && (!size || rsmb_copychunk_done(ch.op[2].status, done,
            ch.op[2].len, sum)) ? 0 : -1;
   for (at = sum; ret == 0 && at < size; at += sum)
   {
      uint8_t *r;
      size_t   rlen;
      if (rsmb_call(c, rsmb_put_copychunk(rsmb_begin(c, SMB2_IOCTL),
                  dst + 64, out, at, size, &sum), &r, &rlen, 0) != 0
            || !rsmb_copychunk_done(c->status, r, rlen, sum))
         ret = -1;
   }

   if (ret == 0)
   {
      /* Ahead of what is waited for: it is to be closed once this is done,
       * for another to take its place */
      rsmb_close_fid_later(c, src + 64);
      /* It keeps the date of the first; that it cannot is no matter */
      memset(info, 0, sizeof(info));
      memcpy(info + 16, src + 24, 8);            /* LastWriteTime */
      ch.n = 0;
      rsmb_chain_set_info(c, &ch, dst + 64, 4, info, sizeof(info));
      info[0] = 0;
      rsmb_chain_set_info(c, &ch, RSMB_RELATED, 13, info, 1);
      rsmb_chain_close(c, &ch, NULL);
      if (rsmb_chain_run(c, &ch) != 0)
         return -1;
      if (ch.op[2].status != STATUS_SUCCESS && rsmb_close_fid(c, dst + 64) != 0)
         return -1;
      if (ch.op[1].status != STATUS_SUCCESS)
         ret = -ENOSYS;
   }
   else
   {
      if (rsmb_close_fid(c, dst + 64) != 0)
         return -1;
      /* It answers, so it was the copy that it would not do */
      if (!doomed)
         rsmb_unlink(c, to);
      rsmb_close_fid(c, src + 64);
      ret = -ENOSYS;
   }
   if (ret != 0)
      rsmb_err(c, "copy failed");
   return ret;
}

/* ---- directories -------------------------------------------------- */

static uint32_t rsmb_dir_page_size(struct rsmb_ctx *c)
{
   uint32_t len = c->max_transact;
   uint32_t credit_len = c->credits > 0 && c->credits < 4
         ? (uint32_t)c->credits * SMB2_MAX_IO : SMB2_MAX_IO;
   if (c->credits >= 4)
      credit_len = 4 * SMB2_MAX_IO;
   if (len > c->io_size)
      len = c->io_size;
   if (len > credit_len)
      len = credit_len;
   return len;
}

struct rsmb_dir *rsmb_opendir(struct rsmb_ctx *c, const char *path)
{
   struct rsmb_dir *d = (struct rsmb_dir*)calloc(1, sizeof(*d));
   if (!d)
      return NULL;
   if (rsmb_create(c, path, SMB2_FILE_LIST_DIRECTORY | SMB2_FILE_READ_ATTRIBUTES | SMB2_SYNCHRONIZE,
            SMB2_FILE_OPEN, SMB2_FILE_DIRECTORY_FILE, d->fid, NULL, NULL, NULL) != 0)
   {
      free(d);
      return NULL;
   }
   d->buf_cap = rsmb_dir_page_size(c);
   d->buf = (uint8_t*)malloc(d->buf_cap);
   if (!d->buf && d->buf_cap > SMB2_MAX_IO)
   {
      d->buf_cap = SMB2_MAX_IO;
      d->buf = (uint8_t*)malloc(d->buf_cap);
   }
   if (!d->buf)
   {
      rsmb_close_fid(c, d->fid);
      free(d);
      return NULL;
   }
   return d;
}

/* One QUERY_DIRECTORY round: FileDirectoryInformation entries. */
static int rsmb_query_dir(struct rsmb_ctx *c, struct rsmb_dir *d)
{
   uint32_t len = rsmb_dir_page_size(c);
   uint8_t *b;
   uint8_t *r;
   size_t   rlen;
   uint32_t ooff, olen;

   if (len > d->buf_cap)
      len = d->buf_cap;
   c->charge = (len + SMB2_MAX_IO - 1) / SMB2_MAX_IO;
   b = rsmb_begin(c, SMB2_QUERY_DIRECTORY);
   memset(b, 0, 32);
   smb_put16(b, 33);
   b[2] = 0x01;                              /* FileDirectoryInformation */
   b[3] = 0;                                 /* Flags */
   memcpy(b + 8, d->fid, 16);
   smb_put16(b + 24, SMB2_HDR_SIZE + 32);
   smb_put16(b + 26, 2);
   smb_put32(b + 28, len);
   smb_put16(b + 32, '*');
   if (rsmb_call(c, 34, &r, &rlen, 0) != 0)
      return -1;
   /* an empty folder may answer its first query with NO_SUCH_FILE */
   if (     c->status == STATUS_NO_MORE_FILES
         || (c->status == STATUS_NO_SUCH_FILE && !d->buf_len))
   {
      d->done = 1;
      return 0;
   }
   if (c->status != STATUS_SUCCESS || rlen < 8)
   {
      rsmb_err(c, "query directory failed");
      return -1;
   }
   ooff = smb_get16(r + 2);
   olen = smb_get32(r + 4);
   if (ooff < SMB2_HDR_SIZE
         || !rsmb_span_ok(ooff, olen, rlen + SMB2_HDR_SIZE) || olen > len)
   {
      rsmb_err(c, "bad directory reply");
      return -1;
   }
   /* The connection's receive buffer is reused by other open handles. */
   memcpy(d->buf, c->rx + ooff, olen);
   d->buf_len = olen;
   d->buf_off = 0;
   return 0;
}

const struct rsmb_dirent *rsmb_readdir(struct rsmb_ctx *c, struct rsmb_dir *d)
{
   for (;;)
   {
      const uint8_t *e;
      size_t remaining, entry_len;
      uint32_t next, name_len;

      if (d->buf_off >= d->buf_len)
      {
         if (d->done || rsmb_query_dir(c, d) != 0 || d->done)
            return NULL;
         if (d->buf_len == 0)
         {
            d->done = 1;
            return NULL;
         }
      }
      e = d->buf + d->buf_off;
      remaining = d->buf_len - d->buf_off;
      if (remaining < 64)
         return NULL;
      next     = smb_get32(e);
      name_len = smb_get32(e + 60);
      if ((size_t)name_len > remaining - 64)
         return NULL;
      entry_len = 64 + (size_t)name_len;
      if (next && ((size_t)next < entry_len || (size_t)next > remaining))
         return NULL;
      d->ent.st.size   = smb_get64(e + 40);
      rsmb_filetime(&d->ent.st, smb_get64(e + 24));
      d->ent.st.is_dir = (smb_get32(e + 56) & SMB2_FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
      rsmb_utf8(e + 64, name_len, d->ent.name, sizeof(d->ent.name));
      d->buf_off = next ? d->buf_off + next : d->buf_len;
      if (strcmp(d->ent.name, ".") == 0 || strcmp(d->ent.name, "..") == 0)
         continue;
      return &d->ent;
   }
}

int rsmb_dir_ended(const struct rsmb_dir *d) { return d->done; }

void rsmb_closedir(struct rsmb_ctx *c, struct rsmb_dir *d)
{
   if (!d)
      return;
   rsmb_close_fid(c, d->fid);
   free(d->buf);
   free(d);
}

int rsmb_echo(struct rsmb_ctx *c)
{
   uint8_t *b = rsmb_begin(c, SMB2_ECHO);
   uint8_t *r;
   size_t   rlen;
   if (c->fd < 0)
      return -1;
   smb_put16(b, 4); smb_put16(b + 2, 0);
   if (rsmb_call(c, 4, &r, &rlen, 0) != 0)
      return -1;
   return c->status == STATUS_SUCCESS ? 0 : -1;
}

/* ---- SRVSVC NetrShareEnum over the srvsvc pipe --------------------- */

/* DCERPC on the named pipe: a bind, then one request; both PDUs and
 * the NDR stub are built and picked apart by hand, this being the one
 * RPC the frontend makes. */
/* One READ on a pipe: whatever the server has, no window, nothing
 * else in flight (a pipe holds extra reads pending). */
static int64_t rsmb_pipe_read(struct rsmb_ctx *c, struct rsmb_file *pipe,
      uint8_t *out, size_t len)
{
   uint8_t *b, *r;
   size_t   rlen;
   uint32_t got, doff;
   if (len > c->max_read)
      len = c->max_read;
   c->charge = (unsigned)((len + SMB2_MAX_IO - 1) / SMB2_MAX_IO);
   if (c->charge > 1 && c->credits < (int)c->charge)
   {
      c->charge = c->credits > 0 ? (unsigned)c->credits : 1;
      len = (size_t)c->charge * SMB2_MAX_IO;
   }
   b = rsmb_begin(c, SMB2_READ);
   memset(b, 0, 49);
   smb_put16(b, 49);
   b[2] = 0x50;
   smb_put32(b + 4, (uint32_t)len);
   memcpy(b + 16, pipe->fid, 16);
   if (rsmb_call(c, 49, &r, &rlen, 0) != 0)
      return -1;
   if (c->status == STATUS_END_OF_FILE)
      return 0;
   if (c->status != STATUS_SUCCESS || rlen < 16)
      return -1;
   doff = r[2];
   got  = smb_get32(r + 4);
   if (doff < SMB2_HDR_SIZE || doff + got > rlen + SMB2_HDR_SIZE || got > len)
      return -1;
   memcpy(out, c->rx + doff, got);
   return (int64_t)got;
}

static int rsmb_pipe_transceive(struct rsmb_ctx *c, struct rsmb_file *pipe,
      const uint8_t *req, size_t req_len, uint8_t *resp, size_t resp_cap,
      size_t *resp_len)
{
   int64_t n;
   size_t  frag;
   pipe->offset = 0;
   if (rsmb_write(c, pipe, req, req_len) != (int64_t)req_len)
      return -1;
   n = rsmb_pipe_read(c, pipe, resp, resp_cap);
   if (n < 16)
      return -1;
   frag = smb_get16(resp + 8);
   while ((size_t)n < frag && (size_t)n < resp_cap)
   {
      int64_t m = rsmb_pipe_read(c, pipe, resp + n, resp_cap - (size_t)n);
      if (m <= 0)
         break;
      n += m;
   }
   *resp_len = (size_t)n;
   return 0;
}

int rsmb_enum_shares(struct rsmb_ctx *c, struct rsmb_share *out, unsigned max)
{
   static const uint8_t srvsvc_uuid[16] = {
      0xc8,0x4f,0x32,0x4b,0x70,0x16,0xd3,0x01,0x12,0x78,0x5a,0x47,0xbf,0x6e,0xe1,0x88 };
   static const uint8_t ndr_uuid[16] = {
      0x04,0x5d,0x88,0x8a,0xeb,0x1c,0xc9,0x11,0x9f,0xe8,0x08,0x00,0x2b,0x10,0x48,0x60 };
   struct rsmb_file *pipe;
   uint8_t *buf;
   uint8_t  req[128];
   size_t   rlen, off;
   uint32_t count, i;
   int      ret = -1;

   if (!(pipe = rsmb_open(c, "srvsvc", RSMB_O_RDWR)))
      return -1;
   if (!(buf = (uint8_t*)malloc(SMB2_MAX_IO)))
   {
      rsmb_close(c, pipe);
      return -1;
   }

   /* bind */
   memset(req, 0, sizeof(req));
   req[0] = 5; req[1] = 0; req[2] = 11; req[3] = 3;
   smb_put32(req + 4, 0x10);                      /* data rep: LE, ASCII, IEEE */
   smb_put16(req + 8, 72);                        /* frag length */
   smb_put32(req + 12, 1);                        /* call id */
   smb_put16(req + 16, 4280); smb_put16(req + 18, 4280);
   smb_put32(req + 20, 0);                        /* assoc group */
   req[24] = 1;                               /* one context */
   smb_put16(req + 28, 0); req[30] = 1;           /* ctx 0, one transfer syntax */
   memcpy(req + 32, srvsvc_uuid, 16); smb_put16(req + 48, 3); smb_put16(req + 50, 0);
   memcpy(req + 52, ndr_uuid, 16);    smb_put32(req + 68, 2);
   if (rsmb_pipe_transceive(c, pipe, req, 72, buf, SMB2_MAX_IO, &rlen) != 0
         || rlen < 16 || buf[2] != 12)
   {
      rsmb_err(c, "srvsvc bind failed");
      goto done;
   }

   /* NetrShareEnum(NULL server, level 1, empty container, max length, resume 0) */
   memset(req, 0, sizeof(req));
   req[0] = 5; req[2] = 0; req[3] = 3;
   smb_put32(req + 4, 0x10);
   smb_put16(req + 8, 24 + 36);
   smb_put32(req + 12, 2);
   smb_put32(req + 16, 36);                       /* alloc hint */
   smb_put16(req + 20, 0);                        /* context id */
   smb_put16(req + 22, 15);                       /* opnum NetrShareEnum */
   off = 24;
   smb_put32(req + off, 0);              off += 4; /* ServerName: NULL */
   smb_put32(req + off, 1);              off += 4; /* Level */
   smb_put32(req + off, 1);              off += 4; /* union switch */
   smb_put32(req + off, 0x00020000);     off += 4; /* container pointer */
   smb_put32(req + off, 0);              off += 4; /*   EntriesRead */
   smb_put32(req + off, 0);              off += 4; /*   Buffer: NULL */
   smb_put32(req + off, 0xffffffffu);    off += 4; /* PreferedMaximumLength */
   smb_put32(req + off, 0x00020004);     off += 4; /* ResumeHandle pointer */
   smb_put32(req + off, 0);              off += 4; /*   value */
   if (rsmb_pipe_transceive(c, pipe, req, off, buf, SMB2_MAX_IO, &rlen) != 0
         || rlen < 24 + 24 || buf[2] != 2)
   {
      rsmb_err(c, "srvsvc request failed");
      goto done;
   }

   /* stub: Level, switch, container ptr, EntriesRead, Buffer ptr, MaxCount */
   off = 24;
   if (smb_get32(buf + off + 8) == 0 || smb_get32(buf + off + 16) == 0)
   {
      ret = 0;                                /* no container / buffer */
      goto done;
   }
   count = smb_get32(buf + off + 12);
   off  += 24;
   if (count > 4096 || off + count * 12 > rlen)
      goto done;
   for (i = 0; i < count; i++)
      if (i < max)
      {
         out[i].type    = smb_get32(buf + off + i * 12 + 4);
         out[i].name[0] = '\0';
      }
   off += count * 12;
   /* then the deferred strings: netname and remark per entry */
   for (i = 0; i < count; i++)
   {
      unsigned s2;
      for (s2 = 0; s2 < 2; s2++)
      {
         uint32_t actual;
         if (off + 12 > rlen)
            goto done;
         actual = smb_get32(buf + off + 8);
         off   += 12;
         if (actual > 512 || off + actual * 2 > rlen)
            goto done;
         if (s2 == 0 && i < max)
            rsmb_utf8(buf + off, actual * 2, out[i].name, sizeof(out[i].name));
         off += actual * 2;
         if (off & 3)
            off += 4 - (off & 3);
      }
   }
   ret = (int)count;
done:
   free(buf);
   rsmb_close(c, pipe);
   return ret;
}
