/* Copyright  (C) 2010-2020 The RetroArch team
 *
 * ---------------------------------------------------------------------------------------
 * The following license statement only applies to this file (nested_list.c).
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

#include <string.h>

#include <compat/strl.h>
#include <stdint.h>
#include <stdlib.h>

#include <lists/nested_list.h>

/* Enumeration uses insertion order. Lookup probes the second column. */
struct nested_list_slot
{
   nested_list_item_t *item;
   nested_list_item_t *lookup;
};

struct nested_list
{
   struct nested_list_slot *slots;
   size_t count;
   size_t capacity;
};

struct nested_list_item
{
   nested_list_item_t *parent_item;
   nested_list_t *parent_list;
   nested_list_t children;
   const void *value;
   size_t id_len;
   uint32_t hash;
   char id[1];
};

static void nested_list_clear(nested_list_t *list)
{
   size_t i;
   for (i = 0; i < list->count; i++)
   {
      nested_list_item_t *item = list->slots[i].item;
      nested_list_clear(&item->children);
      free(item);
   }
   free(list->slots);
}

/**
 * nested_list_init:
 *
 * Creates a new empty nested list. Returned pointer
 * must be freed using nested_list_free.
 *
 * Returns: Valid nested_list_t pointer if successful,
 * otherwise NULL.
 */
nested_list_t *nested_list_init(void)
{
   return (nested_list_t*)calloc(1, sizeof(nested_list_t));
}

/**
 * nested_list_free:
 * @list : pointer to nested_list_t object
 *
 * Frees specified nested list.
 */
void nested_list_free(nested_list_t *list)
{
   if (list)
   {
      nested_list_clear(list);
      free(list);
   }
}

/***********/
/* Setters */
/***********/

static size_t nested_list_slot(const nested_list_t *list, const char *id,
      size_t len, uint32_t hash)
{
   size_t slot = hash & (list->capacity - 1);
   const nested_list_item_t *item;
   while ((item = list->slots[slot].lookup))
   {
      if (item->hash == hash && item->id_len == len && !memcmp(item->id, id, len))
         break;
      slot = (slot + 1) & (list->capacity - 1);
   }
   return slot;
}

/* Grow both columns together. Item addresses and borrowed ids stay stable. */
static bool nested_list_grow(nested_list_t *list)
{
   size_t i, capacity = list->capacity ? list->capacity * 2 : 8;
   struct nested_list_slot *slots;
   if (capacity <= list->capacity || capacity > (size_t)-1 / sizeof(*slots))
      return false;
   slots = (struct nested_list_slot*)realloc(list->slots, capacity * sizeof(*slots));
   if (!slots)
      return false;
   list->slots = slots;
   list->capacity = capacity;
   for (i = 0; i < capacity; i++)
      slots[i].lookup = NULL;
   for (i = 0; i < list->count; i++)
   {
      nested_list_item_t *item = slots[i].item;
      slots[nested_list_slot(list, item->id, item->id_len, item->hash)].lookup = item;
   }
   return true;
}

static nested_list_item_t *nested_list_walk(nested_list_t *list,
      const char *address, const char *delim, bool add, const void *value)
{
   nested_list_item_t *parent = NULL;
   size_t width = delim ? strlen(delim) : 0;
   if (!list || !address)
      return NULL;
   while (*address)
   {
      const char *id = address;
      const char *end = width ? strstr(id, delim) : NULL;
      size_t len = end ? (size_t)(end - id) : strlen(id);
      size_t i, slot = 0;
      uint32_t hash = 2166136261U;
      nested_list_item_t *item = NULL;
      address = end ? end + width : id + len;
      while (width && !strncmp(address, delim, width))
         address += width;
      if (!len)
         continue;
      for (i = 0; i < len; i++)
         hash = (hash ^ (unsigned char)id[i]) * 16777619U;
      if (list->capacity)
      {
         slot = nested_list_slot(list, id, len, hash);
         item = list->slots[slot].lookup;
      }
      if (item)
      {
         if (add && !*address)
            return NULL;
      }
      else
      {
         if (!add || len > (size_t)-1 - sizeof(*item))
            return NULL;
         if (list->count >= list->capacity / 2)
         {
            if (!nested_list_grow(list))
               return NULL;
            slot = nested_list_slot(list, id, len, hash);
         }
         if (!(item = (nested_list_item_t*)calloc(1, sizeof(*item) + len)))
            return NULL;
         item->parent_item = parent;
         item->parent_list = list;
         item->value = *address ? NULL : value;
         item->id_len = len;
         item->hash = hash;
         memcpy(item->id, id, len);
         list->slots[slot].lookup = item;
         list->slots[list->count++].item = item;
      }
      parent = item;
      list = &item->children;
   }
   return parent;
}

/**
 * nested_list_add_item:
 *
 * @list    : pointer to nested_list_t object
 * @address : a delimited list of item identifiers,
 *            corresponding to item 'levels'
 * @delim   : delimiter to use when splitting @address
 *            into individual ids
 * @value   : optional value (user data) associated with
 *            new list item. This is added to the last
 *            item specified by @address
 *
 * Appends a new item to the specified nested list.
 * If @delim is NULL, item is added to the top level
 * list (@list itself) with id equal to @address.
 * Otherwise, @address is split by @delim and each
 * id is added as new 'layer'. For example:
 *
 * > @address = "one:two:three", @delim = ":" will
 *   produce:
 *      top_level_list:one
 *                     `- "one" list:two
 *                                   `- "two" list:three
 *   where @value is assigned to the "two" list:three
 *   item.
 *
 * Returns: true if successful, otherwise false. Will
 * always return false if item specified by @address
 * already exists in the nested list.
 */
bool nested_list_add_item(nested_list_t *list,
      const char *address, const char *delim, const void *value)
{
   return nested_list_walk(list, address, delim, true, value) != NULL;
}

/***********/
/* Getters */
/***********/

/**
 * nested_list_get_size:
 *
 * @list : pointer to nested_list_t object
 *
 * Fetches the current size (number of items) in
 * the specified list.
 *
 * Returns: list size.
 */
size_t nested_list_get_size(nested_list_t *list)
{
   if (!list)
      return 0;

   return list->count;
}

/**
 * nested_list_get_item:
 *
 * @list    : pointer to nested_list_t object
 * @address : a delimited list of item identifiers,
 *            corresponding to item 'levels'
 * @delim   : delimiter to use when splitting @address
 *            into individual ids
 *
 * Searches for (and returns) the list item corresponding
 * to @address. If @delim is NULL, the top level list
 * (@list itself) is searched for an item with an id
 * equal to @address. Otherwise, @address is split by
 * @delim and each id is searched for in a subsequent
 * list level.
 *
 * Returns: valid nested_list_item_t pointer if item
 * is found, otherwise NULL.
 */
nested_list_item_t *nested_list_get_item(nested_list_t *list,
      const char *address, const char *delim)
{
   return nested_list_walk(list, address, delim, false, NULL);
}

/**
 * nested_list_get_item_idx:
 *
 * @list : pointer to nested_list_t object
 * @idx  : item index
 *
 * Fetches the item corresponding to index @idx in
 * the top level list (@list itself) of the specified
 * nested list.
 *
 * Returns: valid nested_list_item_t pointer if item
 * exists, otherwise NULL.
 */
nested_list_item_t *nested_list_get_item_idx(nested_list_t *list,
      size_t idx)
{
   if (!list || (idx >= list->count))
      return NULL;

   return list->slots[idx].item;
}

/**
 * nested_list_item_get_parent:
 *
 * @list_item : pointer to nested_list_item_t object
 *
 * Fetches the parent item of the specified nested
 * list item. If returned value is NULL, specified
 * nested list item belongs to a top level list.
 *
 * Returns: valid nested_list_item_t pointer if item
 * has a parent, otherwise NULL.
 */
nested_list_item_t *nested_list_item_get_parent(nested_list_item_t *list_item)
{
   if (!list_item)
      return NULL;

   return list_item->parent_item;
}

/**
 * nested_list_item_get_parent_list:
 *
 * @list_item : pointer to nested_list_item_t object
 *
 * Fetches a pointer to the nested list of which the
 * specified list item is a direct member.
 *
 * Returns: valid nested_list_t pointer if successful,
 * otherwise NULL.
 */
nested_list_t *nested_list_item_get_parent_list(nested_list_item_t *list_item)
{
   if (!list_item)
      return NULL;

   return list_item->parent_list;
}

/**
 * nested_list_item_get_children:
 *
 * @list_item : pointer to nested_list_item_t object
 *
 * Fetches a pointer to the nested list of child items
 * belonging to the specified list item.
 *
 * Returns: valid nested_list_t pointer if item has
 * children, otherwise NULL.
 */
nested_list_t *nested_list_item_get_children(nested_list_item_t *list_item)
{
   if (!list_item || !list_item->children.count)
      return NULL;

   return &list_item->children;
}

/**
 * nested_list_item_get_id:
 *
 * @list_item : pointer to nested_list_item_t object
 *
 * Fetches the id string of the specified list item,
 * as set by nested_list_add_item().
 *
 * Returns: item id if successful, otherwise NULL.
 */
const char *nested_list_item_get_id(nested_list_item_t *list_item)
{
   if (!list_item)
      return NULL;
   return list_item->id;
}

/**
 * nested_list_item_get_address:
 *
 * @list_item : pointer to nested_list_item_t object
 * @delim     : delimiter to use when concatenating
 *              individual item ids into a an @address
 *              string
 * @s         : a delimited list of item identifiers,
 *              corresponding to item 'levels'
 * @len       : length of supplied @address char array

 * Fetches a compound @address string corresponding to
 * the specified item's 'position' in the top level
 * nested list of which it is a member. The resultant
 * @address may be used to find the item when calling
 * nested_list_get_item() on the top level nested list.
 *
 * Returns: true if successful, otherwise false.
 */
bool nested_list_item_get_address(nested_list_item_t *list_item,
      const char *delim, char *s, size_t len)
{
   if (  !list_item
       || !delim
       || !s
       || (len < 1))
      return false;
   s[0] = '\0';
   /* We have to combine the IDs
    * of the item and all of its 'ancestors' */
   if (list_item->parent_item)
   {
      nested_list_item_t *item;
      size_t total = 0, pos, width = strlen(delim);
      /* Determine positions root-first, then fill them walking upward.
       * A short buffer receives the same prefix as a forward copy. */
      for (item = list_item; item; item = item->parent_item)
      {
         size_t n = item->id_len;
         if (n > (size_t)-1 - total)
            return false;
         total += n;
         if (item->parent_item)
         {
            if (width > (size_t)-1 - total)
               return false;
            total += width;
         }
      }
      pos = total;
      s[total < len ? total : len - 1] = '\0';
      for (item = list_item; item; item = item->parent_item)
      {
         size_t n = item->id_len;
         pos -= n;
         if (pos < len - 1)
            memcpy(s + pos, item->id, n < len - 1 - pos ? n : len - 1 - pos);
         if (item->parent_item)
         {
            pos -= width;
            if (pos < len - 1)
               memcpy(s + pos, delim, width < len - 1 - pos ? width : len - 1 - pos);
         }
      }
      return total < len;
   }
   /* If this is an item of the top level
    * list, just copy the item ID directly */
   else
      strlcpy(s, list_item->id, len);
   return true;
}

/**
 * nested_list_item_get_value:
 *
 * @list_item : pointer to nested_list_item_t object
 *
 * Fetches the value (user data) associated with the
 * specified list item.
 *
 * Returns: pointer to user data if set, otherwise
 * NULL.
 */
const void *nested_list_item_get_value(nested_list_item_t *list_item)
{
   if (!list_item)
      return NULL;

   return list_item->value;
}
