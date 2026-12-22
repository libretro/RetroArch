#ifndef TASK_CLOUDSYNC_MANIFEST_H
#define TASK_CLOUDSYNC_MANIFEST_H

#include <stdlib.h>
#include <string.h>
#include <compat/posix_string.h>
#include <compat/strcasestr.h>
#include <retro_inline.h>
#include <boolean.h>

struct cloud_file
{
   char *path;
   char *key;
   char *hash;
};

typedef struct cloud_manifest
{
   struct cloud_file *list;
   size_t size;
   size_t capacity;
   bool parsing_key;
} cloud_manifest_t;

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

static INLINE bool cloud_manifest_search(const cloud_manifest_t *m,
      const char *needle, size_t *idx)
{
   size_t i, len;
   bool found = false;
   if (!m || !needle)
      return false;
   len = strlen(needle);
   for (i = 0; i < m->size; i++)
   {
      const char *key = m->list[i].key ? m->list[i].key : m->list[i].path;
      const char *match;
      if (!key || !(match = compat_strcasestr_len(key, needle, len)))
         continue;
      if (match == key || !found)
         *idx = i;
      if (match == key)
         return true;
      found = true;
   }
   return found;
}
#endif
