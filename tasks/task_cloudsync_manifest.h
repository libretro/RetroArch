#ifndef TASK_CLOUDSYNC_MANIFEST_H
#define TASK_CLOUDSYNC_MANIFEST_H

#include <stdio.h>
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
   /* What it came to be from: cloud_manifest_succeed() */
   char *was;
   /* This device's file as it was when it had this hash; no @mtime, no
    * telling */
   int64_t bytes;
   int64_t mtime;
};

typedef struct cloud_manifest
{
   struct cloud_file *list;
   size_t size;
   size_t capacity;
   /* The member being parsed: a CLOUD_MANIFEST_MEMBER_* */
   unsigned char parsing;
   /* It is not all there for want of memory */
   bool no_memory;
} cloud_manifest_t;

enum
{
   CLOUD_MANIFEST_MEMBER_HASH = 0,
   CLOUD_MANIFEST_MEMBER_KEY,
   CLOUD_MANIFEST_MEMBER_VERSION,
   CLOUD_MANIFEST_MEMBER_WAS,
   CLOUD_MANIFEST_MEMBER_STAT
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
   free(row->was);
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

/* A file's line: how many times it was replaced or deleted since that was
 * first kept, and the start of the hash of each it was before, the last
 * first, "-" for none and "?" for one unknown: "3 0cc175b9 92eb5ffe -". Two devices that replaced
 * the same one at the same time have written the same number after the
 * same file, and what is on the server has not been the other's. Not
 * every server can refuse the second, and this tells. */
#define CLOUD_MANIFEST_WAS_FILES 8
#define CLOUD_MANIFEST_WAS_SIZE  (10 + CLOUD_MANIFEST_WAS_FILES * 9 + 1)

/* As much of @hash as a line has, into @s (9 bytes) */
static INLINE void cloud_manifest_was_name(char *s, const char *hash)
{
   size_t i;
   for (i = 0; hash && i < 8; i++)
   {
      char c = hash[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
         break;
      s[i] = c;
   }
   if (!hash || !i)
      s[i = 0] = '-', i = 1;
   s[i] = '\0';
}

/* The number @was starts with, 0 for none, and the first file after it */
static INLINE unsigned long cloud_manifest_was_number(const char *was,
      const char **files)
{
   char         *end = NULL;
   unsigned long n   = was && *was >= '1' && *was <= '9' ? strtoul(was, &end, 10) : 0;
   if (!n || n > 999999999ul || *end != ' ')
      return 0;
   *files = end + 1;
   return n;
}

/* The line of the file of @hash that takes the place of @row, NULL for
 * none, into @s of CLOUD_MANIFEST_WAS_SIZE */
static INLINE void cloud_manifest_succeed(char *s, const struct cloud_file *row,
      const char *hash)
{
   const char   *files = NULL;
   unsigned long n     = row ? cloud_manifest_was_number(row->was, &files) : 0;
   size_t        len, room;
   char          name[9];

   s[0] = '\0';
   if (row && !strcmp(row->hash ? row->hash : "", hash ? hash : ""))
   {
      /* The same one, sent again */
      if (n && strlen(row->was) < CLOUD_MANIFEST_WAS_SIZE)
         strcpy(s, row->was);
      return;
   }
   if (n == 999999999ul)
      n = 0;
   cloud_manifest_was_name(name, row ? row->hash : NULL);
   /* Deleted, by a build that does not say what it was */
   if (row && !n && (!row->hash || !*row->hash))
      *name = '?';
   len  = (size_t)sprintf(s, "%lu %s", n + 1, name);
   /* All but the oldest */
   for (room = CLOUD_MANIFEST_WAS_FILES - 1; n && room && *files; room--)
   {
      size_t i = strcspn(files, " ");
      if (!i || i > 8)
         break;
      s[len++] = ' ';
      memcpy(s + len, files, i);
      len     += i;
      files   += i + (files[i] ? 1 : 0);
   }
   s[len] = '\0';
}

/* Cuts @was down to what this device keeps of its own file's: the number
 * and the one before */
static INLINE void cloud_manifest_own(char *was)
{
   size_t len = strcspn(was, " ");
   if (was[len])
      was[len + 1 + strcspn(was + len + 1, " ")] = '\0';
}

/* Whether the file of @hash, whose line begins as @mine, was replaced on
 * the server by one whose @theirs says that it came in the same place, or
 * after another that did; or that says all there was since there was none,
 * and not this */
static INLINE bool cloud_manifest_skipped(const char *mine, const char *hash,
      const char *theirs)
{
   const char   *my_files = NULL, *files = NULL;
   unsigned long n = cloud_manifest_was_number(mine, &my_files);
   unsigned long m = cloud_manifest_was_number(theirs, &files);
   const char   *after = NULL;
   size_t        len;
   char          name[9];

   if (!n || !m)
      return false;
   cloud_manifest_was_name(name, hash);
   len = strlen(name);
   if (m <= CLOUD_MANIFEST_WAS_FILES)
   {
      const char   *file = files;
      unsigned long told = 0;
      bool          none = false;
      while (*file)
      {
         size_t i = strcspn(file, " ");
         if (i == len && !strncmp(file, name, len))
            return false;
         none  = i == 1 && *file == '-';
         told++;
         file += i + (file[i] ? 1 : 0);
      }
      if (none && told == m)
         return true;
   }
   if (m < n || m - n >= CLOUD_MANIFEST_WAS_FILES)
      return false;
   for (; m > n; m--)
   {
      after = files;
      files = strchr(files, ' ');
      if (!files)
         return false;
      files++;
   }
   len = strcspn(my_files, " ");
   if (!len || len != strcspn(files, " ") || strncmp(files, my_files, len))
      return false;
   if (!after)
      return true;
   len = strlen(name);
   return len != strcspn(after, " ") || strncmp(after, name, len);
}

/* Whether the server's @row is the very one that this device's file, whose
 * line begins as @mine, took the place of: the manifest that said so was
 * itself replaced by one that did not know. One without a line may have
 * been written since by a build that keeps none, which is taken for that
 * only where nothing is deleted. */
static INLINE bool cloud_manifest_undone(const char *mine,
      const struct cloud_file *row)
{
   const char   *my_files = NULL, *files = NULL;
   unsigned long n = cloud_manifest_was_number(mine, &my_files);
   unsigned long m = cloud_manifest_was_number(row->was, &files);
   size_t        len;
   char          name[9];

   if (!n || m != n - 1 || (!m && *my_files == '-'))
      return false;
   cloud_manifest_was_name(name, row->hash);
   len = strlen(name);
   return len == strcspn(my_files, " ") && !strncmp(my_files, name, len);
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

/* The first entry of the sorted @m whose key is not before @needle */
static INLINE size_t cloud_manifest_place(const cloud_manifest_t *m,
      const char *needle)
{
   size_t from = 0, to = m->size;
   while (from < to)
   {
      size_t at = from + (to - from) / 2;
      if (m->list[at].key && strcasecmp(m->list[at].key, needle) < 0)
         from = at + 1;
      else
         to = at;
   }
   return from;
}

/* The entry of the sorted @m whose key is @needle, as
 * cloud_manifest_compare() has it. One that only contains it is another
 * file's: "a.state1" is not "a.state". */
static INLINE bool cloud_manifest_search(const cloud_manifest_t *m,
      const char *needle, size_t *idx)
{
   size_t i;
   if (!m || !needle)
      return false;
   i = cloud_manifest_place(m, needle);
   if (i >= m->size || !m->list[i].key || strcasecmp(m->list[i].key, needle))
      return false;
   *idx = i;
   return true;
}

/* The same, as the entry */
static INLINE struct cloud_file *cloud_manifest_find(const cloud_manifest_t *m,
      const char *needle)
{
   size_t i;
   return cloud_manifest_search(m, needle, &i) ? &m->list[i] : NULL;
}
#endif
