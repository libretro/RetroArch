/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (dir_list.c).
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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <ctype.h>

#if defined(_WIN32) && defined(_XBOX)
#include <xtl.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

#include <lists/dir_list.h>
#include <string/stdstring.h>
#include <file/file_path.h>

#include <compat/strl.h>
#include <retro_dirent.h>

#include <retro_miscellaneous.h>
#include <retro_endianness.h>
#ifdef __MACH__
#include <TargetConditionals.h>
#endif

/* Case-insensitive compare of at most n characters. Kept local rather
 * than calling strcasecmp/strncasecmp, which strict feature profiles
 * on older libcs and MSVC do not declare. */
static int dir_list_casecmp(const char *s1, const char *s2, size_t n)
{
   for (; n; n--)
   {
      int c1 = (unsigned char)*s1;
      int c2 = (unsigned char)*s2;
      /* Equal bytes fold equal: only a difference needs tolower(), so
       * the folder path every entry of a listing starts with costs a
       * byte compare a character, not two library calls */
      if (c1 != c2)
      {
         c1 = tolower(c1);
         c2 = tolower(c2);
         if (c1 != c2)
            return c1 - c2;
      }
      else if (c1 == '\0')
         return 0;
      s1++;
      s2++;
   }
   return 0;
}

int dir_paths_compare_name(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   return dir_list_casecmp(a->name, b->name, (size_t)-1);
}

static bool dir_list_is_separator(char c)
{
#ifdef _WIN32
   return c == '/' || c == '\\';
#else
   return c == '/';
#endif
}

/* Only dots in the final component can start an extension. */
static size_t dir_list_stem_len(const char *path, size_t len)
{
   size_t i = len;
   while (i)
   {
      char c = path[--i];
      if (c == '.')
         return i;
      if (dir_list_is_separator(c))
         break;
   }
   return len;
}

/* A dot ends the stem only if no later dot or separator follows. */
static bool dir_list_extension_tail(const char *s)
{
   for (; *s; s++)
      if (*s == '.' || dir_list_is_separator(*s))
         return false;
   return true;
}

int dir_list_compare_paths(const char *x, const char *y, bool ignore_ext)
{
   size_t i = 0, start = 0;
   int rv;

   if (!ignore_ext)
      return dir_list_casecmp(x, y, (size_t)-1);

   /* A mismatch before the first dot in a component decides the
    * order immediately. Otherwise the last shared dot might end
    * either stem, so check for later dots or separators. */
   for (;; i++)
   {
      int cx = (unsigned char)x[i];
      int cy = (unsigned char)y[i];
      if (cx != cy)
      {
         if (cx == '.' || cy == '.')
            break;
         /* Both bytes below 0x40 (e.g. digits) need no case folding. */
         if (!start && (cx | cy) < 0x40)
            return cx - cy;
         rv = tolower(cx) - tolower(cy);
         if (rv)
         {
            if (!start)
               return rv;
            break;
         }
      }
      else if (!cx)
         return 0;
      else if (cx == '.')
         start = i + 1;
      else if (dir_list_is_separator(cx))
         start = 0;
   }
   x += i;
   y += i;
   if (start)
   {
      bool end_x = dir_list_extension_tail(x);
      bool end_y = dir_list_extension_tail(y);
      if (end_x || end_y)
         return (int)end_y - (int)end_x;
   }
   if (*x == '.' && dir_list_extension_tail(x + 1))
      return *y ? -1 : 0;
   if (*y == '.' && dir_list_extension_tail(y + 1))
      return *x ? 1 : 0;
   return tolower((unsigned char)*x) - tolower((unsigned char)*y);
}

static int qstrcmp_plain_noext(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   return dir_list_compare_paths(a->name, b->name, true);
}

static int qstrcmp_dir(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   int a_type = a->type;
   int b_type = b->type;

   /* Sort directories before files. */
   if (a_type != b_type)
      return b_type - a_type;
   return dir_paths_compare_name(a, b);
}

static int qstrcmp_dir_noext(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   int a_type = a->type;
   int b_type = b->type;

   /* Sort directories before files. */
   if (a_type != b_type)
      return b_type - a_type;
   return qstrcmp_plain_noext(a, b);
}

/**
 * dir_paths_sort_cmp:
 * @dir_first  : sort directories before files?
 * @ignore_ext : ignore file extensions when comparing?
 *
 * The exact comparator dir_paths_sort() / dir_paths_sort_ignore_ext()
 * order a listing with, for callers that need to apply the same
 * ordering through a different sorting strategy (e.g. an
 * incremental sort under a time budget).  Operates on
 * struct dir_listing_entry.
 **/
dir_list_sort_cmp_t dir_paths_sort_cmp(bool dir_first, bool ignore_ext)
{
   if (ignore_ext)
      return dir_first ? qstrcmp_dir_noext : qstrcmp_plain_noext;
   return dir_first ? qstrcmp_dir : dir_paths_compare_name;
}

struct dir_listing_block
{
   struct dir_listing_block *next;
};

void dir_listing_clear(struct dir_listing *list)
{
   free(list->entries);
   while (list->blocks)
   {
      struct dir_listing_block *block = list->blocks;
      list->blocks = block->next;
      free(block);
   }
   memset(list, 0, sizeof(*list));
}

void dir_listing_free(struct dir_listing *list)
{
   if (list)
   {
      dir_listing_clear(list);
      free(list);
   }
}

/* Row descriptors may move during growth and sorting. Slabs keep every
 * published name at the same address until the listing is cleared. */
static INLINE char *dir_listing_add_name(struct dir_listing *list,
      size_t len, int type)
{
   struct dir_listing_entry *entry;
   char *name;
   if (len >= (size_t)-1 - sizeof(struct dir_listing_block))
      return NULL;
   if (list->size == list->capacity)
   {
      size_t capacity = list->capacity ? list->capacity * 2 : 8;
      if (list->capacity > (size_t)-1 / sizeof(*entry) / 2)
         return NULL;
      entry = (struct dir_listing_entry*)realloc(list->entries, capacity * sizeof(*entry));
      if (!entry)
         return NULL;
      list->entries = entry;
      list->capacity = capacity;
   }
   if (list->available <= len)
   {
      struct dir_listing_block *block;
      /* Grow name blocks with the row table up to 16 KiB. Keep
       * published pointers stable while amortizing large scans. */
      size_t bytes = list->capacity < 256 ? list->capacity * 64 : 16384;
      if (bytes <= len)
         bytes = len + 1;
      if (!(block = (struct dir_listing_block*)malloc(sizeof(*block) + bytes)))
      {
         size_t fallback = len < 4096 ? 4096 : len + 1;
         if (bytes <= fallback)
            return NULL;
         bytes = fallback;
         if (!(block = (struct dir_listing_block*)malloc(sizeof(*block) + bytes)))
            return NULL;
      }
      block->next     = list->blocks;
      list->blocks    = block;
      list->next_name = (char*)(block + 1);
      list->available = bytes;
   }
   name              = list->next_name;
   name[len]         = 0;
   list->next_name  += len + 1;
   list->available  -= len + 1;
   entry             = &list->entries[list->size++];
   entry->name       = name;
   entry->type       = type;
   entry->has_stat   = false;
   entry->stat_value = 0;
   return name;
}

bool dir_listing_add(struct dir_listing *list, const char *path,
      size_t len, int type)
{
   char *name = dir_listing_add_name(list, len, type);
   if (!name)
      return false;
   memcpy(name, path, len);
   return true;
}

size_t dir_paths_sort_shift(struct dir_listing *list)
{
   size_t i, len = 0;
   const char *first;

   if (!list || list->size < 2 || !(first = list->entries[0].name))
      return 0;
   /* The first entry's folder, up to and including its last
    * separator */
   for (i = 0; first[i]; i++)
      if (dir_list_is_separator(first[i]))
         len = i + 1;
   for (i = 1; i < list->size && len; i++)
   {
      const char *s = list->entries[i].name;
      size_t j      = 0;
      if (!s)
         return 0;
      /* Most entries share the entire folder prefix. */
      if (!strncmp(s, first, len))
         continue;
      while (j < len && s[j] == first[j])
         j++;
      /* Back to the last separator both share. */
      while (j && !dir_list_is_separator(first[j - 1]))
         j--;
      len = j;
   }
   if (len)
      for (i = 0; i < list->size; i++)
         list->entries[i].name += len;
   return len;
}

void dir_paths_sort_unshift(struct dir_listing *list, size_t shift)
{
   size_t i;
   if (list && shift)
      for (i = 0; i < list->size; i++)
         list->entries[i].name -= shift;
}

/* Store the original pointer immediately before each folded string.
 * Only dual-purpose keys need a stem length before the pointer.
 * Round each record to pointer width for aligned key comparisons. */
static size_t dir_list_sort_key_stem(const char *key)
{
   size_t len;
   memcpy(&len, key - sizeof(char*) - sizeof(len), sizeof(len));
   return len;
}

enum dir_list_key_mode
{
   DIR_LIST_KEY_BOTH,
   DIR_LIST_KEY_FULL,
   DIR_LIST_KEY_STEM
};

struct dir_list_sort_keys
{
   char *rec;                /* where the next key goes */
   size_t filled;            /* entries keyed, from the first */
   enum dir_list_key_mode mode;
   unsigned char fold[256];
};

#define DIR_LIST_KEY_BYTES(len) (((len) / sizeof(char*) + 1) * sizeof(char*))
/* Entries keyed between budget checks */
#define DIR_LIST_SORT_KEY_BATCH 64

static dir_list_sort_keys_t *dir_list_sort_keys_alloc(struct dir_listing *list,
      enum dir_list_key_mode mode, size_t skip, void *local, size_t capacity)
{
   size_t header = sizeof(char*) + (mode == DIR_LIST_KEY_BOTH ? sizeof(size_t) : 0);
   size_t i, total;
   dir_list_sort_keys_t *keys;

   if (!list || list->size < 2 || list->size > (size_t)-1 / header)
      return NULL;
   total = list->size * header;
   for (i = 0; i < list->size; i++)
   {
      size_t rlen;
      if (!list->entries[i].name)
         return NULL;
      rlen = DIR_LIST_KEY_BYTES(strlen(list->entries[i].name + skip));
      if (total > (size_t)-1 - rlen)
         return NULL;
      total += rlen;
   }
   if (total > (size_t)-1 - sizeof(*keys))
      return NULL;
   keys = sizeof(*keys) + total <= capacity ? (dir_list_sort_keys_t*)local
      : (dir_list_sort_keys_t*)malloc(sizeof(*keys) + total);
   if (!keys)
      return NULL;
   keys->mode   = mode;
   keys->rec    = (char*)(keys + 1);
   keys->filled = 0;
   /* Folded as dir_list_casecmp() folds a differing byte */
   for (i = 0; i < 256; i++)
      keys->fold[i] = (unsigned char)tolower((int)i);
   return keys;
}

dir_list_sort_keys_t *dir_paths_sort_keys_new(struct dir_listing *list)
{
   return dir_list_sort_keys_alloc(list, DIR_LIST_KEY_BOTH, 0, NULL, 0);
}

dir_list_sort_keys_t *dir_paths_sort_keys_new_for_sort(struct dir_listing *list,
      bool ignore_ext)
{
   return dir_list_sort_keys_alloc(list,
         ignore_ext ? DIR_LIST_KEY_STEM : DIR_LIST_KEY_FULL, 0, NULL, 0);
}

static bool dir_list_sort_keys_fill_internal(struct dir_listing *list,
      dir_list_sort_keys_t *keys, bool (*budget_cb)(void *ud), void *ud,
      enum dir_list_key_mode mode, size_t skip)
{
   size_t i;
   if (!list || !keys)
      return true;
   for (i = keys->filled; i < list->size; i++)
   {
      char *data = list->entries[i].name + skip;
      char *key  = keys->rec + sizeof(data)
            + (mode == DIR_LIST_KEY_BOTH ? sizeof(size_t) : 0);
      size_t j;
      if (     budget_cb
            && i > keys->filled
            && (i - keys->filled) % DIR_LIST_SORT_KEY_BATCH == 0
            && !budget_cb(ud))
      {
         keys->filled = i;
         return false;
      }
      memset(key, 0, sizeof(uint32_t));
      for (j = 0; data[j]; j++)
         key[j] = (char)keys->fold[(unsigned char)data[j]];
      key[j]     = '\0';
      memcpy(key - sizeof(data), &list->entries[i].name, sizeof(data));
      if (mode == DIR_LIST_KEY_BOTH)
      {
         size_t stem = dir_list_stem_len(data, j);
         memcpy(keys->rec, &stem, sizeof(stem));
      }
      else if (mode == DIR_LIST_KEY_STEM)
      {
         size_t stem = dir_list_stem_len(data, j);
         if (stem < sizeof(uint32_t))
            memset(key + stem, 0, sizeof(uint32_t) - stem);
         else
            key[stem] = 0;
      }
      list->entries[i].name = key;
      keys->rec = key + DIR_LIST_KEY_BYTES(j);
   }
   keys->filled = list->size;
   return true;
}

bool dir_paths_sort_keys_fill(struct dir_listing *list,
      dir_list_sort_keys_t *keys, bool (*budget_cb)(void *ud), void *ud)
{
   return dir_list_sort_keys_fill_internal(list, keys, budget_cb, ud,
         keys ? keys->mode : DIR_LIST_KEY_BOTH, 0);
}

static void dir_list_sort_keys_restore(struct dir_listing *list,
      dir_list_sort_keys_t *keys)
{
   size_t i;
   if (!keys)
      return;
   /* Keyed in part: the first ones, still in their places. Keyed
    * whole: all, in whatever order the sort has left them. */
   if (list)
      for (i = 0; i < keys->filled && i < list->size; i++)
      {
         const char *key = list->entries[i].name;
         memcpy(&list->entries[i].name, key - sizeof(char*), sizeof(char*));
      }
}

void dir_paths_sort_keys_free(struct dir_listing *list, dir_list_sort_keys_t *keys)
{
   dir_list_sort_keys_restore(list, keys);
   free(keys);
}

/* Keys shorter than four bytes are zero-padded during folding.
 * Big-endian order compares the leading bytes just like strcmp. */
static INLINE int dir_list_key_compare(const char *a, const char *b)
{
   uint32_t x, y;
   memcpy(&x, a, sizeof(x));
   memcpy(&y, b, sizeof(y));
   x = swap_if_little32(x);
   y = swap_if_little32(y);
   if (x != y)
      return x < y ? -1 : 1;
   return a[3] ? strcmp(a + 4, b + 4) : 0;
}

static int qstrcmp_key_short(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   return dir_list_key_compare(a->name, b->name);
}

static int qstrcmp_key_noext(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   size_t la = dir_list_sort_key_stem(a->name);
   size_t lb = dir_list_sort_key_stem(b->name);
   int rv    = memcmp(a->name, b->name, la < lb ? la : lb);
   if (rv != 0)
      return rv;
   if (la != lb)
      return (la < lb) ? -1 : 1;
   return 0;
}

static int qstrcmp_key_dir_short(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   if (a->type != b->type)
      return b->type - a->type;
   return dir_list_key_compare(a->name, b->name);
}

static int qstrcmp_key_dir_noext(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   if (a->type != b->type)
      return b->type - a->type;
   return qstrcmp_key_noext(a, b);
}

/* Incremental keys retain the complete name, including any shared
 * title prefix, so let strcmp handle long equal runs directly. */
static int qstrcmp_key(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   return strcmp(a->name, b->name);
}

static int qstrcmp_key_dir(const void *a_, const void *b_)
{
   const struct dir_listing_entry *a = (const struct dir_listing_entry*)a_;
   const struct dir_listing_entry *b = (const struct dir_listing_entry*)b_;
   if (a->type != b->type)
      return b->type - a->type;
   return strcmp(a->name, b->name);
}

dir_list_sort_cmp_t dir_paths_sort_keys_cmp(bool dir_first, bool ignore_ext)
{
   if (ignore_ext)
      return dir_first ? qstrcmp_key_dir_noext : qstrcmp_key_noext;
   return dir_first ? qstrcmp_key_dir : qstrcmp_key;
}

/* qsort() through the keys when they can be had, else as before */
static void dir_list_sort_by(struct dir_listing *list, bool dir_first,
      bool ignore_ext)
{
   union { dir_list_sort_keys_t align; unsigned char bytes[1024]; } local;
   void *scratch = local.bytes;
   size_t scratch_size = sizeof(local.bytes);
   size_t shift = dir_paths_sort_shift(list);
   size_t skip = 0;
   const char *first;
   dir_list_sort_cmp_t cmp = dir_paths_sort_cmp(dir_first, ignore_ext);
   dir_list_sort_keys_t *keys;
   size_t i;

   /* Avoid allocating folded keys for strictly ordered listings.
    * Keep qsort's handling of ties, including equal stems. */
   for (i = 1; i < list->size; i++)
      if (cmp(&list->entries[i - 1], &list->entries[i]) >= 0)
         break;
   if (i >= list->size)
   {
      dir_paths_sort_unshift(list, shift);
      return;
   }

   /* Never skip a dot: removing it could change the stem boundary. */
   first = list->entries[0].name;
   while (first[skip] && first[skip] != '.'
         && first[skip] == list->entries[1].name[skip])
      skip++;
   for (i = 2; i < list->size && skip >= 4; i++)
      if (strncmp(first, list->entries[i].name, skip))
      {
         size_t j = 0;
         while (j < skip && first[j] == list->entries[i].name[j])
            j++;
         skip = j;
      }
   if (skip < 4)
      skip = 0;
   /* Small lists can use the original names without building keys.
    * Omit the same shared prefix so comparisons stay short. When
    * ignoring extensions, repeated stem lookups cost more, so
    * switch to keys sooner. */
   if (list->size <= (ignore_ext ? 4u : 6u))
   {
      if (skip)
      {
         for (i = 0; i < list->size; i++)
            list->entries[i].name += skip;
         shift += skip;
      }
      keys = NULL;
      goto sort;
   }
#ifdef UINTPTR_MAX
   /* Only unused name storage is borrowed, until original name pointers
    * are restored below. Whole key-header multiples preserve alignment. */
   if (list->next_name && list->available > scratch_size)
   {
      size_t offset = (size_t)((uintptr_t)list->next_name % sizeof(*keys));
      if (offset)
         offset = sizeof(*keys) - offset;
      if (list->available - offset > scratch_size)
      {
         scratch = list->next_name + offset;
         scratch_size = list->available - offset;
      }
   }
#endif
   keys = dir_list_sort_keys_alloc(list,
         ignore_ext ? DIR_LIST_KEY_STEM : DIR_LIST_KEY_FULL, skip, scratch, scratch_size);
   dir_list_sort_keys_fill_internal(list, keys, NULL, NULL,
         ignore_ext ? DIR_LIST_KEY_STEM : DIR_LIST_KEY_FULL, skip);
sort:
   qsort(list->entries, list->size, sizeof(struct dir_listing_entry),
         keys ? (dir_first ? qstrcmp_key_dir_short : qstrcmp_key_short)
              : cmp);
   dir_list_sort_keys_restore(list, keys);
   if (keys != (dir_list_sort_keys_t*)scratch)
      free(keys);
   dir_paths_sort_unshift(list, shift);
}

/**
 * dir_paths_sort:
 * @list      : pointer to the directory listing.
 * @dir_first : move the directories in the listing to the top?
 *
 * Sorts a directory listing.
 **/
void dir_paths_sort(struct dir_listing *list, bool dir_first)
{
   if (list)
      dir_list_sort_by(list, dir_first, false);
}

/**
 * dir_paths_sort_ignore_ext:
 * @list      : pointer to the directory listing.
 * @dir_first : move the directories in the listing to the top?
 *
 * Sorts a directory listing. File extensions are ignored.
 **/
void dir_paths_sort_ignore_ext(struct dir_listing *list, bool dir_first)
{
   if (list)
      dir_list_sort_by(list, dir_first, true);
}

/* Keep the original filter and index its pipe-separated tokens with
 * one byte each plus a shared length mask. A single short extension
 * needs no index. */
static size_t dir_list_filter_size(const char *ext, size_t *bytes)
{
   const char *p;
   size_t count = 2; /* Mask and first token. */
   *bytes = 0;
   if (!ext)
      return 0;
   p = ext;
   for (;;)
   {
      const char *sep = strchr(p, '|');
      if (!sep)
         break;
      p = sep + 1;
      count++;
   }
   *bytes = (p - ext) + strlen(p) + 1;
   return count == 2 && *ext && *bytes <= 16 ? 0 : count;
}

static void dir_list_filter_index(const char *ext, unsigned char *lengths)
{
   const char *start = ext;
   unsigned char *mask = lengths++;
   *mask = 0;
   for (;; ext++)
   {
      size_t len;
      if (*ext && *ext != '|')
         continue;
      len = ext - start;
      /* Store the raw length and a leading-dot bit. Reserve 255
       * for long tokens whose length must be measured on demand. */
      *lengths++ = len < 127
            ? (unsigned char)((len << 1) | (*start == '.')) : 255;
      /* A leading dot is optional. All lengths >= 7 share a bit. */
      if (len)
      {
         len -= *start == '.';
         *mask |= 1u << (len < 7 ? len : 7);
      }
      if (!*ext)
         return;
      start = ext + 1;
   }
}

static bool dir_list_filter_matches(const char *ext,
      const unsigned char *lengths, const char *candidate)
{
   size_t len;
   if (!lengths)
      return string_is_equal_noncase(ext + (*ext == '.'), candidate);

   {
      unsigned mask = *lengths++;
      /* Bit 7 covers all longer tokens. Otherwise the mask runs out
       * as soon as the candidate exceeds the longest extension. */
      if (mask & (1u << 7))
      {
         len = strlen(candidate);
         if (!(mask & (1u << (len < 7 ? len : 7))))
            return false;
      }
      else
      {
         for (len = 0; candidate[len]; len++)
            if (!(mask >>= 1))
               return false;
         if (!(mask & 1))
            return false;
      }
   }
   while (*ext)
   {
      unsigned token = *lengths++;
      size_t n = token >> 1;
      size_t dot = token & 1;
      if (token == 255)
      {
         const char *end = strchr(ext, '|');
         n = end ? (size_t)(end - ext) : strlen(ext);
         dot = *ext == '.';
      }
      /* The old dotted comparison used a 255-byte buffer. */
      if (n && n - dot == (dot && len > 253 ? 253 : len))
      {
         size_t i;
         for (i = 0; i < n - dot; i++)
            if (tolower((unsigned char)ext[i + dot]) !=
                tolower((unsigned char)candidate[i]))
               break;
         if (i == n - dot)
            return true;
      }
      ext += n;
      if (!*ext)
         break;
      ext++;
   }
   return false;
}

/**
 * dir_list_read:
 * @dir                : directory path.
 * @list               : the string list to add files to
 * @ext                : pipe-separated extensions to include
 * @include_dirs       : include directories as part of the finished directory listing?
 * @include_hidden     : include hidden files and directories as part of the finished directory listing?
 * @include_compressed : Only include files which match ext. Do not try to match compressed files, etc.
 * @recursive          : list directory contents recursively
 *
 * Add files within a directory to an existing string list
 *
 * @return -1 on error, 0 on success.
 **/
struct dir_list_ctx
{
   struct dir_listing *list;
   const char         *ext; /* borrowed for the synchronous walk */
   unsigned char      *lengths;
   char               *path;  /* single buffer, used as a prefix stack */
   bool                include_dirs;
   bool                include_hidden;
   bool                include_compressed;
   bool                recursive;
   bool                incomplete; /* a folder's read broke off */
};

/* Return the stored length, or PATH_MAX_LENGTH if the child cannot
 * fit. Never descend into or publish a truncated path. */
static size_t dir_list_child_path(char *path, size_t len, const char *name)
{
   size_t room;
   size_t copied;
   if (len && path[len - 1] != '/' && path[len - 1] != '\\')
   {
      if (len == PATH_MAX_LENGTH - 1)
         return PATH_MAX_LENGTH;
      path[len++] = '/';
   }
   room   = PATH_MAX_LENGTH - len;
   copied = strlcpy(path + len, name, room);
   return copied < room ? len + copied : PATH_MAX_LENGTH;
}

/* A borrowed prefix may need a separator. Skip overlong paths just as
 * dir_list_child_path does, without publishing a truncated name. */
static bool dir_list_append_match(struct dir_listing *list,
      const char *path, size_t prefix, const char *name, bool add_slash, int type)
{
   size_t len = strlen(name);
   char *stored;
   if (len + add_slash >= PATH_MAX_LENGTH - prefix)
      return true;
   stored = dir_listing_add_name(list, prefix + add_slash + len, type);
   if (!stored)
      return false;
   memcpy(stored, path, prefix);
   if (add_slash)
      stored[prefix++] = '/';
   memcpy(stored + prefix, name, len);
   return true;
}

bool dir_list_has_visible_entry(const char *dir)
{
   struct RDIR *entry;
   size_t len;
   bool found = false;
   if (!dir || !*dir)
      return false;
   len = strlen(dir);
   if (dir[len - 1] != '/' && dir[len - 1] != '\\')
      len++;
   if (len >= PATH_MAX_LENGTH || !(entry = retro_opendir_include_hidden(dir, false)))
      return false;

   /* Match dir_list_read_ctx without constructing paths or classifying
    * files. The name belongs to the directory until the next read. */
   if (!retro_dirent_error(entry))
      while (retro_readdir(entry))
      {
         const char *name = retro_dirent_get_name(entry);
         if (!name || !*name || *name == '.' || *name == '$')
            continue;
         if (strlen(name) >= PATH_MAX_LENGTH - len)
            continue;
         if (!strcmp(name, "System Volume Information")
               && retro_dirent_is_dir(entry, NULL))
            continue;
         found = true;
         break;
      }
   retro_closedir(entry);
   return found;
}

/* Flat file-only filters can reject a name without asking the VFS
 * for its type (which can require stat). Apple framework directories
 * are always candidates, even when their names fail the filter. */
static INLINE bool dir_list_filter_first(bool include_dirs,
      bool recursive, bool include_compressed)
{
#if TARGET_OS_IPHONE || TARGET_OS_OSX
   return false;
#else
   return !include_dirs && !recursive && !include_compressed;
#endif
}

/* Flat filtered walks borrow dir and leave ctx->path NULL. Otherwise
 * dir points to the shared path buffer. Each recursive level writes
 * after its prefix and restores the terminator on the way back out. */
static int dir_list_read_ctx(const char *dir, size_t dir_len,
      struct dir_list_ctx *ctx)
{
   char *path         = ctx->path;
   struct RDIR *entry;
   bool add_slash = false;
   if (dir_len >= PATH_MAX_LENGTH)
      return -1;
   entry = retro_opendir_include_hidden(dir, ctx->include_hidden);
   if (!entry)
      return -1;
   if (retro_dirent_error(entry))
   {
      retro_closedir(entry);
      return -1;
   }

   /* All children share this prefix. The caller restores the terminator
    * when returning from a recursive walk. */
   if (dir_len && dir[dir_len - 1] != '/' && dir[dir_len - 1] != '\\')
   {
      if (dir_len == PATH_MAX_LENGTH - 1)
      {
         retro_closedir(entry);
         return 0;
      }
      if (path)
         path[dir_len++] = '/';
      else
         add_slash = true;
   }

   while (retro_readdir(entry))
   {
      bool is_dir;
      size_t _len;
      int type;
      const char *name = retro_dirent_get_name(entry);

      if (name[0] == '.' || name[0] == '$')
      {
         /* Do not include hidden files and directories */
         if (!ctx->include_hidden)
            continue;
         /* char-wise comparisons to avoid string comparison */
         /* Do not include current dir */
         if (name[1] == '\0')
            continue;
         /* Do not include parent dir */
         if (name[1] == '.' && name[2] == '\0')
            continue;
      }

      if (!path)
      {
         const char *extension = path_get_extension(name);
         bool match = ctx->ext && dir_list_filter_matches(ctx->ext,
               ctx->lengths, extension);
         if (ctx->ext && !match && !ctx->include_dirs && !ctx->include_compressed)
            continue;
         is_dir = retro_dirent_is_dir(entry, NULL);
         if (is_dir)
         {
            if (!ctx->include_dirs || (!ctx->include_hidden &&
                     !strcmp(name, "System Volume Information")))
               continue;
            type = RARCH_DIRECTORY;
         }
         else if (match)
            type = RARCH_PLAIN_FILE;
         else if (ctx->ext && !ctx->include_compressed)
            continue;
         else if (path_extension_is_compressed(extension))
            type = RARCH_COMPRESSED_ARCHIVE;
         else if (ctx->ext)
            continue;
         else
            type = RARCH_FILETYPE_UNSET;
         if (!dir_list_append_match(ctx->list, dir, dir_len, name, add_slash, type))
         {
            retro_closedir(entry);
            return -1;
         }
         continue;
      }

      is_dir = retro_dirent_is_dir(entry, NULL);
      /* A plain extension filter only needs the borrowed name. Build
       * matching paths directly in the list before readdir advances. */
      if (!is_dir && ctx->ext)
      {
         if (dir_list_filter_matches(ctx->ext, ctx->lengths,
                  path_get_extension(name)))
         {
            if (!dir_list_append_match(ctx->list, path, dir_len, name, false, RARCH_PLAIN_FILE))
            {
               retro_closedir(entry);
               return -1;
            }
            continue;
         }
         if (!ctx->include_compressed)
            continue;
      }

      /* Archive classification still needs the complete path. */
      _len = strlcpy(path + dir_len, name, PATH_MAX_LENGTH - dir_len);
      if (_len >= PATH_MAX_LENGTH - dir_len)
         continue;
      _len += dir_len;

      if (is_dir)
      {
         /* Exclude this frequent hidden dir on platforms which can not handle hidden attribute */
         if (!ctx->include_hidden && strcmp(name, "System Volume Information") == 0)
            continue;

#if TARGET_OS_IPHONE || TARGET_OS_OSX
         {
            size_t name_len = strlen(name);
            if (name_len >= 10
                  && !memcmp(name + name_len - 10, ".framework", 10))
            {
               type = RARCH_PLAIN_FILE;
               if (!dir_listing_add(ctx->list, path, _len, type))
               {
                  retro_closedir(entry);
                  return -1;
               }
               continue;
            }
         }
#endif
         if (ctx->recursive)
         {
            dir_list_read_ctx(path, _len, ctx);
            path[_len] = '\0';
         }

         if (!ctx->include_dirs)
            continue;
         type = RARCH_DIRECTORY;
      }
      else if (path_extension_is_compressed(path_get_extension(path)))
         type = RARCH_COMPRESSED_ARCHIVE;
      else if (ctx->ext)
         continue;
      else
         type = RARCH_FILETYPE_UNSET;

      if (!dir_listing_add(ctx->list, path, _len, type))
      {
         retro_closedir(entry);
         return -1;
      }
   }

   if (retro_dirent_error(entry))
      ctx->incomplete = true;

   retro_closedir(entry);

   return 0;
}

/* Resumable directory walk ------------------------------------------
 *
 * dir_list_read_ctx() above is a depth-first recursion over a shared
 * path-prefix buffer.  The iterator below is the same walk with the
 * recursion made explicit - a frame per open directory - so it can
 * stop between any two entries and resume later.  Every filtering
 * decision is a transliteration of the recursive body, and the
 * equivalence is pinned by the parity lane of
 * samples/tasks/database/scan_begin_budget_test.c, which diffs the
 * iterator's output against dir_paths_new() on the same tree.
 *
 * Two behaviours of the recursion that read like accidents are
 * contract here and preserved deliberately:
 *  - the return value of the recursive call is ignored, so an
 *    unreadable subdirectory is skipped silently while the walk
 *    continues, and
 *  - a directory itself is appended (under include_dirs) after its
 *    contents, i.e. post-order, because the append sits after the
 *    recursive call. */

struct dir_list_iter_frame
{
   struct RDIR *entry;    /* open directory handle for this level    */
   size_t       dir_len;  /* prefix length, also restored on pop    */
};

enum { DIR_LIST_INLINE_FRAMES = 4 };

enum dir_list_sink_kind
{
   DIR_LIST_STORE,
   DIR_LIST_EMIT,
   DIR_LIST_ENTRY,
   DIR_LIST_SPAN
};

struct dir_list_iter
{
   union
   {
      dir_list_emit_t emit;
      dir_list_entry_cb entry;
      dir_list_entry_span_cb span;
   } sink;
   void *emit_ctx;
   const char *ext;
   unsigned char *lengths;
   struct dir_listing *list;             /* borrowed                 */
   char               *path;             /* shared prefix buffer     */
   struct dir_list_iter_frame *overflow;
   size_t              depth;            /* frames in use            */
   size_t              cap;              /* total frame capacity     */
   bool                include_dirs;
   bool                include_hidden;
   bool                include_compressed;
   bool                recursive;
   bool                done;
   bool                collect_stat;
   bool                collect_mtime;
   bool                failed;
   bool                incomplete;
   bool                borrowed;
   bool                prefix_only;
   unsigned char       sink_kind;
};

/* Flat walks only access frame zero. Recursive walks keep their first
 * frames in the iterator allocation even after the stack grows. */
static struct dir_list_iter_frame *dir_list_iter_frame_at(
      dir_list_iter_t *iter, size_t index)
{
   if (index < DIR_LIST_INLINE_FRAMES)
      return (struct dir_list_iter_frame*)(iter + 1) + index;
   return iter->overflow + (index - DIR_LIST_INLINE_FRAMES);
}

static bool dir_list_iter_push(dir_list_iter_t *iter,
      struct RDIR *entry, size_t dir_len)
{
   struct dir_list_iter_frame *frame;
   if (iter->depth == iter->cap)
   {
      size_t new_cap = iter->cap * 2;
      struct dir_list_iter_frame *overflow = (struct dir_list_iter_frame*)
            realloc(iter->overflow,
                  (new_cap - DIR_LIST_INLINE_FRAMES) * sizeof(*overflow));
      if (!overflow)
         return false;
      iter->overflow = overflow;
      iter->cap      = new_cap;
   }
   frame              = dir_list_iter_frame_at(iter, iter->depth++);
   frame->entry       = entry;
   frame->dir_len     = dir_len;
   return true;
}

static dir_list_iter_t *dir_list_iter_init(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      bool recursive, struct dir_listing *list, dir_list_emit_t emit, void *ctx,
      bool names_only, dir_list_entry_cb entry_cb,
      dir_list_entry_span_cb span, void *local, size_t capacity)
{
   dir_list_iter_t *iter;
   struct RDIR *entry;
   size_t dir_len, ext_bytes, count, base;
   bool prefix_only = !entry_cb && !span && !emit && !names_only && ext
         && !recursive && !include_compressed;
   size_t frames = recursive ? DIR_LIST_INLINE_FRAMES : 1;
   char *storage;

   if (!dir || (!list && !emit && !entry_cb && !span))
      return NULL;

   /* Filtered flat walks never inspect a joined path. Keep just the
    * root and room for a separator across yields. */
   dir_len = emit && names_only ? 0 : strlen(dir);
   if (dir_len >= PATH_MAX_LENGTH)
      return NULL;

   /* Only deeper recursion needs a second allocation. */
   base = sizeof(*iter) + frames * sizeof(struct dir_list_iter_frame)
         + (names_only ? 0 : prefix_only ? dir_len + 2 : PATH_MAX_LENGTH);
   count = dir_list_filter_size(ext, &ext_bytes);
   /* Local storage is supplied only by synchronous snapshot collection.
    * Its internal callback retains names and never changes the filter. */
   if (local)
      ext_bytes = 0;
   if (ext_bytes > (size_t)-1 - base || count > (size_t)-1 - base - ext_bytes)
      return NULL;
   iter = base + ext_bytes + count <= capacity ? (dir_list_iter_t*)local
      : (dir_list_iter_t*)malloc(base + ext_bytes + count);
   if (!iter)
      return NULL;
   memset(iter, 0, sizeof(*iter));
   iter->borrowed    = iter == local;
   iter->cap         = frames;
   iter->prefix_only = prefix_only;
   storage     = (char*)((struct dir_list_iter_frame*)(iter + 1) + frames);
   if (!names_only)
   {
      iter->path = storage + ext_bytes + count;
      memcpy(iter->path, dir, dir_len + 1);
   }

   /* Iterators that outlive this call keep their own filter copy. */
   if (ext)
   {
      iter->ext = local ? ext : storage;
      if (ext_bytes)
         memcpy(storage, ext, ext_bytes);
      if (count)
      {
         iter->lengths = (unsigned char*)storage + ext_bytes;
         dir_list_filter_index(ext, iter->lengths);
      }
   }

   if (span)
   {
      iter->sink_kind = DIR_LIST_SPAN;
      iter->sink.span = span;
   }
   else if (entry_cb)
   {
      iter->sink_kind = DIR_LIST_ENTRY;
      iter->sink.entry = entry_cb;
   }
   else if (emit)
   {
      iter->sink_kind = DIR_LIST_EMIT;
      iter->sink.emit = emit;
   }
   iter->emit_ctx           = ctx;
   iter->list               = list;
   iter->include_dirs       = include_dirs;
   iter->include_hidden     = include_hidden;
   iter->include_compressed = include_compressed;
   iter->recursive          = recursive;

   /* A root that cannot be opened is the condition under which
    * dir_paths_new() fails outright - unlike a child, which is
    * skipped. */
   entry   = retro_opendir_include_hidden(iter->path ? iter->path : dir, include_hidden);
   if (!entry)
      goto error;
   if (retro_dirent_error(entry))
   {
      retro_closedir(entry);
      goto error;
   }
   /* Open the original root before adding the separator. The frame
    * length includes it for both names-only and prefixed results. */
   if ((names_only || prefix_only) && dir_len
         && dir[dir_len - 1] != '/' && dir[dir_len - 1] != '\\')
   {
      if (prefix_only)
      {
         iter->path[dir_len] = '/';
         iter->path[dir_len + 1] = '\0';
      }
      dir_len++;
   }
   if (!dir_list_iter_push(iter, entry, dir_len))
   {
      retro_closedir(entry);
      goto error;
   }
   return iter;

error:
   dir_list_iter_free(iter);
   return NULL;
}

dir_list_iter_t *dir_paths_iter_new(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      bool recursive, struct dir_listing *list)
{
   return dir_list_iter_init(dir, ext, include_dirs, include_hidden,
         include_compressed, recursive, list, NULL, NULL, false, NULL, NULL, NULL, 0);
}

dir_list_iter_t *dir_paths_iter_new_names(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      struct dir_listing *list)
{
   return dir_list_iter_init(dir, ext, include_dirs, include_hidden,
         include_compressed, false, list, NULL, NULL, true, NULL, NULL, NULL, 0);
}

dir_list_iter_t *dir_list_iter_new_sink(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      dir_list_emit_t emit, void *ctx)
{
   return dir_list_iter_init(dir, ext, include_dirs, include_hidden,
         include_compressed, false, NULL, emit, ctx, true, NULL, NULL, NULL, 0);
}

dir_list_iter_t *dir_list_iter_new_path_sink(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed,
      dir_list_emit_t emit, void *ctx)
{
   return dir_list_iter_init(dir, ext, include_dirs, include_hidden,
         include_compressed, false, NULL, emit, ctx, false, NULL, NULL, NULL, 0);
}

/* Full-path sink with optional recursive descent. */
dir_list_iter_t *dir_list_iter_new_path_walk(const char *dir, const char *ext,
      bool include_dirs, bool include_hidden, bool include_compressed, bool recursive,
      dir_list_emit_t emit, void *ctx)
{
   return dir_list_iter_init(dir, ext, include_dirs, include_hidden,
         include_compressed, recursive, NULL, emit, ctx, false, NULL, NULL, NULL, 0);
}

dir_list_iter_t *dir_list_iter_new_entries(const char *dir, const char *ext,
      bool dirs, bool hidden, bool compressed, bool names_only,
      dir_list_entry_cb emit, void *ctx)
{
   return dir_list_iter_init(dir, ext, dirs, hidden, compressed, false,
         NULL, NULL, ctx, names_only, emit, NULL, NULL, 0);
}

dir_list_iter_t *dir_list_iter_new_entry_spans(const char *dir, const char *ext,
      bool dirs, bool hidden, bool compressed, bool names_only,
      dir_list_entry_span_cb emit, void *ctx)
{
   return dir_list_iter_init(dir, ext, dirs, hidden, compressed, false,
         NULL, NULL, ctx, names_only, NULL, emit, NULL, 0);
}

struct dir_list_children
{
   char *local;
   char *rows;
   size_t size;
   size_t capacity;
   size_t prefix;
   size_t longest;
   size_t count;
   bool incomplete;
};

static bool dir_list_save_child(void *ctx, const char *name, int type)
{
   struct dir_list_children *children = (struct dir_list_children*)ctx;
   size_t len = strlen(name) + 1;
   size_t need, scratch;
   if (len > PATH_MAX_LENGTH - children->prefix)
      return true;
   if (children->longest < len)
      children->longest = len;
   scratch = children->prefix + children->longest;
   if (children->size > (size_t)-1 - len - 1)
      return false;
   need = children->size + 1 + len;
   /* Leave room after the snapshot for one mutable full path. */
   if (need > (size_t)-1 - scratch)
      return false;
   if (need + scratch > children->capacity)
   {
      size_t cap = children->capacity;
      char *rows;
      if (!cap)
         cap = 256;
      else if (cap <= (size_t)-1 / 2)
         cap *= 2;
      if (cap < need + scratch)
         cap = need + scratch;
      if (children->local && children->rows == children->local)
      {
         rows = (char*)malloc(cap);
         if (rows)
            memcpy(rows, children->local, children->size);
      }
      else
         rows = (char*)realloc(children->rows, cap);
      if (!rows)
         return false;
      children->rows = rows;
      children->capacity = cap;
   }
   children->rows[children->size] = (type == RARCH_DIRECTORY);
   memcpy(children->rows + children->size + 1, name, len);
   children->size = need;
   children->count++;
   return true;
}

/* Finish collection before recursive visitor callbacks run, so its
 * iterator workspace does not remain in each visitor's stack frame. */
#if defined(_MSC_VER) && _MSC_VER >= 1300
__declspec(noinline)
#elif defined(__GNUC__)
__attribute__((noinline))
#endif
static bool dir_list_collect_children(struct dir_list_children *children,
      const char *dir, const char *ext, bool include_dirs, bool include_hidden)
{
   union { dir_list_iter_t align; unsigned char bytes[256]; } local;
   dir_list_iter_t *iter;
   size_t len;
   bool slash, ok;
   if (!dir || (len = strlen(dir)) >= PATH_MAX_LENGTH)
      return false;
   slash = len && dir[len - 1] != '/' && dir[len - 1] != '\\';
   children->prefix = len + slash;
   iter = dir_list_iter_init(dir, ext, include_dirs, include_hidden, false,
         false, NULL, dir_list_save_child, children, true, NULL, NULL,
         local.bytes, sizeof(local.bytes));
   if (!iter)
      return false;
   ok = dir_list_iter_step(iter, NULL, NULL) > 0;
   children->incomplete = dir_list_iter_incomplete(iter);
   dir_list_iter_free(iter);
   if (ok && children->size)
   {
      char *path = children->rows + children->size;
      memcpy(path, dir, len);
      if (slash)
         path[len] = '/';
   }
   return ok;
}

bool dir_list_visit_children(const char *dir, bool include_hidden,
      dir_list_child_cb visit, void *ctx)
{
   struct dir_list_children children = {0};
   size_t i;
   bool ok = visit && dir_list_collect_children(&children, dir, NULL,
         true, include_hidden);
   if (ok && children.size)
   {
      char *path = children.rows + children.size;
      for (i = 0; i < children.size;)
      {
         bool is_dir = children.rows[i++] != 0;
         const char *name = children.rows + i;
         size_t bytes = strlen(name) + 1;
         memcpy(path + children.prefix, name, bytes);
         if (!(ok = visit(ctx, path, is_dir)))
            break;
         i += bytes;
      }
   }
   free(children.rows);
   return ok && !children.incomplete;
}

struct dir_list_sorted_paths
{
   char *rows;
   char *path;
   size_t prefix;
   size_t count;
};

static int dir_list_compare_basenames(const void *a, const void *b)
{
   return dir_list_compare_paths(*(const char *const*)a, *(const char *const*)b, false);
}

dir_list_sorted_paths_t *dir_list_sorted_paths_new(const char *dir,
      const char *ext, bool include_dirs, bool include_hidden, size_t *count)
{
   char local[256];
   struct dir_list_children children = {0};
   dir_list_sorted_paths_t *paths = NULL;
   if (!count)
      return NULL;
   *count = 0;
   children.local = children.rows = local;
   children.capacity = sizeof(local);
   if (dir_list_collect_children(&children, dir, ext, include_dirs, include_hidden))
   {
      size_t bytes = sizeof(*paths);
      if (children.rows == children.local && children.count)
         bytes += children.size + children.prefix + children.longest;
      if (children.count <= ((size_t)-1 - bytes) / sizeof(char*))
         paths = (dir_list_sorted_paths_t*)malloc(bytes + children.count * sizeof(char*));
   }
   if (paths)
   {
      char **names = (char**)(paths + 1);
      char *rows = children.rows;
      size_t i, n = 0;
      /* Small snapshots live after the pointer table. Larger ones
       * transfer their existing allocation to the returned handle. */
      paths->rows = rows == children.local ? NULL : rows;
      if (rows == children.local && children.count)
      {
         rows = (char*)(names + children.count);
         memcpy(rows, children.local, children.size + children.prefix);
      }
      paths->path = children.count ? rows + children.size : NULL;
      paths->prefix = children.prefix;
      paths->count = *count = children.count;
      for (i = 0; i < children.size;)
      {
         char *name = rows + i + 1;
         names[n++] = name;
         i += strlen(name) + 2;
      }
      if (n > 1)
         qsort(names, n, sizeof(*names), dir_list_compare_basenames);
   }
   else if (children.rows != children.local)
      free(children.rows);
   return paths;
}

const char *dir_list_sorted_path_at(dir_list_sorted_paths_t *paths, size_t index)
{
   const char *name;
   if (!paths || index >= paths->count)
      return NULL;
   name = ((char**)(paths + 1))[index];
   memcpy(paths->path + paths->prefix, name, strlen(name) + 1);
   return paths->path;
}

void dir_list_sorted_paths_free(dir_list_sorted_paths_t *paths)
{
   if (paths)
   {
      free(paths->rows);
      free(paths);
   }
}

static bool dir_list_iter_emit(dir_list_iter_t *iter, const char *path, size_t len,
      int type, const char *ext, const int64_t *key)
{
   if (iter->sink_kind == DIR_LIST_SPAN)
      return iter->sink.span(iter->emit_ctx, path, len, type, key,
            !ext ? 0 : *ext ? (size_t)(ext - path) : len);
   if (iter->sink_kind == DIR_LIST_ENTRY)
      return iter->sink.entry(iter->emit_ctx, path, type, key);
   if (iter->sink_kind == DIR_LIST_EMIT)
      return iter->sink.emit(iter->emit_ctx, path, type);
   if (iter->prefix_only)
   {
      size_t prefix = dir_list_iter_frame_at(iter, 0)->dir_len;
      char *stored = dir_listing_add_name(iter->list, prefix + len, type);
      if (!stored)
         return false;
      memcpy(stored, iter->path, prefix);
      memcpy(stored + prefix, path, len);
      return true;
   }
   return dir_listing_add(iter->list, path, len, type);
}

void dir_list_iter_collect_stat(dir_list_iter_t *iter, bool mtime)
{
   if (iter->sink_kind == DIR_LIST_EMIT)
      return;
   iter->collect_stat = true;
   iter->collect_mtime = mtime;
}

void dir_list_iter_collect_name_stat(dir_list_iter_t *iter, bool mtime)
{
   if (iter->path || !iter->list)
      return;
   dir_list_iter_collect_stat(iter, mtime);
}

int dir_list_iter_step(dir_list_iter_t *iter,
      bool (*within_budget)(void *userdata), void *userdata)
{
   char *path;
   bool first = true;
   bool filter_first;

   if (!iter || iter->failed)
      return -1;
   if (iter->done)
      return 1;

   path = iter->prefix_only ? NULL : iter->path;
   filter_first = iter->ext && dir_list_filter_first(iter->include_dirs,
         iter->recursive, iter->include_compressed);

   while (iter->depth)
   {
      struct dir_list_iter_frame *frame = dir_list_iter_frame_at(iter, iter->depth - 1);
      struct RDIR *entry                = frame->entry;
      size_t dir_len                    = frame->dir_len;
      const char *name;
      const char *ext = NULL;
      bool is_dir;
      bool matched = false;
      const char *candidate;
      size_t _len;
      int type;

      /* The floor: one entry per call regardless of the budget, so a
       * spent window still makes progress.  After it, yield between
       * any two entries. */
      if (!first && within_budget && !within_budget(userdata))
         return 0;
      first = false;

      if (!retro_readdir(entry))
      {
         /* Level exhausted: close, pop, and perform the parent's
          * pending post-order append of the directory itself (the
          * code after the recursive call in dir_list_read_ctx). */
         if (retro_dirent_error(entry))
            iter->incomplete = true;

         retro_closedir(entry);
         iter->depth--;

         /* Only child directories have a parent row to append. */
         if (iter->depth && iter->include_dirs)
         {
            path[dir_len] = '\0';
            type         = RARCH_DIRECTORY;
            if (!dir_list_iter_emit(iter, path, dir_len, type, NULL, NULL))
               goto fail;
         }
         continue;
      }

      name = retro_dirent_get_name(entry);

      if (name[0] == '.' || name[0] == '$')
      {
         /* Do not include hidden files and directories */
         if (!iter->include_hidden)
            continue;
         /* char-wise comparisons to avoid string comparison */
         /* Do not include current dir */
         if (name[1] == '\0')
            continue;
         /* Do not include parent dir */
         if (name[1] == '.' && name[2] == '\0')
            continue;
      }

      /* Reject unmatched files before copying a path or measuring a
       * list name. Directories still participate in recursive walks. */
      if (filter_first)
      {
         ext = path_get_extension(name);
         if (!dir_list_filter_matches(iter->ext, iter->lengths, ext)
               || retro_dirent_is_dir(entry, NULL))
            continue;
         matched = true;
         is_dir  = false;
      }
      else
      {
         is_dir = retro_dirent_is_dir(entry, NULL);
         if (!is_dir && iter->ext)
         {
            ext = path_get_extension(name);
            matched = dir_list_filter_matches(iter->ext, iter->lengths, ext);
            if (!matched && !iter->include_compressed)
               continue;
         }
      }
      if (matched && path && iter->list && !iter->collect_stat)
      {
         bool add_slash = dir_len && path[dir_len - 1] != '/'
               && path[dir_len - 1] != '\\';
         if (!dir_list_append_match(iter->list, path, dir_len, name, add_slash, RARCH_PLAIN_FILE))
            goto fail;
         continue;
      }

      /* Name sinks borrow the dirent. Full-path sinks and lists use
       * the mutable prefix buffer. */
      candidate = name;
      _len = dir_len;
      if (path)
      {
         if ((_len = dir_list_child_path(path, dir_len, name)) >= PATH_MAX_LENGTH)
            continue;
         candidate = path;
         ext = NULL; /* The basename pointer is not in the joined path. */
      }
      else if (iter->sink_kind != DIR_LIST_EMIT)
      {
         _len = strlen(name);
         if (_len >= PATH_MAX_LENGTH - dir_len)
            continue;
      }

      if (is_dir)
      {
         /* Exclude this frequent hidden dir on platforms which can not handle hidden attribute */
         if (!iter->include_hidden && strcmp(name, "System Volume Information") == 0)
            continue;

#if TARGET_OS_IPHONE || TARGET_OS_OSX
         {
            size_t name_len = strlen(name);
            if (name_len >= 10
                  && !memcmp(name + name_len - 10, ".framework", 10))
            {
               type = RARCH_PLAIN_FILE;
               if (!dir_list_iter_emit(iter, candidate, _len, type, ext, NULL))
                  goto fail;
               continue;
            }
         }
#endif
         if (iter->recursive)
         {
            /* Descend.  A child that cannot be opened is skipped
             * silently - the recursion ignored the child call's
             * return value - but the post-order append it owed
             * still happens, so perform it here directly. */
            struct RDIR *child = retro_opendir_include_hidden(path,
                  iter->include_hidden);

            if (child && retro_dirent_error(child))
            {
               retro_closedir(child);
               child = NULL;
            }

            if (child)
            {
               if (!dir_list_iter_push(iter, child, _len))
               {
                  retro_closedir(child);
                  goto fail;
               }
               continue;
            }

            path[_len] = '\0';
         }

         if (!iter->include_dirs)
            continue;
         type = RARCH_DIRECTORY;
      }
      else if (matched)
         type = RARCH_PLAIN_FILE;
      else
      {
         /* A joined path may contain an archive delimiter. Only flat
          * listings can reuse the extension of the borrowed name. */
         if (!ext || path)
            ext = path_get_extension(candidate);
         if (path_extension_is_compressed(ext))
            type = RARCH_COMPRESSED_ARCHIVE;
         else if (iter->ext)
            continue;
         else
            type = RARCH_FILETYPE_UNSET;
      }

      if (iter->collect_stat && (iter->collect_mtime || type != RARCH_DIRECTORY))
      {
         /* SMB share listings can succeed without supplying a timestamp.
          * Request only the sort key to skip unused backend conversions. */
         int64_t key = 0;
         if (retro_dirent_stat(entry, iter->collect_mtime ? NULL : &key,
                  iter->collect_mtime ? &key : NULL))
         {
            if (!dir_list_iter_emit(iter, candidate, _len, type, ext, &key))
               goto fail;
            if (!iter->list)
               continue;
            iter->list->entries[iter->list->size - 1].has_stat = true;
            iter->list->entries[iter->list->size - 1].stat_value = key;
            continue;
         }
      }
      if (!dir_list_iter_emit(iter, candidate, _len, type, ext, NULL))
         goto fail;
   }

   iter->done = true;
   return 1;

fail:
   iter->failed = true;
   return -1;
}

bool dir_list_iter_incomplete(const dir_list_iter_t *iter)
{
   return iter && iter->incomplete;
}

void dir_list_iter_free(dir_list_iter_t *iter)
{
   size_t i;
   if (!iter)
      return;
   for (i = 0; i < iter->depth; i++)
      retro_closedir(dir_list_iter_frame_at(iter, i)->entry);
   if (iter->overflow)
      free(iter->overflow);
   if (!iter->borrowed)
      free(iter);
}

/**
 * dir_paths_append:
 * @list               : existing list to append to.
 * @dir                : directory path.
 * @ext                : allowed extensions of file directory entries to include.
 * @include_dirs       : include directories as part of the finished directory listing?
 * @include_hidden     : include hidden files and directories as part of the finished directory listing?
 * @include_compressed : Only include files which match ext. Do not try to match compressed files, etc.
 * @recursive          : list directory contents recursively
 *
 * Create a directory listing, appending to an existing list
 *
 * @return Returns true on success, otherwise false.
 **/
bool dir_paths_append(struct dir_listing *list,
      const char *dir,
      const char *ext, bool include_dirs,
      bool include_hidden, bool include_compressed,
      bool recursive)
{
   struct dir_list_ctx ctx;
   unsigned char local_lengths[64];
   char *storage = NULL;
   size_t ext_bytes;
   size_t count = dir_list_filter_size(ext, &ext_bytes);
   bool ret;

   /* Flat filtered walks write matches directly into list storage.
    * Only the other walks need a mutable path for child entries. */
#if TARGET_OS_IPHONE || TARGET_OS_OSX
   size_t path_size = PATH_MAX_LENGTH;
#else
   size_t path_size = recursive ? PATH_MAX_LENGTH : 0;
#endif
   if (count > (size_t)-1 - path_size)
      return false;
   if ((path_size || count > sizeof(local_lengths))
         && !(storage = (char*)malloc(path_size + count)))
      return false;
   ctx.path               = path_size ? storage + count : NULL;
   ctx.ext                = ext;
   ctx.lengths            = NULL;
   if (count)
   {
      ctx.lengths = storage ? (unsigned char*)storage : local_lengths;
      dir_list_filter_index(ext, ctx.lengths);
   }
   ctx.list               = list;
   ctx.include_dirs       = include_dirs;
   ctx.include_hidden     = include_hidden;
   ctx.include_compressed = include_compressed;
   ctx.recursive          = recursive;
   ctx.incomplete         = false;
   if (ctx.path)
   {
      size_t len = strlcpy(ctx.path, dir, PATH_MAX_LENGTH);
      ret = dir_list_read_ctx(ctx.path, len, &ctx) != -1;
   }
   else
      ret = dir_list_read_ctx(dir, strlen(dir), &ctx) != -1;
   free(storage);
   /* A file missing from such a list may still be there */
   return ret && !ctx.incomplete;
}

/**
 * dir_paths_new:
 * @dir                : directory path.
 * @ext                : allowed extensions of file directory entries to include.
 * @include_dirs       : include directories as part of the finished directory listing?
 * @include_hidden     : include hidden files and directories as part of the finished directory listing?
 * @include_compressed : Only include files which match ext. Do not try to match compressed files, etc.
 * @recursive          : list directory contents recursively
 *
 * Create a directory listing.
 *
 * @return pointer to a directory listing of type 'struct dir_listing *' on success,
 * NULL in case of error. Has to be freed manually.
 **/
struct dir_listing *dir_paths_new(const char *dir,
      const char *ext, bool include_dirs,
      bool include_hidden, bool include_compressed,
      bool recursive)
{
   /* Small listings keep their first names with the returned header. */
   struct dir_listing *list = (struct dir_listing*)calloc(1, sizeof(*list) + 512);

   if (!list)
      return NULL;

   list->next_name = (char*)(list + 1);
   list->available = 512;
   if (!dir_paths_append(list, dir, ext, include_dirs,
            include_hidden, include_compressed, recursive))
   {
      dir_listing_free(list);
      return NULL;
   }

   return list;
}

/**
 * dir_paths_initialize:
 *
 * Initialize a fresh header before filling it.
 **/
bool dir_paths_initialize(struct dir_listing *list,
      const char *dir,
      const char *ext, bool include_dirs,
      bool include_hidden, bool include_compressed,
      bool recursive)
{
   if (!list)
      return false;
   memset(list, 0, sizeof(*list));
   return dir_paths_append(list, dir, ext, include_dirs,
         include_hidden, include_compressed, recursive);
}
