/* A core that stress-tests the save item interface. Its content is a
 * scenario (see scenarios.smt): the items it registers, what each
 * callback answers, and a timeline of writes, re-registrations, parks
 * and kills. Segment stamps identify the images on disk.
 * save_matrix_test.c includes it with SAVE_MATRIX_HOST; the
 * Makefile also builds it as save_matrix_libretro.so or .dll. */
#if !defined(SAVE_MATRIX_HOST) && !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 199309L
#endif
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libretro.h>
#ifdef HAVE_THREADS
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>
#endif

#ifndef SAVE_MATRIX_HOST
#ifdef _WIN32
#include <windows.h>
#else
#include <signal.h>
#include <time.h>
#endif
#endif

#define SMC_ITEMS   8
#define SMC_SEGS    4
#define SMC_LEGACY  3
#define SMC_EVENTS  64
#define SMC_HDR     16
#define SMC_PATH    1024
#define SMC_PARK_FRAMES 600
#define SMC_LOG(args) do { if (smc_log_cb) smc_log_cb args; } while (0)

enum smc_cb
{
   SMC_CB_NONE = 0,
   SMC_CB_LOADED,
   SMC_CB_LEGACY_LOAD,
   SMC_CB_BLOB_SIZE,
   SMC_CB_BLOB_SAVE,
   SMC_CB_BLOB_LOAD,
   SMC_CB_GENERATION,
   SMC_CB_SNAPSHOT,
   SMC_CB_UNLOAD,
   SMC_CB_COUNT
};

enum smc_act
{
   SMC_ACT_WRITE = 0,
   SMC_ACT_THREAD_WRITE,
   SMC_ACT_HOLD_OPEN,
   SMC_ACT_REGISTER,
   SMC_ACT_INSPECT,
   SMC_ACT_INSPECT_BINDING,
   SMC_ACT_INSPECT_SLOT,
   SMC_ACT_KILL,
   SMC_ACT_PARK,
   SMC_ACT_PARK_TEMP,
   SMC_ACT_PARK_HELD,
   SMC_ACT_SHUTDOWN,
   SMC_ACT_HOST
};

/* Re-registration kinds; the scenario names them in this order. */
enum smc_rereg
{
   SMC_RE_SAME = 0,
   SMC_RE_ADD,
   SMC_RE_DROP,
   SMC_RE_MOVE,
   SMC_RE_TYPE,
   SMC_RE_GROW,
   SMC_RE_CUT,
   SMC_RE_SEGS,
   SMC_RE_REFUSED,
   SMC_RE_CONFLICT,
   SMC_RE_DUP,
   SMC_RE_BOUND,
   SMC_RE_PORT,
   SMC_RE_COUNT
};

/* A callback's answer: normal, or zero, fail, refuse, grow, over_max,
 * at its n-th call or from it on (streak). */
enum smc_mode
{
   SMC_MODE_OK = 0,
   SMC_MODE_ZERO,
   SMC_MODE_FAIL,
   SMC_MODE_STREAK,
   SMC_MODE_REFUSE,
   SMC_MODE_GROW,
   SMC_MODE_OVER_MAX,
   SMC_MODE_SHORT
};

struct smc_event
{
   unsigned frame;
   unsigned period;
   unsigned cb;
   unsigned cb_nth;
   unsigned cb_seen;
   unsigned act;
   unsigned arg;
   int item;
   union
   {
      char host[64];
      char move_path[SMC_PATH];
   } data;
   bool armed;
   bool done;
};

struct smc_item
{
   uint64_t flags;
   uint64_t counter;
   unsigned char *mem;
   const char *legacy_list[SMC_LEGACY + 1];
   size_t size;
   size_t len;
   size_t max_size;
   size_t seg_size[SMC_SEGS];
   unsigned num_segs;
   unsigned storage;
   unsigned root;
   unsigned timing;
   unsigned relation;
   unsigned role;
   unsigned port;
   unsigned content_index;
   unsigned legacy_memory;
   unsigned memory;
   unsigned blob_size_mode, blob_size_at;
   unsigned blob_save_mode, blob_save_at;
   unsigned blob_load_mode, blob_load_at;
   unsigned blob_sizes, blob_saves, blob_loads;
   unsigned legacy_refuse_below;
   unsigned snap_left;
   uint32_t idhash;
   uint32_t gen;
   uint32_t layout_revision;
   char id[24];
   char reg_id[36];
   char path[SMC_PATH];
   char disk_path[SMC_PATH];
   char legacy[SMC_LEGACY][32];
   bool enabled;
   bool equal_segs;
   bool flip;
};

#ifdef HAVE_THREADS
struct smc_thread_job
{
   struct smc_thread_job *next;
   unsigned char *image;
   size_t len;
   char path[SMC_PATH];
};
#endif

struct smc_state
{
   struct smc_item items[SMC_ITEMS];
   struct smc_event events[SMC_EVENTS];
   /* Keep the descriptors passed before the bound change intact. */
   struct retro_save_item reg[2][SMC_ITEMS + 1];
   struct retro_save_segment segs[2][SMC_ITEMS + 1][SMC_SEGS];
   struct retro_save_frontend_interface fi;
   const struct smc_event *park;
   struct smc_item *previous_item;
   int previous_index;
#ifdef HAVE_THREADS
   struct smc_thread_job *jobs;
   struct smc_thread_job *jobs_tail;
   sthread_t *thread;
   retro_eventcount_t wake_writer;
   retro_atomic_int_t writer_done;
   retro_atomic_int_t writer_stop;
   unsigned num_jobs;
#endif
   void *held;
   unsigned map[SMC_ITEMS + 1];
   unsigned held_left;
   unsigned park_left;
   unsigned next_event;
   unsigned num_items;
   unsigned num_events;
   unsigned num_reg;
   unsigned frame;
   unsigned frames;
   unsigned fps;
   unsigned gen_mode;
   unsigned snap_mode;
   unsigned snap_burst;
   unsigned blob_load_attempts;
   unsigned cb_calls[SMC_CB_COUNT];
   unsigned callback;
   uint32_t seed;
   uint32_t park_gen;
   char conflict_id[32];
   bool use_loaded;
   bool use_legacy;
   bool bound_registered;
   bool killed;
   bool shutdown;
   bool loaded_game;
   bool registering;
   bool unloading;
   bool unloaded;
};

static struct smc_state smc;
static struct smc_item smc_old_layout;
static uint32_t smc_pixels[16];
static retro_environment_t smc_environ;
static retro_video_refresh_t smc_video;
static retro_input_poll_t smc_poll;
static retro_log_printf_t smc_log_cb;

static const char *const smc_storage_names[] = { "core_file",
   "core_folder", "buffer", "blob", "in_content", "external",
   "not_persisted", NULL };
static const char *const smc_root_names[] = { "frontend", "save_dir",
   "system_dir", "content_dir", "content_file", "absolute", NULL };
static const char *const smc_timing_names[] = { "unknown", "through",
   "debounced", "periodic", "at_unload", "frontend", NULL };
static const char *const smc_relation_names[] = { "unknown",
   "not_in_state", "load_overwrites", "load_writes_file",
   "stored_ignored", NULL };
static const char *const smc_role_names[] = { "unknown", "progress",
   "settings", "mixed", "hiscore", "clock", "user_drive", "cache",
   NULL };
/* RETRO_SAVE_FLAG_* in bit order. */
static const char *const smc_flag_names[] = { "contains_content",
   "diff_of_content", "reload_needs_reset", "core_rewrites",
   "live_elsewhere", "host_clock", "sensitive", "raw_only",
   "hardware_shared", "exact", "unload_writes", "core_encodes", NULL };
static const char *const smc_gen_names[] = { "null", "monotonic",
   "constant", "wrap", "backwards", NULL };
static const char *const smc_snap_names[] = { "null", "always", "never",
   "burst", "flip", NULL };
static const char *const smc_cb_names[] = { "none", "loaded",
   "legacy_load", "blob_size", "blob_save", "blob_load",
   "get_generation", "can_snapshot", "unload", NULL };
static const char *const smc_rereg_names[] = { "same", "add", "drop",
   "move", "type", "grow", "cut", "segs", "refused", "conflict", "dup",
   "bound", "port", NULL };
static const char *const smc_mode_names[] = { "ok", "zero", "fail",
   "streak", "refuse", "grow", "over_max", "short", NULL };

static void smc_free(void);

#ifdef SAVE_MATRIX_HOST
/* save_matrix_test.c: the disk in memory and the kill point K. */
static bool smc_host_write(const char *path, const void *buf, size_t len);
static bool smc_host_read(const char *path, void **buf, size_t *len);
static bool smc_host_has_temp(const char *path);
static bool smc_host_writer_held(const char *path);
static bool smc_host_binding_kept(const char *path);
static bool smc_host_slot_matches(unsigned slot, const char *path);
static void smc_host_kill(void);
#endif

static uint32_t smc_hash_bytes(const unsigned char *bytes, size_t len)
{
   uint32_t h = 2166136261u;
   while (len--)
   {
      h ^= *bytes++;
      h *= 16777619u;
   }
   return h;
}

static uint32_t smc_hash(const char *s)
{
   return smc_hash_bytes((const unsigned char*)s, strlen(s));
}

static void smc_put32(unsigned char *p, uint32_t v)
{
   p[0] = (unsigned char)v;
   p[1] = (unsigned char)(v >> 8);
   p[2] = (unsigned char)(v >> 16);
   p[3] = (unsigned char)(v >> 24);
}

static uint32_t smc_get32(const unsigned char *p)
{
   return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
      | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* The body of segment @seg of image (@idhash, @gen). */
static void smc_pattern(unsigned char *p, size_t len, uint32_t idhash,
      unsigned seg, uint32_t gen)
{
   size_t i;
   uint32_t x = smc.seed ^ idhash ^ (gen * 2654435761u) ^ (seg << 24);
   for (i = 0; i < len; i++)
   {
      x    = x * 1103515245u + 12345u;
      p[i] = (unsigned char)(x >> 16);
   }
}

static bool smc_matches_pattern(const unsigned char *p, size_t len,
      uint32_t idhash, unsigned seg, uint32_t gen)
{
   size_t i;
   uint32_t x = smc.seed ^ idhash ^ (gen * 2654435761u) ^ (seg << 24);
   for (i = 0; i < len; i++)
   {
      x = x * 1103515245u + 12345u;
      if (p[i] != (unsigned char)(x >> 16))
         return false;
   }
   return true;
}

/* A header (magic, segment, version, id hash, generation, length) and
 * the pattern; a segment shorter than the header is pattern only. */
static void smc_stamp_seg(unsigned char *p, size_t len, uint32_t idhash,
      unsigned seg, uint32_t gen)
{
   if (len < SMC_HDR)
   {
      smc_pattern(p, len, idhash, seg, gen);
      return;
   }
   p[0] = 'S';
   p[1] = 'M';
   p[2] = (unsigned char)seg;
   p[3] = 1;
   smc_put32(p + 4, idhash);
   smc_put32(p + 8, gen);
   smc_put32(p + 12, (uint32_t)len);
   smc_pattern(p + SMC_HDR, len - SMC_HDR, idhash, seg, gen);
}

/* Whether @buf is a whole stamped image; its id hash and generation
 * are those of its first segment. */
static bool smc_decode(const unsigned char *buf, size_t len,
      uint32_t *idhash, uint32_t *gen)
{
   size_t off  = 0;
   unsigned s  = 0;
   uint32_t id = 0;
   uint32_t generation = 0;
   if (!buf || len < SMC_HDR)
      return false;
   while (off < len)
   {
      size_t n;
      if (     s >= SMC_SEGS || len - off < SMC_HDR
            || buf[off] != 'S' || buf[off + 1] != 'M'
            || buf[off + 2] != s || buf[off + 3] != 1)
         return false;
      n = smc_get32(buf + off + 12);
      if (n < SMC_HDR || n > len - off)
         return false;
      if (!s)
      {
         id         = smc_get32(buf + off + 4);
         generation = smc_get32(buf + off + 8);
      }
      else if (   smc_get32(buf + off + 4) != id
               || smc_get32(buf + off + 8) != generation)
         return false;
      if (!smc_matches_pattern(buf + off + SMC_HDR, n - SMC_HDR,
               id, s, generation))
         return false;
      off += n;
      s++;
   }
   *idhash = id;
   *gen    = generation;
   return true;
}

static void smc_stamp(struct smc_item *it)
{
   unsigned s;
   size_t off = 0;
   if (it->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
   {
      smc_stamp_seg(it->mem, it->len, it->idhash, 0, it->gen);
      return;
   }
   for (s = 0; s < it->num_segs; s++)
   {
      smc_stamp_seg(it->mem + off, it->seg_size[s], it->idhash, s,
            it->gen);
      off += it->seg_size[s];
   }
}

static int smc_name(const char *const *names, const char *s)
{
   int i;
   for (i = 0; names[i]; i++)
      if (!strcmp(names[i], s))
         return i;
   return -1;
}

/* A name from @names, or a number for values no name has. */
static unsigned smc_enum(const char *const *names, const char *s)
{
   int i = smc_name(names, s);
   return i >= 0 ? (unsigned)i : (unsigned)strtoul(s, NULL, 0);
}

/* "<mode>" or "<mode>@<n>". */
static void smc_mode(const char *s, unsigned *mode, unsigned *at)
{
   char name[16];
   const char *a = strchr(s, '@');
   size_t n      = a ? (size_t)(a - s) : strlen(s);
   if (n >= sizeof(name))
      n = sizeof(name) - 1;
   memcpy(name, s, n);
   name[n] = '\0';
   *mode   = smc_enum(smc_mode_names, name);
   *at     = a ? (unsigned)strtoul(a + 1, NULL, 0) : 1;
}

static bool smc_mode_hits(unsigned mode, unsigned at, unsigned call)
{
   if (mode == SMC_MODE_STREAK)
      return call >= at;
   return call == at;
}

static struct smc_item *smc_find(const char *id)
{
   unsigned i;
   for (i = 0; i < smc.num_items; i++)
      if (!strcmp(smc.items[i].id, id))
         return &smc.items[i];
   return NULL;
}

static int smc_index(const char *id)
{
   struct smc_item *it = smc_find(id);
   return it ? (int)(it - smc.items) : -1;
}

static void smc_flags(struct smc_item *it, const char *s)
{
   char name[32];
   it->flags = 0;
   while (*s)
   {
      size_t token = strcspn(s, ",");
      size_t n     = token;
      int bit;
      if (n >= sizeof(name))
         n = sizeof(name) - 1;
      memcpy(name, s, n);
      name[n] = '\0';
      if ((bit = smc_name(smc_flag_names, name)) >= 0)
         it->flags |= (uint64_t)1 << bit;
      else if (!strcmp(name, "transform"))
         it->flags |= RETRO_SAVE_FLAG_RAW_ONLY;
      else if (strcmp(name, "none"))
         it->flags |= (uint64_t)strtoul(name, NULL, 0);
      s += token;
      if (*s == ',')
         s++;
   }
}

/* "4096,4096" or a count of equal segments. */
static void smc_segs(struct smc_item *it, const char *s)
{
   unsigned n = 0;
   it->equal_segs = !strchr(s, ',');
   if (it->equal_segs)
   {
      unsigned k = (unsigned)strtoul(s, NULL, 0);
      if (k < 1)
         k = 1;
      if (k > SMC_SEGS)
         k = SMC_SEGS;
      it->num_segs = k;
      return;
   }
   while (*s && n < SMC_SEGS)
   {
      it->seg_size[n++] = (size_t)strtoul(s, NULL, 0);
      s += strcspn(s, ",");
      if (*s == ',')
         s++;
   }
   it->num_segs = n;
}

/* Equal segments where the scenario gave a count; the last one takes
 * the rest. */
static bool smc_layout(struct smc_item *it)
{
   unsigned s;
   size_t total = 0;
   if (!it->num_segs)
      it->num_segs = 1;
   if (it->equal_segs)
   {
      for (s = 0; s < it->num_segs; s++)
         it->seg_size[s] = it->size / it->num_segs;
      it->seg_size[it->num_segs - 1] += it->size % it->num_segs;
   }
   for (s = 0; s < it->num_segs; s++)
   {
      if (it->seg_size[s] > UINT32_MAX - total)
         return false;
      total += it->seg_size[s];
   }
   it->size = total;
   return true;
}

static bool smc_item_key(struct smc_item *it, const char *key,
      const char *v)
{
   if (!strcmp(key, "storage"))
      it->storage = smc_enum(smc_storage_names, v);
   else if (!strcmp(key, "size"))
      it->size = (size_t)strtoul(v, NULL, 0);
   else if (!strcmp(key, "segs"))
      smc_segs(it, v);
   else if (!strcmp(key, "max"))
      it->max_size = (size_t)strtoul(v, NULL, 0);
   else if (!strcmp(key, "flags"))
      smc_flags(it, v);
   else if (!strcmp(key, "timing"))
      it->timing = smc_enum(smc_timing_names, v);
   else if (!strcmp(key, "relation"))
      it->relation = smc_enum(smc_relation_names, v);
   else if (!strcmp(key, "role"))
      it->role = smc_enum(smc_role_names, v);
   else if (!strcmp(key, "root"))
      it->root = smc_enum(smc_root_names, v);
   else if (!strcmp(key, "path"))
      strncpy(it->path, v, sizeof(it->path) - 1);
   else if (!strcmp(key, "port"))
      it->port = (unsigned)strtoul(v, NULL, 0);
   else if (!strcmp(key, "index"))
      it->content_index = (unsigned)strtoul(v, NULL, 0);
   else if (!strcmp(key, "legacy_memory"))
      it->legacy_memory = !strcmp(v, "save_ram") ? RETRO_MEMORY_SAVE_RAM
          : !strcmp(v, "rtc") ? RETRO_MEMORY_RTC
          : !strcmp(v, "none") ? RETRO_SAVE_NO_LEGACY_MEMORY
          : (unsigned)strtoul(v, NULL, 0);
   else if (!strcmp(key, "memory"))
   {
      if (!strcmp(v, "save_ram"))
         it->memory = RETRO_MEMORY_SAVE_RAM;
      else if (!strcmp(v, "rtc"))
         it->memory = RETRO_MEMORY_RTC;
      else
         return false;
   }
   else if (!strcmp(key, "blob_size"))
      smc_mode(v, &it->blob_size_mode, &it->blob_size_at);
   else if (!strcmp(key, "blob_save"))
      smc_mode(v, &it->blob_save_mode, &it->blob_save_at);
   else if (!strcmp(key, "blob_load"))
      smc_mode(v, &it->blob_load_mode, &it->blob_load_at);
   else if (!strcmp(key, "off"))
      it->enabled = false;
   else
      return false;
   return true;
}

static unsigned smc_split(char *line, char **w, unsigned max)
{
   unsigned n = 0;
   char *p    = line;
   while (n < max)
   {
      while (*p == ' ' || *p == '\t' || *p == '\r')
         *p++ = '\0';
      if (!*p || *p == '#')
         break;
      w[n++] = p;
      while (*p && *p != ' ' && *p != '\t' && *p != '\r')
         p++;
   }
   *p = '\0';
   return n;
}

static bool smc_parse_item(char **w, unsigned n)
{
   unsigned i;
   struct smc_item *it;
   if (n < 2 || smc.num_items >= SMC_ITEMS)
      return false;
   it = &smc.items[smc.num_items++];
   memset(it, 0, sizeof(*it));
   strncpy(it->id, w[1], sizeof(it->id) - 1);
   it->idhash        = smc_hash(it->id);
   it->storage       = RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   it->timing        = RETRO_SAVE_WRITE_FRONTEND;
   it->relation      = RETRO_SAVE_STATE_NOT_IN_STATE;
   it->legacy_memory = RETRO_SAVE_NO_LEGACY_MEMORY;
   it->memory        = RETRO_SAVE_NO_LEGACY_MEMORY;
   it->size          = 64;
   it->num_segs      = 1;
   it->enabled       = true;
   it->equal_segs    = true;
   strncpy(it->path, it->id, sizeof(it->path) - 1);
   for (i = 2; i < n; i++)
   {
      char *eq = strchr(w[i], '=');
      if (!eq)
         return false;
      *eq = '\0';
      if (!smc_item_key(it, w[i], eq + 1))
         return false;
   }
   if (it->memory != RETRO_SAVE_NO_LEGACY_MEMORY
         && (it->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER
             || it->legacy_memory != RETRO_SAVE_NO_LEGACY_MEMORY))
      return false;
   if (!smc_layout(it))
      return false;
   it->len = it->size;
   return true;
}

/* at F|every P|at unload [in CB[@N]] ACTION ... */
static bool smc_parse_event(char **w, unsigned n)
{
   unsigned k = 2;
   struct smc_event *e;
   if (n < 3 || smc.num_events >= SMC_EVENTS)
      return false;
   e = &smc.events[smc.num_events++];
   memset(e, 0, sizeof(*e));
   e->item = -1;
   if (!strcmp(w[0], "every"))
      e->period = (unsigned)strtoul(w[1], NULL, 0);
   else if (!strcmp(w[1], "unload"))
   {
      e->cb    = SMC_CB_UNLOAD;
      e->armed = true;
   }
   else
      e->frame = (unsigned)strtoul(w[1], NULL, 0);
   if (!strcmp(w[k], "in") && k + 2 < n)
   {
      char *nth = strchr(w[k + 1], '@');
      if (nth)
         *nth = '\0';
      e->cb     = smc_enum(smc_cb_names, w[k + 1]);
      e->cb_nth = nth ? (unsigned)strtoul(nth + 1, NULL, 0) : 1;
      k        += 2;
   }
   if (!e->cb_nth)
      e->cb_nth = 1;
   /* "at 0 in legacy_load ...": armed before the load calls it. */
   if (e->cb && !e->period && !e->frame)
      e->armed = true;
   if (!strcmp(w[k], "write") && (k + 2 == n || k + 3 == n))
   {
      e->act  = SMC_ACT_WRITE;
      e->item = smc_index(w[k + 1]);
      if (k + 3 == n)
      {
         const char *token = w[k + 2];
         char *end;
         unsigned long size;
         if (*token != '+' && (*token < '0' || *token > '9'))
            return false;
         errno = 0;
         size = strtoul(token, &end, 10);
         if (errno == ERANGE || *end || size < SMC_HDR || size > UINT32_MAX)
            return false;
         e->arg = (unsigned)size;
      }
   }
   else if (!strcmp(w[k], "thread") && k + 2 < n
         && !strcmp(w[k + 1], "write"))
   {
      e->act  = SMC_ACT_THREAD_WRITE;
      e->item = smc_index(w[k + 2]);
   }
   else if (!strcmp(w[k], "hold") && k + 2 < n)
   {
      e->act  = SMC_ACT_HOLD_OPEN;
      e->item = smc_index(w[k + 1]);
      e->arg  = (unsigned)strtoul(w[k + 2], NULL, 0);
   }
   else if (!strcmp(w[k], "register") && k + 1 < n)
   {
      e->act  = SMC_ACT_REGISTER;
      e->arg  = smc_enum(smc_rereg_names, w[k + 1]);
      e->item = k + 2 < n ? smc_index(w[k + 2]) : -1;
      if (e->arg >= SMC_RE_COUNT)
         return false;
      if (k + 3 < n)
      {
         if (e->arg != SMC_RE_MOVE || k + 4 != n
               || strlen(w[k + 3]) >= sizeof(e->data.move_path))
            return false;
         strcpy(e->data.move_path, w[k + 3]);
      }
   }
   else if (!strcmp(w[k], "inspect") && k + 3 == n && !strcmp(w[k + 1], "slot"))
   {
      char *end;
      unsigned long slot = strtoul(w[k + 2], &end, 10);
      if (end == w[k + 2] || *end || slot > SMC_ITEMS)
         return false;
      e->act = SMC_ACT_INSPECT_SLOT;
      e->arg = (unsigned)slot;
   }
   else if (!strcmp(w[k], "inspect") && (k + 2 == n
          || (k + 3 == n && (!strcmp(w[k + 2], "held")
                           || !strcmp(w[k + 2], "binding")))))
   {
      e->act  = SMC_ACT_INSPECT;
      e->item = smc_index(w[k + 1]);
      e->arg  = k + 3 == n;
      if (e->arg && !strcmp(w[k + 2], "binding"))
         e->act = SMC_ACT_INSPECT_BINDING;
   }
   else if (!strcmp(w[k], "kill"))
      e->act = SMC_ACT_KILL;
   else if (!strcmp(w[k], "park") && k + 2 < n)
   {
      e->item = smc_index(w[k + 1]);
      if (!strcmp(w[k + 2], "temp"))
         e->act = SMC_ACT_PARK_TEMP;
      else if (!strcmp(w[k + 2], "held"))
         e->act = SMC_ACT_PARK_HELD;
      else
      {
         e->act = SMC_ACT_PARK;
         e->arg = (unsigned)strtoul(w[k + 2], NULL, 0);
      }
   }
   else if (!strcmp(w[k], "shutdown"))
      e->act = SMC_ACT_SHUTDOWN;
   else if (!strcmp(w[k], "host"))
   {
      unsigned i;
      e->act = SMC_ACT_HOST;
      for (i = k + 1; i < n; i++)
      {
         if (i > k + 1)
            strncat(e->data.host, " ",
                  sizeof(e->data.host) - strlen(e->data.host) - 1);
         strncat(e->data.host, w[i],
               sizeof(e->data.host) - strlen(e->data.host) - 1);
      }
   }
   else
      return false;
   if (!strcmp(w[0], "every") && !e->period)
      return false;
   if (     e->act != SMC_ACT_KILL && e->act != SMC_ACT_SHUTDOWN
          && e->act != SMC_ACT_HOST && e->item < 0
          && e->act != SMC_ACT_INSPECT_SLOT
          && !(e->act == SMC_ACT_REGISTER && e->arg == SMC_RE_SAME))
      return false;
   return true;
}

static bool smc_parse(const char *data, size_t size)
{
   char *text;
   char *line, *next;
   bool ok    = true;
   bool version = false;
   bool restart = false;
   if (!data || size == (size_t)-1 || memchr(data, '\0', size)
         || !(text = (char*)malloc(size + 1)))
      return false;
   memcpy(text, data, size);
   text[size] = '\0';
   smc.fps        = 60;
   smc.use_loaded = true;
   for (line = text; ok && line; line = next)
   {
      char *w[24];
      unsigned n;
      if ((next = strchr(line, '\n')))
         *next++ = '\0';
      if (!(n = smc_split(line, w, 24)))
         continue;
      if (!strcmp(w[0], "smc"))
      {
         ok = !version && n == 2 && !strcmp(w[1], "1");
         version = ok;
      }
      else if (!strcmp(w[0], "seed") && n > 1)
         smc.seed = (uint32_t)strtoul(w[1], NULL, 0);
      else if (!strcmp(w[0], "fps") && n > 1)
         smc.fps = (unsigned)strtoul(w[1], NULL, 0);
      else if (!strcmp(w[0], "frames") && n > 1)
         smc.frames = (unsigned)strtoul(w[1], NULL, 0);
      else if (!strcmp(w[0], "gen") && n > 1)
         smc.gen_mode = smc_enum(smc_gen_names, w[1]);
      else if (!strcmp(w[0], "snap") && n > 1)
      {
         char *b = strchr(w[1], ':');
         if (b)
            *b++ = '\0';
         smc.snap_mode  = smc_enum(smc_snap_names, w[1]);
         smc.snap_burst = b ? (unsigned)strtoul(b, NULL, 0) : 0;
      }
      else if (!strcmp(w[0], "loaded") && n > 1)
         smc.use_loaded = !!strtoul(w[1], NULL, 0);
      else if (n == 1 && !strcmp(w[0], "restart"))
      {
         ok = !restart && !smc.num_items;
         restart = true;
      }
      else if (!strcmp(w[0], "initial") || !strcmp(w[0], "restart"))
      {
         ok = n >= 3 && !strcmp(w[1], "item");
         if (ok && restart == !strcmp(w[0], "restart"))
            ok = smc_parse_item(w + 1, n - 1);
      }
      else if (!strcmp(w[0], "item"))
         ok = smc_parse_item(w, n);
      else if (!strcmp(w[0], "legacy") && n > 2)
      {
         unsigned i;
         struct smc_item *it = smc_find(w[1]);
         ok = it != NULL;
         for (i = 2; ok && i < n && i - 2 < SMC_LEGACY; i++)
         {
            strncpy(it->legacy[i - 2], w[i], sizeof(it->legacy[0]) - 1);
            it->legacy_list[i - 2] = it->legacy[i - 2];
         }
         smc.use_legacy = true;
      }
      else if (!strcmp(w[0], "refuse") && n > 2)
      {
         struct smc_item *it = smc_find(w[1]);
         if ((ok = it != NULL))
            it->legacy_refuse_below = (unsigned)strtoul(w[2], NULL, 0);
      }
      else if (!strcmp(w[0], "at") || !strcmp(w[0], "every"))
         ok = smc_parse_event(w, n);
      /* row, tags, autosave and expect lines are the host's. */
   }
   free(text);
   return ok && version && smc.num_items;
}

static struct smc_item *smc_by_reg(unsigned item)
{
   unsigned index;
   if (item >= smc.num_reg)
      return NULL;
   index = smc.map[item];
   if (smc.previous_item && index == (unsigned)smc.previous_index)
      return smc.previous_item;
   return &smc.items[index];
}

static void smc_fill_item(struct retro_save_item *r, struct smc_item *it,
      struct retro_save_segment *segs)
{
   unsigned s;
   size_t off = 0;
   r->flags          = it->flags;
   r->id             = it->reg_id[0] ? it->reg_id : it->id;
   r->label          = r->id;
   r->group          = NULL;
   r->scope_key      = NULL;
   r->game_key       = NULL;
   r->path           = it->root == RETRO_SAVE_ROOT_CONTENT_FILE
      ? NULL : it->path;
   r->legacy_paths   = it->legacy_list[0] ? it->legacy_list : NULL;
   r->include        = NULL;
   r->exclude        = NULL;
   r->format         = NULL;
   r->accepts        = NULL;
   r->base_hash      = NULL;
   r->segments       = NULL;
   r->max_size       = it->max_size;
   r->storage        = it->storage;
   r->scope          = RETRO_SAVE_SCOPE_UNKNOWN;
   r->content_index  = it->content_index;
   r->port           = it->port;
   r->root           = it->root;
   r->legacy_memory  = it->legacy_memory;
   r->format_version = 0;
   r->role           = it->role;
   r->state_relation = it->relation;
   r->write_timing   = it->timing;
   r->num_segments   = 0;
   if (it->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
      return;
   for (s = 0; s < it->num_segs; s++)
   {
      segs[s].data = it->seg_size[s] ? it->mem + off : NULL;
      segs[s].size = it->seg_size[s];
      off         += it->seg_size[s];
   }
   r->segments     = segs;
   r->num_segments = it->num_segs;
}

static uint64_t RETRO_CALLCONV smc_get_generation(unsigned item);
static bool RETRO_CALLCONV smc_can_snapshot(unsigned item);
static void RETRO_CALLCONV smc_loaded(unsigned item);
static void RETRO_CALLCONV smc_loaded_after_bound(unsigned item);
static void RETRO_CALLCONV smc_loaded_after_grow(unsigned item);
static bool RETRO_CALLCONV smc_legacy_load(unsigned item, unsigned index,
      const char *format, const void *buf, size_t len);
static size_t RETRO_CALLCONV smc_blob_size(unsigned item);
static bool RETRO_CALLCONV smc_blob_save(unsigned item, void *buf,
      size_t len);
static bool RETRO_CALLCONV smc_blob_load(unsigned item, const void *buf,
      size_t len);
static bool smc_load_blob(struct smc_item *it, const void *buf, size_t len);

static void smc_resolve_paths(void)
{
   unsigned i;
   for (i = 0; i < smc.num_items; i++)
      smc.items[i].disk_path[0] = '\0';
   for (i = 0; i < smc.num_reg; i++)
   {
      struct smc_item *it = smc_by_reg(i);
      if (smc.fi.get_path
            && smc.fi.get_path(i, it->disk_path, sizeof(it->disk_path))
                  >= sizeof(it->disk_path))
         it->disk_path[0] = '\0';
      if (it->disk_path[0])
         SMC_LOG((RETRO_LOG_INFO, "[smc] path %s %s\n", it->id, it->disk_path));
   }
}

static bool smc_registration_guarded(void)
{
   return smc.registering || smc.unloading
      || smc.callback == SMC_CB_BLOB_SIZE || smc.callback == SMC_CB_BLOB_SAVE
      || smc.callback == SMC_CB_GENERATION || smc.callback == SMC_CB_SNAPSHOT;
}

/* Registers the enabled items, laid out for @kind on @target. */
static bool smc_register(unsigned kind, int target)
{
   struct retro_save_interface iface;
   unsigned bound = kind == SMC_RE_BOUND || smc.bound_registered;
   struct retro_save_item *r = smc.reg[bound];
   unsigned map[SMC_ITEMS + 1];
   unsigned i, n = 0;
   bool guarded  = smc_registration_guarded();
   bool legacy_grow = kind == SMC_RE_GROW && smc.callback == SMC_CB_LEGACY_LOAD;
   bool ok;
   for (i = 0; !guarded && i < smc.num_items; i++)
   {
      if (!smc.items[i].enabled
            || smc.items[i].memory != RETRO_SAVE_NO_LEGACY_MEMORY)
         continue;
      smc_fill_item(&r[n], &smc.items[i], smc.segs[bound][n]);
      map[n++] = i;
   }
   if (target >= 0 && n < SMC_ITEMS + 1
         && (kind == SMC_RE_CONFLICT || kind == SMC_RE_DUP))
   {
      i = 0;
      while (i < n && map[i] != (unsigned)target)
         i++;
      if (i < n)
      {
         r[n] = r[i];
         if (kind == SMC_RE_CONFLICT)
         {
            sprintf(smc.conflict_id, "%.20s_x", r[i].id);
            r[n].id = smc.conflict_id;
            r[n].label = smc.conflict_id;
         }
         map[n++] = (unsigned)target;
      }
   }
   iface.interface_version = RETRO_SAVE_INTERFACE_VERSION;
   iface.num_items         = n;
   iface.item_size         = kind == SMC_RE_REFUSED
      ? 0 : sizeof(struct retro_save_item);
   iface.items             = r;
   iface.request           = NULL;
   iface.get_result        = NULL;
   iface.get_generation    = smc.gen_mode ? smc_get_generation : NULL;
   iface.can_snapshot      = smc.snap_mode ? smc_can_snapshot : NULL;
   iface.loaded            = !smc.use_loaded ? NULL
      : legacy_grow ? smc_loaded_after_grow
      : bound ? smc_loaded_after_bound : smc_loaded;
   iface.legacy_load       = smc.use_legacy
      && (smc.fi.features & RETRO_SAVE_FEATURE_LEGACY_LOAD)
      ? smc_legacy_load : NULL;
   iface.redirect          = NULL;
   iface.blob_size         = smc_blob_size;
   iface.blob_save         = smc_blob_save;
   iface.blob_load         = smc_blob_load;
   iface.entries           = NULL;
   iface.frontend_event    = NULL;
   if (!guarded)
      smc.registering = true;
   ok = smc_environ(RETRO_ENVIRONMENT_SET_SAVE_INTERFACE, &iface);
   if (!guarded)
   {
      smc.registering   = false;
      smc.previous_item = NULL;
      smc.num_reg       = ok ? n : 0;
      if (ok)
      {
         smc.bound_registered = bound;
         memcpy(smc.map, map, n * sizeof(map[0]));
      }
   }
   SMC_LOG((RETRO_LOG_INFO, "[smc] register %s %s -> %s\n",
         smc_rereg_names[kind], target >= 0 ? smc.items[target].id : "-",
         ok ? "ok" : "refused"));
   if (smc.fi.get_issues)
   {
      const struct retro_save_issue *issues = NULL;
      unsigned k, num = smc.fi.get_issues(&issues);
      for (k = 0; issues && k < num; k++)
         SMC_LOG((RETRO_LOG_INFO, "[smc] issue item %u field %u verdict %u\n",
               issues[k].item, issues[k].field, issues[k].verdict));
   }
   if (!guarded)
      smc_resolve_paths();
   return ok;
}

static bool smc_relayout(struct smc_item *it)
{
   size_t cap = it->size > it->len ? it->size : it->len;
   unsigned char *mem = (unsigned char*)malloc(cap ? cap : 1);
   if (!mem)
      return false;
   it->mem = mem;
   it->len = it->storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER
      ? it->size : it->len;
   it->layout_revision++;
   it->gen++;
   it->counter++;
   smc_stamp(it);
   return true;
}

static void smc_write_core_file(const char *path, const void *buf, size_t len);

#ifdef HAVE_THREADS
static bool smc_image_queued(const unsigned char *image)
{
   const struct smc_thread_job *job;
   for (job = smc.jobs; job; job = job->next)
      if (job->image == image)
         return true;
   return false;
}

static bool smc_path_queued(const char *path)
{
   const struct smc_thread_job *job;
   for (job = smc.jobs; job; job = job->next)
#ifdef _WIN32
      if (!_stricmp(job->path, path))
#else
      if (!strcmp(job->path, path))
#endif
         return true;
   return false;
}

static bool smc_queue_write(struct smc_item *it);
#endif

static bool smc_advance_image(struct smc_item *it, size_t len)
{
   bool borrowed = false;
#ifdef HAVE_THREADS
   borrowed = smc_image_queued(it->mem);
#endif
   if (!len)
      len = it->len;
   if (borrowed || len != it->len)
   {
      unsigned char *mem = (unsigned char*)malloc(len ? len : 1);
      if (!mem)
         return false;
      if (!borrowed)
         free(it->mem);
      it->mem = mem;
      it->len = len;
   }
   it->gen++;
   it->counter++;
   it->snap_left = smc.snap_burst;
   smc_stamp(it);
   return true;
}

static void smc_write(struct smc_item *it, size_t len)
{
   if (     (len && (it->storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
                  || (it->max_size && len > it->max_size)))
         || !smc_advance_image(it, len))
      return;
   SMC_LOG((RETRO_LOG_INFO, "[smc] write %s gen %u frame %u\n",
         it->id, (unsigned)it->gen, smc.frame));
   if (     it->storage == RETRO_SAVE_STORAGE_CORE_FILE
         && it->timing != RETRO_SAVE_WRITE_AT_UNLOAD)
   {
#ifdef HAVE_THREADS
      if (smc_path_queued(it->disk_path))
      {
         smc_queue_write(it);
         return;
      }
#endif
      smc_write_core_file(it->disk_path, it->mem, it->len);
   }
}

static void smc_rereg(unsigned kind, int target, const char *path)
{
   struct smc_item *it = target >= 0 ? &smc.items[target] : NULL;
   bool relayout = false;
   if (smc_registration_guarded())
   {
      smc_register(kind, target);
      return;
   }
   if (it)
   {
      if (kind == SMC_RE_TYPE || kind == SMC_RE_GROW || kind == SMC_RE_CUT
            || kind == SMC_RE_SEGS)
         smc_old_layout = *it;
      switch (kind)
      {
         case SMC_RE_ADD:
            it->enabled = true;
            break;
         case SMC_RE_DROP:
            if (it->enabled)
               it->layout_revision++;
            it->enabled = false;
            break;
         case SMC_RE_MOVE:
             /* A move without a destination only changes the port. */
             if (!path[0])
                it->port++;
             else if (strcmp(it->path, path))
             {
                strcpy(it->path, path);
                it->layout_revision++;
             }
             break;
         case SMC_RE_PORT:
         {
            char base[sizeof(it->id)];
            strcpy(base, it->id);
            it->port++;
            sprintf(it->reg_id, "%.20s_p%u", base, it->port);
            break;
         }
         case SMC_RE_TYPE:
            it->storage = it->storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB
               ? RETRO_SAVE_STORAGE_FRONTEND_BUFFER
               : RETRO_SAVE_STORAGE_FRONTEND_BLOB;
            it->num_segs    = 1;
            it->seg_size[0] = it->size;
            it->len         = it->size;
            relayout        = true;
            break;
         case SMC_RE_GROW:
         case SMC_RE_CUT:
            if (kind == SMC_RE_GROW && it->size > UINT32_MAX / 2)
               return;
            it->size = kind == SMC_RE_GROW ? it->size * 2
               : it->size > 1 ? it->size / 2 : 1;
            it->equal_segs = true;
            smc_layout(it);
            it->len = it->size;
            relayout = true;
            break;
         case SMC_RE_BOUND:
            if (it->storage != RETRO_SAVE_STORAGE_FRONTEND_BLOB
                  || !it->max_size || it->max_size > UINT32_MAX / 2)
               return;
            it->max_size *= 2;
            break;
         case SMC_RE_SEGS:
            it->num_segs    = it->num_segs == 1 && it->size > 1 ? 2 : 1;
            it->equal_segs  = true;
            smc_layout(it);
            relayout = true;
            break;
         default:
            break;
      }
   }
   if (relayout)
   {
      if (!smc_relayout(it))
      {
         *it = smc_old_layout;
         return;
      }
      /* SET may snapshot the old blob by its old index before returning. */
      smc.previous_item  = &smc_old_layout;
      smc.previous_index = target;
   }
   smc_register(kind, target);
   if (relayout)
   {
#ifdef HAVE_THREADS
      if (smc_image_queued(smc_old_layout.mem))
         return;
#endif
      free(smc_old_layout.mem);
   }
}

static void smc_kill(void);
static void smc_thread_write(struct smc_item *it);
static void smc_hold_open(struct smc_item *it, unsigned frames);
static bool smc_writer_held(const char *path);

static void smc_shutdown(void)
{
   if (smc.shutdown || smc.killed)
      return;
   smc.shutdown = true;
   SMC_LOG((RETRO_LOG_INFO, "[smc] shutdown frame %u\n", smc.frame));
   smc_environ(RETRO_ENVIRONMENT_SHUTDOWN, NULL);
}

static const char *smc_basename(const char *path)
{
   const char *name = path + strlen(path);
   while (name > path && name[-1] != '/' && name[-1] != '\\')
      name--;
   return name;
}

static void smc_inspect_slot(unsigned slot)
{
   char path[SMC_PATH];
   const char *binding = "unavailable";
   if (smc.fi.get_path)
   {
      size_t len = smc.fi.get_path(slot, path, sizeof(path));
      if (!len)
         path[0] = '\0';
      if (len < sizeof(path))
      {
         binding = len ? smc_basename(path) : "none";
#ifdef SAVE_MATRIX_HOST
         if (!smc_host_slot_matches(slot, path))
            binding = "file state mismatch";
#endif
      }
   }
   SMC_LOG((RETRO_LOG_INFO, "[smc] slot %u frame %u binding %s\n",
         slot, smc.frame, binding));
}

static void smc_act(const struct smc_event *e)
{
   struct smc_item *it = e->item >= 0 ? &smc.items[e->item] : NULL;
   switch (e->act)
   {
      case SMC_ACT_WRITE:
         smc_write(it, e->arg);
         break;
      case SMC_ACT_THREAD_WRITE:
         smc_thread_write(it);
         break;
      case SMC_ACT_HOLD_OPEN:
         smc_hold_open(it, e->arg);
         break;
      case SMC_ACT_REGISTER:
         smc_rereg(e->arg, e->item, e->data.move_path);
         break;
      case SMC_ACT_INSPECT:
         if (e->arg)
            SMC_LOG((RETRO_LOG_INFO, "[smc] inspect %s frame %u writer %s\n",
                  it->id, smc.frame,
                  it->disk_path[0] && smc_writer_held(it->disk_path)
                  ? "held" : "not held"));
         else
            SMC_LOG((RETRO_LOG_INFO,
                  "[smc] inspect %s frame %u %lu %08lx blob loads %u\n",
                  it->id, smc.frame, (unsigned long)it->len,
                  (unsigned long)smc_hash_bytes(it->mem, it->len),
                   smc.blob_load_attempts));
         break;
      case SMC_ACT_INSPECT_BINDING:
      {
         bool bound = smc.num_reg == 1 && smc_by_reg(0) == it
            && *it->disk_path && smc.fi.get_path && !smc.fi.get_path(1, NULL, 0);
         const char *name = smc_basename(it->disk_path);
#ifdef SAVE_MATRIX_HOST
         bound = bound && smc_host_binding_kept(it->disk_path);
#endif
         if (bound && *name)
            SMC_LOG((RETRO_LOG_INFO, "[smc] inspect %s frame %u sole binding %s\n",
                  it->id, smc.frame, name));
         else
            SMC_LOG((RETRO_LOG_INFO, "[smc] inspect %s frame %u not sole binding\n",
                  it->id, smc.frame));
         break;
      }
      case SMC_ACT_INSPECT_SLOT:
         smc_inspect_slot(e->arg);
         break;
      case SMC_ACT_KILL:
         smc_kill();
         break;
      case SMC_ACT_PARK:
      case SMC_ACT_PARK_TEMP:
      case SMC_ACT_PARK_HELD:
         smc.park      = e;
         smc.park_gen  = e->arg ? e->arg : it->gen;
         smc.park_left = SMC_PARK_FRAMES;
      if (e->act == SMC_ACT_PARK)
         SMC_LOG((RETRO_LOG_INFO, "[smc] park %s gen %u pending\n",
                   it->id, (unsigned)smc.park_gen));
      else
          SMC_LOG((RETRO_LOG_INFO, "[smc] park %s %s pending\n", it->id,
                e->act == SMC_ACT_PARK_HELD ? "held" : "temp"));
         break;
      case SMC_ACT_SHUTDOWN:
         smc_shutdown();
         break;
      default:
         break;
   }
}

/* The events armed for @cb whose call this is. */
static void smc_callback(unsigned cb)
{
   unsigned i;
   unsigned previous = smc.callback;
   smc.callback = cb;
   smc.cb_calls[cb]++;
   for (i = 0; i < smc.num_events && !smc.killed; i++)
   {
      struct smc_event *e = &smc.events[i];
      if (e->cb != cb || !e->armed || e->done)
         continue;
      if (++e->cb_seen < e->cb_nth)
         continue;
      e->done = true;
      smc_act(e);
   }
   smc.callback = previous;
}

static uint64_t RETRO_CALLCONV smc_get_generation(unsigned item)
{
   struct smc_item *it = smc_by_reg(item);
   smc_callback(SMC_CB_GENERATION);
   if (!it)
      return 0;
   switch (smc.gen_mode)
   {
      case 2:
         return 7;
      case 3:
         return (uint64_t)0 - 2 + it->counter;
      case 4:
         return 1000000 - it->counter;
      default:
         break;
   }
   return it->counter;
}

static bool RETRO_CALLCONV smc_can_snapshot(unsigned item)
{
   struct smc_item *it = smc_by_reg(item);
   smc_callback(SMC_CB_SNAPSHOT);
   if (!it)
      return true;
   if (smc.unloaded && (it->flags & RETRO_SAVE_FLAG_UNLOAD_WRITES))
      return true;
   switch (smc.snap_mode)
   {
      case 2:
         return false;
      case 3:
         if (it->snap_left)
         {
            it->snap_left--;
            return false;
         }
         return true;
      case 4:
         it->flip = !it->flip;
         return it->flip;
      default:
         break;
   }
   return true;
}

static void smc_log_loaded(const struct smc_item *it)
{
   SMC_LOG((RETRO_LOG_INFO, "[smc] loaded %s gen %u\n", it->id, (unsigned)it->gen));
   SMC_LOG((RETRO_LOG_INFO, "[smc] loaded bytes %s %lu %08lx\n",
         it->id, (unsigned long)it->len,
         (unsigned long)smc_hash_bytes(it->mem, it->len)));
}

static void smc_tell_loaded(unsigned item, const char *suffix)
{
   uint32_t idhash, gen;
   struct smc_item *it;
   SMC_LOG((RETRO_LOG_INFO, "[smc] callback loaded item %u%s\n",
         item, suffix));
   it = smc_by_reg(item);
   if (it && it->storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
   {
      if (smc_decode(it->mem, it->len, &idhash, &gen)
            && idhash == it->idhash)
      {
         it->gen = gen;
         smc_log_loaded(it);
      }
      else
      {
         SMC_LOG((RETRO_LOG_INFO, "[smc] loaded %s none\n", it->id));
         SMC_LOG((RETRO_LOG_INFO, "[smc] loaded bytes %s %lu %08lx\n",
               it->id, (unsigned long)it->len,
               (unsigned long)smc_hash_bytes(it->mem, it->len)));
      }
   }
   smc_callback(SMC_CB_LOADED);
}

static void RETRO_CALLCONV smc_loaded(unsigned item)
{
   smc_tell_loaded(item, "");
}

static void RETRO_CALLCONV smc_loaded_after_bound(unsigned item)
{
   smc_tell_loaded(item, " after bound");
}

static void RETRO_CALLCONV smc_loaded_after_grow(unsigned item)
{
   smc_tell_loaded(item, " after grow");
}

static bool smc_blob_layout_current(const struct smc_item *it,
      uint32_t layout_revision)
{
   if (     it != &smc_old_layout && smc.num_reg && it->enabled
         && it->storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB
         && it->layout_revision == layout_revision)
      return true;
   SMC_LOG((RETRO_LOG_INFO, "[smc] blob load %s refused: layout changed\n",
         it->id));
   return false;
}

#ifndef SAVE_MATRIX_HOST
static void smc_release_gate(const char *release, const char *phase);
#endif

static bool RETRO_CALLCONV smc_legacy_load(unsigned item, unsigned index,
      const char *format, const void *buf, size_t len)
{
   struct smc_item *it;
   size_t original_size;
   uint32_t layout_revision;
   bool was_blob;
   (void)format;
   SMC_LOG((RETRO_LOG_INFO, "[smc] callback legacy_load item %u index %u\n",
         item, index));
   it              = smc_by_reg(item);
   original_size   = it ? it->size : 0;
   layout_revision = it ? it->layout_revision : 0;
   was_blob        = it && it->storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB;
   smc_callback(SMC_CB_LEGACY_LOAD);
   if (smc.killed || !it)
      return false;
#ifndef SAVE_MATRIX_HOST
   {
      const char *witness = getenv("SAVE_MATRIX_CALLBACK_WITNESS");
      if (witness && !strcmp(witness, "legacy_load"))
      {
         SMC_LOG((RETRO_LOG_INFO,
               "[smc] legacy_load payload %s index %u %lu %08lx into %08lx\n",
               it->id, index, (unsigned long)len,
               (unsigned long)smc_hash_bytes((const unsigned char*)buf, len),
               (unsigned long)smc_hash_bytes(it->mem, it->len)));
         smc_release_gate(getenv("SAVE_MATRIX_CALLBACK_RELEASE"), "legacy_load");
      }
   }
#endif
   if (index != RETRO_SAVE_LEGACY_NONE && index < it->legacy_refuse_below)
   {
      SMC_LOG((RETRO_LOG_INFO, "[smc] legacy %s index %u refused\n",
            it->id, index));
      return false;
   }
   SMC_LOG((RETRO_LOG_INFO, "[smc] legacy %s index %u len %lu\n",
         it->id, index, (unsigned long)len));
   if (was_blob || it->storage == RETRO_SAVE_STORAGE_FRONTEND_BLOB)
      return smc_blob_layout_current(it, layout_revision)
         && smc_load_blob(it, buf, len);
   if (it->storage != RETRO_SAVE_STORAGE_FRONTEND_BUFFER)
      return false;
   if (smc.num_reg && it->enabled && it->size > original_size)
   {
      uint32_t idhash, gen;
      if (!smc_decode(buf, len, &idhash, &gen) || idhash != it->idhash)
         return false;
      /* Decode the old image and encode it directly in the new segments. */
      it->gen = gen;
      smc_stamp(it);
      SMC_LOG((RETRO_LOG_INFO, "[smc] legacy converted %s %lu %08lx -> %lu %08lx\n",
            it->id, (unsigned long)len, (unsigned long)smc_hash_bytes(buf, len),
            (unsigned long)it->len,
            (unsigned long)smc_hash_bytes(it->mem, it->len)));
      return true;
   }
   memcpy(it->mem, buf, len < it->len ? len : it->len);
   return true;
}

static size_t RETRO_CALLCONV smc_blob_size(unsigned item)
{
   struct smc_item *it = smc_by_reg(item);
   if (!it)
      return 0;
   it->blob_sizes++;
   smc_callback(SMC_CB_BLOB_SIZE);
   if (smc.killed)
      return 0;
   if (smc_mode_hits(it->blob_size_mode, it->blob_size_at, it->blob_sizes))
      switch (it->blob_size_mode)
      {
         case SMC_MODE_ZERO:
         case SMC_MODE_FAIL:
         case SMC_MODE_STREAK:
            SMC_LOG((RETRO_LOG_INFO,
                  "[smc] blob_size %s returned zero on call %u for gen %u frame %u\n",
                  it->id, it->blob_sizes, (unsigned)it->gen, smc.frame));
             return 0;
         case SMC_MODE_GROW:
            return it->len + SMC_HDR;
         case SMC_MODE_OVER_MAX:
            return it->max_size + 1;
         default:
            break;
      }
   return it->len;
}

static bool RETRO_CALLCONV smc_blob_save(unsigned item, void *buf,
      size_t len)
{
   struct smc_item *it = smc_by_reg(item);
   if (!it)
      return false;
   it->blob_saves++;
   smc_callback(SMC_CB_BLOB_SAVE);
   if (smc.killed)
      return false;
   if (smc_mode_hits(it->blob_save_mode, it->blob_save_at, it->blob_saves)
         && it->blob_save_mode != SMC_MODE_OK)
   {
      if (it->blob_save_mode == SMC_MODE_SHORT)
         memcpy(buf, it->mem, len / 2 < it->len ? len / 2 : it->len);
      SMC_LOG((RETRO_LOG_INFO,
            "[smc] blob_save %s returned false on call %u for gen %u frame %u\n",
            it->id, it->blob_saves, (unsigned)it->gen, smc.frame));
      return false;
   }
   if (len <= it->len)
      memcpy(buf, it->mem, len);
   else
   {
      memcpy(buf, it->mem, it->len);
      memset((unsigned char*)buf + it->len, 0, len - it->len);
   }
#ifndef SAVE_MATRIX_HOST
   {
      const char *witness = getenv("SAVE_MATRIX_CALLBACK_WITNESS");
      if (smc.frame && witness && !strcmp(witness, "blob_save"))
      {
         SMC_LOG((RETRO_LOG_INFO, "[smc] blob_save captured %s %lu %08lx\n",
               it->id, (unsigned long)len,
               (unsigned long)smc_hash_bytes((const unsigned char*)buf, len)));
         smc_release_gate(getenv("SAVE_MATRIX_CALLBACK_RELEASE"), "blob_save");
      }
   }
#endif
   if (smc.registering && len == it->len)
      SMC_LOG((RETRO_LOG_INFO, "[smc] SET captured %s gen %u frame %u\n",
            it->id, (unsigned)it->gen, smc.frame));
   return true;
}

static bool smc_load_blob(struct smc_item *it, const void *buf, size_t len)
{
   uint32_t idhash, gen, layout_revision;
   if (!it)
      return false;
   layout_revision = it->layout_revision;
   it->blob_loads++;
   smc_callback(SMC_CB_BLOB_LOAD);
   if (smc.killed || !smc_blob_layout_current(it, layout_revision))
      return false;
   if (     smc_mode_hits(it->blob_load_mode, it->blob_load_at,
               it->blob_loads)
         && it->blob_load_mode != SMC_MODE_OK)
   {
      SMC_LOG((RETRO_LOG_INFO,
            "[smc] blob_load %s returned false on call %u\n",
            it->id, it->blob_loads));
      return false;
   }
   if (len > it->len)
   {
      unsigned char *mem;
      if (len > UINT32_MAX || !(mem = (unsigned char*)malloc(len)))
         return false;
      free(it->mem);
      it->mem = mem;
   }
   memcpy(it->mem, buf, len);
   it->len = len;
   if (     smc_decode(it->mem, it->len, &idhash, &gen)
         && idhash == it->idhash)
   {
      it->gen = gen;
       smc_log_loaded(it);
   }
   else
   {
      SMC_LOG((RETRO_LOG_INFO, "[smc] loaded %s none\n", it->id));
      SMC_LOG((RETRO_LOG_INFO, "[smc] loaded bytes %s %lu %08lx\n",
            it->id, (unsigned long)it->len,
            (unsigned long)smc_hash_bytes(it->mem, it->len)));
   }
   return true;
}

static bool RETRO_CALLCONV smc_blob_load(unsigned item, const void *buf,
      size_t len)
{
   SMC_LOG((RETRO_LOG_INFO, "[smc] callback blob_load item %u len %lu\n",
         item, (unsigned long)len));
   smc.blob_load_attempts++;
   return smc_load_blob(smc_by_reg(item), buf, len);
}

/* ---- Platform: the host's disk in memory, or the real one ---- */

#ifdef SAVE_MATRIX_HOST
static void smc_write_core_file(const char *path, const void *buf, size_t len)
{
   if (*path)
      smc_host_write(path, buf, len);
}

static bool smc_read_file(const char *path, void **buf, size_t *len)
{
   return smc_host_read(path, buf, len);
}

static bool smc_has_temp(const char *path)
{
   return smc_host_has_temp(path);
}

/* The stub disk cannot keep a file from being renamed. */
static void smc_hold_open(struct smc_item *it, unsigned frames)
{
   (void)it;
   (void)frames;
}

static void smc_hold_close(void)
{
}
#else
static void smc_write_core_file(const char *path, const void *buf, size_t len)
{
   FILE *f;
   if (!*path || !(f = fopen(path, "wb")))
      return;
   fwrite(buf, 1, len, f);
   fclose(f);
}

static bool smc_read_file(const char *path, void **buf, size_t *len)
{
   long n;
   void *bytes = NULL;
   FILE *f = fopen(path, "rb");
   if (!f)
      return false;
   if (     fseek(f, 0, SEEK_END) != 0
         || (n = ftell(f)) < 0
         || fseek(f, 0, SEEK_SET) != 0
         || !(bytes = malloc(n ? (size_t)n : 1))
         || fread(bytes, 1, (size_t)n, f) != (size_t)n)
   {
      fclose(f);
      free(bytes);
      return false;
   }
   fclose(f);
   *buf = bytes;
   *len = (size_t)n;
   return true;
}

static bool smc_has_temp(const char *path)
{
   char tmp[SMC_PATH + 16];
   FILE *f;
   sprintf(tmp, "%.*s.tmp", SMC_PATH - 1, path);
   if ((f = fopen(tmp, "rb")))
   {
      fclose(f);
      return true;
   }
   sprintf(tmp, "%.*s.auto.tmp", SMC_PATH - 1, path);
   if ((f = fopen(tmp, "rb")))
   {
      fclose(f);
      return true;
   }
   return false;
}

static void smc_hold_close(void);

/* Held open without FILE_SHARE_DELETE, a rename onto the save fails on
 * Windows; elsewhere this only keeps the file open. */
static void smc_hold_open(struct smc_item *it, unsigned frames)
{
   smc_hold_close();
   if (!frames)
      return;
#ifdef _WIN32
   {
      HANDLE h = CreateFileA(it->disk_path, GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, NULL);
      smc.held = h == INVALID_HANDLE_VALUE ? NULL : (void*)h;
   }
#else
   smc.held = fopen(it->disk_path, "rb");
#endif
   smc.held_left = frames;
   SMC_LOG((RETRO_LOG_INFO, "[smc] hold %s %s\n",
         it->id, smc.held ? "open" : "missing"));
}

static void smc_hold_close(void)
{
   if (!smc.held)
      return;
#ifdef _WIN32
   CloseHandle((HANDLE)smc.held);
#else
   fclose((FILE*)smc.held);
#endif
   smc.held = NULL;
}
#endif

static void smc_kill(void)
{
   SMC_LOG((RETRO_LOG_INFO, "[smc] kill frame %u\n", smc.frame));
   smc.killed = true;
#ifdef SAVE_MATRIX_HOST
   smc_host_kill();
#else
   fflush(NULL);
#ifdef _WIN32
   TerminateProcess(GetCurrentProcess(), 9);
#else
   raise(SIGKILL);
#endif
#endif
}

static bool smc_segments_match_length(const size_t *sizes, unsigned count,
      size_t len)
{
   unsigned i;
   if (count > SMC_SEGS)
      return false;
   for (i = 0; i < count; i++)
   {
      if (sizes[i] > len)
         return false;
      len -= sizes[i];
   }
   return len == 0;
}

static bool smc_park_matches(const struct smc_item *it,
      const unsigned char *buf, size_t len)
{
   const bool segmented = it->storage == RETRO_SAVE_STORAGE_FRONTEND_BUFFER;
   const size_t *sizes  = segmented ? it->seg_size : &it->len;
   const unsigned count = segmented ? it->num_segs : 1;
   uint32_t gen         = smc.park_gen;
   size_t off           = 0;
   unsigned i;
   if (len != it->len || !len || !smc_segments_match_length(sizes, count, len))
      return false;
   for (i = 0; i < count; i++)
   {
      if (sizes[i] >= SMC_HDR)
      {
         gen = smc_get32(buf + off + 8);
         if (gen < smc.park_gen)
            return false;
         break;
      }
      off += sizes[i];
   }
   /* With no stamp, check against the requested generation's bytes. */
   for (i = 0; i < count; i++)
   {
      size_t n = sizes[i];
      if (n >= SMC_HDR)
      {
         if (     buf[0] != 'S' || buf[1] != 'M'
               || buf[2] != i || buf[3] != 1
               || smc_get32(buf + 4) != it->idhash
               || smc_get32(buf + 8) != gen || smc_get32(buf + 12) != n)
            return false;
         if (!smc_matches_pattern(buf + SMC_HDR, n - SMC_HDR,
                  it->idhash, i, gen))
            return false;
      }
      else if (!smc_matches_pattern(buf, n, it->idhash, i, gen))
         return false;
      buf += n;
   }
   return true;
}

static bool smc_writer_held(const char *path)
{
#ifdef SAVE_MATRIX_HOST
   return smc_host_writer_held(path);
#else
   size_t len         = strlen(path);
   const char *target = getenv("SAVE_E2E_RENAME_STALL");
   const char *mark   = getenv("SAVE_E2E_STALL_MARK");
   FILE *file;
   if (!target || strncmp(target, path, len) || strcmp(target + len, ".auto.tmp")
         || !mark || !(file = fopen(mark, "rb")))
      return false;
   fclose(file);
   return true;
#endif
}

/* Check once on a later frame; the runner owns exact interruption cuts. */
static bool smc_poll_park(void)
{
   const struct smc_event *e = smc.park;
   const struct smc_item *it = &smc.items[e->item];
   bool ready = false;
   bool held  = e->act == SMC_ACT_PARK_HELD;
   bool temp  = e->act == SMC_ACT_PARK_TEMP;
   if (it->disk_path[0])
   {
      if (held)
         ready = smc_writer_held(it->disk_path);
      else if (temp)
         ready = smc_has_temp(it->disk_path);
      else
      {
         void *buf  = NULL;
         size_t len = 0;
         ready = smc_read_file(it->disk_path, &buf, &len)
            && smc_park_matches(it, (const unsigned char*)buf, len);
         free(buf);
      }
   }
   if (!ready && --smc.park_left)
      return false;
   if (temp || held)
      SMC_LOG((RETRO_LOG_INFO, "[smc] park %s %s %s\n",
            it->id, held ? "held" : "temp", ready ? "seen" : "timeout"));
   else
      SMC_LOG((RETRO_LOG_INFO, "[smc] park %s gen %u %s\n",
            it->id, (unsigned)smc.park_gen, ready ? "landed" : "timeout"));
   smc.park = NULL;
   return true;
}

#ifdef HAVE_THREADS
static void smc_thread_fn(void *data)
{
   (void)data;
   for (;;)
   {
      int key = retro_eventcount_prepare_wait(&smc.wake_writer);
      bool stop = retro_atomic_load_acquire_int(&smc.writer_stop) != 0;
      if (!retro_atomic_load_acquire_int(&smc.writer_done))
      {
         const struct smc_thread_job *job = smc.jobs;
         retro_eventcount_cancel_wait(&smc.wake_writer);
         smc_write_core_file(job->path, job->image, job->len);
         retro_atomic_store_release_int(&smc.writer_done, 1);
      }
      else if (stop)
      {
         retro_eventcount_cancel_wait(&smc.wake_writer);
         break;
      }
      else
         retro_eventcount_commit_wait(&smc.wake_writer, key);
   }
   retro_eventcount_thread_cleanup();
}

/* The main thread owns the queue. The worker borrows only its published head. */
static void smc_dispatch_write(void)
{
   retro_atomic_store_release_int(&smc.writer_done, 0);
   retro_eventcount_notify(&smc.wake_writer);
}

static bool smc_queue_write(struct smc_item *it)
{
   struct smc_thread_job *job;
   if (smc.num_jobs >= SMC_EVENTS
         || !(job = (struct smc_thread_job*)malloc(sizeof(*job))))
   {
      SMC_LOG((RETRO_LOG_ERROR, "[smc] cannot queue write %s\n", it->id));
      return false;
   }
   job->next  = NULL;
   job->image = it->mem;
   job->len   = it->len;
   strcpy(job->path, it->disk_path);
   if (smc.jobs_tail)
      smc.jobs_tail->next = job;
   else
      smc.jobs = job;
   smc.jobs_tail = job;
   smc.num_jobs++;
   if (smc.jobs == job)
      smc_dispatch_write();
   return true;
}

static void smc_pop_write(void)
{
   unsigned i;
   struct smc_thread_job *job = smc.jobs;
   smc.jobs = job->next;
   smc.num_jobs--;
   if (!smc.jobs)
      smc.jobs_tail = NULL;
   for (i = 0; i < smc.num_items; i++)
      if (smc.items[i].mem == job->image)
         break;
   if (i == smc.num_items)
      free(job->image);
   free(job);
}

static void smc_stop_writer(void)
{
   if (!smc.thread)
      return;
   retro_atomic_store_release_int(&smc.writer_stop, 1);
   retro_eventcount_notify(&smc.wake_writer);
   sthread_join(smc.thread);
   smc.thread = NULL;
   retro_eventcount_free(&smc.wake_writer);
   if (smc.jobs)
      smc_pop_write();
   while (smc.jobs)
   {
      if (!smc.killed)
         smc_write_core_file(smc.jobs->path, smc.jobs->image, smc.jobs->len);
      smc_pop_write();
   }
}

static void smc_start_writer(void)
{
   unsigned i;
   for (i = 0; i < smc.num_events; i++)
      if (smc.events[i].act == SMC_ACT_THREAD_WRITE)
         break;
   if (i == smc.num_events)
      return;
   if (!retro_eventcount_init_lock_free(&smc.wake_writer))
      return;
   retro_atomic_int_init(&smc.writer_done, 1);
   retro_atomic_int_init(&smc.writer_stop, 0);
   smc.thread = sthread_create(smc_thread_fn, NULL);
   if (!smc.thread)
      retro_eventcount_free(&smc.wake_writer);
}
#endif

static void smc_thread_write(struct smc_item *it)
{
#ifdef HAVE_THREADS
   if (     smc.thread && it->storage == RETRO_SAVE_STORAGE_CORE_FILE
         && it->disk_path[0] && smc_advance_image(it, 0) && smc_queue_write(it))
   {
      SMC_LOG((RETRO_LOG_INFO, "[smc] thread write %s gen %u frame %u\n",
            it->id, (unsigned)it->gen, smc.frame));
      return;
   }
#endif
   SMC_LOG((RETRO_LOG_INFO, "[smc] thread write %s unavailable\n", it->id));
}

/* ---- libretro ---- */

RETRO_API void retro_set_environment(retro_environment_t cb)
{
   smc_environ = cb;
}

RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb)
{
   smc_video = cb;
}

RETRO_API void retro_set_audio_sample(retro_audio_sample_t cb)
{
   (void)cb;
}

RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb)
{
   (void)cb;
}

RETRO_API void retro_set_input_poll(retro_input_poll_t cb)
{
   smc_poll = cb;
}

RETRO_API void retro_set_input_state(retro_input_state_t cb)
{
   (void)cb;
}

RETRO_API void retro_init(void)
{
   struct retro_log_callback log;
   smc_log_cb = NULL;
   if (smc_environ(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &log))
      smc_log_cb = log.log;
}

RETRO_API void retro_deinit(void)
{
   smc_free();
}

RETRO_API unsigned retro_api_version(void)
{
   return RETRO_API_VERSION;
}

RETRO_API void retro_get_system_info(struct retro_system_info *info)
{
   info->library_name     = "save_matrix";
   info->library_version  = "1";
   info->valid_extensions = "smc";
   info->need_fullpath    = false;
   info->block_extract    = false;
}

RETRO_API void retro_get_system_av_info(struct retro_system_av_info *info)
{
   info->geometry.base_width   = 4;
   info->geometry.base_height  = 4;
   info->geometry.max_width    = 4;
   info->geometry.max_height   = 4;
   info->geometry.aspect_ratio = 1.0f;
   info->timing.fps            = smc.fps ? smc.fps : 60;
   info->timing.sample_rate    = 48000;
}

RETRO_API void retro_set_controller_port_device(unsigned port,
      unsigned device)
{
   (void)port;
   (void)device;
}

RETRO_API void retro_reset(void)
{
}

RETRO_API void retro_run(void)
{
   if (!smc.loaded_game || smc.shutdown || smc.killed)
      return;
#ifdef HAVE_THREADS
   if (smc.jobs && retro_atomic_load_acquire_int(&smc.writer_done))
   {
      smc_pop_write();
      if (smc.jobs)
         smc_dispatch_write();
   }
#endif
   if (smc.held && !--smc.held_left)
      smc_hold_close();
   if (smc.park && !smc_poll_park())
      goto present;
   if (!smc.next_event)
      smc.frame++;
   while (smc.next_event < smc.num_events && !smc.killed && !smc.shutdown)
   {
      struct smc_event *e = &smc.events[smc.next_event++];
      bool now            = e->period
         ? smc.frame % e->period == 0 : e->frame == smc.frame;
      if (!now || e->act == SMC_ACT_HOST || e->cb == SMC_CB_UNLOAD)
         continue;
      if (e->cb)
      {
         e->armed   = true;
         e->done    = false;
         e->cb_seen = 0;
      }
      else
         smc_act(e);
      if (smc.park)
         goto present;
   }
   smc.next_event = 0;
   if (smc.frames && smc.frame == smc.frames)
      smc_shutdown();
present:
   if (smc.killed)
      return;
   if (smc_poll)
      smc_poll();
   if (smc_video)
      smc_video(smc_pixels, 4, 4, 4 * sizeof(smc_pixels[0]));
}

RETRO_API size_t retro_serialize_size(void)
{
   return 0;
}

RETRO_API bool retro_serialize(void *data, size_t size)
{
   (void)data;
   (void)size;
   return false;
}

RETRO_API bool retro_unserialize(const void *data, size_t size)
{
   (void)data;
   (void)size;
   return false;
}

RETRO_API void retro_cheat_reset(void)
{
}

RETRO_API void retro_cheat_set(unsigned index, bool enabled,
      const char *code)
{
   (void)index;
   (void)enabled;
   (void)code;
}

static bool smc_absolute_path(struct smc_item *it, const char *content)
{
   size_t dir_len = 0;
   size_t id_len  = strlen(it->id);
   const char *p;
   if (!content || !id_len || it->id[strspn(it->id,
            "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")])
      return false;
   for (p = content; *p; p++)
      if (*p == '/' || *p == '\\')
         dir_len = (size_t)(p - content) + 1;
   if (!dir_len || dir_len + id_len + sizeof("absolute/abs-.bin") > sizeof(it->path))
      return false;
   sprintf(it->path, "%.*sabsolute/abs-%s.bin", (int)dir_len, content, it->id);
   return true;
}

RETRO_API bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_XRGB8888;
   const char *scenario;
   void *file                 = NULL;
   size_t size;
   unsigned i;
   uint64_t kinds              = 0;
   uint64_t flags              = 0;
   bool ok;
   if (!game || smc.loaded_game)
      return false;
   smc_free();
   scenario = (const char*)game->data;
   size     = game->size;
#ifndef SAVE_MATRIX_HOST
   /* Change the test timeline without changing the loaded content's CRC. */
   {
      const char *script = getenv("SAVE_MATRIX_SCRIPT");
      if (script)
      {
         if (!smc_read_file(script, &file, &size))
            return false;
         scenario = (const char*)file;
      }
   }
#endif
   if (!scenario && game->path && smc_read_file(game->path, &file, &size))
      scenario = (const char*)file;
   ok = smc_parse(scenario, size);
   free(file);
   if (!ok)
   {
      SMC_LOG((RETRO_LOG_INFO, "[smc] bad scenario\n"));
      smc_free();
      return false;
   }
   smc_environ(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt);
   for (i = 0; i < smc.num_items; i++)
   {
      struct smc_item *it = &smc.items[i];
      size_t cap          = it->size ? it->size : 1;
      if (it->root == RETRO_SAVE_ROOT_ABSOLUTE && !smc_absolute_path(it, game->path))
      {
         SMC_LOG((RETRO_LOG_INFO, "[smc] cannot resolve sandbox path for %s\n", it->id));
         smc_free();
         return false;
      }
      if (!(it->mem = (unsigned char*)malloc(cap)))
      {
         smc_free();
         return false;
      }
      smc_stamp(it);
      if (it->memory != RETRO_SAVE_NO_LEGACY_MEMORY)
         continue;
      if (it->storage < 64)
         kinds |= RETRO_SAVE_STORAGE_BIT(it->storage);
      flags |= it->flags;
   }
   smc.fi.interface_version = RETRO_SAVE_INTERFACE_VERSION;
   smc.fi.storage_kinds     = kinds;
   smc.fi.item_flags        = flags;
   smc.fi.features          = RETRO_SAVE_FEATURE_LEGACY_LOAD
      | RETRO_SAVE_FEATURE_REQUESTS | RETRO_SAVE_FEATURE_EVENTS
      | RETRO_SAVE_FEATURE_ENTRIES | RETRO_SAVE_FEATURE_FOREIGN;
   ok = smc_environ(RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE, &smc.fi)
      && smc.fi.interface_version == RETRO_SAVE_INTERFACE_VERSION;
   if (!ok)
   {
      SMC_LOG((RETRO_LOG_INFO, "[smc] no save interface\n"));
      smc_free();
      return false;
   }
   SMC_LOG((RETRO_LOG_INFO, "[smc] features 0x%08lx%08lx\n",
         (unsigned long)(uint32_t)(smc.fi.features >> 32),
         (unsigned long)(uint32_t)smc.fi.features));
   smc_register(SMC_RE_SAME, -1);
   /* A core-written file the last session left: its generation. */
   for (i = 0; i < smc.num_items; i++)
   {
      struct smc_item *it = &smc.items[i];
      void *buf           = NULL;
      size_t len          = 0;
      uint32_t idhash, gen;
      if (     it->storage == RETRO_SAVE_STORAGE_CORE_FILE
            && it->disk_path[0]
            && smc_read_file(it->disk_path, &buf, &len)
            && smc_decode((const unsigned char*)buf, len, &idhash, &gen)
            && idhash == it->idhash && len == it->len)
      {
         it->gen = gen;
         free(it->mem);
         it->mem = (unsigned char*)buf;
         buf = NULL;
         smc_log_loaded(it);
      }
      free(buf);
   }
#ifdef HAVE_THREADS
   smc_start_writer();
#endif
   smc.loaded_game = true;
   return true;
}

RETRO_API bool retro_load_game_special(unsigned type,
      const struct retro_game_info *info, size_t num)
{
   (void)type;
   (void)info;
   (void)num;
   return false;
}

#ifndef SAVE_MATRIX_HOST
static void smc_release_gate(const char *release, const char *phase)
{
#ifndef _WIN32
   const struct timespec delay = { 0, 10000000 };
#endif
   unsigned i;
   if (!release)
      return;

   /* Only the test host can let this callback proceed. */
   SMC_LOG((RETRO_LOG_INFO, "[smc] %s gate held\n", phase));
   for (i = 0; i < 4500; i++)
   {
      FILE *file = fopen(release, "rb");
      if (file)
      {
         fclose(file);
         SMC_LOG((RETRO_LOG_INFO, "[smc] %s gate released\n", phase));
         return;
      }
#ifdef _WIN32
      Sleep(10);
#else
      nanosleep(&delay, NULL);
#endif
   }
   SMC_LOG((RETRO_LOG_ERROR, "[smc] %s gate timed out\n", phase));
   /* Windows Popen.kill() reports exit status 1. */
   exit(2);
}
#endif

RETRO_API void retro_unload_game(void)
{
   unsigned i;
   if (!smc.loaded_game)
      return;
   smc.unloading = true;
   smc_callback(SMC_CB_UNLOAD);
#ifndef SAVE_MATRIX_HOST
   smc_release_gate(getenv("SAVE_MATRIX_UNLOAD_RELEASE"), "unload");
#endif
#ifdef HAVE_THREADS
   /* The test writer still executes core code until it has returned. */
   smc_stop_writer();
#endif
   smc_hold_close();
   smc.park = NULL;
   for (i = 0; i < smc.num_items && !smc.killed; i++)
      if (     smc.items[i].storage == RETRO_SAVE_STORAGE_CORE_FILE
            && smc.items[i].timing  == RETRO_SAVE_WRITE_AT_UNLOAD)
         smc_write_core_file(smc.items[i].disk_path, smc.items[i].mem,
                smc.items[i].len);
   smc.loaded_game = false;
   smc.unloading   = false;
   smc.unloaded    = true;
   SMC_LOG((RETRO_LOG_INFO, "[smc] load callbacks: legacy_load %u loaded %u\n",
         smc.cb_calls[SMC_CB_LEGACY_LOAD], smc.cb_calls[SMC_CB_LOADED]));
   SMC_LOG((RETRO_LOG_INFO, "[smc] blob_load callbacks: %u\n",
         smc.blob_load_attempts));
}

/* After the frontend's last write: frees the memory. */
static void smc_free(void)
{
   unsigned i;
#ifdef HAVE_THREADS
   smc_stop_writer();
#endif
   smc_hold_close();
   for (i = 0; i < smc.num_items; i++)
      free(smc.items[i].mem);
   memset(&smc, 0, sizeof(smc));
}

RETRO_API unsigned retro_get_region(void)
{
   return RETRO_REGION_NTSC;
}

/* A conventional buffer can be driven separately from the item
 * that claims its memory type. */
static const struct smc_item *smc_memory_item(unsigned id)
{
   unsigned i;
   const struct smc_item *claim = NULL;
   for (i = 0; i < smc.num_items; i++)
   {
      const struct smc_item *it = &smc.items[i];
      if (!it->enabled)
         continue;
      if (it->memory != RETRO_SAVE_NO_LEGACY_MEMORY && it->memory == id)
         return it;
      if (!claim && it->legacy_memory == id)
         claim = it;
   }
   return claim;
}

RETRO_API void *retro_get_memory_data(unsigned id)
{
   const struct smc_item *it = smc_memory_item(id);
   return it ? it->mem : NULL;
}

RETRO_API size_t retro_get_memory_size(unsigned id)
{
   const struct smc_item *it = smc_memory_item(id);
   return it ? it->len : 0;
}
