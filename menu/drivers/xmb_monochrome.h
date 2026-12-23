/* Monochrome uses the original 256-unit canvas, including transparent
 * margins. Keep the 1/16-unit contours independent of display filtering. */
#include "menu_monochrome.inc"
#include "menu_pointer.h"

#include "../../gfx/gfx_monochrome.h"

/* The keyboard keycaps use an opaque face, a top highlight and a
 * two-unit bevel. Measure distance from the rounded corner centres. */
static void xmb_mono_key(uint32_t *pixels, bool hover)
{
   unsigned x, y;
   unsigned face = hover ? 0x454f52 : 0x2e3436;
   unsigned highlight = hover ? 0x586468 : 0x434d4f;

   /* Reflect the corner geometry, keeping the highlight on top.
    * Row 31 reaches the straight sides but still includes the highlight. */
   for (y = 0; y < 32; y++)
   {
      uint32_t *top = pixels + y * GFX_MONO_SIDE;
      uint32_t *bottom = pixels + (GFX_MONO_SIDE - 1 - y) * GFX_MONO_SIDE;
      double dy = 30.5 - y;
      for (x = 0; x < GFX_MONO_SIDE / 2; x++)
      {
         double dx = 30.5 - x;
         double r = (dx > 0 && dy > 0) ? sqrt(dx*dx + dy*dy) : MAX(dx,dy);
         unsigned alpha = r <= 15.5 ? 255 : r >= 16.5 ? 0 :
               (unsigned)((16.5-r)*255 + 0.5);
         unsigned rgb = r > 14 ? 0x1c1f1f : face;
         bottom[x] = bottom[GFX_MONO_SIDE - 1 - x] = (alpha << 24) | rgb;
         if (r > 12 && r <= 14)
            rgb = highlight;
         top[x] = top[GFX_MONO_SIDE - 1 - x] = (alpha << 24) | rgb;
      }
   }
   for (y = 32; y < GFX_MONO_SIDE - 32; y++)
      memmove(pixels + y * GFX_MONO_SIDE, pixels + (GFX_MONO_SIDE - 32) * GFX_MONO_SIDE,
            GFX_MONO_SIDE * sizeof(*pixels));
}

static unsigned xmb_mono_draw_icon(struct gfx_mono_work *work, size_t i, unsigned side)
{
   enum menu_mono_detail detail = menu_mono_detail_for(xmb_mono_name(i));
   if (detail == MENU_MONO_SATURN)
      menu_mono_saturn(work->pixels, GFX_MONO_SIDE);
   else
   {
      /* Finish hardware details at native resolution before filtering. */
      unsigned drawn = gfx_mono_outline_size(work,
            xmb_mono_points + xmb_mono_icons[i].start, xmb_mono_icons[i].count,
            detail == MENU_MONO_PLAIN ? side : GFX_MONO_SIDE);
      if (!drawn || detail == MENU_MONO_PLAIN)
         return drawn;
      menu_mono_finish(work->pixels, GFX_MONO_SIDE, detail);
   }
   return GFX_MONO_SIDE;
}

static unsigned xmb_mono_render(struct gfx_mono_work *work, const char *name,
      size_t len, unsigned side)
{
   size_t i;
   if (string_is_equal(name, "pointer.png"))
   {
      menu_pointer_render(work->pixels);
      return MENU_POINTER_SIZE;
   }
   if (string_is_equal(name, "key.png") || string_is_equal(name, "key-hover.png"))
   {
      xmb_mono_key(work->pixels, string_is_equal(name, "key-hover.png"));
      return GFX_MONO_SIDE;
   }
   i = xmb_mono_find_len(name, len);
   if (i == ARRAY_SIZE(xmb_mono_icons))
      return 0;
   return xmb_mono_draw_icon(work, i, side);
}

#ifdef HAVE_GFX_WIDGETS
/* The loading widget runs independently of the active menu driver.
 * Share only immutable artwork, never the menu's texture handles. */
bool xmb_monochrome_image(const char *filename, struct texture_image *img)
{
   struct gfx_mono_work *work;
   size_t i = xmb_mono_find(filename);
   if (i == ARRAY_SIZE(xmb_mono_icons))
      return false;
   if (!img)
      return true;

   work = (struct gfx_mono_work*)malloc(sizeof(*work));
   if (!work)
      return false;
   if (!xmb_mono_draw_icon(work, i, GFX_MONO_SIDE))
   {
      free(work);
      return false;
   }
   /* Pixels are the first member, so scaling or a queued upload
    * can free the original allocation through img->pixels. */
   img->pixels = work->pixels;
   img->width = img->height = GFX_MONO_SIDE;
   return true;
}
#endif
