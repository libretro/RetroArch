#ifndef LIBRETRO_ARRAY_STORAGE_H
#define LIBRETRO_ARRAY_STORAGE_H

#include <stdlib.h>
#include <retro_inline.h>

/* The owner keeps the dimensions. The allocation contains only elements,
 * so its data pointer can also be transferred to an ordinary free() owner. */
struct retro_array_size
{
   size_t count;
   size_t capacity;
};

static INLINE void *retro_array_grow(void *data, struct retro_array_size *size,
      size_t needed, size_t width)
{
   size_t limit = (size_t)-1 / width;
   size_t capacity = size->capacity;
   void *next;
   if (needed > limit)
      return data;
   if (capacity < 16)
      capacity = 16;
   else if (capacity <= limit / 2)
      capacity *= 2;
   if (capacity < needed || capacity > limit)
      capacity = needed;
   next = realloc(data, capacity * width);
   if (!next)
      return data;
   size->capacity = capacity;
   return next;
}

#define RETRO_ARRAY_RESERVE(type, data, size, n) \
   ((size_t)(n) <= (size).capacity || \
    ((data) = (type*)retro_array_grow((data), &(size), (n), sizeof(*(data))), \
     (size_t)(n) <= (size).capacity))
#define RETRO_ARRAY_RESIZE(type, data, size, n) \
   (RETRO_ARRAY_RESERVE(type, data, size, n) ? ((size).count = (n)) : (size).count)
#define RETRO_ARRAY_APPEND(type, data, size, value) do { \
   if ((size).count != (size_t)-1 && \
       RETRO_ARRAY_RESERVE(type, data, size, (size).count + 1)) \
      (data)[(size).count++] = (value); \
} while (0)
#define RETRO_ARRAY_FREE(data, size) do { \
   free(data); \
   (data) = NULL; \
   (size).capacity = (size).count = 0; \
} while (0)

#endif
