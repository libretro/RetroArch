#ifndef RARCH_SUBSYSTEM_PATHS_H
#define RARCH_SUBSYSTEM_PATHS_H

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <retro_inline.h>
#include <boolean.h>

/* Followed by one uint32_t per path, then the NUL-terminated strings. */
struct subsystem_paths
{
   uint32_t size;
   uint32_t bytes;
};

static INLINE const char *subsystem_path_at(const struct subsystem_paths *paths,
      size_t index)
{
   const uint32_t *offsets = (const uint32_t*)(paths + 1);
   return (const char*)(offsets + paths->size) + offsets[index];
}

static INLINE size_t subsystem_paths_bytes(const struct subsystem_paths *paths)
{
   return sizeof(*paths) + paths->size * sizeof(uint32_t) + paths->bytes;
}

static INLINE struct subsystem_paths *subsystem_paths_copy(
      const struct subsystem_paths *paths)
{
   size_t bytes = subsystem_paths_bytes(paths);
   struct subsystem_paths *copy = (struct subsystem_paths*)malloc(bytes);
   if (copy)
      memcpy(copy, paths, bytes);
   return copy;
}

static INLINE bool subsystem_paths_append(struct subsystem_paths **owner,
      const char *path)
{
   struct subsystem_paths *paths = *owner;
   size_t used = paths ? subsystem_paths_bytes(paths) : sizeof(*paths);
   uint32_t count = paths ? paths->size : 0;
   uint32_t bytes = paths ? paths->bytes : 0;
   size_t len = strlen(path);
   uint32_t *offsets;
   char *strings;

   if (len >= UINT32_MAX - bytes || count == UINT32_MAX
         || used > SIZE_MAX - sizeof(uint32_t)
         || len >= SIZE_MAX - sizeof(uint32_t) - used)
      return false;
   paths = (struct subsystem_paths*)realloc(paths,
         used + sizeof(uint32_t) + len + 1);
   if (!paths)
      return false;
   offsets = (uint32_t*)(paths + 1);
   strings = (char*)(offsets + count + 1);
   memmove(strings, offsets + count, bytes);
   offsets[count] = bytes;
   memcpy(strings + bytes, path, len + 1);
   paths->size  = count + 1;
   paths->bytes = bytes + (uint32_t)len + 1;
   *owner       = paths;
   return true;
}
#endif
