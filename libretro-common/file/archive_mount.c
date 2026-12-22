/* Read-only ZIP layers below loose files. A published generation is
 * immutable. Open streams pin it across updater replacements. */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <file/archive_mount.h>
#include <retro_miscellaneous.h>
#ifdef HAVE_ASSET_MOUNTS
#include <stdlib.h>
#include <string.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <vfs/vfs_implementation.h>
#include <zip/rzip_archive.h>
#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <retro_atomic.h>
#ifdef HAVE_THREADS
#include <features/features_cpu.h>
#include <rthreads/rthreads.h>
#endif
#include <compat/strl.h>

typedef struct
{
   const uint8_t *data;
   size_t end;
} delta_span_t;

typedef struct
{
   uint8_t *patch;
   delta_span_t *spans;
   size_t count;
} delta_t;

static int64_t delta_read(void *ud, uint64_t off, void *dst, size_t len);
static const uint8_t *delta_view(void *ud, uint64_t off, size_t len);

typedef struct archive_member
{
   const rzip_entry_t *entry;
   unsigned prev, next; /* One-based slots in members, zero ends the idle list. */
   union
   {
      unsigned pins; /* decoded or assembled member */
      bool verified; /* contiguous stored member */
   } state;
   unsigned index;
   uint8_t *decoded;
} member_t;

typedef struct file_archive_layer
{
   char root[PATH_MAX_LENGTH];
   size_t prefix;
   size_t cached;
   size_t idle;
   unsigned oldest, newest;
   void *inflaters[8];
   unsigned idle_inflaters;
   size_t length;
   bool from_delta;
   /* Logical ZIP checksum, if computed before publication. A fresh
    * base mapping must still be checked against the sidecar. */
   bool crc_known;
   uint32_t crc;
   /* Physical base storage. With a delta, length and zip describe
    * the logical archive assembled from these bytes and the patch. */
   uint8_t *bytes;
   RFILE *mapping;
   delta_t *delta;
   rzip_archive_t *zip;
   member_t *members;
   unsigned count;
   retro_atomic_int_t refs;
   retro_atomic_int_t loose_dir;
#ifdef HAVE_THREADS
   struct pending_mount *pending;
#endif
} layer_t;

typedef struct
{
   layer_t *layer;
   unsigned pinned;
   uint8_t *owned;
} lease_t;

static file_archive_batch_t mounts;
static retro_atomic_int_t busy, active;

/* Protect layer publication, reference acquisition and cache metadata.
 * No disk access, allocation or decompression in the critical section. */
static void enter_layers(void)
{
   /* Give the owner a short head start before polling the shared
    * cache line. Only a successful exchange grants access. */
   while (retro_atomic_exchange_int(&busy, 1))
   {
      do
      {
         unsigned i;
         for (i = 0; i < 4; i++)
            retro_cpu_relax();
      } while (retro_atomic_load_relaxed_int(&busy));
   }
}

static void leave_layers(void)
{
   retro_atomic_store_release_int(&busy, 0);
}

#ifdef HAVE_THREADS
typedef struct pending_mount
{
   layer_t *base;
   uint8_t *patch;
   size_t length;
   sthread_t *thread;
   slock_t *lock;
   retro_atomic_int_t ready;
} pending_mount_t;

/* A caller holds a layer reference. Never wait under the global lock:
 * other roots and loose files can be used while the delta is checked. */
static void finish_mount(layer_t *l)
{
   pending_mount_t *p = l->pending;
   if (!p || retro_atomic_load_acquire_int(&p->ready))
      return;
   slock_lock(p->lock);
   if (p->thread)
   {
      sthread_join(p->thread);
      p->thread = NULL;
      retro_atomic_store_release_int(&p->ready, 1);
   }
   slock_unlock(p->lock);
}
#endif

static void drop_layer(layer_t *l)
{
   if (l && retro_atomic_fetch_sub_int(&l->refs, 1) == 1)
   {
      unsigned i;
#ifdef HAVE_THREADS
      if (l->pending)
      {
         finish_mount(l);
         slock_free(l->pending->lock);
         free(l->pending);
      }
#endif
      for (i = 0; i < l->count; i++)
         free(l->members[i].decoded);
      while (l->idle_inflaters)
         rinflate_free(l->inflaters[--l->idle_inflaters]);
      free(l->members);
      rzip_archive_close(l->zip);
      if (l->delta)
      {
         free(l->delta->patch);
         free(l->delta->spans);
         free(l->delta);
      }
      if (l->mapping)
         filestream_close(l->mapping);
      else
         free(l->bytes);
      free(l);
   }
}

static void publish_layer(unsigned slot, layer_t *l)
{
   layer_t *old;
   enter_layers();
   old = mounts.layers[slot];
   mounts.layers[slot] = l;
   retro_atomic_store_release_int(&active,
         mounts.layers[0] || mounts.layers[1]);
   leave_layers();
   drop_layer(old);
}

static int member_cmp(const void *a, const void *b)
{
   return strcmp(((const member_t*)a)->entry->name,
                 ((const member_t*)b)->entry->name);
}

/* Exact lookups stop at equality. Directory searches need the first
 * possible child even when there is no entry for the directory. */
static unsigned member_index(const member_t *members, unsigned count,
      const char *key, bool exact)
{
   unsigned lo = 0, hi = count;
   while (lo < hi)
   {
      unsigned mid = lo + (hi - lo) / 2;
      int cmp = strcmp(members[mid].entry->name, key);
      if (!cmp && exact)
         return mid;
      if (cmp < 0)
         lo = mid + 1;
      else
         hi = mid;
   }
   return exact ? count : lo;
}

/* Repeated stat/open pairs and icon reloads can reuse a sorted slot.
 * Hints carry no pointers or ownership. Always check against the live
 * index, including after a collision, archive replacement or remount. */
static unsigned find_member(const layer_t *l, const char *key, size_t n)
{
#ifdef RETRO_ATOMIC_HAS_8_16
   static retro_atomic_16_t hints[4096];
   uint32_t hash = (uint32_t)n;
   unsigned slot, i;
   /* Sample before the common extension and in the middle of the path. */
   if (n >= 8)
   {
      uint32_t a, b;
      memcpy(&a, key + n - 8, 4);
      memcpy(&b, key + (n - 4) / 2, 4);
      hash ^= a + b * 33u;
   }
   slot = (uint32_t)(hash * 2654435761u) >> 20;
   i = (unsigned)retro_atomic_load_relaxed_16(&hints[slot]) - 1;
   if (i < l->count && !strcmp(l->members[i].entry->name, key))
      return i;
   if (i < l->count)
   {
      /* Probe the adjacent slot before falling back to binary search. */
      slot ^= 1;
      i = (unsigned)retro_atomic_load_relaxed_16(&hints[slot]) - 1;
      if (i < l->count && !strcmp(l->members[i].entry->name, key))
         return i;
   }
   i = member_index(l->members, l->count, key, true);
   if (i < l->count && i < UINT16_MAX)
      retro_atomic_store_relaxed_16(&hints[slot], i + 1);
   return i;
#else
   (void)n;
   return member_index(l->members, l->count, key, true);
#endif
}

static unsigned lower_member(layer_t *l, const char *key)
{
   return member_index(l->members, l->count, key, false);
}

static bool valid_member(const char *s)
{
   /* NUL, slash, colon and backslash end the fast component scan. */
   static const uint8_t stop[256] = {
      1,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
      0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
      0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,1,
      0,0,0,0,0,0,0,0, 0,0,1,0,0,0,0,0,
      0,0,0,0,0,0,0,0, 0,0,0,0,0,0,0,0,
      0,0,0,0,0,0,0,0, 0,0,0,0,1
   };
   const char *start = s;
   while (*s)
   {
      const char *component = s;
      size_t n;
      /* Check each byte before advancing past it, even in the paired loop. */
      while (!stop[(uint8_t)*s])
      {
         s++;
         if (stop[(uint8_t)*s])
            break;
         s++;
      }
      if (*s && *s != '/')
         return false;
      n = (size_t)(s - component);
      if (!n || (n == 1 && *component == '.')
            || (n == 2 && !memcmp(component, "..", 2)))
         return false;
      if (*s)
         s++;
   }
   return s != start && (size_t)(s - start) < PATH_MAX_LENGTH - 2;
}

static void normalize_path(char *s)
{
   for (; *s; s++)
      if (*s == '\\')
         *s = '/';
}

/* Takes ownership of the stream when mapped, otherwise of the buffer. */
static layer_t *index_zip(const char *root, uint8_t *bytes, size_t len,
      RFILE *mapping, delta_t *delta)
{
   int result;
   unsigned i, n;
   bool sorted = true;
   const char *previous = NULL;
   const rzip_entry_t *entries;
   layer_t *l = (layer_t*)calloc(1, sizeof(*l));
   if (!l)
   {
      if (mapping)
         filestream_close(mapping);
      else
         free(bytes);
      return NULL;
   }
   retro_atomic_int_init(&l->refs, 1);
   retro_atomic_int_init(&l->loose_dir, -1);
   l->bytes = bytes;
   l->mapping = mapping;
   l->length = len;
   l->prefix = strlcpy(l->root, root, sizeof(l->root));
   if (!l->prefix || l->prefix >= sizeof(l->root))
      goto fail;
   if (delta)
      result = rzip_archive_open_segmented(&l->zip, len,
            delta_read, delta_view, delta);
   else if (mapping)
      result = rzip_archive_open_lazy(&l->zip, bytes, len);
   else
      result = rzip_archive_open(&l->zip, bytes, len, NULL, NULL);
   if (result != RZIP_OK)
      goto fail;
   normalize_path(l->root);
   while (l->prefix && l->root[l->prefix - 1] == '/')
      l->root[--l->prefix] = 0;
   n = rzip_archive_num_entries(l->zip);
   if (!l->prefix || !n || !(l->members = (member_t*)calloc(n, sizeof(member_t))))
      goto fail;
   entries = rzip_archive_metadata(l->zip, 0);
   for (i = 0; i < n; i++)
   {
      const rzip_entry_t *e = entries + i;
      uint64_t off = (mapping || delta) ? e->local_off : e->data_off;
      if (!valid_member(e->name) || e->size > 128 * 1024 * 1024
            || off > len || e->csize > len - off
            || (e->method == RZIP_METHOD_STORED && e->size != e->csize)
            || (e->method != RZIP_METHOD_STORED && e->method != RZIP_METHOD_DEFLATE))
         goto fail;
      if (e->is_dir)
         continue;
      if (sorted && previous)
      {
         int order = strcmp(previous, e->name);
         if (!order)
            goto fail;
         sorted = order < 0;
      }
      previous = e->name;
      l->members[l->count].entry = e;
      l->members[l->count++].index = i;
   }
   if (!l->count)
      goto fail;
   /* Only out-of-order archives need another pass for duplicates. */
   if (!sorted)
   {
      qsort(l->members, l->count, sizeof(member_t), member_cmp);
      for (i = 1; i < l->count; i++)
         if (!member_cmp(l->members + i - 1, l->members + i))
            goto fail;
   }
   return l;
fail:
   drop_layer(l);
   return NULL;
}

void file_archive_batch_begin(file_archive_batch_t *batch)
{
   unsigned i;
   enter_layers();
   *batch = mounts;
   for (i = 0; i < ARRAY_SIZE(batch->layers); i++)
      if (batch->layers[i])
         retro_atomic_fetch_add_int(&batch->layers[i]->refs, 1);
   leave_layers();
}

void file_archive_batch_end(file_archive_batch_t *batch)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(batch->layers); i++)
      drop_layer(batch->layers[i]);
}

static layer_t *lookup_root(const file_archive_batch_t *batch,
      const char *path, char *buf,
      const char **relative, size_t *length)
{
   unsigned i;
   layer_t *l = NULL;
   const file_archive_batch_t *roots = batch ? batch : &mounts;
   const char *key = path;
   size_t j, n;
   if ((!batch && !retro_atomic_load_acquire_int(&active)) || !path ||
         (n = strlen(path)) >= PATH_MAX_LENGTH - 2)
      return NULL;
   /* Borrow normalized paths for the duration of this lookup. */
   if ((n && path[n - 1] == '/') || memchr(path, '\\', n))
   {
      for (j = 0; j < n; j++)
         buf[j] = path[j] == '\\' ? '/' : path[j];
      while (n && buf[n - 1] == '/')
         n--;
      buf[n] = '\0';
      key = buf;
   }
   if (!batch)
      enter_layers();
   for (i = 0; i < ARRAY_SIZE(roots->layers); i++)
   {
      layer_t *p = roots->layers[i];
      if (p && n >= p->prefix && (!key[p->prefix] || key[p->prefix] == '/')
            && !memcmp(key, p->root, p->prefix) && (!l || p->prefix > l->prefix))
         l = p;
   }
   if (!batch)
   {
      if (l)
         retro_atomic_fetch_add_int(&l->refs, 1);
      leave_layers();
   }
   if (l)
   {
      size_t off = l->prefix + (n > l->prefix);
#ifdef HAVE_THREADS
      finish_mount(l);
#endif
      *relative = key + off;
      *length   = n - off;
   }
   return l;
}

/* Append the separator in place for normalized copies. Borrowed keys
 * need writable storage only when looking up a directory prefix. */
static const char *directory_key(const layer_t *l, char *buf,
      const char *key, size_t *len)
{
   if (*len)
   {
      buf += l->prefix + 1;
      if (buf != key)
         memcpy(buf, key, *len);
      buf[(*len)++] = '/';
      buf[*len] = '\0';
      return buf;
   }
   return key;
}

/* A directory's first member is a hint to skip the native probe next
 * time when loose overrides are possible. Even if two directory prefixes
 * share an index, a hit only selects normal per-file lookup. Never cache
 * absence: an override added between batches must take precedence. */
bool file_archive_only_dir(const char *path)
{
   char buf[PATH_MAX_LENGTH];
   const char *key;
   size_t key_len;
   layer_t *l = lookup_root(NULL, path, buf, &key, &key_len);
   bool only = false;
   if (l)
   {
      unsigned i;
      key = directory_key(l, buf, key, &key_len);
      i = lower_member(l, key);
      if (i < l->count && (int)i != retro_atomic_load_acquire_int(&l->loose_dir)
            && !strncmp(l->members[i].entry->name, key, key_len))
      {
         only = retro_vfs_native_path_missing(path);
         if (!only)
            retro_atomic_store_release_int(&l->loose_dir, (int)i);
      }
      drop_layer(l);
   }
   return only;
}

int file_archive_stat(const char *path, int64_t *size)
{
   char buf[PATH_MAX_LENGTH];
   const char *key;
   size_t key_len;
   layer_t *l = lookup_root(NULL, path, buf, &key, &key_len);
   int flags = 0;
   if (l)
   {
      unsigned i = find_member(l, key, key_len);
      if (i < l->count)
      {
         flags = RETRO_VFS_STAT_IS_VALID;
         if (size)
            *size = l->members[i].entry->size;
      }
      else
      {
         key = directory_key(l, buf, key, &key_len);
         i = lower_member(l, key);
         if (i < l->count && !strncmp(l->members[i].entry->name, key, key_len))
         {
            flags = RETRO_VFS_STAT_IS_VALID | RETRO_VFS_STAT_IS_DIRECTORY;
            if (size)
               *size = 0;
         }
      }
      drop_layer(l);
   }
   return flags;
}

char *file_archive_child_names(const char *path, bool hidden)
{
   char buf[PATH_MAX_LENGTH];
   const char *key;
   size_t n;
   layer_t *l = lookup_root(NULL, path, buf, &key, &n);
   char *names = NULL;
   size_t used = 0, capacity = 0, last = 0;
   if (l)
   {
      unsigned i;
      key = directory_key(l, buf, key, &n);
      for (i = lower_member(l, key); i < l->count; i++)
      {
         bool is_dir;
         const char *name = l->members[i].entry->name;
         const char *s;
         size_t len;
         if (strncmp(name, key, n))
            break;
         s = name + n;
         len = strcspn(s, "/");
         is_dir = s[len] == '/';
         if (is_dir && i + 1 < l->count
               && !strncmp(l->members[i + 1].entry->name, name, n + len + 1))
         {
            /* Descendants share the prefix through the slash and are
             * contiguous in the sorted index. Skip to the last one. */
            size_t prefix = n + len + 1;
            unsigned hi = l->count;
            i++;
            while (hi - i > 1)
            {
               unsigned mid = i + (hi - i) / 2;
               if (strncmp(l->members[mid].entry->name, name, prefix))
                  hi = mid;
               else
                  i = mid;
            }
         }
         if (!hidden && *s == '.')
            continue;
         if (used && !strncmp(names + last + 1, s, len)
               && !names[last + 1 + len])
            continue;
         if (used > (size_t)-1 - 3 || len > (size_t)-1 - 3 - used)
            break;
         if (capacity < used + len + 3)
         {
            size_t need = used + len + 3;
            char *grown;
            if (capacity <= (size_t)-1 / 2 && need < capacity * 2)
               need = capacity * 2;
            if (need < 128)
               need = 128;
            grown = (char*)realloc(names, need);
            if (!grown)
               break;
            names = grown;
            capacity = need;
         }
         last = used;
         names[used++] = is_dir ? 2 : 1;
         memcpy(names + used, s, len);
         used += len;
         names[used++] = '\0';
         names[used] = '\0';
      }
      drop_layer(l);
   }
   return names;
}

#define ARCHIVE_CACHE_LIMIT (16u * 1024 * 1024)

/* Only idle decoded members are linked. The oldest last close is at
 * the head. All cache links and pin counts are protected by busy. */
static void unlink_idle(layer_t *l, member_t *m)
{
   if (m->prev)
      l->members[m->prev - 1].next = m->next;
   else
      l->oldest = m->next;
   if (m->next)
      l->members[m->next - 1].prev = m->prev;
   else
      l->newest = m->prev;
   l->idle -= (size_t)m->entry->size;
}

static void release_lease(lease_t *h, const file_archive_batch_t *batch)
{
   layer_t *l = h->layer;
   unsigned slot = h->pinned;
   if (slot)
   {
      member_t *m = &l->members[slot - 1];
      enter_layers();
      if (!--m->state.pins)
      {
         m->prev = l->newest;
         m->next = 0;
         if (l->newest)
            l->members[l->newest - 1].next = slot;
         else
            l->oldest = slot;
         l->newest = slot;
         l->idle += (size_t)m->entry->size;
      }
      leave_layers();
   }
   if (h->owned)
      free(h->owned);
   if (!batch)
      drop_layer(l);
}

void file_archive_release(void *handle)
{
   release_lease((lease_t*)handle, NULL);
   free(handle);
}

/* On a miss, inflate outside the lock. A concurrent reader may have
 * filled the same entry in the meantime, so try to pin it again before
 * publishing the new bytes. Never discard a buffer held by a reader. */
static uint8_t *pin_decoded(lease_t *h, unsigned i, void **inflater)
{
   layer_t *l = h->layer;
   member_t *m = &l->members[i];
   size_t len = (size_t)m->entry->size;
   unsigned budget = l->count;
   enter_layers();
   /* Exchange idle decoders during the existing cache lock visits.
    * Only the caller touches the checked-out stream until publication. */
   if (!h->owned && !m->decoded && l->idle_inflaters
         && m->entry->method == RZIP_METHOD_DEFLATE)
      *inflater = l->inflaters[--l->idle_inflaters];
   else if (*inflater && l->idle_inflaters < ARRAY_SIZE(l->inflaters))
   {
      l->inflaters[l->idle_inflaters++] = *inflater;
      *inflater = NULL;
   }
   while (!m->decoded && h->owned && l->cached + len > ARCHIVE_CACHE_LIMIT
         && l->cached - l->idle + len <= ARCHIVE_CACHE_LIMIT
         && l->oldest && budget--)
   {
      member_t *victim = &l->members[l->oldest - 1];
      uint8_t *bytes = victim->decoded;
      unlink_idle(l, victim);
      l->cached -= (size_t)victim->entry->size;
      victim->decoded = NULL;
      leave_layers();
      free(bytes);
      enter_layers();
   }
   if (m->decoded)
   {
      if (!m->state.pins)
         unlink_idle(l, m);
      m->state.pins++;
      h->pinned = i + 1;
   }
   else if (h->owned && l->cached + len <= ARCHIVE_CACHE_LIMIT)
   {
      m->decoded = h->owned;
      m->state.pins = 1;
      l->cached += len;
      h->pinned = i + 1;
      h->owned = NULL;
   }
   leave_layers();
   if (!h->pinned)
      return h->owned;
   if (h->owned)
   {
      free(h->owned);
      h->owned = NULL;
   }
   return m->decoded;
}


static lease_t *acquire_lease(const char *path, uint8_t **data, uint64_t *size,
      lease_t *local, const file_archive_batch_t *batch)
{
   char buf[PATH_MAX_LENGTH];
   const char *key;
   size_t key_len;
   layer_t *l = lookup_root(batch, path, buf, &key, &key_len);
   lease_t *h = local;
   unsigned i;
   member_t *m;
   size_t len;
   if (!l)
      return NULL;
   i = find_member(l, key, key_len);
   if (i == l->count || (!h && !(h = (lease_t*)malloc(sizeof(*h)))))
   {
      if (!batch)
         drop_layer(l);
      return NULL;
   }
   h->layer  = l;
   h->pinned = 0;
   h->owned  = NULL;
   m = l->members + i;
   *size = m->entry->size;
   *data = m->entry->method == RZIP_METHOD_STORED
         ? (uint8_t*)rzip_archive_entry_view(l->zip, m->index, &len) : NULL;
   if (*data)
   {
      /* The generation owns immutable bytes. Check stored entries on
       * first use after mounting, or once at install time. */
      bool verified;
      enter_layers();
      verified = m->state.verified;
      leave_layers();
      if (verified)
         return h;
      if (encoding_crc32(0, *data, len) == m->entry->crc)
      {
         enter_layers();
         m->state.verified = true;
         leave_layers();
         return h;
      }
   }
   else
   {
      void *inflater = NULL;
      if ((*data = pin_decoded(h, i, &inflater)))
         return h;
      if (!rzip_archive_extract_reuse(l->zip, m->index, &h->owned, &len,
               &inflater))
      {
         *data = pin_decoded(h, i, &inflater);
         if (inflater)
            rinflate_free(inflater);
         return h;
      }
      rinflate_free(inflater);
   }
   release_lease(h, batch);
   if (!local)
      free(h);
   return NULL;
}

void *file_archive_acquire(const char *path, uint8_t **data, uint64_t *size)
{
   return acquire_lease(path, data, size, NULL, NULL);
}

bool file_archive_batch_visit(const file_archive_batch_t *batch,
      const char *path,
      void (*visit)(const uint8_t *data, size_t size, void *ud), void *ud)
{
   lease_t local;
   uint8_t *data;
   uint64_t size;
   if (!visit || !acquire_lease(path, &data, &size, &local, batch))
      return false;
   visit(data, (size_t)size, ud);
   release_lease(&local, batch);
   return true;
}

bool file_archive_visit(const char *path,
      void (*visit)(const uint8_t *data, size_t size, void *ud), void *ud)
{
   return file_archive_batch_visit(NULL, path, visit, ud);
}

/* A delta is a recipe for the exact new ZIP, including its central
 * directory. Each record supplies literal bytes then a span copied from
 * the original ZIP. No chains: replace the recipe atomically, compact
 * when more than half the ZIP would have to be written. Both checksums
 * make a stale recipe harmless after a crash during compaction. */
typedef struct
{
   uint32_t magic, base_crc, crc, length;
} delta_header_t;

typedef struct
{
   uint32_t literal, offset, length;
} delta_record_t;

#define ZIP_DELTA_MAGIC 0x315A4152u
#define ZIP_LIMIT (512u * 1024 * 1024)

/* Each span ends where the next begins. Search once per read, even
 * when a local header or central directory crosses several spans. */
static size_t delta_find(const delta_t *d, uint64_t off)
{
   size_t lo = 0, hi = d->count;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      if (off < d->spans[mid].end)
         hi = mid;
      else
         lo = mid + 1;
   }
   return lo;
}

static const uint8_t *delta_view(void *ud, uint64_t off, size_t len)
{
   const delta_t *d = (const delta_t*)ud;
   size_t i = delta_find(d, off);
   if (i == d->count || len > d->spans[i].end - off)
      return NULL;
   return d->spans[i].data + ((size_t)off - (i ? d->spans[i-1].end : 0));
}

static int64_t delta_read(void *ud, uint64_t off, void *dst, size_t len)
{
   const delta_t *d = (const delta_t*)ud;
   size_t i = delta_find(d, off), done = 0;
   while (done < len && i < d->count)
   {
      size_t start = i ? d->spans[i-1].end : 0;
      size_t take = d->spans[i].end - (size_t)off;
      if (take > len - done)
         take = len - done;
      memcpy((uint8_t*)dst + done, d->spans[i].data + ((size_t)off - start), take);
      done += take;
      off += take;
      i++;
   }
   return done;
}

/* Only the immutable root, prefix and reference count are used before
 * the first reader joins. Keep the base index on any patch failure. */
static void mount_delta(layer_t *base, uint8_t *patch, size_t left)
{
   const uint8_t *p = patch;
   delta_header_t header;
   layer_t *l;
   delta_t *d = NULL;
   size_t pos = 0, capacity = 0, checked = 0;
   uint32_t base_crc = 0, crc = 0;
   if (left < sizeof(header))
      goto fail;
   memcpy(&header, p, sizeof(header));
   p += sizeof(header);
   left -= sizeof(header);
   if (header.magic != ZIP_DELTA_MAGIC || !header.length || header.length > ZIP_LIMIT)
      goto fail;
   if (base->mapping)
      filestream_prefetch(base->mapping, 0, base->length);
   if (!(d = (delta_t*)calloc(1, sizeof(*d))))
      goto fail;
   while (left >= sizeof(delta_record_t))
   {
      delta_record_t r;
      memcpy(&r, p, sizeof(r));
      p += sizeof(r);
      left -= sizeof(r);
      if (r.literal > left || r.literal > header.length - pos
            || r.offset > base->length || r.length > base->length - r.offset
            || r.length > header.length - pos - r.literal)
         goto fail;
      if (d->count + 2 > capacity)
      {
         delta_span_t *grown;
         capacity = capacity ? capacity * 2 : 16;
         if (capacity > SIZE_MAX / sizeof(*grown)
               || !(grown = (delta_span_t*)realloc(d->spans, capacity * sizeof(*grown))))
            goto fail;
         d->spans = grown;
      }
      if (r.literal)
      {
         crc = encoding_crc32(crc, p, r.literal);
         d->spans[d->count].data = p;
         pos += r.literal;
         d->spans[d->count++].end = pos;
         p += r.literal;
         left -= r.literal;
      }
      if (r.length)
      {
         const uint8_t *src = base->bytes + r.offset;
         size_t at = r.offset, end = at + r.length;
         /* A common prefix needs only one checksum. The base cursor
          * covers skipped bytes and never rewinds on reordered copies. */
         if (!pos && !at)
         {
            crc = encoding_crc32(0, src, r.length);
            base_crc = crc;
            checked = end;
         }
         else if (at >= checked && r.length >= 256 * 1024)
         {
            /* The same span follows two different prefixes. Advance
             * their CRC difference over its length and read it once.
             * Keep the direct path for small and overlapping spans. */
            if (at > checked)
               base_crc = encoding_crc32(base_crc, base->bytes + checked,
                     at - checked);
            base_crc = encoding_crc32_combine(base_crc ^ crc, 0, r.length);
            crc = encoding_crc32(crc, src, r.length);
            base_crc ^= crc;
            checked = end;
         }
         else
         {
            while (at < end)
            {
               size_t n = end - at < 65536 ? end - at : 65536;
               crc = encoding_crc32(crc, base->bytes + at, n);
               at += n;
               if (at > checked)
               {
                  base_crc = encoding_crc32(base_crc,
                        base->bytes + checked, at - checked);
                  checked = at;
               }
            }
         }
         d->spans[d->count].data = src;
         pos += r.length;
         d->spans[d->count++].end = pos;
      }
   }
   if (left || !pos || pos != header.length || crc != header.crc
         || header.base_crc != encoding_crc32(base_crc,
               base->bytes + checked, base->length - checked)
         || !(l = index_zip(base->root, NULL, pos, NULL, d)))
      goto fail;
   d->patch = patch;
   free(base->members);
   rzip_archive_close(base->zip);
   base->members = l->members;
   base->count = l->count;
   base->zip = l->zip;
   base->length = pos;
   base->delta = d;
   base->from_delta = true;
   base->crc = crc;
   base->crc_known = true;
   free(l);
   return;
fail:
   if (d)
      free(d->spans);
   free(d);
   free(patch);
}

#ifdef HAVE_THREADS
static void mount_delta_worker(void *data)
{
   pending_mount_t *p = (pending_mount_t*)data;
   mount_delta(p->base, p->patch, p->length);
}

static bool start_mount(layer_t *l, uint8_t *patch, size_t length)
{
   pending_mount_t *p = (pending_mount_t*)calloc(1, sizeof(*p));
   if (!p)
      return false;
   if ((p->lock = slock_new()))
   {
      p->base = l;
      p->patch = patch;
      p->length = length;
      retro_atomic_int_init(&p->ready, 0);
      if ((p->thread = sthread_create(mount_delta_worker, p)))
      {
         l->pending = p;
         return true;
      }
      slock_free(p->lock);
   }
   free(p);
   return false;
}
#endif

static int offset_cmp(const void *a, const void *b)
{
   uint64_t x = (*(const member_t *const*)a)->entry->data_off;
   uint64_t y = (*(const member_t *const*)b)->entry->data_off;
   return (x > y) - (x < y);
}

static size_t make_delta(layer_t *base, size_t size, layer_t *next,
      size_t len, uint8_t **out)
{
   size_t capacity = 0;
   size_t checked = 0, base_checked = 0;
   const size_t block = 65536;
   delta_header_t h = {0};
   member_t **order = NULL;
   size_t pos = 0, used = sizeof(h);
   unsigned i;
   /* Name order usually matches physical order in buildbot archives. */
   for (i = 1; i < next->count; i++)
      if (next->members[i - 1].entry->data_off > next->members[i].entry->data_off)
      {
         if (!(order = (member_t**)calloc(next->count, sizeof(*order))))
            return 0;
         for (i = 0; i < next->count; i++)
            order[i] = next->members + i;
         qsort(order, next->count, sizeof(*order), offset_cmp);
         break;
      }

   for (i = 0; pos < len; )
   {
      delta_record_t r = {0};
      size_t end = len;
      if (i < next->count)
      {
         const rzip_entry_t *e = order ? order[i]->entry : next->members[i].entry;
         unsigned j;
         const rzip_entry_t *b;
         i++;
         if (e->data_off < pos || e->data_off > len
               || e->csize > len - e->data_off || e->csize <= sizeof(r))
            continue;
         j = member_index(base->members, base->count, e->name, true);
         if (j == base->count)
            continue;
         b = rzip_archive_entry(base->zip, base->members[j].index);
         if (b->csize != e->csize
               || b->data_off > size || b->csize > size - b->data_off
               || memcmp(base->bytes + b->data_off, next->bytes + e->data_off, e->csize))
            continue;
         end = (size_t)e->data_off;
         r.offset = (uint32_t)b->data_off;
         r.length = (uint32_t)e->csize;
      }
      else
      {
         /* A few changed CRCs can leave almost the entire central
          * directory identical. Find another matching block at the
          * same distance from EOF, then extend it in both directions. */
         uint64_t cd = rzip_archive_directory_offset(next->zip);
         if (cd < len)
         {
            size_t at = pos > cd ? pos : (size_t)cd;
            if (len - at > size)
               at = len - size;
            for (; len - at >= 256; at += 256)
            {
               size_t off = size - (len - at);
               if (!memcmp(base->bytes + off, next->bytes + at, 256))
               {
                  end = at;
                  r.offset = (uint32_t)off;
                  r.length = 256;
                  break;
               }
            }
         }
      }
      if (r.length)
      {
         /* Keep contiguous runs together, including identical local
          * headers, descriptors and central directory records. */
         while (end - pos >= 1024 && r.offset >= 1024 &&
               !memcmp(base->bytes + r.offset - 1024, next->bytes + end - 1024, 1024))
         {
            end -= 1024;
            r.offset -= 1024;
            r.length += 1024;
         }
         while (end > pos && r.offset &&
               base->bytes[r.offset - 1] == next->bytes[end - 1])
         {
            end--;
            r.offset--;
            r.length++;
         }
         /* Advance both checksums over long matches while the compared
          * bytes are hot. Each cursor moves forward independently, even
          * when records were reordered. */
         while (size - r.offset - r.length >= block
               && len - end - r.length >= block
               && !memcmp(base->bytes + r.offset + r.length,
                  next->bytes + end + r.length, block))
         {
            size_t base_end, target_end;
            r.length += (uint32_t)block;
            base_end = r.offset + r.length;
            target_end = end + r.length;
            h.crc = encoding_crc32(h.crc, next->bytes + checked,
                  target_end - checked);
            checked = target_end;
            if (base_end > base_checked)
            {
               h.base_crc = encoding_crc32(h.base_crc, base->bytes + base_checked,
                     base_end - base_checked);
               base_checked = base_end;
            }
         }
         while (size - r.offset - r.length >= 1024 && len - end - r.length >= 1024 &&
               !memcmp(base->bytes + r.offset + r.length, next->bytes + end + r.length, 1024))
            r.length += 1024;
         while (r.offset + r.length < size && end + r.length < len &&
               base->bytes[r.offset + r.length] == next->bytes[end + r.length])
            r.length++;
      }
      r.literal = (uint32_t)(end - pos);
      if (used + sizeof(r) + r.literal > len / 2)
      {
         used = 0;
         break;
      }
      /* Grow with the literal data, not the size of the full bundle. */
      if (used + sizeof(r) + r.literal > capacity)
      {
         uint8_t *grown;
         capacity = (used + sizeof(r) + r.literal) * 2;
         if (capacity > len / 2)
            capacity = len / 2;
         if (!(grown = (uint8_t*)realloc(*out, capacity)))
         {
            used = 0;
            break;
         }
         *out = grown;
      }
      memcpy(*out + used, &r, sizeof(r));
      used += sizeof(r);
      memcpy(*out + used, next->bytes + pos, r.literal);
      used += r.literal;
      pos = end + r.length;
   }
   free(order);
   if (used)
   {
      h.magic = ZIP_DELTA_MAGIC;
      h.base_crc = encoding_crc32(h.base_crc, base->bytes + base_checked,
            size - base_checked);
      h.crc = encoding_crc32(h.crc, next->bytes + checked, len - checked);
      h.length = (uint32_t)len;
      next->crc = h.crc;
      next->crc_known = true;
      memcpy(*out, &h, sizeof(h));
   }
   return used;
}

static bool bundle_paths(const char *root, const char *name,
      char *path, char *delta)
{
   if (!root || !*root || strlen(root) + strlen(name) + 10 >= PATH_MAX_LENGTH)
      return false;
   fill_pathname_join_special(path, root, name, PATH_MAX_LENGTH);
   return *path && strlcpy(delta, path, PATH_MAX_LENGTH) < PATH_MAX_LENGTH
         && strlcat(delta, ".delta", PATH_MAX_LENGTH) < PATH_MAX_LENGTH;
}

static layer_t *open_base(const char *root, const char *path)
{
   int64_t size;
   void *bytes = NULL;
   RFILE *f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
         RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS |
         RETRO_VFS_FILE_ACCESS_HINT_IMPL_ARCHIVE);
   if (!f)
      return NULL;
   if (filestream_get_size(f) > ZIP_LIMIT)
   {
      filestream_close(f);
      return NULL;
   }
   bytes = (void*)filestream_get_mapped_ptr(f, &size);
   if (bytes)
      return index_zip(root, (uint8_t*)bytes, size, f, NULL);
   filestream_close(f);
   if (!filestream_read_file(path, &bytes, &size))
      return NULL;
   return index_zip(root, (uint8_t*)bytes, size, NULL, NULL);
}

void file_archive_mount(unsigned slot, const char *root, const char *name)
{
   char path[PATH_MAX_LENGTH], delta[PATH_MAX_LENGTH];
   void *patch = NULL;
   int64_t count;
   layer_t *l = NULL;
   if (slot >= 2)
      return;
   if (bundle_paths(root, name, path, delta)
         && (l = open_base(root, path))
         && filestream_read_file(delta, &patch, &count))
   {
#ifdef HAVE_THREADS
      if (l->length < 4 * 1024 * 1024 || !start_mount(l, (uint8_t*)patch, count))
#endif
         mount_delta(l, (uint8_t*)patch, count);
   }
   publish_layer(slot, l);
}

bool file_archive_mounted(unsigned slot)
{
   bool mounted;
   enter_layers();
   mounted = slot < 2 && mounts.layers[slot] != NULL;
   leave_layers();
   return mounted;
}

/* A validator is only a hint. Bind it to the request URL and the
 * reconstructed ZIP so a rollback or interrupted metadata write
 * cannot suppress the next download. */
typedef struct
{
   uint32_t source, crc;
   char tag[128];
} archive_validator_t;

bool file_archive_valid_tag(const char *s)
{
   if (!s || *s++ != '"')
      return false;
   while (*s && *s != '"')
   {
      unsigned char c = (unsigned char)*s++;
      if (c < 33 || c > 126)
         return false;
   }
   return *s == '"' && !s[1];
}

static layer_t *retain_slot(unsigned slot)
{
   layer_t *l;
   if (slot >= 2)
      return NULL;
   enter_layers();
   l = mounts.layers[slot];
   if (l)
      retro_atomic_fetch_add_int(&l->refs, 1);
   leave_layers();
#ifdef HAVE_THREADS
   if (l)
      finish_mount(l);
#endif
   return l;
}

/* Leave room for directory growth. Small bundles are cheaper as one
 * conditional GET. A larger-than-expected directory falls back to one. */
size_t file_archive_tail_size(unsigned slot)
{
   layer_t *l = retain_slot(slot);
   size_t n = 0;
   if (l)
   {
      uint64_t off = rzip_archive_directory_offset(l->zip);
      if (off < l->length)
      {
         n = l->length - (size_t)off;
         n += n / 8 + 16384;
         if (n > l->length / 2)
            n = 0;
      }
      drop_layer(l);
   }
   return n;
}

/* Most directories stay in place. Index only explicit directories,
 * and only if a name mismatch requires a search. The mounted file
 * index already covers every non-directory record. */
static member_t *plan_directories(layer_t *l, unsigned count)
{
   unsigned i, n = 0;
   member_t *dirs = (member_t*)calloc(count, sizeof(*dirs));
   if (!dirs)
      return NULL;
   for (i = 0; i < l->count + count; i++)
   {
      const rzip_entry_t *e = rzip_archive_metadata(l->zip, i);
      if (e->is_dir)
      {
         dirs[n].entry = e;
         dirs[n++].index = i;
      }
   }
   qsort(dirs, n, sizeof(*dirs), member_cmp);
   return dirs;
}

/* The buildbot writes the central directory in local record order.
 * Each reused record must fill the same space in the new layout. Local
 * timestamps and extra fields may remain those of the previous build.
 * Installation checks every decoded member against the new CRC. */
static bool reuse_record(layer_t *l, member_t **dirs, unsigned *next,
      const rzip_entry_t *e, size_t span, uint8_t *dst)
{
   unsigned i = *next;
   const rzip_entry_t *old = rzip_archive_metadata(l->zip, i);
   /* Follow central directory order even for unsorted archives.
    * Re-sync through the mounted index after insertions or moves. */
   if (!old || strcmp(old->name, e->name))
   {
      const member_t *lookup = l->members;
      unsigned count = l->count;
      if (e->is_dir)
      {
         count = rzip_archive_num_entries(l->zip) - count;
         if (!count || (!*dirs && !(*dirs = plan_directories(l, count))))
            return false;
         lookup = *dirs;
      }
      i = member_index(lookup, count, e->name, true);
      if (i == count)
         return false;
      old = lookup[i].entry;
      i = lookup[i].index;
   }
   *next = i + 1;
   if (old->crc != e->crc
         || old->size != e->size || old->csize != e->csize
         || old->method != e->method || old->flags != e->flags
         || old->local_off > l->length || span > l->length - old->local_off
         || !rzip_archive_record_matches(l->zip, i, old->local_off + span))
      return false;
   if (l->delta)
      return delta_read(l->delta, old->local_off, dst, span) == (int64_t)span;
   memcpy(dst, l->bytes + (size_t)old->local_off, span);
   return true;
}

bool file_archive_plan(unsigned slot, const uint8_t *tail, size_t len,
      size_t total, file_archive_plan_t *plan)
{
   layer_t *l;
   member_t *dirs = NULL;
   rzip_archive_t *zip = NULL;
   const rzip_entry_t *entries;
   uint64_t cd;
   unsigned i, n, files = 0, next = 0;
   size_t needed;
   bool ok = false;
   memset(plan, 0, sizeof(*plan));
   if (!tail || !len || len >= total || total > ZIP_LIMIT
         || !(l = retain_slot(slot)))
      return false;

   /* Parse only the downloaded suffix, before allocating the target. */
   if (rzip_archive_open_tail(&zip, tail, len, total))
      goto done;
   cd = rzip_archive_directory_offset(zip);
   n = rzip_archive_num_entries(zip);
   if (cd < total - len || cd >= total || !n)
      goto done;

   /* The ordered records cover [0, cd). Each byte is either
    * copied here, supplied by the suffix or a requested range. */
   if (!(plan->bytes = (uint8_t*)malloc(total)))
      goto done;
   plan->length = total;
   memcpy(plan->bytes + total - len, tail, len);
   entries = rzip_archive_metadata(zip, 0);
   for (i = 0; i < n; i++)
   {
      const rzip_entry_t *e = entries + i;
      uint64_t end = i + 1 == n ? cd : e[1].local_off;
      file_archive_range_t *r;
      if ((!i && e->local_off)
            || end > cd || e->local_off >= end || (e->flags & ~0x806u)
            || end - e->local_off < 30 || e->csize > end - e->local_off - 30)
         goto done;
      if (e->local_off < total - len
            && reuse_record(l, &dirs, &next, e, (size_t)(end - e->local_off),
               plan->bytes + (size_t)e->local_off))
      {
         if (!e->is_dir)
            files++;
         continue;
      }
      /* Reused records matched an exact name already validated at
       * mount. Check any other name before requesting its bytes. */
      if (!valid_member(e->name))
         goto done;
      /* Whole records inside the suffix have already arrived. */
      if (e->local_off >= total - len)
         continue;
      /* Fetch whole records, coalescing short intervening gaps. */
      if (plan->count && e->local_off - plan->ranges[plan->count - 1].end < 32768)
         r = &plan->ranges[plan->count - 1];
      else
      {
         if (plan->count == FILE_ARCHIVE_MAX_RANGES)
            goto done;
         r = &plan->ranges[plan->count++];
         r->start = (size_t)e->local_off;
      }
      r->end = end > total - len ? total - len : (size_t)end;
      /* Clear only the hole, leaving reused records in merged
       * ranges and the downloaded suffix intact. */
      memset(plan->bytes + (size_t)e->local_off, 0,
            r->end - (size_t)e->local_off);
   }
   needed = len;
   for (i = 0; i < plan->count; i++)
      needed += plan->ranges[i].end - plan->ranges[i].start;
   ok = files && needed < total - total / 4;
done:
   free(dirs);
   rzip_archive_close(zip);
   drop_layer(l);
   if (!ok)
   {
      free(plan->bytes);
      plan->bytes = NULL;
   }
   return ok;
}


bool file_archive_validator(unsigned slot, const char *root, const char *name,
      uint32_t source, char *tag, size_t capacity)
{
   char path[PATH_MAX_LENGTH], delta[PATH_MAX_LENGTH];
   archive_validator_t v;
   layer_t *l;
   RFILE *f;
   bool ok = false;
   if (slot >= 2 || !bundle_paths(root, name, path, delta)
         || !path_is_valid(path))
      return false;
   l = retain_slot(slot);
   if (!l)
      return false;
   if (l->from_delta && !path_is_valid(delta))
      goto done;
   normalize_path(path);
   if (strncmp(path, l->root, l->prefix) || path[l->prefix] != '/'
         || strcmp(path + l->prefix + 1, name))
      goto done;
   if (strlcat(path, ".etag", sizeof(path)) >= sizeof(path))
      goto done;
   f = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, 0);
   if (f)
   {
      ok = filestream_get_size(f) == sizeof(v)
         && filestream_read(f, &v, sizeof(v)) == sizeof(v)
         && v.source == source && !v.tag[sizeof(v.tag) - 1]
         && file_archive_valid_tag(v.tag)
         && v.crc == (l->crc_known ? l->crc : encoding_crc32(0, l->bytes, l->length))
         && strlcpy(tag, v.tag, capacity) < capacity;
      filestream_close(f);
   }
done:
   drop_layer(l);
   return ok;
}

typedef struct
{
   layer_t *layer;
   unsigned *order;
   retro_atomic_int_t next;
   retro_atomic_int_t failed;
} archive_check_t;

/* The incoming archive is memory-backed and unpublished. Only one
 * worker resolves and verifies each member. */
static void check_members(void *data)
{
   archive_check_t *check = (archive_check_t*)data;
   layer_t *l = check->layer;
   void *inflater = NULL;
   uint8_t *decoded = NULL;
   size_t capacity = 0;
   while (!retro_atomic_load_acquire_int(&check->failed))
   {
      unsigned i = (unsigned)retro_atomic_fetch_add_int(&check->next, 1);
      const uint8_t *stored;
      member_t *m;
      size_t n;
      if (i >= l->count)
         goto done;
      m = l->members + (check->order ? check->order[i] : i);
      stored = rzip_archive_entry_view(l->zip, m->index, &n);
      if (stored)
      {
         if (encoding_crc32(0, stored, n) != m->entry->crc)
            break;
         m->state.verified = true;
      }
      else
      {
         /* Verification never publishes these bytes. Reuse the largest
          * buffer seen by this worker, within verify_members' budget. */
         if (!decoded || capacity < m->entry->size)
         {
            free(decoded);
            /* Most controller profiles fit in one page. */
            capacity = m->entry->size < 4096 ? 4096 : (size_t)m->entry->size;
            if (!(decoded = (uint8_t*)malloc(capacity)))
               break;
         }
         if (rzip_archive_extract_into_reuse(l->zip, m->index,
                  decoded, capacity, &n, &inflater))
            break;
      }
   }
   retro_atomic_store_release_int(&check->failed, 1);
done:
   rinflate_free(inflater);
   free(decoded);
}

static bool verify_members(layer_t *l)
{
   archive_check_t check;
#ifdef HAVE_THREADS
   sthread_t *threads[7];
   unsigned spawned = 0;
#endif
   check.layer = l;
   check.order = NULL;
   retro_atomic_int_init(&check.next, 0);
   retro_atomic_int_init(&check.failed, 0);
#ifdef HAVE_THREADS
   if (l->length >= 256 * 1024 && l->count >= 16)
   {
      unsigned i, workers = cpu_features_get_core_amount();
      if (workers > 8)
         workers = 8;
      /* Limit simultaneous decoded buffers to 64 MiB. A single larger
       * member still gets the same serial path as before. */
      for (i = 0; i < l->count && workers > 1; i++)
      {
         const rzip_entry_t *e = l->members[i].entry;
         if (e->method == RZIP_METHOD_DEFLATE)
            while (workers > 1 && e->size * workers > 64 * 1024 * 1024)
               workers--;
      }
      /* Start large fonts and backgrounds early so a single late
       * inflate does not keep the other workers idle. */
      if (workers > 1)
         check.order = (unsigned*)calloc(l->count, sizeof(unsigned));
      if (check.order)
      {
         unsigned front = 0, back = l->count;
         for (i = 0; i < l->count; i++)
            check.order[l->members[i].entry->size >= 256 * 1024
                  ? front++ : --back] = i;
      }
      while (spawned + 1 < workers)
      {
         sthread_t *thread = sthread_create(check_members, &check);
         if (!thread)
            break;
         threads[spawned++] = thread;
      }
   }
#endif
   check_members(&check);
#ifdef HAVE_THREADS
   while (spawned)
      sthread_join(threads[--spawned]);
   free(check.order);
#endif
   return !retro_atomic_load_acquire_int(&check.failed);
}

bool file_archive_install_take(unsigned slot, const char *root, const char *name,
      uint8_t *data, size_t len, uint32_t source, const char *etag)
{
   char path[PATH_MAX_LENGTH], delta[PATH_MAX_LENGTH];
   layer_t *base;
   uint8_t *buf = NULL;
   layer_t *next;
   bool ok = false;
   if (slot >= 2 || !data || len < 32 || len > ZIP_LIMIT
         || !bundle_paths(root, name, path, delta))
   {
      free(data);
      return false;
   }
   if (!(next = index_zip(root, data, len, NULL, NULL)))
      return false;
   /* Check payload CRCs before replacing a usable installation. */
   if (!verify_members(next) || !path_mkdir(root))
      goto done;
   if ((base = open_base(root, path)))
   {
      size_t n;
      if (base->length == len && !memcmp(base->bytes, data, len))
      {
         drop_layer(base);
         ok = !path_is_valid(delta) || filestream_delete(delta) == 0;
         goto done;
      }
      n = make_delta(base, base->length, next, len, &buf);
      drop_layer(base);
      if (n)
      {
         ok = filestream_matches_buf(delta, buf, n)
               || filestream_write_file_atomic(delta, buf, n);
         next->from_delta = ok;
         goto done;
      }
   }
   ok = filestream_write_file_atomic(path, data, len);
   if (ok && path_is_valid(delta))
      filestream_delete(delta);
done:
   free(buf);
   if (ok)
   {
      if (file_archive_valid_tag(etag) && strlcat(path, ".etag", sizeof(path)) < sizeof(path))
      {
         archive_validator_t v = {0};
         if (strlcpy(v.tag, etag, sizeof(v.tag)) < sizeof(v.tag))
         {
            v.source = source;
            if (!next->crc_known)
            {
               next->crc = encoding_crc32(0, data, len);
               next->crc_known = true;
            }
            v.crc = next->crc;
            if (!filestream_matches_buf(path, &v, sizeof(v)))
               filestream_write_file_atomic(path, &v, sizeof(v));
         }
      }
      publish_layer(slot, next);
   }
   else
      drop_layer(next);
   return ok;
}
#endif
