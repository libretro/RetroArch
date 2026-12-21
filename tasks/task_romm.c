/* RetroArch - A frontend for libretro. GPL-3.0-or-later */
#include "task_romm.h"

#ifdef HAVE_ROMM

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <compat/strl.h>
#include <encodings/base64.h>
#include <features/features_cpu.h>
#include <file/file_path.h>
#include <formats/rxml.h>
#include <lists/dir_list.h>
#include <lrc_hash.h>
#include <net/net_http.h>
#include <queues/task_queue.h>
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "task_content.h"
#include "../configuration.h"
#include "../file_path_special.h"
#include "../menu/menu_driver.h"
#include "../paths.h"
#include "../playlist.h"
#include "../runloop.h"
#include "../verbosity.h"

#define ROMM_API            "/api/sync/retroarch"
#define ROMM_ROOT           ROMM_API "/roms/"
#define ROMM_MAX_XML        (32 * 1024 * 1024)
#define ROMM_PLAYLIST       "RomM - "
#define ROMM_URI_MARKER     ".uri"
#define ROMM_TRANS_MARKER   ".transient"
#define ROMM_IDLE_TIMEOUT   ((retro_time_t)30 * 1000 * 1000)
#define ROMM_TITLE_INTERVAL ((retro_time_t)250 * 1000)

enum romm_action
{
   ROMM_REFRESH,
   ROMM_LOAD,
   ROMM_CLEAR
};

typedef struct
{
   uint64_t limit;
   uint64_t written;
   uint64_t expected;
   retro_time_t last_title;
   sthread_t *thread;
   char *xml;
   RFILE *output;
   struct http_t *http;
   struct string_list *sources;
   const char *error;
   size_t used;
   size_t capacity;
   retro_atomic_int_t cancel;
   retro_atomic_int_t done;
   retro_atomic_int_t progress;
   retro_atomic_int_t done_kib;
   retro_atomic_int_t total_kib;
   enum romm_action action;
   char origin[NAME_MAX_LENGTH];
   char auth[NAME_MAX_LENGTH * 3 + 128];
   char propfind_hdr[NAME_MAX_LENGTH * 3 + 160];
   char playlists[DIR_MAX_LENGTH];
   char content[DIR_MAX_LENGTH];
   char cache[PATH_MAX_LENGTH];
   char current[PATH_MAX_LENGTH];
   char uri[PATH_MAX_LENGTH];
   char core[PATH_MAX_LENGTH];
   char label[NAME_MAX_LENGTH];
   char file[PATH_MAX_LENGTH];
   char url[PATH_MAX_LENGTH];
   char path[PATH_MAX_LENGTH];
   char scratch[PATH_MAX_LENGTH];
   char entry_dir[PATH_MAX_LENGTH];
   bool startup;
   bool changed;
   bool transient;
   bool trimmed;
   bool kept_active;
} romm_job_t;

/* Only the menu/main thread accesses these. A worker owns its snapshot until
 * it publishes done. No directory or server access during menu drawing. */
static romm_job_t *romm_active;
static struct string_list *romm_sources;
static char romm_last_cache[PATH_MAX_LENGTH];

static int romm_compare(const void *a, const void *b)
{
   return strcmp(((const struct string_list_elem*)a)->data,
         ((const struct string_list_elem*)b)->data);
}

static int romm_source_compare(const void *a, const void *b)
{
   const struct string_list_elem *ea = (const struct string_list_elem*)a;
   const struct string_list_elem *eb = (const struct string_list_elem*)b;
   int cmp = strcmp(ea->data, eb->data);
   if (cmp != 0)
      return cmp;
   /* Keep [Local] (attr.i == 1) ahead of [Cached] (attr.i == 0). */
   return eb->attr.i - ea->attr.i;
}

static struct string_list_elem *romm_find(struct string_list *list,
      const char *name)
{
   struct string_list_elem key;
   key.data = (char*)name;
   return list && list->size ? (struct string_list_elem*)bsearch(&key,
         list->elems, list->size, sizeof(key), romm_compare) : NULL;
}

const char *romm_source_label(const char *path)
{
   struct string_list_elem *item = romm_find(romm_sources, path);
   if (item)
      return item->attr.i ? " [Local]" : " [Cached]";
   return " [Network]";
}

static bool romm_component(const char *s)
{
   const unsigned char *p = (const unsigned char*)s;
   if (!s || !*s || *s == '.' || strpbrk(s, "/\\:#?*\"<>|"))
      return false;
   for (; *p; p++)
      if (*p < 32 || *p == 127)
         return false;
   return p[-1] != ' ' && p[-1] != '.';
}

static bool romm_parse(const char *uri, char *platform, size_t platform_sz,
      char *name, size_t name_sz)
{
   const char *rest;
   const char *slash;
   size_t plen;

   if (!romm_path(uri))
      return false;
   rest  = uri + STRLEN_CONST(ROMM_PREFIX);
   slash = strchr(rest, '/');
   if (!slash || slash == rest || strchr(slash + 1, '/'))
      return false;
   plen = (size_t)(slash - rest);
   if (plen >= platform_sz || strlen(slash + 1) >= name_sz)
      return false;
   memcpy(platform, rest, plen);
   platform[plen] = '\0';
   strlcpy(name, slash + 1, name_sz);
   return romm_component(platform) && romm_component(name);
}

static bool romm_dependent_disc(const char *name)
{
   const char *ext = path_get_extension(name);
   if (!ext || !*ext)
      return false;
   return string_is_equal_noncase(ext, "cue")
       || string_is_equal_noncase(ext, "gdi")
       || string_is_equal_noncase(ext, "ccd")
       || string_is_equal_noncase(ext, "m3u")
       || string_is_equal_noncase(ext, "toc");
}

static bool romm_is_protected(const char *protect, const char *dir)
{
   size_t len;
   if (!protect || !*protect || !dir || !*dir)
      return false;
   len = strlen(dir);
   if (strncmp(protect, dir, len) != 0)
      return false;
   return protect[len] == '\0'
       || protect[len] == '/'
       || protect[len] == '\\';
}

static void romm_notify(const char *msg, bool error)
{
   runloop_msg_queue_push(msg, strlen(msg), 1, 180, true, NULL,
         MESSAGE_QUEUE_ICON_DEFAULT,
         error ? MESSAGE_QUEUE_CATEGORY_ERROR : MESSAGE_QUEUE_CATEGORY_INFO);
}

static uint64_t romm_cache_limit(const settings_t *settings)
{
   unsigned gib = settings ? settings->uints.romm_cache_size : 16u;
   if (gib < 1u)
      gib = 1u;
   else if (gib > 512u)
      gib = 512u;
   return (uint64_t)gib * ((uint64_t)1 << 30);
}

static bool romm_configure(romm_job_t *job, settings_t *settings)
{
   const char *url;
   const char *user;
   const char *pass;
   const char *end;
   char hash[65];
   char *encoded;
   int len;

   if (!settings)
      return false;

   url  = settings->arrays.webdav_url;
   user = settings->arrays.webdav_username;
   pass = settings->arrays.webdav_password;

   if (   !string_is_equal(settings->arrays.cloud_sync_driver, "webdav")
       || !string_starts_with(url, "https://")
       || !(end = strchr(url + 8, '/')) || end == url + 8
       || (strcmp(end, ROMM_API "/") && strcmp(end, ROMM_API))
       || strpbrk(url, "@?#\\ \r\n\t") || !*user || strchr(user, ':')
       || !*pass || !*settings->paths.directory_cache)
      return false;
   if ((size_t)(end - url) >= sizeof(job->origin))
      return false;
   strlcpy(job->origin, url, (size_t)(end - url) + 1);
   len = snprintf(job->scratch, sizeof(job->scratch), "%s\n%s",
         job->origin, user);
   if (len < 0 || (size_t)len >= sizeof(job->scratch))
      return false;
   sha256_hash(hash, (const uint8_t*)job->scratch, len);
   len = snprintf(job->cache, sizeof(job->cache), "%s/romm/%s",
         settings->paths.directory_cache, hash);
   if (len < 0 || (size_t)len + 66 + NAME_MAX_LENGTH >= sizeof(job->cache))
      return false;
   len = snprintf(job->scratch, sizeof(job->scratch), "%s:%s", user, pass);
   if (len < 0 || (size_t)len >= sizeof(job->scratch))
      return false;
   encoded = base64(job->scratch, len, &len);
   if (!encoded)
      return false;
   len = snprintf(job->auth, sizeof(job->auth),
         "Authorization: Basic %s\r\nAccept-Encoding: identity\r\n",
         encoded);
   free(encoded);
   if (len <= 0 || (size_t)len >= sizeof(job->auth))
      return false;
   len = snprintf(job->propfind_hdr, sizeof(job->propfind_hdr),
         "%sDepth: 1\r\n", job->auth);
   if (len <= 0 || (size_t)len >= sizeof(job->propfind_hdr))
      return false;

   strlcpy(job->playlists, settings->paths.directory_playlist,
         sizeof(job->playlists));
   strlcpy(job->content, settings->paths.directory_menu_content,
         sizeof(job->content));
   job->limit = romm_cache_limit(settings);
   if (runloop_get_flags() & RUNLOOP_FLAG_CORE_RUNNING)
   {
      const char *active = path_get(RARCH_PATH_CONTENT);
      if (active && *active)
         strlcpy(job->current, active, sizeof(job->current));
   }
   return true;
}

static bool romm_read_cache_entry(const char *entry_dir,
      char *scratch, size_t scratch_sz,
      char *uri_out, size_t uri_sz,
      uint64_t *size_out, int64_t *mtime_out, bool *transient_out)
{
   char platform[NAME_MAX_LENGTH];
   char name[NAME_MAX_LENGTH];
   void *raw      = NULL;
   int64_t rlen   = 0;
   int64_t fsize  = 0;
   int64_t mtime  = 0;
   bool valid     = false;

   fill_pathname_join_special(scratch, entry_dir, ROMM_URI_MARKER, scratch_sz);
   if (!filestream_read_file(scratch, &raw, &rlen) || !raw)
      return false;

   if (rlen > 0 && (size_t)rlen < uri_sz)
   {
      char *s = (char*)raw;
      while (rlen > 0 && (s[rlen - 1] == '\n' || s[rlen - 1] == '\r'))
         rlen--;
      s[rlen] = '\0';
      if (romm_parse(s, platform, sizeof(platform), name, sizeof(name)))
      {
         if (mtime_out && !path_get_mtime(scratch, &mtime))
            mtime = 0;
         fill_pathname_join_special(scratch, entry_dir, name, scratch_sz);
         fsize = path_get_size(scratch);
         if (fsize > 0 && !path_is_directory(scratch))
         {
            strlcpy(uri_out, s, uri_sz);
            if (size_out)
               *size_out = (uint64_t)fsize;
            if (mtime_out)
               *mtime_out = mtime;
            if (transient_out)
            {
               fill_pathname_join_special(scratch, entry_dir,
                     ROMM_TRANS_MARKER, scratch_sz);
               *transient_out = path_is_valid(scratch);
            }
            valid = true;
         }
      }
   }
   free(raw);
   return valid;
}

/* Enforces cache policies on @cache_root: removes incomplete slots when
 * @clean_incomplete is set, removes oversized session-only slots when
 * @remove_transient is set, and evicts least-recently-used persistent slots
 * until total persistent bytes <= @limit. Never removes @protect or @skip. */
static bool romm_trim_cache(const char *cache_root, const char *protect,
      const char *skip, uint64_t limit, bool remove_transient,
      bool clean_incomplete, bool *kept_active)
{
   size_t i;
   uint64_t total           = 0;
   uint64_t *sizes          = NULL;
   int64_t *mtimes          = NULL;
   uint8_t *flags           = NULL;
   char *scratch            = NULL;
   char *uri                = NULL;
   struct string_list *dirs = NULL;

   if (!cache_root || !*cache_root || !path_is_directory(cache_root))
      return true;
   dirs = dir_list_new(cache_root, NULL, true, true, false, false);
   if (!dirs)
      return true;

   sizes   = (uint64_t*)calloc(dirs->size + 1, sizeof(*sizes));
   mtimes  = (int64_t*)calloc(dirs->size + 1, sizeof(*mtimes));
   flags   = (uint8_t*)calloc(dirs->size + 1, sizeof(*flags));
   scratch = (char*)malloc(PATH_MAX_LENGTH);
   uri     = (char*)malloc(PATH_MAX_LENGTH);

   if (sizes && mtimes && flags && scratch && uri)
   {
      for (i = 0; i < dirs->size; i++)
      {
         const char *dir = dirs->elems[i].data;
         bool is_prot;
         bool is_trans = false;

         if (dirs->elems[i].attr.i != RARCH_DIRECTORY)
            continue;
         is_prot = romm_is_protected(protect, dir)
                || (skip && *skip && string_is_equal(dir, skip));
         if (!romm_read_cache_entry(dir, scratch, PATH_MAX_LENGTH,
                  uri, PATH_MAX_LENGTH, &sizes[i], &mtimes[i], &is_trans))
         {
            if (clean_incomplete && !is_prot)
               path_remove_tree(dir);
            continue;
         }
         if (is_trans)
         {
            if (remove_transient)
            {
               if (is_prot)
               {
                  if (kept_active)
                     *kept_active = true;
               }
               else
                  path_remove_tree(dir);
            }
            continue;
         }
         flags[i] = 1 | (is_prot ? 2 : 0);
         total   += sizes[i];
      }

      while (total > limit)
      {
         size_t oldest = dirs->size;
         for (i = 0; i < dirs->size; i++)
         {
            if ((flags[i] & 1) && !(flags[i] & 2)
                  && (oldest == dirs->size || mtimes[i] < mtimes[oldest]))
               oldest = i;
         }
         if (oldest == dirs->size)
         {
            if (kept_active)
               *kept_active = true;
            break;
         }
         RARCH_LOG("[RomM] Evicting cached entry \"%s\".\n",
               dirs->elems[oldest].data);
         path_remove_tree(dirs->elems[oldest].data);
         flags[oldest] = 0;
         total        -= sizes[oldest];
      }
   }

   free(uri);
   free(scratch);
   free(flags);
   free(mtimes);
   free(sizes);
   string_list_free(dirs);
   return total <= limit;
}

static bool romm_find_local(const romm_job_t *job, const char *platform,
      const char *name, char *out, size_t out_sz)
{
   int len;
   if (!job->content[0])
      return false;
   len = snprintf(out, out_sz, "%s/%s/%s", job->content, platform, name);
   if (len > 0 && (size_t)len < out_sz
         && path_is_valid(out) && !path_is_directory(out))
      return true;
   len = snprintf(out, out_sz, "%s/%s", job->content, name);
   if (len > 0 && (size_t)len < out_sz
         && path_is_valid(out) && !path_is_directory(out))
      return true;
   out[0] = '\0';
   return false;
}

static void romm_scan_sources(romm_job_t *job)
{
   struct string_list *sources;
   struct string_list *dirs;
   struct string_list *top_files = NULL;
   union string_list_elem_attr attr;
   size_t i;

   sources = string_list_new();
   if (!sources)
      return;

   /* 1. Cached entries under job->cache */
   if (job->cache[0] && path_is_directory(job->cache)
         && (dirs = dir_list_new(job->cache, NULL, true, true, false, false)))
   {
      attr.i = 0;
      for (i = 0; i < dirs->size; i++)
      {
         if (dirs->elems[i].attr.i != RARCH_DIRECTORY)
            continue;
         if (romm_read_cache_entry(dirs->elems[i].data,
                  job->scratch, sizeof(job->scratch),
                  job->path, sizeof(job->path), NULL, NULL, NULL))
            string_list_append(sources, job->path, attr);
      }
      string_list_free(dirs);
   }

   /* 2. Local entries in job->content matching RomM platform playlists */
   if (job->content[0] && path_is_directory(job->content)
         && job->playlists[0] && path_is_directory(job->playlists)
         && (dirs = dir_list_new(job->playlists, "lpl", false, false,
               false, false)))
   {
      struct string_list *root_list = dir_list_new(job->content, NULL,
            false, false, false, false);
      if (root_list)
      {
         top_files = string_list_new();
         if (top_files)
         {
            attr.i = 0;
            for (i = 0; i < root_list->size; i++)
            {
               const char *base = path_basename(root_list->elems[i].data);
               if (base && romm_component(base))
                  string_list_append(top_files, base, attr);
            }
            if (top_files->size > 1)
               qsort(top_files->elems, top_files->size,
                     sizeof(*top_files->elems), romm_compare);
         }
         string_list_free(root_list);
      }

      attr.i = 1;
      for (i = 0; i < dirs->size; i++)
      {
         const char *pl_path = dirs->elems[i].data;
         const char *base    = path_basename(pl_path);
         char platform[NAME_MAX_LENGTH];
         size_t blen;
         int n;

         if (!base || !string_starts_with(base, ROMM_PLAYLIST)
               || !string_ends_with(base, ".lpl"))
            continue;
         blen = strlen(base) - STRLEN_CONST(ROMM_PLAYLIST) - 4;
         if (blen == 0 || blen >= sizeof(platform))
            continue;
         memcpy(platform, base + STRLEN_CONST(ROMM_PLAYLIST), blen);
         platform[blen] = '\0';
         if (!romm_component(platform))
            continue;

         /* Check <content>/<platform>/<file> */
         n = snprintf(job->scratch, sizeof(job->scratch), "%s/%s",
               job->content, platform);
         if (n > 0 && (size_t)n < sizeof(job->scratch)
               && path_is_directory(job->scratch))
         {
            struct string_list *pfiles = dir_list_new(job->scratch, NULL,
                  false, false, false, false);
            if (pfiles)
            {
               size_t j;
               for (j = 0; j < pfiles->size; j++)
               {
                  const char *fname = path_basename(pfiles->elems[j].data);
                  if (!fname || !romm_component(fname))
                     continue;
                  n = snprintf(job->path, sizeof(job->path),
                        ROMM_PREFIX "%s/%s", platform, fname);
                  if (n > 0 && (size_t)n < sizeof(job->path))
                     string_list_append(sources, job->path, attr);
               }
               string_list_free(pfiles);
            }
         }

         /* Check top-level <content>/<file> against this platform's playlist */
         if (top_files && top_files->size > 0)
         {
            playlist_config_t *cfg = (playlist_config_t*)calloc(1, sizeof(*cfg));
            if (cfg)
            {
               playlist_t *pl;
               strlcpy(cfg->path, pl_path, sizeof(cfg->path));
               cfg->capacity = COLLECTION_SIZE;
               pl = playlist_init(cfg);
               free(cfg);
               if (pl)
               {
                  size_t j;
                  size_t psz = playlist_get_size(pl);
                  for (j = 0; j < psz; j++)
                  {
                     const struct playlist_entry *e = NULL;
                     char p_plat[NAME_MAX_LENGTH];
                     char p_name[NAME_MAX_LENGTH];
                     playlist_get_index(pl, j, &e);
                     if (e && e->path
                           && romm_parse(e->path, p_plat, sizeof(p_plat),
                                 p_name, sizeof(p_name))
                           && romm_find(top_files, p_name))
                        string_list_append(sources, e->path, attr);
                  }
                  playlist_free(pl);
               }
            }
         }
      }
      string_list_free(dirs);
      if (top_files)
         string_list_free(top_files);
   }

   /* Sort and deduplicate, keeping [Local] (attr.i == 1) over [Cached]. */
   if (sources->size > 1)
   {
      size_t out = 0;
      qsort(sources->elems, sources->size, sizeof(*sources->elems),
            romm_source_compare);
      for (i = 0; i < sources->size; i++)
      {
         if (out > 0 && strcmp(sources->elems[out - 1].data,
                  sources->elems[i].data) == 0)
         {
            free(sources->elems[i].data);
            continue;
         }
         sources->elems[out++] = sources->elems[i];
      }
      sources->size = out;
   }

   if (job->sources)
      string_list_free(job->sources);
   job->sources = sources;
}

/* PROPFIND bodies are bounded per platform. GET bodies go directly to
 * an atomic file, including on platforms with a 32-bit address space. */
static bool romm_receive(void *data, const void *bytes, size_t len)
{
   romm_job_t *job = (romm_job_t*)data;
   if (retro_atomic_load_acquire_int(&job->cancel))
      return false;
   if (job->output)
   {
      if (net_http_status(job->http) != 200)
         return true;
      if (!job->trimmed)
      {
         const char *cl = net_http_header(job->http, "Content-Length");
         job->trimmed = true;
         if (cl && *cl)
         {
            char *endp = NULL;
            uint64_t total = (uint64_t)strtoull(cl, &endp, 10);
            if (endp && *endp == '\0' && total > 0)
            {
               job->expected = total;
               retro_atomic_store_release_int(&job->total_kib,
                     (int)(total >> 10));
               if (total > job->limit)
               {
                  job->transient = true;
                  RARCH_LOG("[RomM] File exceeds cache limit; keeping for this session only.\n");
               }
               else if (!romm_trim_cache(job->cache, job->current,
                        job->entry_dir, job->limit - total, false, true, NULL))
                  job->transient = true;
            }
         }
      }
      if (filestream_write(job->output, bytes, len) != (int64_t)len)
         return false;
      job->written += (uint64_t)len;
      retro_atomic_store_release_int(&job->done_kib,
            (int)(job->written >> 10));
      if (job->expected > 0)
      {
         int pct = (int)((job->written * 100) / job->expected);
         if (pct > 100)
            pct = 100;
         retro_atomic_store_release_int(&job->progress, pct);
      }
      return true;
   }
   if (len > ROMM_MAX_XML - job->used)
      return false;
   if (job->used + len > job->capacity)
   {
      size_t cap = (job->used + len) * 2;
      char *xml;
      if (cap > ROMM_MAX_XML)
         cap = ROMM_MAX_XML;
      if (!(xml = (char*)realloc(job->xml, cap + 1)))
         return false;
      job->capacity = cap;
      job->xml      = xml;
   }
   memcpy(job->xml + job->used, bytes, len);
   job->used += len;
   return true;
}

static bool romm_request(romm_job_t *job, bool redirected)
{
   struct http_connection_t *conn;
   size_t progress = 0;
   size_t total    = 0;
   retro_time_t last = cpu_features_get_time_usec();
   int status;
   bool follow = false;
   bool ok     = false;

   if (retro_atomic_load_acquire_int(&job->cancel))
      return false;
   conn = net_http_connection_new(job->url,
         job->output ? "GET" : "PROPFIND", NULL);
   if (!conn)
      return false;
   net_http_connection_set_headers(conn,
         job->output ? job->auth : job->propfind_hdr);
   net_http_connection_set_redirects(conn, false);
   net_http_connection_set_sink(conn, romm_receive, job);
   if (net_http_connection_iterate(conn) && net_http_connection_done(conn))
      job->http = net_http_new_isolated(conn);
   net_http_connection_free(conn);
   if (!job->http)
      return false;
   for (;;)
   {
      size_t before = progress;
      if (net_http_update(job->http, &progress, &total))
         break;
      if (progress != before)
         last = cpu_features_get_time_usec();
      if (retro_atomic_load_acquire_int(&job->cancel)
            || cpu_features_get_time_usec() - last > ROMM_IDLE_TIMEOUT)
         goto end;
      net_http_wait(job->http, 100);
   }
   status = net_http_status(job->http);
   if (job->output && (status == 307 || status == 302) && !redirected)
   {
      const char *location = net_http_header(job->http, "Location");
      /* RomM redirects to its content endpoint. Never forward credentials
       * to a server or a scheme supplied by a response. */
      if (location && string_starts_with(location, "/api/roms/")
            && !strpbrk(location, "\r\n\t \\#"))
      {
         int n = snprintf(job->url, sizeof(job->url), "%s%s",
               job->origin, location);
         follow = n > 0 && (size_t)n < sizeof(job->url);
      }
   }
   else
      ok = !net_http_error(job->http) && status == (job->output ? 200 : 207);
   if (!ok && !follow)
      RARCH_WARN("[RomM] Request failed (HTTP %d).\n", status);
end:
   net_http_delete(job->http);
   job->http = NULL;
   return follow ? romm_request(job, true) : ok;
}

static bool romm_named(rxml_node_t *node, const char *name)
{
   const char *colon;
   if (!node || !node->name)
      return false;
   colon = strrchr(node->name, ':');
   return !strcmp(colon ? colon + 1 : node->name, name);
}

static rxml_node_t *romm_child(rxml_node_t *node, const char *name)
{
   rxml_node_t *child;
   for (child = node ? node->children : NULL; child; child = child->next)
      if (romm_named(child, name))
         return child;
   return NULL;
}

/* Only direct children of the requested collection can become playlist
 * paths. Decode once, validate, and encode again when making a request. */
static struct string_list *romm_list(romm_job_t *job, const char *platform)
{
   rxml_document_t *doc;
   rxml_node_t *root;
   rxml_node_t *node;
   struct string_list *list = NULL;
   const char *prefix;
   size_t n;
   bool self = false;
   char name[NAME_MAX_LENGTH];
   union string_list_elem_attr attr = {0};

   int url_len;
   if (platform)
      net_http_urlencode_to(job->scratch, sizeof(job->scratch), platform);
   url_len = snprintf(job->url, sizeof(job->url), "%s" ROMM_ROOT "%s%s",
         job->origin, platform ? job->scratch : "", platform ? "/" : "");
   if (url_len <= 0 || (size_t)url_len >= sizeof(job->url))
      return NULL;
   prefix = job->url + strlen(job->origin);
   n      = strlen(prefix);
   if (!romm_request(job, false) || !job->used)
      return NULL;
   job->xml[job->used] = '\0';
   doc = rxml_load_document_owned_opts(job->xml, job->used,
         RXML_OPT_STRICT_EOF, NULL);
   job->used = job->capacity = 0;
   job->xml = NULL;
   if (!doc)
      return NULL;
   root = rxml_root_node(doc);
   if (!root || !romm_named(root, "multistatus") || !(list = string_list_new()))
      goto end;
   for (node = root->children; node; node = node->next)
   {
      int size;
      char *part;
      rxml_node_t *href;
      rxml_node_t *propstat;
      rxml_node_t *ok_propstat = NULL;
      rxml_node_t *status;
      rxml_node_t *type;
      size_t hlen;

      if (!romm_named(node, "response"))
         continue;
      if (retro_atomic_load_acquire_int(&job->cancel))
         goto fail;
      href = romm_child(node, "href");
      if (!href || !href->data)
         goto fail;

      hlen = strlen(href->data);
      /* Match self collection with or without trailing slash. */
      if (hlen == n - 1 && !strncmp(href->data, prefix, n - 1))
      {
         self = true;
         continue;
      }
      if (strncmp(href->data, prefix, n))
         goto fail;

      for (propstat = node->children; propstat; propstat = propstat->next)
      {
         if (!romm_named(propstat, "propstat"))
            continue;
         status = romm_child(propstat, "status");
         if (status && status->data && strstr(status->data, " 200 "))
         {
            ok_propstat = propstat;
            break;
         }
      }
      if (!ok_propstat)
         ok_propstat = romm_child(node, "propstat");
      type = romm_child(romm_child(ok_propstat, "prop"), "resourcetype");

      part = href->data + n;
      if (!*part)
      {
         self = !type || romm_child(type, "collection") != NULL;
         continue;
      }
      if (!type)
         continue;
      if (romm_child(type, "collection"))
      {
         if (platform || part[strlen(part) - 1] != '/')
            continue;
         part[strlen(part) - 1] = '\0';
      }
      else if (!platform)
         continue;
      size = net_http_urldecode(name, sizeof(name), part);
      if (size <= 0 || (size_t)size != strlen(name) || !romm_component(name))
         continue;
      if (!string_list_append(list, name, attr))
         goto fail;
   }
   if (!self && list->size == 0)
      goto fail;
   if (list->size > 1)
   {
      size_t i, out = 0;
      qsort(list->elems, list->size, sizeof(*list->elems), romm_compare);
      for (i = 0; i < list->size; i++)
      {
         if (out > 0 && strcmp(list->elems[out - 1].data,
                  list->elems[i].data) == 0)
         {
            free(list->elems[i].data);
            continue;
         }
         list->elems[out++] = list->elems[i];
      }
      list->size = out;
   }
   goto end;
fail:
   string_list_free(list);
   list = NULL;
end:
   rxml_free_document(doc);
   return list;
}

/* Keep per-game core choices and playlist settings across refreshes.
 * Never replace a playlist containing the user's own paths. */
static bool romm_update(romm_job_t *job, const char *platform,
      struct string_list *games)
{
   playlist_t *pl;
   playlist_write_t *writer;
   playlist_config_t *cfg = (playlist_config_t*)calloc(1, sizeof(*cfg));
   size_t i;
   int len;
   bool ok = false;
   bool changed = false;
   bool existed = false;
   char title[NAME_MAX_LENGTH];

   if (!cfg)
      return false;
   len = snprintf(cfg->path, sizeof(cfg->path), "%s/" ROMM_PLAYLIST "%s.lpl",
         job->playlists, platform);
   cfg->capacity = COLLECTION_SIZE;
   if (len <= 0 || (size_t)len >= sizeof(cfg->path)
         || games->size > cfg->capacity)
   {
      free(cfg);
      return false;
   }
   strlcpy(job->scratch, cfg->path, sizeof(job->scratch));
   existed = path_is_valid(job->scratch);
   pl = playlist_init(cfg);
   free(cfg);
   if (!pl)
      return false;
   len = snprintf(job->path, sizeof(job->path), ROMM_PREFIX "%s/", platform);
   if (len < 0 || (size_t)len + NAME_MAX_LENGTH > sizeof(job->path))
      goto end;
   for (i = playlist_get_size(pl); i > 0; i--)
   {
      struct string_list_elem *found;
      const struct playlist_entry *e = NULL;
      playlist_get_index(pl, i - 1, &e);
      if (!e || !e->path || strncmp(e->path, job->path, len))
         goto end;
      found = romm_find(games, e->path + len);
      if (found)
         found->attr.i = 1;
      else
      {
         playlist_delete_index(pl, i - 1);
         changed = true;
      }
   }
   for (i = 0; i < games->size; i++)
   {
      struct playlist_entry e = {0};
      const char *name = games->elems[i].data;
      if (games->elems[i].attr.i || (i && !strcmp(name, games->elems[i-1].data)))
         continue;
      strlcpy(job->path + len, name, sizeof(job->path) - len);
      fill_pathname(title, name, "", sizeof(title));
      e.path      = job->path;
      e.label     = title;
      e.core_path = (char*)FILE_PATH_DETECT;
      e.core_name = (char*)FILE_PATH_DETECT;
      if (!playlist_push_unchecked(pl, &e))
         goto end;
      changed = true;
   }
   if (!changed)
      ok = true;
   else if (playlist_get_size(pl) == 0)
   {
      if (!existed || filestream_delete(job->scratch) == 0)
      {
         ok = true;
         if (existed)
            job->changed = true;
      }
   }
   else if (!retro_atomic_load_acquire_int(&job->cancel))
   {
      playlist_qsort(pl);
      if ((writer = playlist_write_begin(pl)))
      {
         playlist_write_step(writer, pl, NULL, NULL);
         ok = playlist_write_end(writer, pl);
         if (ok)
            job->changed = true;
      }
   }
end:
   playlist_free(pl);
   return ok;
}

static bool romm_playlist_is_managed(const char *pl_path)
{
   playlist_config_t *cfg = (playlist_config_t*)calloc(1, sizeof(*cfg));
   playlist_t *pl;
   size_t i;
   size_t sz;
   bool managed = true;

   if (!cfg)
      return false;
   strlcpy(cfg->path, pl_path, sizeof(cfg->path));
   cfg->capacity = COLLECTION_SIZE;
   pl = playlist_init(cfg);
   free(cfg);
   if (!pl)
      return false;
   sz = playlist_get_size(pl);
   if (sz == 0)
      managed = false;
   for (i = 0; i < sz; i++)
   {
      const struct playlist_entry *e = NULL;
      playlist_get_index(pl, i, &e);
      if (!e || !e->path || !romm_path(e->path))
      {
         managed = false;
         break;
      }
   }
   playlist_free(pl);
   return managed;
}

static void romm_prune_playlists(romm_job_t *job, struct string_list *platforms)
{
   struct string_list *files;
   size_t i;

   if (!job->playlists[0] || !path_is_directory(job->playlists))
      return;
   files = dir_list_new(job->playlists, "lpl", false, false, false, false);
   if (!files)
      return;
   for (i = 0; i < files->size; i++)
   {
      const char *pl_path = files->elems[i].data;
      const char *base    = path_basename(pl_path);
      char platform[NAME_MAX_LENGTH];
      size_t blen;

      if (!base || !string_starts_with(base, ROMM_PLAYLIST)
            || !string_ends_with(base, ".lpl"))
         continue;
      blen = strlen(base) - STRLEN_CONST(ROMM_PLAYLIST) - 4;
      if (blen == 0 || blen >= sizeof(platform))
         continue;
      memcpy(platform, base + STRLEN_CONST(ROMM_PLAYLIST), blen);
      platform[blen] = '\0';
      if (romm_find(platforms, platform))
         continue;
      if (romm_playlist_is_managed(pl_path)
            && filestream_delete(pl_path) == 0)
         job->changed = true;
   }
   string_list_free(files);
}

static bool romm_refresh(romm_job_t *job)
{
   size_t i;
   struct string_list *platforms;
   bool ok = true;

   if (job->startup)
      romm_trim_cache(job->cache, job->current, NULL, job->limit,
            true, true, NULL);

   if (!*job->playlists || !path_mkdir(job->playlists)
         || !(platforms = romm_list(job, NULL)))
   {
      romm_scan_sources(job);
      return false;
   }

   for (i = 0; i < platforms->size; i++)
   {
      const char *platform = platforms->elems[i].data;
      struct string_list *games;
      if (retro_atomic_load_acquire_int(&job->cancel))
      {
         ok = false;
         break;
      }
      games = romm_list(job, platform);
      if (!games)
      {
         ok = false;
         break;
      }
      if (!romm_update(job, platform, games))
         ok = false;
      string_list_free(games);
      retro_atomic_store_release_int(&job->progress,
            (int)((i + 1) * 100 / platforms->size));
   }

   if (ok && !retro_atomic_load_acquire_int(&job->cancel))
      romm_prune_playlists(job, platforms);
   string_list_free(platforms);
   romm_scan_sources(job);
   return ok;
}

static bool romm_load(romm_job_t *job)
{
   char platform[NAME_MAX_LENGTH];
   char name[NAME_MAX_LENGTH];
   char enc_plat[NAME_MAX_LENGTH * 3];
   char enc_name[NAME_MAX_LENGTH * 3];
   char hash[65];
   int64_t actual_size;
   bool ok;
   int len;

   if (!romm_parse(job->uri, platform, sizeof(platform), name, sizeof(name)))
   {
      job->error = "Invalid RomM content path.";
      return false;
   }

   /* 1. Prefer a local ROM if present in the content directory. */
   if (romm_find_local(job, platform, name, job->file, sizeof(job->file)))
   {
      RARCH_LOG("[RomM] Using local content \"%s\".\n", job->file);
      return true;
   }

   /* 2. Check the cache for this account + URI. */
   sha256_hash(hash, (const uint8_t*)job->uri, strlen(job->uri));
   len = snprintf(job->entry_dir, sizeof(job->entry_dir), "%s/%s",
         job->cache, hash);
   if (len <= 0 || (size_t)len + 1 + strlen(name) >= sizeof(job->file))
      return false;
   fill_pathname_join_special(job->file, job->entry_dir, name,
         sizeof(job->file));

   if (romm_read_cache_entry(job->entry_dir, job->scratch,
            sizeof(job->scratch), job->path, sizeof(job->path),
            NULL, NULL, NULL)
         && strcmp(job->path, job->uri) == 0
         && path_is_valid(job->file) && !path_is_directory(job->file))
   {
      /* Touch .uri to update LRU timestamp. */
      fill_pathname_join_special(job->scratch, job->entry_dir,
            ROMM_URI_MARKER, sizeof(job->scratch));
      filestream_write_file(job->scratch, job->uri, strlen(job->uri));
      RARCH_LOG("[RomM] Using cached content \"%s\".\n", job->file);
      return true;
   }

   /* 3. Not local or cached: download from RomM. */
   if (romm_dependent_disc(name))
   {
      job->error = "RomM disc sheet needs companion files; use a single-file image.";
      return false;
   }
   if (!path_mkdir(job->cache))
      return false;
   path_remove_tree(job->entry_dir);
   if (!path_mkdir(job->entry_dir))
      return false;

   net_http_urlencode_to(enc_plat, sizeof(enc_plat), platform);
   net_http_urlencode_to(enc_name, sizeof(enc_name), name);
   len = snprintf(job->url, sizeof(job->url), "%s" ROMM_ROOT "%s/%s",
         job->origin, enc_plat, enc_name);
   if (len <= 0 || (size_t)len >= sizeof(job->url))
   {
      path_remove_tree(job->entry_dir);
      return false;
   }

   job->output = filestream_open_atomic(job->file);
   if (!job->output)
   {
      path_remove_tree(job->entry_dir);
      return false;
   }

   RARCH_LOG("[RomM] Downloading \"%s\".\n", name);
   ok = romm_request(job, false);
   if (retro_atomic_load_acquire_int(&job->cancel))
      ok = false;
   ok = (filestream_commit_atomic(job->output, job->file, ok) == 0) && ok;
   job->output = NULL;

   if (!ok)
   {
      path_remove_tree(job->entry_dir);
      return false;
   }

   actual_size = path_get_size(job->file);
   if (actual_size <= 0)
   {
      path_remove_tree(job->entry_dir);
      return false;
   }

   if (!job->trimmed)
   {
      if ((uint64_t)actual_size > job->limit)
         job->transient = true;
      else if (!romm_trim_cache(job->cache, job->current, job->entry_dir,
               job->limit - (uint64_t)actual_size, false, true, NULL))
         job->transient = true;
   }

   if (job->transient)
   {
      fill_pathname_join_special(job->scratch, job->entry_dir,
            ROMM_TRANS_MARKER, sizeof(job->scratch));
      if (!filestream_write_file(job->scratch, "", 0))
      {
         path_remove_tree(job->entry_dir);
         return false;
      }
   }

   fill_pathname_join_special(job->scratch, job->entry_dir,
         ROMM_URI_MARKER, sizeof(job->scratch));
   if (!filestream_write_file(job->scratch, job->uri, strlen(job->uri)))
   {
      path_remove_tree(job->entry_dir);
      return false;
   }

   romm_scan_sources(job);
   RARCH_LOG("[RomM] Download complete.\n");
   return true;
}

static bool romm_clear(romm_job_t *job)
{
   bool ok = romm_trim_cache(job->cache, job->current, NULL, 0,
         true, true, &job->kept_active);
   romm_scan_sources(job);
   return ok;
}

static void romm_worker(void *data)
{
   romm_job_t *job = (romm_job_t*)data;
   bool ok         = false;

   switch (job->action)
   {
      case ROMM_REFRESH:
         ok = romm_refresh(job);
         if (!ok && !job->error)
            job->error = "Could not refresh the RomM library.";
         break;
      case ROMM_LOAD:
         ok = romm_load(job);
         if (!ok && !job->error)
            job->error = "Could not download the RomM game.";
         break;
      case ROMM_CLEAR:
         ok = romm_clear(job);
         break;
   }

   if (ok && !retro_atomic_load_acquire_int(&job->cancel))
      retro_atomic_store_release_int(&job->progress, 100);
   retro_atomic_store_release_int(&job->done, 1);
}

static void romm_format_kib(int kib, char *out, size_t out_sz)
{
   if (kib >= 1024 * 1024)
      snprintf(out, out_sz, "%.1f GiB", (double)kib / (1024.0 * 1024.0));
   else if (kib >= 1024)
      snprintf(out, out_sz, "%.1f MiB", (double)kib / 1024.0);
   else
      snprintf(out, out_sz, "%d KiB", kib);
}

static void romm_task_handler(retro_task_t *task)
{
   romm_job_t *job = (romm_job_t*)task->state;
   int prog;
   int done_kib;
   int total_kib;

   if (!job)
   {
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
      return;
   }

   if (task_get_flags(task) & RETRO_TASK_FLG_CANCELLED)
      retro_atomic_store_release_int(&job->cancel, 1);

   prog      = retro_atomic_load_acquire_int(&job->progress);
   done_kib  = retro_atomic_load_acquire_int(&job->done_kib);
   total_kib = retro_atomic_load_acquire_int(&job->total_kib);

   if (job->action == ROMM_LOAD && total_kib > 0
         && !retro_atomic_load_acquire_int(&job->cancel))
   {
      retro_time_t now = cpu_features_get_time_usec();
      int finished     = retro_atomic_load_acquire_int(&job->done);
      if (finished || now - job->last_title >= ROMM_TITLE_INTERVAL)
      {
         char done_str[32];
         char total_str[32];
         char title[NAME_MAX_LENGTH + 96];
         const char *name = strrchr(job->uri, '/');
         name = name ? name + 1 : job->uri;
         romm_format_kib(done_kib, done_str, sizeof(done_str));
         romm_format_kib(total_kib, total_str, sizeof(total_str));
         if (finished && !job->error)
            snprintf(title, sizeof(title), "Downloaded %.200s (%s)",
                  name, total_str);
         else
            snprintf(title, sizeof(title), "Downloading %.200s (%s / %s)",
                  name, done_str, total_str);
         task_free_title(task);
         task_set_title(task, strdup(title));
         job->last_title = now;
      }
   }

   if (prog >= 0)
      task_set_progress(task, (int8_t)prog);

   if (retro_atomic_load_acquire_int(&job->done))
   {
      if (job->error && !retro_atomic_load_acquire_int(&job->cancel))
      {
         if (!(job->action == ROMM_REFRESH && job->startup))
            task_set_error(task, strdup(job->error));
         else
            RARCH_WARN("[RomM] Startup refresh skipped: %s\n", job->error);
      }
      else if (!retro_atomic_load_acquire_int(&job->cancel))
         task_set_progress(task, 100);
      task_set_flags(task, RETRO_TASK_FLG_FINISHED, true);
   }
}

static void romm_task_callback(retro_task_t *task,
      void *task_data, void *user_data, const char *error)
{
   romm_job_t *job = (romm_job_t*)task->state;
   struct menu_state *menu;

   (void)task_data;
   (void)user_data;

   if (!job)
      return;
   if (romm_active == job)
      romm_active = NULL;

   if (job->sources)
   {
      if (romm_sources)
         string_list_free(romm_sources);
      romm_sources = job->sources;
      job->sources = NULL;
   }

   menu = menu_state_get_ptr();

   if (error || retro_atomic_load_acquire_int(&job->cancel))
   {
      if (menu)
         menu->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
      return;
   }

   switch (job->action)
   {
      case ROMM_REFRESH:
         if (job->changed)
         {
            playlist_free_cached();
            if (menu && menu->driver_ctx && menu->driver_ctx->environ_cb)
               menu->driver_ctx->environ_cb(
                     MENU_ENVIRON_RESET_HORIZONTAL_LIST,
                     NULL, menu->userdata);
         }
         if (menu)
            menu->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         if (!job->startup && !job->error)
            romm_notify("RomM library refreshed.", false);
         break;

      case ROMM_CLEAR:
         if (menu)
            menu->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         romm_notify(job->kept_active
               ? "RomM cache cleared (active game kept)."
               : "RomM cache cleared.", false);
         break;

      case ROMM_LOAD:
         if (menu)
            menu->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH;
         if (job->file[0] && job->core[0])
         {
            content_ctx_info_t content_info;
            content_info.argc        = 0;
            content_info.argv        = NULL;
            content_info.args        = NULL;
            content_info.environ_get = NULL;

            if (!task_push_load_content_from_playlist_from_menu(
                     job->core, job->file,
                     job->label[0] ? job->label : NULL,
                     &content_info, NULL, NULL))
               romm_notify("Could not load the RomM game with that core.",
                     true);
         }
         break;
   }
}

static void romm_task_cleanup(retro_task_t *task)
{
   romm_job_t *job = (romm_job_t*)task->state;
   if (!job)
      return;
   if (romm_active == job)
      romm_active = NULL;
   retro_atomic_store_release_int(&job->cancel, 1);
   if (job->thread)
   {
      sthread_join(job->thread);
      job->thread = NULL;
   }
   free(job->xml);
   if (job->sources)
      string_list_free(job->sources);
   free(job);
   task->state = NULL;
}

static bool romm_start(romm_job_t *job, const char *title, bool quiet)
{
   retro_task_t *task;
   settings_t *settings = config_get_ptr();

   if (romm_active)
   {
      if (!quiet)
         romm_notify("A RomM task is already running.", false);
      free(job);
      return false;
   }

   if (!romm_configure(job, settings))
   {
      if (!quiet)
         romm_notify("Configure a WebDAV HTTPS RomM account in Cloud Sync settings.",
               true);
      free(job);
      return false;
   }

   strlcpy(romm_last_cache, job->cache, sizeof(romm_last_cache));
   retro_atomic_store_release_int(&job->progress, -1);

   task = task_init();
   if (!task)
   {
      free(job);
      return false;
   }

   job->thread = sthread_create(romm_worker, job);
   if (!job->thread)
   {
      free(task);
      free(job);
      return false;
   }

   task->state    = job;
   task->handler  = romm_task_handler;
   task->callback = romm_task_callback;
   task->cleanup  = romm_task_cleanup;
   task->title    = strdup(title);

   if (!task_queue_push(task))
   {
      retro_atomic_store_release_int(&job->cancel, 1);
      sthread_join(job->thread);
      task_free_title(task);
      free(task);
      free(job);
      return false;
   }

   romm_active = job;
   return true;
}

bool task_push_romm_refresh(bool startup)
{
   romm_job_t *job = (romm_job_t*)calloc(1, sizeof(*job));
   if (!job)
      return false;
   job->action  = ROMM_REFRESH;
   job->startup = startup;
   return romm_start(job, "Refreshing RomM library", startup);
}

bool task_push_romm_clear(void)
{
   romm_job_t *job = (romm_job_t*)calloc(1, sizeof(*job));
   if (!job)
      return false;
   job->action = ROMM_CLEAR;
   return romm_start(job, "Clearing RomM cache", false);
}

bool task_push_romm_load(const char *path, const char *core, const char *label)
{
   romm_job_t *job;
   const char *name;
   char title[NAME_MAX_LENGTH + 32];

   if (!path || !core || !*core)
      return false;
   job = (romm_job_t*)calloc(1, sizeof(*job));
   if (!job)
      return false;
   job->action = ROMM_LOAD;
   strlcpy(job->uri, path, sizeof(job->uri));
   strlcpy(job->core, core, sizeof(job->core));
   if (label && *label)
      strlcpy(job->label, label, sizeof(job->label));
   name = strrchr(path, '/');
   snprintf(title, sizeof(title), "Preparing %.200s", name ? name + 1 : path);
   return romm_start(job, title, false);
}

void romm_shutdown(void)
{
   if (romm_active)
      retro_atomic_store_release_int(&romm_active->cancel, 1);
   if (romm_sources)
   {
      string_list_free(romm_sources);
      romm_sources = NULL;
   }
   if (romm_last_cache[0])
      romm_trim_cache(romm_last_cache, NULL, NULL, (uint64_t)-1,
            true, true, NULL);
}
#endif
