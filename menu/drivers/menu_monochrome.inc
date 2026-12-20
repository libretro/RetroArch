/* Compile the contour table once, including in menus built without XMB. */
#include "xmb_monochrome.inc"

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

/* Only paired system artwork can override a platform alias. An arbitrary
 * playlist name must not select a settings or navigation glyph. */
unsigned menu_playlist_icon_id(const char *name)
{
   unsigned platform;
   char filename[128];
   size_t len, index;
   if (string_is_empty(name))
      return MENU_PLATFORM_NONE;
   platform = menu_system_platform(name);
   if (platform && string_is_equal_noncase(name, menu_platform_names[platform]))
      return platform;
   len = strlen(name);
   if (len + sizeof("-content.png") > sizeof(filename))
      return platform;
   memcpy(filename, name, len);
   memcpy(filename + len, "-content.png", sizeof("-content.png"));
   if (xmb_mono_find(filename) == ARRAY_SIZE(xmb_mono_icons))
      return platform;
   memcpy(filename + len, ".png", sizeof(".png"));
   index = xmb_mono_find(filename);
   /* Keep the platform for theme colours and console views. */
   return index < ARRAY_SIZE(xmb_mono_icons)
         ? ((unsigned)index + 1) * MENU_PLATFORM_COUNT + platform : platform;
}

static size_t menu_mono_index(unsigned id)
{
   const char *name;
   char filename[128];
   if (!id)
      return ARRAY_SIZE(xmb_mono_icons);
   if (id >= MENU_PLATFORM_COUNT)
      return id / MENU_PLATFORM_COUNT - 1;
   switch (id)
   {
      case MENU_PLATFORM_NAOMI2: name = "SEGA - NAOMI 2.png"; break;
      case MENU_PLATFORM_MAC:    name = "Apple - Macintosh II.png"; break;
      case MENU_PLATFORM_PALM:   name = "Mobile - Palm OS.png"; break;
      case MENU_PLATFORM_JAVA:   name = "Mobile - J2ME.png"; break;
      case MENU_PLATFORM_TI83:   name = "Texas Instruments - TI-83.png"; break;
      case MENU_PLATFORM_IMAGE:  name = "image.png"; break;
      case MENU_PLATFORM_AUDIO:  name = "~core-DISC"; break;
      case MENU_PLATFORM_CAMERA: name = "~core-CAPTURE"; break;
      case MENU_PLATFORM_PCW:    name = "~core-PCW"; break;
      case MENU_PLATFORM_X16:    name = "~core-X16"; break;
      default:
         name = menu_platform_names[id];
         if (*name != '~')
         {
            size_t len = strlen(name);
            if (len + sizeof(".png") > sizeof(filename))
               return ARRAY_SIZE(xmb_mono_icons);
            memcpy(filename, name, len);
            memcpy(filename + len, ".png", sizeof(".png"));
            name = filename;
         }
         break;
   }
   return xmb_mono_find(name);
}

const uint32_t *menu_system_contour(unsigned id, unsigned *count)
{
   size_t index = menu_mono_index(id);
   if (index >= ARRAY_SIZE(xmb_mono_icons))
      return NULL;
   *count = xmb_mono_icons[index].count;
   return xmb_mono_points + xmb_mono_icons[index].start;
}

/* Three-button Mega Drive pad. The 32X and Mega-CD share the base
 * contour, so replace the D-pad only on the Genesis artwork. */
static void menu_mono_genesis_pad(uint32_t *p, unsigned side)
{
   unsigned x, y;
   unsigned step = 256 / side;
   /* Four samples per axis in eighths of a design pixel. Fold the
    * rounded cross into one octant, leaving a dimple at the centre. */
   for (y = 96 / step; y < 168 / step; y++)
      for (x = 24 / step; x < 96 / step; x++)
      {
         unsigned i, j, coverage = 0;
         for (j = 0; j < 4; j++)
            for (i = 0; i < 4; i++)
            {
               int dx = abs((int)((8*x + 2*i + 1) * step) - 60*8);
               int dy = abs((int)((8*y + 2*j + 1) * step) - 132*8);
               int r2 = dx*dx + dy*dy;
               int along = MAX(dx, dy);
               int across = MIN(dx, dy);
               int u = MAX(along - 19*8, 0);
               int v = MAX(across - 3*8, 0);
               /* Recessed rocker, bezel and four outward pointers. */
               if (r2 >= 36*36*64 || r2 < 4*4*64)
                  coverage += 255;
               else if (r2 >= 26*26*64 && r2 < 33*33*64)
                  coverage += along >= 28*8 && along + 2*across <= 33*8 + 4 ? 0 : 220;
               else if (r2 < 22*22*64 && u*u + v*v >= 3*3*64)
               {
                  int a = MAX(9*8 - across, 0);
                  int b = MAX(9*8 - along, 0);
                  /* Four diagonal arrows on the rocker face. */
                  if (along <= 14*8 && along + across >= 22*8)
                     continue;
                  if (a*a + b*b <= 3*3*64)
                     coverage += 160;
               }
            }
         p[y * side + x] = (((coverage + 8) / 16) << 24) | 0xffffffu;
      }
}

static void menu_mono_finish(uint32_t *p, unsigned side, const char *name)
{
   unsigned x, y;
   unsigned step = 256 / side;
   if (string_is_equal(name, "Sega - Mega Drive - Genesis.png"))
      menu_mono_genesis_pad(p, side);
   else if (string_is_equal(name, "Commodore - 128.png"))
   {
      /* Preserve the traced keybed inside the translucent rim. */
      for (y = 44 / step; y < 216 / step; y++)
      {
         double v = (y + 0.5) * step;
         double edge = v < 108 ? 20 - (v - 52) / 7 :
               v < 116 ? 12 - (v - 108) / 2 : 8;
         if (v < 52)
            edge = 28 - sqrt(64 - (52 - v) * (52 - v));
         else if (v > 208)
            edge = 16 - sqrt(64 - (v - 208) * (v - 208));
         for (x = 0; x < side / 2; x++)
         {
            double u = (x + 0.5) * step;
            double distance = MIN(u - edge, MIN(v - 44, 216 - v));
            unsigned alpha;
            double width = step * 0.65;
            if (distance >= 8 + width)
               break;
            if (distance < width)
               alpha = distance <= -width ? 0 : (unsigned)(64 + distance * 64 / width);
            else if (distance > 8 - width && v >= 52 && v < 208)
               alpha = 128 + (unsigned)((p[y * side + x] >> 24) > 128
                     ? (distance - 8 + width) * 63.5 / width : 0);
            else
               alpha = 128;
            p[y * side + x] = p[(y + 1) * side - 1 - x] =
                  (alpha << 24) | 0xffffffu;
         }
      }
   }
   else if (string_is_equal(name, "Atari - ST (Tapes).png"))
   {
      /* Square key corners before applying the source's soft edge
       * once along each axis. Retain the unfiltered previous sample. */
      unsigned axis, weight = 30 / step;
      for (y = 124 / step; y < 176 / step; y++)
         for (x = 20 / step; x < 236 / step; x++)
            p[y * side + x] = p[y * side + x] >> 31 ? 0xffffffffu : 0xffffffu;
      for (axis = 0; axis < 2; axis++)
      {
         unsigned stride = axis ? side : 1;
         unsigned lines = (axis ? 224 : 108) / step;
         unsigned length = (axis ? 108 : 224) / step;
         for (y = 0; y < lines; y++)
         {
            uint32_t *q = p + (72 * side + 16) / step + y * (axis ? 1 : side);
            unsigned prev = 0;
            for (x = 0; x < length; x++, q += stride)
            {
               unsigned a = *q >> 24;
               unsigned sum = (prev + (q[stride] >> 24)) * weight
                     + a * (256 - 2 * weight);
               *q = (((sum + 128) >> 8) << 24) | 0xffffffu;
               prev = a;
            }
         }
      }
   }
}

void menu_system_finish_mask(uint32_t *pixels, unsigned id)
{
   if (id == MENU_PLATFORM_C128 || id == MENU_PLATFORM_GENESIS
         || id >= MENU_PLATFORM_COUNT)
   {
      size_t index = menu_mono_index(id);
      if (index < ARRAY_SIZE(xmb_mono_icons))
         menu_mono_finish(pixels, MENU_ART_SIZE, xmb_mono_icons[index].name);
   }
}
