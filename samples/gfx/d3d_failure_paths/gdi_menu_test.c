#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <boolean.h>
#include <memalign.h>
#include "../../../gfx/video_defines.h"

typedef struct
{
#include "storage.inc"
   unsigned menu_dims, menu_pitch, menu_bits;
   uint16_t *temp_buf;
   size_t temp_cap;
   bool lte_win98;
} gdi_t;
static unsigned copies;
static bool fail_alloc;
static void *allocate(size_t alignment, size_t size)
{ return fail_alloc ? NULL : memalign_alloc(alignment, size); }
static void *copy(void *dst, const void *src, size_t size)
{ copies++; return memcpy(dst, src, size); }
#define memalign_alloc allocate
#define memcpy copy
#include "callbacks.inc"
#undef memalign_alloc
#undef memcpy

#ifdef _WIN32
#include <windows.h>
#else
typedef int32_t LONG;
typedef uint32_t DWORD;
typedef uint16_t WORD;
typedef struct { uint8_t b, g, r, x; } RGBQUAD;
typedef struct
{
   DWORD biSize; LONG biWidth, biHeight; WORD biPlanes, biBitCount;
   DWORD biCompression, biSizeImage; LONG biXPelsPerMeter, biYPelsPerMeter;
   DWORD biClrUsed, biClrImportant;
} BITMAPINFOHEADER;
#define BI_RGB 0
#define BI_BITFIELDS 3
#endif
#include "formats.inc"

/* A 16-bit pixel as GDI takes it from what it was handed */
static unsigned gdi_pixel(const struct bitmap_info *info, const void *src,
      unsigned x, unsigned y)
{
   size_t stride = ((size_t)info->header.biWidth * 2 + 3) & ~(size_t)3;
   return ((const uint16_t*)((const uint8_t*)src + y * stride))[x];
}

static void check_formats(void)
{
   struct bitmap_info info;
   const void *src;
   uint16_t px[8 * 3];
   unsigned x, y, pitch, win98;
   gdi_t gdi;
   memset(&gdi, 0, sizeof(gdi));
   for (x = 0; x < 24; x++)
      px[x] = (uint16_t)(x * 2657 + 0x1234);
   for (win98 = 0; win98 < 2; win98++)
   {
      gdi.lte_win98 = win98 != 0;
      /* A core's RGB565, 5x3: rows padded, aligned and not; the core's
       * own memory is drawn from where GDI can */
      for (pitch = 10; pitch <= 16; pitch += 2)
      {
         src = gdi_frame_format(&gdi, &info, px, 5, 3, pitch, 16);
         assert((src == px) == !(pitch & 3));
         assert(info.header.biCompression == BI_BITFIELDS
               && info.u.masks[0] == 0xF800 && info.u.masks[1] == 0x07E0
               && info.u.masks[2] == 0x001F);
         assert(info.header.biBitCount == 16 && info.header.biHeight == -3);
         for (y = 0; y < 3; y++)
            for (x = 0; x < 5; x++)
               assert(gdi_pixel(&info, src, x, y) == px[y * pitch / 2 + x]);
      }
      src = gdi_frame_format(&gdi, &info, px, 3, 2, 12, 32);
      assert(src == px && info.header.biCompression == BI_RGB
            && info.header.biBitCount == 32 && info.header.biWidth == 3);
      /* RGUI's RGBA4444, for which Windows 98 has no masks */
      for (pitch = 10; pitch <= 12; pitch += 2)
      {
         src = gdi_menu_format(&gdi, &info, px, 5, 3, pitch);
         assert((info.header.biCompression == BI_RGB) == (win98 != 0));
         if (!win98)
            assert(info.u.masks[0] == 0xF000 && info.u.masks[1] == 0x0F00
                  && info.u.masks[2] == 0x00F0);
         for (y = 0; y < 3; y++)
            for (x = 0; x < 5; x++)
            {
               unsigned p = px[y * pitch / 2 + x];
               if (win98)
                  p = (p >> 12) << 11 | (p >> 8 & 15) << 6 | (p >> 4 & 15) << 1;
               assert(gdi_pixel(&info, src, x, y) == p);
            }
      }
   }
   free(gdi.temp_buf);
   puts("PASS GDI frame formats: the core's own pixels and colours, on Windows 98 too");
}

int main(void)
{
   gdi_t gdi;
   uintptr_t ids[GDI_MENU_MEM_MAX], extra;
   uint8_t *pixels[GDI_MENU_MEM_MAX], raw[60];
   unsigned i, frame;
   memset(&gdi, 0, sizeof(gdi));
   memset(raw, 57, sizeof(raw));
   fail_alloc = true;
   assert(!gdi_menu_mem_alloc(&gdi, sizeof(raw), &extra) && !extra);
   fail_alloc = false;
   assert(!gdi_menu_mem_alloc(&gdi, 0, &extra) && !extra);
   for (i = 0; i < GDI_MENU_MEM_MAX; i++)
   {
      pixels[i] = (uint8_t*)gdi_menu_mem_alloc(&gdi, sizeof(raw), &ids[i]);
      assert(pixels[i] && !((uintptr_t)pixels[i] & 63));
   }
   assert(!gdi_menu_mem_alloc(&gdi, 1, &extra) && !extra);
   gdi_set_texture_frame(&gdi, pixels[0], true, VIDEO_SCALE_PACK(10, 6), 1);
   assert(!gdi.menu_source && !gdi.menu_frame && !copies);
   for (frame = 0; frame < 48; frame++)
   {
      unsigned slot = frame % GDI_MENU_MEM_MAX;
      bool rgb32 = (frame & 1) != 0;
      assert(gdi_menu_mem_ready(&gdi, ids[slot]));
      memset(pixels[slot], (int)frame, sizeof(raw));
      gdi_set_texture_frame(&gdi, pixels[slot], rgb32, VIDEO_SCALE_PACK(5, 3), 1);
      assert(gdi.menu_source == pixels[slot] && !gdi.menu_frame && !copies);
      assert(gdi.menu_pitch == 5 * (rgb32 ? 4u : 2u));
      assert(gdi.menu_bits == (rgb32 ? 32u : 16u));
      for (i = 0; i < GDI_MENU_MEM_MAX; i++)
         assert(gdi_menu_mem_ready(&gdi, ids[i]) == (i != slot));
      /* Cached redraws retain this same immutable source. */
      assert(gdi.menu_source[0] == frame);
      assert(!gdi_menu_mem_ready(&gdi, ids[slot]));
   }
   gdi_set_texture_frame(&gdi, raw, true, VIDEO_SCALE_PACK(5, 3), 1);
   assert(copies == 1 && gdi.menu_source == gdi.menu_frame);
   assert(!memcmp(raw, gdi.menu_source, sizeof(raw)));
   for (i = 0; i < GDI_MENU_MEM_MAX; i++)
      assert(gdi_menu_mem_ready(&gdi, ids[i]));
   gdi_set_texture_frame(&gdi, pixels[0], true, VIDEO_SCALE_PACK(5, 3), 1);
   gdi_menu_mem_free(&gdi, ids[0]);
   assert(!gdi.menu_source && gdi_menu_mem_ready(&gdi, ids[0]));
   pixels[0] = (uint8_t*)gdi_menu_mem_alloc(&gdi, 240, &ids[0]);
   assert(pixels[0]);
   memset(pixels[0], 93, 240);
   gdi_set_texture_frame(&gdi, pixels[0], true, VIDEO_SCALE_PACK(10, 6), 1);
   assert(gdi.menu_source == pixels[0] && copies == 1);
   gdi_set_texture_frame(&gdi, NULL, false, 0, 1);
   assert(gdi.menu_source == pixels[0]);
   for (i = 0; i < GDI_MENU_MEM_MAX; i++)
   {
      gdi_menu_mem_free(&gdi, ids[i]);
      assert(!gdi.menu_mem[i] && !gdi.menu_mem_size[i]);
      gdi_menu_mem_free(&gdi, ids[i]);
   }
   assert(!gdi.menu_source);
   free(gdi.menu_frame);
   puts("PASS GDI menu loans: zero copies, bounded storage, retained redraws, fallback and retirement");
   check_formats();
   return 0;
}
