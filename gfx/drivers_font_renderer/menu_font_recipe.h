/* Rebuild the selected face from a shared dictionary of hinted outlines.
 * Only consumes trusted, build-time data. No external input or file I/O. */
#include <7z/r7z_lzma.h>
#include <encodings/crc32.h>

struct menu_font_block
{
   const uint8_t *packed;
   size_t packed_size, size;
};

struct menu_font_face
{
   const char *name;
   struct menu_font_block pool;
   size_t offset, length, glyf, bytes, loca, count;
   uint32_t checksum;
};

struct menu_font_sheet
{
   const char *name;
   struct menu_font_block block;
};

#include <menu_font_recipes.h>

static bool menu_font_expand(const struct menu_font_block *block, uint8_t *dst)
{
   rlzma_dec_t *dec = (rlzma_dec_t*)malloc(sizeof(*dec));
   bool ok = dec && block->packed_size > 13
      && rlzma_dec_init(dec, block->packed) == RLZMA_OK
      && rlzma_dec_decode(dec, dst, block->size,
            block->packed + 13, block->packed_size - 13) == RLZMA_OK;
   free(dec);
   return ok;
}

bool font_driver_generated_sheet(const char *name, uint8_t *dst, size_t bytes)
{
   size_t i;
   for (i = 0; i < sizeof(menu_font_sheets) / sizeof(menu_font_sheets[0]); i++)
   {
      const struct menu_font_sheet *s = &menu_font_sheets[i];
      if (!strcmp(s->name, name) && bytes == s->block.size)
         return menu_font_expand(&s->block, dst);
   }
   return false;
}

static uint8_t *menu_font_build(const char *name, size_t *len)
{
   size_t i;
   while (*name == '/' || *name == '\\')
      name++;
   for (i = 0; i < sizeof(menu_font_faces) / sizeof(menu_font_faces[0]); i++)
   {
      const struct menu_font_face *f = &menu_font_faces[i];
      const char *p = name;
      const char *q = f->name;
      size_t j, used = 0;
      size_t size = f->length + f->bytes;
      uint8_t *pool, *data;
      while (*q && *q == (*p == '\\' ? '/' : *p))
      {
         p++;
         q++;
      }
      if (*p || *q)
         continue;

      pool = (uint8_t*)malloc(f->pool.size);
      data = (uint8_t*)malloc(size);
      if (!pool || !data || !menu_font_expand(&f->pool, pool))
         goto error;
      memcpy(data, pool + f->offset, f->glyf);
      memcpy(data + f->glyf + f->bytes, pool + f->offset + f->glyf,
            f->length - f->glyf);

      /* Convert dictionary references into big-endian loca offsets.
       * The final entry already holds the total outline length. */
      for (j = 0; j < f->count; j++)
      {
         uint8_t *loc = data + f->loca + j * 4;
         size_t pos   = ((uint32_t)loc[0] << 24) | ((uint32_t)loc[1] << 16)
                      | ((uint32_t)loc[2] << 8) | loc[3];
         size_t n;
         if (pos > f->offset || f->offset - pos < 2)
            goto error;
         n = ((unsigned)pool[pos] << 8) | pool[pos+1];
         if (n > f->offset - pos - 2 || n > f->bytes - used)
            goto error;
         loc[0] = (uint8_t)(used >> 24);
         loc[1] = (uint8_t)(used >> 16);
         loc[2] = (uint8_t)(used >> 8);
         loc[3] = (uint8_t)used;
         memcpy(data + f->glyf + used, pool + pos + 2, n);
         used += n;
      }
      if (used != f->bytes || encoding_crc32(0, data, size) != f->checksum)
         goto error;
      free(pool);
      *len = size;
      return data;

error:
      free(pool);
      free(data);
      return NULL;
   }
   return NULL;
}

/* Only called by --features. Check that the faces can actually be
 * reconstructed before a packager leaves out their external copies. */
const char *font_driver_generated_package(void)
{
#ifdef MENU_FONT_PACKAGE_HASHES
   size_t i;
   for (i = 0; i < sizeof(menu_font_faces) / sizeof(menu_font_faces[0]); i++)
   {
      size_t len;
      uint8_t *data = menu_font_build(menu_font_faces[i].name, &len);
      if (!data)
         return "invalid";
      free(data);
   }
   return MENU_FONT_PACKAGE_HASHES;
#else
   return "unknown";
#endif
}
