/* A test's reference output, as ffmpeg's f32le, s16le and yuv420p10le
 * leave it in a file, to the samples the host reads. In place; nothing
 * to do on a little-endian host. */

#ifndef LIBRETRO_COMMON_SAMPLES_LE_REFERENCE_H
#define LIBRETRO_COMMON_SAMPLES_LE_REFERENCE_H

#include <stddef.h>
#include <stdint.h>

#include <retro_endianness.h>
#include <retro_inline.h>

static INLINE void le16_reference(void *data, size_t bytes)
{
#ifdef MSB_FIRST
   uint16_t *p = (uint16_t*)data;
   size_t    i;
   for (i = 0; data && i < bytes / 2; i++)
      p[i] = SWAP16(p[i]);
#else
   (void)data;
   (void)bytes;
#endif
}

static INLINE void le32_reference(void *data, size_t bytes)
{
#ifdef MSB_FIRST
   uint32_t *p = (uint32_t*)data;
   size_t    i;
   for (i = 0; data && i < bytes / 4; i++)
      p[i] = SWAP32(p[i]);
#else
   (void)data;
   (void)bytes;
#endif
}

#endif
