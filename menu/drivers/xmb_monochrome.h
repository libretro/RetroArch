/* Monochrome uses the original 256-unit canvas, including transparent
 * margins. Keep the 1/16-unit contours independent of display filtering. */
#include "xmb_monochrome.inc"
#include "menu_pointer.h"

#include "../../gfx/gfx_monochrome.h"

/* The keyboard keycaps use an opaque face, a top highlight and a
 * two-unit bevel. Measure distance from the rounded corner centres. */
static void xmb_mono_key(uint32_t *pixels, bool hover)
{
   unsigned x, y;
   for (y = 0; y < GFX_MONO_SIDE; y++)
      for (x = 0; x < GFX_MONO_SIDE; x++)
      {
         double dx = fabs(x - 127.5) - 97;
         double dy = fabs(y - 127.5) - 97;
         double r = (dx > 0 && dy > 0) ? sqrt(dx*dx + dy*dy) : MAX(dx,dy);
         unsigned alpha = r <= 15.5 ? 255 : r >= 16.5 ? 0 :
               (unsigned)((16.5-r)*255 + 0.5);
         unsigned rgb = r > 14 ? 0x1c1f1f :
               (y < 32 && r > 12) ? (hover ? 0x586468 : 0x434d4f) :
               (hover ? 0x454f52 : 0x2e3436);
         *pixels++ = (alpha << 24) | rgb;
      }
}

static size_t xmb_mono_find(const char *name)
{
   size_t lo = 0, hi = ARRAY_SIZE(xmb_mono_icons);
   while (lo < hi)
   {
      size_t i = lo + (hi - lo) / 2;
      int diff = strcmp(name, xmb_mono_icons[i].name);
      if (!diff)
         return i;
      if (diff < 0)
         hi = i;
      else
         lo = i + 1;
   }
   return ARRAY_SIZE(xmb_mono_icons);
}

static unsigned xmb_mono_render(struct gfx_mono_work *work, const char *name)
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
   i = xmb_mono_find(name);
   if (i == ARRAY_SIZE(xmb_mono_icons))
      return 0;
   return gfx_mono_outline(work,
         xmb_mono_points + xmb_mono_icons[i].start,
         xmb_mono_icons[i].count) ? GFX_MONO_SIDE : 0;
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
   if (!gfx_mono_outline(work, xmb_mono_points + xmb_mono_icons[i].start,
            xmb_mono_icons[i].count))
   {
      free(work);
      return false;
   }
   /* Scaling and queued uploads take ownership of the pixel buffer. */
   img->pixels = (uint32_t*)malloc(sizeof(work->pixels));
   if (img->pixels)
   {
      memcpy(img->pixels, work->pixels, sizeof(work->pixels));
      img->width = img->height = GFX_MONO_SIDE;
   }
   free(work);
   return img->pixels != NULL;
}
#endif
