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

#include <stdint.h>
#include <string.h>
#include <boolean.h>
#include <array/rbuf.h>

struct savefile_slot
{
   unsigned type;
   uint32_t offset;
};

struct savefile_list
{
   struct savefile_slot *slots;
   char *paths;
};

static bool savefile_list_append(struct savefile_list *list,
      const char *path, unsigned type)
{
   struct savefile_slot slot;
   size_t start, count, bytes;
   if (!list || !path)
      return false;
   start = RBUF_LEN(list->paths);
   count = RBUF_LEN(list->slots);
   bytes = strlen(path) + 1;
   if (bytes > MIN(SIZE_MAX / 4, UINT32_MAX) - start ||
         count >= SIZE_MAX / 4 / sizeof(slot))
      return false;
   if (!RBUF_TRYFIT(list->slots, count + 1) ||
         RBUF_RESIZE(list->paths, start + bytes) != start + bytes)
      return false;
   slot.type   = type;
   slot.offset = (uint32_t)start;
   memcpy(list->paths + start, path, bytes);
   RBUF_PUSH(list->slots, slot);
   return true;
}

static const char *savefile_list_path(const struct savefile_list *list, size_t i)
{
   return list->paths + list->slots[i].offset;
}

static void savefile_list_free(struct savefile_list *list)
{
   if (list)
   {
      RBUF_FREE(list->slots);
      RBUF_FREE(list->paths);
      free(list);
   }
}

#endif
