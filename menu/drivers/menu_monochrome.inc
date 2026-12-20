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
