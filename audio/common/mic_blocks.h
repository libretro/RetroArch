#ifndef RARCH_AUDIO_MIC_BLOCKS_H
#define RARCH_AUDIO_MIC_BLOCKS_H

#include <limits.h>
#include <retro_atomic.h>
#include "../microphone_driver.h"

/* One producer publishes complete mono float blocks. Reader alone owns
 * tail and offset, and retires each slot after its last borrowed frame.
 * A new take has a new tag; stop never resets a cursor under a loan. */
#define MIC_BLOCK_COUNT 32
#define MIC_BLOCK_FRAMES 256

typedef struct mic_block
{
   int take;
   int frames;
   float data[MIC_BLOCK_FRAMES];
} mic_block_t;

typedef struct mic_blocks
{
   retro_atomic_int_t head;
   retro_atomic_int_t tail;
   retro_atomic_int_t take;
   unsigned offset;
   mic_block_t block[MIC_BLOCK_COUNT];
} mic_blocks_t;

static INLINE bool mic_blocks_state(void *handle, bool active)
{
   mic_blocks_t *q = (mic_blocks_t*)handle;
   int take = retro_atomic_load_acquire_int(&q->take);
   if ((bool)(take & 1) != active)
      retro_atomic_store_release_int(&q->take, (take + 1u) & INT_MAX);
   return true;
}

static INLINE void mic_blocks_release(void *handle, size_t len)
{
   mic_blocks_t *q = (mic_blocks_t*)handle;
   int tail = retro_atomic_load_relaxed_int(&q->tail);
   q->offset += (unsigned)(len / sizeof(float));
   if (q->offset == (unsigned)q->block[tail].frames)
   {
      q->offset = 0;
      retro_atomic_store_release_int(&q->tail, (tail + 1) % MIC_BLOCK_COUNT);
   }
}

static INLINE size_t mic_blocks_available(mic_blocks_t *q)
{
   int take = retro_atomic_load_acquire_int(&q->take);
   int head = retro_atomic_load_acquire_int(&q->head);
   int tail = retro_atomic_load_relaxed_int(&q->tail);
   if (!(take & 1))
      return 0;
   while (tail != head)
   {
      mic_block_t *b = &q->block[tail];
      if (b->take == take)
         return (b->frames - q->offset) * sizeof(float);
      q->offset = 0;
      tail = (tail + 1) % MIC_BLOCK_COUNT;
      retro_atomic_store_release_int(&q->tail, tail);
   }
   return 0;
}

static INLINE const void *mic_blocks_borrow(void *handle, size_t *len)
{
   mic_blocks_t *q = (mic_blocks_t*)handle;
   size_t avail = q ? mic_blocks_available(q) : 0;
   *len = MIN(*len, avail) & ~(sizeof(float) - 1);
   if (!*len)
      return NULL;
   return q->block[retro_atomic_load_relaxed_int(&q->tail)].data + q->offset;
}

static INLINE int mic_blocks_read(void *ctx, void *handle, void *dst, size_t len)
{
   mic_blocks_t *q = (mic_blocks_t*)handle;
   size_t avail;
   if (!q || !dst)
      return -1;
   avail = mic_blocks_available(q);
   len = MIN(avail, len) & ~(sizeof(float) - 1);
   if (len)
   {
      memcpy(dst, q->block[retro_atomic_load_relaxed_int(&q->tail)].data + q->offset, len);
      mic_blocks_release(q, len);
   }
   return (int)len;
}
static INLINE bool mic_blocks_float(const void *ctx, const void *handle) { return true; }
#endif
