#ifndef TASK_CLOUDSYNC_MANIFEST_H
#define TASK_CLOUDSYNC_MANIFEST_H

#include <stdlib.h>
#include <string.h>
#include <compat/posix_string.h>
#include <retro_inline.h>
#include <boolean.h>

struct cloud_file
{
   char *path;
   char *key;
   char *hash;
   /* The file's version on the server as its driver names it, in a server
    * manifest; an empty one is known not to be had. */
   char *version;
};

typedef struct cloud_manifest
{
   struct cloud_file *list;
   size_t size;
   size_t capacity;
   /* The member being parsed: a CLOUD_MANIFEST_MEMBER_* */
   unsigned char parsing;
} cloud_manifest_t;

enum
{
   CLOUD_MANIFEST_MEMBER_HASH = 0,
   CLOUD_MANIFEST_MEMBER_KEY,
   CLOUD_MANIFEST_MEMBER_VERSION
};

static INLINE struct cloud_file *cloud_manifest_push(cloud_manifest_t *m)
{
   struct cloud_file *row;
   if (m->size == m->capacity)
   {
      size_t cap = m->capacity ? m->capacity * 2 : 16;
      if (cap <= m->capacity || cap > (size_t)-1 / sizeof(*row))
         return NULL;
      row = (struct cloud_file*)realloc(m->list, cap * sizeof(*row));
      if (!row)
         return NULL;
      m->list = row;
      m->capacity = cap;
   }
   row = &m->list[m->size++];
   memset(row, 0, sizeof(*row));
   return row;
}

static INLINE void cloud_manifest_pop(cloud_manifest_t *m)
{
   struct cloud_file *row = &m->list[--m->size];
   free(row->path);
   free(row->key);
   free(row->hash);
   free(row->version);
}

static INLINE bool cloud_manifest_append(cloud_manifest_t *m,
      const char *path, const char *key, const char *hash)
{
   struct cloud_file *row = cloud_manifest_push(m);
   if (!row)
      return false;
   if ((path && !(row->path = strdup(path))) ||
       (key && !(row->key = strdup(key))) ||
       (hash && !(row->hash = strdup(hash))))
   {
      cloud_manifest_pop(m);
      return false;
   }
   return true;
}

/* As cloud_manifest_append(), with the file's version on the server */
static INLINE bool cloud_manifest_append_version(cloud_manifest_t *m,
      const char *key, const char *hash, const char *version)
{
   if (!cloud_manifest_append(m, NULL, key, hash))
      return false;
   if (version && !(m->list[m->size - 1].version = strdup(version)))
   {
      cloud_manifest_pop(m);
      return false;
   }
   return true;
}

static INLINE void cloud_manifest_free(cloud_manifest_t *m)
{
   if (!m)
      return;
   while (m->size)
      cloud_manifest_pop(m);
   free(m->list);
   free(m);
}

static int cloud_manifest_compare(const void *a, const void *b)
{
   const struct cloud_file *left  = (const struct cloud_file*)a;
   const struct cloud_file *right = (const struct cloud_file*)b;
   if (!left || !left->key)
      return right && right->key ? 1 : 0;
   if (!right || !right->key)
      return -1;
   return strcasecmp(left->key, right->key);
}

static INLINE void cloud_manifest_sort(cloud_manifest_t *m)
{
   if (m && m->size > 1)
      qsort(m->list, m->size, sizeof(*m->list), cloud_manifest_compare);
}

/* The entry whose key is @needle, as cloud_manifest_compare() has it. One
 * that only contains it is another file's: "a.state1" is not "a.state". */
static INLINE bool cloud_manifest_search(const cloud_manifest_t *m,
      const char *needle, size_t *idx)
{
   size_t i;
   if (!m || !needle)
      return false;
   for (i = 0; i < m->size; i++)
      if (m->list[i].key && !strcasecmp(m->list[i].key, needle))
      {
         *idx = i;
         return true;
      }
   return false;
}

/* The same in a sorted manifest */
static INLINE struct cloud_file *cloud_manifest_find(const cloud_manifest_t *m,
      const char *needle)
{
   struct cloud_file key;
   if (!m || !m->size || !needle)
      return NULL;
   key.key = (char*)needle;
   return (struct cloud_file*)bsearch(&key, m->list, m->size,
         sizeof(*m->list), cloud_manifest_compare);
}
#endif
