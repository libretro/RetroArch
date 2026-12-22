#ifndef LIBRETRO_PATH_LIST_H
#define LIBRETRO_PATH_LIST_H

#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <boolean.h>
#include <retro_inline.h>

/* Directory and archive rows borrow names from blocks owned by the listing.
 * Reordering rows never moves the names or detaches their metadata. */
struct path_entry
{
   char *name;
   int type;
   bool has_stat;
   int64_t stat_value;
};

struct path_list_block
{
   struct path_list_block *next;
};

struct path_list
{
   struct path_entry *entries;
   size_t size, capacity;
   struct path_list_block *blocks;
   char *next_name;
   size_t available;
};

static INLINE struct path_list *path_list_new(void)
{
   return (struct path_list*)calloc(1, sizeof(struct path_list));
}

static INLINE void path_list_clear(struct path_list *list)
{
   while (list->blocks)
   {
      struct path_list_block *block = list->blocks;
      list->blocks = block->next;
      free(block);
   }
   free(list->entries);
   memset(list, 0, sizeof(*list));
}

static INLINE void path_list_free(struct path_list *list)
{
   if (list)
   {
      path_list_clear(list);
      free(list);
   }
}

static INLINE char *path_list_append_alloc(struct path_list *list, size_t len, int type)
{
   struct path_entry *entry;
   char *name;
   if (len >= (size_t)-1 - sizeof(struct path_list_block))
      return NULL;
   if (list->size == list->capacity)
   {
      size_t capacity = list->capacity ? list->capacity * 2 : 8;
      if (list->capacity > (size_t)-1 / sizeof(*entry) / 2)
         return NULL;
      entry = (struct path_entry*)realloc(list->entries, capacity * sizeof(*entry));
      if (!entry)
         return NULL;
      list->entries = entry;
      list->capacity = capacity;
   }
   if (list->available <= len)
   {
      struct path_list_block *block;
      size_t capacity = len < 512 ? 512 : len + 1;
      block = (struct path_list_block*)malloc(sizeof(*block) + capacity);
      if (!block)
         return NULL;
      block->next = list->blocks;
      list->blocks = block;
      list->next_name = (char*)(block + 1);
      list->available = capacity;
   }
   entry = &list->entries[list->size++];
   name = list->next_name;
   name[len] = '\0';
   list->next_name += len + 1;
   list->available -= len + 1;
   entry->name = name;
   entry->type = type;
   entry->has_stat = false;
   entry->stat_value = 0;
   return name;
}

static INLINE bool path_list_append_n(struct path_list *list, const char *path,
      size_t len, int type)
{
   char *name = path_list_append_alloc(list, len, type);
   if (!name)
      return false;
   memcpy(name, path, len);
   return true;
}

#endif
