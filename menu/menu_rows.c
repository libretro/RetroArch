/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (menu_rows.c).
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

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_common.h>
#include <retro_inline.h>
#include <retro_atomic.h>
#include "menu_rows.h"
#include <compat/strcasestr.h>

/* All empty row fields share this NUL byte. */
static char menu_rows_empty_str[1] = "";

/* Read-only string tables registered by menu_rows_add_static_strings():
 * an entry string inside one is lent to the list rather than copied.
 * One unsigned compare per range, so a pointer below a range's start
 * wraps past its length and falls outside it too. */
#define MENU_ROWS_STATIC_RANGES 4
static uintptr_t menu_rows_static_lo [MENU_ROWS_STATIC_RANGES];
static size_t    menu_rows_static_len[MENU_ROWS_STATIC_RANGES];
static unsigned  menu_rows_static_count;

static INLINE bool menu_rows_is_static(const char *s)
{
   unsigned i;
   uintptr_t p = (uintptr_t)s;
   /* Unregistered slots have zero length and cannot match. */
   for (i = 0; i < MENU_ROWS_STATIC_RANGES; i++)
      if (p - menu_rows_static_lo[i] < menu_rows_static_len[i])
         return true;
   return false;
}

bool menu_rows_add_static_strings(const char *s, size_t len)
{
   unsigned i;
   if (!s || !len)
      return false;
   for (i = 0; i < menu_rows_static_count; i++)
      if (menu_rows_static_lo[i] == (uintptr_t)s)
         return true;
   if (menu_rows_static_count >= MENU_ROWS_STATIC_RANGES)
      return false;
   menu_rows_static_lo [menu_rows_static_count] = (uintptr_t)s;
   menu_rows_static_len[menu_rows_static_count] = len;
   menu_rows_static_count++;
   return true;
}

/* A list's string store (menu_rows_set_strings()): a chain of blocks,
 * the newest first, that strings are copied into one after another.
 * A block's bytes follow its header. */
typedef struct menu_string_store_block
{
   struct menu_string_store_block *next;
   size_t size;
   size_t used;
} menu_string_store_block_t;

/* VC8 rejects passing a pointer to a pointer-to-const to qsort or
 * free. Keep the index mutable and the borrowed blocks read-only. */
typedef struct menu_string_store_entry
{
   const menu_string_store_block_t *block;
} menu_string_store_entry_t;

struct menu_string_store
{
   menu_string_store_block_t *head;
   struct menu_string_store *source;
   struct menu_string_store *prefix; /* immutable tail of the block list */
   /* Cache a source block while borrowing, otherwise a local block used
    * by the row being cleared. Only the list owner updates this hint. */
   const menu_string_store_block_t *block_hint;
   menu_string_store_entry_t *source_index;
   size_t source_count;
   uintptr_t source_lo, source_hi;
   char *shared_label;
   size_t block_size;   /* of the next block: doubles up to the max */
   size_t max_block_size;
   /* Holders: the owner's one, plus one per menu_string_store_retain() */
   retro_atomic_int_t refs;
};

#define MENU_STRING_STORE_BLOCK_DEFAULT (16 * 1024)
#define MENU_STRING_STORE_BLOCK_MAX     (1024 * 1024)

#define MENU_STRING_STORE_DATA(b) ((char*)((b) + 1))

static menu_string_store_block_t *menu_string_store_block_new(size_t size)
{
   menu_string_store_block_t *block = (menu_string_store_block_t*)
      malloc(sizeof(*block) + size);
   if (!block)
      return NULL;
   block->next = NULL;
   block->size = size;
   block->used = 0;
   return block;
}

char *menu_string_store_alloc(struct menu_string_store *strings, size_t want)
{
   char *out;
   menu_string_store_block_t *head;

   if (!strings || !want || want > (size_t)-1 - sizeof(*head))
      return NULL;
   head = strings->head;

   if (!head || head->size - head->used < want)
   {
      menu_string_store_block_t *block;
      /* A string as big as half a block gets one of its own, kept
       * behind the newest so the room left in that one is not lost */
      if (want > strings->block_size / 2)
      {
         if (!(block = menu_string_store_block_new(want)))
            return NULL;
         if (head)
         {
            block->next   = head->next;
            head->next    = block;
         }
         else
            strings->head = block;
         block->used      = want;
         return MENU_STRING_STORE_DATA(block);
      }
      if (!(block = menu_string_store_block_new(strings->block_size)))
         return NULL;
      block->next         = head;
      strings->head       = block;
      head                = block;
      if (strings->block_size < strings->max_block_size)
      {
         if (strings->block_size > strings->max_block_size / 2)
            strings->block_size = strings->max_block_size;
         else
            strings->block_size *= 2;
      }
   }
   out         = MENU_STRING_STORE_DATA(head) + head->used;
   head->used += want;
   return out;
}

static char *menu_string_store_copy(struct menu_string_store *strings,
      const char *s, size_t len)
{
   char *out = menu_string_store_alloc(strings, len + 1);
   if (out)
      memcpy(out, s, len + 1);
   return out;
}

/* Rewinds the store for the next build: the largest block is kept,
 * empty, and the rest go back */
static void menu_string_store_rewind(struct menu_string_store *strings)
{
   menu_string_store_block_t *block;
   menu_string_store_block_t *keep = strings->head;
   menu_string_store_block_t *stop = strings->prefix ? strings->prefix->head : NULL;
   for (block = strings->head; block != stop; block = block->next)
      if (block->size > keep->size)
         keep = block;
   block = strings->head;
   while (block != stop)
   {
      menu_string_store_block_t *next = block->next;
      if (block != keep && block != (menu_string_store_block_t*)(strings + 1))
         free(block);
      block = next;
   }
   menu_string_store_release(strings->prefix);
   strings->prefix = NULL;
   menu_string_store_release(strings->source);
   strings->source = NULL;
   free(strings->source_index);
   strings->source_index = NULL;
   strings->source_count = 0;
   strings->block_hint = NULL;
   strings->shared_label = NULL;
   strings->head = keep;
   if (keep)
   {
      keep->next = NULL;
      keep->used = 0;
   }
}

struct menu_string_store *menu_string_store_new(size_t block_size)
{
   struct menu_string_store *strings;
   menu_string_store_block_t *first;
   size_t initial;
   if (!block_size)
      block_size = MENU_STRING_STORE_BLOCK_DEFAULT;
   else if (block_size > MENU_STRING_STORE_BLOCK_MAX)
      block_size = MENU_STRING_STORE_BLOCK_MAX;

   /* Short row labels and small borrowed views share the allocation
    * that holds the store itself. Bigger blocks stay lazy. */
   initial = block_size < 256 ? block_size : 256;
   strings = (struct menu_string_store*)malloc(sizeof(*strings)
         + sizeof(*first) + initial);
   if (!strings)
      return NULL;
   first = (menu_string_store_block_t*)(strings + 1);
   first->next = NULL;
   first->used = 0;
   first->size = initial;
   strings->source = NULL;
   strings->block_hint = NULL;
   strings->source_index = NULL;
   strings->source_count = 0;
   strings->shared_label = NULL;
   strings->prefix = NULL;
   strings->head       = first;
   strings->block_size = block_size;
   strings->max_block_size = MENU_STRING_STORE_BLOCK_MAX;
   retro_atomic_int_init(&strings->refs, 1);
   return strings;
}

struct menu_string_store *menu_string_store_new_limited(size_t block_size,
      size_t max_block_size)
{
   struct menu_string_store *strings = menu_string_store_new(block_size);
   if (strings && max_block_size < strings->max_block_size)
      strings->max_block_size = max_block_size < strings->block_size
            ? strings->block_size : max_block_size;
   return strings;
}

bool menu_string_store_limit_growth(struct menu_string_store *strings,
      size_t max_block_size)
{
   if (!strings || !max_block_size
         || retro_atomic_load_acquire_int(&strings->refs) != 1)
      return false;
   if (strings->block_size > max_block_size)
      strings->block_size = max_block_size;
   if (strings->max_block_size > max_block_size)
      strings->max_block_size = max_block_size;
   return true;
}

char *menu_string_store_dup(struct menu_string_store *strings,
      const char *s)
{
   if (!strings || !s)
      return NULL;
   return menu_string_store_copy(strings, s, strlen(s));
}

char *menu_string_store_dup_len(struct menu_string_store *strings,
      const char *s, size_t len)
{
   char *out;
   if (!strings || !s || len == (size_t)-1)
      return NULL;
   if ((out = menu_string_store_alloc(strings, len + 1)))
   {
      memcpy(out, s, len);
      out[len] = '\0';
   }
   return out;
}

static const menu_string_store_block_t *menu_string_store_find_block(
      const struct menu_string_store *strings, const char *s)
{
   const menu_string_store_block_t *block;
   uintptr_t p = (uintptr_t)s;
   for (block = strings->head; block; block = block->next)
      if (p - (uintptr_t)MENU_STRING_STORE_DATA(block) < block->size)
         return block;
   return NULL;
}

static bool menu_string_store_contains(const struct menu_string_store *strings,
      const char *s)
{
   return s == strings->shared_label || menu_string_store_find_block(strings, s);
}

bool menu_string_store_has(const struct menu_string_store *strings,
      const char *s)
{
   if (!strings || !s)
      return false;
   return menu_string_store_contains(strings, s)
         || (strings->source && menu_string_store_contains(strings->source, s));
}

bool menu_string_store_has_cached(const struct menu_string_store *strings,
      const char *s, const struct menu_string_store_block **hint)
{
   const menu_string_store_block_t *block = *hint;
   if (!strings || !s)
      return false;
   if (block && (uintptr_t)s - (uintptr_t)MENU_STRING_STORE_DATA(block)
         < block->size)
      return true;
   if ((block = menu_string_store_find_block(strings, s)))
   {
      *hint = block;
      return true;
   }
   return s == strings->shared_label
         || (strings->source && menu_string_store_contains(strings->source, s));
}

/* Only the list owner updates this hint. Retained readers use the
 * read-only membership test above. Sequential rows usually come from
 * the same source block, even on a playlist with many blocks. */
static bool menu_rows_borrowed(struct menu_string_store *strings, const char *s)
{
   const menu_string_store_block_t *block = strings->block_hint;
   uintptr_t p = (uintptr_t)s;
   if (block && p - (uintptr_t)MENU_STRING_STORE_DATA(block) < block->size)
      return true;
   /* Reject generated titles outside the source range without a block walk. */
   if (p < strings->source_lo || p >= strings->source_hi)
      return false;
   if (strings->source_index)
   {
      size_t lo = 0, hi = strings->source_count;
      while (lo < hi)
      {
         size_t mid = lo + (hi - lo) / 2;
         block = strings->source_index[mid].block;
         if (p < (uintptr_t)MENU_STRING_STORE_DATA(block))
            hi = mid;
         else
            lo = mid + 1;
      }
      block = lo ? strings->source_index[lo - 1].block : NULL;
      if (block && p - (uintptr_t)MENU_STRING_STORE_DATA(block) >= block->size)
         block = NULL;
   }
   else
      block = menu_string_store_find_block(strings->source, s);
   if (block)
      strings->block_hint = block;
   return block != NULL;
}

struct menu_string_store *menu_string_store_freeze_prefix(
      struct menu_string_store **store)
{
   struct menu_string_store *prefix = *store;
   struct menu_string_store *next;
   if (!prefix || prefix->prefix || prefix->source)
      return NULL;
   next = menu_string_store_new_limited(prefix->block_size, prefix->max_block_size);
   if (!next)
      return NULL;
   /* Transfer the walk's reference. New allocations only modify blocks
    * ahead of the snapshot, including oversized strings after the head. */
   next->head->next = prefix->head;
   next->prefix = prefix;
   *store = next;
   return prefix;
}

void menu_string_store_retain(struct menu_string_store *strings)
{
   if (strings)
      retro_atomic_fetch_add_int(&strings->refs, 1);
}

void menu_string_store_release(struct menu_string_store *strings)
{
   menu_string_store_block_t *block, *stop;
   if (!strings || retro_atomic_fetch_sub_int(&strings->refs, 1) != 1)
      return;
   stop = strings->prefix ? strings->prefix->head : NULL;
   block = strings->head;
   while (block != stop)
   {
      menu_string_store_block_t *next = block->next;
      if (block != (menu_string_store_block_t*)(strings + 1))
         free(block);
      block = next;
   }
   menu_string_store_release(strings->prefix);
   menu_string_store_release(strings->source);
   free(strings->source_index);
   free(strings);
}

static void menu_string_store_free(menu_rows_t *list)
{
   menu_string_store_release(list->strings);
   list->strings = NULL;
}

bool menu_rows_set_strings(menu_rows_t *list, size_t block_size)
{
   if (!list)
      return false;
   if (!list->strings)
      list->strings = menu_string_store_new(block_size);
   return list->strings != NULL;
}

static int menu_string_store_compare_blocks(const void *a, const void *b)
{
   const menu_string_store_block_t *left =
         ((const menu_string_store_entry_t*)a)->block;
   const menu_string_store_block_t *right =
         ((const menu_string_store_entry_t*)b)->block;
   uintptr_t x = (uintptr_t)MENU_STRING_STORE_DATA(left);
   uintptr_t y = (uintptr_t)MENU_STRING_STORE_DATA(right);
   return (x > y) - (x < y);
}

bool menu_rows_borrow_strings(menu_rows_t *list, struct menu_string_store *source)
{
   struct menu_string_store *strings;
   const menu_string_store_block_t *block;
   size_t count = 0, i = 0;
   if (!list || !source || source->source || !menu_rows_set_strings(list, 0))
      return false;
   strings = list->strings;
   if (strings->source == source)
      return true;
   /* A retained store cannot itself acquire a source. This also
    * prevents cycles and keeps the ownership chain one level deep. */
   if (strings == source || strings->source
         || retro_atomic_load_acquire_int(&strings->refs) != 1)
      return false;
   menu_string_store_retain(source);
   strings->block_hint = NULL;
   strings->source = source;
   strings->source_lo = (uintptr_t)-1;
   strings->source_hi = 0;
   for (block = source->head; block; block = block->next)
   {
      uintptr_t lo = (uintptr_t)MENU_STRING_STORE_DATA(block);
      uintptr_t hi = lo + block->size;
      if (lo < strings->source_lo)
         strings->source_lo = lo;
      if (hi > strings->source_hi)
         strings->source_hi = hi;
      count++;
   }
   /* A name-sorted directory can jump between many source blocks. Index
    * larger stores by address; allocation failure keeps the linear path. */
   if (count >= 8 && count <= (size_t)-1 / sizeof(*strings->source_index))
   {
      strings->source_index = (menu_string_store_entry_t*)
            malloc(count * sizeof(*strings->source_index));
      if (strings->source_index)
      {
         for (block = source->head; block; block = block->next)
            strings->source_index[i++].block = block;
         strings->source_count = count;
         qsort(strings->source_index, count, sizeof(*strings->source_index),
               menu_string_store_compare_blocks);
      }
   }
   return true;
}

/* Keep one commonly repeated label in the destination list's store. */
const char *menu_rows_shared_label(menu_rows_t *list, const char *label)
{
   struct menu_string_store *strings;
   if (!label || !*label || !menu_rows_set_strings(list, 256))
      return label;
   strings = list->strings;
   if (!strings->shared_label || strcmp(strings->shared_label, label))
      strings->shared_label = menu_string_store_dup(strings, label);
   return strings->shared_label ? strings->shared_label : label;
}

static char *menu_rows_strdup(const menu_rows_t *list, const char *s)
{
   if (!s)
      return NULL;
   if (!*s)
      return menu_rows_empty_str;
   if (menu_rows_is_static(s))
      return (char*)s;
   if (list->strings)
   {
      char *out;
      const menu_string_store_block_t *head = list->strings->head;
      /* Directory builders often append a string they just wrote here. */
      if (head && (uintptr_t)s - (uintptr_t)MENU_STRING_STORE_DATA(head) < head->used)
         return (char*)s;
      if (list->strings->source && menu_rows_borrowed(list->strings, s))
         return (char*)s;
      out = menu_string_store_copy(list->strings, s, strlen(s));
      if (out)
         return out;
   }
   return strdup(s);
}

/* Both owned and borrowed blocks outlive the row. */
static bool menu_string_store_keeps(struct menu_string_store *strings,
      const char *s)
{
   const menu_string_store_block_t *block;
   if (strings->source)
      return menu_rows_borrowed(strings, s) || menu_string_store_contains(strings, s);
   if (s == strings->shared_label)
      return true;
   block = strings->block_hint;
   if (block && (uintptr_t)s - (uintptr_t)MENU_STRING_STORE_DATA(block) < block->size)
      return true;
   block = menu_string_store_find_block(strings, s);
   if (block)
      strings->block_hint = block;
   return block != NULL;
}

static INLINE void menu_rows_strfree(const menu_rows_t *list, char *s)
{
   if (     s
         && s != menu_rows_empty_str
         && !menu_rows_is_static(s)
         && !(list->strings && menu_string_store_keeps(list->strings, s)))
      free(s);
}

static INLINE void menu_rows_clear_strings(const menu_rows_t *list,
      struct menu_row *item)
{
   /* Static and pooled rows may use the same text twice. */
   if (item->path != item->label)
      menu_rows_strfree(list, item->path);
   menu_rows_strfree(list, item->label);
   menu_rows_strfree(list, item->alt);
   item->path  = NULL;
   item->label = NULL;
   item->alt   = NULL;
}

static bool menu_rows_deinitialize_internal(menu_rows_t *list)
{
   size_t i;
   for (i = 0; i < list->size; i++)
   {
      menu_rows_free_userdata(list, i);
      menu_rows_free_actiondata(list, i);

      menu_rows_clear_strings(list, &list->list[i]);
   }
   if (list->list)
      free(list->list);
   list->list = NULL;
   menu_string_store_free(list);
   return true;
}

bool menu_rows_reserve(menu_rows_t *list, size_t nitems)
{
   const size_t item_size = sizeof(struct menu_row);
   struct menu_row *new_data;

   if (nitems < list->capacity || nitems > (size_t)-1/item_size)
      return false;
   if (nitems == list->capacity)
      return true;

   if (!list->list)
   {
      /* Let the allocator supply zeroed pages for large initial reserves. */
      if (!(new_data = (struct menu_row*)calloc(nitems, item_size)))
         return false;
   }
   else
   {
      if (!(new_data = (struct menu_row*)realloc(list->list, nitems * item_size)))
         return false;
      memset(&new_data[list->capacity], 0, item_size * (nitems - list->capacity));
   }

   list->list     = new_data;
   list->capacity = nitems;

   return true;
}

/* Small stacks grow quickly. Large views grow by half to limit spare rows.
 * Builders with a known row count reserve it directly. */
static bool menu_rows_make_room(menu_rows_t *rows)
{
   size_t growth;
   if (rows->size < rows->capacity)
      return true;
   growth = rows->capacity < 64 ? rows->capacity + 1 : rows->capacity / 2;
   return growth <= (size_t)-1 - rows->capacity
         && menu_rows_reserve(rows, rows->capacity + growth);
}

static INLINE bool menu_row_init(const menu_rows_t *list,
    struct menu_row *item,
    const char *path, const char *label, unsigned type,
    size_t directory_ptr, size_t entry_idx)
{
    /* NULL-gate both strdup calls: strdup(NULL) is undefined
     * behaviour (glibc crashes).  The sibling menu_rows_append
     * uses the same gating pattern.  Callers have been seen to
     * pass NULL path here via menu_entries_prepend when
     * msg_hash_to_str returns NULL for an enum that no active
     * language handler recognises. */
    item->path          = menu_rows_strdup(list, path);
    item->label         = list->strings && label == list->strings->shared_label
       ? list->strings->shared_label : menu_rows_strdup(list, label);
    if ((path && !item->path) || (label && !item->label))
    {
       /* At least one pointer is NULL on failure. */
       menu_rows_strfree(list, item->path ? item->path : item->label);
       return false;
    }
    item->alt           = NULL;
    item->type          = type;
    item->directory_ptr = (uint32_t)directory_ptr;
    item->entry_idx     = entry_idx;
    item->userdata      = NULL;
    item->actiondata    = NULL;
    return true;
}

bool menu_rows_insert(menu_rows_t *list,
      const char *path, const char *label,
      unsigned type, size_t directory_ptr,
      size_t entry_idx,
      size_t idx)
{
   struct menu_row item;

   if (idx > list->size)
      return false;

   if (!menu_rows_make_room(list))
      return false;

   if (!menu_row_init(list, &item, path, label, type, directory_ptr,
            entry_idx))
      return false;

   /* Shift elements to the right using memmove */
   if (idx < list->size)
      memmove(&list->list[idx + 1], &list->list[idx],
            (list->size - idx) * sizeof(struct menu_row));

   list->list[idx] = item;
   list->size++;

   return true;
}

bool menu_rows_append(menu_rows_t *list,
      const char *path, const char *label,
      unsigned type, size_t directory_ptr,
      size_t entry_idx)
{
   size_t idx = list->size;
   if (!menu_rows_make_room(list))
      return false;

   if (!menu_row_init(list, &list->list[idx], path, label,
            type, directory_ptr, entry_idx))
      return false;

   list->size++;

   return true;
}

bool menu_rows_append_owned(menu_rows_t *list,
      char *path, const char *label,
      unsigned type, size_t directory_ptr,
      size_t entry_idx)
{
   struct menu_row *item;
   size_t idx = list->size;
   if (!path)
      return menu_rows_append(list, NULL, label, type,
            directory_ptr, entry_idx);
   if (!*path)
   {
      /* Empty paths share one static string; the buffer goes now. */
      if (!menu_rows_append(list, "", label, type, directory_ptr, entry_idx))
         return false;
      free(path);
      return true;
   }
   if (!menu_rows_make_room(list))
      return false;
   item        = &list->list[idx];
   /* A directory walk can already have placed the label in this
    * list's store. Its lifetime then covers the whole row. */
   item->label = label && *label && list->strings
         && menu_string_store_has(list->strings, label)
         ? (char*)label : menu_rows_strdup(list, label);
   if (label && !item->label)
      return false;
   /* The heap string is the entry's from here: no copy made. */
   item->path          = path;
   item->alt           = NULL;
   item->type          = type;
   item->directory_ptr = (uint32_t)directory_ptr;
   item->entry_idx     = entry_idx;
   item->userdata      = NULL;
   item->actiondata    = NULL;
   list->size++;
   return true;
}

void menu_rows_pop(menu_rows_t *list, size_t *directory_ptr)
{
   if (!list)
      return;

   if (list->size != 0)
   {
      --list->size;

      /* Every allocation the entry owns goes back here, matching
       * menu_rows_deinitialize_internal. The two helpers clear the
       * slot as they go, so a caller that has already released
       * userdata or actiondata itself - menu_list_pop_stack does,
       * through the driver's list_free hook - passes through them. */
      menu_rows_free_userdata  (list, list->size);
      menu_rows_free_actiondata(list, list->size);

      menu_rows_clear_strings(list, &list->list[list->size]);
   }

   /* A list that never had an entry has no backing array to read a
    * directory_ptr out of. */
   if (directory_ptr && list->list)
      *directory_ptr = list->list[list->size].directory_ptr;
}

void menu_rows_free(menu_rows_t *list)
{
   if (!list)
      return;
   menu_rows_deinitialize_internal(list);
   free(list);
}

bool menu_rows_deinitialize(menu_rows_t *list)
{
   if (!list)
      return false;
   if (!menu_rows_deinitialize_internal(list))
      return false;
   list->capacity = 0;
   list->size     = 0;
   list->browser_status = 0;
   list->browser_sortable = false;
   list->browser_preview = false;
   return true;
}

static void menu_rows_clear_internal(menu_rows_t *list, bool actions)
{
   size_t i;

   if (!list)
      return;

   for (i = 0; i < list->size; i++)
   {
      struct menu_row *item;
      if (actions)
         menu_rows_free_actiondata(list, i);
      item = &list->list[i];
      menu_rows_clear_strings(list, item);
   }

   list->size = 0;
   list->browser_status = 0;
   list->browser_sortable = false;
   list->browser_preview = false;
   /* Rewound only while no one else holds it: a holder keeps reading
    * what is in its blocks */
   if (list->strings)
   {
      if (retro_atomic_load_acquire_int(&list->strings->refs) == 1)
         menu_string_store_rewind(list->strings);
      else
      {
         menu_string_store_release(list->strings);
         list->strings = menu_string_store_new(0);
      }
   }
}

void menu_rows_clear(menu_rows_t *list)
{
   menu_rows_clear_internal(list, false);
}

void menu_rows_clear_with_actiondata(menu_rows_t *list)
{
   menu_rows_clear_internal(list, true);
}

/* Releases an entry's label and clears the slot.
 *
 * The label may be the shared empty string rather than an allocation of
 * its own, so it cannot be handed to free(). Callers outside this file
 * that want to relabel an entry -- the menu drivers do, on the stack
 * top -- have to come through here or through
 * menu_rows_set_label_at_offset() rather than free()ing the pointer
 * themselves. */
void menu_rows_free_label(menu_rows_t *list, size_t idx)
{
   if (!list || idx >= list->size)
      return;
   menu_rows_strfree(list, list->list[idx].label);
   list->list[idx].label = NULL;
}

void menu_rows_set_label_at_offset(menu_rows_t *list, size_t idx,
      const char *label)
{
   if (!list || !label)
      return;
   menu_rows_strfree(list, list->list[idx].label);
   list->list[idx].label = menu_rows_strdup(list, label);
}

char *menu_rows_alloc_alt(menu_rows_t *list, size_t idx, size_t len)
{
   char *out;
   if (!list || idx >= list->size || len == (size_t)-1)
      return NULL;
   if (!len)
      out = menu_rows_empty_str;
   else
   {
      out = list->strings ? menu_string_store_alloc(list->strings, len + 1) : NULL;
      if (!out && !(out = (char*)malloc(len + 1)))
         return NULL;
      out[len] = '\0';
   }
   if (list->list[idx].alt)
      menu_rows_strfree(list, list->list[idx].alt);
   list->list[idx].alt = out;
   return out;
}

void menu_rows_set_alt_at_offset(menu_rows_t *list, size_t idx,
      const char *alt)
{
   if (!list || !alt)
      return;
   menu_rows_strfree(list, list->list[idx].alt);
   list->list[idx].alt = list->strings && alt == list->strings->shared_label
         ? list->strings->shared_label : menu_rows_strdup(list, alt);
}

static int menu_rows_alt_cmp(const void *a_, const void *b_)
{
   const struct menu_row *a = (const struct menu_row*)a_;
   const struct menu_row *b = (const struct menu_row*)b_;
   const char *cmp_a         = a->alt ? a->alt : a->path;
   const char *cmp_b         = b->alt ? b->alt : b->path;
   return strcasecmp(cmp_a, cmp_b);
}

void menu_rows_sort_on_alt(menu_rows_t *list)
{
   if (list && list->size > 1)
      qsort(list->list, list->size, sizeof(list->list[0]), menu_rows_alt_cmp);
}

void menu_rows_free_actiondata(const menu_rows_t *list, size_t idx)
{
   if (!list)
      return;
   if (list->list[idx].actiondata)
   {
      if (list->actiondata_free)
         list->actiondata_free(list->list[idx].actiondata);
      else
         free(list->list[idx].actiondata);
   }
   list->list[idx].actiondata = NULL;
}

void menu_rows_free_userdata(const menu_rows_t *list, size_t idx)
{
   if (!list)
      return;
   if (list->list[idx].userdata)
   {
      if (list->userdata_free)
         list->userdata_free(list->list[idx].userdata);
      else
         free(list->list[idx].userdata);
   }
   list->list[idx].userdata = NULL;
}

bool menu_rows_search(const menu_rows_t *list, const char *needle, size_t *idx)
{
   size_t i, needle_len;
   bool ret        = false;

   if (!list || !list->size || !needle)
      return false;

   needle_len = strlen(needle);
   for (i = 0; i < list->size; i++)
   {
      const char *str = NULL;
      const char *alt = list->list[i].alt
            ? list->list[i].alt
            : list->list[i].path;

      if (!alt)
      {
         alt = list->list[i].label;
         if (!alt)
            continue;
      }

      if ((str = compat_strcasestr_len(alt, needle, needle_len)) == alt)
      {
         /* Found match with first chars, best possible match. */
         *idx = i;
         ret  = true;
         break;
      }
      else if (str && !ret)
      {
         /* Found mid-string match, but try to find a match with
          * first characters before we settle. */
         *idx = i;
         ret  = true;
      }
   }

   return ret;
}
