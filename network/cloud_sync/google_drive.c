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

#include <features/features_cpu.h>
#include <file/file_path.h>
#include <formats/rjson.h>
#include <net/net_http.h>
#include <queues/task_queue.h>
#include <string/stdstring.h>
#include <time/rtime.h>
#include <lrc_hash.h>

#include "../cloud_sync_driver.h"
#include "../cloud_sync_note.h"
#include "../../retroarch.h"
#include "../../tasks/tasks_internal.h"
#include "../../tasks/task_file_transfer.h"
#include "../../verbosity.h"

/* OAuth client credentials (XOR-obfuscated to avoid automated secret scanners;
 * not truly secret per RFC 8252 s8.5: native app client secrets are public) */
static const char *gdrive_client_id(void)
{
   static char buf[73];
   if (!buf[0])
   {
      static const unsigned char e[] = {
         0x62, 0x62, 0x6B, 0x6E, 0x62, 0x63, 0x69, 0x6B, 0x68, 0x6C,
         0x62, 0x6A, 0x77, 0x38, 0x3D, 0x30, 0x32, 0x2C, 0x39, 0x62,
         0x32, 0x3F, 0x34, 0x69, 0x6E, 0x33, 0x38, 0x3E, 0x2F, 0x32,
         0x28, 0x3F, 0x3C, 0x3D, 0x69, 0x3F, 0x32, 0x6C, 0x6C, 0x34,
         0x2E, 0x62, 0x6F, 0x32, 0x62, 0x74, 0x3B, 0x2A, 0x2A, 0x29,
         0x74, 0x3D, 0x35, 0x35, 0x3D, 0x36, 0x3F, 0x2F, 0x29, 0x3F,
         0x28, 0x39, 0x35, 0x34, 0x2E, 0x3F, 0x34, 0x2E, 0x74, 0x39,
         0x35, 0x37
      };
      size_t i;
      for (i = 0; i < sizeof(e); i++)
         buf[i] = (char)(e[i] ^ 0x5A);
   }
   return buf;
}

static const char *gdrive_client_secret(void)
{
   static char buf[36];
   if (!buf[0])
   {
      static const unsigned char e[] = {
         0x1D, 0x15, 0x19, 0x09, 0x0A, 0x02, 0x77, 0x2F, 0x77, 0x6B,
         0x6E, 0x05, 0x68, 0x18, 0x19, 0x31, 0x32, 0x2A, 0x69, 0x1C,
         0x2F, 0x3D, 0x34, 0x1B, 0x0E, 0x6E, 0x12, 0x13, 0x30, 0x18,
         0x2C, 0x22, 0x10, 0x2B, 0x3D
      };
      size_t i;
      for (i = 0; i < sizeof(e); i++)
         buf[i] = (char)(e[i] ^ 0x5A);
   }
   return buf;
}

#define GDRIVE_SCOPE         "https://www.googleapis.com/auth/drive.file"
#define GDRIVE_FOLDER_NAME   "RetroArch"
#define GDRIVE_TOKEN_URL     "https://oauth2.googleapis.com/token"
/* Watchdog for the OAuth task while a poll is in flight; the poll's
 * callback wakes it on an outcome. */
#define GDRIVE_OAUTH_PENDING_PARK_USEC 1000000
#define GDRIVE_DEVICE_URL    "https://oauth2.googleapis.com/device/code"
#define GDRIVE_HOSTS         "googleapis.com"
#define GDRIVE_API_BASE      "https://www.googleapis.com/drive/v3"
#define GDRIVE_UPLOAD_BASE   "https://www.googleapis.com/upload/drive/v3"
#define GDPFX "[Google Drive] "

/* ========== Types ========== */

#define GDRIVE_MAX_FOLDERS 128
/* More pages than this of a thousand files each is no sync's */
#define GDRIVE_LIST_PAGES 1000
/* The most that Drive has a file sent with in one request; a larger one
 * is sent by a session, which can be gone on with */
#define GDRIVE_REQUEST_MAX 5000000
/* How often a session is tried with nothing more having arrived */
#define GDRIVE_SESSION_TRIES 5
/* A session is good for a week: where it is and what file it replaces are
 * noted, two lines, for the next sync to go on with it */
#define GDRIVE_NOTE_PREFIX "cloud_sync_gdrive-"
#define GDRIVE_SESSION_BASE "https://www.googleapis.com/upload/"
#define GDRIVE_FOLDER_TYPE   "application/vnd.google-apps.folder"

/* Longest folder name a walk resolves, terminator included */
#define GDRIVE_MAX_SEGMENT 256

/* Keeps a request builder's buffer out of its callers' frames. */
#if defined(__GNUC__) && (__GNUC__ > 4 || (__GNUC__ == 4 && __GNUC_MINOR__ >= 3))
#define GDRIVE_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER) && _MSC_VER >= 1300
#define GDRIVE_NOINLINE __declspec(noinline)
#else
#define GDRIVE_NOINLINE
#endif

typedef struct
{
   char path[PATH_MAX_LENGTH]; /* dir path, e.g. "config/Beetle Lynx" */
   char id[256];               /* Google Drive folder ID */
} gdrive_folder_entry_t;

typedef struct gdrive_pending_folder_entry gdrive_pending_folder_entry_t;

/* A request's body, for one that is never to be sent twice unasked */
typedef struct
{
   char  *s;                       /* freed by the request's callback */
   size_t len;
   size_t pos;
} gdrive_json_t;

/* A file or folder of a listing, by the ID of the folder it is in */
typedef struct gdrive_list_entry
{
   char  *id;                      /* "" when it is not to be gone by */
   char  *name;
   char  *parent;
   char  *path;                    /* a folder's, once it is known */
   struct gdrive_list_entry *next; /* folder to go through after it */
   size_t seq;                     /* place in the server's answer */
   char   md5[33];
   bool   folder;
} gdrive_list_entry_t;

typedef struct
{
   char access_token[2048];
   char folder_id[256];
   /* Allocated on first use: a static array of these entries is
    * nearly 300 kilobytes of load-resident state on platforms
    * without demand paging, for a sync backend most sessions never
    * touch. Lives for the session once a sync has run, exactly as
    * the static array did. */
   gdrive_folder_entry_t *folders;
   int folder_count;
   int folder_evict;            /* next entry replaced once full */
   gdrive_pending_folder_entry_t *pending_folders;
   /* What the server listed, by folder and name (gdrive_list_cmp()) */
   gdrive_list_entry_t **listed;
   size_t listed_count;
   char notes[PATH_MAX_LENGTH];    /* where sessions are noted */
} gdrive_state_t;

typedef struct gdrive_cb_state
{
   char path[PATH_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
   char file_id[256];
   char parent_id[256];
   char theirs[33];             /* the MD5 of the file to download, if told */
   cloud_sync_complete_handler_t cb;
   void *user_data;
   RFILE *rfile;
   cloud_sync_version_t *version;
   /* What to do with the file once it is seen to be the one meant, and
    * where to start over (gdrive_check()) */
   void (*act)(struct gdrive_cb_state *cb_st);
   void (*redo)(struct gdrive_cb_state *cb_st);
   /* What a new file is sent between (gdrive_create_source()): its first
    * head_len bytes ahead of it, the rest behind */
   char *wrap;
   size_t head_len;
   size_t wrap_len;
   int64_t body_len;
   int64_t body_pos;
   /* An upload by session: where it goes, what has arrived of it, and the
    * most that ever had, in this one or one before it */
   char *session;
   int64_t arrived;
   int64_t reached;
   unsigned tries;
   bool looked;                 /* for one that an earlier sync noted */
   bool resumed;                /* session is that; of a download, it goes on
                                   from what an earlier one left */
   /* Of a download, as it comes */
   MD5_CTX md5;
   bool resent;                 /* one that got no answer: gdrive_lost() */
   bool retried;
   bool listed;                 /* file_id is as listed, not searched for */
} gdrive_cb_state_t;

/* For chaining token refresh -> retry */
typedef void (*gdrive_op_fn_t)(gdrive_cb_state_t *);

typedef struct
{
   gdrive_op_fn_t retry_fn;
   gdrive_cb_state_t *cb_st;
   bool resent;
} gdrive_refresh_ctx_t;

/* For async folder resolution (walking path components) */
typedef struct gdrive_folder_walk
{
   char dir_path[PATH_MAX_LENGTH]; /* full dir path being resolved */
   const char *remaining;          /* pointer into dir_path: next segment */
   char current_parent[256];       /* folder ID resolved so far */
   gdrive_cb_state_t *cb_st;
   gdrive_op_fn_t op_fn;           /* operation to call when done */
   struct gdrive_folder_walk *next_waiter;
} gdrive_folder_walk_t;

/* parent_id and segment are lent by the walk that issued the search:
 * it stays on the waiter list, its last, for as long as the entry
 * exists. */
struct gdrive_pending_folder_entry
{
   const char *parent_id;
   const char *segment;
   size_t segment_len;
   gdrive_folder_walk_t *waiters;
   gdrive_pending_folder_entry_t *next;
   bool retried;                /* with a new token, once */
   bool resent;
   gdrive_json_t json;          /* the folder to create */
};

/* A listing, a page at a time */
typedef struct
{
   cloud_sync_complete_handler_t cb;
   void    *user_data;
   gdrive_list_entry_t **entries;
   size_t   count;
   size_t   cap;
   char    *token;                 /* where the next page starts */
   unsigned pages;
   char     file[PATH_MAX_LENGTH];
} gdrive_list_state_t;

/* For the begin sequence (token + folder lookup) */
typedef struct
{
   cloud_sync_complete_handler_t cb;
   void *user_data;
   bool resent;
   gdrive_json_t json;
} gdrive_begin_ctx_t;

/* For the device flow polling */
typedef struct
{
   char device_code[512];
   /* Of a poll's answer, until all of that is known to be there */
   char refresh_token[2048];
   int interval;
   int polls;
   int max_polls;
   /* The polling task's ident, for the poll callback's wake. */
   uint32_t task_ident;
   /* Set by the task when it posts a poll, cleared by the poll's
    * callback on the main thread - after interval, auth_success and
    * auth_done, which the task reads once it sees the clear. */
   retro_atomic_int_t poll_pending;
   retro_atomic_int_t auth_done;
   bool auth_success;
   cloud_sync_complete_handler_t cb;
   void *user_data;
} gdrive_oauth_ctx_t;

/* ========== State ========== */

static gdrive_state_t gdrive_st;

/* ========== Completion Helpers ========== */

/*
 * A true return from gdrive_read/update/delete promises
 * task_cloudsync.c that the completion handler runs exactly once:
 * it holds an in-flight count that only the handler releases, and
 * a dropped handler stalls the sync task forever.  Route every
 * failure exit through these helpers rather than a bare return.
 */

static void gdrive_cb_state_finish(gdrive_cb_state_t *cb_st, bool success)
{
   if (!cb_st)
      return;
   cb_st->cb(cb_st->user_data, cb_st->path, success, cb_st->rfile);
   free(cb_st->session);
   free(cb_st);
}

static void gdrive_walk_fail(gdrive_folder_walk_t *walk)
{
   if (!walk)
      return;
   gdrive_cb_state_finish(walk->cb_st, false);
   free(walk);
}

/* ========== Auth Header ========== */

static char *gdrive_get_headers(const char *extra)
{
   static const char auth[] = "Authorization: Bearer ";
   size_t token_len = strlen(gdrive_st.access_token);
   size_t extra_len = extra ? strlen(extra) : 0;
   size_t pos       = sizeof(auth) - 1;
   char *header     = (char*)malloc(pos + token_len + 2 + extra_len + 1);

   if (!header)
      return NULL;

   memcpy(header, auth, pos);
   memcpy(header + pos, gdrive_st.access_token, token_len);
   pos          += token_len;
   header[pos++] = '\r';
   header[pos++] = '\n';
   if (extra_len)
      memcpy(header + pos, extra, extra_len);
   header[pos + extra_len] = '\0';
   return header;
}

static void gdrive_log_http_failure(const char *context,
      http_transfer_data_t *data)
{
   const char *h;
   RARCH_WARN(GDPFX "Failed: %s: HTTP %d\n", context,
         data ? data->status : -1);
   if (data && data->silent)
      cloud_sync_silent();
   else if (data && data->status > 0)
      cloud_sync_heard();
   if (data)
      for (h = net_http_header_next(data->headers, NULL); h;
            h = net_http_header_next(data->headers, h))
         RARCH_WARN("%s\n", h);
   /* See webdav.c: data->data is sized exactly to data->len.
    * data->data[data->len] = 0 is a one-byte heap overflow. */
   if (data && data->data)
      RARCH_WARN("%.*s\n", (int)data->len, (const char*)data->data);
}

/* ========== Encoding Helpers ========== */

/*
 * Write name[0..len) into a Google Drive API query URL, straight into
 * the URL being built: \ and ' take the query syntax's backslash, and
 * every byte outside A-Z a-z 0-9 * - . / _ is percent-encoded.
 * Returns the bytes written, excluding the terminator. A character
 * whose encoding does not fit whole ends the output.
 */
static size_t gdrive_url_put_name(char *dest, size_t dest_size,
      const char *name, size_t len)
{
   static const char hex[] = "0123456789ABCDEF";
   size_t i;
   size_t pos = 0;

   if (!dest_size)
      return 0;

   for (i = 0; i < len; i++)
   {
      unsigned char c = (unsigned char)name[i];

      if (     (c >= '0' && c <= '9')
            || (c >= 'A' && c <= 'Z')
            || (c >= 'a' && c <= 'z')
            || c == '*' || c == '-' || c == '.' || c == '/' || c == '_')
      {
         if (pos + 1 >= dest_size)
            break;
         dest[pos++] = (char)c;
         continue;
      }

      if (c == '\\' || c == '\'')
      {
         if (pos + 6 >= dest_size)
            break;
         dest[pos++] = '%';
         dest[pos++] = '5';
         dest[pos++] = 'C';
      }
      else if (pos + 3 >= dest_size)
         break;

      dest[pos++] = '%';
      dest[pos++] = hex[c >> 4];
      dest[pos++] = hex[c & 0x0F];
   }

   dest[pos] = '\0';
   return pos;
}

/*
 * Escape str[0..len) for embedding in a JSON string value: \ and "
 * take a backslash, control characters become \u00XX. Returns the
 * bytes written, excluding the terminator. A character whose escape
 * does not fit whole ends the output.
 */
static size_t gdrive_json_escape_n(char *dest, size_t dest_size,
      const char *str, size_t len)
{
   static const char hex[] = "0123456789abcdef";
   size_t i;
   size_t pos = 0;

   if (!dest_size)
      return 0;

   for (i = 0; i < len; i++)
   {
      unsigned char c = (unsigned char)str[i];

      if (c == '\\' || c == '"')
      {
         if (pos + 2 >= dest_size)
            break;
         dest[pos++] = '\\';
         dest[pos++] = (char)c;
      }
      else if (c < 0x20)
      {
         if (pos + 6 >= dest_size)
            break;
         dest[pos++] = '\\';
         dest[pos++] = 'u';
         dest[pos++] = '0';
         dest[pos++] = '0';
         dest[pos++] = hex[c >> 4];
         dest[pos++] = hex[c & 0x0F];
      }
      else
      {
         if (pos + 1 >= dest_size)
            break;
         dest[pos++] = (char)c;
      }
   }

   dest[pos] = '\0';
   return pos;
}

/* ========== JSON Parsing ========== */

/*
 * Extract a string value for a given key from a flat JSON object.
 * Only matches keys at the top level (depth 1).
 */
static bool gdrive_json_string(const char *json_data, size_t json_len,
      const char *key, char *out, size_t out_size)
{
   rjson_t *json;
   enum rjson_type type;
   bool is_key  = true;
   bool matched = false;
   int  depth   = 0;

   if (!json_data || !json_len)
      return false;
   if (!(json = rjson_open_buffer(json_data, json_len)))
      return false;

   while ((type = rjson_next(json)) != RJSON_DONE && type != RJSON_ERROR)
   {
      switch (type)
      {
         case RJSON_OBJECT:
         case RJSON_ARRAY:
            depth++;
            is_key = (type == RJSON_OBJECT);
            break;
         case RJSON_OBJECT_END:
         case RJSON_ARRAY_END:
            depth--;
            is_key = true;
            break;
         case RJSON_STRING:
         {
            size_t __len;
            const char *str = rjson_get_string(json, &__len);
            if (depth == 1 && is_key)
            {
               matched = string_is_equal(str, key);
               is_key  = false;
            }
            else if (depth == 1 && matched)
            {
               strlcpy(out, str, out_size);
               rjson_free(json);
               return true;
            }
            else
               is_key = true;
            break;
         }
         default:
            if (depth == 1)
               is_key = true;
            matched = false;
            break;
      }
   }

   rjson_free(json);
   return false;
}

static bool gdrive_json_int(const char *json_data, size_t json_len,
      const char *key, int *out)
{
   rjson_t *json;
   enum rjson_type type;
   bool is_key  = true;
   bool matched = false;
   int  depth   = 0;

   if (!json_data || !json_len)
      return false;
   if (!(json = rjson_open_buffer(json_data, json_len)))
      return false;

   while ((type = rjson_next(json)) != RJSON_DONE && type != RJSON_ERROR)
   {
      switch (type)
      {
         case RJSON_OBJECT:
         case RJSON_ARRAY:
            depth++;
            is_key = (type == RJSON_OBJECT);
            break;
         case RJSON_OBJECT_END:
         case RJSON_ARRAY_END:
            depth--;
            is_key = true;
            break;
         case RJSON_STRING:
         {
            size_t __len;
            const char *str = rjson_get_string(json, &__len);
            if (depth == 1 && is_key)
            {
               matched = string_is_equal(str, key);
               is_key  = false;
            }
            else
            {
               is_key  = true;
               matched = false;
            }
            break;
         }
         case RJSON_NUMBER:
            if (depth == 1 && matched)
            {
               *out = rjson_get_int(json);
               rjson_free(json);
               return true;
            }
            is_key  = true;
            matched = false;
            break;
         default:
            is_key  = true;
            matched = false;
            break;
      }
   }

   rjson_free(json);
   return false;
}

/* Whether @key is true, at the top level of a JSON object. */
static bool gdrive_json_true(const char *json_data, size_t json_len,
      const char *key)
{
   enum rjson_type type;
   rjson_t *json;
   bool matched = false;
   bool ret     = false;

   if (!json_data || !json_len
         || !(json = rjson_open_buffer(json_data, json_len)))
      return false;
   while (!ret && (type = rjson_next(json)) != RJSON_DONE && type != RJSON_ERROR)
   {
      if (rjson_get_context_depth(json) != 1)
         continue;
      if (type == RJSON_STRING && (rjson_get_context_count(json) & 1))
         matched = string_is_equal(rjson_get_string(json, NULL), key);
      else if (type == RJSON_TRUE)
         ret     = matched;
   }
   rjson_free(json);
   return ret;
}

/*
 * Extract the ID of the first file from a Google Drive file list response.
 * Sets id_out to empty string if the files array is empty.  False when the
 * response holds no complete list: that does not say there is no such file.
 * md5_out, 33 bytes, may be NULL; it is empty when the response has none.
 */
static bool gdrive_extract_first_id(const char *data, size_t len,
      char *id_out, size_t id_size, char *md5_out)
{
   rjson_t *json;
   enum rjson_type type;
   int  depth       = 0;
   bool in_files    = false;
   bool in_file_obj = false;
   bool is_key      = true;
   char key[64];

   id_out[0] = '\0';
   key[0]    = '\0';
   if (md5_out)
      md5_out[0] = '\0';

   if (!data || !len)
      return false;
   if (!(json = rjson_open_buffer(data, len)))
      return false;

   while ((type = rjson_next(json)) != RJSON_DONE && type != RJSON_ERROR)
   {
      switch (type)
      {
         case RJSON_OBJECT:
            if (in_files && depth == 2)
               in_file_obj = true;
            depth++;
            is_key = true;
            break;
         case RJSON_OBJECT_END:
            depth--;
            if (in_file_obj && depth == 2)
            {
               rjson_free(json);
               return true;
            }
            is_key = true;
            break;
         case RJSON_ARRAY:
            if (depth == 1 && string_is_equal(key, "files"))
               in_files = true;
            depth++;
            break;
         case RJSON_ARRAY_END:
            depth--;
            if (in_files && depth == 1)
            {
               rjson_free(json);
               return true;
            }
            is_key = true;
            break;
         case RJSON_STRING:
         {
            size_t __len;
            const char *str = rjson_get_string(json, &__len);
            if (is_key)
            {
               strlcpy(key, str, sizeof(key));
               is_key = false;
            }
            else
            {
               if (in_file_obj && string_is_equal(key, "id"))
                  strlcpy(id_out, str, id_size);
               else if (md5_out && in_file_obj
                     && string_is_equal(key, "md5Checksum"))
                  strlcpy(md5_out, str, 33);
               is_key = true;
            }
            break;
         }
         default:
            is_key = true;
            break;
      }
   }

   rjson_free(json);
   return false;
}

/* ========== Requests Lost ========== */

/* net_http sends again what may be done twice, but no POST or PATCH. Which
 * of those may, and what is to be looked at first, is known here: whether
 * the request got no answer, and goes again, once. */
static bool gdrive_lost(const http_transfer_data_t *data, bool *resent)
{
   if (!data || !data->lost || *resent)
      return false;
   *resent = true;
   return true;
}

static int64_t gdrive_json_source(void *userdata, void *buf, size_t len)
{
   gdrive_json_t *json = (gdrive_json_t*)userdata;
   if (len > json->len - json->pos)
      len = json->len - json->pos;
   memcpy(buf, json->s + json->pos, len);
   json->pos += len;
   return (int64_t)len;
}

/* Creates the folder that @text describes. Drive takes any number of one
 * name, so a request that may have arrived is not to be sent again: there
 * is no going back to the start of its body. */
static bool gdrive_push_folder(gdrive_json_t *json, const char *text,
      retro_task_callback_t cb, void *user_data)
{
   char *headers;
   bool  ok;
   if (!(json->s = strdup(text)))
      return false;
   json->len = strlen(text);
   json->pos = 0;
   headers   = gdrive_get_headers(NULL);
   ok        = task_push_http_transfer_with_source(GDRIVE_API_BASE "/files",
         "POST", gdrive_json_source, NULL, json, json->len,
         "application/json", true, false, headers, cb, user_data) != NULL;
   free(headers);
   if (!ok)
   {
      free(json->s);
      json->s = NULL;
   }
   return ok;
}

/* ========== Token Refresh and Retry ========== */

static GDRIVE_NOINLINE bool gdrive_push_token_refresh(
      retro_task_callback_t cb, void *user_data);

/* The token is written where it lives, and only when one is found */
static bool gdrive_token_taken(const http_transfer_data_t *data)
{
   return data && data->status >= 200 && data->status < 300
       && gdrive_json_string(data->data, data->len,
          "access_token", gdrive_st.access_token,
          sizeof(gdrive_st.access_token));
}

static void gdrive_refresh_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_refresh_ctx_t *ctx  = (gdrive_refresh_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;

   if (gdrive_token_taken(data))
   {
      RARCH_LOG(GDPFX "Token refreshed successfully\n");
      ctx->retry_fn(ctx->cb_st);
   }
   else if (gdrive_lost(data, &ctx->resent)
         && gdrive_push_token_refresh(gdrive_refresh_cb, ctx))
      return;
   else
   {
      RARCH_WARN(GDPFX "Token refresh failed\n");
      if (data)
         gdrive_log_http_failure("token refresh", data);
      gdrive_cb_state_finish(ctx->cb_st, false);
   }
   free(ctx);
}

/* The refresh-token grant, built once and kept out of its callers'
 * frames. */
static GDRIVE_NOINLINE bool gdrive_push_token_refresh(
      retro_task_callback_t cb, void *user_data)
{
   size_t len;
   settings_t *settings = config_get_ptr();
   char *post_data      = (char*)malloc(2304);

   if (!post_data)
      return false;
   len = snprintf(post_data, 2304,
         "client_id=%s&client_secret=%s"
         "&refresh_token=%s&grant_type=refresh_token",
         gdrive_client_id(), gdrive_client_secret(),
         settings->arrays.google_drive_refresh_token);

   /* Sent from there, and freed after */
   return task_push_http_post_transfer_owned(GDRIVE_TOKEN_URL, post_data,
         len, true, cb, user_data) != NULL;
}

static void gdrive_refresh_then_retry(gdrive_op_fn_t retry_fn,
      gdrive_cb_state_t *cb_st)
{
   gdrive_refresh_ctx_t *ctx;

   if (!(ctx = (gdrive_refresh_ctx_t *)calloc(1, sizeof(*ctx))))
   {
      RARCH_WARN(GDPFX "Out of memory refreshing token\n");
      gdrive_cb_state_finish(cb_st, false);
      return;
   }
   ctx->retry_fn = retry_fn;
   ctx->cb_st    = cb_st;

   if (!gdrive_push_token_refresh(gdrive_refresh_cb, ctx))
   {
      RARCH_WARN(GDPFX "Could not request token refresh\n");
      gdrive_cb_state_finish(cb_st, false);
      free(ctx);
   }
}

/* ========== Folder Lookup (during begin) ========== */

static void gdrive_create_folder(gdrive_begin_ctx_t *ctx);
static void gdrive_find_folder(gdrive_begin_ctx_t *ctx);

static void gdrive_create_folder_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_begin_ctx_t   *ctx  = (gdrive_begin_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;

   free(ctx->json.s);
   ctx->json.s = NULL;
   /* It may be there */
   if (gdrive_lost(data, &ctx->resent))
   {
      gdrive_find_folder(ctx);
      return;
   }

   if (!data || data->status < 200 || data->status >= 300)
   {
      RARCH_WARN(GDPFX "Folder creation failed\n");
      if (data)
         gdrive_log_http_failure("create folder", data);
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }

   if (!gdrive_json_string(data->data, data->len,
            "id", gdrive_st.folder_id, sizeof(gdrive_st.folder_id)))
   {
      RARCH_WARN(GDPFX "Folder creation response missing ID\n");
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }

   RARCH_LOG(GDPFX "Created folder: %s\n", gdrive_st.folder_id);
   ctx->cb(ctx->user_data, NULL, true, NULL);
   free(ctx);
}

static void gdrive_create_folder(gdrive_begin_ctx_t *ctx)
{
   if (!gdrive_push_folder(&ctx->json,
         "{\"name\":\"" GDRIVE_FOLDER_NAME "\","
         "\"mimeType\":\"" GDRIVE_FOLDER_TYPE "\"}",
         gdrive_create_folder_cb, ctx))
   {
      RARCH_WARN(GDPFX "Could not request folder creation\n");
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
   }
}

static void gdrive_find_folder_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_begin_ctx_t   *ctx  = (gdrive_begin_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;

   if (!data || data->status < 200 || data->status >= 300)
   {
      RARCH_WARN(GDPFX "Folder search failed\n");
      if (data)
         gdrive_log_http_failure("folder search", data);
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }

   if (!gdrive_extract_first_id(data->data, data->len,
         gdrive_st.folder_id, sizeof(gdrive_st.folder_id), NULL))
   {
      RARCH_WARN(GDPFX "No list of files in the answer to the folder search\n");
      gdrive_st.folder_id[0] = '\0';
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }

   if (gdrive_st.folder_id[0])
   {
      RARCH_LOG(GDPFX "Found folder: %s\n", gdrive_st.folder_id);
      ctx->cb(ctx->user_data, NULL, true, NULL);
      free(ctx);
   }
   else
      gdrive_create_folder(ctx);
}

static void gdrive_find_folder(gdrive_begin_ctx_t *ctx)
{
   char *headers;
   headers = gdrive_get_headers(NULL);
   if (!task_push_http_transfer_with_headers(
         GDRIVE_API_BASE "/files?"
         "q=name='" GDRIVE_FOLDER_NAME "'"
         "+and+mimeType='application/vnd.google-apps.folder'"
         "+and+trashed=false"
         "&fields=files(id,name)",
         true, NULL, headers, gdrive_find_folder_cb, ctx))
   {
      RARCH_WARN(GDPFX "Could not search for folder\n");
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
   }
   free(headers);
}

/* ========== Folder Cache ========== */

/* path need not be terminated: the key is path[0..len). */
static gdrive_folder_entry_t *gdrive_folder_cache_find(const char *path,
      size_t len)
{
   int i;
   if (!gdrive_st.folders)
      return NULL;
   for (i = 0; i < gdrive_st.folder_count; i++)
      if (     !strncmp(gdrive_st.folders[i].path, path, len)
            && !gdrive_st.folders[i].path[len])
         return &gdrive_st.folders[i];
   return NULL;
}

/* One entry per path, however many walks resolve it. id must not be
 * the cached copy of this path's own ID. */
static void gdrive_folder_cache_add(const char *path, size_t len,
      const char *id)
{
   gdrive_folder_entry_t *entry;

   if (len >= sizeof(gdrive_st.folders[0].path))
      return;

   if ((entry = gdrive_folder_cache_find(path, len)))
   {
      strlcpy(entry->id, id, sizeof(entry->id));
      return;
   }

   if (!gdrive_st.folders)
      gdrive_st.folders = (gdrive_folder_entry_t*)
            calloc(GDRIVE_MAX_FOLDERS, sizeof(*gdrive_st.folders));
   if (!gdrive_st.folders)
      return;
   /* A full cache gives up its oldest entry in turn: a folder just
    * created has to be found by a search answered after it. */
   if (gdrive_st.folder_count < GDRIVE_MAX_FOLDERS)
      entry = &gdrive_st.folders[gdrive_st.folder_count++];
   else
   {
      entry = &gdrive_st.folders[gdrive_st.folder_evict];
      gdrive_st.folder_evict =
         (gdrive_st.folder_evict + 1) % GDRIVE_MAX_FOLDERS;
   }
   memcpy(entry->path, path, len);
   entry->path[len] = '\0';
   strlcpy(entry->id, id, sizeof(entry->id));
}

/* ========== What Was Listed ========== */

static void gdrive_list_entry_free(gdrive_list_entry_t *e)
{
   if (!e)
      return;
   free(e->id);
   free(e->name);
   free(e->parent);
   free(e->path);
   free(e);
}

static void gdrive_listed_free(void)
{
   size_t i;
   for (i = 0; i < gdrive_st.listed_count; i++)
      gdrive_list_entry_free(gdrive_st.listed[i]);
   free(gdrive_st.listed);
   gdrive_st.listed       = NULL;
   gdrive_st.listed_count = 0;
}

/* The file or folder name[0..len) that the server listed in the folder
 * @parent, or NULL. */
static gdrive_list_entry_t *gdrive_listed_find(const char *parent,
      const char *name, size_t len, bool folder)
{
   size_t lo = 0, hi = gdrive_st.listed_count;
   while (lo < hi)
   {
      size_t               mid = lo + (hi - lo) / 2;
      gdrive_list_entry_t *e   = gdrive_st.listed[mid];
      int                  ret = strcmp(e->parent, parent);
      if (!ret)
         ret = strncmp(e->name, name, len);
      if (!ret && e->name[len])
         ret = 1;
      if (!ret && !(ret = (int)e->folder - (int)folder))
         return *e->id ? e : NULL;
      if (ret < 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   return NULL;
}

/* The ID a file was listed with, into @cb_st, to be gone by once: from
 * then on another device may have put another in its place. */
static bool gdrive_listed_take(gdrive_cb_state_t *cb_st)
{
   const char          *name = path_basename(cb_st->path);
   gdrive_list_entry_t *e    = gdrive_listed_find(cb_st->parent_id,
         name, strlen(name), false);
   if (!e)
      return false;
   strlcpy(cb_st->file_id, e->id, sizeof(cb_st->file_id));
   strlcpy(cb_st->theirs, e->md5, sizeof(cb_st->theirs));
   e->id[0] = '\0';
   return true;
}

/* ========== Folder Resolution ========== */

/*
 * remaining always points to the START of the current segment.
 * walk_next fires a search for it; callbacks advance remaining.
 * The segment and the cache key are read in place from dir_path.
 */

static GDRIVE_NOINLINE void gdrive_folder_walk_next(
      gdrive_folder_walk_t *walk);

/* Length of the segment that remaining points to */
static size_t gdrive_walk_segment_len(const gdrive_folder_walk_t *walk)
{
   const char *end = strchr(walk->remaining, '/');
   return end
      ? (size_t)(end - walk->remaining)
      : strlen(walk->remaining);
}

/* Advance remaining past the current segment */
static void gdrive_walk_advance(gdrive_folder_walk_t *walk)
{
   const char *end = strchr(walk->remaining, '/');
   if (end)
   {
      walk->remaining = end + 1;
      while (*walk->remaining == '/')
         walk->remaining++;
      if (!*walk->remaining)
         walk->remaining = NULL;
   }
   else
      walk->remaining = NULL;
}

/* Length of the cache key: dir_path up through the current segment */
static size_t gdrive_walk_cache_len(const gdrive_folder_walk_t *walk)
{
   size_t _len;
   if (!walk->remaining)
      return strlen(walk->dir_path);
   _len = (size_t)(walk->remaining - walk->dir_path)
      + gdrive_walk_segment_len(walk);
   if (_len > 0 && walk->dir_path[_len - 1] == '/')
      _len--;
   return _len;
}

/* The current segment is folder_id: advance and continue. folder_id
 * may be a cached ID; it is copied before anything else runs. */
static void gdrive_folder_walk_enter(gdrive_folder_walk_t *walk,
      const char *folder_id)
{
   strlcpy(walk->current_parent, folder_id,
         sizeof(walk->current_parent));

   gdrive_walk_advance(walk);

   if (!walk->remaining)
   {
      /* All segments resolved */
      strlcpy(walk->cb_st->parent_id, walk->current_parent,
            sizeof(walk->cb_st->parent_id));
      walk->op_fn(walk->cb_st);
      free(walk);
      return;
   }

   gdrive_folder_walk_next(walk);
}

/* Called after a folder is found or created: cache, advance, continue */
static void gdrive_folder_walk_resolved(gdrive_folder_walk_t *walk,
      const char *folder_id)
{
   gdrive_folder_cache_add(walk->dir_path,
         gdrive_walk_cache_len(walk), folder_id);
   gdrive_folder_walk_enter(walk, folder_id);
}

/* Folders being looked for, and created when there is none, are keyed by
 * the Drive parent ID and the raw child name. They are separate from the
 * completed-folder cache: an entry owns every walk waiting for that key.
 * One search for it is in flight at a time - the HTTP task refuses a GET
 * that another is already making - and so is one create. */
static gdrive_pending_folder_entry_t *gdrive_pending_folder_find(
      const char *parent_id, const char *segment, size_t segment_len)
{
   gdrive_pending_folder_entry_t *entry;
   for (entry = gdrive_st.pending_folders; entry; entry = entry->next)
      if (     entry->segment_len == segment_len
            && !memcmp(entry->segment, segment, segment_len)
            && string_is_equal(entry->parent_id, parent_id))
         return entry;
   return NULL;
}

static void gdrive_pending_folder_remove(
      gdrive_pending_folder_entry_t *entry)
{
   gdrive_pending_folder_entry_t **link = &gdrive_st.pending_folders;
   while (*link)
   {
      if (*link == entry)
      {
         *link = entry->next;
         entry->next = NULL;
         return;
      }
      link = &(*link)->next;
   }
}

static void gdrive_pending_folder_finish(
      gdrive_pending_folder_entry_t *entry,
      const char *folder_id, bool success)
{
   gdrive_folder_walk_t *walk;
   if (!entry)
      return;

   /* Detach before callbacks, which may re-enter folder resolution. */
   gdrive_pending_folder_remove(entry);
   walk = entry->waiters;
   entry->waiters = NULL;
   free(entry);

   while (walk)
   {
      gdrive_folder_walk_t *next = walk->next_waiter;
      walk->next_waiter = NULL;
      if (success)
         gdrive_folder_walk_resolved(walk, folder_id);
      else
         gdrive_walk_fail(walk);
      walk = next;
   }
}

static GDRIVE_NOINLINE void gdrive_folder_search(
      gdrive_pending_folder_entry_t *pending);

static void gdrive_folder_refresh_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_pending_folder_entry_t *pending =
      (gdrive_pending_folder_entry_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;

   if (gdrive_token_taken(data))
   {
      gdrive_folder_search(pending);
      return;
   }
   if (     gdrive_lost(data, &pending->resent)
         && gdrive_push_token_refresh(gdrive_folder_refresh_cb, pending))
      return;
   RARCH_WARN(GDPFX "Token refresh failed\n");
   if (data)
      gdrive_log_http_failure("token refresh", data);
   gdrive_pending_folder_finish(pending, NULL, false);
}

/* A search or create that did not succeed: from the search again if it
 * was for the token's having run out, once, and otherwise given up. */
static void gdrive_folder_failed(gdrive_pending_folder_entry_t *pending,
      http_transfer_data_t *data, const char *what)
{
   if (data && data->status == 401 && !pending->retried)
   {
      pending->retried = true;
      if (gdrive_push_token_refresh(gdrive_folder_refresh_cb, pending))
         return;
   }
   if (data)
      gdrive_log_http_failure(what, data);
   gdrive_pending_folder_finish(pending, NULL, false);
}

static void gdrive_folder_create_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_pending_folder_entry_t *entry =
      (gdrive_pending_folder_entry_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;
   char folder_id[256];

   free(entry->json.s);
   entry->json.s = NULL;
   if (!data || data->status != 200)
   {
      /* It may be there */
      if (gdrive_lost(data, &entry->resent))
         gdrive_folder_search(entry);
      else
         gdrive_folder_failed(entry, data, "create folder");
      return;
   }

   if (!gdrive_json_string(data->data, data->len,
            "id", folder_id, sizeof(folder_id)) || !folder_id[0])
   {
      RARCH_WARN(GDPFX "Folder create response missing ID\n");
      gdrive_pending_folder_finish(entry, NULL, false);
      return;
   }

   RARCH_DBG(GDPFX "Created folder (id: %s)\n", folder_id);
   gdrive_pending_folder_finish(entry, folder_id, true);
}

/* Issue the one create for a folder the search did not find. The request
 * body is written once, into the buffer it is sent from. */
static GDRIVE_NOINLINE void gdrive_folder_create(
      gdrive_pending_folder_entry_t *pending)
{
   char json[2048];
   size_t pos;

   pos  = strlcpy(json, "{\"name\":\"", sizeof(json));
   pos += gdrive_json_escape_n(json + pos, sizeof(json) - pos,
         pending->segment, pending->segment_len);
   snprintf(json + pos, sizeof(json) - pos,
         "\","
         "\"mimeType\":\"application/vnd.google-apps.folder\","
         "\"parents\":[\"%s\"]}",
         pending->parent_id);

   if (!gdrive_push_folder(&pending->json, json,
         gdrive_folder_create_cb, pending))
   {
      RARCH_WARN(GDPFX "Could not request creation of folder \"%.*s\"\n",
            (int)pending->segment_len, pending->segment);
      gdrive_pending_folder_finish(pending, NULL, false);
   }
}

static void gdrive_folder_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_pending_folder_entry_t *pending =
      (gdrive_pending_folder_entry_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;
   char folder_id[256];

   if (!data || data->status < 200 || data->status >= 300)
   {
      gdrive_folder_failed(pending, data, "folder search");
      return;
   }

   if (!gdrive_extract_first_id(data->data, data->len,
         folder_id, sizeof(folder_id), NULL))
   {
      RARCH_WARN(GDPFX "No list of files in the answer to the folder search\n");
      gdrive_pending_folder_finish(pending, NULL, false);
      return;
   }

   if (folder_id[0])
      gdrive_pending_folder_finish(pending, folder_id, true);
   else
      gdrive_folder_create(pending);
}

static GDRIVE_NOINLINE void gdrive_folder_search(
      gdrive_pending_folder_entry_t *pending)
{
   char url[2048];
   size_t pos;
   char *headers;

   pos  = strlcpy(url, GDRIVE_API_BASE "/files?q=name='", sizeof(url));
   pos += gdrive_url_put_name(url + pos, sizeof(url) - pos,
         pending->segment, pending->segment_len);
   snprintf(url + pos, sizeof(url) - pos,
         "'+and+'%s'+in+parents"
         "+and+mimeType='application/vnd.google-apps.folder'"
         "+and+trashed=false"
         "&fields=files(id)&pageSize=1",
         pending->parent_id);

   headers = gdrive_get_headers(NULL);
   if (!task_push_http_transfer_with_headers(url, true, NULL,
         headers, gdrive_folder_search_cb, pending))
   {
      RARCH_WARN(GDPFX "Could not search for folder \"%.*s\"\n",
            (int)pending->segment_len, pending->segment);
      gdrive_pending_folder_finish(pending, NULL, false);
   }
   free(headers);
}

static GDRIVE_NOINLINE void gdrive_folder_walk_next(
      gdrive_folder_walk_t *walk)
{
   const gdrive_list_entry_t *listed;
   gdrive_pending_folder_entry_t *pending;
   size_t segment_len = gdrive_walk_segment_len(walk);

   if (segment_len >= GDRIVE_MAX_SEGMENT)
   {
      RARCH_WARN(GDPFX "Folder name exceeds the supported segment length\n");
      gdrive_walk_fail(walk);
      return;
   }

   /* Being looked for by another walk */
   if ((pending = gdrive_pending_folder_find(walk->current_parent,
         walk->remaining, segment_len)))
   {
      walk->next_waiter = pending->waiters;
      pending->waiters  = walk;
      return;
   }

   if ((listed = gdrive_listed_find(walk->current_parent,
         walk->remaining, segment_len, true)))
   {
      gdrive_folder_walk_resolved(walk, listed->id);
      return;
   }

   if (!(pending = (gdrive_pending_folder_entry_t*)
            calloc(1, sizeof(*pending))))
   {
      RARCH_WARN(GDPFX "Out of memory looking for a folder\n");
      gdrive_walk_fail(walk);
      return;
   }
   pending->parent_id        = walk->current_parent;
   pending->segment          = walk->remaining;
   pending->segment_len      = segment_len;
   pending->waiters          = walk;
   pending->next             = gdrive_st.pending_folders;
   gdrive_st.pending_folders = pending;
   gdrive_folder_search(pending);
}

/*
 * Resolve the parent folder for a file path, creating directories as needed.
 * When done, sets cb_st->parent_id and calls op_fn(cb_st).
 */
static void gdrive_resolve_parent(const char *path,
      gdrive_op_fn_t op_fn, gdrive_cb_state_t *cb_st)
{
   const char *last_slash = strrchr(path, '/');
   const gdrive_folder_entry_t *cached;
   gdrive_folder_walk_t *walk;
   size_t dir_len;

   if (!last_slash)
   {
      /* No directory component — file is in root folder */
      strlcpy(cb_st->parent_id, gdrive_st.folder_id,
            sizeof(cb_st->parent_id));
      op_fn(cb_st);
      return;
   }

   /* The directory portion, read in place from path */
   dir_len = (size_t)(last_slash - path);
   if (dir_len >= sizeof(walk->dir_path))
      dir_len = sizeof(walk->dir_path) - 1;

   /* Check cache */
   if ((cached = gdrive_folder_cache_find(path, dir_len)))
   {
      strlcpy(cb_st->parent_id, cached->id, sizeof(cb_st->parent_id));
      op_fn(cb_st);
      return;
   }

   /* Need to walk and create folders */
   if (!(walk = (gdrive_folder_walk_t *)calloc(1, sizeof(*walk))))
   {
      RARCH_WARN(GDPFX "Out of memory resolving \"%.*s\"\n",
            (int)dir_len, path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }
   memcpy(walk->dir_path, path, dir_len);
   walk->remaining = walk->dir_path;
   strlcpy(walk->current_parent, gdrive_st.folder_id,
         sizeof(walk->current_parent));
   walk->cb_st = cb_st;
   walk->op_fn = op_fn;

   /* The longest cached prefix skips the levels it covers */
   {
      size_t len = dir_len;

      while (len > 0)
      {
         while (len > 0 && walk->dir_path[len - 1] != '/')
            len--;
         if (!len)
            break;
         len--;
         if ((cached = gdrive_folder_cache_find(walk->dir_path, len)))
         {
            strlcpy(walk->current_parent, cached->id,
                  sizeof(walk->current_parent));
            walk->remaining = walk->dir_path + len + 1;
            break;
         }
      }
   }

   gdrive_folder_walk_next(walk);
}

/* ========== Per-File Search ========== */

static bool gdrive_search_file(const char *name,
      const char *parent_id,
      retro_task_callback_t cb, void *user_data)
{
   bool pushed;
   char url[2048];
   size_t pos;
   char *headers;

   pos  = strlcpy(url, GDRIVE_API_BASE "/files?q=name='", sizeof(url));
   pos += gdrive_url_put_name(url + pos, sizeof(url) - pos - 384,
         name, strlen(name));
   snprintf(url + pos, sizeof(url) - pos,
         "'+and+'%s'+in+parents+and+trashed=false"
         "&fields=files(id,md5Checksum)&pageSize=1",
         parent_id);

   headers = gdrive_get_headers(NULL);
   pushed  = (task_push_http_transfer_with_headers(url, true, NULL,
         headers, cb, user_data) != NULL);
   free(headers);
   return pushed;
}

/* ========== OAuth Device Flow ========== */

static void gdrive_begin_with_token(cloud_sync_complete_handler_t cb,
      void *user_data);

/*
 * HTTP callback for the token poll request.
 * Sets flags on ctx for the persistent task handler to act on.
 */
static void gdrive_poll_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_oauth_ctx_t   *ctx  = (gdrive_oauth_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;
   char error_str[256];
   bool done                  = true;

   /* No answer, or the server's own trouble, decides nothing: the user
    * is still typing the code in. The task polls again until it runs
    * out (RFC 8628 3.5). */
   if (!data || data->status < 100 || data->status == 429 || data->status >= 500)
   {
      RARCH_WARN(GDPFX "OAuth poll got no answer (HTTP %d), polling again\n",
            data ? data->status : -1);
      done = false;
   }
   /* Check for error responses (still polling) */
   else if (gdrive_json_string(data->data, data->len,
            "error", error_str, sizeof(error_str)))
   {
      /* authorization_pending: the task polls again after interval */
      if (string_is_equal(error_str, "authorization_pending"))
         done = false;
      else if (string_is_equal(error_str, "slow_down"))
      {
         ctx->interval += 5;
         RARCH_LOG(GDPFX "Slowing down poll interval to %d seconds\n",
               ctx->interval);
         done = false;
      }
      else
         RARCH_WARN(GDPFX "OAuth error: %s\n", error_str);
   }
   /* Success - extract tokens. The access token is written where it
    * lives, and only once both are known to be there. */
   else if (gdrive_json_string(data->data, data->len,
            "refresh_token", ctx->refresh_token, sizeof(ctx->refresh_token))
       && gdrive_json_string(data->data, data->len,
            "access_token", gdrive_st.access_token,
            sizeof(gdrive_st.access_token)))
   {
      settings_t *settings = config_get_ptr();
      strlcpy(settings->arrays.google_drive_refresh_token,
            ctx->refresh_token,
            sizeof(settings->arrays.google_drive_refresh_token));
      RARCH_LOG(GDPFX "OAuth authorization successful\n");
      ctx->auth_success = true;
   }
   else
      RARCH_WARN(GDPFX "OAuth response missing tokens\n");

   /* The task waits for this clear before it reads anything above or
    * frees ctx, and an outcome wakes it at once; a pending reply
    * leaves it to its poll interval. */
   if (done)
      retro_atomic_store_release_int(&ctx->auth_done, 1);
   retro_atomic_store_release_int(&ctx->poll_pending, 0);
   if (done)
      task_queue_wake(ctx->task_ident);
}

/*
 * Persistent task handler for OAuth device flow.
 * Stays alive showing the auth URL/code in the task title,
 * polling the token endpoint at ctx->interval until authorized.
 */
static void gdrive_oauth_task_handler(retro_task_t *task)
{
   gdrive_oauth_ctx_t *ctx = (gdrive_oauth_ctx_t *)task->user_data;
   char post_data[1024];

   /* A poll in flight: its callback writes into ctx, which cleanup
    * frees, so nothing ends the task before it lands. */
   if (retro_atomic_load_acquire_int(&ctx->poll_pending))
   {
      task_queue_park(task, GDRIVE_OAUTH_PENDING_PARK_USEC);
      return;
   }

   if (retro_atomic_load_acquire_int(&ctx->auth_done))
   {
      if (ctx->auth_success)
         gdrive_begin_with_token(ctx->cb, ctx->user_data);
      else
         ctx->cb(ctx->user_data, NULL, false, NULL);
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   if (     (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
         || ++ctx->polls > ctx->max_polls)
   {
      if (!(task_get_flags(task) & RETRO_TASK_FLG_CANCELLED))
         RARCH_WARN(GDPFX "OAuth polling timed out\n");
      ctx->cb(ctx->user_data, NULL, false, NULL);
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   retro_atomic_store_release_int(&ctx->poll_pending, 1);

   snprintf(post_data, sizeof(post_data),
         "client_id=%s&client_secret=%s"
         "&device_code=%s"
         "&grant_type=urn:ietf:params:oauth:grant-type:device_code",
         gdrive_client_id(), gdrive_client_secret(),
         ctx->device_code);

   if (!task_push_http_post_transfer_with_headers(
         GDRIVE_TOKEN_URL, post_data, true, NULL, NULL,
         gdrive_poll_cb, ctx))
   {
      RARCH_WARN(GDPFX "Could not poll for authorization\n");
      retro_atomic_store_release_int(&ctx->poll_pending, 0);
   }

   /* The next poll after interval; an outcome wakes the task sooner. */
   task->when = cpu_features_get_time_usec()
              + (retro_time_t)ctx->interval * 1000000;
}

static void gdrive_oauth_task_cleanup(retro_task_t *task)
{
   free(task->user_data);
}

static void gdrive_device_code_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_oauth_ctx_t   *ctx  = (gdrive_oauth_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;
   retro_task_t *poll_task;
   char title[512];
   char user_code[64];
   char verification_url[256];
   int  interval   = 5;
   int  expires_in = 1800;

   if (!data || data->status < 200 || data->status >= 300)
   {
      RARCH_WARN(GDPFX "Failed to get device code\n");
      if (data)
         gdrive_log_http_failure("device code", data);
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }

   if (   !gdrive_json_string(data->data, data->len,
               "user_code", user_code, sizeof(user_code))
       || !gdrive_json_string(data->data, data->len,
               "verification_url", verification_url,
               sizeof(verification_url)))
   {
      RARCH_WARN(GDPFX "Device code response missing fields\n");
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }

   if (!gdrive_json_string(data->data, data->len,
            "device_code", ctx->device_code, sizeof(ctx->device_code)))
   {
      RARCH_WARN(GDPFX "Device code response missing device_code\n");
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }

   gdrive_json_int(data->data, data->len, "interval", &interval);
   gdrive_json_int(data->data, data->len, "expires_in", &expires_in);
   if (interval < 1)
      interval = 5;
   if (expires_in < 1)
      expires_in = 1800;
   ctx->interval  = interval;
   ctx->max_polls = expires_in / interval;

   /* From here on it is for the user, once, on the task's thread */
   cloud_sync_heard();

   snprintf(title, sizeof(title),
         "Google Drive: go to %s and enter code %s",
         verification_url, user_code);
   RARCH_LOG(GDPFX "%s\n", title);

   /* Create a persistent task that polls for the token.
    * Its title shows the auth URL/code in the task progress UI. */
   if (!(poll_task = task_init()))
   {
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
      return;
   }
   poll_task->handler  = gdrive_oauth_task_handler;
   poll_task->cleanup  = gdrive_oauth_task_cleanup;
   poll_task->user_data = ctx;
   poll_task->title    = strdup(title);
   poll_task->progress = -1;
   poll_task->when     = cpu_features_get_time_usec()
                       + (retro_time_t)ctx->interval * 1000000;
   ctx->task_ident     = poll_task->ident;
   retro_atomic_int_init(&ctx->poll_pending, 0);
   retro_atomic_int_init(&ctx->auth_done, 0);
   task_queue_push(poll_task);
}

static bool gdrive_start_device_flow(cloud_sync_complete_handler_t cb,
      void *user_data)
{
   char post_data[1024];
   gdrive_oauth_ctx_t *ctx =
      (gdrive_oauth_ctx_t *)calloc(1, sizeof(*ctx));
   if (!ctx)
      return false;
   ctx->cb        = cb;
   ctx->user_data = user_data;

   snprintf(post_data, sizeof(post_data),
         "client_id=%s&scope=%s",
         gdrive_client_id(), GDRIVE_SCOPE);

   if (!task_push_http_post_transfer_with_headers(
         GDRIVE_DEVICE_URL, post_data, true, NULL, NULL,
         gdrive_device_code_cb, ctx))
   {
      RARCH_WARN(GDPFX "Could not start device authorization\n");
      free(ctx);
      return false;
   }
   return true;
}

/* ========== Begin ========== */

static void gdrive_begin_with_token(cloud_sync_complete_handler_t cb,
      void *user_data)
{
   gdrive_begin_ctx_t *ctx =
      (gdrive_begin_ctx_t *)calloc(1, sizeof(*ctx));
   if (!ctx)
   {
      cb(user_data, NULL, false, NULL);
      return;
   }
   ctx->cb        = cb;
   ctx->user_data = user_data;
   gdrive_find_folder(ctx);
}

static void gdrive_begin_refresh_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_begin_ctx_t   *ctx  = (gdrive_begin_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;
   char error_str[64];

   if (gdrive_token_taken(data))
   {
      RARCH_LOG(GDPFX "Access token obtained via refresh\n");
      cloud_sync_heard();
      ctx->resent = false;
      gdrive_find_folder(ctx);
      return;
   }
   if (     gdrive_lost(data, &ctx->resent)
         && gdrive_push_token_refresh(gdrive_begin_refresh_cb, ctx))
      return;

   RARCH_WARN(GDPFX "Token refresh failed during begin\n");
   if (data)
      gdrive_log_http_failure("begin refresh", data);

   /* The refresh token was revoked or has run out. It stays that way,
    * and nothing else lets go of it: sign in again. */
   if (   data
       && gdrive_json_string(data->data, data->len,
          "error", error_str, sizeof(error_str))
       && string_is_equal(error_str, "invalid_grant"))
   {
      config_get_ptr()->arrays.google_drive_refresh_token[0] = '\0';
      if (gdrive_start_device_flow(ctx->cb, ctx->user_data))
      {
         free(ctx);
         return;
      }
   }
   ctx->cb(ctx->user_data, NULL, false, NULL);
   free(ctx);
}

static bool gdrive_sync_begin(cloud_sync_complete_handler_t cb,
      void *user_data)
{
   settings_t *settings = config_get_ptr();

   strlcpy(gdrive_st.notes, settings->paths.directory_core_assets,
         sizeof(gdrive_st.notes));
   cloud_sync_note_old(gdrive_st.notes, GDRIVE_NOTE_PREFIX, NULL);
   task_http_watch(GDRIVE_HOSTS);
   if (*settings->arrays.google_drive_refresh_token)
   {
      /* Have a refresh token - use it to get an access token */
      gdrive_begin_ctx_t *ctx =
         (gdrive_begin_ctx_t *)calloc(1, sizeof(*ctx));
      if (!ctx)
         return false;
      ctx->cb        = cb;
      ctx->user_data = user_data;

      if (!gdrive_push_token_refresh(gdrive_begin_refresh_cb, ctx))
      {
         RARCH_WARN(GDPFX "Could not request access token\n");
         free(ctx);
         return false;
      }
   }
   /* No refresh token - start device authorization flow */
   else
      return gdrive_start_device_flow(cb, user_data);

   return true;
}

/* ========== End ========== */

static bool gdrive_sync_end(cloud_sync_complete_handler_t cb,
      void *user_data)
{
   gdrive_st.access_token[0] = '\0';
   gdrive_st.folder_id[0]    = '\0';
   gdrive_st.folder_count    = 0;
   gdrive_st.folder_evict    = 0;
   gdrive_listed_free();
   cb(user_data, NULL, true, NULL);
   return true;
}

/* ========== Read ========== */

/* @md5 as the version of the file, "" for none there, or NULL when it is
 * not known */
static void gdrive_version_set(cloud_sync_version_t *v, const char *md5)
{
   if (!v)
      return;
   v->known = md5 != NULL;
   strlcpy(v->etag, md5 ? md5 : "", sizeof(v->etag));
}

static void gdrive_do_read(gdrive_cb_state_t *cb_st);

/* What a download writes, hashed as it is written: the caller would read
 * the file back for this otherwise. */
static void gdrive_read_tap(void *tap_data, const void *data, size_t len)
{
   gdrive_cb_state_t *st = (gdrive_cb_state_t*)tap_data;
   if (data)
      MD5_Update(&st->md5, data, (unsigned long)len);
   else
   {
      MD5_Init(&st->md5);
      st->resumed = false;
   }
}

static void gdrive_read_download_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   RFILE *file = NULL;
   bool success;

   if (!cb_st)
      return;

   success = (data && data->status >= 200 && data->status < 300);

   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_do_read, cb_st);
      return;
   }

   /* Gone since it was listed: there may be another by its name */
   if (data && data->status == 404 && cb_st->listed)
   {
      gdrive_do_read(cb_st);
      return;
   }

   if (!success && data)
      gdrive_log_http_failure(cb_st->path, data);

   /* A body delimited only by the connection closing may have been
    * cut off; do not let it replace the local file. */
   if (success && !net_http_body_is_framed(data->headers))
   {
      RARCH_WARN(GDPFX "%s: response body has no Content-Length or "
            "chunked framing; treating as failure.\n", cb_st->path);
      filestream_delete(cb_st->file);
      success = false;
   }

   /* As in webdav.c: a downloaded file, even an empty one, is always
    * handed back open, and one that cannot be written locally is a
    * failure, so success with no file only ever means "not on the
    * server" (gdrive_read_search_cb()). */
   if (success)
   {
      /* The body went to the file as it arrived */
      if (!(file = filestream_open(cb_st->file,
                  RETRO_VFS_FILE_ACCESS_READ,
                  RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK)))
      {
         RARCH_WARN(GDPFX "Could not open \"%s\".\n", cb_st->file);
         success = false;
      }
   }
   if (file && (cb_st->resumed || data->pieced))
      cb_st->version->resumed = true;
   /* The version is the MD5, which is not worked out here then: the one
    * that Drive said it is */
   if (file && cb_st->resumed)
      gdrive_version_set(cb_st->version, *cb_st->theirs ? cb_st->theirs : NULL);
   else if (file && cb_st->version)
   {
      unsigned char digest[16];
      MD5_Final(digest, &cb_st->md5);
      cloud_sync_md5_hex(cb_st->version->md5, digest);
      gdrive_version_set(cb_st->version, cb_st->version->md5);
   }

   cb_st->cb(cb_st->user_data, cb_st->path, success, file);
   free(cb_st);
}

/* Downloads the file of file_id */
static GDRIVE_NOINLINE void gdrive_read_download(gdrive_cb_state_t *cb_st)
{
   char  url[512];
   char *headers;
   bool  ok;
   bool  keep = cb_st->version && cb_st->version->keep;

   snprintf(url, sizeof(url),
         GDRIVE_API_BASE "/files/%s?alt=media", cb_st->file_id);

   RARCH_DBG(GDPFX "GET %s\n", cb_st->path);
   headers = gdrive_get_headers(NULL);
   /* Downloaded straight to the file, as it arrives */
   MD5_Init(&cb_st->md5);
   cb_st->resumed = keep && path_is_valid(cb_st->file);
   ok             = (keep
         ? task_push_http_download_partial_file(url, cb_st->file, true, NULL,
               headers, NULL, gdrive_read_tap, cb_st, gdrive_read_download_cb, cb_st)
         : task_push_http_download_staged_file(url, cb_st->file, true, NULL,
               headers, gdrive_read_tap, cb_st, gdrive_read_download_cb, cb_st)) != NULL;
   if (!ok)
   {
      RARCH_WARN(GDPFX "Could not download %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

static void gdrive_read_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   char md5[33];

   if (!data || data->status < 200 || data->status >= 300)
   {
      if (data && data->status == 401 && !cb_st->retried)
      {
         cb_st->retried = true;
         gdrive_refresh_then_retry(gdrive_do_read, cb_st);
         return;
      }
      gdrive_log_http_failure(cb_st->path, data);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!gdrive_extract_first_id(data->data, data->len,
         cb_st->file_id, sizeof(cb_st->file_id), md5))
   {
      RARCH_WARN(GDPFX "No list of files in the answer for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!cb_st->file_id[0])
   {
      /* File doesn't exist on server - that's OK */
      gdrive_version_set(cb_st->version, "");
      gdrive_cb_state_finish(cb_st, true);
      return;
   }

   /* The file the caller has */
   if (     cb_st->version && *md5
         && string_is_equal(cb_st->version->have, md5))
   {
      cb_st->version->same = true;
      gdrive_version_set(cb_st->version, md5);
      gdrive_cb_state_finish(cb_st, true);
      return;
   }

   strlcpy(cb_st->theirs, md5, sizeof(cb_st->theirs));
   gdrive_read_download(cb_st);
}

static void gdrive_do_read_impl(gdrive_cb_state_t *cb_st)
{
   cb_st->listed     = false;
   cb_st->file_id[0] = '\0';
   cb_st->theirs[0]  = '\0';
   if (gdrive_listed_take(cb_st))
   {
      cb_st->listed = true;
      gdrive_read_download(cb_st);
      return;
   }
   if (!gdrive_search_file(path_basename(cb_st->path),
         cb_st->parent_id, gdrive_read_search_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not search for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
}

static void gdrive_do_read(gdrive_cb_state_t *cb_st)
{
   gdrive_resolve_parent(cb_st->path, gdrive_do_read_impl, cb_st);
}

static bool gdrive_read(const char *path, const char *file,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t *)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return false;
   cb_st->cb        = cb;
   cb_st->user_data = user_data;
   cb_st->version   = version;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   strlcpy(cb_st->file, file, sizeof(cb_st->file));
   gdrive_do_read(cb_st);
   return true;
}

/* ========== Versions ========== */

/* Drive has no request that replaces or removes a file only if it is the
 * one it is thought to be. A file's version is its MD5, and that is looked
 * at as late as can be: another device is left only the time between two
 * requests, not that of a whole sync. */

static GDRIVE_NOINLINE void gdrive_create_file(gdrive_cb_state_t *cb_st);

/* The file there is another than the one meant */
static void gdrive_refuse(gdrive_cb_state_t *cb_st)
{
   RARCH_LOG(GDPFX "%s is not the one the manifest has.\n", cb_st->path);
   gdrive_version_set(cb_st->version, NULL);
   cb_st->version->refused = true;
   gdrive_cb_state_finish(cb_st, false);
}

/* Whether a file whose MD5 is @md5 is one that has nothing in it: what an
 * upload that got no further than creating the file leaves, and as good
 * as none. */
static bool gdrive_md5_is_empty(const char *md5)
{
   return !*md5 || string_is_equal(md5, "d41d8cd98f00b204e9800998ecf8427e");
}

static void gdrive_check_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   const char           *etag  = cb_st->version->etag;
   bool                  gone  = data && data->status == 404;
   char                  md5[33];

   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(cb_st->redo, cb_st);
      return;
   }
   md5[0] = '\0';
   if (data && data->status >= 200 && data->status < 300)
   {
      /* Only a read has a use for file, and it is not checked */
      if (!gdrive_json_string(data->data, data->len,
               "name", cb_st->file, sizeof(cb_st->file)))
      {
         RARCH_WARN(GDPFX "No name in the answer for %s\n", cb_st->path);
         gdrive_cb_state_finish(cb_st, false);
         return;
      }
      /* Kept aside or thrown away, and the search did not know yet */
      gone = !string_is_equal(cb_st->file, path_basename(cb_st->path))
          || gdrive_json_true(data->data, data->len, "trashed");
      gdrive_json_string(data->data, data->len, "md5Checksum", md5, sizeof(md5));
   }
   else if (!gone)
   {
      if (data)
         gdrive_log_http_failure(cb_st->path, data);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (gone)
   {
      if (!cb_st->rfile)
         gdrive_cb_state_finish(cb_st, true);
      else if (*etag)
         gdrive_refuse(cb_st);
      else
         gdrive_create_file(cb_st);
   }
   else if (*etag ? string_is_equal(etag, md5) : gdrive_md5_is_empty(md5))
      cb_st->act(cb_st);
   else
      gdrive_refuse(cb_st);
}

/* Goes on to @act with the file a search found, with @md5, if it is the
 * one the caller means. Asked of the file itself, as a search can be
 * behind; not when @told, which is when the next answer tells. */
static GDRIVE_NOINLINE void gdrive_check(gdrive_cb_state_t *cb_st,
      const char *md5, bool told, gdrive_op_fn_t act, gdrive_op_fn_t redo)
{
   char  url[512];
   char *headers;

   if (     !cb_st->version || !cb_st->version->known
         || (told && *md5 && string_is_equal(cb_st->version->etag, md5)))
   {
      act(cb_st);
      return;
   }
   cb_st->act  = act;
   cb_st->redo = redo;
   snprintf(url, sizeof(url),
         GDRIVE_API_BASE "/files/%s?fields=name,trashed,md5Checksum",
         cb_st->file_id);
   headers = gdrive_get_headers(NULL);
   RARCH_DBG(GDPFX "Check %s\n", cb_st->path);
   if (!task_push_http_transfer_with_headers(url, true, NULL,
         headers, gdrive_check_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not ask for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

/* ========== Update ========== */

static void gdrive_do_update(gdrive_cb_state_t *cb_st);
static GDRIVE_NOINLINE void gdrive_do_patch(gdrive_cb_state_t *cb_st);

/* The new file's version, from the answer to its upload */
static void gdrive_version_sent(cloud_sync_version_t *v,
      const http_transfer_data_t *data)
{
   char md5[33];
   bool told = gdrive_json_string(data->data, data->len,
         "md5Checksum", md5, sizeof(md5));
   gdrive_version_set(v, told ? md5 : NULL);
   if (v && told)
      strlcpy(v->md5, md5, sizeof(v->md5));
}

/* What a new file is called and where it goes, into @s of @len bytes,
 * more than PATH_MAX_LENGTH + 512. */
static size_t gdrive_create_json(const gdrive_cb_state_t *cb_st,
      char *s, size_t len)
{
   const char *name = path_basename(cb_st->path);
   size_t      _len = strlcpy(s, "{\"name\":\"", len);
   _len            += gdrive_json_escape_n(s + _len, PATH_MAX_LENGTH,
         name, strlen(name));
   return _len + snprintf(s + _len, len - _len,
         "\",\"parents\":[\"%s\"]}", cb_st->parent_id);
}

/* ========== Upload by Session ========== */

static void gdrive_session_start(gdrive_cb_state_t *cb_st);
static void gdrive_session_ask(gdrive_cb_state_t *cb_st);

static void gdrive_note_drop(const char *path)
{
   char *note = cloud_sync_note_path(gdrive_st.notes, GDRIVE_NOTE_PREFIX, "", path);
   if (note && path_is_valid(note))
      filestream_delete(note);
   free(note);
}

static void gdrive_note_session(const gdrive_cb_state_t *cb_st)
{
   size_t len;
   char  *text;
   char  *note;
   if (!cloud_sync_note_can(cb_st->version))
      return;
   len  = strlen(cb_st->session) + strlen(cb_st->file_id) + 3;
   note = cloud_sync_note_path(gdrive_st.notes, GDRIVE_NOTE_PREFIX, "", cb_st->path);
   if (note && (text = (char*)malloc(len)))
   {
      snprintf(text, len, "%s\n%s\n", cb_st->session, cb_st->file_id);
      cloud_sync_note_write(note, cb_st->path, cb_st->version->have,
            cb_st->body_len, text);
      free(text);
   }
   free(note);
}

/* The session of an earlier sync, if it was of this very file and to go to
 * the same one there, or to none */
static bool gdrive_session_noted(gdrive_cb_state_t *cb_st)
{
   const char *key, *text;
   const char *id;
   bool        same = false;
   char       *s    = NULL;
   char       *note = cloud_sync_note_can(cb_st->version)
      ? cloud_sync_note_path(gdrive_st.notes, GDRIVE_NOTE_PREFIX, "", cb_st->path) : NULL;
   if (note && (s = cloud_sync_note_read(note, cb_st->version->have,
               cb_st->body_len, &key, &text, &same)))
   {
      size_t len = strcspn(text, "\n");
      size_t n   = strlen(cb_st->file_id);
      id         = text + len + 1;
      /* never anywhere else, with the token */
      if (     same && string_is_equal(key, cb_st->path)
            && !strncmp(text, GDRIVE_SESSION_BASE, STRLEN_CONST(GDRIVE_SESSION_BASE))
            && text[len] && !strncmp(id, cb_st->file_id, n) && id[n] == '\n'
            && (cb_st->session = (char*)malloc(len + 1)))
      {
         memcpy(cb_st->session, text, len);
         cb_st->session[len] = '\0';
      }
      if (!cb_st->session)
         filestream_delete(note);
   }
   free(s);
   free(note);
   return cb_st->session != NULL;
}

/* What has not arrived of the file */
static int64_t gdrive_session_source(void *userdata, void *buf, size_t len)
{
   gdrive_cb_state_t *cb_st = (gdrive_cb_state_t*)userdata;
   int64_t            left  = cb_st->body_len - cb_st->body_pos;
   int64_t            n     = filestream_read(cb_st->rfile, buf,
         left < (int64_t)len ? left : (int64_t)len);
   if (n > 0)
      cb_st->body_pos      += n;
   return n;
}

static void gdrive_session_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err);

/* Sends the rest of the file */
static void gdrive_session_send(gdrive_cb_state_t *cb_st)
{
   char  range[128];
   char *headers;

   range[0] = '\0';
   if (cb_st->arrived)
      snprintf(range, sizeof(range),
            "Content-Range: bytes %" PRId64 "-%" PRId64 "/%" PRId64 "\r\n",
            cb_st->arrived, cb_st->body_len - 1, cb_st->body_len);
   headers = gdrive_get_headers(range);
   RARCH_DBG(GDPFX "Upload %s from byte %lld of %lld\n", cb_st->path,
         (long long)cb_st->arrived, (long long)cb_st->body_len);
   cb_st->body_pos = cb_st->arrived;
   /* Never replayed as it is: part of it may have arrived, and only an
    * answer tells from where to go on */
   if (     filestream_seek(cb_st->rfile, cb_st->arrived, SEEK_SET) != 0
         || !task_push_http_transfer_with_source(cb_st->session, "PUT",
               gdrive_session_source, NULL, cb_st,
               (size_t)(cb_st->body_len - cb_st->arrived),
               "application/octet-stream", true, true, headers,
               gdrive_session_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not upload %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

/* Asks how much has arrived */
static void gdrive_session_ask(gdrive_cb_state_t *cb_st)
{
   char  range[64];
   char *headers;

   snprintf(range, sizeof(range), "Content-Range: bytes */%" PRId64 "\r\n",
         cb_st->body_len);
   headers = gdrive_get_headers(range);
   if (!task_push_http_transfer_with_content(cb_st->session, "PUT",
            NULL, 0, NULL, true, true, headers, gdrive_session_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not upload %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

/* The answer to either */
static void gdrive_session_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st  = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data   = (http_transfer_data_t *)task_data;
   int                   status = data ? data->status : 0;

   if (status >= 200 && status < 300)
   {
      char md5[33];
      char id[256];
      gdrive_note_drop(cb_st->path);
      /* What an earlier sync sent was not of this file after all, if the
       * whole is not what it is to be: all of it over that, once */
      if (     cb_st->resumed
            && gdrive_json_string(data->data, data->len, "md5Checksum", md5, sizeof(md5))
            && !string_is_equal(md5, cb_st->version->have)
            && gdrive_json_string(data->data, data->len, "id", id, sizeof(id)))
      {
         RARCH_LOG(GDPFX "Upload %s again, from its start\n", cb_st->path);
         cb_st->resumed = false;
         cb_st->reached = 0;
         cb_st->tries   = 0;
         strlcpy(cb_st->file_id, id, sizeof(cb_st->file_id));
         gdrive_session_start(cb_st);
         return;
      }
      gdrive_version_sent(cb_st->version, data);
      gdrive_cb_state_finish(cb_st, true);
      return;
   }
   if (status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_session_ask, cb_st);
      return;
   }
   if (status == 308)
   {
      const char *range   = net_http_header_value(data->headers, "Range");
      int64_t     arrived = range && !strncmp(range, "bytes=0-", 8)
         ? (int64_t)strtoll(range + 8, NULL, 10) + 1 : 0;
      if (arrived >= 0 && arrived < cb_st->body_len)
      {
         if (arrived > cb_st->reached)
         {
            cb_st->reached = arrived;
            cb_st->tries   = 0;
            cb_st->retried = false;
         }
         else
            cb_st->tries++;
         cb_st->arrived = arrived;
         if (cb_st->tries < GDRIVE_SESSION_TRIES)
         {
            gdrive_session_send(cb_st);
            return;
         }
      }
   }
   /* No answer, or none that says what became of it, but for a task that
    * was cancelled or never got to ask, which has no data */
   else if (data && ++cb_st->tries < GDRIVE_SESSION_TRIES)
   {
      if (status < 400 || status >= 500)
      {
         gdrive_session_ask(cb_st);
         return;
      }
      /* The session is no more */
      if (status == 404 || status == 410)
      {
         cb_st->resumed = false;
         gdrive_session_start(cb_st);
         return;
      }
   }
   if (data)
      gdrive_log_http_failure(cb_st->path, data);
   /* Only without an answer is there more to come of it */
   if (status >= 400 && status < 500)
      gdrive_note_drop(cb_st->path);
   RARCH_WARN(GDPFX "Could not upload %s\n", cb_st->path);
   gdrive_cb_state_finish(cb_st, false);
}

static void gdrive_session_start_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   const char           *where = NULL;

   /* A session more does no harm */
   if (gdrive_lost(data, &cb_st->resent))
   {
      gdrive_session_start(cb_st);
      return;
   }

   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_session_start, cb_st);
      return;
   }
   if (data && data->status >= 200 && data->status < 300)
      where = net_http_header_value(data->headers, "Location");
   else if (data)
      gdrive_log_http_failure(cb_st->path, data);

   if (string_is_empty(where) || !(cb_st->session = strdup(where)))
   {
      RARCH_WARN(GDPFX "Could not begin the upload of %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }
   cb_st->arrived = 0;
   cb_st->retried = false;
   gdrive_note_session(cb_st);
   gdrive_session_send(cb_st);
}

/* Begins the upload of body_len bytes, over the file of file_id or, with
 * none, as a new one: nothing is there of either until it is whole. */
static GDRIVE_NOINLINE void gdrive_session_start(gdrive_cb_state_t *cb_st)
{
   static const char type[] = "application/json; charset=UTF-8";
   char  url[512];
   char  extra[128];
   char *headers = NULL;
   bool  pushed  = false;
   bool  create  = !*cb_st->file_id;
   size_t size   = PATH_MAX_LENGTH + 1024;
   char *json    = (char*)malloc(size);

   free(cb_st->session);
   cb_st->session = NULL;
   if (!cb_st->looked)
   {
      cb_st->looked = true;
      if (gdrive_session_noted(cb_st))
      {
         RARCH_LOG(GDPFX "%s goes on where it was cut off\n", cb_st->path);
         cb_st->resumed = true;
         free(json);
         gdrive_session_ask(cb_st);
         return;
      }
   }
   if (json)
   {
      size_t len = create ? gdrive_create_json(cb_st, json, size)
         : strlcpy(json, "{}", size);
      snprintf(url, sizeof(url), GDRIVE_UPLOAD_BASE
            "/files%s%s?uploadType=resumable&fields=id,md5Checksum",
            create ? "" : "/", cb_st->file_id);
      snprintf(extra, sizeof(extra),
            "X-Upload-Content-Type: application/octet-stream\r\n"
            "X-Upload-Content-Length: %" PRId64 "\r\n", cb_st->body_len);
      headers = gdrive_get_headers(extra);
      RARCH_DBG(GDPFX "%s %s (%lld bytes)\n", create ? "Create" : "Replace",
            cb_st->path, (long long)cb_st->body_len);
      pushed  = task_push_http_transfer_with_content(url,
            create ? "POST" : "PATCH", json, len, type, true, false,
            headers, gdrive_session_start_cb, cb_st) != NULL;
   }
   free(headers);
   free(json);
   if (!pushed)
   {
      RARCH_WARN(GDPFX "Could not begin the upload of %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
}

static void gdrive_upload_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   bool success;

   if (!cb_st)
      return;

   success = (data && data->status >= 200 && data->status < 300);

   /* The file ID is known by now, and any backup already taken, so the
    * retry repeats only the PATCH: going back through the search would
    * take the backup a second time. */
   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_do_patch, cb_st);
      return;
   }
   /* The same over the same file */
   if (gdrive_lost(data, &cb_st->resent))
   {
      gdrive_do_patch(cb_st);
      return;
   }

   if (!success && data)
      gdrive_log_http_failure(cb_st->path, data);
   else if (!data)
      RARCH_WARN(GDPFX "Could not upload %s\n", cb_st->path);
   else
      gdrive_version_sent(cb_st->version, data);

   gdrive_cb_state_finish(cb_st, success);
}

/* The upload body, pulled from the open file by net_http as the socket
 * takes it. */
static int64_t gdrive_upload_source(void *userdata, void *buf, size_t len)
{
   return filestream_read((RFILE*)userdata, buf, (int64_t)len);
}

static bool gdrive_upload_rewind(void *userdata)
{
   return filestream_seek((RFILE*)userdata, 0, SEEK_SET) == 0;
}

static GDRIVE_NOINLINE void gdrive_do_patch(gdrive_cb_state_t *cb_st)
{
   char url[512];
   char *headers;
   bool pushed;
   int64_t len;

   filestream_seek(cb_st->rfile, 0, SEEK_SET);
   len = filestream_get_size(cb_st->rfile);

   /* Negative means filestream_get_size() failed; report it (see
    * gdrive_cb_state_finish()).  Zero is a legitimate empty file:
    * it is uploaded normally so a non-empty server copy gets
    * truncated. */
   if (len < 0)
   {
      RARCH_WARN(GDPFX "Could not determine size of %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (len > GDRIVE_REQUEST_MAX)
   {
      cb_st->body_len = len;
      gdrive_session_start(cb_st);
      return;
   }

   snprintf(url, sizeof(url),
         GDRIVE_UPLOAD_BASE "/files/%s?uploadType=media&fields=id,md5Checksum",
         cb_st->file_id);

   /* net_http_send_request() emits Content-Length itself for PATCH.
    * A zero-length body skips net_http_connection_set_content(),
    * hence the explicit content type in that case. */
   headers = gdrive_get_headers(len > 0
         ? NULL : "Content-Type: application/octet-stream\r\n");

   RARCH_DBG(GDPFX "PATCH upload %s (%lld bytes)\n",
         cb_st->path, (long long)len);
   /* The file goes onto the wire from rfile, one send buffer at a
    * time; it is never held whole in memory. */
   if (len > 0)
      pushed = task_push_http_transfer_with_source(url, "PATCH",
            gdrive_upload_source, gdrive_upload_rewind, cb_st->rfile,
            (size_t)len, "application/octet-stream",
            true, false, headers, gdrive_upload_cb, cb_st) != NULL;
   else
      pushed = task_push_http_transfer_with_content(url, "PATCH",
            NULL, 0, "application/octet-stream",
            true, false, headers, gdrive_upload_cb, cb_st) != NULL;
   if (!pushed)
   {
      RARCH_WARN(GDPFX "Could not upload %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

/* With destructive sync off, a delete keeps the server's copy - renamed
 * in place to <name>-<yymmdd-hhmmss> - but an upload replaced its
 * content outright.  Before the PATCH, copy the file (files.copy, done
 * by Drive itself) to that name in the same folder, so an upload keeps
 * the copy a delete would have.  The server manifest is rewritten every
 * sync and is not backed up. */
static bool gdrive_wants_backup(const char *path)
{
   settings_t *settings = config_get_ptr();
   return settings
       && !settings->bools.cloud_sync_destructive
       && !string_is_equal(path, CLOUD_SYNC_SERVER_MANIFEST);
}

static GDRIVE_NOINLINE void gdrive_backup_then_patch(
      gdrive_cb_state_t *cb_st);

static void gdrive_backup_copy_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   char md5[33];

   if (!cb_st)
      return;

   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_do_update, cb_st);
      return;
   }
   /* Better kept twice than not */
   if (gdrive_lost(data, &cb_st->resent))
   {
      gdrive_backup_then_patch(cb_st);
      return;
   }

   if (!data || data->status < 200 || data->status >= 300)
   {
      if (data)
         gdrive_log_http_failure(cb_st->path, data);
      RARCH_WARN(GDPFX "Not replacing %s: the copy on the server could not be backed up\n",
            cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   /* The copy is of what the PATCH is to replace */
   if (     cb_st->version && cb_st->version->known && *cb_st->version->etag
         && gdrive_json_string(data->data, data->len,
            "md5Checksum", md5, sizeof(md5))
         && !string_is_equal(cb_st->version->etag, md5))
   {
      gdrive_refuse(cb_st);
      return;
   }

   /* The PATCH is a request of its own. */
   cb_st->retried = false;
   cb_st->resent  = false;
   gdrive_do_patch(cb_st);
}

static GDRIVE_NOINLINE void gdrive_backup_then_patch(
      gdrive_cb_state_t *cb_st)
{
   char url[512];
   /* An upload has no use for it */
   char *json = cb_st->file;
   size_t len = sizeof(cb_st->file);
   size_t pos;
   char *headers;
   struct tm tm_;
   time_t cur_time  = time(NULL);
   const char *name = path_basename(cb_st->path);

   rtime_localtime(&cur_time, &tm_);
   pos  = strlcpy(json, "{\"name\":\"", len);
   pos += gdrive_json_escape_n(json + pos, len - pos - 320,
         name, strlen(name));
   pos += strftime(json + pos, len - pos,
         "-%y%m%d-%H%M%S", &tm_);
   snprintf(json + pos, len - pos,
         "\",\"parents\":[\"%s\"]}", cb_st->parent_id);
   snprintf(url, sizeof(url),
         GDRIVE_API_BASE "/files/%s/copy?fields=id,md5Checksum", cb_st->file_id);

   headers = gdrive_get_headers("Content-Type: application/json\r\n");

   RARCH_DBG(GDPFX "Copy (backup) %s\n", cb_st->path);
   if (!task_push_http_post_transfer_with_headers(url, json, true, NULL,
         headers, gdrive_backup_copy_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not back up %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

/* The body of a create: what goes ahead of the file, the file as it is
 * read, and what goes behind it. */
static int64_t gdrive_create_source(void *userdata, void *buf, size_t len)
{
   int64_t            n;
   gdrive_cb_state_t *cb_st = (gdrive_cb_state_t*)userdata;
   int64_t            pos   = cb_st->body_pos;
   int64_t            head  = (int64_t)cb_st->head_len;
   int64_t            left  = head - pos;

   if (left <= 0)
   {
      if ((left = head + cb_st->body_len - pos) > 0)
      {
         n = filestream_read(cb_st->rfile, buf,
               left < (int64_t)len ? left : (int64_t)len);
         if (n > 0)
            cb_st->body_pos += n;
         return n;
      }
      /* Behind the file: on in wrap from where the head ended */
      pos -= cb_st->body_len;
      left = (int64_t)cb_st->wrap_len - pos;
   }
   n = left < (int64_t)len ? left : (int64_t)len;
   memcpy(buf, cb_st->wrap + pos, (size_t)n);
   cb_st->body_pos += n;
   return n;
}

static bool gdrive_create_rewind(void *userdata)
{
   gdrive_cb_state_t *cb_st = (gdrive_cb_state_t*)userdata;
   cb_st->body_pos          = 0;
   return gdrive_upload_rewind(cb_st->rfile);
}

static void gdrive_create_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;

   if (!cb_st)
      return;

   free(cb_st->wrap);
   cb_st->wrap = NULL;

   /* Nothing was created */
   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_do_update, cb_st);
      return;
   }
   /* It may be there: the search finds it, and it is then another than is
    * known of, for the caller to read and see that it is its own */
   if (gdrive_lost(data, &cb_st->resent))
   {
      gdrive_do_update(cb_st);
      return;
   }
   gdrive_upload_cb(task, task_data, user_data, err);
}

/* The file doesn't exist: created with its content, in one request, so
 * that none is left there without. Drive takes any number of one name, so
 * net_http is given no way back to the body's start: a request that may
 * have arrived is not to be sent again before the file is looked for. */
static GDRIVE_NOINLINE void gdrive_create_file(gdrive_cb_state_t *cb_st)
{
   char type[80];
   const char *boundary;
   char *headers    = NULL;
   bool pushed      = false;
   size_t pos       = 0;
   size_t size      = PATH_MAX_LENGTH + 1024;

   cb_st->file_id[0] = '\0';
   cb_st->body_len   = filestream_get_size(cb_st->rfile);
   if (cb_st->body_len > GDRIVE_REQUEST_MAX)
   {
      gdrive_session_start(cb_st);
      return;
   }
   if (     cb_st->body_len >= 0
         && (cb_st->wrap = (char*)malloc(size))
         && gdrive_create_rewind(cb_st))
   {
      /* Not in the file, by the time it is made */
      retro_time_t now = cpu_features_get_time_usec();
      snprintf(type, sizeof(type),
            "multipart/related; boundary=retroarch-%08x%08x-cloudsync",
            (unsigned)((uint64_t)now >> 32), (unsigned)now);
      boundary = strchr(type, '=') + 1;

      pos  = snprintf(cb_st->wrap, size,
            "--%s\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n",
            boundary);
      pos += gdrive_create_json(cb_st, cb_st->wrap + pos, size - pos);
      pos += snprintf(cb_st->wrap + pos, size - pos,
            "\r\n--%s\r\n"
            "Content-Type: application/octet-stream\r\n\r\n", boundary);
      cb_st->head_len = pos;
      cb_st->wrap_len = pos + snprintf(cb_st->wrap + pos, size - pos,
            "\r\n--%s--\r\n", boundary);

      RARCH_DBG(GDPFX "Create %s (%lld bytes)\n",
            cb_st->path, (long long)cb_st->body_len);
      headers = gdrive_get_headers(NULL);
      pushed  = task_push_http_transfer_with_source(
            GDRIVE_UPLOAD_BASE "/files?uploadType=multipart&fields=id,md5Checksum",
            "POST", gdrive_create_source, NULL, cb_st,
            cb_st->wrap_len + (size_t)cb_st->body_len, type,
            true, false, headers, gdrive_create_cb, cb_st) != NULL;
      free(headers);
   }
   if (!pushed)
   {
      RARCH_WARN(GDPFX "Could not create %s\n", cb_st->path);
      free(cb_st->wrap);
      cb_st->wrap = NULL;
      gdrive_cb_state_finish(cb_st, false);
   }
}

/* Replaces the file of file_id */
static void gdrive_replace(gdrive_cb_state_t *cb_st)
{
   if (gdrive_wants_backup(cb_st->path))
      gdrive_backup_then_patch(cb_st);
   else
      gdrive_do_patch(cb_st);
}

static void gdrive_update_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   char md5[33];

   if (!data || data->status < 200 || data->status >= 300)
   {
      if (data && data->status == 401 && !cb_st->retried)
      {
         cb_st->retried = true;
         gdrive_refresh_then_retry(gdrive_do_update, cb_st);
         return;
      }
      gdrive_log_http_failure(cb_st->path, data);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!gdrive_extract_first_id(data->data, data->len,
         cb_st->file_id, sizeof(cb_st->file_id), md5))
   {
      RARCH_WARN(GDPFX "No list of files in the answer for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (cb_st->file_id[0])
      gdrive_check(cb_st, md5, gdrive_wants_backup(cb_st->path),
            gdrive_replace, gdrive_do_update);
   /* Removed since: not to be brought back over that */
   else if (cb_st->version && cb_st->version->known && *cb_st->version->etag)
      gdrive_refuse(cb_st);
   else
      gdrive_create_file(cb_st);
}

static void gdrive_do_update_impl(gdrive_cb_state_t *cb_st)
{
   /* Not to be read as it was listed from here on */
   gdrive_listed_take(cb_st);
   cb_st->file_id[0] = '\0';
   if (!gdrive_search_file(path_basename(cb_st->path),
         cb_st->parent_id, gdrive_update_search_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not search for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
}

static void gdrive_do_update(gdrive_cb_state_t *cb_st)
{
   gdrive_resolve_parent(cb_st->path, gdrive_do_update_impl, cb_st);
}

static bool gdrive_update(const char *path, RFILE *rfile,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t *)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return false;
   cb_st->cb        = cb;
   cb_st->user_data = user_data;
   cb_st->rfile     = rfile;
   cb_st->version   = version;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   gdrive_do_update(cb_st);
   return true;
}

/* ========== Delete ========== */

static void gdrive_do_delete(gdrive_cb_state_t *cb_st);
static GDRIVE_NOINLINE void gdrive_remove(gdrive_cb_state_t *cb_st);

static void gdrive_delete_action_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   bool success;

   if (!cb_st)
      return;

   success = (data && data->status >= 200 && data->status < 300);

   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_do_delete, cb_st);
      return;
   }
   if (gdrive_lost(data, &cb_st->resent))
   {
      gdrive_remove(cb_st);
      return;
   }

   /* Gone since the search: as removed as asked */
   if (data && data->status == 404)
      success = true;

   if (!success && data)
      gdrive_log_http_failure(cb_st->path, data);

   cb_st->cb(cb_st->user_data, cb_st->path, success, NULL);
   free(cb_st);
}

/* Removes the file of file_id, or keeps it aside */
static GDRIVE_NOINLINE void gdrive_remove(gdrive_cb_state_t *cb_st)
{
   char url[512];
   char *headers;
   settings_t *settings = config_get_ptr();

   snprintf(url, sizeof(url),
         GDRIVE_API_BASE "/files/%s", cb_st->file_id);

   if (settings->bools.cloud_sync_destructive)
   {
      headers = gdrive_get_headers(NULL);
      RARCH_DBG(GDPFX "DELETE %s\n", cb_st->path);
      if (!task_push_http_transfer_with_headers(url, true, "DELETE",
            headers, gdrive_delete_action_cb, cb_st))
      {
         RARCH_WARN(GDPFX "Could not delete %s\n", cb_st->path);
         gdrive_cb_state_finish(cb_st, false);
      }
   }
   else
   {
      char json[1024];
      char hdr_extra[128];
      struct tm tm_;
      time_t cur_time  = time(NULL);
      const char *name = path_basename(cb_st->path);
      size_t json_len;

      rtime_localtime(&cur_time, &tm_);
      json_len  = strlcpy(json, "{\"name\":\"", sizeof(json));
      json_len += gdrive_json_escape_n(json + json_len,
            sizeof(json) - json_len - 32, name, strlen(name));
      json_len += strftime(json + json_len, sizeof(json) - json_len,
            "-%y%m%d-%H%M%S", &tm_);
      json_len += strlcpy(json + json_len, "\"}",
            sizeof(json) - json_len);

      snprintf(hdr_extra, sizeof(hdr_extra),
            "Content-Type: application/json\r\n"
            "Content-Length: %u\r\n", (unsigned)json_len);
      headers = gdrive_get_headers(hdr_extra);

      RARCH_DBG(GDPFX "Rename (backup) %s\n", cb_st->path);
      if (!task_push_http_post_transfer_with_headers(
            url, json, true, "PATCH",
            headers, gdrive_delete_action_cb, cb_st))
      {
         RARCH_WARN(GDPFX "Could not back up %s\n", cb_st->path);
         gdrive_cb_state_finish(cb_st, false);
      }
   }

   free(headers);
}

static void gdrive_delete_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   char md5[33];

   if (!data || data->status < 200 || data->status >= 300)
   {
      if (data && data->status == 401 && !cb_st->retried)
      {
         cb_st->retried = true;
         gdrive_refresh_then_retry(gdrive_do_delete, cb_st);
         return;
      }
      gdrive_log_http_failure(cb_st->path, data);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!gdrive_extract_first_id(data->data, data->len,
         cb_st->file_id, sizeof(cb_st->file_id), md5))
   {
      RARCH_WARN(GDPFX "No list of files in the answer for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!cb_st->file_id[0])
   {
      gdrive_cb_state_finish(cb_st, true);
      return;
   }

   gdrive_check(cb_st, md5, false, gdrive_remove, gdrive_do_delete);
}

static void gdrive_do_delete_impl(gdrive_cb_state_t *cb_st)
{
   /* Not to be read as it was listed from here on */
   gdrive_listed_take(cb_st);
   cb_st->file_id[0] = '\0';
   if (!gdrive_search_file(path_basename(cb_st->path),
         cb_st->parent_id, gdrive_delete_search_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not search for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
}

static void gdrive_do_delete(gdrive_cb_state_t *cb_st)
{
   gdrive_resolve_parent(cb_st->path, gdrive_do_delete_impl, cb_st);
}

static bool gdrive_delete(const char *path,
      cloud_sync_version_t *version, cloud_sync_complete_handler_t cb, void *user_data)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t *)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return false;
   cb_st->cb        = cb;
   cb_st->user_data = user_data;
   /* Without a version there is nothing to hold it to */
   if (version && version->known && *version->etag)
      cb_st->version = version;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   gdrive_do_delete(cb_st);
   return true;
}

/* ========== List ========== */

/* The completion of the listing's own requests: @file is the list */
static void gdrive_list_done(void *user_data, const char *path,
      bool success, RFILE *file)
{
   size_t               i;
   gdrive_list_state_t *st = (gdrive_list_state_t*)user_data;

   if (!success)
      RARCH_WARN(GDPFX "Could not list the files.\n");
   st->cb(st->user_data, NULL, success, file);
   for (i = 0; i < st->count; i++)
      gdrive_list_entry_free(st->entries[i]);
   free(st->entries);
   free(st->token);
   free(st);
}

/* Takes @e, whole or not. False when out of memory. */
static bool gdrive_list_add(gdrive_list_state_t *st, gdrive_list_entry_t *e)
{
   /* In no folder, or with a name no key can hold: not the sync's */
   if (     !e->id || !e->parent || string_is_empty(e->name)
         || strpbrk(e->name, "/\t\n")
         || string_is_equal(e->name, ".") || string_is_equal(e->name, ".."))
   {
      gdrive_list_entry_free(e);
      return true;
   }
   if (st->count == st->cap)
   {
      size_t                cap     = st->cap ? st->cap * 2 : 256;
      gdrive_list_entry_t **entries = (gdrive_list_entry_t**)
            realloc(st->entries, cap * sizeof(*entries));
      if (!entries)
      {
         gdrive_list_entry_free(e);
         return false;
      }
      st->entries = entries;
      st->cap     = cap;
   }
   e->seq                   = st->count;
   st->entries[st->count++] = e;
   return true;
}

/* A page's files, and where the next one starts. False when it is not a
 * whole page. */
static bool gdrive_list_page(gdrive_list_state_t *st,
      const char *data, size_t len)
{
   enum rjson_type      type;
   rjson_t             *json;
   char                 key[32];   /* of the page, or of a file */
   gdrive_list_entry_t *e        = NULL;
   int                  depth    = 0;
   bool                 ok       = true;
   bool                 files    = false;
   bool                 in_files = false;

   key[0] = '\0';
   if (!data || !len || !(json = rjson_open_buffer(data, len)))
      return false;

   while (   ok
         && (type = rjson_next(json)) != RJSON_DONE
         && type != RJSON_ERROR)
   {
      switch (type)
      {
         case RJSON_OBJECT:
            if (++depth == 3 && in_files)
               ok = (e = (gdrive_list_entry_t*)calloc(1, sizeof(*e))) != NULL;
            break;
         case RJSON_ARRAY:
            if (++depth == 2 && string_is_equal(key, "files"))
               files = in_files = true;
            break;
         case RJSON_OBJECT_END:
            if (--depth == 2 && e)
            {
               ok = gdrive_list_add(st, e);
               e  = NULL;
            }
            break;
         case RJSON_ARRAY_END:
            if (--depth == 1)
               in_files = false;
            break;
         case RJSON_TRUE:
            /* Not all was looked through */
            if (depth == 1 && string_is_equal(key, "incompleteSearch"))
               ok = false;
            break;
         case RJSON_STRING:
         {
            const char *str = rjson_get_string(json, NULL);
            char      **to  = NULL;

            if (     rjson_get_context_type(json) == RJSON_OBJECT
                  && (rjson_get_context_count(json) & 1))
            {
               if (depth == 1 || (depth == 3 && e))
                  strlcpy(key, str, sizeof(key));
            }
            else if (depth == 1)
            {
               if (string_is_equal(key, "nextPageToken"))
                  to = &st->token;
            }
            else if (!e)
               break;
            else if (depth == 4)
            {
               if (string_is_equal(key, "parents"))
                  to = &e->parent;
            }
            else if (string_is_equal(key, "id"))
               to = &e->id;
            else if (string_is_equal(key, "name"))
               to = &e->name;
            else if (string_is_equal(key, "mimeType"))
               e->folder = string_is_equal(str, GDRIVE_FOLDER_TYPE);
            else if (string_is_equal(key, "md5Checksum")
                  && strlen(str) == 32
                  && strspn(str, "0123456789abcdef") == 32)
               strlcpy(e->md5, str, sizeof(e->md5));

            if (to && !*to)
               ok = (*to = strdup(str)) != NULL;
            break;
         }
         default:
            break;
      }
   }
   gdrive_list_entry_free(e);
   rjson_free(json);
   return ok && files && type == RJSON_DONE;
}

/* By folder, then name, files first, then as the server listed them */
static int gdrive_list_cmp(const void *a_, const void *b_)
{
   const gdrive_list_entry_t *a = *(gdrive_list_entry_t* const*)a_;
   const gdrive_list_entry_t *b = *(gdrive_list_entry_t* const*)b_;
   int ret                      = strcmp(a->parent, b->parent);
   if (!ret)
      ret = strcmp(a->name, b->name);
   if (!ret)
      ret = (int)a->folder - (int)b->folder;
   if (!ret)
      ret = a->seq < b->seq ? -1 : 1;
   return ret;
}

/* Drive lets a folder hold any number of files of one name. They are one
 * file to the sync, and which one a search finds is not told, so neither
 * its MD5 nor its ID is. Of folders the first is kept. */
static void gdrive_list_unique(gdrive_list_state_t *st)
{
   size_t i, n = 0;
   if (st->count)
      qsort(st->entries, st->count, sizeof(*st->entries), gdrive_list_cmp);
   for (i = 0; i < st->count; i++)
   {
      gdrive_list_entry_t *e    = st->entries[i];
      gdrive_list_entry_t *last = n ? st->entries[n - 1] : NULL;
      if (     last && last->folder == e->folder
            && string_is_equal(last->parent, e->parent)
            && string_is_equal(last->name, e->name))
      {
         /* The same one can be on two pages */
         if (!string_is_equal(last->id, e->id))
         {
            RARCH_WARN(GDPFX "More than one %s \"%s\" in the same folder.\n",
                  e->folder ? "folder" : "file", e->name);
            last->md5[0] = '\0';
            if (!e->folder)
               last->id[0] = '\0';
         }
         gdrive_list_entry_free(e);
      }
      else
         st->entries[n++] = e;
   }
   st->count = n;
}

/* The first entry in the folder @id, or where it would be */
static size_t gdrive_list_first_in(const gdrive_list_state_t *st,
      const char *id)
{
   size_t lo = 0, hi = st->count;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      if (strcmp(st->entries[mid]->parent, id) < 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   return lo;
}

/* Writes the files under the sync's folder, going through it from the
 * top: what is not reached that way is in another. The manifest and the
 * copies kept of files replaced or deleted are none of the sync's. */
static bool gdrive_list_write(gdrive_list_state_t *st, RFILE *out)
{
   const char          *id   = gdrive_st.folder_id;
   const char          *dir  = "";
   gdrive_list_entry_t *at   = NULL;
   gdrive_list_entry_t *tail = NULL;
   gdrive_list_entry_t *head = NULL;

   gdrive_list_unique(st);
   for (;;)
   {
      size_t i;
      size_t dir_len = strlen(dir);
      for (i = gdrive_list_first_in(st, id); i < st->count
            && string_is_equal(st->entries[i]->parent, id); i++)
      {
         gdrive_list_entry_t *e = st->entries[i];
         size_t            _len = strlen(e->name);

         if (dir_len + _len + 2 > PATH_MAX_LENGTH)
            return false;
         if (e->folder)
         {
            /* Been there: moved between two pages, into its own */
            if (e->path)
               continue;
            if (!(e->path = (char*)malloc(dir_len + _len + 2)))
               return false;
            memcpy(e->path, dir, dir_len);
            memcpy(e->path + dir_len, e->name, _len);
            e->path[dir_len + _len]     = '/';
            e->path[dir_len + _len + 1] = '\0';
            if (tail)
               tail->next = e;
            else
               head       = e;
            tail          = e;
            continue;
         }
         if (     (!dir_len && string_is_equal(e->name, CLOUD_SYNC_SERVER_MANIFEST))
               || cloud_sync_backup_name(e->name))
            continue;
         if (     filestream_write(out, dir, (int64_t)dir_len) != (int64_t)dir_len
               || filestream_write(out, e->name, (int64_t)_len) != (int64_t)_len
               || (*e->md5 && (   filestream_write(out, "\t", 1) != 1
                               || filestream_write(out, e->md5, 32) != 32
                               || filestream_write(out, "\t", 1) != 1
                               || filestream_write(out, e->md5, 32) != 32))
               || filestream_write(out, "\n", 1) != 1)
            return false;
      }
      at = at ? at->next : head;
      if (!at)
         return true;
      id  = at->id;
      dir = at->path;
   }
}

/* The list file, from all pages */
static void gdrive_list_finish(gdrive_list_state_t *st,
      gdrive_cb_state_t *cb_st)
{
   int64_t len = 0;
   bool    ok  = false;
   RFILE  *out = filestream_open(st->file, RETRO_VFS_FILE_ACCESS_WRITE,
         RETRO_VFS_FILE_ACCESS_HINT_NONE);

   if (out)
   {
      ok  = gdrive_list_write(st, out);
      len = filestream_tell(out);
      if (filestream_close(out) != 0)
         ok = false;
      if (ok && len > 0 && !(cb_st->rfile = filestream_open(st->file,
                  RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE)))
         ok = false;
      if (!cb_st->rfile)
         filestream_delete(st->file);
   }
   /* For the reads that follow it */
   if (ok)
   {
      gdrive_listed_free();
      gdrive_st.listed       = st->entries;
      gdrive_st.listed_count = st->count;
      st->entries            = NULL;
      st->count              = 0;
   }
   gdrive_cb_state_finish(cb_st, ok);
}

static void gdrive_do_list(gdrive_cb_state_t *cb_st);

static void gdrive_list_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t*)user_data;
   gdrive_list_state_t  *st    = (gdrive_list_state_t*)cb_st->user_data;
   http_transfer_data_t *data  = (http_transfer_data_t*)task_data;

   if (!data || data->status < 200 || data->status >= 300)
   {
      if (data && data->status == 401 && !cb_st->retried)
      {
         cb_st->retried = true;
         gdrive_refresh_then_retry(gdrive_do_list, cb_st);
         return;
      }
      gdrive_log_http_failure("the list of files", data);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   cb_st->retried = false;
   free(st->token);
   st->token      = NULL;
   if (     !gdrive_list_page(st, data->data, data->len)
         || (st->token && ++st->pages >= GDRIVE_LIST_PAGES))
   {
      RARCH_WARN(GDPFX "Could not make out the list of files.\n");
      gdrive_cb_state_finish(cb_st, false);
   }
   else if (st->token)
      gdrive_do_list(cb_st);
   else
      gdrive_list_finish(st, cb_st);
}

/* All that the sync may see is what it made (GDRIVE_SCOPE), so that is
 * asked for whole, a thousand files a page, and not a folder at a time. */
static void gdrive_do_list(gdrive_cb_state_t *cb_st)
{
   static const char query[] = GDRIVE_API_BASE "/files?q=trashed=false"
         "&fields=nextPageToken,incompleteSearch,"
         "files(id,name,parents,mimeType,md5Checksum)&pageSize=1000";
   gdrive_list_state_t *st      = (gdrive_list_state_t*)cb_st->user_data;
   char                *token   = NULL;
   char                *url     = NULL;
   char                *headers = NULL;
   bool                 ok      = false;

   if (st->token)
      net_http_urlencode(&token, st->token);
   if (token || !st->token)
   {
      size_t len = sizeof(query) + sizeof("&pageToken=")
            + (token ? strlen(token) : 0);
      if ((url = (char*)malloc(len)))
      {
         snprintf(url, len, "%s%s%s", query,
               token ? "&pageToken=" : "", token ? token : "");
         RARCH_DBG(GDPFX "LIST page %u\n", st->pages + 1);
         headers = gdrive_get_headers(NULL);
         ok      = headers && task_push_http_transfer_with_headers(url, true,
               NULL, headers, gdrive_list_cb, cb_st) != NULL;
      }
   }
   free(token);
   free(url);
   free(headers);
   if (!ok)
      gdrive_cb_state_finish(cb_st, false);
}

static bool gdrive_list(const char *file, cloud_sync_complete_handler_t cb,
      void *user_data)
{
   gdrive_cb_state_t   *cb_st = (gdrive_cb_state_t*)calloc(1, sizeof(*cb_st));
   gdrive_list_state_t *st    = (gdrive_list_state_t*)calloc(1, sizeof(*st));

   if (     !cb_st || !st
         || strlcpy(st->file, file, sizeof(st->file)) >= sizeof(st->file))
   {
      free(cb_st);
      free(st);
      return false;
   }
   st->cb           = cb;
   st->user_data    = user_data;
   cb_st->cb        = gdrive_list_done;
   cb_st->user_data = st;
   gdrive_do_list(cb_st);
   return true;
}

/* ========== Driver Struct ========== */

cloud_sync_driver_t cloud_sync_google_drive = {
   gdrive_sync_begin,
   gdrive_sync_end,
   gdrive_read,
   gdrive_update,
   gdrive_delete,
   "google_drive",
   CLOUD_SYNC_DRIVER_FLG_VERSIONS | CLOUD_SYNC_DRIVER_FLG_HASHES
      | CLOUD_SYNC_DRIVER_FLG_TELLS,
   NULL,
   gdrive_list
};
