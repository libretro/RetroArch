/* The OMAP framebuffer driver's on-screen message path, omap_render_msg()
 * in the shipping gfx/drivers/omap_gfx.c, blended into a page in memory.
 *
 * A glyph is clipped to the page before it is blended: one partly off
 * the top or left edge loses the rows or columns there, and one wholly
 * off it draws nothing. FreeType's glyph boxes are their ink, so with
 * the message at the top of the page a glyph sitting above the
 * baseline, as '-' does, lies wholly above the page, and one with a
 * descender, as 'g', reaches into it. The page is exactly its pixels
 * in size, so a blend running past it is a heap overflow the sanitizer
 * reports.
 *
 * omap_gfx.c is included here; the rest of the driver is never called,
 * and its frontend references are left unresolved at link time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../gfx/drivers/omap_gfx.c"

int read_should_fail = 0;
extern int read_real_files;

static int fails = 0;
#define CHECK(c, m) do { if (!(c)) { printf("  FAIL: %s\n", m); fails++; } } while (0)

#define PAGE_W 320
#define PAGE_H 120

static unsigned page_ink(const uint32_t *px)
{
   unsigned i, n = 0;
   for (i = 0; i < PAGE_W * PAGE_H; i++)
      n += (px[i] & 0xFFFFFFu) != 0;
   return n;
}

static void check_blit(unsigned bpp)
{
   omapfb_data_t data = {0};
   omapfb_state_t state = {0};
   omapfb_page_t page = {0};
   uint8_t dst[6 * 5 * 4];
   uint8_t *src = malloc(7 * bpp);
   unsigned x, y;
   CHECK(src != NULL, "allocate cropped input");
   if (!src)
      return;
   memset(src, 0x37, 7 * bpp);
   memset(src + 3 * bpp, 0xff, bpp);
   memset(dst, 0xcc, sizeof(dst));
   page.buf = dst;
   state.si.xres = 6;
   state.si.yres = 5;
   data.current_state = &state;
   data.cur_page = &page;
   data.bpp = bpp;
   data.fb_framesize = 6 * 5 * bpp;
   omapfb_blit_frame(&data, src, 3, 2, 4 * bpp);
   for (y = 0; y < 5; y++)
      for (x = 0; x < 6 * bpp; x++)
         CHECK(dst[y * 6 * bpp + x] == (y < 2 && x < 3 * bpp ? 0x37 : 0),
               "cropped rows on a larger page");
   state.si.xres = 3;
   state.si.yres = 2;
   data.fb_framesize = 6 * bpp;
   omapfb_blit_frame(&data, src, 3, 2, 3 * bpp);
   CHECK(!memcmp(dst, src, 6 * bpp), "tightly packed frame");
   free(src);
}

int main(void)
{
   static const char *dejavu =
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf";
   omap_video_t vid;
   omapfb_data_t data;
   omapfb_state_t state;
   omapfb_page_t page;
   uint32_t *px;
   FILE *f;

   check_blit(2);
   check_blit(4);
   if (!(f = fopen(dejavu, "rb")))
   {
      printf("  skip: no %s on this runner\n", dejavu);
      return fails != 0;
   }
   fclose(f);
   read_real_files = 1;

   memset(&vid, 0, sizeof(vid));
   memset(&data, 0, sizeof(data));
   memset(&state, 0, sizeof(state));
   memset(&page, 0, sizeof(page));
   /* Exactly the page's pixels: a blend past it is an overflow */
   px                  = (uint32_t*)calloc(PAGE_W * PAGE_H, sizeof(*px));
   page.buf            = px;
   state.si.xres       = PAGE_W;
   data.current_state  = &state;
   data.cur_page       = &page;
   data.bpp            = 4;
   vid.omap            = &data;
   vid.bytes_per_pixel = 4;
   vid.dims            = VIDEO_SCALE_PACK(PAGE_W, PAGE_H);
   config_get_ptr()->bools.video_font_enable = true;
   config_get_ptr()->floats.video_font_size = 24;
   config_get_ptr()->floats.video_msg_color_r = 1.0f;
   config_get_ptr()->floats.video_msg_color_g = 1.0f;
   config_get_ptr()->floats.video_msg_color_b = 1.0f;
   snprintf(config_get_ptr()->paths.path_font, sizeof(config_get_ptr()->paths.path_font),
         "%s", dejavu);
   omap_init_font(&vid);
   if (!vid.font)
   {
      printf("  FAIL: the font\n");
      return 1;
   }

   CHECK(!vid.font_driver->get_atlas(vid.font)->dirty, "no glyphs before first draw");

   /* At the top of the page: '-' lies above it, wholly clipped */
   config_get_ptr()->floats.video_msg_pos_x = 0.1f;
   config_get_ptr()->floats.video_msg_pos_y = 1.0f;
   font_driver_frame_begin();
   omap_render_msg(&vid, "--");
   CHECK(page_ink(px) == 0, "a glyph wholly above the page draws nothing");

   /* A descender there reaches down into the page and is clipped */
   omap_render_msg(&vid, "g");
   CHECK(page_ink(px) > 0, "a glyph partly above the page draws its rest");

   /* Mid-page, whole */
   memset(px, 0, PAGE_W * PAGE_H * sizeof(*px));
   config_get_ptr()->floats.video_msg_pos_y = 0.5f;
   font_driver_frame_begin();
   omap_render_msg(&vid, "-T-");
   CHECK(page_ink(px) > 0, "a message mid-page draws");

   vid.font_driver->free(vid.font);
   free(px);
   if (fails)
      return 1;
   printf("  omap: glyphs clipped to the page, nothing blended past it\n");
   return 0;
}
