#ifndef GFX_GL_MENU_MASK_H
#define GFX_GL_MENU_MASK_H

#include "../gfx_menu_mask.h"

/* Single-level menu art is immutable. Leave mipmaps to the normal path.
 * Sample a single coverage byte as white with alpha. Keep each texture
 * independently unloadable, including a lone reduced-motion still. */
static bool gl_upload_menu_masks(const struct texture_image *images,
      unsigned count, enum texture_filter_type filter, uintptr_t *ids, bool r8,
      void (*upload)(unsigned size, const uint8_t *pixels))
{
   GLuint textures[8] = {0};
   GLint previous, alignment, row_length;
   unsigned i, size;
   uint8_t *packed = NULL;
   GLint sampling = filter == TEXTURE_FILTER_LINEAR ? GL_LINEAR : GL_NEAREST;
   if (!ids || (filter != TEXTURE_FILTER_NEAREST && filter != TEXTURE_FILTER_LINEAR)
         || !(size = gfx_menu_mask_size(images, count)) || (size & 3))
      return false;
   if (!r8 && !(packed = gfx_menu_mask_pack(images, count)))
      return false;

   glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
   glGetIntegerv(GL_UNPACK_ALIGNMENT, &alignment);
   glGetIntegerv(GL_UNPACK_ROW_LENGTH, &row_length);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
   glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
   glGenTextures(count, textures);
   for (i = 0; i < count && textures[i]; i++)
   {
      glBindTexture(GL_TEXTURE_2D, textures[i]);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, sampling);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, sampling);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_ONE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_ONE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_ONE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_RED);
      upload(size, r8 ? (const uint8_t*)images[i].pixels
                      : packed + i * size * size);
   }
   glPixelStorei(GL_UNPACK_ROW_LENGTH, row_length);
   glPixelStorei(GL_UNPACK_ALIGNMENT, alignment);
   glBindTexture(GL_TEXTURE_2D, (GLuint)previous);
   free(packed);
   if (glGetError() != GL_NO_ERROR || i != count)
   {
      glDeleteTextures(count, textures);
      return false;
   }
   for (i = 0; i < count; i++)
      ids[i] = textures[i];
   return true;
}

#endif
