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

#ifndef __UINT32S_INDEX__H
#define __UINT32S_INDEX__H

#ifdef HAVE_STATESTREAM
#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>
#include <sys/types.h>
#include <boolean.h>
#include <retro_common_api.h>

struct uint32s_bucket
{
   uint32_t len; /* if < 4, contents is idxs. */
   union {
     uint32_t idxs[3];
     struct {
       uint32_t cap;
       uint32_t *idxs;
     } vec;
   } contents;
};

struct uint32s_frame_addition
{
   uint64_t frame_counter;
   uint32_t first_index; /* lowest index added on this frame */
};

struct uint32s_index
{
   size_t object_size; /* measured in ints */
   struct uint32s_bucket *index; /* an rhmap of buckets for value->index lookup */
   uint32_t **objects;   /* an rbuf of the actual buffers */
   /* The objects lie in slabs of equal slots, so a new one costs no
    * allocation and a collected one's slot goes to the next */
   uint32_t **slabs;      /* an rbuf of the slabs */
   uint32_t *slab_next;   /* the newest slab's first unused slot */
   uint32_t *free_slots;  /* released slots, each holding the next's address */
   uint32_t *spare;       /* the slot uint32s_index_slot() lent */
   size_t slab_left;      /* unused slots in the newest slab */
   size_t slot_bytes;
   uint32_t *counts;   /* an rbuf of the times each object was used */
   uint32_t *hashes;   /* an rbuf of each object's hash code */
   struct uint32s_frame_addition *additions; /* an rbuf of addition info */
   uint8_t commit_interval, commit_threshold;
};

typedef struct uint32s_index uint32s_index_t;

struct uint32s_insert_result
{
   uint32_t index;
   bool is_new;
};
typedef struct uint32s_insert_result uint32s_insert_result_t;

/* The index uint32s_index_insert() reports when it could not store
 * the object; the index is left as it was. */
#define UINT32S_INDEX_NONE 0xFFFFFFFFu

RETRO_BEGIN_DECLS

uint32s_index_t *uint32s_index_new(size_t object_size, uint8_t commit_interval, uint8_t commit_threshold);
/* Does not take ownership of object */
uint32s_insert_result_t uint32s_index_insert(uint32s_index_t *index, uint32_t *object, uint64_t frame);
/* A slot of the index's own to write an object into, for
 * uint32s_index_insert_exact(); NULL when there is no memory. It stays
 * the index's, and the same one is lent until an insert takes it. */
uint32_t *uint32s_index_slot(uint32s_index_t *index);
/* Requires idx is the exact next index, object not in index and
 * object the slot uint32s_index_slot() lent */
bool uint32s_index_insert_exact(uint32s_index_t *index, uint32_t idx, uint32_t *object, uint64_t frame);
/* Does not grant ownership of return value */
uint32_t *uint32s_index_get(uint32s_index_t *index, uint32_t which);
/* Just bump the count, don't try to get the results back */
void uint32s_index_bump_count(uint32s_index_t *index, uint32_t which);
/* Call once the superblocks and blocks are all identified; transient blocks that have not been used this frame will be dropped. */
void uint32s_index_commit(uint32s_index_t *index);
void uint32s_index_free(uint32s_index_t *index);

/* goes backwards from end of additions */
void uint32s_index_remove_after(uint32s_index_t *index, uint64_t frame);
/* removes all data from index */
void uint32s_index_clear(uint32s_index_t *index);
uint32_t uint32s_index_count(uint32s_index_t *index);
#if DEBUG
void uint32s_index_print_count_data(uint32s_index_t *index);
#endif
RETRO_END_DECLS
#endif

#endif /* __UINT32S_INDEX__H */
