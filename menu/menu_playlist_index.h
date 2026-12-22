#ifndef RARCH_MENU_PLAYLIST_INDEX_H
#define RARCH_MENU_PLAYLIST_INDEX_H

#include <string.h>
#include "menu_rows.h"

/* Rows own the paths and nodes. Zero is empty, other slots hold row + 1. */
struct menu_playlist_index
{
   uint32_t *slots;
   size_t capacity;
   size_t count;
};

static INLINE void menu_playlist_index_begin(struct menu_playlist_index *idx,
      size_t rows)
{
   size_t capacity = 1;
   idx->count = 0;
   if (!rows || rows > UINT32_MAX)
      return;
   while (capacity / 2 < rows)
   {
      if (capacity > SIZE_MAX / sizeof(*idx->slots) / 2)
         return;
      capacity *= 2;
   }
   if (capacity > idx->capacity)
   {
      uint32_t *slots = (uint32_t*)realloc(idx->slots, capacity * sizeof(*slots));
      if (!slots)
      {
         free(idx->slots);
         idx->slots = NULL;
         idx->capacity = 0;
         return;
      }
      idx->slots = slots;
      idx->capacity = capacity;
   }
   memset(idx->slots, 0, idx->capacity * sizeof(*idx->slots));
}

static INLINE size_t menu_playlist_index_slot(const struct menu_playlist_index *idx,
      const menu_rows_t *rows, const char *path)
{
   const unsigned char *p = (const unsigned char*)path;
   uint32_t hash = 2166136261U;
   size_t slot;
   while (*p)
      hash = (hash ^ *p++) * 16777619U;
   slot = hash & (idx->capacity - 1);
   while (idx->slots[slot] &&
         strcmp(rows->list[idx->slots[slot] - 1].path, path))
      slot = (slot + 1) & (idx->capacity - 1);
   return slot;
}

static INLINE void menu_playlist_index_add(struct menu_playlist_index *idx,
      const menu_rows_t *rows, size_t row)
{
   size_t slot;
   if (idx->capacity / 2 < rows->size)
      return;
   slot = menu_playlist_index_slot(idx, rows, rows->list[row].path);
   if (!idx->slots[slot])
      idx->count++;
   idx->slots[slot] = (uint32_t)(row + 1);
}

static INLINE void *menu_playlist_index_get(const struct menu_playlist_index *idx,
      const menu_rows_t *rows, const char *path)
{
   uint32_t row;
   if (!idx->count || !path)
      return NULL;
   row = idx->slots[menu_playlist_index_slot(idx, rows, path)];
   return row ? rows->list[row - 1].userdata : NULL;
}

static INLINE void menu_playlist_index_free(struct menu_playlist_index *idx)
{
   free(idx->slots);
   idx->slots = NULL;
   idx->capacity = idx->count = 0;
}
#endif
