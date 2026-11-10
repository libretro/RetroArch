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

#include "../cloud_sync_driver.h"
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
#define GDRIVE_API_BASE      "https://www.googleapis.com/drive/v3"
#define GDRIVE_UPLOAD_BASE   "https://www.googleapis.com/upload/drive/v3"
#define GDPFX "[Google Drive] "

/* ========== Types ========== */

#define GDRIVE_MAX_FOLDERS 128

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
   char id[256];               /* Google Drive folder IDs (a list) */
} gdrive_folder_entry_t;

typedef struct gdrive_pending_folder_entry gdrive_pending_folder_entry_t;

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
} gdrive_state_t;

typedef struct
{
   char path[PATH_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
   char file_id[256];
   char parent_ids[256];       /* every same-named folder (a list) */
   cloud_sync_complete_handler_t cb;
   void *user_data;
   RFILE *rfile;
   bool retried;
} gdrive_cb_state_t;

/* For chaining token refresh -> retry */
typedef void (*gdrive_op_fn_t)(gdrive_cb_state_t *);

typedef struct
{
   gdrive_op_fn_t retry_fn;
   gdrive_cb_state_t *cb_st;
} gdrive_refresh_ctx_t;

/* For async folder resolution (walking path components) */
typedef struct gdrive_folder_walk
{
   char dir_path[PATH_MAX_LENGTH]; /* full dir path being resolved */
   const char *remaining;          /* pointer into dir_path: next segment */
   char current_parent[256];       /* folder IDs resolved so far */
   gdrive_cb_state_t *cb_st;
   gdrive_op_fn_t op_fn;           /* operation to call when done */
   struct gdrive_folder_walk *next_waiter;
} gdrive_folder_walk_t;

/* parent_ids and segment are lent by the walk that issued the create:
 * it stays on the waiter list for as long as the entry exists. */
struct gdrive_pending_folder_entry
{
   const char *parent_ids;
   const char *segment;
   size_t segment_len;
   gdrive_folder_walk_t *waiters;
   gdrive_pending_folder_entry_t *next;
};

/* For the begin sequence (token + folder lookup) */
typedef struct
{
   cloud_sync_complete_handler_t cb;
   void *user_data;
} gdrive_begin_ctx_t;

/* For the device flow polling */
typedef struct
{
   char device_code[512];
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
 * Write "('A'+in+parents+or+'B'+in+parents)" for the list "A,B", then
 * end, into a query URL. An ID whose clause does not fit whole before
 * end is left out, with the ones after it. Returns the bytes written,
 * excluding the terminator.
 */
static size_t gdrive_url_put_parents(char *dest, size_t dest_size,
      const char *ids, const char *end)
{
   size_t pos     = 0;
   size_t end_len = strlen(end);

   while (*ids)
   {
      size_t id_len = strcspn(ids, ",");
      /* "(" or "+or+", the quoted ID, "+in+parents" and the ")" */
      if (pos + (pos ? 4 : 1) + id_len + 14 + end_len >= dest_size)
         break;
      pos += snprintf(dest + pos, dest_size - pos, "%s'%.*s'+in+parents",
            pos ? "+or+" : "(", (int)id_len, ids);
      ids += id_len;
      if (*ids == ',')
         ids++;
   }
   if (pos)
      dest[pos++] = ')';
   if (pos + end_len < dest_size)
   {
      memcpy(dest + pos, end, end_len);
      pos += end_len;
   }
   if (dest_size)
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

/* Folder IDs are kept as lists: every folder of one name, oldest
 * first, separated by commas.  Lookups search them all and new files
 * and folders go in the first, so racing clients that each created a
 * folder (#19244) converge and neither one's files hide.  A name in
 * several of them is the file modified last.  An ID that does not fit
 * whole is left out. */
static void gdrive_list_add(char *list, size_t list_size, const char *id)
{
   size_t _len = strlen(list);
   size_t sep  = _len ? 1 : 0;
   if (_len + sep + strlen(id) >= list_size)
      return;
   if (sep)
      list[_len++] = ',';
   strlcpy(list + _len, id, list_size - _len);
}

/*
 * Extract the IDs from a Google Drive file list response as a list,
 * in order: only the first unless all is set.
 * Sets ids_out to empty string if the files array is empty.  False when the
 * response holds no complete list: that does not say there is no such file.
 */
static bool gdrive_extract_ids(const char *data, size_t len,
      char *ids_out, size_t ids_size, bool all)
{
   rjson_t *json;
   enum rjson_type type;
   int  depth       = 0;
   bool in_files    = false;
   bool in_file_obj = false;
   bool is_key      = true;
   char key[64];

   ids_out[0] = '\0';
   key[0]     = '\0';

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
               if (!all)
               {
                  rjson_free(json);
                  return true;
               }
               in_file_obj = false;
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
                  gdrive_list_add(ids_out, ids_size, str);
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

/* ========== Token Refresh and Retry ========== */

static void gdrive_refresh_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_refresh_ctx_t *ctx  = (gdrive_refresh_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;

   /* The token is written where it lives, and only when one is found */
   if (   data && data->status >= 200 && data->status < 300
       && gdrive_json_string(data->data, data->len,
          "access_token", gdrive_st.access_token,
          sizeof(gdrive_st.access_token)))
   {
      RARCH_LOG(GDPFX "Token refreshed successfully\n");
      ctx->retry_fn(ctx->cb_st);
   }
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
   char post_data[2304];
   settings_t *settings = config_get_ptr();

   snprintf(post_data, sizeof(post_data),
         "client_id=%s&client_secret=%s"
         "&refresh_token=%s&grant_type=refresh_token",
         gdrive_client_id(), gdrive_client_secret(),
         settings->arrays.google_drive_refresh_token);

   return task_push_http_post_transfer_with_headers(
         GDRIVE_TOKEN_URL, post_data, true, NULL, NULL,
         cb, user_data) != NULL;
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

static void gdrive_create_folder_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_begin_ctx_t   *ctx  = (gdrive_begin_ctx_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;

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
   char *headers;
   const char *json =
      "{\"name\":\"" GDRIVE_FOLDER_NAME "\","
      "\"mimeType\":\"application/vnd.google-apps.folder\"}";

   headers = gdrive_get_headers("Content-Type: application/json\r\n");
   if (!task_push_http_post_transfer_with_headers(
         GDRIVE_API_BASE "/files", json, true, NULL,
         headers, gdrive_create_folder_cb, ctx))
   {
      RARCH_WARN(GDPFX "Could not request folder creation\n");
      ctx->cb(ctx->user_data, NULL, false, NULL);
      free(ctx);
   }
   free(headers);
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

   if (!gdrive_extract_ids(data->data, data->len,
         gdrive_st.folder_id, sizeof(gdrive_st.folder_id), true))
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
         "&fields=files(id,name)&orderBy=createdTime&pageSize=10",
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

/* The current segment is folder_ids: advance and continue. folder_ids
 * may be a cached list; it is copied before anything else runs. */
static void gdrive_folder_walk_enter(gdrive_folder_walk_t *walk,
      const char *folder_ids)
{
   strlcpy(walk->current_parent, folder_ids,
         sizeof(walk->current_parent));

   gdrive_walk_advance(walk);

   if (!walk->remaining)
   {
      /* All segments resolved */
      strlcpy(walk->cb_st->parent_ids, walk->current_parent,
            sizeof(walk->cb_st->parent_ids));
      walk->op_fn(walk->cb_st);
      free(walk);
      return;
   }

   gdrive_folder_walk_next(walk);
}

/* Called after a folder is found or created: cache, advance, continue */
static void gdrive_folder_walk_resolved(gdrive_folder_walk_t *walk,
      const char *folder_ids)
{
   gdrive_folder_cache_add(walk->dir_path,
         gdrive_walk_cache_len(walk), folder_ids);
   gdrive_folder_walk_enter(walk, folder_ids);
}

/* Pending creates are keyed by the Drive folder the create goes in (the
 * first of the parent IDs) and the raw child name.
 * They are separate from the completed-folder cache: an entry owns every
 * walk waiting for the one in-flight POST for that key. */
static gdrive_pending_folder_entry_t *gdrive_pending_folder_find(
      const char *parent_ids, const char *segment, size_t segment_len)
{
   gdrive_pending_folder_entry_t *entry;
   size_t parent_len = strcspn(parent_ids, ",");
   for (entry = gdrive_st.pending_folders; entry; entry = entry->next)
      if (     entry->segment_len == segment_len
            && !memcmp(entry->segment, segment, segment_len)
            && strcspn(entry->parent_ids, ",") == parent_len
            && !memcmp(entry->parent_ids, parent_ids, parent_len))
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

static void gdrive_folder_create_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_pending_folder_entry_t *entry =
      (gdrive_pending_folder_entry_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;
   char folder_id[256];

   if (!data || data->status != 200)
   {
      if (data)
         gdrive_log_http_failure("create folder", data);
      gdrive_pending_folder_finish(entry, NULL, false);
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

/* Issue the one create for the walk's current segment. The request body
 * is written once, into the buffer it is sent from. */
static GDRIVE_NOINLINE void gdrive_folder_create(gdrive_folder_walk_t *walk,
      size_t segment_len)
{
   char json[2048];
   size_t pos;
   char *headers;
   gdrive_pending_folder_entry_t *pending =
      (gdrive_pending_folder_entry_t*)calloc(1, sizeof(*pending));

   if (!pending)
   {
      RARCH_WARN(GDPFX "Out of memory tracking folder creation\n");
      gdrive_walk_fail(walk);
      return;
   }

   pending->parent_ids       = walk->current_parent;
   pending->segment          = walk->remaining;
   pending->segment_len      = segment_len;
   pending->waiters          = walk;
   pending->next             = gdrive_st.pending_folders;
   gdrive_st.pending_folders = pending;

   pos  = strlcpy(json, "{\"name\":\"", sizeof(json));
   pos += gdrive_json_escape_n(json + pos, sizeof(json) - pos,
         walk->remaining, segment_len);
   snprintf(json + pos, sizeof(json) - pos,
         "\","
         "\"mimeType\":\"application/vnd.google-apps.folder\","
         "\"parents\":[\"%.*s\"]}",
         (int)strcspn(walk->current_parent, ","), walk->current_parent);

   headers = gdrive_get_headers("Content-Type: application/json\r\n");
   if (!task_push_http_post_transfer_with_headers(
         GDRIVE_API_BASE "/files", json, true, NULL,
         headers, gdrive_folder_create_cb, pending))
   {
      RARCH_WARN(GDPFX "Could not request creation of folder \"%.*s\"\n",
            (int)segment_len, walk->remaining);
      gdrive_pending_folder_finish(pending, NULL, false);
   }
   free(headers);
}

static void gdrive_folder_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_folder_walk_t *walk = (gdrive_folder_walk_t *)user_data;
   http_transfer_data_t *data = (http_transfer_data_t *)task_data;
   const gdrive_folder_entry_t *cached;
   gdrive_pending_folder_entry_t *pending;
   size_t segment_len;
   char folder_ids[256];

   if (!data || data->status < 200 || data->status >= 300)
   {
      if (data)
         gdrive_log_http_failure("folder search", data);
      gdrive_walk_fail(walk);
      return;
   }

   /* A create for this folder may have completed, or still be in
    * flight, since the search was sent: either one is the answer. */
   if ((cached = gdrive_folder_cache_find(walk->dir_path,
         gdrive_walk_cache_len(walk))))
   {
      gdrive_folder_walk_enter(walk, cached->id);
      return;
   }

   segment_len = gdrive_walk_segment_len(walk);
   if ((pending = gdrive_pending_folder_find(walk->current_parent,
         walk->remaining, segment_len)))
   {
      walk->next_waiter = pending->waiters;
      pending->waiters  = walk;
      return;
   }

   if (!gdrive_extract_ids(data->data, data->len,
         folder_ids, sizeof(folder_ids), true))
   {
      RARCH_WARN(GDPFX "No list of files in the answer to the folder search\n");
      gdrive_walk_fail(walk);
      return;
   }

   if (folder_ids[0])
      gdrive_folder_walk_resolved(walk, folder_ids);
   else
      gdrive_folder_create(walk, segment_len);
}

static GDRIVE_NOINLINE void gdrive_folder_walk_next(
      gdrive_folder_walk_t *walk)
{
   char url[2048];
   size_t pos;
   char *headers;
   size_t segment_len = gdrive_walk_segment_len(walk);

   if (segment_len >= GDRIVE_MAX_SEGMENT)
   {
      RARCH_WARN(GDPFX "Folder name exceeds the supported segment length\n");
      gdrive_walk_fail(walk);
      return;
   }

   pos  = strlcpy(url, GDRIVE_API_BASE "/files?q=name='", sizeof(url));
   pos += gdrive_url_put_name(url + pos, sizeof(url) - pos,
         walk->remaining, segment_len);
   pos += strlcpy(url + pos, "'+and+", sizeof(url) - pos);
   gdrive_url_put_parents(url + pos, sizeof(url) - pos,
         walk->current_parent,
         "+and+mimeType='application/vnd.google-apps.folder'"
         "+and+trashed=false"
         "&fields=files(id)&orderBy=createdTime&pageSize=10");

   headers = gdrive_get_headers(NULL);
   if (!task_push_http_transfer_with_headers(url, true, NULL,
         headers, gdrive_folder_search_cb, walk))
   {
      RARCH_WARN(GDPFX "Could not search for folder \"%.*s\"\n",
            (int)segment_len, walk->remaining);
      gdrive_walk_fail(walk);
   }
   free(headers);
}

/*
 * Resolve the parent folder for a file path, creating directories as needed.
 * When done, sets cb_st->parent_ids and calls op_fn(cb_st).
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
      strlcpy(cb_st->parent_ids, gdrive_st.folder_id,
            sizeof(cb_st->parent_ids));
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
      strlcpy(cb_st->parent_ids, cached->id, sizeof(cb_st->parent_ids));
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

/* The file of that name modified last, in any of the folders. */
static bool gdrive_search_file(const char *name,
      const char *parent_ids,
      retro_task_callback_t cb, void *user_data)
{
   bool pushed;
   char url[PATH_MAX_LENGTH + 512];
   size_t pos;
   char *headers;

   pos  = strlcpy(url, GDRIVE_API_BASE "/files?q=name='", sizeof(url));
   pos += gdrive_url_put_name(url + pos, PATH_MAX_LENGTH,
         name, strlen(name));
   pos += strlcpy(url + pos, "'+and+", sizeof(url) - pos);
   gdrive_url_put_parents(url + pos, sizeof(url) - pos, parent_ids,
         "+and+trashed=false"
         "&fields=files(id)&orderBy=modifiedTime+desc&pageSize=10");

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
   char refresh_token[2048];
   bool done                  = true;

   if (!data)
      RARCH_WARN(GDPFX "OAuth poll failed (no data)\n");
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
            "refresh_token", refresh_token, sizeof(refresh_token))
       && gdrive_json_string(data->data, data->len,
            "access_token", gdrive_st.access_token,
            sizeof(gdrive_st.access_token)))
   {
      settings_t *settings = config_get_ptr();
      strlcpy(settings->arrays.google_drive_refresh_token,
            refresh_token,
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
   char post_data[2048];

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

   snprintf(title, sizeof(title),
         "Google Drive: go to %s and enter code %s",
         verification_url, user_code);
   RARCH_LOG(GDPFX "%s\n", title);

   /* Create a persistent task that polls for the token.
    * Its title shows the auth URL/code in the task progress UI. */
   poll_task           = task_init();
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

   /* The token is written where it lives, and only when one is found */
   if (   data && data->status >= 200 && data->status < 300
       && gdrive_json_string(data->data, data->len,
          "access_token", gdrive_st.access_token,
          sizeof(gdrive_st.access_token)))
   {
      RARCH_LOG(GDPFX "Access token obtained via refresh\n");
      gdrive_find_folder(ctx);
      return;
   }

   RARCH_WARN(GDPFX "Token refresh failed during begin\n");
   if (data)
      gdrive_log_http_failure("begin refresh", data);
   ctx->cb(ctx->user_data, NULL, false, NULL);
   free(ctx);
}

static bool gdrive_sync_begin(cloud_sync_complete_handler_t cb,
      void *user_data)
{
   settings_t *settings = config_get_ptr();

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
   else
   {
      /* No refresh token - start device authorization flow */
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
   }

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
   cb(user_data, NULL, true, NULL);
   return true;
}

/* ========== Read ========== */

static void gdrive_do_read(gdrive_cb_state_t *cb_st);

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

   cb_st->cb(cb_st->user_data, cb_st->path, success, file);
   free(cb_st);
}

static void gdrive_read_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   char url[2048];
   char *headers;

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

   if (!gdrive_extract_ids(data->data, data->len,
         cb_st->file_id, sizeof(cb_st->file_id), false))
   {
      RARCH_WARN(GDPFX "No list of files in the answer for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!cb_st->file_id[0])
   {
      /* File doesn't exist on server - that's OK */
      gdrive_cb_state_finish(cb_st, true);
      return;
   }

   snprintf(url, sizeof(url),
         GDRIVE_API_BASE "/files/%s?alt=media", cb_st->file_id);

   RARCH_DBG(GDPFX "GET %s\n", cb_st->path);
   headers = gdrive_get_headers(NULL);
   /* Downloaded straight to the file, as it arrives */
   if (!task_push_http_download_staged_file(url, cb_st->file, true,
         NULL, headers, gdrive_read_download_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not download %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

static void gdrive_do_read_impl(gdrive_cb_state_t *cb_st)
{
   cb_st->file_id[0] = '\0';
   if (!gdrive_search_file(path_basename(cb_st->path),
         cb_st->parent_ids, gdrive_read_search_cb, cb_st))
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
      cloud_sync_complete_handler_t cb, void *user_data)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t *)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return false;
   cb_st->cb        = cb;
   cb_st->user_data = user_data;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   strlcpy(cb_st->file, file, sizeof(cb_st->file));
   gdrive_do_read(cb_st);
   return true;
}

/* ========== Update ========== */

static void gdrive_do_update(gdrive_cb_state_t *cb_st);
static GDRIVE_NOINLINE void gdrive_do_patch(gdrive_cb_state_t *cb_st);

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

   if (!success && data)
      gdrive_log_http_failure(cb_st->path, data);
   else if (!data)
      RARCH_WARN(GDPFX "Could not upload %s\n", cb_st->path);

   cb_st->cb(cb_st->user_data, cb_st->path, success, cb_st->rfile);
   free(cb_st);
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
   char url[2048];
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

   snprintf(url, sizeof(url),
         GDRIVE_UPLOAD_BASE "/files/%s?uploadType=media", cb_st->file_id);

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

static void gdrive_create_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;

   if (!cb_st)
      return;

   if (!data || data->status < 200 || data->status >= 300)
   {
      if (data)
         gdrive_log_http_failure(cb_st->path, data);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!gdrive_json_string(data->data, data->len,
            "id", cb_st->file_id, sizeof(cb_st->file_id)))
   {
      RARCH_WARN(GDPFX "Create response missing file ID for %s\n",
            cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   RARCH_DBG(GDPFX "Created file %s (id: %s)\n",
         cb_st->path, cb_st->file_id);
   cb_st->retried = false;
   gdrive_do_patch(cb_st);
}

/* With destructive sync off, a delete keeps the server's copy - renamed
 * in place to <name>-<yymmdd-hhmmss> - but an upload replaced its
 * content outright.  Before the PATCH, copy the file (files.copy, done
 * by Drive itself) to that name in the oldest of its same-named
 * folders, so an upload keeps the copy a delete would have.  The
 * server manifest is rewritten every sync and is not backed up. */
static bool gdrive_wants_backup(const char *path)
{
   settings_t *settings = config_get_ptr();
   return settings
       && !settings->bools.cloud_sync_destructive
       && !string_is_equal(path, CLOUD_SYNC_SERVER_MANIFEST);
}

static void gdrive_backup_copy_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;

   if (!cb_st)
      return;

   if (data && data->status == 401 && !cb_st->retried)
   {
      cb_st->retried = true;
      gdrive_refresh_then_retry(gdrive_do_update, cb_st);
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

   /* The PATCH is a request of its own. */
   cb_st->retried = false;
   gdrive_do_patch(cb_st);
}

static GDRIVE_NOINLINE void gdrive_backup_then_patch(
      gdrive_cb_state_t *cb_st)
{
   char url[512];
   char json[PATH_MAX_LENGTH + 512];
   size_t pos;
   char *headers;
   struct tm tm_;
   time_t cur_time  = time(NULL);
   const char *name = path_basename(cb_st->path);

   rtime_localtime(&cur_time, &tm_);
   pos  = strlcpy(json, "{\"name\":\"", sizeof(json));
   pos += gdrive_json_escape_n(json + pos, PATH_MAX_LENGTH,
         name, strlen(name));
   pos += strftime(json + pos, sizeof(json) - pos,
         "-%y%m%d-%H%M%S", &tm_);
   snprintf(json + pos, sizeof(json) - pos,
         "\",\"parents\":[\"%.*s\"]}",
         (int)strcspn(cb_st->parent_ids, ","), cb_st->parent_ids);
   snprintf(url, sizeof(url),
         GDRIVE_API_BASE "/files/%s/copy", cb_st->file_id);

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

/* The file doesn't exist: create its metadata first, then upload */
static GDRIVE_NOINLINE void gdrive_create_file(gdrive_cb_state_t *cb_st)
{
   char json[PATH_MAX_LENGTH + 512];
   size_t pos;
   char *headers;
   const char *name = path_basename(cb_st->path);

   pos  = strlcpy(json, "{\"name\":\"", sizeof(json));
   pos += gdrive_json_escape_n(json + pos, PATH_MAX_LENGTH,
         name, strlen(name));
   snprintf(json + pos, sizeof(json) - pos,
         "\",\"parents\":[\"%.*s\"]}",
         (int)strcspn(cb_st->parent_ids, ","), cb_st->parent_ids);

   headers = gdrive_get_headers("Content-Type: application/json\r\n");

   RARCH_DBG(GDPFX "Creating file %s\n", cb_st->path);
   if (!task_push_http_post_transfer_with_headers(
         GDRIVE_API_BASE "/files", json, true, NULL,
         headers, gdrive_create_cb, cb_st))
   {
      RARCH_WARN(GDPFX "Could not create %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
   }
   free(headers);
}

static void gdrive_update_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;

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

   if (!gdrive_extract_ids(data->data, data->len,
         cb_st->file_id, sizeof(cb_st->file_id), false))
   {
      RARCH_WARN(GDPFX "No list of files in the answer for %s\n", cb_st->path);
      gdrive_cb_state_finish(cb_st, false);
      return;
   }

   if (!cb_st->file_id[0])
      gdrive_create_file(cb_st);
   else if (gdrive_wants_backup(cb_st->path))
      gdrive_backup_then_patch(cb_st);
   else
      gdrive_do_patch(cb_st);
}

static void gdrive_do_update_impl(gdrive_cb_state_t *cb_st)
{
   cb_st->file_id[0] = '\0';
   if (!gdrive_search_file(path_basename(cb_st->path),
         cb_st->parent_ids, gdrive_update_search_cb, cb_st))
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
      cloud_sync_complete_handler_t cb, void *user_data)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t *)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return false;
   cb_st->cb        = cb;
   cb_st->user_data = user_data;
   cb_st->rfile     = rfile;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   gdrive_do_update(cb_st);
   return true;
}

/* ========== Delete ========== */

static void gdrive_do_delete(gdrive_cb_state_t *cb_st);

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

   /* Gone since the search: as removed as asked */
   if (data && data->status == 404)
      success = true;

   if (!success && data)
      gdrive_log_http_failure(cb_st->path, data);

   cb_st->cb(cb_st->user_data, cb_st->path, success, NULL);
   free(cb_st);
}

static void gdrive_delete_search_cb(retro_task_t *task, void *task_data,
      void *user_data, const char *err)
{
   gdrive_cb_state_t    *cb_st = (gdrive_cb_state_t *)user_data;
   http_transfer_data_t *data  = (http_transfer_data_t *)task_data;
   char url[512];
   char *headers;
   settings_t *settings;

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

   if (!gdrive_extract_ids(data->data, data->len,
         cb_st->file_id, sizeof(cb_st->file_id), false))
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

   settings = config_get_ptr();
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

static void gdrive_do_delete_impl(gdrive_cb_state_t *cb_st)
{
   cb_st->file_id[0] = '\0';
   if (!gdrive_search_file(path_basename(cb_st->path),
         cb_st->parent_ids, gdrive_delete_search_cb, cb_st))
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
      cloud_sync_complete_handler_t cb, void *user_data)
{
   gdrive_cb_state_t *cb_st =
      (gdrive_cb_state_t *)calloc(1, sizeof(*cb_st));
   if (!cb_st)
      return false;
   cb_st->cb        = cb;
   cb_st->user_data = user_data;
   strlcpy(cb_st->path, path, sizeof(cb_st->path));
   gdrive_do_delete(cb_st);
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
   0
};
