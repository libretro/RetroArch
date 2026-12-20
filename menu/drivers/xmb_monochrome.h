/* Monochrome uses the original 256-unit canvas, including transparent
 * margins. Keep the 1/16-unit contours independent of display filtering. */
#include "xmb_monochrome.inc"
#include "menu_pointer.h"

#define XMB_MONO_SIDE 256
struct xmb_mono_work
{
   uint32_t pixels[XMB_MONO_SIDE * XMB_MONO_SIDE];
   uint16_t hits[XMB_MONO_SIDE * 8][96];
   uint8_t counts[XMB_MONO_SIDE * 8];
};

/* The keyboard keycaps use an opaque face, a top highlight and a
 * two-unit bevel. Measure distance from the rounded corner centres. */
static void xmb_mono_key(uint32_t *pixels, bool hover)
{
   unsigned x, y;
   for (y = 0; y < XMB_MONO_SIDE; y++)
      for (x = 0; x < XMB_MONO_SIDE; x++)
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

/* Collect edge crossings only on the scanlines touched by each edge.
 * Half-open intervals avoid counting a shared vertex twice. */
static bool xmb_mono_outline(struct xmb_mono_work *work,
      const uint32_t *points, unsigned count)
{
   unsigned i, first = 0, y;
   memset(work->counts, 0, sizeof(work->counts));
   for (i = 0; i < count; i++)
   {
      uint32_t a = points[i], b;
      int x0, y0, x1, y1, row;
      if (a & (1u << 26))
         first = i;
      b = i+1 == count || (points[i+1] & (1u << 26))
            ? points[first] : points[i+1];
      if ((a & 0x3ffe000u) > (b & 0x3ffe000u))
      {
         uint32_t temp = a;
         a = b;
         b = temp;
      }
      x0 = a & 8191;
      x1 = b & 8191;
      y0 = (a >> 13) & 8191;
      y1 = (b >> 13) & 8191;
      for (row = y0/2; row < y1/2; row++)
      {
         unsigned j = work->counts[row];
         uint16_t *hits = work->hits[row];
         int x = (x0*(y1-y0) + (2*row+1-y0)*(x1-x0) + (y1-y0)/2) / (y1-y0);
         if (j == ARRAY_SIZE(work->hits[0]))
            return false;
         work->counts[row]++;
         while (j && hits[j-1] > x)
         {
            hits[j] = hits[j-1];
            j--;
         }
         hits[j] = (uint16_t)x;
      }
   }

   /* Even-odd fill preserves holes. Sum 16 horizontal coverage units
    * on each of eight subrows, keeping transparent texels white. */
   for (y = 0; y < XMB_MONO_SIDE; y++)
   {
      unsigned row, x;
      uint8_t coverage[XMB_MONO_SIDE] = {0};
      for (row = y*8; row < y*8+8; row++)
      {
         const uint16_t *hits = work->hits[row];
         for (i = 1; i < work->counts[row]; i += 2)
         {
            unsigned end = hits[i];
            for (x = hits[i-1]; x < end; )
            {
               unsigned next = MIN((x | 15u) + 1, end);
               coverage[x >> 4] += next - x;
               x = next;
            }
         }
      }
      for (x = 0; x < XMB_MONO_SIDE; x++)
      {
         unsigned alpha = (coverage[x]*255u + 64) >> 7;
         work->pixels[y*XMB_MONO_SIDE+x] = (alpha << 24) | 0xffffffu;
      }
   }
   return true;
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

static unsigned xmb_mono_render(struct xmb_mono_work *work, const char *name)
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
      return XMB_MONO_SIDE;
   }
   i = xmb_mono_find(name);
   if (i == ARRAY_SIZE(xmb_mono_icons))
      return 0;
   return xmb_mono_outline(work,
         xmb_mono_points + xmb_mono_icons[i].start,
         xmb_mono_icons[i].count) ? XMB_MONO_SIDE : 0;
}
