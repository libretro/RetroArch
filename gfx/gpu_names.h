#ifndef GFX_GPU_NAMES_H
#define GFX_GPU_NAMES_H

#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <retro_inline.h>

/* Enumeration owns this block. Readers borrow names after enumeration.
 * Device counts are small, so walk the packed names without an index. */
struct gfx_gpu_names
{
   size_t size;
   size_t used;
   size_t capacity;
   bool failed;
};

static INLINE struct gfx_gpu_names *gfx_gpu_names_new(void)
{
   struct gfx_gpu_names *names = (struct gfx_gpu_names*)
         malloc(sizeof(*names) + 128);
   if (names)
   {
      names->size     = 0;
      names->used     = 0;
      names->capacity = 128;
      names->failed   = false;
   }
   return names;
}

static INLINE void gfx_gpu_names_append(struct gfx_gpu_names **owner,
      const char *name)
{
   struct gfx_gpu_names *names = *owner;
   size_t len, required;
   if (!names || names->failed)
      return;
   len = strlen(name) + 1;
   if (len > (size_t)-1 - sizeof(*names) - names->used)
      goto error;
   required = names->used + len;
   if (required > names->capacity)
   {
      size_t capacity = required;
      struct gfx_gpu_names *grown;
      if (names->capacity <= ((size_t)-1 - sizeof(*names)) / 2
            && capacity < names->capacity * 2)
         capacity = names->capacity * 2;
      grown = (struct gfx_gpu_names*)realloc(names, sizeof(*names) + capacity);
      if (!grown)
         goto error;
      names = *owner = grown;
      names->capacity = capacity;
   }
   memcpy((char*)(names + 1) + names->used, name, len);
   names->used = required;
   names->size++;
   return;
error:
   /* Keep the enumerated prefix aligned with native adapter indices. */
   names->failed = true;
}

static INLINE const char *gfx_gpu_name_at(const struct gfx_gpu_names *names,
      size_t index)
{
   const char *name;
   if (!names || index >= names->size)
      return "";
   name = (const char*)(names + 1);
   while (index--)
      name += strlen(name) + 1;
   return name;
}

#endif
