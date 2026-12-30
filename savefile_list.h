/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2016 - Daniel De Matteis
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef RARCH_SAVEFILE_LIST_H
#define RARCH_SAVEFILE_LIST_H

#include <ctype.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <boolean.h>
#include <file/file_path.h>

enum savefile_file_state
{
   SAVEFILE_FILE_UNKNOWN = 0,
   SAVEFILE_FILE_NONE,
   SAVEFILE_FILE_HELD
};

/* What a save's file was last known to hold */
struct savefile_file
{
   uint32_t crc;
   uint32_t size;
   enum savefile_file_state state;
};

struct savefile_slot
{
   struct savefile_file file;
   unsigned type;
   uint32_t offset;
   /* There is a note of a recovery file with what this session has */
   bool noted;
   /* The file there could not be read, nor moved out of the way */
   bool unread;
};

/* Slots follow the header, then the path bytes. Offsets stay relative
 * to the paths when growing the slot array moves the strings. */
struct savefile_list
{
   size_t count;
   size_t slot_capacity;
   size_t bytes;
   size_t path_capacity;
};

static const struct savefile_slot *savefile_list_slots(const struct savefile_list *list)
{
   return (const struct savefile_slot*)(list + 1);
}

static const char *savefile_list_path(const struct savefile_list *list, size_t i)
{
   const struct savefile_slot *slots = savefile_list_slots(list);
   return (const char*)(slots + list->slot_capacity) + slots[i].offset;
}

static bool savefile_list_reserve(struct savefile_list **owner,
      size_t add_slots, size_t add_bytes)
{
   struct savefile_list *list = *owner;
   size_t old_slots = list ? list->slot_capacity : 0;
   size_t old_bytes = list ? list->path_capacity : 0;
   size_t slots = list ? list->count : 0;
   size_t bytes = list ? list->bytes : 0;
   size_t header;

   if (add_bytes > UINT32_MAX - bytes || add_slots > SIZE_MAX - slots)
      return false;
   slots += add_slots;
   bytes += add_bytes;
   if (slots <= old_slots && bytes <= old_bytes)
      return true;
   if (slots <= old_slots)
      slots = old_slots;
   else if (old_slots <= SIZE_MAX / 2 && slots < old_slots * 2)
      slots = old_slots * 2;
   if (bytes <= old_bytes)
      bytes = old_bytes;
   else if (old_bytes <= UINT32_MAX / 2 && bytes < old_bytes * 2)
      bytes = old_bytes * 2;
   if (slots > (SIZE_MAX - sizeof(*list)) / sizeof(struct savefile_slot))
      return false;
   header = sizeof(*list) + slots * sizeof(struct savefile_slot);
   if (bytes > SIZE_MAX - header ||
         !(list = (struct savefile_list*)realloc(list, header + bytes)))
      return false;
   if (!old_slots)
      list->count = list->bytes = 0;
   else if (list->bytes && slots != old_slots)
   {
      struct savefile_slot *base = (struct savefile_slot*)(list + 1);
      memmove(base + slots, base + old_slots, list->bytes);
   }
   list->slot_capacity = slots;
   list->path_capacity = bytes;
   *owner = list;
   return true;
}

/* Return the final destination for an already reserved path. */
static char *savefile_list_push(struct savefile_list *list, unsigned type, size_t bytes)
{
   struct savefile_slot *slots = (struct savefile_slot*)(list + 1);
   size_t offset = list->bytes;
   slots[list->count].offset = (uint32_t)offset;
   slots[list->count].unread = false;
   slots[list->count].noted  = false;
   slots[list->count].file.crc   = 0;
   slots[list->count].file.size  = 0;
   slots[list->count].file.state = SAVEFILE_FILE_UNKNOWN;
   slots[list->count++].type = type;
   list->bytes += bytes;
   return (char*)(slots + list->slot_capacity) + offset;
}

/* What @path has after @name, or NULL if it does not start with it. In any
 * case, and with any separator where there are two: a frontend's own names
 * can mix them. */
static const char *savefile_path_after(const char *path, const char *name)
{
   for (; *name; path++, name++)
      if (     tolower((unsigned char)*path) != tolower((unsigned char)*name)
            && !(PATH_CHAR_IS_SLASH(*path) && PATH_CHAR_IS_SLASH(*name)))
         return NULL;
   return path;
}

static bool savefile_list_append(struct savefile_list **owner,
      const char *path, unsigned type)
{
   size_t bytes;
   if (!path)
      return false;
   bytes = strlen(path) + 1;
   if (!savefile_list_reserve(owner, 1, bytes))
      return false;
   memcpy(savefile_list_push(*owner, type, bytes), path, bytes);
   return true;
}

#endif
