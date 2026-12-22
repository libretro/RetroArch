#ifndef AUDIO_DEVICE_LIST_H
#define AUDIO_DEVICE_LIST_H

#include <stdlib.h>
#include <string.h>
#include <string/stdstring.h>

struct audio_device_entry
{
   const char *name;
   void *backend_data; /* Owned GUID or endpoint ID, when present. */
   int value;          /* Backend-specific index or sample rate. */
};

struct audio_name_block
{
   struct audio_name_block *next;
};

struct audio_device_list
{
   size_t size, capacity, available;
   struct audio_device_entry *entries;
   struct audio_name_block *blocks;
   char *next_name;
   struct audio_device_entry first[4];
   char names[128];
};

static INLINE struct audio_device_list *audio_device_list_new(void)
{
   struct audio_device_list *list = (struct audio_device_list*)calloc(1, sizeof(*list));
   if (list)
   {
      list->entries   = list->first;
      list->capacity  = sizeof(list->first) / sizeof(*list->first);
      list->next_name = list->names;
      list->available = sizeof(list->names);
   }
   return list;
}

static INLINE char *audio_device_list_append_alloc(struct audio_device_list *list,
      size_t len, int value)
{
   struct audio_device_entry *entry;
   char *name;
   if (!list || len == (size_t)-1)
      return NULL;
   len++;
   if (list->size == list->capacity)
   {
      struct audio_device_entry *entries;
      bool inline_entries = list->entries == list->first;
      if (list->capacity > (size_t)-1 / sizeof(*entries) / 2)
         return NULL;
      entries = (struct audio_device_entry*)realloc(
            inline_entries ? NULL : list->entries,
            list->capacity * 2 * sizeof(*entries));
      if (!entries)
         return NULL;
      if (inline_entries)
         memcpy(entries, list->first, list->size * sizeof(*entries));
      list->entries = entries;
      list->capacity *= 2;
   }
   if (len > list->available)
   {
      struct audio_name_block *block;
      size_t capacity = len < 512 ? 512 : len;
      if (capacity > (size_t)-1 - sizeof(*block))
         return NULL;
      block = (struct audio_name_block*)malloc(sizeof(*block) + capacity);
      if (!block)
         return NULL;
      block->next = list->blocks;
      list->blocks = block;
      list->next_name = (char*)(block + 1);
      list->available = capacity;
   }
   name = list->next_name;
   list->next_name += len;
   list->available -= len;
   entry = &list->entries[list->size++];
   entry->name = name;
   entry->value = value;
   entry->backend_data = NULL;
   return name;
}

static INLINE bool audio_device_list_append(struct audio_device_list *list,
      const char *name, int value)
{
   size_t len = strlen(name);
   char *dest = audio_device_list_append_alloc(list, len, value);
   if (!dest)
      return false;
   memcpy(dest, name, len + 1);
   return true;
}

static INLINE void audio_device_list_free(struct audio_device_list *list)
{
   size_t i;
   if (!list)
      return;
   while (list->blocks)
   {
      struct audio_name_block *block = list->blocks;
      list->blocks = block->next;
      free(block);
   }
   for (i = 0; i < list->size; i++)
      free(list->entries[i].backend_data);
   if (list->entries != list->first)
      free(list->entries);
   free(list);
}

/* PulseAudio and PipeWire publish independent name/index snapshots. */
static INLINE struct audio_device_list *audio_device_list_snapshot(
      const struct audio_device_list *source)
{
   size_t i;
   struct audio_device_list *copy;
   if (!source || !(copy = audio_device_list_new()))
      return NULL;
   /* The registry is stable for the duration of a snapshot. Reserve its
    * known entry count before copying names into the independent list. */
   if (source->size > copy->capacity)
   {
      struct audio_device_entry *entries = NULL;
      if (source->size <= (size_t)-1 / sizeof(*entries))
         entries = (struct audio_device_entry*)malloc(source->size * sizeof(*entries));
      if (!entries)
      {
         audio_device_list_free(copy);
         return NULL;
      }
      copy->entries = entries;
      copy->capacity = source->size;
   }
   for (i = 0; i < source->size; i++)
      if (!audio_device_list_append(copy, source->entries[i].name,
               source->entries[i].value))
      {
         audio_device_list_free(copy);
         return NULL;
      }
   return copy;
}

static INLINE int audio_device_list_find(const struct audio_device_list *list,
      const char *name)
{
   size_t i;
   if (list && name)
      for (i = 0; i < list->size; i++)
         if (string_is_equal_noncase(list->entries[i].name, name))
            return (int)i;
   return -1;
}

#endif
