/**
 *  RetroArch - A frontend for libretro.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under
 *  the terms of the GNU General Public License as published by the Free
 *  Software Foundation, either version 3 of the License, or (at your option)
 *  any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT
 *  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 *  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 *  more details.
 *
 *  You should have received a copy of the GNU General Public License along
 *  with RetroArch. If not, see <http://www.gnu.org/licenses/>.
 **/

#ifdef HAVE_STATESTREAM
#include "uint32s_index.h"
#include <string.h>
#include <retro_math.h>
#include <retro_common_api.h>
#include "../../verbosity.h"

#include <encodings/xxh3.h>

/* A slab's size, and the fewest slots one holds */
#define UINT32S_SLAB_BYTES     65536
#define UINT32S_SLAB_MIN_SLOTS 16
/* A test build can define its own hash to force collisions. */
#ifndef uint32s_hash_bytes
#define uint32s_hash_bytes(bytes, len) ((uint32_t)xxh3_64(bytes, len, 0))
#endif

/* Heads and links hold object indices plus one. The object table may move
 * on growth without moving the data lent to replay readers. */
static bool uint32s_index_reserve(uint32s_index_t *index, uint64_t frame)
{
   size_t n = index->objects_size.count;
   size_t additions = index->additions_size.count;
   if (n >= UINT32S_INDEX_NONE ||
         !RETRO_ARRAY_RESERVE(struct uint32s_object, index->objects,
            index->objects_size, n + 1))
      return false;
   if ((!additions || index->additions[additions - 1].frame_counter < frame) &&
         !RETRO_ARRAY_RESERVE(struct uint32s_frame_addition, index->additions,
            index->additions_size, additions + 1))
      return false;
   if (index->live >= index->head_count)
   {
      size_t i, cap = index->head_count ? index->head_count * 2 : 16;
      uint32_t *heads;
      if (cap <= index->head_count || cap > SIZE_MAX / sizeof(*heads))
         return false;
      heads = (uint32_t*)calloc(cap, sizeof(*heads));
      if (!heads)
         return false;
      for (i = 0; i < n; i++)
      {
         struct uint32s_object *row = &index->objects[i];
         if (row->data)
         {
            size_t slot = row->hash & (cap - 1);
            row->next = heads[slot];
            heads[slot] = (uint32_t)i + 1;
         }
      }
      free(index->heads);
      index->heads = heads;
      index->head_count = cap;
   }
   return true;
}

/* A slot for one object: a released one, else the next of the newest
 * slab, else the first of a new slab. */
static uint32_t *uint32s_slot_take(uint32s_index_t *index)
{
   uint32_t *slot = index->free_slots;
   if (slot)
   {
      memcpy(&index->free_slots, slot, sizeof(slot));
      return slot;
   }
   if (!index->slab_left)
   {
      size_t n = UINT32S_SLAB_BYTES / index->slot_bytes;
      if (n < UINT32S_SLAB_MIN_SLOTS)
         n = UINT32S_SLAB_MIN_SLOTS;
      if (     !RETRO_ARRAY_RESERVE(uint32_t*, index->slabs, index->slabs_size, index->slabs_size.count + 1)
            || !(slot = (uint32_t*)malloc(n * index->slot_bytes)))
         return NULL;
      index->slabs[index->slabs_size.count++] = slot;
      index->slab_next = slot;
      index->slab_left = n;
   }
   slot             = index->slab_next;
   index->slab_next = (uint32_t*)((uint8_t*)slot + index->slot_bytes);
   index->slab_left--;
   return slot;
}

static void uint32s_slot_release(uint32s_index_t *index, uint32_t *slot)
{
   if (!slot)
      return;
   memcpy(slot, &index->free_slots, sizeof(slot));
   index->free_slots = slot;
}

uint32_t *uint32s_index_slot(uint32s_index_t *index)
{
   if (!index->spare)
      index->spare = uint32s_slot_take(index);
   return index->spare;
}

uint32s_index_t *uint32s_index_new(size_t object_size,
      uint8_t commit_interval, uint8_t commit_threshold)
{
   uint32_t *zeros;
   uint32s_index_t *index;
   if (object_size > (SIZE_MAX / UINT32S_SLAB_MIN_SLOTS - sizeof(uint32_t*)) /
         sizeof(uint32_t))
      return NULL;
   index = (uint32s_index_t*)calloc(1, sizeof(*index));
   if (!index)
      return NULL;
   index->object_size = object_size;
   index->slot_bytes = (object_size * sizeof(uint32_t) + sizeof(uint32_t*) - 1)
         & ~(sizeof(uint32_t*) - 1);
   if (!index->slot_bytes)
      index->slot_bytes = sizeof(uint32_t*);
   index->commit_interval  = commit_interval;
   index->commit_threshold = commit_threshold;
   zeros = uint32s_index_slot(index);
   if (zeros)
      memset(zeros, 0, object_size * sizeof(uint32_t));
   if (!zeros || !uint32s_index_insert_exact(index, 0, zeros, 0))
   {
      uint32s_index_free(index);
      return NULL;
   }
   index->additions_size.count = 0; /* scrap first addition, we never want to delete 0s during rewind */
   return index;
}

static void uint32s_index_record(uint32s_index_t *index, uint32_t *data,
      uint32_t hash, uint64_t frame)
{
   uint32_t id = (uint32_t)index->objects_size.count++;
   struct uint32s_object *row = &index->objects[id];
   size_t slot = hash & (index->head_count - 1);
   size_t n = index->additions_size.count;
   row->data = data;
   row->hash = hash;
   row->uses = 1;
   row->next = index->heads[slot];
   index->heads[slot] = id + 1;
   index->live++;
   if (!n || index->additions[n - 1].frame_counter < frame)
   {
      index->additions[n].frame_counter = frame;
      index->additions[n].first_index = id;
      index->additions_size.count++;
   }
}

uint32s_insert_result_t uint32s_index_insert(uint32s_index_t *index,
      uint32_t *object, uint64_t frame)
{
   uint32s_insert_result_t result = { UINT32S_INDEX_NONE, false };
   size_t bytes = index->object_size * sizeof(uint32_t);
   uint32_t hash = uint32s_hash_bytes((uint8_t*)object, bytes);
   uint32_t link = index->heads[hash & (index->head_count - 1)];
   uint32_t *copy;
   while (link)
   {
      struct uint32s_object *row = &index->objects[link - 1];
      if (row->data && row->hash == hash && !memcmp(row->data, object, bytes))
         result.index = link - 1; /* oldest equal entry wins */
      link = row->next;
   }
   if (result.index != UINT32S_INDEX_NONE)
   {
      index->objects[result.index].uses++;
      return result;
   }
   if (!uint32s_index_reserve(index, frame) || !(copy = uint32s_slot_take(index)))
      return result;
   memcpy(copy, object, bytes);
   result.index = (uint32_t)index->objects_size.count;
   result.is_new = true;
   uint32s_index_record(index, copy, hash, frame);
   return result;
}

bool uint32s_index_insert_exact(uint32s_index_t *index, uint32_t idx,
      uint32_t *object, uint64_t frame)
{
   uint32_t hash;
   if (!object || object != index->spare || idx != index->objects_size.count ||
         !uint32s_index_reserve(index, frame))
      return false;
   hash = uint32s_hash_bytes((uint8_t*)object, index->object_size * sizeof(uint32_t));
   uint32s_index_record(index, object, hash, frame);
   index->spare = NULL;
   return true;
}

static void uint32s_index_release_object(uint32s_index_t *index, uint32_t id)
{
   struct uint32s_object *row = &index->objects[id];
   uint32_t *link = &index->heads[row->hash & (index->head_count - 1)];
   while (*link && *link != id + 1)
      link = &index->objects[*link - 1].next;
   if (*link)
   {
      *link = row->next;
      index->live--;
   }
   uint32s_slot_release(index, row->data);
   row->data = NULL;
}

void uint32s_index_commit(uint32s_index_t *index)
{
   uint32_t i, interval=index->commit_interval,threshold=index->commit_threshold;
   struct uint32s_frame_addition prev,cur;
   uint32_t additions_len = (uint32_t)index->additions_size.count, limit;
   /* The interval comes from the replay header.  Below 2 there is no
    * addition after the one being collected, so cur would be read one
    * past the end of the log; collect nothing instead. */
   if (additions_len < interval || interval < 2)
      return;
   prev  = index->additions[additions_len-interval];
   cur   = index->additions[additions_len-(interval-1)];
   limit = cur.first_index;
   if (limit > index->objects_size.count)
      limit = (uint32_t)index->objects_size.count;
   for (i = prev.first_index; i < limit; i++)
   {
      if (index->objects[i].uses < threshold && index->objects[i].data)
         uint32s_index_release_object(index, i);
   }
}

void uint32s_index_bump_count(uint32s_index_t *index, uint32_t which)
{
   if (which >= index->objects_size.count)
      return;
   index->objects[which].uses++;
}

uint32_t *uint32s_index_get(uint32s_index_t *index, uint32_t which)
{
   if (which >= index->objects_size.count)
      return NULL;
   if (!index->objects[which].data)
   {
      int i;
      RARCH_LOG("[STATESTREAM] accessed garbage collected block %u\n", which);
      for (i = (int)index->additions_size.count; i != 0; i--)
      {
         if (which >= index->additions[i - 1].first_index)
         {
            RARCH_LOG("[STATESTREAM] originally allocated on frame "
                  STRING_REP_UINT64 "\n", index->additions[i - 1].frame_counter);
            break;
         }
      }
      return NULL;
   }
   return index->objects[which].data;
}

void uint32s_index_pop(uint32s_index_t *index)
{
   uint32_t idx;
   if (index->objects_size.count <= 1)
      return;
   idx = (uint32_t)index->objects_size.count - 1;
   if (index->objects[idx].data)
      uint32s_index_release_object(index, idx);
   index->objects_size.count--;
}

/* goes backwards from end of additions */
void uint32s_index_remove_after(uint32s_index_t *index, uint64_t frame)
{
   int i;
   for(i = (int)index->additions_size.count-1; i >= 0; i--)
   {
      struct uint32s_frame_addition add = index->additions[i];
      if (add.frame_counter <= frame)
         break;
      while(add.first_index < index->objects_size.count)
         uint32s_index_pop(index);
   }
   index->additions_size.count = i + 1;
}

/* removes all data from index */
void uint32s_index_clear(uint32s_index_t *index)
{
   size_t i;
   uint32_t *zeros = index->objects[0].data;
   memset(index->heads, 0, index->head_count * sizeof(*index->heads));
   index->live = 0;
   for (i = 1; i < index->objects_size.count; i++)
      uint32s_slot_release(index, index->objects[i].data);
   index->objects_size.count = index->additions_size.count = 0;
   uint32s_slot_release(index, index->spare);
   index->spare = zeros;
   uint32s_index_insert_exact(index, 0, zeros, 0);
   index->additions_size.count = 0;
}

void uint32s_index_free(uint32s_index_t *index)
{
   size_t i;
   if (!index)
      return;
   for (i = 0; i < index->slabs_size.count; i++)
      free(index->slabs[i]);
   free(index->slabs);
   free(index->objects);
   free(index->heads);
   free(index->additions);
   free(index);
}

uint32_t uint32s_index_count(uint32s_index_t *index)
{
   if (!index || !index->objects)
      return 0;
   return (uint32_t)index->objects_size.count;
}

#if DEBUG
#define BIN_COUNT 1000
uint32_t bins[BIN_COUNT];
void uint32s_index_print_count_data(uint32s_index_t *index)
{
   uint32_t i;
   /* TODO/FIXME: Don't count or differently count NULL objects entries */
   uint32_t max=1;
   if (!index)
      return;
   for(i = 0; i < BIN_COUNT; i++)
      bins[i] = 0;
   for(i = 1; i < index->objects_size.count; i++)
      max = MAX(max, index->objects[i].uses);
   max = max + 1;
   for(i = 1; i < index->objects_size.count; i++)
      bins[(int)((((float)index->objects[i].uses) / (float)max)*BIN_COUNT)]++;
   for(i = 0; i < BIN_COUNT; i++)
   {
      uint32_t bin_start = MAX(1,(i*(float)max/(float)BIN_COUNT));
      uint32_t bin_end = ((i+1)*(float)max/(float)BIN_COUNT);
      if (bins[i] == 0)
         continue;
      RARCH_DBG("%d--%d: %d\n", bin_start, bin_end, bins[i]);
   }
}
#endif
#endif
