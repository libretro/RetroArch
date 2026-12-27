#ifndef GFX_MEDIA_SLOTS_H
#define GFX_MEDIA_SLOTS_H

#include <boolean.h>
#include <retro_common_api.h>
#include <retro_inline.h>
#include <retro_atomic.h>

/* Single writer and reader each own one slot. Only the middle slot
 * changes hands. With zero-initialized storage it starts at index 0,
 * and the private indices start at 1 and 2 (stored one-based after
 * their first exchange). The writer alone sets the pending bit. */
#define GFX_MEDIA_SLOT_PENDING 4
typedef struct gfx_media_slots
{
   retro_atomic_int_t middle;
   unsigned writer, reader;
} gfx_media_slots_t;

static INLINE unsigned gfx_media_write_slot(const gfx_media_slots_t *slots)
{
   return slots->writer ? slots->writer - 1 : 1;
}

static INLINE void gfx_media_publish_slot(gfx_media_slots_t *slots, unsigned index)
{
   int old = retro_atomic_exchange_int(&slots->middle,
         (int)index | GFX_MEDIA_SLOT_PENDING);
   slots->writer = (old & ~GFX_MEDIA_SLOT_PENDING) + 1;
}

static INLINE unsigned gfx_media_read_slot(const gfx_media_slots_t *slots)
{
   return slots->reader ? slots->reader - 1 : 2;
}

static INLINE bool gfx_media_receive_slot(gfx_media_slots_t *slots)
{
   int old;
   if (!(retro_atomic_load_acquire_int(&slots->middle) & GFX_MEDIA_SLOT_PENDING))
      return false;
   old = retro_atomic_exchange_int(&slots->middle, (int)gfx_media_read_slot(slots));
   slots->reader = (old & ~GFX_MEDIA_SLOT_PENDING) + 1;
   return true;
}

#endif
