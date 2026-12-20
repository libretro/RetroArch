/* Exercise the shipping D3D11 glyph emission at fractional font scales. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include <encodings/utf.h>
#include "gfx/video_defines.h"

typedef struct
{
   struct { float x, y, w, h; } pos;
   struct { float u, v, w, h; } coords;
   struct { float scaling, rotation; } params;
   unsigned colors[4];
} d3d11_sprite_t;

extern float roundf(float);

static d3d11_sprite_t sprites[128];
static struct font_glyph glyph;

static const struct font_glyph *lookup(void *data, uint32_t code)
{
   (void)data;
   (void)code;
   return &glyph;
}

static void check_layout(float scale, enum text_alignment text_align,
      bool have_drop, bool block)
{
   struct { void *block; unsigned acc_cap; } font_storage = {0};
   struct { struct { int capacity; } sprites; } driver_storage;
   const char *msg = "12/12 0:40\nAB";
   size_t msg_len = strlen(msg);
   const struct font_glyph *(*get_glyph)(void*, uint32_t) = lookup;
   const struct font_glyph *glyph_q = &glyph;
   void *font_data = NULL;
   d3d11_sprite_t *v = sprites;
   float inv_vp_w = 0.001f, inv_vp_h = 0.001f;
   float inv_tex_w = 1.0f / 256, inv_tex_h = 1.0f / 256;
   float scale_inv_vp_w = scale * inv_vp_w;
   float scale_inv_vp_h = scale * inv_vp_h;
   float y = 0.5f, line_height = 0.04f;
   unsigned height = 1000, start_offset = 0;
   unsigned color = 0xffffffff, color_dark = 0x444444ff;
   int base_lx = 800, drop_x_px = 2, drop_y_px = 3;
   unsigned line, offset = 0;
   /* The extracted code only needs the buffer ownership and capacity. */
#define font (&font_storage)
#define d3d11 (&driver_storage)
   driver_storage.sprites.capacity = 128;
   font_storage.acc_cap = 128;
   font_storage.block = block ? &font_storage : NULL;
   memset(sprites, 0, sizeof(sprites));
#include "d3d11_layout.inc"
#undef d3d11
#undef font
   assert(v - sprites == (have_drop ? 24 : 12));
   for (line = 0; line < 2; line++)
   {
      unsigned count = line ? 2 : 10;
      unsigned fg = offset + (have_drop ? count : 0);
      float advance = count * 20 * scale;
      float expected = 800;
      unsigned i;
      if (text_align == TEXT_ALIGN_RIGHT)
         expected -= advance;
      else if (text_align == TEXT_ALIGN_CENTER)
         expected -= (int)advance / 2;
      assert(fabs(sprites[fg].pos.x * 1000 - expected) < 0.001);
      for (i = 0; i < count; i++)
      {
         assert(fabs(sprites[fg + i].pos.x * 1000
                  - (expected + i * 20 * scale)) < 0.001);
         if (have_drop)
         {
            assert(fabs((sprites[offset + i].pos.x
                        - sprites[fg + i].pos.x) * 1000 - 2) < 0.001);
            assert(fabs((sprites[offset + i].pos.y
                        - sprites[fg + i].pos.y) * 1000 - 3) < 0.001);
            assert(sprites[offset + i].colors[0] == color_dark);
         }
      }
      offset += count * (have_drop ? 2 : 1);
   }
}

int main(void)
{
   static const float scales[] = {0.5f, 0.8f, 1.0f, 1.5f, 2.0f};
   unsigned i, shadow, block, align;
   memset(&glyph, 0, sizeof(glyph));
   glyph.advance_x = 20;
   glyph.dims = VIDEO_SCALE_PACK(20, 24);
   for (i = 0; i < sizeof(scales) / sizeof(scales[0]); i++)
      for (shadow = 0; shadow < 2; shadow++)
         for (block = 0; block < 2; block++)
            for (align = TEXT_ALIGN_LEFT; align <= TEXT_ALIGN_CENTER; align++)
               check_layout(scales[i], (enum text_alignment)align, shadow, block);
   puts("D3D11 font alignment: passed");
   return 0;
}
