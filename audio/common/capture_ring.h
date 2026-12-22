#ifndef RARCH_CAPTURE_RING_H
#define RARCH_CAPTURE_RING_H

#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <retro_inline.h>

/* Single-threaded capture staging. The owner checks available bytes before
 * each operation. The entire allocation is usable, including the last frame. */
typedef struct capture_ring
{
   unsigned char *buffer;
   size_t size;
   size_t first;
   size_t used;
} capture_ring_t;

static INLINE bool capture_ring_init(capture_ring_t *ring, size_t size)
{
   if (!size || !(ring->buffer = (unsigned char*)malloc(size)))
      return false;
   ring->size  = size;
   ring->first = 0;
   ring->used  = 0;
   return true;
}

static INLINE void capture_ring_consume(capture_ring_t *ring, size_t bytes)
{
   size_t tail = ring->size - ring->first;
   ring->first = bytes < tail ? ring->first + bytes : bytes - tail;
   ring->used -= bytes;
}

static INLINE void capture_ring_read(capture_ring_t *ring, void *dst,
      size_t bytes)
{
   size_t tail = ring->size - ring->first;
   size_t head = bytes < tail ? bytes : tail;
   memcpy(dst, ring->buffer + ring->first, head);
   if (bytes > head)
      memcpy((unsigned char*)dst + head, ring->buffer, bytes - head);
   capture_ring_consume(ring, bytes);
}

/* A null source represents endpoint silence. */
static INLINE void capture_ring_write(capture_ring_t *ring, const void *src,
      size_t bytes)
{
   size_t tail = ring->size - ring->first;
   size_t pos  = ring->used < tail ? ring->first + ring->used : ring->used - tail;
   size_t span = ring->size - pos;
   size_t head = bytes < span ? bytes : span;
   if (src)
   {
      memcpy(ring->buffer + pos, src, head);
      if (bytes > head)
         memcpy(ring->buffer, (const unsigned char*)src + head, bytes - head);
   }
   else
   {
      memset(ring->buffer + pos, 0, head);
      if (bytes > head)
         memset(ring->buffer, 0, bytes - head);
   }
   ring->used += bytes;
}

#endif
