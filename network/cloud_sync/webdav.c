/*  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <compat/strl.h>
#include <encodings/base64.h>
#include <features/features_cpu.h>
#include <array/array_storage.h>
#include <lrc_hash.h>
#include <file/file_path.h>
#include <net/net_http.h>
#include <time/rtime.h>
#include <string/stdstring.h>
#include <formats/rxml.h>
#include <streams/file_stream.h>
#ifdef HAVE_CRYPTO
#include <crypto/kdf.h>
#endif

#include "../cloud_sync_driver.h"
#include "../cloud_sync_note.h"
#include "../../retroarch.h"
#include "../../tasks/tasks_internal.h"
#include "../../tasks/task_file_transfer.h"
#include "../../verbosity.h"

/* An upload in pieces: webdav_chunks_send() */
enum webdav_chunks_step
{
   WEBDAV_CHUNKS_MAKE = 0,   /* their collection, or a file of one byte */
   WEBDAV_CHUNKS_TRY,        /* a second byte for that */
   WEBDAV_CHUNKS_LOOK,       /* at how large it is */
   WEBDAV_CHUNKS_PUT,
   WEBDAV_CHUNKS_JOIN,
   WEBDAV_CHUNKS_DROP
};

typedef struct
{
   enum webdav_chunks_step step;
   char     id[40];          /* the collection, one of this upload's own */
   MD5_CTX  before;          /* of the pieces that are there */
   int64_t  len;             /* the file's */
   int64_t  unit;            /* the least a piece is */
   int64_t  pos;             /* in the one being sent */
   retro_time_t since;       /* it was asked for */
   unsigned count;           /* the file's units, */
   unsigned at;              /* those that are there, */
   unsigned units;           /* and those of the piece being sent */
   unsigned tries;           /* of this request, that got no answer */
   bool     resumed;         /* begun by an earlier sync */
   bool     cut;             /* sent whole it was cut off */
   bool     ranges;          /* they are written into one file */
   bool     tried;           /* which the server can do */
} webdav_chunks_t;

typedef struct
{
   char path[PATH_MAX_LENGTH];
   /* Where a download goes, or the URL a backup does */
   char file[PATH_MAX_LENGTH];
   /* Of the request being made, for as long as that takes: here and not in
    * the frames of what makes it */
   char url[PATH_MAX_LENGTH];
   char headers[768];
   cloud_sync_complete_handler_t cb;
   void *user_data;
   RFILE *rfile;
   cloud_sync_version_t *version;
   /* Of a download as it comes, or an upload as it goes */
   MD5_CTX md5;
   /* It goes on from what an earlier one left, which is not in md5 */
   bool resumed;
   /* Backup names the server has refused as taken */
   unsigned taken;
   /* Set once this request has been retried with fresh credentials;
    * see webdav_retry_auth(). */
   bool reauthed;
   /* The collection it goes to is taken to be there: webdav_guess() */
   bool guessed;
   /* Where it has got to with trying the server: webdav_trial() */
   enum cloud_sync_trial trial;
   webdav_chunks_t *chunks;
   /* Sent whole it was cut off, by this sync */
   bool whole_lost;
} webdav_cb_state_t;

/* A walk of the server's collections for the files it has */
typedef struct
{
   cloud_sync_complete_handler_t cb;
   void   *user_data;
   RFILE  *out;
   /* The collections, each relative and ending in a slash but for the
    * sync's own, which is the first and empty; up to dirs_at are read */
   char  **dirs;
   size_t  dirs_count;
   size_t  dirs_cap;
   size_t  dirs_at;
   /* The decoded path of the sync's own collection, with its slash */
   size_t  base_len;
   char    base[PATH_MAX_LENGTH];
   char    file[PATH_MAX_LENGTH];
   /* The URL asked for, then each path of the answer */
   char    scratch[PATH_MAX_LENGTH];
   char    headers[1024];
   bool    reauthed;
} webdav_list_state_t;

#define WEBDAV_NOTE_PREFIX "cloud_sync_webdav-"

/* More collections than a sync's directories could hold is a server
 * that leads in circles */
#define WEBDAV_LIST_DIRS 8192

typedef void (*webdav_mkdir_cb_t)(bool success, webdav_cb_state_t *state);

typedef struct webdav_mkdir_state
{
   char url[PATH_MAX_LENGTH];
   char *last_slash;
   webdav_mkdir_cb_t cb;
   webdav_cb_state_t *cb_st;
   /* The next in the list this one is in: webdav_state_t's mkdirs, or
    * another's waiters */
   struct webdav_mkdir_state *next;
   /* Those that need the collection this one has asked for */
   struct webdav_mkdir_state *waiters;
   char post_slash;
   bool reauthed;
} webdav_mkdir_state_t;

/* TODO: all of this HTTP auth stuff should
 * probably live in libretro-common/net? */
typedef struct
{
   char url[PATH_MAX_LENGTH];

   /* Collections this sync has already created on the server. */
   struct retro_array_size urls_size;
   struct retro_array_size offsets_size;
   char *dir_urls;
   uint32_t *dir_offsets; /* Sorted by URL, bytewise and case-sensitive. */
   /* The MKCOLs in flight */
   webdav_mkdir_state_t *mkdirs;

   bool basic;
   char *basic_auth_header;
   /* The last Digest header built; reused, grown only when too small */
   char *digest_header;
   size_t digest_header_cap;

   char *ha1hash;
   char *realm;
   char *nonce;
   char *algo;
   char *opaque;
   unsigned nc;
   char cnonce[33];
   bool qop_auth;
   bool dav_verified;
   /* It has no OPTIONS to say so with, as nginx's own WebDAV module */
   bool dav_unsaid;
   /* A collection taken to be there was not */
   bool guess_missed;
   enum cloud_sync_refuses refuses;
   /* Uploads of this sync that are new to the server */
   unsigned news;
   /* It takes no uploads in pieces after all */
   bool no_chunks;
   /* It writes a part of a file where that belongs */
   bool ranges;
   char notes[PATH_MAX_LENGTH];  /* where uploads cut off are noted */
} webdav_state_t;

static webdav_state_t webdav_driver_st;

/* The settings, as cloud_sync_capture() found them. A request made late in a
 * sync goes to the account it began with. */
static struct
{
   char url[sizeof(((settings_t*)0)->arrays.webdav_url)];
   char username[sizeof(((settings_t*)0)->arrays.webdav_username)];
   char password[sizeof(((settings_t*)0)->arrays.webdav_password)];
} webdav_set;

static void webdav_sync_capture(void)
{
   settings_t *settings = config_get_ptr();
   strlcpy(webdav_set.url, settings->arrays.webdav_url,
         sizeof(webdav_set.url));
   strlcpy(webdav_set.username, settings->arrays.webdav_username,
         sizeof(webdav_set.username));
   strlcpy(webdav_set.password, settings->arrays.webdav_password,
         sizeof(webdav_set.password));
}

webdav_state_t *webdav_state_get_ptr(void)
{
   return &webdav_driver_st;
}

/* Encode the configured collection URL and the file path separately.
 * A '#' in a save filename must be sent as %23, not as a URL fragment. */
static bool webdav_url_for_path(char *url, size_t len, const char *path,
      size_t *base_len)
{
   size_t _len;

   /* Both encoded straight into @url */
   net_http_urlencode_full(url, webdav_state_get_ptr()->url, len);
   if ((_len = strlen(url)) + 1 >= len)
      return false;
   if (base_len)
      *base_len = _len;
   if (_len && url[_len - 1] != '/')
   {
      url[_len++] = '/';
      url[_len]   = '\0';
   }
   return net_http_urlencode_to(url + _len, len - _len, path) < len - _len;
}

static char *webdav_create_basic_auth(void)
{
   static const char prefix[] = "Authorization: Basic ";
   int         flen;
   int         plain_len;
   char       *base64auth;
   char       *header;
   char        userpass[sizeof(webdav_set.username)
                       + sizeof(webdav_set.password)];
   size_t      header_len;
   size_t      prefix_len = sizeof(prefix) - 1;

   plain_len = snprintf(userpass, sizeof(userpass), "%s:%s",
         webdav_set.username, webdav_set.password);
   if (plain_len < 0 || (size_t)plain_len >= sizeof(userpass))
      return NULL;

   base64auth = base64(userpass, plain_len, &flen);
   if (!base64auth)
      return NULL;

   header_len = prefix_len + (size_t)flen;
   header     = (char*)malloc(header_len + 3);
   if (!header)
   {
      free(base64auth);
      return NULL;
   }

   memcpy(header, prefix, prefix_len);
   memcpy(header + prefix_len, base64auth, (size_t)flen);
   free(base64auth);
   header[header_len++] = '\r';
   header[header_len++] = '\n';
   header[header_len]   = '\0';
   return header;
}

static void webdav_cleanup_digest(void)
{
   webdav_state_t *webdav_st = webdav_state_get_ptr();

   if (webdav_st->ha1hash)
      free(webdav_st->ha1hash);
   webdav_st->ha1hash = NULL;

   if (webdav_st->realm)
      free(webdav_st->realm);
   webdav_st->realm = NULL;

   if (webdav_st->nonce)
      free(webdav_st->nonce);
   webdav_st->nonce = NULL;

   if (webdav_st->algo)
      free(webdav_st->algo);
   webdav_st->algo = NULL;

   if (webdav_st->opaque)
      free(webdav_st->opaque);
   webdav_st->opaque = NULL;

   webdav_st->cnonce[0] = '\0';

   free(webdav_st->digest_header);
   webdav_st->digest_header     = NULL;
   webdav_st->digest_header_cap = 0;

   webdav_st->qop_auth = false;
   webdav_st->nc = 1;
}

/* A new client nonce for each challenge, as 32 hex digits. The cnonce
 * is the client's own input to the digest: with a fixed one, a hostile
 * server (or anyone in the middle of plain HTTP) picks every other input
 * and can test password guesses against tables computed in advance.
 * From the platform entropy source where the crypto library has one,
 * otherwise from the microsecond clock and a counter, which still
 * differs per challenge but is not unpredictable. */
static void webdav_create_cnonce(char *out)
{
   static unsigned counter = 0;
   unsigned char   bytes[16];
   size_t          i;
#ifdef HAVE_CRYPTO
   if (crypto_random_bytes(bytes, sizeof(bytes)) != 0)
#endif
   {
      MD5_CTX  md5;
      retro_time_t now = cpu_features_get_time_usec();
      counter++;
      MD5_Init(&md5);
      MD5_Update(&md5, &now, sizeof(now));
      MD5_Update(&md5, &counter, sizeof(counter));
      MD5_Final(bytes, &md5);
   }
   for (i = 0; i < sizeof(bytes); i++)
      snprintf(out + i * 2, 3, "%02x", bytes[i]);
}

/* @md5 finished, as 32 lowercase hex digits and a NUL in @out. */
static void webdav_md5_hex(MD5_CTX *md5, char *out)
{
   static const char hex[] = "0123456789abcdef";
   unsigned char     digest[16];
   unsigned          i;

   MD5_Final(digest, md5);
   for (i = 0; i < 16; i++)
   {
      out[i * 2]     = hex[digest[i] >> 4];
      out[i * 2 + 1] = hex[digest[i] & 15];
   }
   out[32] = '\0';
}

static char *webdav_create_ha1_hash(char *user, char *realm, char *pass)
{
   MD5_CTX md5;
   char *hash = (char*)malloc(33);

   if (!hash)
      return NULL;

   MD5_Init(&md5);
   MD5_Update(&md5, user, (unsigned long)strlen(user));
   MD5_Update(&md5, ":", 1);
   MD5_Update(&md5, realm, (unsigned long)strlen(realm));
   MD5_Update(&md5, ":", 1);
   MD5_Update(&md5, pass, (unsigned long)strlen(pass));
   webdav_md5_hex(&md5, hash);

   return hash;
}

/* The quoted value starting at @p (just past its opening quote), as a
 * new string replacing *@out, its backslash escapes undone.  Returns the
 * position after the closing quote, or NULL when there is no closing
 * quote or no memory. */
static const char *webdav_digest_quoted(const char *p, char **out)
{
   size_t      n = 0;
   const char *q;
   char       *v;

   for (q = p; *q && *q != '"'; q++)
      if (*q == '\\' && q[1])
         q++;
   if (!*q)
      return NULL;
   if (!(v = (char*)malloc((size_t)(q - p) + 1)))
      return NULL;
   for (; p < q; p++)
   {
      if (*p == '\\')
         p++;
      v[n++] = *p;
   }
   v[n] = '\0';
   free(*out);
   *out = v;
   return q + 1;
}

/* @name, @v as a quoted string and a comma, at @s, which has room for
 * twice @v and the rest.  Returns the end. */
static char *webdav_digest_put(char *s, const char *name, const char *v)
{
   size_t n = strlen(name);

   memcpy(s, name, n);
   s   += n;
   *s++ = '=';
   *s++ = '"';
   for (; *v; v++)
   {
      if (*v == '"' || *v == '\\')
         *s++ = '\\';
      *s++ = *v;
   }
   *s++ = '"';
   *s++ = ',';
   *s++ = ' ';
   return s;
}

/* Parse a "WWW-Authenticate: Digest ..." challenge into webdav_st.  The
 * challenge comes from the server, so every scan is bounded by the end
 * of the line: a value with no closing quote used to reach strchr() ==
 * NULL and crash on the length computed from it, and an unknown
 * unquoted parameter at the end of the line was skipped by a loop that
 * never looked for the terminator and read on past it. */
static bool webdav_create_digest_auth(const char *digest)
{
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   const char     *ptr       = digest + (sizeof("WWW-Authenticate: Digest")-1);

   if (!*webdav_set.username && !*webdav_set.password)
      return false;

   webdav_cleanup_digest();

   for (;;)
   {
      while (*ptr == ' ' || *ptr == '\t' || *ptr == '\r' || *ptr == '\n' || *ptr == ',')
         ++ptr;

      if (!*ptr)
         break;

      if (string_starts_with(ptr, "realm=\""))
      {
         if (!(ptr = webdav_digest_quoted(ptr + STRLEN_CONST("realm=\""),
                     &webdav_st->realm)))
            return false;
         free(webdav_st->ha1hash);
         webdav_st->ha1hash = webdav_create_ha1_hash(
               webdav_set.username, webdav_st->realm,
               webdav_set.password);
      }
      else if (string_starts_with(ptr, "qop=\""))
      {
         const char *tail;
         ptr += STRLEN_CONST("qop=\"");
         if (!(tail = strchr(ptr, '"')))
            return false;
         /* Any member of the list equal to "auth". */
         while (ptr < tail)
         {
            const char *e = ptr;
            while (e < tail && *e != ',')
               e++;
            while (ptr < e && (*ptr == ' ' || *ptr == '\t'))
               ptr++;
            if (e - ptr == 4 && !strncmp(ptr, "auth", 4))
               webdav_st->qop_auth = true;
            ptr = (e < tail) ? e + 1 : e;
         }
         /* not even going to try for auth-int, sorry */
         if (!webdav_st->qop_auth)
            return false;
         ptr = tail + 1;
      }
      else if (string_starts_with(ptr, "qop=auth")
            && (!ptr[8] || ptr[8] == ',' || ptr[8] == ' ' || ptr[8] == '\t'))
      {
         webdav_st->qop_auth = true;
         ptr                += STRLEN_CONST("qop=auth");
      }
      else if (string_starts_with(ptr, "nonce=\""))
      {
         if (!(ptr = webdav_digest_quoted(ptr + STRLEN_CONST("nonce=\""),
                     &webdav_st->nonce)))
            return false;
      }
      else if (string_starts_with(ptr, "opaque=\""))
      {
         if (!(ptr = webdav_digest_quoted(ptr + STRLEN_CONST("opaque=\""),
                     &webdav_st->opaque)))
            return false;
      }
      else if (string_starts_with(ptr, "algorithm=\""))
      {
         if (!(ptr = webdav_digest_quoted(ptr + STRLEN_CONST("algorithm=\""),
                     &webdav_st->algo)))
            return false;
      }
      else if (string_starts_with(ptr, "algorithm="))
      {
         const char *e;
         size_t      n;
         ptr += STRLEN_CONST("algorithm=");
         for (e = ptr; *e && *e != ',' && *e != ' ' && *e != '\t'; e++) { }
         n = (size_t)(e - ptr);
         free(webdav_st->algo);
         if (!(webdav_st->algo = (char*)malloc(n + 1)))
            return false;
         memcpy(webdav_st->algo, ptr, n);
         webdav_st->algo[n] = '\0';
         ptr = e;
      }
      else
      {
         /* Unknown parameter: name=value or name="value", skipped. */
         while (*ptr && *ptr != '=' && *ptr != ',')
            ptr++;
         if (*ptr == '=')
         {
            ptr++;
            if (*ptr == '"')
            {
               if (!(ptr = strchr(ptr + 1, '"')))
                  return false;
               ptr++;
            }
            else
               while (*ptr && *ptr != ',')
                  ptr++;
         }
      }
   }

   if (!webdav_st->ha1hash || !webdav_st->nonce)
      return false;

   /* MD5 is all that is answered here.  A server that also offers
    * SHA-256 sends a challenge for each (RFC 7616 3.7), often that one
    * first: refused, the next one is looked at. */
   if (      webdav_st->algo
         && !string_is_equal_noncase(webdav_st->algo, "MD5")
         && !string_is_equal_noncase(webdav_st->algo, "MD5-sess"))
   {
      RARCH_DBG("[webdav] Digest algorithm %s is not supported.\n", webdav_st->algo);
      return false;
   }

   webdav_create_cnonce(webdav_st->cnonce);
   webdav_st->basic = false;

   return true;
}

static bool webdav_digest_sess(const webdav_state_t *webdav_st)
{
   return webdav_st->algo
       && string_is_equal_noncase(webdav_st->algo, "MD5-sess");
}

static void webdav_create_ha1(char *out)
{
   MD5_CTX         md5;
   webdav_state_t *webdav_st = webdav_state_get_ptr();

   if (!webdav_digest_sess(webdav_st))
   {
      memcpy(out, webdav_st->ha1hash, 33);
      return;
   }

   MD5_Init(&md5);
   MD5_Update(&md5, webdav_st->ha1hash, 32);
   MD5_Update(&md5, ":", 1);
   MD5_Update(&md5, webdav_st->nonce, (unsigned long)strlen(webdav_st->nonce));
   MD5_Update(&md5, ":", 1);
   MD5_Update(&md5, webdav_st->cnonce, (unsigned long)strlen(webdav_st->cnonce));
   webdav_md5_hex(&md5, out);
}

static void webdav_create_ha2(const char *method, const char *path,
      char *out)
{
   MD5_CTX md5;

   /* no attempt at supporting auth-int, everything else uses this */
   MD5_Init(&md5);
   MD5_Update(&md5, method, (unsigned long)strlen(method));
   MD5_Update(&md5, ":", 1);
   MD5_Update(&md5, path, (unsigned long)strlen(path));
   webdav_md5_hex(&md5, out);
}

static void webdav_create_digest_response(const char *method,
      const char *path, char *out)
{
   MD5_CTX         md5;
   char            ha1[33];
   char            ha2[33];
   webdav_state_t *webdav_st = webdav_state_get_ptr();

   webdav_create_ha1(ha1);
   webdav_create_ha2(method, path, ha2);

   MD5_Init(&md5);
   MD5_Update(&md5, ha1, 32);
   MD5_Update(&md5, ":", 1);
   MD5_Update(&md5, webdav_st->nonce, (unsigned long)strlen(webdav_st->nonce));
   if (webdav_st->qop_auth)
   {
      char nonceCount[10];
      snprintf(nonceCount, sizeof(nonceCount), "%08x", webdav_st->nc);
      MD5_Update(&md5, ":", 1);
      MD5_Update(&md5, nonceCount, (unsigned long)strlen(nonceCount));
      MD5_Update(&md5, ":", 1);
      MD5_Update(&md5, webdav_st->cnonce, (unsigned long)strlen(webdav_st->cnonce));
      MD5_Update(&md5, ":", 1);
      MD5_Update(&md5, "auth", (sizeof("auth")-1));
   }
   MD5_Update(&md5, ":", 1);
   MD5_Update(&md5, ha2, 32);
   webdav_md5_hex(&md5, out);
}

/* Built in webdav_st->digest_header, valid until the next call */
static const char *webdav_create_digest_auth_header(const char *method,
      const char *url)
{
   char response[33];
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   char           *header    = NULL;
   char           *s         = NULL;
   const char     *path      = url;
   int             count     = 0;
   size_t          total     = 0;

   /* The cnonce is written only once a challenge has been accepted.  A
    * rejected one leaves it empty, with realm and nonce possibly NULL,
    * and basic auth stays off once any challenge has been accepted. */
   if (!webdav_st->cnonce[0])
      return NULL;

   /* Skip scheme and host to get at the path.  strchr() returns NULL
    * once the slashes run out, which happens for a URL that is only a
    * scheme, so check before stepping past it again. */
   do
   {
      path++;
      if (!(path = strchr(path, '/')))
         return NULL;
      count++;
   } while (count < 3);

   webdav_create_digest_response(method, path, response);

   /* Every quoted value at its longest, each character escaped; 256 is
    * for the names, the punctuation and the values of fixed length. */
   total = 256 + strlen(path) + 2 * (strlen(webdav_set.username)
         + strlen(webdav_st->realm) + strlen(webdav_st->nonce)
         + (webdav_st->opaque ? strlen(webdav_st->opaque) : 0));
   if (total > webdav_st->digest_header_cap)
   {
      if (!(header = (char*)realloc(webdav_st->digest_header, total)))
         return NULL;
      webdav_st->digest_header     = header;
      webdav_st->digest_header_cap = total;
   }
   header = webdav_st->digest_header;
   s      = header + strlcpy_lit(header, "Authorization: Digest ", total);
   s      = webdav_digest_put(s, "username", webdav_set.username);
   s      = webdav_digest_put(s, "realm",    webdav_st->realm);
   s      = webdav_digest_put(s, "nonce",    webdav_st->nonce);
   s      = webdav_digest_put(s, "uri",      path);
   /* algorithm, qop and nc are sent bare, and nc, cnonce and qop only to
    * a server that asked for qop (RFC 7616 3.4). Without the algorithm,
    * MD5-sess is checked as MD5 and refused. */
   if (webdav_st->algo)
      s += snprintf(s, 32, "algorithm=%s, ",
            webdav_digest_sess(webdav_st) ? "MD5-sess" : "MD5");
   if (webdav_st->qop_auth || webdav_digest_sess(webdav_st))
      s  = webdav_digest_put(s, "cnonce", webdav_st->cnonce);
   if (webdav_st->qop_auth)
      s += snprintf(s, 32, "qop=auth, nc=%08x, ", webdav_st->nc++);
   if (webdav_st->opaque)
      s  = webdav_digest_put(s, "opaque", webdav_st->opaque);
   snprintf(s, 64, "response=\"%s\"\r\n", response);
   return header;
}

/* Borrowed: valid until the next call or the end of the sync */
static const char *webdav_get_auth_header(const char *method,
      const char *url)
{
   webdav_state_t *webdav_st = webdav_state_get_ptr();

   if (!*webdav_set.username && !*webdav_set.password)
      return NULL;

   if (webdav_st->basic)
   {
      if (!webdav_st->basic_auth_header)
         webdav_st->basic_auth_header = webdav_create_basic_auth();
      return webdav_st->basic_auth_header;
   }

   return webdav_create_digest_auth_header(method, url);
}

/* What @data says of the version of a file read or written: its ETag,
 * or that there is none (@missing). A weak ETag is no use: If-Match never
 * matches one. */
static void webdav_version_seen(cloud_sync_version_t *v,
      const http_transfer_data_t *data, bool ok, bool missing)
{
   const char *etag;

   if (!v)
      return;
   etag       = ok && data && !missing
      ? net_http_header_value(data->headers, "ETag") : NULL;
   v->known   = false;
   v->etag[0] = '\0';
   if (ok && missing)
      v->known = true;
   else if (etag && *etag == '"' && strlcpy(v->etag, etag, sizeof(v->etag)) < sizeof(v->etag))
      v->known = true;
   else
      v->etag[0] = '\0';
}

/* "If-Match" for the version to replace, "If-None-Match: *" when there
 * must be no file, nothing when it is not known. */
static size_t webdav_version_condition(const cloud_sync_version_t *v,
      char *s, size_t len)
{
   s[0] = '\0';
   if (!v || !v->known)
      return 0;
   if (!v->etag[0])
      return strlcpy(s, "If-None-Match: *\r\n", len);
   return (size_t)snprintf(s, len, "If-Match: %s\r\n", v->etag);
}

/* @auth_header with the condition that the request replaces @v, or
 * removes it (@removes: only a version there is to remove): in @buf where
 * it fits, in *@owned, to be freed, where it does not. False when out of
 * memory: the request is not to be made without it. */
static bool webdav_conditional(const char **headers, const char *auth_header,
      const cloud_sync_version_t *v, bool removes,
      char *buf, size_t len, char **owned)
{
   char   condition[200];
   size_t auth_len, cond_len;

   *owned   = NULL;
   *headers = auth_header;
   if (removes && !(v && v->known && v->etag[0]))
      return true;
   if (!(cond_len = webdav_version_condition(v, condition, sizeof(condition))))
      return true;
   auth_len = auth_header ? strlen(auth_header) : 0;
   if (     auth_len + cond_len >= len
         && !(buf = *owned = (char*)malloc(auth_len + cond_len + 1)))
      return false;
   memcpy(buf, auth_header ? auth_header : "", auth_len);
   memcpy(buf + auth_len, condition, cond_len + 1);
   *headers = buf;
   return true;
}

static void webdav_log_http_failure(const char *path,
      http_transfer_data_t *data, const char *err)
{
    const char *h;
    size_t _len = 0;
    /* Cloud sync runs several transfers at once, so one RARCH_WARN per
     * header interleaves with the other tasks' output and produces logs
     * with lines spliced into each other.  Build the whole report first
     * and emit it in a single write. */
    char report[2048];

    _len  = snprintf(report, sizeof(report), "[webdav] Failed: %s: HTTP %d",
          path, data->status);
    /* No status means the transport failed before the server answered;
     * the task's error names the stage (and the TLS code, if any),
     * which is the only clue a log on a console will carry. */
    if (data->status < 0 && err && *err && _len < sizeof(report) - 1)
       _len += snprintf(report + _len, sizeof(report) - _len, " (%s)", err);
    for (h = net_http_header_next(data->headers, NULL); h;
          h = net_http_header_next(data->headers, h))
    {
       if (_len >= sizeof(report) - 1)
          break;
       report[_len++] = '\n';
       _len += strlcpy(report + _len, h, sizeof(report) - _len);
    }
    RARCH_WARN("%s\n", report);
    if (data->silent)
       cloud_sync_silent();
    else if (data->status > 0)
       cloud_sync_heard();
    /* The buffer returned by net_http_data() is sized exactly to
     * data->len -- net_http.c shrinks response->data with
     * realloc(p, response->len) on transition to P_DONE.  Writing a
     * NUL at data->data[data->len] is therefore a one-byte heap
     * overflow that corrupts the next chunk's metadata; glibc later
     * aborts in malloc_printerr from an unrelated free() (typically
     * the next task_http_transfer_cleanup at startup when cloud
     * sync issues many requests in quick succession).  Print with
     * an explicit length instead of relying on NUL-termination. */
    if (data->data)
        RARCH_WARN("%.*s\n", (int)data->len, (const char*)data->data);
}

static bool webdav_needs_reauth(http_transfer_data_t *data)
{
   const char *h;

   if (!data || data->status != 401 || !data->headers)
      return false;

   for (h = net_http_header_next(data->headers, NULL); h;
         h = net_http_header_next(data->headers, h))
   {
      /* Header names are case-insensitive (RFC 9110 5.1), and the
       * emscripten backend gets them from the browser, which
       * lower-cases them.  The offset skipped by
       * webdav_create_digest_auth() below is a fixed length, so
       * matching case-insensitively here stays correct. */
      if (!string_starts_with_case_insensitive(h,
               "WWW-Authenticate: Digest "))
         continue;

      RARCH_DBG("[webdav] Found WWW-Authenticate: Digest header\n");
      if (webdav_create_digest_auth(h))
         return true;
      RARCH_WARN("[webdav] Failure creating WWW-Authenticate: Digest header\n");
   }

   return false;
}

/* The file to remove is not on the server: it is as removed as asked.
 * Reported as a failure, it would be asked for at every sync. */
static bool webdav_already_gone(const http_transfer_data_t *data)
{
   return data && (data->status == 404 || data->status == 410);
}

/* Whether to retry a request the server answered with a Digest
 * challenge.  One retry per request: that covers a stale nonce and a
 * request that met the challenge first.  A second challenge means the
 * server rejected the credentials themselves, and retrying again would
 * only meet it again - with a wrong password the server answers every
 * attempt that way, which used to loop the request forever. */
static bool webdav_retry_auth(http_transfer_data_t *data, bool *reauthed)
{
   if (!webdav_needs_reauth(data))
      return false;
   if (*reauthed)
   {
      RARCH_ERR("[webdav] The server rejected the credentials. Check the WebDAV username and password.\n");
      return false;
   }
   *reauthed = true;
   return true;
}

/* RFC 9110 5.6.1.2: the Allow header is a comma-separated list of
 * method tokens describing what the *target resource* supports. Match
 * whole tokens so that a method merely containing another's name
 * cannot be mistaken for it. */
static bool webdav_allow_lists_method(const char *allow, const char *method)
{
   const char *p = allow;
   size_t _len   = strlen(method);

   while (*p)
   {
      const char *tok;

      while (*p == ' ' || *p == '\t' || *p == ',')
         p++;
      tok = p;
      while (*p && *p != ',' && *p != ' ' && *p != '\t')
         p++;
      if (     (size_t)(p - tok) == _len
            && string_starts_with_case_insensitive(tok, method))
         return true;
   }

   return false;
}

/* Inspects the response to the OPTIONS request cloud sync opens with.
 *
 * The URL cloud sync is given is a collection, and Allow describes the
 * collection itself: PUT is not defined on one (RFC 4918 9.7.1), so a
 * correct server may well leave it out and its absence says nothing
 * about the endpoint. What separates a WebDAV server from a plain HTTP
 * server that answers OPTIONS is the DAV header it announces itself
 * with (RFC 4918 10.1), and failing that, whether it offers any method
 * only WebDAV defines. */
static void webdav_check_options(http_transfer_data_t *data,
      bool *dav, bool *allow_seen, bool *allow_dav_method)
{
   const char *hdr;

   for (hdr = net_http_header_next(data->headers, NULL); hdr;
         hdr = net_http_header_next(data->headers, hdr))
   {

      if (string_starts_with_case_insensitive(hdr, "DAV:"))
         *dav = true;
      else if (string_starts_with_case_insensitive(hdr, "Allow:"))
      {
         const char *allow = hdr + STRLEN_CONST("Allow:");

         *allow_seen = true;
         if (     webdav_allow_lists_method(allow, "PROPFIND")
               || webdav_allow_lists_method(allow, "MKCOL")
               || webdav_allow_lists_method(allow, "PROPPATCH"))
            *allow_dav_method = true;
      }
   }
}

static void webdav_chunks_old(const char *key, const char *text);

static void webdav_stat_cb(retro_task_t *task, void *task_data, void *user_data, const char *err)
{
   webdav_state_t       *webdav_st    = webdav_state_get_ptr();
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;
   bool                  success      = (data && data->status >= 200 && data->status < 300);

   if (!webdav_cb_st)
      return;

   if (!data)
      RARCH_WARN("[webdav] Did not get data for stat, is the server down?\n");

   if (webdav_retry_auth(data, &webdav_cb_st->reauthed))
   {
      const char *auth_header = webdav_get_auth_header("OPTIONS", webdav_st->url);

      /* With no credentials configured there is nothing new to put in
       * the retry, so repeating the request would meet the same
       * challenge for as long as the server keeps issuing it. */
      if (auth_header)
      {
         /* A request that cannot start has no callback of its own */
         if (!task_push_webdav_stat(webdav_st->url, true, auth_header, webdav_stat_cb, webdav_cb_st))
            webdav_stat_cb(NULL, NULL, webdav_cb_st, NULL);
         return;
      }

      RARCH_ERR("[webdav] %s asks for authentication, but no username or password is configured.\n",
            webdav_st->url);
   }

   /* nginx's own WebDAV module takes PUT, DELETE, MKCOL and MOVE, all
    * that is needed here, and answers OPTIONS 405 */
   if (data && (data->status == 405 || data->status == 501))
   {
      RARCH_WARN("[webdav] %s has no OPTIONS (HTTP %d), so it may not be a WebDAV endpoint. Continuing anyway.\n",
            webdav_st->url, data->status);
      cloud_sync_heard();
      webdav_st->dav_unsaid = true;
      success               = true;
   }
   else if (!success && data)
       webdav_log_http_failure(webdav_st->url, data, err);
   else if (success)
   {
      bool dav              = false;
      bool allow_seen       = false;
      bool allow_dav_method = false;

      cloud_sync_heard();
      webdav_check_options(data, &dav, &allow_seen, &allow_dav_method);

      /* A server that answers OPTIONS with neither the DAV header nor
       * a single WebDAV method in Allow is an ordinary HTTP server,
       * and it will refuse the first PUT far too late to tell the user
       * anything useful. Anything that shows either one is taken at
       * its word; PUT's absence from a collection's Allow means
       * nothing (RFC 4918 9.7.1) and is not consulted. */
      webdav_st->dav_verified = dav || allow_dav_method;

      if (webdav_st->dav_verified)
      {
         if (!dav)
            RARCH_WARN("[webdav] %s did not return a DAV header, but offers WebDAV methods. Continuing.\n",
                  webdav_st->url);
      }
      else if (allow_seen)
      {
         RARCH_ERR("[webdav] %s answers OPTIONS but offers no WebDAV method, so it is not a WebDAV endpoint. Check the URL: providers commonly serve WebDAV over https only, on a dedicated host.\n",
               webdav_st->url);
         success = false;
      }
      else
         RARCH_WARN("[webdav] %s returned neither a DAV header nor an Allow header, so it may not be a WebDAV endpoint. Continuing anyway.\n",
               webdav_st->url);
   }

   if (success)
      cloud_sync_note_old(webdav_st->notes, WEBDAV_NOTE_PREFIX, webdav_chunks_old);
   webdav_cb_st->cb(webdav_cb_st->user_data, NULL, success, NULL);
   free(webdav_cb_st);
}

static void webdav_dirs_free(webdav_state_t *webdav_st)
{
   RETRO_ARRAY_FREE(webdav_st->dir_urls, webdav_st->urls_size);
   RETRO_ARRAY_FREE(webdav_st->dir_offsets, webdav_st->offsets_size);
}

static bool webdav_sync_begin(cloud_sync_complete_handler_t cb, void *user_data)
{
   const char *auth_header;
   size_t _len                  = 0;
   settings_t        *settings  = config_get_ptr();
   const char        *url       = webdav_set.url;
   webdav_state_t    *webdav_st = webdav_state_get_ptr();

   if (!*url)
      return false;

#ifndef HAVE_SSL
   if (strncmp(url, "https", 5) == 0)
   {
      RARCH_ERR("[webdav] This build has no TLS support, so the https URL %s cannot be used.\n", url);
      return false;
   }
#endif
   /* TODO/FIXME: LOCK? */
   if (!strstr(url, "://"))
       _len += strlcpy_lit(webdav_st->url, "http://", (sizeof("http://")-1));
   strlcpy(webdav_st->url + _len, url, sizeof(webdav_st->url) - _len);
   fill_pathname_slash(webdav_st->url, sizeof(webdav_st->url));

   task_http_watch(webdav_st->url);

   /* A new sync knows nothing about the server's collections yet. */
   webdav_dirs_free(webdav_st);
   webdav_st->dav_verified = false;
   webdav_st->dav_unsaid   = false;
   webdav_st->guess_missed = false;
   webdav_st->refuses      = CLOUD_SYNC_REFUSES_UNTRIED;
   webdav_st->news         = 0;
   webdav_st->no_chunks    = false;
   webdav_st->ranges       = false;
   strlcpy(webdav_st->notes, settings->paths.directory_core_assets,
         sizeof(webdav_st->notes));

   /* URL/username/password may have changed, redo auth check */
   free(webdav_st->basic_auth_header);
   webdav_st->basic_auth_header = NULL;
   webdav_st->basic             = true;
   auth_header      = webdav_get_auth_header(NULL, NULL);

   {
      webdav_cb_state_t *webdav_cb_st = (webdav_cb_state_t*)calloc(1, sizeof(webdav_cb_state_t));

      if (!webdav_cb_st)
         return false;

      webdav_cb_st->cb        = cb;
      webdav_cb_st->user_data = user_data;

      /* An endpoint that wants no credentials still has to be probed.
       * The OPTIONS response is the only thing that establishes the
       * server speaks WebDAV, and MKCOL's 405 on a collection that is
       * already there (RFC 4918 9.3.1) is only forgiven once it has:
       * skipping the probe leaves every upload into an existing
       * directory failing on that 405. */
      if (!auth_header)
         RARCH_LOG("[webdav] No username or password configured for %s, continuing anonymously.\n",
               webdav_st->url);

      if (!task_push_webdav_stat(webdav_st->url, true, auth_header, webdav_stat_cb, webdav_cb_st))
      {
         RARCH_ERR("[webdav] Could not send a request to %s. Check the URL: it starts with http:// or https://.\n",
               webdav_st->url);
         free(webdav_cb_st);
         return false;
      }
   }

   return true;
}

static bool webdav_sync_end(cloud_sync_complete_handler_t cb, void *user_data)
{
   webdav_state_t *webdav_st = webdav_state_get_ptr();

   /* TODO/FIXME: UNLOCK? */

   if (webdav_st->basic_auth_header)
      free(webdav_st->basic_auth_header);
   webdav_st->basic_auth_header = NULL;

   webdav_dirs_free(webdav_st);

   webdav_cleanup_digest();

   cb(user_data, NULL, true, NULL);
   return true;
}

/* The MD5 of what went over, for the caller to have */
static void webdav_version_hashed(cloud_sync_version_t *v, MD5_CTX *md5)
{
   unsigned char digest[16];
   if (!v)
      return;
   MD5_Final(digest, md5);
   cloud_sync_md5_hex(v->md5, digest);
}

/* What a download writes, hashed as it is written: the caller would read
 * the file back for this otherwise. */
static void webdav_read_tap(void *tap_data, const void *data, size_t len)
{
   webdav_cb_state_t *st = (webdav_cb_state_t*)tap_data;
   if (data)
      MD5_Update(&st->md5, data, (unsigned long)len);
   else
   {
      MD5_Init(&st->md5);
      st->resumed = false;
   }
}

static void webdav_read_cb(retro_task_t *task, void *task_data, void *user_data, const char *err);

static void *webdav_read_push(webdav_cb_state_t *st, const char *headers)
{
   MD5_Init(&st->md5);
   st->resumed = st->version && st->version->keep && path_is_valid(st->file);
   if (st->version && st->version->keep)
      return task_push_http_download_partial_file(st->url, st->file, true,
            NULL, headers, st->version->known ? st->version->etag : NULL,
            webdav_read_tap, st, webdav_read_cb, st);
   return task_push_http_download_staged_file(st->url, st->file, true,
         NULL, headers, webdav_read_tap, st, webdav_read_cb, st);
}

static void webdav_read_cb(retro_task_t *task, void *task_data, void *user_data, const char *err)
{
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;
   RFILE                *file         = NULL;
   bool                  found        = (data
                                      && data->status >= 200
                                      && data->status < 300);
   bool                  success      = (found || (data && data->status == 404));

   if (!webdav_cb_st)
   {
      RARCH_WARN("[webdav] Missing cb data in read?\n");
      return;
   }

   if (!success && data)
       webdav_log_http_failure(webdav_cb_st->path, data, err);

   if (webdav_retry_auth(data, &webdav_cb_st->reauthed))
   {
      const char *auth_header;
      char       *url_encoded = webdav_cb_st->url;

      if (!webdav_url_for_path(url_encoded, sizeof(webdav_cb_st->url), webdav_cb_st->path, NULL))
      {
         webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, NULL);
         free(webdav_cb_st);
         return;
      }

      RARCH_DBG("[webdav] GET %s\n", url_encoded);
      auth_header = webdav_get_auth_header("GET", url_encoded);
      if (!webdav_read_push(webdav_cb_st, auth_header))
      {
         webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, NULL);
         free(webdav_cb_st);
      }
      return;
   }

   /* A body delimited only by the connection closing may have been
    * cut off; do not let it replace the local file. */
   if (found && !net_http_body_is_framed(data->headers))
   {
      RARCH_WARN("[webdav] %s: response body has no Content-Length or "
            "chunked framing; treating as failure.\n", webdav_cb_st->path);
      filestream_delete(webdav_cb_st->file);
      found   = false;
      success = false;
   }

   /* A found file always comes back as an open RFILE, even an empty
    * one, and a file that cannot be written locally is a failure.
    * That leaves success with no file meaning only one thing: the
    * server does not have it (404). */
   if (found)
   {
      /* The body went to the file as it arrived */
      if (!(file = filestream_open(webdav_cb_st->file,
                  RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
      {
         RARCH_WARN("[webdav] Could not open \"%s\".\n", webdav_cb_st->file);
         success = false;
      }
   }

   webdav_version_seen(webdav_cb_st->version, data, success, !found);
   if (file && (webdav_cb_st->resumed || data->pieced))
      webdav_cb_st->version->resumed = true;
   if (file && !webdav_cb_st->resumed)
      webdav_version_hashed(webdav_cb_st->version, &webdav_cb_st->md5);

   webdav_cb_st->cb(webdav_cb_st->user_data,
         webdav_cb_st->path, success, file);
   free(webdav_cb_st);
}

static bool webdav_read(const char *path, const char *file,
      cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   void              *t;
   const char        *auth_header;
   char              *url_encoded;
   webdav_cb_state_t *webdav_cb_st = (webdav_cb_state_t*)calloc(1, sizeof(webdav_cb_state_t));

   if (!webdav_cb_st || !webdav_url_for_path(webdav_cb_st->url, sizeof(webdav_cb_st->url), path, NULL))
   {
      free(webdav_cb_st);
      return false;
   }

   url_encoded             = webdav_cb_st->url;
   webdav_cb_st->cb        = cb;
   webdav_cb_st->user_data = user_data;
   webdav_cb_st->version   = version;
   strlcpy(webdav_cb_st->path, path, sizeof(webdav_cb_st->path));
   strlcpy(webdav_cb_st->file, file, sizeof(webdav_cb_st->file));

   RARCH_DBG("[webdav] GET %s\n", url_encoded);
   auth_header = webdav_get_auth_header("GET", url_encoded);
   /* Downloaded straight to the file, as it arrives */
   t = webdav_read_push(webdav_cb_st, auth_header);
   if (!t)
      free(webdav_cb_st);
   return (t != NULL);
}

/* On a miss, position is where the new URL belongs in the sorted index. */
static bool webdav_dir_find(const webdav_state_t *st, const char *url,
      size_t *position)
{
   size_t lo = 0, hi = st->offsets_size.count;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int cmp = strcmp(url, st->dir_urls + st->dir_offsets[mid]);
      if (cmp == 0)
         return true;
      if (cmp < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   if (position)
      *position = lo;
   return false;
}

static void webdav_dir_remember(const char *url)
{
   webdav_state_t *st = webdav_state_get_ptr();
   size_t pos, bytes = st->urls_size.count;
   size_t count = st->offsets_size.count;
   size_t len;

   if (webdav_dir_find(st, url, &pos))
      return;

   len = strlen(url) + 1;
   if (len > UINT32_MAX - bytes || len > SIZE_MAX - bytes ||
       count >= SIZE_MAX / sizeof(*st->dir_offsets))
      return;
   if (!RETRO_ARRAY_RESERVE(uint32_t, st->dir_offsets, st->offsets_size, count + 1) ||
       !RETRO_ARRAY_RESERVE(char, st->dir_urls, st->urls_size, bytes + len))
      return;
   st->urls_size.count = bytes + len;
   memcpy(st->dir_urls + bytes, url, len);
   st->offsets_size.count = count + 1;
   memmove(st->dir_offsets + pos + 1, st->dir_offsets + pos,
         (count - pos) * sizeof(*st->dir_offsets));
   st->dir_offsets[pos] = (uint32_t)bytes;
}

static void webdav_mkdir_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err);

/* Each upload walks the same directory prefixes and several uploads run
 * at once, so ask the server only for the collections this sync has not
 * created yet.  Task callbacks are retired on the main thread, so the
 * list needs no lock. */
static void webdav_mkdir_push(webdav_mkdir_state_t *webdav_mkdir_st)
{
   const char *auth_header;
   webdav_mkdir_state_t *st;
   webdav_state_t       *webdav_st = webdav_state_get_ptr();

   /* Each collection in the walk is a request of its own. */
   webdav_mkdir_st->reauthed = false;

   if (webdav_dir_find(webdav_state_get_ptr(), webdav_mkdir_st->url, NULL))
   {
      http_transfer_data_t data;
      memset(&data, 0, sizeof(data));
      data.status = 200;
      webdav_mkdir_cb(NULL, &data, webdav_mkdir_st, NULL);
      return;
   }

   /* One request per collection: several files in one directory are
    * uploaded at a time, and a server need not cope with the same
    * collection being made twice at once. */
   for (st = webdav_st->mkdirs; st; st = st->next)
      if (string_is_equal(st->url, webdav_mkdir_st->url))
      {
         webdav_mkdir_st->next = st->waiters;
         st->waiters           = webdav_mkdir_st;
         return;
      }
   webdav_mkdir_st->next = webdav_st->mkdirs;
   webdav_st->mkdirs     = webdav_mkdir_st;

   RARCH_DBG("[webdav] MKCOL %s\n", webdav_mkdir_st->url);
   auth_header = webdav_get_auth_header("MKCOL", webdav_mkdir_st->url);
   if (!task_push_webdav_mkdir(webdav_mkdir_st->url, true, auth_header,
         webdav_mkdir_cb, webdav_mkdir_st))
      webdav_mkdir_cb(NULL, NULL, webdav_mkdir_st, NULL);
}

/* The request @st waited for is through. Made, the collection is known
 * and they go on; otherwise the first of them asks for it again. */
static void webdav_mkdir_resume(webdav_mkdir_state_t *st)
{
   while (st)
   {
      webdav_mkdir_state_t *next = st->next;
      st->next                   = NULL;
      webdav_mkdir_push(st);
      st                         = next;
   }
}

static void webdav_mkdir_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   const char *auth_header;
   webdav_mkdir_state_t *webdav_mkdir_st = (webdav_mkdir_state_t *)user_data;
   http_transfer_data_t *data            = (http_transfer_data_t*)task_data;
   webdav_state_t       *webdav_st       = webdav_state_get_ptr();
   webdav_mkdir_state_t *waiters;
   webdav_mkdir_state_t **at;

   if (!webdav_mkdir_st)
      return;

   if (webdav_retry_auth(data, &webdav_mkdir_st->reauthed))
   {
      RARCH_DBG("[webdav] MKCOL %s\n", webdav_mkdir_st->url);
      auth_header = webdav_get_auth_header("MKCOL", webdav_mkdir_st->url);
      if (!task_push_webdav_mkdir(webdav_mkdir_st->url, true, auth_header, webdav_mkdir_cb, webdav_mkdir_st))
         webdav_mkdir_cb(NULL, NULL, webdav_mkdir_st, NULL);
      return;
   }

   /* No longer in flight */
   for (at = &webdav_st->mkdirs; *at; at = &(*at)->next)
      if (*at == webdav_mkdir_st)
      {
         *at = webdav_mkdir_st->next;
         break;
      }
   waiters                  = webdav_mkdir_st->waiters;
   webdav_mkdir_st->waiters = NULL;

   /* HTTP 405 on MKCOL means it's already there (RFC 4918 9.3.1) -- but
    * only on a server that implements MKCOL at all.  A plain HTTP server
    * answers 405 because it has never heard of the method, and treating
    * that as success walks the whole sync through to a pile of failed
    * PUTs. One that could not say which it is gets the benefit. */
   if (   !data
       || data->status < 200
       || (   data->status >= 400
           && !(data->status == 405
              && (webdav_st->dav_verified || webdav_st->dav_unsaid))))
   {
      if (data)
         webdav_log_http_failure(webdav_mkdir_st->url, data, err);
      else
         RARCH_WARN("[webdav] Could not mkdir %s\n", webdav_mkdir_st ? webdav_mkdir_st->url : "<unknown>");
      webdav_mkdir_st->cb(false, webdav_mkdir_st->cb_st);
      free(webdav_mkdir_st);
      /* What it waited for in vain, they need not each */
      while (waiters && data && data->silent)
      {
         webdav_mkdir_state_t *next = waiters->next;
         waiters->next              = NULL;
         webdav_mkdir_cb(NULL, data, waiters, err);
         waiters                    = next;
      }
      webdav_mkdir_resume(waiters);
      return;
   }

   /* url is truncated to the prefix that just came back, except on the
    * synthetic call webdav_ensure_dir() starts the walk with, where the
    * full path is still intact. */
   if (webdav_mkdir_st->last_slash && !webdav_mkdir_st->last_slash[1])
      webdav_dir_remember(webdav_mkdir_st->url);

   webdav_mkdir_st->last_slash[1] = webdav_mkdir_st->post_slash;
   webdav_mkdir_st->last_slash = strchr(webdav_mkdir_st->last_slash + 1, '/');
   if (webdav_mkdir_st->last_slash)
   {
      webdav_mkdir_st->post_slash    = webdav_mkdir_st->last_slash[1];
      webdav_mkdir_st->last_slash[1] = '\0';
      webdav_mkdir_push(webdav_mkdir_st);
   }
   else
   {
      RARCH_DBG("[webdav] MKCOL %s success\n", webdav_mkdir_st->url);
      webdav_mkdir_st->cb(true, webdav_mkdir_st->cb_st);
      free(webdav_mkdir_st);
   }
   webdav_mkdir_resume(waiters);
}

static void webdav_ensure_dir(const char *dir, webdav_mkdir_cb_t cb,
      webdav_cb_state_t *webdav_cb_st)
{
   size_t                 base_len;
   http_transfer_data_t   data;
   webdav_mkdir_state_t *webdav_mkdir_st = (webdav_mkdir_state_t *)malloc(sizeof(webdav_mkdir_state_t));

   if (!webdav_mkdir_st)
   {
      cb(false, webdav_cb_st);
      return;
   }
   if (!webdav_url_for_path(webdav_mkdir_st->url,
            sizeof(webdav_mkdir_st->url), dir, &base_len))
   {
      free(webdav_mkdir_st);
      cb(false, webdav_cb_st);
      return;
   }
   webdav_mkdir_st->last_slash = strchr(webdav_mkdir_st->url + base_len - 1, '/');
   webdav_mkdir_st->post_slash = webdav_mkdir_st->last_slash[1];
   webdav_mkdir_st->cb         = cb;
   webdav_mkdir_st->cb_st      = webdav_cb_st;
   webdav_mkdir_st->next       = NULL;
   webdav_mkdir_st->waiters    = NULL;
   webdav_mkdir_st->reauthed   = false;

   /* this is a recursive callback, set it up so it looks like it's still proceeding */
   data.status = 200;
   webdav_mkdir_cb(NULL, &data, webdav_mkdir_st, NULL);
}

/* A file the server has is in a collection, and most likely has one among
 * the backups: what is done with it is asked for without making those
 * first, a request each. */
static bool webdav_guess(const webdav_cb_state_t *webdav_cb_st)
{
   const cloud_sync_version_t *v = webdav_cb_st->version;
   return v && (!v->known || v->etag[0])
      && !webdav_state_get_ptr()->guess_missed;
}

/* Whether it has to be asked for again, the collections made. A server
 * without them need not say 409: what it says of anything else is not to
 * be believed either. */
static bool webdav_guess_missed(webdav_cb_state_t *webdav_cb_st,
      const http_transfer_data_t *data)
{
   if (     !webdav_cb_st->guessed || !data || data->status < 400
         || data->status == 401 || data->status == 412)
      return false;
   webdav_cb_st->guessed                = false;
   webdav_cb_st->reauthed               = false;
   webdav_state_get_ptr()->guess_missed = true;
   return true;
}

/* @cb once the collection of @webdav_cb_st's file is there, or the one
 * for its backup */
static void webdav_ensure_dir_of(webdav_cb_state_t *webdav_cb_st, bool backup,
      webdav_mkdir_cb_t cb)
{
   char   dir[DIR_MAX_LENGTH];
   size_t _len = backup ? strlcpy_lit(dir, "deleted/", sizeof(dir)) : 0;
   if (!backup && !strchr(webdav_cb_st->path, '/'))
   {
      cb(true, webdav_cb_st);
      return;
   }
   fill_pathname_basedir(dir + _len, webdav_cb_st->path, sizeof(dir) - _len);
   webdav_ensure_dir(dir, cb, webdav_cb_st);
}

static void webdav_do_update(bool success, webdav_cb_state_t *webdav_cb_st);

/* ---- uploads in pieces ----
 *
 * Nextcloud, and ownCloud before it, take a file in pieces, each a file in
 * a collection made for it among the user's "uploads", and make them the
 * file in one step: a MOVE of the ".file" there. They say so by where the
 * files are, /remote.php/dav/files/<user>/. A piece that is there stays for
 * a day, so an upload that is cut off is noted (cloud_sync_note.h), and the
 * next sync sends the others: the collection, then the least a piece is,
 * how many of those are there and the MD5 of what they hold. A piece is one
 * of them at first and after one was lost, and more as the line is fast, a
 * request each being what they cost. It has the number of the first of its
 * own. One sent whole is "-", and goes in pieces once it was cut off.
 *
 * Apache has no such collection, but writes a PUT with a Content-Range into
 * the file that is there. That is one of the upload's own in "deleted/",
 * moved to where it belongs once it is whole. Others refuse such a PUT, or
 * worse, say yes and take the part for the whole (Go's WebDAV server, which
 * is rclone's): two PUTs of a byte each tell, by how large the file is then.
 * One that says no in the end gets the file whole. */

#define WEBDAV_CHUNKS_FILES   "/remote.php/dav/files/"
#define WEBDAV_CHUNKS_UPLOADS "/remote.php/dav/uploads/"
/* All but the last are to be 5 MB at least, and there can be 10000 */
#define WEBDAV_CHUNK_LEAST    ((int64_t)5 * 1024 * 1024)
#define WEBDAV_CHUNKS_FROM    ((int64_t)10 * 1024 * 1024)
#define WEBDAV_CHUNK_UNITS    16
/* One that takes less than this is followed by one twice as large, and one
 * that takes more by one half as large */
#define WEBDAV_CHUNK_SHORT    ((retro_time_t)2 * 1000000)
#define WEBDAV_CHUNK_LONG     ((retro_time_t)10 * 1000000)
#define WEBDAV_CHUNKS_MAX     10000
#define WEBDAV_CHUNKS_TRIES   3

static void webdav_chunks_send(webdav_cb_state_t *st);

/* Whether the server has collections for the pieces */
static bool webdav_chunks_collected(const char *url)
{
   const char *files = strstr(url, WEBDAV_CHUNKS_FILES);
   return files && strchr(files + STRLEN_CONST(WEBDAV_CHUNKS_FILES), '/');
}

static bool webdav_chunks_can(const webdav_cb_state_t *st, int64_t len)
{
   return len > WEBDAV_CHUNK_LEAST && !webdav_state_get_ptr()->no_chunks
      && (webdav_chunks_collected(st->url) || cloud_sync_note_can(st->version));
}

/* The note of @st's file, to be freed, or NULL when it gets none */
static char *webdav_note_path(const webdav_cb_state_t *st)
{
   webdav_state_t *webdav_st = webdav_state_get_ptr();
   if (!cloud_sync_note_can(st->version))
      return NULL;
   return cloud_sync_note_path(webdav_st->notes, WEBDAV_NOTE_PREFIX,
         webdav_st->url, st->path);
}

static void webdav_note_drop(const webdav_cb_state_t *st)
{
   char *note = webdav_note_path(st);
   if (note && path_is_valid(note))
      filestream_delete(note);
   free(note);
}

static void webdav_note_write(const webdav_cb_state_t *st, int64_t len)
{
   char  text[160];
   char *note = webdav_note_path(st);
   if (!note)
      return;
   if (st->chunks)
   {
      unsigned char digest[16];
      char          hex[33];
      MD5_CTX       md5 = st->chunks->before;
      MD5_Final(digest, &md5);
      cloud_sync_md5_hex(hex, digest);
      snprintf(text, sizeof(text), "%s\n%lu %u %s\n", st->chunks->id,
            (unsigned long)st->chunks->unit, st->chunks->at, hex);
   }
   else
      strlcpy(text, "-\n", sizeof(text));
   cloud_sync_note_write(note, st->path, st->version->have, len, text);
   free(note);
}

/* The answer to a file sent whole, where it could have been in pieces: true
 * when there was none, and it is to be sent again so */
static bool webdav_note_whole_answered(webdav_cb_state_t *st,
      const http_transfer_data_t *data)
{
   const char *key, *text;
   bool        same;
   bool        ret  = false;
   char       *note;
   char       *s    = NULL;
   int64_t     len  = filestream_get_size(st->rfile);
   if (!data || !webdav_chunks_can(st, len) || !(note = webdav_note_path(st)))
      return false;
   if (data->status >= 0)
      filestream_delete(note);
   else if (!data->silent)
      ret = (s = cloud_sync_note_read(note, st->version->have, len,
               &key, &text, &same)) && same && !strcmp(text, "-\n");
   free(s);
   free(note);
   return ret;
}

/* It ends, with @data the answer that ended it */
static void webdav_chunks_done(webdav_cb_state_t *st, http_transfer_data_t *data,
      bool success)
{
   webdav_version_seen(st->version, data, success, false);
   if (success)
      webdav_version_hashed(st->version, &st->chunks->before);
   st->cb(st->user_data, st->path, success, st->rfile);
   st->cb = NULL;
   if (success || st->chunks->step != WEBDAV_CHUNKS_DROP)
   {
      free(st->chunks);
      free(st);
      return;
   }
   /* What is there of it is of no more use. Nothing waits for that. */
   webdav_chunks_send(st);
}

/* Has the server let go of the file that the pieces of @id are in. Nothing
 * waits for that. */
static void webdav_chunks_forget(const char *id)
{
   webdav_cb_state_t *st = (webdav_cb_state_t*)calloc(1, sizeof(*st));
   webdav_chunks_t   *ch = (webdav_chunks_t*)calloc(1, sizeof(*ch));
   if (st && ch)
   {
      st->chunks = ch;
      ch->step   = WEBDAV_CHUNKS_DROP;
      ch->ranges = true;
      strlcpy(ch->id, id, sizeof(ch->id));
      webdav_chunks_send(st);
      return;
   }
   free(ch);
   free(st);
}

/* A note that no sync wrote to for a week. The collections go by
 * themselves. */
static void webdav_chunks_old(const char *key, const char *text)
{
   char id[40];
   if (     !webdav_chunks_collected(webdav_state_get_ptr()->url)
         && sscanf(text, "%39[a-z0-9-]\n", id) == 1
         && !strncmp(id, "retroarch-", STRLEN_CONST("retroarch-")))
      webdav_chunks_forget(id);
}

/* The server takes no pieces: the file goes whole, unless it just did, to
 * no avail */
static void webdav_chunks_whole(webdav_cb_state_t *st, int status)
{
   RARCH_LOG("[webdav] No uploads in pieces here (HTTP %d).\n", status);
   webdav_state_get_ptr()->no_chunks = true;
   webdav_note_drop(st);
   if (st->chunks->ranges)
      webdav_chunks_forget(st->chunks->id);
   if (st->whole_lost)
   {
      RARCH_WARN("[webdav] Could not upload %s\n", st->path);
      webdav_chunks_done(st, NULL, false);
      return;
   }
   free(st->chunks);
   st->chunks   = NULL;
   st->reauthed = false;
   webdav_do_update(true, st);
}

/* All of it is to go */
static void webdav_chunks_new(webdav_cb_state_t *st)
{
   unsigned char     digest[16];
   char              hex[33];
   MD5_CTX           md5;
   retro_perf_tick_t ticks = cpu_features_get_perf_counter();
   retro_time_t      usec  = cpu_features_get_time_usec();
   time_t            now   = time(NULL);
   webdav_chunks_t  *ch    = st->chunks;
   MD5_Init(&md5);
   MD5_Update(&md5, &ticks, sizeof(ticks));
   MD5_Update(&md5, &usec, sizeof(usec));
   MD5_Update(&md5, &now, sizeof(now));
   MD5_Update(&md5, &st, sizeof(st));
   MD5_Update(&md5, st->path, (unsigned long)strlen(st->path));
   MD5_Final(digest, &md5);
   cloud_sync_md5_hex(hex, digest);
   /* One file is written over, so that none is left */
   if (!ch->ranges || !ch->id[0])
      snprintf(ch->id, sizeof(ch->id), "retroarch-%.24s", hex);
   ch->unit    = WEBDAV_CHUNK_LEAST;
   if (ch->len / ch->unit >= WEBDAV_CHUNKS_MAX)
      ch->unit = ch->len / (WEBDAV_CHUNKS_MAX - 1);
   ch->count   = (unsigned)((ch->len + ch->unit - 1) / ch->unit);
   ch->units   = 1;
   ch->tried   = ch->ranges && webdav_state_get_ptr()->ranges;
   ch->step    = ch->tried ? WEBDAV_CHUNKS_PUT : WEBDAV_CHUNKS_MAKE;
   ch->at      = 0;
   ch->tries   = 0;
   ch->resumed = false;
   MD5_Init(&ch->before);
}

static void webdav_chunks_made(bool success, webdav_cb_state_t *st)
{
   if (success)
      webdav_chunks_send(st);
   else if (st->chunks->ranges && st->chunks->step != WEBDAV_CHUNKS_JOIN)
      webdav_chunks_whole(st, 0);
   else
      webdav_chunks_done(st, NULL, false);
}

static void webdav_chunks_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_cb_state_t    *st     = (webdav_cb_state_t*)user_data;
   http_transfer_data_t *data   = (http_transfer_data_t*)task_data;
   webdav_chunks_t      *ch     = st->chunks;
   int                   status = data ? data->status : 0;
   bool                  ok     = status >= 200 && status < 300;

   if (ch->step == WEBDAV_CHUNKS_DROP)
   {
      free(ch);
      free(st);
      return;
   }
   if (!ok && webdav_retry_auth(data, &st->reauthed))
   {
      webdav_chunks_send(st);
      return;
   }
   /* No answer: again. What was sent before stays. */
   if (status < 0)
      ch->units = 1;
   if (status < 0 && !data->silent && ++ch->tries < WEBDAV_CHUNKS_TRIES)
   {
      webdav_chunks_send(st);
      return;
   }
   switch (ch->step)
   {
      case WEBDAV_CHUNKS_MAKE:
         /* There since it was asked for before, without an answer */
         if (status == 405 && ch->tries)
            ok = true;
         if (ok)
            ch->step = ch->ranges ? WEBDAV_CHUNKS_TRY : WEBDAV_CHUNKS_PUT;
         else if (status >= 400 && (ch->ranges || status < 500))
         {
            /* Nothing of the kind here */
            webdav_chunks_whole(st, status);
            return;
         }
         break;
      case WEBDAV_CHUNKS_TRY:
         if (ok)
            ch->step = WEBDAV_CHUNKS_LOOK;
         else if (status >= 400)
         {
            webdav_chunks_whole(st, status);
            return;
         }
         break;
      case WEBDAV_CHUNKS_LOOK:
      {
         const char *s    = ok ? net_http_header_value(data->headers, "Content-Length") : NULL;
         int64_t     size = s && *s >= '0' && *s <= '9' ? (int64_t)strtoull(s, NULL, 10) : -1;
         /* 404 is of a file that is no more, and other such answers are of
          * no use */
         if (!ok && (status < 400 || status >= 500 || status == 401))
            break;
         ok = true;
         if (!ch->tried && size == 2)
         {
            ch->tried                      = true;
            ch->step                       = WEBDAV_CHUNKS_PUT;
            webdav_state_get_ptr()->ranges = true;
         }
         else if (ch->tried && ch->at == ch->count && size == ch->len)
            ch->step = WEBDAV_CHUNKS_JOIN;
         else if (ch->tried && ch->at < ch->count && size >= ch->unit * ch->at)
            ch->step = WEBDAV_CHUNKS_PUT;
         else if (ch->resumed)
         {
            webdav_chunks_new(st);
            webdav_ensure_dir("deleted/", webdav_chunks_made, st);
            return;
         }
         else
         {
            webdav_chunks_whole(st, status);
            return;
         }
         break;
      }
      case WEBDAV_CHUNKS_PUT:
         if (ok)
         {
            retro_time_t took = cpu_features_get_time_usec() - ch->since;
            ch->before        = st->md5;
            ch->at           += ch->units;
            if (ch->at == ch->count)
               ch->step       = ch->ranges ? WEBDAV_CHUNKS_LOOK : WEBDAV_CHUNKS_JOIN;
            else if (took < WEBDAV_CHUNK_SHORT && ch->units < WEBDAV_CHUNK_UNITS)
               ch->units     *= 2;
            else if (took > WEBDAV_CHUNK_LONG && ch->units > 1)
               ch->units     /= 2;
         }
         else if (status == 404 && ch->resumed)
         {
            /* The server has let go of them */
            webdav_chunks_new(st);
            webdav_chunks_send(st);
            return;
         }
         break;
      case WEBDAV_CHUNKS_JOIN:
         if (ok)
         {
            RARCH_DBG("[webdav] Joined the pieces of %s\n", st->path);
            webdav_note_drop(st);
            webdav_chunks_done(st, data, true);
            return;
         }
         if (status == 409 && st->guessed)
         {
            st->guessed = false;
            webdav_state_get_ptr()->guess_missed = true;
            webdav_ensure_dir_of(st, false, webdav_chunks_made);
            return;
         }
         /* 412: another device's is there. 404: they are no more, and may
          * be the file by now, asked for before without an answer: reading
          * that tells. */
         if (st->version && (status == 412 || status == 404))
            st->version->refused = true;
         break;
      default:
         break;
   }
   if (ok)
   {
      ch->tries    = 0;
      st->reauthed = false;
      webdav_note_write(st, ch->len);
      webdav_chunks_send(st);
      return;
   }

   /* It may take the file all the same: it is no more than a part of it, or
    * the move, that it will not have. What it says of the file's version,
    * its room or its state it would say then too. */
   if (     ch->ranges && status >= 400 && status != 401 && status != 404
         && status != 412 && status != 423 && status != 503 && status != 507)
   {
      webdav_chunks_whole(st, status);
      return;
   }

   if (data)
      webdav_log_http_failure(st->path, data, err);
   else
      RARCH_WARN("[webdav] Could not upload %s\n", st->path);
   /* The server says no: they are of no use. Else the next sync goes on. */
   if (status >= 400 && status < 500 && status != 401 && status != 423)
   {
      webdav_note_drop(st);
      ch->step = WEBDAV_CHUNKS_DROP;
   }
   webdav_chunks_done(st, data, false);
}

/* Where the piece being sent begins, */
static int64_t webdav_chunks_from(const webdav_chunks_t *ch)
{
   if (ch->step == WEBDAV_CHUNKS_PUT)
      return ch->unit * ch->at;
   return ch->step == WEBDAV_CHUNKS_TRY ? 1 : 0;
}

/* and its size */
static int64_t webdav_chunks_len(const webdav_chunks_t *ch)
{
   int64_t left = ch->len - ch->unit * ch->at;
   int64_t len  = ch->unit * ch->units;
   if (ch->step != WEBDAV_CHUNKS_PUT)
      return 1;
   return left < len ? left : len;
}

static int64_t webdav_chunks_source(void *userdata, void *buf, size_t len)
{
   webdav_cb_state_t *st   = (webdav_cb_state_t*)userdata;
   webdav_chunks_t   *ch   = st->chunks;
   int64_t            left = webdav_chunks_len(ch) - ch->pos;
   int64_t            n;
   n        = filestream_read(st->rfile, buf, left < (int64_t)len ? left : (int64_t)len);
   if (n > 0)
   {
      ch->pos += n;
      MD5_Update(&st->md5, buf, (unsigned long)n);
   }
   return n;
}

static bool webdav_chunks_rewind(void *userdata)
{
   webdav_cb_state_t *st = (webdav_cb_state_t*)userdata;
   webdav_chunks_t   *ch = st->chunks;
   ch->pos               = 0;
   st->md5               = ch->before;
   return filestream_seek(st->rfile, webdav_chunks_from(ch), SEEK_SET) == 0;
}

/* Asks for what is next: st->url is where the file goes, st->file is for
 * the request's own */
static void webdav_chunks_send(webdav_cb_state_t *st)
{
   webdav_chunks_t *ch      = st->chunks;
   const char      *auth;
   const char      *method  = "PUT";
   char            *headers;
   char             name[16];
   size_t           size;
   size_t           _len;
   void            *t       = NULL;
   bool             body    = ch->step == WEBDAV_CHUNKS_PUT;

   name[0] = '\0';
   switch (ch->step)
   {
      case WEBDAV_CHUNKS_MAKE:
         if (!(body = ch->ranges))
            method = "MKCOL";
         break;
      case WEBDAV_CHUNKS_TRY:
         body   = true;
         break;
      case WEBDAV_CHUNKS_LOOK:
         method = "HEAD";
         break;
      case WEBDAV_CHUNKS_PUT:
         if (ch->units > ch->count - ch->at)
            ch->units = ch->count - ch->at;
         ch->since    = cpu_features_get_time_usec();
         snprintf(name, sizeof(name), "/%05u", ch->at + 1);
         break;
      case WEBDAV_CHUNKS_JOIN:
         method = "MOVE";
         strlcpy(name, "/.file", sizeof(name));
         break;
      case WEBDAV_CHUNKS_DROP:
         method = "DELETE";
         break;
   }
   if (ch->ranges)
   {
      char path[64];
      snprintf(path, sizeof(path), "deleted/%s", ch->id);
      _len = webdav_url_for_path(st->file, sizeof(st->file), path, NULL)
         ? 0 : sizeof(st->file);
   }
   else
   {
      const char *files = strstr(st->url, WEBDAV_CHUNKS_FILES);
      const char *user  = files + STRLEN_CONST(WEBDAV_CHUNKS_FILES);
      _len = (size_t)snprintf(st->file, sizeof(st->file),
            "%.*s" WEBDAV_CHUNKS_UPLOADS "%.*s/%s%s",
            (int)(files - st->url), st->url,
            (int)(strchr(user, '/') - user), user, ch->id, name);
   }
   auth = webdav_get_auth_header(method, st->file);
   size = (auth ? strlen(auth) : 0) + 2 * strlen(st->url) + 512;
   if (_len < sizeof(st->file) && (headers = (char*)malloc(size)))
   {
      const cloud_sync_version_t *v = st->version;
      int64_t from = webdav_chunks_from(ch);
      _len = strlcpy(headers, auth ? auth : "", size);
      if (!ch->ranges || ch->step == WEBDAV_CHUNKS_JOIN)
         _len += (size_t)snprintf(headers + _len, size - _len,
               "Destination: %s\r\n", st->url);
      if (ch->ranges && body && from)
         _len += (size_t)snprintf(headers + _len, size - _len,
               "Content-Range: bytes %" PRId64 "-%" PRId64 "/%" PRId64 "\r\n",
               from, from + webdav_chunks_len(ch) - 1, ch->len);
      if (!ch->ranges && ch->step != WEBDAV_CHUNKS_DROP)
         _len += (size_t)snprintf(headers + _len, size - _len,
               "OC-Total-Length: %" PRId64 "\r\n", ch->len);
      /* It replaces the version the caller knows, or none: If-Match would
       * be about the pieces */
      if (ch->step == WEBDAV_CHUNKS_JOIN && v && v->known)
      {
         if (v->etag[0])
            snprintf(headers + _len, size - _len, "If: <%s> ([%s])\r\n",
                  st->url, v->etag);
         else
            strlcpy(headers + _len, "Overwrite: F\r\n", size - _len);
      }
      RARCH_DBG("[webdav] %s %s\n", method, st->file);
      if (!body)
         t = task_push_http_transfer_with_headers(st->file, true, method,
               headers, webdav_chunks_cb, st);
      else if (webdav_chunks_rewind(st))
         t = task_push_webdav_put_stream(st->file, webdav_chunks_source,
               webdav_chunks_rewind, st, (size_t)webdav_chunks_len(ch), true,
               headers, webdav_chunks_cb, st);
      free(headers);
   }
   if (!t)
      webdav_chunks_cb(NULL, NULL, st, NULL);
}

/* What an earlier sync noted of @st's file. False when there is nothing. */
static bool webdav_chunks_noted(webdav_cb_state_t *st)
{
   const char      *key   = NULL;
   const char      *text  = NULL;
   char             was[33], hex[33];
   char             id[40];
   unsigned long    size  = 0;
   unsigned         at    = 0;
   bool             same  = false;
   webdav_chunks_t *ch    = st->chunks;
   char            *note  = webdav_note_path(st);
   char            *s     = note ? cloud_sync_note_read(note, st->version->have,
         ch->len, &key, &text, &same) : NULL;
   if (s && !(same && string_is_equal(key, st->path)))
   {
      webdav_chunks_old(key, text);
      filestream_delete(note);
   }
   else if (s && !strcmp(text, "-\n"))
      ch->cut = true;
   else if (s && sscanf(text, "%39[a-z0-9-]\n%lu %u %32[0-9a-f]", id, &size, &at, was) == 4
         && (int64_t)size >= WEBDAV_CHUNK_LEAST && (int64_t)size < ch->len)
   {
      unsigned count = (unsigned)((ch->len + (int64_t)size - 1) / (int64_t)size);
      if (     count <= WEBDAV_CHUNKS_MAX && at && at <= count
            && cloud_sync_note_md5(st->rfile, at == count ? (size_t)ch->len
                  : (size_t)size * at, &ch->before, hex)
            && !strcmp(hex, was))
      {
         strlcpy(ch->id, id, sizeof(ch->id));
         ch->unit    = (int64_t)size;
         ch->units   = 1;
         ch->count   = count;
         ch->at      = at;
         ch->tried   = ch->ranges;
         ch->step    = ch->ranges ? WEBDAV_CHUNKS_LOOK
            : at == count ? WEBDAV_CHUNKS_JOIN : WEBDAV_CHUNKS_PUT;
         ch->resumed = true;
         RARCH_LOG("[webdav] %s goes on, with %u of %u pieces there\n",
               st->path, at, count);
      }
      else
      {
         if (ch->ranges)
            strlcpy(ch->id, id, sizeof(ch->id));
         ch->cut     = true;
      }
   }
   free(s);
   free(note);
   return ch->resumed || ch->cut;
}

/* Whether @st's file, of @len bytes, went off in pieces */
static bool webdav_chunks_begin(webdav_cb_state_t *st, int64_t len)
{
   webdav_chunks_t *ch;
   if (     !webdav_chunks_can(st, len)
         || !(ch = (webdav_chunks_t*)calloc(1, sizeof(*ch))))
      return false;
   st->chunks = ch;
   ch->len    = len;
   ch->ranges = !webdav_chunks_collected(st->url);
   if (!webdav_chunks_noted(st) && len <= WEBDAV_CHUNKS_FROM)
   {
      free(ch);
      st->chunks = NULL;
      webdav_note_write(st, len);
      return false;
   }
   if (!ch->resumed)
   {
      webdav_chunks_new(st);
      RARCH_LOG("[webdav] Uploading %s in up to %u pieces\n", st->path, ch->count);
      if (ch->ranges)
      {
         webdav_ensure_dir("deleted/", webdav_chunks_made, st);
         return true;
      }
   }
   webdav_chunks_send(st);
   return true;
}

static void webdav_update_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;
   bool                  success      = (data && data->status >= 200 && data->status < 300);

   if (!webdav_cb_st)
   {
      RARCH_WARN("[webdav] Missing cb data in update?\n");
      return;
   }

   if (webdav_guess_missed(webdav_cb_st, data))
   {
      webdav_ensure_dir_of(webdav_cb_st, false, webdav_do_update);
      return;
   }

   if (webdav_note_whole_answered(webdav_cb_st, data))
   {
      webdav_cb_st->whole_lost = true;
      webdav_do_update(true, webdav_cb_st);
      return;
   }

   if (!success && data)
       webdav_log_http_failure(webdav_cb_st->path, data, err);
   else if (!data)
      RARCH_WARN("[webdav] Could not upload %s\n", webdav_cb_st->path);

   if (webdav_retry_auth(data, &webdav_cb_st->reauthed))
   {
      webdav_do_update(true, webdav_cb_st);
      return;
   }

   webdav_version_seen(webdav_cb_st->version, data, success, false);
   if (webdav_cb_st->version && data && data->status == 412)
      webdav_cb_st->version->refused = true;
   if (success)
      webdav_version_hashed(webdav_cb_st->version, &webdav_cb_st->md5);

   webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, success, webdav_cb_st->rfile);
   free(webdav_cb_st);
}

/* The upload body, pulled from the open save file by net_http on the
 * task thread as the socket takes it. */
static int64_t webdav_upload_source(void *userdata, void *buf, size_t len)
{
   webdav_cb_state_t *st = (webdav_cb_state_t*)userdata;
   int64_t            n  = filestream_read(st->rfile, buf, (int64_t)len);
   if (n > 0)
      MD5_Update(&st->md5, buf, (unsigned long)n);
   return n;
}

static bool webdav_upload_rewind(void *userdata)
{
   webdav_cb_state_t *st = (webdav_cb_state_t*)userdata;
   MD5_Init(&st->md5);
   return filestream_seek(st->rfile, 0, SEEK_SET) == 0;
}

static void webdav_do_update(bool success, webdav_cb_state_t *webdav_cb_st)
{
   int64_t         len;
   const char     *auth_header;
   char           *url_encoded;
   char           *headers = NULL;

   if (!webdav_cb_st)
      return;

   if (!success)
   {
      RARCH_DBG("[webdav] Cannot upload %s\n", webdav_cb_st->path);
      webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, webdav_cb_st->rfile);
      free(webdav_cb_st);
      return;
   }

   url_encoded = webdav_cb_st->url;
   if (!webdav_url_for_path(url_encoded, sizeof(webdav_cb_st->url), webdav_cb_st->path, NULL))
   {
      webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, webdav_cb_st->rfile);
      free(webdav_cb_st);
      return;
   }

   /* The file is streamed onto the wire from rfile as the socket takes
    * it, one send buffer at a time, rather than read whole into memory
    * first. Rewind first: a retry after a Digest challenge comes back
    * here with the file already read to its end, and without the seek
    * the upload would carry nothing. A short read fails the upload. */
   len = filestream_get_size(webdav_cb_st->rfile);
   if (len < 0 || !webdav_upload_rewind(webdav_cb_st))
   {
      RARCH_ERR("[webdav] Could not read %s for upload.\n", webdav_cb_st->path);
      webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, webdav_cb_st->rfile);
      free(webdav_cb_st);
      return;
   }

   if (webdav_chunks_begin(webdav_cb_st, len))
      return;

   RARCH_DBG("[webdav] PUT %s\n", url_encoded);
   auth_header = webdav_get_auth_header("PUT", url_encoded);
   /* Replaces the version the caller knows, or none: another device's is
    * refused (412) */
   if (     !webdav_conditional(&auth_header, auth_header, webdav_cb_st->version, false,
            webdav_cb_st->headers, sizeof(webdav_cb_st->headers), &headers)
         || !task_push_webdav_put_stream(url_encoded,
         webdav_upload_source, webdav_upload_rewind, webdav_cb_st,
         (size_t)len, true, auth_header, webdav_update_cb, webdav_cb_st))
      webdav_update_cb(NULL, NULL, webdav_cb_st, NULL);
   free(headers);
}

/* Where the backup of @path goes: deleted/<path>-<yymmdd-hhmmss>, the
 * same place a non-destructive delete moves it to, with a number behind
 * it once @taken names were in use.  Keep the trailing
 * '/': with a bare "deleted" the join falls back to PATH_DEFAULT_SLASH,
 * which is a backslash on Windows and would then be sent as %5C
 * instead of a collection separator. */
static bool webdav_backup_path(char *s, size_t len, const char *path,
      unsigned taken)
{
   struct tm tm_;
   time_t    cur_time = time(NULL);
   size_t    _n;
   size_t    _len     = fill_pathname_join_special(s, "deleted/", path, len);

   rtime_localtime(&cur_time, &tm_);
   if (     _len >= len
         || !(_n = strftime(s + _len, len - _len, "-%y%m%d-%H%M%S", &tm_)))
      return false;
   _len += _n;
   return !taken
       || (size_t)snprintf(s + _len, len - _len, "-%u", taken + 1) < len - _len;
}

/* The server left alone what is at the backup's name: whether there is
 * another to try. */
static bool webdav_next_backup(webdav_cb_state_t *webdav_cb_st,
      const http_transfer_data_t *data)
{
   return data && data->status == 412
       && ++webdav_cb_st->taken < CLOUD_SYNC_BACKUP_NAMES;
}

/* The upload itself: create the file's collection if needed, then PUT. */
static void webdav_update_upload(webdav_cb_state_t *webdav_cb_st)
{
   if (webdav_cb_st->guessed)
      webdav_do_update(true, webdav_cb_st);
   else
      webdav_ensure_dir_of(webdav_cb_st, false, webdav_do_update);
}

static void webdav_do_update_backup(bool success, webdav_cb_state_t *webdav_cb_st);

static void webdav_update_backup_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;
   bool                  copied       = (data && data->status >= 200 && data->status < 300);

   if (!webdav_cb_st)
   {
      RARCH_WARN("[webdav] Missing cb data in update backup?\n");
      return;
   }

   if (     webdav_retry_auth(data, &webdav_cb_st->reauthed)
         || webdav_next_backup(webdav_cb_st, data))
   {
      webdav_do_update_backup(true, webdav_cb_st);
      return;
   }
   if (webdav_guess_missed(webdav_cb_st, data))
   {
      webdav_ensure_dir_of(webdav_cb_st, true, webdav_do_update_backup);
      return;
   }

   /* One that was to be new is there, and stays: not every server heeds
    * the condition of the PUT */
   if (     copied && webdav_cb_st->version && webdav_cb_st->version->known
         && !webdav_cb_st->version->etag[0])
   {
      webdav_cb_st->version->known   = false;
      webdav_cb_st->version->refused = true;
      webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, webdav_cb_st->rfile);
      free(webdav_cb_st);
      return;
   }

   /* 404: nothing on the server yet, so nothing to keep. */
   if (copied || (data && data->status == 404))
   {
      /* The PUT is a request of its own, and to where the file is */
      webdav_cb_st->reauthed = false;
      webdav_cb_st->guessed  = copied;
      webdav_update_upload(webdav_cb_st);
      return;
   }

   if (data)
      webdav_log_http_failure(webdav_cb_st->path, data, err);
   RARCH_ERR("[webdav] Not uploading %s: the copy on the server could not be backed up.\n",
         webdav_cb_st->path);
   webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, webdav_cb_st->rfile);
   free(webdav_cb_st);
}

/* The URLs of the request's file and of a backup of it, in its url and
 * file: the backup's path is written to the one ahead of the other */
static bool webdav_backup_urls(webdav_cb_state_t *st)
{
   return webdav_backup_path(st->url, sizeof(st->url), st->path, st->taken)
       && webdav_url_for_path(st->file, sizeof(st->file), st->url, NULL)
       && webdav_url_for_path(st->url, sizeof(st->url), st->path, NULL);
}

/* COPY, not MOVE: the server keeps its current copy until the PUT
 * replaces it, so an upload that fails after the backup leaves the
 * server as it was rather than without the file. */
static void webdav_do_update_backup(bool success, webdav_cb_state_t *webdav_cb_st)
{
   const char *auth_header;

   if (!webdav_cb_st)
      return;

   if (!success || !webdav_backup_urls(webdav_cb_st))
   {
      RARCH_ERR("[webdav] Not uploading %s: the copy on the server could not be backed up.\n",
            webdav_cb_st->path);
      webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, webdav_cb_st->rfile);
      free(webdav_cb_st);
      return;
   }

   RARCH_DBG("[webdav] COPY %s -> %s\n", webdav_cb_st->url, webdav_cb_st->file);
   auth_header = webdav_get_auth_header("COPY", webdav_cb_st->url);
   if (!task_push_webdav_copy(webdav_cb_st->url, webdav_cb_st->file, true, auth_header,
         webdav_update_backup_cb, webdav_cb_st))
      webdav_update_backup_cb(NULL, NULL, webdav_cb_st, NULL);
}

/* The upload with a backup made ahead of it */
static void webdav_update_kept(webdav_cb_state_t *webdav_cb_st)
{
   if (webdav_cb_st->guessed)
      webdav_do_update_backup(true, webdav_cb_st);
   else
      webdav_ensure_dir_of(webdav_cb_st, true, webdav_do_update_backup);
}

static int64_t webdav_trial_source(void *userdata, void *buf, size_t len)
{
   return 0;
}

static bool webdav_trial_rewind(void *userdata)
{
   return true;
}

static void webdav_trial(bool success, webdav_cb_state_t *webdav_cb_st);

static void webdav_trial_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;

   if (!webdav_cb_st)
      return;
   if (!webdav_retry_auth(data, &webdav_cb_st->reauthed))
   {
      webdav_cb_st->reauthed = false;
      if (!data || webdav_cb_st->trial == CLOUD_SYNC_TRIAL_REMOVE)
         webdav_cb_st->trial = CLOUD_SYNC_TRIAL_DONE;
      else if (data->status == 412)
      {
         /* The one before, or one that was left there */
         webdav_state_get_ptr()->refuses = CLOUD_SYNC_REFUSES;
         webdav_cb_st->trial             = CLOUD_SYNC_TRIAL_REMOVE;
      }
      else if (webdav_cb_st->trial == CLOUD_SYNC_TRIAL_FIRST
            && data->status >= 200 && data->status < 300)
         webdav_cb_st->trial = CLOUD_SYNC_TRIAL_AGAIN;
      else
         webdav_cb_st->trial = CLOUD_SYNC_TRIAL_REMOVE;
   }
   webdav_trial(true, webdav_cb_st);
}

/* Finds out for webdav_state_t's refuses, then goes on with the upload */
static void webdav_trial(bool success, webdav_cb_state_t *webdav_cb_st)
{
   char       *url_encoded = webdav_cb_st->url;
   const char *auth_header;
   char       *headers     = NULL;
   bool        sent;

   if (     !success || webdav_cb_st->trial == CLOUD_SYNC_TRIAL_DONE
         || !webdav_url_for_path(url_encoded, sizeof(webdav_cb_st->url),
               CLOUD_SYNC_TRIAL_NAME, NULL))
   {
      if (webdav_state_get_ptr()->refuses == CLOUD_SYNC_REFUSES)
         webdav_update_upload(webdav_cb_st);
      else
         webdav_update_kept(webdav_cb_st);
      return;
   }
   if (webdav_cb_st->trial == CLOUD_SYNC_TRIAL_REMOVE)
      sent = task_push_webdav_delete(url_encoded, true,
            webdav_get_auth_header("DELETE", url_encoded),
            webdav_trial_cb, webdav_cb_st) != NULL;
   else
   {
      /* On the upload's own condition, that there is none */
      sent         = webdav_conditional(&auth_header,
               webdav_get_auth_header("PUT", url_encoded), webdav_cb_st->version, false,
               webdav_cb_st->headers, sizeof(webdav_cb_st->headers), &headers)
         && task_push_webdav_put_stream(url_encoded,
            webdav_trial_source, webdav_trial_rewind, webdav_cb_st, 0, true,
            auth_header, webdav_trial_cb, webdav_cb_st) != NULL;
      free(headers);
   }
   if (!sent)
      webdav_trial_cb(NULL, NULL, webdav_cb_st, NULL);
}

static bool webdav_update(const char *path, RFILE *rfile,
      cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   settings_t        *settings     = config_get_ptr();
   webdav_cb_state_t *webdav_cb_st = (webdav_cb_state_t*)calloc(1, sizeof(webdav_cb_state_t));

   if (!webdav_cb_st)
      return false;

   webdav_cb_st->cb = cb;
   webdav_cb_st->user_data = user_data;
   strlcpy(webdav_cb_st->path, path, sizeof(webdav_cb_st->path));
   webdav_cb_st->rfile   = rfile;
   webdav_cb_st->version = version;
   webdav_cb_st->guessed = webdav_guess(webdav_cb_st);

   /* With destructive sync off, a delete keeps the server's copy in
    * deleted/, and so does an upload that replaces it: otherwise the
    * setting protected against the server's copy being removed but not
    * against it being overwritten.  The local side does the same with
    * cloud_backups/ before a fetch replaces a local file.  The server
    * manifest is rewritten every sync and is not backed up. */
   if (   !settings->bools.cloud_sync_destructive
       && !string_is_equal(path, CLOUD_SYNC_SERVER_MANIFEST))
   {
      webdav_state_t *webdav_st = webdav_state_get_ptr();
      bool            is_new    = version && version->known && !version->etag[0];

      if (is_new && webdav_st->refuses == CLOUD_SYNC_REFUSES)
         webdav_update_upload(webdav_cb_st);
      else if (is_new && webdav_st->refuses == CLOUD_SYNC_REFUSES_UNTRIED
            && ++webdav_st->news > CLOUD_SYNC_TRIAL_AFTER)
      {
         webdav_st->refuses = CLOUD_SYNC_REFUSES_NOT;
         webdav_ensure_dir("deleted/", webdav_trial, webdav_cb_st);
      }
      else
         webdav_update_kept(webdav_cb_st);
   }
   else
      webdav_update_upload(webdav_cb_st);

   return true;
}

static bool webdav_send_delete(webdav_cb_state_t *webdav_cb_st);

/* What a removal leaves of the version it named: nothing known, and
 * @refused where the server's file was another (412). */
static void webdav_removed(webdav_cb_state_t *webdav_cb_st,
      const http_transfer_data_t *data, bool success)
{
   cloud_sync_version_t *v = webdav_cb_st->version;
   if (!v)
      return;
   if (!success && data && data->status == 412 && v->known && v->etag[0])
      v->refused = true;
   if (success || v->refused)
   {
      v->known   = false;
      v->etag[0] = '\0';
   }
}

static void webdav_delete_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;
   bool                  success      = (data != NULL && data->status >= 200 && data->status < 300)
                                     || webdav_already_gone(data);

   if (!webdav_cb_st)
   {
      RARCH_WARN("[webdav] Missing cb data in delete?\n");
      return;
   }

   if (!success && data)
      webdav_log_http_failure(webdav_cb_st->path, data, err);
   else if (!data)
      RARCH_WARN("[webdav] Could not delete %s\n", webdav_cb_st->path);

   if (webdav_retry_auth(data, &webdav_cb_st->reauthed))
   {
      if (!webdav_send_delete(webdav_cb_st))
      {
         webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, NULL);
         free(webdav_cb_st);
      }
      return;
   }

   webdav_removed(webdav_cb_st, data, success);
   webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, success, NULL);
   free(webdav_cb_st);
}

/* DELETE of the request's file, only as its caller knows it. False when
 * it has no URL. */
static bool webdav_send_delete(webdav_cb_state_t *webdav_cb_st)
{
   char       *url_encoded = webdav_cb_st->url;
   char       *headers     = NULL;
   const char *auth_header;

   if (!webdav_url_for_path(url_encoded, sizeof(webdav_cb_st->url), webdav_cb_st->path, NULL))
      return false;

   RARCH_DBG("[webdav] DELETE %s\n", url_encoded);
   if (     !webdav_conditional(&auth_header, webdav_get_auth_header("DELETE", url_encoded),
            webdav_cb_st->version, true, webdav_cb_st->headers,
            sizeof(webdav_cb_st->headers), &headers)
         || !task_push_webdav_delete(url_encoded, true, auth_header, webdav_delete_cb, webdav_cb_st))
      webdav_delete_cb(NULL, NULL, webdav_cb_st, NULL);
   free(headers);
   return true;
}

static void webdav_do_backup(bool success, webdav_cb_state_t *webdav_cb_st);

/* What was not moved away: whether it is there at all */
static void webdav_gone_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;
   bool                  success      = webdav_already_gone(data);

   if (!webdav_cb_st)
      return;
   if (!success)
      RARCH_WARN("[webdav] Failed: %s: HTTP 403, it could not be moved to the backups\n",
            webdav_cb_st->path);
   webdav_removed(webdav_cb_st, data, success);
   webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, success, NULL);
   free(webdav_cb_st);
}

static bool webdav_ask_gone(webdav_cb_state_t *webdav_cb_st)
{
   char *url = webdav_cb_st->url;
   return webdav_url_for_path(url, sizeof(webdav_cb_st->url), webdav_cb_st->path, NULL)
       && task_push_http_transfer_with_headers(url, true, "HEAD",
            webdav_get_auth_header("HEAD", url), webdav_gone_cb, webdav_cb_st) != NULL;
}

static void webdav_backup_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_cb_state_t    *webdav_cb_st = (webdav_cb_state_t *)user_data;
   http_transfer_data_t *data         = (http_transfer_data_t*)task_data;
   bool                  success      = (data != NULL && data->status >= 200 && data->status < 300)
                                     || webdav_already_gone(data);

   if (!webdav_cb_st)
   {
      RARCH_WARN("[webdav] Missing cb data in backup?\n");
      return;
   }

   if (webdav_guess_missed(webdav_cb_st, data))
   {
      webdav_ensure_dir_of(webdav_cb_st, true, webdav_do_backup);
      return;
   }

   /* 412 is a backup name that is taken, or with a version named, a file
    * that is not that version: one more name tells which */
   if (     !(     webdav_cb_st->taken && webdav_cb_st->version
               && webdav_cb_st->version->known && webdav_cb_st->version->etag[0])
         && webdav_next_backup(webdav_cb_st, data))
   {
      webdav_do_backup(true, webdav_cb_st);
      return;
   }

   /* rclone, and what else has Go's WebDAV server in it, says this and not
    * 404 of a file that is not there: one that another device removed, or
    * this very request, its answer lost */
   if (data && data->status == 403 && webdav_ask_gone(webdav_cb_st))
      return;

   if (!success && data)
       webdav_log_http_failure(webdav_cb_st->path, data, err);
   else if (!data)
      RARCH_WARN("[webdav] Could not backup %s\n", webdav_cb_st->path);

   if (webdav_retry_auth(data, &webdav_cb_st->reauthed))
   {
      webdav_do_backup(true, webdav_cb_st);
      return;
   }

   webdav_removed(webdav_cb_st, data, success);
   webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, success, NULL);
   free(webdav_cb_st);
}

static void webdav_do_backup(bool success, webdav_cb_state_t *webdav_cb_st)
{
   const char *auth_header;
   char       *headers = NULL;

   if (!webdav_cb_st)
      return;

   if (!success)
   {
      RARCH_DBG("[webdav] Cannot backup/delete %s\n", webdav_cb_st->path);
      webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, NULL);
      free(webdav_cb_st);
      return;
   }

   if (!webdav_backup_urls(webdav_cb_st))
   {
      webdav_cb_st->cb(webdav_cb_st->user_data, webdav_cb_st->path, false, NULL);
      free(webdav_cb_st);
      return;
   }

   RARCH_DBG("[webdav] MOVE %s -> %s\n", webdav_cb_st->url, webdav_cb_st->file);
   /* Moved away only as the caller knows it */
   if (     !webdav_conditional(&auth_header, webdav_get_auth_header("MOVE", webdav_cb_st->url),
            webdav_cb_st->version, true, webdav_cb_st->headers,
            sizeof(webdav_cb_st->headers), &headers)
         || !task_push_webdav_move(webdav_cb_st->url, webdav_cb_st->file, true,
            auth_header, webdav_backup_cb, webdav_cb_st))
      webdav_backup_cb(NULL, NULL, webdav_cb_st, NULL);
   free(headers);
}

static bool webdav_delete(const char *path, cloud_sync_version_t *version,
      cloud_sync_complete_handler_t cb, void *user_data)
{
   webdav_cb_state_t *webdav_cb_st = (webdav_cb_state_t*)calloc(1, sizeof(webdav_cb_state_t));
   settings_t        *settings     = config_get_ptr();

   if (!webdav_cb_st)
      return false;

   webdav_cb_st->cb        = cb;
   webdav_cb_st->user_data = user_data;
   webdav_cb_st->version   = version;
   strlcpy(webdav_cb_st->path, path, sizeof(webdav_cb_st->path));

   /*
    * Should all cloud_sync_destructive handling be done in task_cloudsync? I
    * think not because it gives each driver a chance to do a move rather than a
    * delete/update. Or we could add a cloud_sync_move() API to the driver.
    */
   if (settings->bools.cloud_sync_destructive)
   {
      if (!webdav_send_delete(webdav_cb_st))
      {
         free(webdav_cb_st);
         return false;
      }
   }
   else
   {
      if ((webdav_cb_st->guessed = webdav_guess(webdav_cb_st)))
         webdav_do_backup(true, webdav_cb_st);
      else
         webdav_ensure_dir_of(webdav_cb_st, true, webdav_do_backup);
   }

   return true;
}

static void webdav_list_next(webdav_list_state_t *st);

static void webdav_list_finish(webdav_list_state_t *st, bool success)
{
   RFILE *file = NULL;
   size_t i;

   if (st->out)
   {
      int64_t len = filestream_tell(st->out);
      if (filestream_close(st->out) != 0)
         success = false;
      if (success && len > 0)
         file = filestream_open(st->file, RETRO_VFS_FILE_ACCESS_READ,
               RETRO_VFS_FILE_ACCESS_HINT_NONE);
      if (success && len > 0 && !file)
         success = false;
   }
   if (!file)
      filestream_delete(st->file);
   st->cb(st->user_data, NULL, success, file);
   for (i = 0; i < st->dirs_count; i++)
      free(st->dirs[i]);
   free(st->dirs);
   free(st);
}

static bool webdav_list_push(webdav_list_state_t *st, const char *dir)
{
   if (st->dirs_count == st->dirs_cap)
   {
      size_t  cap  = st->dirs_cap ? st->dirs_cap * 2 : 16;
      char  **dirs = cap <= WEBDAV_LIST_DIRS
         ? (char**)realloc(st->dirs, cap * sizeof(*dirs)) : NULL;
      if (!dirs)
         return false;
      st->dirs     = dirs;
      st->dirs_cap = cap;
   }
   if (!(st->dirs[st->dirs_count] = strdup(dir)))
      return false;
   st->dirs_count++;
   return true;
}

/* The first element under @node named @name, whatever its namespace
 * prefix, itself included. */
static struct rxml_node *webdav_xml_find(struct rxml_node *node, const char *name)
{
   for (; node; node = node->next)
   {
      const char       *local = node->name ? strrchr(node->name, ':') : NULL;
      struct rxml_node *found;
      local = local ? local + 1 : node->name;
      if (local && string_is_equal_case_insensitive(local, name))
         return node;
      if ((found = webdav_xml_find(node->children, name)))
         return found;
   }
   return NULL;
}

/* One <response> of a listing: a file is written to the list, a
 * collection is one more to read. False when the list cannot be whole. */
static bool webdav_list_entry(webdav_list_state_t *st, struct rxml_node *response)
{
   char             *rel   = st->scratch;
   struct rxml_node *href  = webdav_xml_find(response->children, "href");
   struct rxml_node *etag  = webdav_xml_find(response->children, "getetag");
   const char       *dir   = st->dirs[st->dirs_at];
   const char       *path  = href ? href->data : NULL;
   const char       *scheme;
   size_t            _len;
   bool              is_dir;

   if (!path)
      return true;
   while (*path == ' ' || *path == '\n' || *path == '\r' || *path == '\t')
      path++;
   /* A whole URL: its path */
   if ((scheme = strstr(path, "://")) && !memchr(path, '/', scheme - path))
      if (!(path = strchr(scheme + 3, '/')))
         return true;
   if (net_http_urldecode(rel, sizeof(st->scratch), path) < 0)
      return false;
   _len = strlen(rel);
   while (_len && (rel[_len - 1] == ' ' || rel[_len - 1] == '\n'
            || rel[_len - 1] == '\r' || rel[_len - 1] == '\t'))
      rel[--_len] = '\0';
   /* Under the collection that was asked for, and not that itself */
   if (     _len <= st->base_len + strlen(dir)
         || strncmp(rel, st->base, st->base_len)
         || strncmp(rel + st->base_len, dir, strlen(dir)))
      return true;
   memmove(rel, rel + st->base_len, _len - st->base_len + 1);
   _len  -= st->base_len;
   is_dir = rel[_len - 1] == '/'
      || webdav_xml_find(response->children, "collection") != NULL;
   if (is_dir)
   {
      if (rel[_len - 1] != '/')
      {
         if (_len + 1 >= sizeof(st->scratch))
            return false;
         rel[_len++] = '/';
         rel[_len]   = '\0';
      }
      /* The backups are no files of the sync's */
      if (string_is_equal(rel, "deleted/"))
         return true;
      return webdav_list_push(st, rel);
   }
   if (     string_is_equal(rel, CLOUD_SYNC_SERVER_MANIFEST)
         || strchr(rel, '\t') || strchr(rel, '\n'))
      return true;
   if (filestream_write(st->out, rel, (int64_t)_len) != (int64_t)_len)
      return false;
   /* A weak ETag is no version */
   if (etag && etag->data && etag->data[0] == '"' && !strchr(etag->data, '\n'))
   {
      _len = strlen(etag->data);
      if (     filestream_write(st->out, "\t", 1) != 1
            || filestream_write(st->out, etag->data, (int64_t)_len) != (int64_t)_len)
         return false;
   }
   return filestream_write(st->out, "\n", 1) == 1;
}

static void webdav_list_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   webdav_list_state_t  *st   = (webdav_list_state_t*)user_data;
   http_transfer_data_t *data = (http_transfer_data_t*)task_data;
   rxml_document_t      *doc  = NULL;
   /* MSVC does not follow that @ok goes with it, and /sdl fails the UWP
    * build on a pointer that it takes for unset (C4703) */
   struct rxml_node     *node = NULL;
   char                 *body = NULL;
   bool                  ok   = true;

   if (!st)
      return;
   if (webdav_retry_auth(data, &st->reauthed))
   {
      webdav_list_next(st);
      return;
   }
   /* No such collection: no files in it, and none at all without the
    * sync's own */
   if (data && data->status == 404)
      ok = true;
   else if (     !data || data->status < 200 || data->status >= 300
              || !data->data || !data->len
              || !(body = (char*)malloc(data->len + 1)))
   {
      if (data)
         webdav_log_http_failure("the list of files", data, err);
      webdav_list_finish(st, false);
      return;
   }
   else
   {
      memcpy(body, data->data, data->len);
      body[data->len] = '\0';
      /* A body with a NUL in it is no XML, and one cut short no list */
      if (     strlen(body) != data->len
            || !(doc = rxml_load_document_owned_opts(body, data->len,
                  RXML_OPT_STRICT_EOF, NULL))
            || !(node = webdav_xml_find(rxml_root_node(doc), "multistatus")))
         ok = false;
      for (node = ok ? node->children : NULL; node && ok; node = node->next)
      {
         const char *local = node->name ? strrchr(node->name, ':') : NULL;
         local = local ? local + 1 : node->name;
         if (local && string_is_equal_case_insensitive(local, "response"))
            ok = webdav_list_entry(st, node);
      }
      if (doc)
         rxml_free_document(doc);
      if (!ok)
      {
         RARCH_WARN("[webdav] Could not make out the server's list of files.\n");
         webdav_list_finish(st, false);
         return;
      }
   }
   st->dirs_at++;
   st->reauthed = false;
   webdav_list_next(st);
}

/* PROPFIND of the next collection, its members only */
static void webdav_list_next(webdav_list_state_t *st)
{
   static const char body[] =
      "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
      "<D:propfind xmlns:D=\"DAV:\"><D:prop><D:getetag/><D:resourcetype/></D:prop></D:propfind>";
   static const char depth[] = "Depth: 1\r\n";
   char       *url_encoded = st->scratch;
   const char *auth_header;
   char       *owned       = NULL;
   char       *with        = st->headers;
   size_t      auth_len;

   if (st->dirs_at >= st->dirs_count)
   {
      webdav_list_finish(st, true);
      return;
   }
   if (!webdav_url_for_path(url_encoded, sizeof(st->scratch), st->dirs[st->dirs_at], NULL))
   {
      webdav_list_finish(st, false);
      return;
   }
   RARCH_DBG("[webdav] PROPFIND %s\n", url_encoded);
   auth_header = webdav_get_auth_header("PROPFIND", url_encoded);
   auth_len    = auth_header ? strlen(auth_header) : 0;
   if (     auth_len + sizeof(depth) > sizeof(st->headers)
         && !(with = owned = (char*)malloc(auth_len + sizeof(depth))))
   {
      webdav_list_finish(st, false);
      return;
   }
   memcpy(with, auth_header ? auth_header : "", auth_len);
   memcpy(with + auth_len, depth, sizeof(depth));
   if (!task_push_http_transfer_with_content(url_encoded, "PROPFIND",
            body, STRLEN_CONST(body), "application/xml", true, false,
            with, webdav_list_cb, st))
      webdav_list_cb(NULL, NULL, st, NULL);
   free(owned);
}

static bool webdav_list(const char *file, cloud_sync_complete_handler_t cb,
      void *user_data)
{
   webdav_state_t      *webdav_st = webdav_state_get_ptr();
   webdav_list_state_t *st        = (webdav_list_state_t*)calloc(1, sizeof(*st));
   const char          *path      = strstr(webdav_st->url, "://");

   if (!st)
      return false;
   /* What the hrefs of the answers start with */
   path = path ? strchr(path + 3, '/') : NULL;
   if (     net_http_urldecode(st->base, sizeof(st->base) - 1, path ? path : "/") < 0
         || strlcpy(st->file, file, sizeof(st->file)) >= sizeof(st->file)
         || !webdav_list_push(st, "")
         || !(st->out = filestream_open(st->file, RETRO_VFS_FILE_ACCESS_WRITE,
               RETRO_VFS_FILE_ACCESS_HINT_NONE)))
   {
      if (st->dirs_count)
         free(st->dirs[0]);
      free(st->dirs);
      free(st);
      return false;
   }
   st->base_len = strlen(st->base);
   if (!st->base_len || st->base[st->base_len - 1] != '/')
   {
      st->base[st->base_len++] = '/';
      st->base[st->base_len]   = '\0';
   }
   st->cb        = cb;
   st->user_data = user_data;
   webdav_list_next(st);
   return true;
}

cloud_sync_driver_t cloud_sync_webdav = {
   webdav_sync_begin,
   webdav_sync_end,
   webdav_read,
   webdav_update,
   webdav_delete,
   "webdav", /* ident */
   CLOUD_SYNC_DRIVER_FLG_VERSIONS | CLOUD_SYNC_DRIVER_FLG_HASHES
      | CLOUD_SYNC_DRIVER_FLG_TELLS | CLOUD_SYNC_DRIVER_FLG_FINDS,
   webdav_sync_capture,
   webdav_list,
   8 /* the connections that net_http keeps */
};
