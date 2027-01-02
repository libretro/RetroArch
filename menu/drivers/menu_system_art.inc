#include "menu_core_platform.h"
#include "menu_core_platform.inc"
#include "menu_icon_raster.h"

#if defined(HAVE_OZONE) || defined(HAVE_XMB)
#include "menu_settings_icons.h"

unsigned menu_settings_icon_render(uint32_t *p, unsigned glyph, unsigned limit)
{
   unsigned i;
   memset(p, 0, MENU_ART_SIZE * MENU_ART_SIZE * sizeof(*p));
   switch (glyph)
   {
      case MENU_GLYPH_FILE_BROWSER:
         /* Folder tab and two inset adjustment sliders. */
         OZ_BOX(22,20,10,5,3,false);
         OZ_BOX(32,34,20,15,3,false);
         OZ_BOX(32,29,14,1.5,1.5,true);
         OZ_DISC(26,29,3.5,true);
         OZ_BOX(32,39,14,1.5,1.5,true);
         OZ_DISC(38,39,3.5,true);
         break;
      case MENU_GLYPH_STATE_STACK:
         /* Stacked save slots, with the front slot labelled. */
         OZ_BOX(32,12,13,2,2,false);
         OZ_BOX(32,19,17,2,2,false);
         OZ_BOX(32,39,21,15,3,false);
         OZ_BOX(32,39,16,10,1,true);
         OZ_BOX(32,39,8,2,2,false);
         break;
      case MENU_GLYPH_REPLAY:
         {
            static const ozone_point_t arrow[] = {{9,10},{9,26},{25,26}};
            static const ozone_point_t play[] = {{28,23},{28,41},{42,32}};
            OZ_DISC(32,32,22,false);
            OZ_DISC(32,32,17,true);
            OZ_BOX(13,25,7,6,0,true);
            OZ_POLY(arrow,false);
            OZ_POLY(play,false);
         }
         break;
      case MENU_GLYPH_PALETTE:
         {
            static const ozone_point_t body[] = {
               {32,10}, {45,10},{55,19},{55,31},
               {55,40},{49,43},{42,42},
               {36,41},{34,44},{36,49},
               {38,54},{33,56},{26,54},
               {15,51},{9,43},{9,32},
               {9,20},{19,10},{32,10}
            };
            OZ_CONTOUR(body,false,false);
            OZ_DISC(19,34,3.8,true);
            OZ_DISC(24,22,3.8,true);
            OZ_DISC(37,20,3.8,true);
            OZ_DISC(46,30,3.8,true);
         }
         break;
      case MENU_GLYPH_VISIBILITY:
         {
            static const ozone_point_t lid[] = {
               {7,32}, {19,9},{45,9},{57,32},
               {45,55},{19,55},{7,32}
            };
            OZ_CONTOUR(lid,false,false);
            OZ_DISC(32,32,12,true);
            OZ_DISC(32,32,6.5,false);
         }
         break;
#ifdef HAVE_XMB
      case MENU_GLYPH_SPARKLES:
         {
            static const ozone_point_t star[] = {
               {25,15},{30,30},{43,35},{30,40},
               {25,55},{20,40},{7,35},{20,30}
            };
            OZ_POLY(star,false);
            ozone_icon_stroke(p,45,10,45,24,1.8);
            ozone_icon_stroke(p,38,17,52,17,1.8);
            OZ_DISC(47,48,3.5,false);
         }
         break;
      case MENU_GLYPH_OPACITY:
         OZ_DISC(32,32,21,false);
         {
            static const ozone_point_t half[] = {
               {32,15}, {54.5,15},{54.5,49},{32,49},
               {32,38},{32,26},{32,15}
            };
            OZ_CONTOUR(half,false,true);
         }
         break;
#endif
      case MENU_GLYPH_SPEAKER:
         {
            static const ozone_point_t cone[] = {
               {12,25},{21,25},{32,15},{32,49},{21,39},{12,39}
            };
            /* Two concentric sound waves, clipped to the right. */
            OZ_DISC(31,32,22,false);
            OZ_DISC(31,32,18,true);
            OZ_DISC(31,32,13,false);
            OZ_DISC(31,32,9,true);
            OZ_BOX(19,32,19,24,0,true);
            OZ_BOX(43,12,16,5,0,true);
            OZ_BOX(43,52,16,5,0,true);
            OZ_POLY(cone,false);
            ozone_icon_outline(p,cone,ARRAY_SIZE(cone),1.5);
         }
         break;
      case MENU_GLYPH_MIC:
         OZ_BOX(32,28,17,17,17,false);
         OZ_BOX(32,28,13,13,13,true);
         OZ_BOX(32,17,19,11,0,true);
         OZ_BOX(32,24,8,13,8,false);
         OZ_BOX(32,48,2,6,0,false);
         OZ_BOX(32,53,10,2,2,false);
         break;
      case MENU_GLYPH_RESIZE:
         OZ_BOX(32,32,22,18,3,false);
         OZ_BOX(32,32,18,14,1,true);
         OZ_BOX(22,40,9,7,1,false);
         OZ_BOX(22,40,5,3,0,true);
         ozone_icon_stroke(p,34,31,44,23,2);
         ozone_icon_stroke(p,36,23,44,23,2);
         ozone_icon_stroke(p,44,23,44,30,2);
         break;
      case MENU_GLYPH_HAPTIC:
         OZ_BOX(32,32,10,19,4,false);
         OZ_BOX(32,31,6.5,14,1,true);
         for (i = 0; i < 2; i++)
         {
            int side = i ? 1 : -1;
            OZ_BOX(32 + side * 16,32,1.8,12,1.8,false);
            OZ_BOX(32 + side * 22,32,1.8,6,1.8,false);
         }
         break;
      case MENU_GLYPH_STEREO:
         OZ_BOX(32,31,24,13,5,false);
         OZ_BOX(32,43,4,5,4,true);
         OZ_BOX(21,31,7,7,2,true);
         OZ_BOX(43,31,7,7,2,true);
         break;
   }
   return ozone_icon_resolve_size(p, limit);
}
#endif

/* Monochrome playlist artwork in the sidebar's 64-unit design space.
 * Punch controls out of the shell before resolving sample coverage. */
static void ozone_system_dpad(uint32_t *p, double x, double y, double r)
{
   OZ_BOX(x,y,r,r*.34,.55,true);
   OZ_BOX(x,y,r*.34,r,.55,true);
}

static void ozone_system_buttons(uint32_t *p, double x, double y, double d)
{
   OZ_DISC(x-d,y,d*.39,true);
   OZ_DISC(x+d,y,d*.39,true);
   OZ_DISC(x,y-d,d*.39,true);
   OZ_DISC(x,y+d,d*.39,true);
}

static void ozone_system_stick(uint32_t *p, double x, double y, double r)
{
   OZ_DISC(x,y,r,true);
   OZ_DISC(x,y,r*.65,false);
}

static void ozone_system_offset(uint32_t *p, const ozone_point_t *src,
      unsigned count, double x, bool erase)
{
   ozone_point_t v[8];
   unsigned i;
   if (count > ARRAY_SIZE(v))
      return;
   for (i = 0; i < count; i++)
   {
      v[i] = src[i];
      v[i].x += x;
   }
   ozone_icon_polygon(p,v,count,erase);
}

static void ozone_system_mask(uint32_t *p, unsigned icon)
{
   unsigned i, j;
   switch (icon)
   {
      /* Core families that don't have a single hardware platform. */
      case MENU_PLATFORM_F_BARS:
      case MENU_PLATFORM_F_ENGINE:
      case MENU_PLATFORM_F_PONG:
         OZ_BOX(32,28,28,19,4,false);
         OZ_BOX(32,27,24,14,1,true);
         OZ_BOX(32,50,5,4,0,false);
         OZ_BOX(32,54,13,2,2,false);
         if (icon == MENU_PLATFORM_F_BARS)
         {
            for (i = 0; i < 7; i++)
               OZ_BOX(14+i*6,25,2.1,9,.5,false);
            OZ_BOX(19,37,7,1,1,false);
            OZ_BOX(42,37,10,1,1,false);
         }
         else if (icon == MENU_PLATFORM_F_PONG)
         {
            OZ_BOX(14,22,2,6,1,false);
            OZ_BOX(50,32,2,6,1,false);
            OZ_DISC(23,26,2.6,false);
            for (i = 0; i < 5; i++)
               OZ_BOX(32,17+i*5,1,1.4,.4,false);
         }
         else
         {
            ozone_icon_stroke(p,16,20,24,27,2);
            ozone_icon_stroke(p,24,27,16,34,2);
            OZ_BOX(37,34,8,2,1,false);
         }
         break;
      case MENU_PLATFORM_F_CPU:
      case MENU_PLATFORM_F_GPU:
         for (i = 0; i < 6; i++)
         {
            OZ_BOX(14.5+7*i,32,1.8,28,1,false);
            OZ_BOX(32,14.5+7*i,28,1.8,1,false);
         }
         OZ_BOX(32,32,22,22,4,false);
         OZ_BOX(32,32,16,16,2,true);
         if (icon == MENU_PLATFORM_F_CPU)
         {
            OZ_BOX(32,32,11,11,2,false);
            OZ_DISC(25,39,1.6,true);
         }
         else
            for (i = 0; i < 3; i++)
               OZ_BOX(24+8*i,36-2*i,2.6,7+2*i,1,false);
         break;
      case MENU_PLATFORM_F_AUDIO:
         OZ_BOX(32,32,20,28,4,false);
         OZ_DISC(32,16,7,true);
         OZ_DISC(32,16,3,false);
         OZ_DISC(32,40,14,true);
         OZ_DISC(32,40,10,false);
         OZ_DISC(32,40,5,true);
         break;
      case MENU_PLATFORM_F_MULTI:
         for (i = 0; i < 3; i++)
         {
            static const ozone_point_t base[] = {{4,18},{32,31},{60,18},
               {60,25},{32,38},{4,25}};
            ozone_point_t layer[ARRAY_SIZE(base)];
            for (j = 0; j < ARRAY_SIZE(base); j++)
            {
               layer[j] = base[j];
               layer[j].y += i*12;
            }
            OZ_POLY(layer,false);
         }
         {
            static const ozone_point_t lid[] = {{4,18},{32,5},{60,18},{32,31}};
            OZ_POLY(lid,false);
            OZ_BOX(32,18,8,1.5,1,true);
         }
         break;
      case MENU_PLATFORM_F_BOOK:
         for (i = 0; i < 2; i++)
         {
            double x = 17 + 30*i;
            OZ_BOX(x,32,13.5,21,3,false);
            for (j = 0; j < 5; j++)
               OZ_BOX(x-(j == 4 ? 3 : 0),21+j*5.5,j == 4 ? 6 : 9,1,1,true);
         }
         OZ_BOX(32,53,4,2,2,false);
         break;
      case MENU_PLATFORM_F_NET:
         OZ_DISC(32,32,27,false);
         OZ_DISC(32,32,23,true);
         for (i = 0; i < 2; i++)
         {
            double w = i ? 10 : 14;
            ozone_icon_box(p,32,32,w,25,w,25,i != 0);
         }
         OZ_BOX(32,32,25,2,0,false);
         OZ_BOX(32,19,21,1.6,0,false);
         OZ_BOX(32,45,21,1.6,0,false);
         break;
      case MENU_PLATFORM_F_TARGET:
         OZ_DISC(32,32,24,false);
         OZ_DISC(32,32,19,true);
         OZ_DISC(32,32,4,false);
         for (i = 0; i < 2; i++)
         {
            OZ_BOX(32,11+42*i,2,8,1,false);
            OZ_BOX(11+42*i,32,8,2,1,false);
         }
         break;
      case MENU_PLATFORM_F_SHIP:
      {
         static const ozone_point_t craft[] = {{32,4},{40,26},{55,41},
            {55,50},{38,44},{32,60},{26,44},{9,50},{9,41},{24,26}};
         OZ_POLY(craft,false);
         OZ_BOX(32,29,2.5,8,2.5,true);
         OZ_BOX(16,44,2,7,1,false);
         OZ_BOX(48,44,2,7,1,false);
         break;
      }
      case MENU_PLATFORM_F_PUZZLE:
         for (i = 0; i < 8; i++)
            OZ_BOX(14+i%3*18,14+i/3*18,8,8,2.5,false);
         OZ_DISC(32,32,4,true);
         break;
      case MENU_PLATFORM_F_ROM:
      {
         static const ozone_point_t floppy[] = {{7,7},{48,7},{57,16},
            {57,57},{7,57}};
         OZ_POLY(floppy,false);
         OZ_BOX(32,16,14,10,1,true);
         OZ_BOX(39,16,3,7,1,false);
         OZ_BOX(32,43,18,11,2,true);
         for (i = 0; i < 3; i++)
            OZ_BOX(32,38+i*5,13,1,1,false);
         break;
      }
      case MENU_PLATFORM_F_CART:
         OZ_BOX(32,32,22,26,3,false);
         OZ_BOX(32,23,17,12,2,true);
         OZ_BOX(32,50,17,8,1,true);
         for (i = 0; i < 8; i++)
            OZ_BOX(18+i*4,50,1,5,.5,false);
         break;
      case MENU_PLATFORM_F_DICT:
         OZ_BOX(32,32,28,23,3,false);
         OZ_BOX(32,22,23,9,1,true);
         OZ_BOX(32,33,28,1,0,true);
         for (i = 0; i < 27; i++)
            OZ_BOX(12+i%9*5,38+i/9*5,1.9,1.6,.6,true);
         OZ_BOX(32,52,10,1,.6,true);
         break;
      case MENU_PLATFORM_F_PAD:
      case MENU_PLATFORM_F_POCKET:
         OZ_BOX(32,32,29,17,icon == MENU_PLATFORM_F_PAD ? 15 : 4,false);
         if (icon == MENU_PLATFORM_F_PAD)
         {
            OZ_BOX(32,24,13,5,2,true);
            OZ_BOX(32,39,5,1,1,true);
         }
         else
            OZ_BOX(32,32,13,12,1.5,true);
         ozone_system_dpad(p,11,32,5.5);
         OZ_DISC(50,35,3,true);
         OZ_DISC(56,29,3,true);
         break;
      case MENU_PLATFORM_GAMECOM:
         OZ_BOX(32,32,29,17,3,false);
         OZ_BOX(31,28,13,9,1,true);
         ozone_system_dpad(p,11,31,4.5);
         ozone_system_buttons(p,52,28,5);
         OZ_BOX(32,40,29,.9,0,true);
         OZ_BOX(32,45,17,1.6,1.6,true);
         OZ_BOX(32,45,3,1,1,false);
         for (i = 0; i < 3; i++)
            OZ_BOX(48+i*4,37,1.4,.8,.5,true);
         break;
      case MENU_PLATFORM_DUCK:
         OZ_BOX(32,32,18,29,7,false);
         OZ_BOX(32,20,14,12,4,true);
         OZ_BOX(32,20,12,10,3,false);
         OZ_BOX(32,20,10,9,1,true);
         ozone_system_dpad(p,23,42,6);
         OZ_DISC(36,41,2.5,true);
         OZ_DISC(44,40,2.5,true);
         OZ_BOX(35,49,3,1,1,true);
         OZ_BOX(43,48,3,1,1,true);
         break;
      case MENU_PLATFORM_NGAGE:
      {
         static const ozone_point_t handset[] = {
            {10,17},{18,15},{46,15},{54,17},
            {59,18},{61,28},{61,34},
            {61,38},{47,48},{32,48},
            {17,48},{3,38},{3,34},
            {3,28},{5,18},{10,17}};
         OZ_CONTOUR(handset,false,false);
         OZ_BOX(32,29,9,11,4,true);
         ozone_system_dpad(p,13,26,6);
         for (i = 0; i < 12; i++)
            OZ_BOX(45+i%3*4.5,22+i/3*5,1.7,1.8,.65,true);
         for (i = 0; i < 3; i++)
            OZ_BOX(9+i*5,35,2,1.6,.6,true);
         break;
      }
      case MENU_PLATFORM_ARCADIA:
         OZ_BOX(32,32,15,29,2,false);
         OZ_BOX(32,9,11,2,1,true);
         OZ_BOX(32,26,11,13,1,true);
         for (i = 0; i < 12; i++)
            OZ_DISC(26+i%3*6,17+i/3*6,2,false);
         ozone_system_stick(p,32,50,8);
         OZ_DISC(32,50,2,true);
         break;
      case MENU_PLATFORM_CHANNELF:
         OZ_BOX(32,37,9,24,2,false);
         OZ_BOX(32,13,5,5,1,false);
         OZ_BOX(32,8,8,5,5,false);
         for (i = 0; i < 14; i++)
            OZ_BOX(32,18+i*3,7,.8,.5,true);
         break;
      case MENU_PLATFORM_PLAYDIA:
      {
         static const ozone_point_t controller[] = {
            {8,21},{21,20},{43,20},{56,21},
            {59,22},{61,36},{61,40},
            {60,45},{4,45},{3,40},
            {3,36},{5,22},{8,21}};
         OZ_CONTOUR(controller,false,false);
         OZ_BOX(32,21,5,3,2,true);
         ozone_system_buttons(p,16,32,5);
         OZ_DISC(43,33,3,true);
         OZ_DISC(53,31,3,true);
         break;
      }
      case MENU_PLATFORM_NUON:
      {
         static const ozone_point_t wings[] = {
            {4,46},{5,25},{19,15},{32,15},
            {45,15},{59,25},{60,46},
            {60,53},{54,41},{44,37},
            {36,41},{28,41},{20,37},
            {10,41},{4,53},{4,46}};
         OZ_CONTOUR(wings,false,false);
         ozone_system_stick(p,21,27,6);
         ozone_system_buttons(p,44,26,5);
         OZ_DISC(33,28,2.5,true);
         OZ_DISC(37,33,2,true);
         break;
      }
      case MENU_PLATFORM_VIDEO:
      {
         static const ozone_point_t play[] = {{26,22},{43,32},{26,42}};
         OZ_BOX(32,32,28,21,4,false);
         for (i = 0; i < 7; i++)
         {
            OZ_BOX(11+i*7,16,2,2,0.6,true);
            OZ_BOX(11+i*7,48,2,2,0.6,true);
         }
         OZ_POLY(play,true);
         break;
      }
      case MENU_PLATFORM_IMAGE:
      {
         static const ozone_point_t peaks[] = {
            {9,44},{22,30},{29,37},{42,22},{55,37},{55,48},{9,48}};
         OZ_BOX(32,32,28,21,5,false);
         OZ_DISC(18,23,5,true);
         OZ_POLY(peaks,true);
         break;
      }
      case MENU_PLATFORM_AUDIO:
         OZ_DISC(32,32,27,false);
         OZ_DISC(32,32,10,true);
         OZ_DISC(32,32,7,false);
         OZ_DISC(32,32,3,true);
         {
            static const ozone_point_t glint[] = {
               {9,28},{17,15},{23,22},{19,30}};
            static const ozone_point_t reflection[] = {
               {55,36},{47,49},{41,42},{45,34}};
            OZ_POLY(glint,true);
            OZ_POLY(reflection,true);
         }
         break;
      case MENU_PLATFORM_CAMERA:
      {
         static const ozone_point_t lens[] = {{45,26},{60,17},{60,47},{45,38}};
         OZ_BOX(24,32,20,16,5,false);
         OZ_POLY(lens,false);
         OZ_BOX(17,23,7,2,2,true);
         OZ_DISC(36,23,2,true);
         break;
      }
      case MENU_PLATFORM_X68K:
      case MENU_PLATFORM_FMT:
         for (i = 0; i < 2; i++)
         {
            double x = 20 + i*24;
            OZ_BOX(x,32,11,27,2,false);
            if (i || icon == MENU_PLATFORM_FMT)
            {
               for (j = 0; j < 2; j++)
               {
                  OZ_BOX(x,14+j*9,8,1.3,1,true);
                  OZ_BOX(x+5,18+j*9,2,1,.5,true);
               }
               OZ_DISC(x,48,4,true);
            }
            else
            {
               OZ_BOX(x,16,6,2,1,true);
               for (j = 0; j < 7; j++)
                  OZ_BOX(x,31+j*3,8,.7,.5,true);
            }
         }
         if (icon == MENU_PLATFORM_FMT)
         {
            OZ_BOX(20,39,11,17,0,false);
            OZ_DISC(20,40,9,true);
            OZ_DISC(20,40,6,false);
            OZ_DISC(20,40,2,true);
         }
         break;
      case MENU_PLATFORM_PCW:
      case MENU_PLATFORM_MAC:
      {
         bool mac = icon == MENU_PLATFORM_MAC;
         OZ_BOX(32,27,mac ? 19 : 26,23,3,false);
         OZ_BOX(mac ? 32 : 27,22,15,13,2,true);
         OZ_BOX(39,42,7,1.2,1,true);
         OZ_DISC(19,42,1.6,true);
         if (!mac)
            for (i = 0; i < 2; i++)
               OZ_BOX(50,17+i*13,1.6,5,.7,true);
         OZ_BOX(32,56,25,4,1,false);
         for (i = 0; i < 10; i++)
            OZ_BOX(11+i*4.6,55,1.6,1.3,.4,true);
         break;
      }
      case MENU_PLATFORM_TI83:
      case MENU_PLATFORM_PALM:
      case MENU_PLATFORM_JAVA:
      {
         bool palm = icon == MENU_PLATFORM_PALM;
         bool phone = icon == MENU_PLATFORM_JAVA;
         double w = palm ? 20 : 15;
         OZ_BOX(32,32,w,28,phone ? 9 : 5,false);
         OZ_BOX(32,palm ? 27 : 21,w-4,palm ? 17 : 10,2,true);
         OZ_BOX(32,8,5,1,1,true);
         if (palm)
         {
            OZ_BOX(32,38,16,1,0,false);
            OZ_DISC(32,52,4,true);
            for (i = 0; i < 4; i++)
               OZ_DISC(17+i*7+(i>1 ? 9 : 0),52,2.2,true);
         }
         else if (phone)
         {
            OZ_DISC(32,37,4,true);
            OZ_DISC(32,37,2,false);
            OZ_BOX(23,37,3,1.3,1,true);
            OZ_BOX(41,37,3,1.3,1,true);
            for (i = 0; i < 12; i++)
               OZ_BOX(24+i%3*8,44+i/3*4,2.9,1.25,1,true);
         }
         else
         {
            ozone_system_dpad(p,40,37,4);
            for (i = 0; i < 6; i++)
               OZ_BOX(21+i%3*5,35+i/3*4,1.8,1.3,.6,true);
            for (i = 0; i < 20; i++)
               OZ_BOX(21+i%5*5.5,43+i/5*4,2,1.35,.6,true);
         }
         break;
      }
      case MENU_PLATFORM_TAMA:
      {
         static const ozone_point_t egg[] = {
            {32,4},{47,4},{56,28},{56,40},
            {56,54},{46,60},{32,60},
            {18,60},{8,54},{8,40},
            {8,28},{17,4},{32,4}};
         OZ_CONTOUR(egg,false,false);
         OZ_DISC(32,10,2,true);
         OZ_BOX(32,31,14,12,2,true);
         for (i = 0; i < 3; i++)
            OZ_DISC(22+i*10,i == 1 ? 52 : 49,2.5,true);
         break;
      }
      case MENU_PLATFORM_CHIP8:
         for (i = 0; i < 5; i++)
         {
            OZ_BOX(12+i*10,32,2,28,1,false);
            OZ_BOX(32,12+i*10,28,2,1,false);
         }
         OZ_BOX(32,32,22,22,4,false);
         OZ_DISC(32,25,9,true);
         OZ_DISC(32,39,9,true);
         OZ_DISC(32,25,4,false);
         OZ_DISC(32,39,4,false);
         OZ_DISC(16,16,2,true);
         break;
      case MENU_PLATFORM_F_KEYS:
      case MENU_PLATFORM_F_ENTERPRISE:
      case MENU_PLATFORM_F_SAM:
      case MENU_PLATFORM_X1:
      case MENU_PLATFORM_MOTO:
      case MENU_PLATFORM_BBC:
      case MENU_PLATFORM_ZX81:
      case MENU_PLATFORM_X16:
      case MENU_PLATFORM_CPC:
      case MENU_PLATFORM_A800:
      case MENU_PLATFORM_ST:
      case MENU_PLATFORM_C64:
      case MENU_PLATFORM_VIC20:
      case MENU_PLATFORM_MSX:
      case MENU_PLATFORM_MSX2:
      case MENU_PLATFORM_ZX:
      {
         bool commodore = icon == MENU_PLATFORM_C64 || icon == MENU_PLATFORM_VIC20;
         double edge = icon == MENU_PLATFORM_ST || icon == MENU_PLATFORM_CPC
               || icon == MENU_PLATFORM_X16 || icon == MENU_PLATFORM_F_ENTERPRISE
               || icon == MENU_PLATFORM_X1
               || icon == MENU_PLATFORM_MOTO ? 45 : 57;
         double step = (edge - 7) / 11;
         OZ_BOX(32,32,28,commodore ? 17 : 19,commodore ? 5 : 2,false);
         OZ_BOX(32,22,28,.8,0,true);
         OZ_BOX(13,18.5,5,.9,.6,true);
         if (icon == MENU_PLATFORM_A800 || icon == MENU_PLATFORM_ST || icon == MENU_PLATFORM_MSX2)
            for (i = 0; i < 10; i++)
               OZ_BOX(31+i*2.6,18.5,.65,2,.4,true);
         if (icon == MENU_PLATFORM_MOTO)
            OZ_BOX(32,19,10,1,1,true);
         if (icon == MENU_PLATFORM_F_SAM || icon == MENU_PLATFORM_MOTO)
            for (i = 0; i < 5; i++)
               OZ_BOX(39+i*3,18,1,2.4,.4,true);
         if (icon == MENU_PLATFORM_X1)
            OZ_BOX(47,18,8,1,1,true);
         if (icon == MENU_PLATFORM_BBC)
            for (i = 0; i < 10; i++)
               OZ_BOX(23+i*3.6,18.5,1.3,1.6,.4,true);
         if (icon == MENU_PLATFORM_ZX81)
            OZ_BOX(46,18,11,1.8,.7,true);
         if (icon == MENU_PLATFORM_X16)
            OZ_BOX(51,18,6,2,1,true);
         if (icon == MENU_PLATFORM_VIC20)
            OZ_BOX(32,18,6,1,1,true);
         if (icon == MENU_PLATFORM_VIC20 || icon == MENU_PLATFORM_ZX)
            for (i = 0; i < 4; i++)
            {
               double x = 43+i*3;
               static const ozone_point_t slash[] = {{0,21},{3,15},{4.6,15},{1.6,21}};
               ozone_system_offset(p,slash,ARRAY_SIZE(slash),x,true);
            }
         for (j = 0; j < 4; j++)
            for (i = 0; i < 11; i++)
               OZ_BOX(7+step*(i+.45)+(j%2)*.7,26+j*4.5,step*.38,1.7,.55,true);
         OZ_BOX(7+(edge-7)*.5,44,(edge-7)*.28,1.45,.6,true);
         if (icon == MENU_PLATFORM_F_ENTERPRISE)
         {
            OZ_DISC(51,36,5,true);
            OZ_DISC(51,36,2,false);
            OZ_BOX(51,43,3,1,.6,true);
         }
         else if (edge < 57)
            for (i = 0; i < 12; i++)
               OZ_BOX(48+(i%3)*4,27+(i/3)*5,1.45,1.95,.5,true);
         if (icon == MENU_PLATFORM_MSX || icon == MENU_PLATFORM_MSX2)
            ozone_system_dpad(p,52,44,3);
         break;
      }
      case MENU_PLATFORM_GB:
      case MENU_PLATFORM_GBC:
      case MENU_PLATFORM_MINI:
      case MENU_PLATFORM_SUPERVISION:
      {
         bool wide = icon == MENU_PLATFORM_SUPERVISION;
         OZ_BOX(32,36,15,24,icon == MENU_PLATFORM_GB ? 4 : 9,false);
         OZ_BOX(32,20,wide ? 18 : 15,16,3,false);
         OZ_BOX(32,20,wide ? 13 : 11,11,1.5,true);
         ozone_system_dpad(p,24,43,4.4);
         OZ_DISC(36.5,44,2.1,true);
         OZ_DISC(42,41,2.1,true);
         OZ_BOX(29,51,2,.85,.85,true);
         OZ_BOX(35,51,2,.85,.85,true);
         if (icon == MENU_PLATFORM_GBC)
            OZ_BOX(32,34,4,1,1,true);
         if (icon == MENU_PLATFORM_MINI)
            OZ_DISC(32,34,2,true);
         else
            for (i = 0; i < 4; i++)
               OZ_BOX(36+i*2,56-i*.65,.55,1.35,.5,true);
         break;
      }
      case MENU_PLATFORM_DS:
      case MENU_PLATFORM_DSI:
         for (i = 0; i < 2; i++)
         {
            double y = 18.5+27*i;
            OZ_BOX(32,y,23,12.8,2.6,false);
            OZ_BOX(32,y,13.4,10,1,true);
         }
         if (icon == MENU_PLATFORM_DSI)
            OZ_DISC(32,7.1,1,true);
         for (i = 0; i < 3; i++)
         {
            OZ_BOX(14,16+i*2.5,1.6,.6,.5,true);
            OZ_BOX(50,16+i*2.5,1.6,.6,.5,true);
         }
         ozone_system_dpad(p,14,44,3.8);
         ozone_system_buttons(p,50,44,3);
         break;
      case MENU_PLATFORM_PSP:
      case MENU_PLATFORM_PSP_PSN:
      case MENU_PLATFORM_GG:
      case MENU_PLATFORM_GBA:
      case MENU_PLATFORM_NGP:
      case MENU_PLATFORM_NGPC:
      case MENU_PLATFORM_WS:
      case MENU_PLATFORM_WSC:
      case MENU_PLATFORM_LYNX:
      case MENU_PLATFORM_WIIU:
      {
         bool psp = icon == MENU_PLATFORM_PSP || icon == MENU_PLATFORM_PSP_PSN;
         bool swan = icon == MENU_PLATFORM_WS || icon == MENU_PLATFORM_WSC;
         bool pocket = icon == MENU_PLATFORM_NGP || icon == MENU_PLATFORM_NGPC;
         double h = psp ? 14 : icon == MENU_PLATFORM_WIIU ? 20 : 17;
         double w = psp || icon == MENU_PLATFORM_WIIU ? 17 : pocket ? 12 : 14;
         if (icon == MENU_PLATFORM_GBA)
         {
            static const ozone_point_t gba[] = {
               {32,13},{50,13},{62,15},{62,30},{62,46},{57,47},{47,48},
               {40,49},{38,51},{32,51},{26,51},{24,49},{17,48},
               {7,47},{2,46},{2,30},{2,15},{14,13},{32,13}};
            OZ_CONTOUR(gba,false,false);
         }
         else
            ozone_icon_box(p,32,32,30,h,psp ? 10 : 6,psp ? h : 7,false);
         OZ_BOX(32,31,w,psp ? 10 : 11.6,1.25,true);
         if (pocket || icon == MENU_PLATFORM_WIIU || psp)
            ozone_system_stick(p,10,psp ? 39 : icon == MENU_PLATFORM_WIIU ? 23 : 32,psp ? 2 : 4);
         if (swan)
         {
            ozone_system_buttons(p,10,25,3.4);
            ozone_system_buttons(p,10,36,3.4);
         }
         else if (!pocket)
            ozone_system_dpad(p,psp ? 8.5 : 10,psp ? 30 : icon == MENU_PLATFORM_WIIU ? 37 : 32,psp ? 3.6 : 4.5);
         if (psp || icon == MENU_PLATFORM_WIIU)
            ozone_system_buttons(p,55,psp ? 30 : 37,3.6);
         else
         {
            OZ_DISC(51,34,2.1,true);
            OZ_DISC(56,30,2.1,true);
         }
         if (icon == MENU_PLATFORM_WIIU)
            ozone_system_stick(p,54,23,4);
         if (icon == MENU_PLATFORM_PSP_PSN)
         {
            static const ozone_point_t tri[] = {{28,23},{24,30},{32,30}};
            OZ_POLY(tri,false);
            OZ_DISC(37,27,3.35,false);
            OZ_BOX(28,35,3.1,3.1,.5,false);
            ozone_icon_stroke(p,35,33,39,37,1.2);
            ozone_icon_stroke(p,35,37,39,33,1.2);
         }
         if (icon == MENU_PLATFORM_WSC || icon == MENU_PLATFORM_NGPC)
            for (i = 0; i < 3; i++)
               OZ_DISC(49+i*3,21,1,true);
         if (icon == MENU_PLATFORM_LYNX)
            OZ_BOX(10,21,4,1,1,true);
         if (icon == MENU_PLATFORM_GG || icon == MENU_PLATFORM_LYNX)
            for (i = 0; i < 5; i++)
               OZ_BOX(50+i*1.9,42,.55,2,.5,true);
         OZ_BOX(32,psp ? 44 : 46,3,.75,.75,true);
         break;
      }
      case MENU_PLATFORM_FAMICOM:
      case MENU_PLATFORM_FDS:
      {
         static const ozone_point_t panel[] = {
            {6,22},{25,22},{25,30},{58,30},{58,42},{6,42}};
         OZ_BOX(32,32,29,13,2.5,false);
         OZ_POLY(panel,true);
         OZ_BOX(14,34,5.5,1.8,.5,false);
         OZ_BOX(14,34,1.8,5.5,.5,false);
         OZ_BOX(31,36,7.5,3,3,false);
         OZ_BOX(28,36,1.9,.9,.8,true);
         OZ_BOX(34,36,1.9,.9,.8,true);
         for (i = 0; i < 2; i++)
         {
            OZ_DISC(44+i*9,36,3.8,false);
            OZ_DISC(44+i*9,36,2.5,true);
         }
         if (icon == MENU_PLATFORM_FDS)
         {
            OZ_BOX(41,24.5,12,1,.8,true);
            OZ_DISC(56,24.5,1.1,true);
         }
         break;
      }
      case MENU_PLATFORM_SATELLAVIEW:
      case MENU_PLATFORM_SUFAMI:
      {
         static const ozone_point_t shell[] = {
            {18,17},{24,17},{40,17},{46,17},{55,17},{62,24},{62,33},
            {62,45},{50,53},{39,46},{35,43},{29,43},{25,46},
            {14,53},{2,45},{2,33},{2,24},{9,17},{18,17}};
         static const ozone_point_t select[] = {
            {24,35},{28,32},{29.2,33.6},{25.2,36.6}};
         OZ_CONTOUR(shell,false,false);
         ozone_system_dpad(p,14,33,5.5);
         ozone_system_buttons(p,49,33,6);
         OZ_POLY(select,true);
         ozone_system_offset(p,select,ARRAY_SIZE(select),6,true);
         if (icon == MENU_PLATFORM_SUFAMI)
         {
            for (i = 0; i < 2; i++)
               OZ_BOX(26+i*12,21,5,1.4,.6,true);
         }
         else
         {
            OZ_DISC(32,20,7,true);
            OZ_DISC(32,20,5.5,false);
            OZ_DISC(32,20,3.8,true);
            OZ_DISC(32,20,2.3,false);
         }
         break;
      }
      case MENU_PLATFORM_MEGACD:
      {
         static const ozone_point_t shell[] = {
            {32,12},{51,12},{62,21},{62,33},{62,44},{55,52},{49,52},
            {41,52},{47,41},{32,41},{17,41},{23,52},{15,52},
            {9,52},{2,44},{2,33},{2,21},{13,12},{32,12}};
         static const ozone_point_t start[] = {
            {40,24},{45,21.5},{46,23.5},{41,26}};
         OZ_CONTOUR(shell,false,false);
         ozone_system_dpad(p,16,33,5.4);
         OZ_POLY(start,true);
         for (i = 0; i < 3; i++)
            OZ_DISC(41+6.6*i,35-i*2.9,3,true);
         ozone_system_stick(p,31,24,5.5);
         OZ_DISC(31,24,1.25,true);
         break;
      }
      case MENU_PLATFORM_NAOMI:
         OZ_BOX(32,32,27,22,2,false);
         OZ_BOX(28,23,21,11,2,true);
         OZ_BOX(28,23,19.5,9.5,1,false);
         OZ_BOX(28,23,14,3,.6,true);
         for (i = 0; i < 2; i++)
            for (j = 0; j < 7; j++)
               OZ_DISC(12+5.25*j,16.5+13*i,1,true);
         OZ_BOX(53,26,1,16,0,true);
         OZ_BOX(13,40,6,1.5,.5,true);
         for (i = 0; i < 3; i++)
            OZ_BOX(17,45+3*i,10,.75,.5,true);
         break;
      case MENU_PLATFORM_NEOGEO:
         OZ_BOX(32,32,29,17,1.6,false);
         OZ_DISC(19,30,7.5,true);
         OZ_DISC(19,30,3.5,false);
         for (i = 0; i < 4; i++)
            OZ_DISC(36+i*4.3,36-i*4,2.25,true);
         OZ_BOX(30,18,2,.75,.75,true);
         OZ_BOX(37,18,2,.75,.75,true);
         break;
      case MENU_PLATFORM_PCECD:
         OZ_BOX(32,34,29,12,3,false);
         OZ_BOX(32,22,12,3,2,false);
         OZ_BOX(32,34,26.5,9.5,1.5,true);
         OZ_DISC(32,25,10,false);
         OZ_DISC(32,25,2,true);
         OZ_DISC(13,36,7,false);
         ozone_system_dpad(p,13,36,4.6);
         for (i = 0; i < 2; i++)
         {
            OZ_BOX(28+7*i,39,2.2,.9,.9,false);
            OZ_DISC(45+i*8,38,3.6,false);
            OZ_DISC(45+i*8,38,2.2,true);
         }
         break;
      case MENU_PLATFORM_PCFX:
      {
         static const ozone_point_t shell[] = {
            {32,16},{57,16},{62,22},{62,38},{62,48},{52,49},{42,45},
            {37,43},{27,43},{22,45},{12,49},{2,48},{2,38},
            {2,22},{7,16},{32,16}};
         OZ_CONTOUR(shell,false,false);
         ozone_system_dpad(p,14,33,5.8);
         for (i = 0; i < 3; i++)
            for (j = 0; j < 2; j++)
               OZ_DISC(43+i*6+j*1.6,31+j*6-i*2,2.25,true);
         OZ_BOX(32,32,2.6,.8,.7,true);
         OZ_BOX(32,35,2.6,.8,.7,true);
         for (i = 0; i < 2; i++)
            OZ_BOX(28+8*i,40,2,.9,.8,true);
         break;
      }
      case MENU_PLATFORM_JAGCD:
         OZ_BOX(32,32,26,21,12,false);
         OZ_BOX(32,51,21,3,2,false);
         ozone_system_dpad(p,17,23,4);
         for (i = 0; i < 3; i++)
         {
            OZ_DISC(40+i*5.5,23-i*2.5,2,true);
            OZ_DISC(41+i*5.5,29-i*2.5,2,true);
            for (j = 0; j < 4; j++)
               OZ_BOX(25+i*7,34+j*4.5,2.3,1,.65,true);
         }
         OZ_BOX(31,25,3,1,1,true);
         break;
      case MENU_PLATFORM_CD32:
      {
         static const ozone_point_t pad[] = {
            {21,19},{24,19},{21,24},{20,27},{25,29},{39,29},{44,27},
            {43,24},{40,19},{43,19},{55,17},{60,19},{62,37},
            {64,47},{0,47},{2,37},{4,19},{9,17},{21,19}};
         OZ_CONTOUR(pad,false,false);
         OZ_DISC(12,30,5,true);
         for (i = 0; i < 2; i++)
            for (j = 0; j < 2; j++)
               OZ_DISC(49+5.5*i+j,28+6*j-i*2,2.3,true);
         OZ_BOX(37,37,4,1,1,true);
         break;
      }
      case MENU_PLATFORM_DOS:
      case MENU_PLATFORM_IBMPC:
         OZ_BOX(32,27,24,20,4,false);
         OZ_BOX(32,26,20,16,2,true);
         if (icon == MENU_PLATFORM_DOS)
         {
            ozone_icon_stroke(p,20,20,28,26,1.7);
            ozone_icon_stroke(p,28,26,20,32,1.7);
            ozone_icon_stroke(p,33,32,43,32,1.5);
         }
         else
         {
            OZ_BOX(32,26,17,13,1.5,false);
            OZ_BOX(32,26,15.5,11.5,1,true);
            for (i = 0; i < 3; i++)
               OZ_BOX(22+i*5,44.5,1.5,.75,.6,true);
         }
         OZ_DISC(50,44.5,1.25,true);
         OZ_BOX(32,49,9,3,1,false);
         OZ_BOX(32,54,20,2.5,1.5,false);
         break;
      case MENU_PLATFORM_AMIGA:
      case MENU_PLATFORM_APPLE2:
      case MENU_PLATFORM_C128:
      case MENU_PLATFORM_CBM:
      case MENU_PLATFORM_PLUS4:
      case MENU_PLATFORM_PC88:
      case MENU_PLATFORM_PC98:
      {
         bool keypad = icon == MENU_PLATFORM_AMIGA || icon == MENU_PLATFORM_C128
                    || icon == MENU_PLATFORM_CBM || icon == MENU_PLATFORM_PC88;
         double step = keypad ? 3.5 : 4.65;
         double top = icon == MENU_PLATFORM_CBM ? 10 : icon == MENU_PLATFORM_C128 ? 12 : 16;
         double bottom = icon == MENU_PLATFORM_CBM ? 54 : icon == MENU_PLATFORM_C128 ? 52 : 48;
         double start = bottom - 20;
         OZ_BOX(32,32,29,(bottom-top)*.5,2.4,false);
         if (icon == MENU_PLATFORM_CBM)
         {
            for (i = 0; i < 20; i++)
               OZ_BOX(9+i*2.4,17,.6,4,.5,true);
            OZ_BOX(32,24,29,.8,0,true);
         }
         else if (icon == MENU_PLATFORM_AMIGA || icon == MENU_PLATFORM_C128)
         {
            for (i = 0; i < 3; i++)
               OZ_BOX(32,top+2.6+i*2.3,25,.6,.4,true);
            if (icon == MENU_PLATFORM_C128)
               OZ_BOX(53,24,5,1.1,.5,true);
         }
         else if (icon == MENU_PLATFORM_PLUS4)
         {
            OZ_BOX(32,22,25,2.5,1,true);
            OZ_BOX(19,22,10,.75,.5,false);
         }
         else if (icon == MENU_PLATFORM_PC88 || icon == MENU_PLATFORM_PC98)
         {
            for (i = 0; i < 10; i++)
               OZ_BOX(8+i*4.6,21,1.85,1.4,.4,true);
            OZ_DISC(56,21,1,true);
         }
         else
            OZ_BOX(13,21,6,.85,.5,true);
         for (j = 0; j < 4; j++)
            for (i = 0; i < 11; i++)
               OZ_BOX(8+step*i+(j%2)*.9,start+j*4.2,step*.38,1.6,.4,true);
         OZ_BOX(8+step*5,start+16.8,step*3,1.4,.55,true);
         if (keypad)
            for (i = 0; i < 15; i++)
               OZ_BOX(48+i%3*4.1,start+i/3*4.2,1.5,1.6,.4,true);
         break;
      }
      case MENU_PLATFORM_PET:
      {
         static const ozone_point_t casework[] = {
            {17,5},{47,5},{52,30},{12,30}};
         static const ozone_point_t base[] = {
            {8,33},{56,33},{62,58},{2,58}};
         OZ_POLY(casework,false);
         OZ_BOX(32,17,12,8.5,2.5,true);
         OZ_BOX(32,31,16,3,0,false);
         OZ_POLY(base,false);
         OZ_BOX(32,39,22,3,1,true);
         OZ_BOX(32,44,27,.8,0,true);
         for (i = 0; i < 3; i++)
            for (j = 0; j < 10; j++)
               OZ_BOX(10+j*3.8,47+i*3.6,1.45,1.3,.35,true);
         OZ_BOX(51,51,4,4.6,.8,true);
         break;
      }
      case MENU_PLATFORM_CV:
         OZ_BOX(32,32,28,22,2,false);
         OZ_BOX(32,28,6,16,1,true);
         OZ_BOX(32,17,4.5,2.5,.4,false);
         for (i = 0; i < 2; i++)
         {
            double x = 15+34*i;
            OZ_DISC(x,20,5.6,true);
            OZ_DISC(x,36,5.6,true);
            OZ_BOX(x,48,8,2.5,.6,true);
            OZ_DISC(x,48,1,false);
         }
         OZ_DISC(32,31,1.3,false);
         OZ_DISC(32,39,1.3,false);
         OZ_DISC(28.7,35,1.3,false);
         OZ_DISC(35.3,35,1.3,false);
         break;
      case MENU_PLATFORM_SCV:
         OZ_BOX(32,32,20,27,3,false);
         OZ_BOX(32,13,12,8,.6,true);
         for (i = 0; i < 4; i++)
         {
            OZ_BOX(16,10+i*3,3.8,.7,.25,true);
            OZ_BOX(48,10+i*3,3.8,.7,.25,true);
         }
         OZ_BOX(32,24,20,.8,0,true);
         ozone_system_stick(p,32,40,11);
         OZ_DISC(32,40,4,true);
         break;
      case MENU_PLATFORM_POCKETSTATION:
         ozone_icon_box(p,32,32,18,28,18,16,false);
         OZ_BOX(32,21,13,10,3,true);
         OZ_BOX(32,8,4,1.1,.8,true);
         OZ_BOX(32,34,18,.75,0,true);
         ozone_system_buttons(p,26,43,5.3);
         OZ_DISC(43,43,3,true);
         OZ_BOX(32,55,5,.9,.8,true);
         break;
      case MENU_PLATFORM_ARDUBOY:
         OZ_BOX(32,32,17,27,2,false);
         OZ_BOX(32,17,11,7.5,.7,true);
         OZ_BOX(32,26,6,.75,.4,true);
         ozone_system_dpad(p,24,38,5.3);
         OZ_DISC(37,40,2.5,true);
         OZ_DISC(43,37,2.5,true);
         for (i = 0; i < 4; i++)
            OZ_DISC(18+28*(i%2),8+48*(i/2),1.25,true);
         break;
      case MENU_PLATFORM_J2ME:
         OZ_BOX(32,32,14,28,4,false);
         OZ_BOX(32,8,4,1,1,true);
         OZ_BOX(32,21,10,9,.8,true);
         OZ_BOX(32,36,10,3,1,true);
         OZ_DISC(32,36,4.5,false);
         OZ_DISC(32,36,3,true);
         for (i = 0; i < 12; i++)
            OZ_BOX(25+7*(i%3),43+4.3*(i/3),2.7,1.45,.8,true);
         break;
      case MENU_PLATFORM_PICO8:
         OZ_BOX(22,31,15,10,5,false);
         OZ_BOX(22,47,18,11,5,false);
         OZ_BOX(22,30,7,3.5,1,true);
         OZ_BOX(22,47,8,4,1,true);
         OZ_BOX(48,17,6,11,1,false);
         OZ_BOX(48,17,11,6,1,false);
         OZ_BOX(48,17,5,5,.6,true);
         break;
      case MENU_PLATFORM_CDI:
      case MENU_PLATFORM_ACAN:
      {
         static const ozone_point_t pad[] = {
            {32,17},{54,17},{62,23},{62,36},{62,45},{58,49},{53,49},
            {46,49},{45,42},{32,42},{19,42},{18,49},{11,49},
            {6,49},{2,45},{2,36},{2,23},{10,17},{32,17}};
         OZ_CONTOUR(pad,false,false);
         if (icon == MENU_PLATFORM_ACAN)
         {
            ozone_system_stick(p,14,32,7);
            ozone_system_dpad(p,14,32,5);
            ozone_system_buttons(p,49,32,5.5);
            OZ_BOX(29,36,2,.8,.8,true);
            OZ_BOX(35,36,2,.8,.8,true);
         }
         else
         {
            ozone_system_dpad(p,15,31,5.5);
            for (i = 0; i < 3; i++)
               OZ_DISC(42+i*5,35-i*4,2.5,true);
         }
         break;
      }
      case MENU_PLATFORM_CDTV:
         OZ_BOX(32,32,29,10,2,false);
         OZ_BOX(32,23,7,1.3,.5,true);
         ozone_system_dpad(p,10,33,3.6);
         for (i = 0; i < 9; i++)
            for (j = 0; j < 3; j++)
               OZ_BOX(17+3.4*i,30+j*3.6,1.05,.95,.25,true);
         OZ_DISC(51,36,2.2,true);
         OZ_DISC(57,36,2.2,true);
         break;
      case MENU_PLATFORM_ONE:
      case MENU_PLATFORM_SERIES:
      case MENU_PLATFORM_PS3:
      case MENU_PLATFORM_PS4:
      case MENU_PLATFORM_PS5:
      {
         bool xbox = icon == MENU_PLATFORM_ONE || icon == MENU_PLATFORM_SERIES;
         static const ozone_point_t compact[] = {
            {32,18},{44,18},{55,13},{58,26},{60,35},{66,53},{56,53},
            {50,53},{49,39},{40,39},{35,39},{29,39},{24,39},
            {15,39},{14,53},{8,53},{-2,53},{4,35},{6,26},
            {9,13},{20,18},{32,18}};
         static const ozone_point_t flared[] = {
            {32,15},{48,15},{53,12},{58,26},{62,37},{65,53},{58,53},
            {53,53},{48,41},{42,41},{36,41},{28,41},{22,41},
            {16,41},{11,53},{6,53},{-1,53},{2,37},{6,26},
            {11,12},{16,15},{32,15}};
         if (icon == MENU_PLATFORM_PS3)
         {
            OZ_BOX(15,17,5,4,2,false);
            OZ_BOX(49,17,5,4,2,false);
            OZ_CONTOUR(compact,false,false);
         }
         else
            OZ_CONTOUR(flared,false,false);
         ozone_system_buttons(p,49,27,5);
         if (xbox)
         {
            ozone_system_stick(p,15,26,5);
            if (icon == MENU_PLATFORM_SERIES)
            {
               OZ_DISC(24,34.8,5,true);
               OZ_BOX(24,34.8,3.5,1.1,.5,false);
               OZ_BOX(24,34.8,1.1,3.5,.5,false);
               OZ_BOX(32,32,1,1.6,.9,true);
            }
            else
               ozone_system_dpad(p,24,35,3.9);
            OZ_DISC(32,20,2.7,true);
            OZ_DISC(28,27,1.4,true);
            OZ_DISC(36,27,1.4,true);
         }
         else
         {
            ozone_system_dpad(p,15,27,5);
            OZ_DISC(24,37,6,false);
            ozone_system_stick(p,24,37,4.3);
            OZ_DISC(32,31,1.7,true);
            if (icon == MENU_PLATFORM_PS3)
            {
               OZ_BOX(27,26,2,1,.4,true);
               OZ_BOX(37,26,2,1,.4,true);
            }
            else if (icon == MENU_PLATFORM_PS4)
               OZ_BOX(32,22,9,4.7,1.6,true);
            else
            {
               static const ozone_point_t touch[] = {
                  {21,17},{43,17},{40,26},{24,26}};
               OZ_POLY(touch,true);
               for (i = 0; i < 2; i++)
               {
                  static const ozone_point_t seam[] = {
                     {4,49},{8,41},{16,34},{18,34},{10,44},{6,49}};
                  ozone_point_t side[ARRAY_SIZE(seam)];
                  for (j = 0; j < ARRAY_SIZE(seam); j++)
                  {
                     side[j] = seam[j];
                     if (i)
                        side[j].x = 64 - side[j].x;
                  }
                  OZ_POLY(side,true);
               }
            }
         }
         OZ_DISC(40,37,6,false);
         ozone_system_stick(p,40,37,4.3);
         break;
      }
      case MENU_PLATFORM_SWITCH:
         OZ_BOX(32,32,29,14,7,false);
         OZ_BOX(32,32,16.9,11.8,.7,true);
         for (i = 0; i < 2; i++)
         {
            double x = 8.5+47*i;
            OZ_BOX(13+i*38,32,.7,14,0,true);
            ozone_system_stick(p,x,26+i*12,3.8);
            ozone_system_buttons(p,x,38-i*12,3.2);
         }
         break;
      case MENU_PLATFORM_VITA:
      case MENU_PLATFORM_GP2X:
      case MENU_PLATFORM_WATCH:
      {
         bool watch = icon == MENU_PLATFORM_WATCH;
         bool vita = icon == MENU_PLATFORM_VITA;
         ozone_icon_box(p,32,32,30,16,vita ? 13 : 4,vita ? 16 : 4,false);
         if (!watch)
            OZ_BOX(32,32,16,11,1,true);
         if (watch)
         {
            OZ_BOX(32,32,18,13,1.5,true);
            OZ_BOX(32,32,17,12,1,false);
            OZ_BOX(32,32,15,10,1,true);
            ozone_system_dpad(p,8,35,4);
            OZ_DISC(56,35,3.3,true);
            for (i = 0; i < 3; i++)
               OZ_DISC(54,21+i*3.5,1.2,true);
         }
         else if (vita)
         {
            ozone_system_dpad(p,9,28,4);
            ozone_system_buttons(p,55,28,3.5);
            ozone_system_stick(p,11,38,3.5);
            ozone_system_stick(p,53,38,3.5);
            OZ_DISC(50,22,1.2,true);
         }
         else
         {
            ozone_system_stick(p,9,30,4.8);
            ozone_system_buttons(p,55,30,4);
            for (i = 0; i < 4; i++)
            {
               OZ_BOX(6+i*2,41,.55,2.5,.5,true);
               OZ_BOX(52+i*2,41,.55,2.5,.5,true);
            }
         }
         break;
      }
      case MENU_PLATFORM_N3DS:
      case MENU_PLATFORM_NEW3DS:
         OZ_BOX(32,18,24,13.2,3,false);
         OZ_BOX(32,46,24,13.2,3,false);
         OZ_BOX(32,18.5,18,10,1,true);
         OZ_BOX(32,45,13,10,1,true);
         OZ_DISC(32,6.7,.95,true);
         ozone_system_stick(p,13.5,40,3.7);
         ozone_system_dpad(p,14,51,3.6);
         ozone_system_buttons(p,50.5,45,3.6);
         if (icon == MENU_PLATFORM_NEW3DS)
            OZ_DISC(48,37,1.9,true);
         OZ_BOX(32,57,3,.8,.8,true);
         for (i = 0; i < 3; i++)
         {
            OZ_DISC(11,15+i*3,.9,true);
            OZ_DISC(53,15+i*3,.9,true);
         }
         break;
      case MENU_PLATFORM_VMU:
         OZ_BOX(32,36,17,24,8,false);
         OZ_BOX(32,10,17,6,2,false);
         OZ_BOX(32,16,17,.75,0,true);
         OZ_BOX(32,28,13,9,1,true);
         ozone_system_dpad(p,24,46,4.8);
         OZ_DISC(37,48,2.5,true);
         OZ_DISC(43,44,2.5,true);
         OZ_BOX(28,55,2,.8,.8,true);
         OZ_BOX(36,55,2,.8,.8,true);
         break;
      case MENU_PLATFORM_DC:
      {
         static const ozone_point_t shell[] = {
            {5.5,13},
            {0,17},{2,43},{9,57},{10,59},{12,63},{13,60.5},
            {14,57},{15,54},{15.5,53},{22,50},{41,50},{47.5,53},
            {48,54},{49,58},{49.5,60.5},{51,64},{56,52},{58,43},
            {61,30},{61,17},{57,13},{46,9},{16,9},{5.5,13}};
         static const ozone_point_t seam[] = {
            {20.1,42.1},{17,45.4},{15.2,49.5},{14.7,54},
            {15,54},{15.2,54},{15.4,54},{16,48.8},{18,45.6},{20.8,42.4},
            {20.5,42.5},{20.4,42.5},{20.1,42.1}};
         static const ozone_point_t cap[] = {
            {21.05,4.1},{27,.8},{35,.9},{41.95,4.55},
            {41.95,9},{41.95,13},{41.95,16},{35,16},{27,16},{21.05,16},
            {21.05,13},{21.05,9},{21.05,4.2}};
         static const ozone_point_t window[] = {
            {24,15},{24,12.5},{39,12.5},{39,15},
            {39,19},{39,23},{39,27},{39,30},{24,30},{24,27},
            {24,23},{24,19},{24,15}};
         static const ozone_point_t start[] = {{31.5,42},{35,48},{28,48}};
         static const ozone_point_t inset[] = {{31.5,43.6},{33.7,47.2},{29.3,47.2}};
         OZ_CONTOUR(shell,false,false);
         OZ_DISC(31,23.5,22.3,true);
         OZ_DISC(31,23.5,21.7,false);
         OZ_BOX(31.5,12,11.1,22,10,true);
         OZ_BOX(31.5,20,10.45,13.4,9.4,false);
         OZ_CONTOUR(cap,false,false);
         OZ_CONTOUR(seam,false,true);
         {
            ozone_point_t right[ARRAY_SIZE(seam)];
            for (i = 0; i < ARRAY_SIZE(seam); i++)
            {
               right[i].x = 62.5 - seam[i].x;
               right[i].y = seam[i].y;
            }
            OZ_CONTOUR(right,false,true);
         }
         OZ_CONTOUR(window,false,true);
         OZ_BOX(31.5,21,6.5,5.9,.4,false);
         ozone_system_stick(p,8.8,20.8,5.45);
         ozone_system_dpad(p,13.2,35.1,4.9);
         OZ_DISC(45.75,27,2.6,true);
         OZ_DISC(50.6,22.2,2.55,true);
         OZ_DISC(50.6,31.8,2.55,true);
         OZ_DISC(55.5,27,2.6,true);
         OZ_POLY(start,true);
         OZ_POLY(inset,false);
         break;
      }
      case MENU_PLATFORM_PSX:
      case MENU_PLATFORM_PS2:
      case MENU_PLATFORM_XBOX:
      case MENU_PLATFORM_X360:
      case MENU_PLATFORM_GC:
      {
         bool sony = icon == MENU_PLATFORM_PSX || icon == MENU_PLATFORM_PS2;
         static const ozone_point_t grip[] = {
            {32,19},{42,19},{54,12},{58,27},{60,34},{64,52},{57,52},
            {50,53},{48,38},{41,38},{35,38},{29,38},{23,38},
            {16,38},{14,53},{7,52},{0,52},{4,34},{6,27},
            {10,12},{22,19},{32,19}};
         if (sony)
         {
            OZ_BOX(15,17,5.5,4,2.4,false);
            OZ_BOX(49,17,5.5,4,2.4,false);
         }
         OZ_CONTOUR(grip,false,false);
         if (sony)
         {
            ozone_system_dpad(p,15,28,5);
            ozone_system_buttons(p,49,28,5);
            OZ_BOX(28,29,1.9,.85,.4,true);
            OZ_BOX(36,29,1.9,.85,.4,true);
         }
         else
         {
            ozone_system_stick(p,15,27,5);
            if (icon == MENU_PLATFORM_GC)
            {
               OZ_DISC(47,28,3.8,true);
               OZ_DISC(40.5,31,2,true);
               OZ_BOX(47,22,3.3,1.35,1.3,true);
               OZ_BOX(53,27,1.35,3.3,1.3,true);
            }
            else
               ozone_system_buttons(p,49,28,5);
            OZ_DISC(32,27,icon == MENU_PLATFORM_XBOX ? 5 : 2.4,true);
         }
         if (icon != MENU_PLATFORM_PSX)
         {
            OZ_DISC(24,38,6,false);
            if (sony)
               ozone_system_stick(p,24,38,4.3);
            else
               ozone_system_dpad(p,24,38,4);
            OZ_DISC(40,38,6,false);
            ozone_system_stick(p,40,38,4.3);
         }
         break;
      }
      case MENU_PLATFORM_GENESIS:
      case MENU_PLATFORM_S32X:
      case MENU_PLATFORM_SATURN:
      case MENU_PLATFORM_NEOCD:
      case MENU_PLATFORM_THREE_DO:
      case MENU_PLATFORM_SNES:
      case MENU_PLATFORM_JAGUAR:
      {
         static const ozone_point_t pad[] = {
            {32,13},{50,13},{62,21},{62,33},{62,44},{55,51},{49,51},
            {42,51},{44,41},{32,41},{20,41},{22,51},{15,51},
            {9,51},{2,44},{2,33},{2,21},{14,13},{32,13}};
         static const ozone_point_t saturn[] = {
            {32,18},{44,18},{52,3},{61,39},{63,49},{55,54},{48,50},
            {43,47},{38,41},{32,41},{26,41},{21,47},{16,50},
            {9,54},{1,49},{3,39},{12,3},{20,18},{32,18}};
         if (icon == MENU_PLATFORM_SNES || icon == MENU_PLATFORM_THREE_DO || icon == MENU_PLATFORM_NEOCD)
            OZ_BOX(32,32,30,icon == MENU_PLATFORM_THREE_DO ? 14 : 17,14,false);
         else if (icon == MENU_PLATFORM_SATURN)
            OZ_CONTOUR(saturn,false,false);
         else
            OZ_CONTOUR(pad,false,false);
         if (icon == MENU_PLATFORM_NEOCD)
            ozone_system_stick(p,16,31,6);
         else
            ozone_system_dpad(p,16,32,5.4);
         OZ_BOX(32,29,2.6,.95,.9,true);
         if (icon == MENU_PLATFORM_SNES)
         {
            ozone_system_buttons(p,48,32,6);
            OZ_BOX(32,34,2.6,.95,.9,true);
         }
         else if (icon == MENU_PLATFORM_NEOCD)
         {
            OZ_DISC(35,36,3,true);
            OZ_DISC(41,30,3,true);
            OZ_DISC(48,28,3,true);
            OZ_DISC(55,30,3,true);
         }
         else
            for (i = 0; i < 3; i++)
            {
               OZ_DISC(42+i*6.4,36-i*2.7,2.85,true);
               if (icon == MENU_PLATFORM_SATURN || icon == MENU_PLATFORM_S32X)
                  OZ_DISC(39+i*6.8,29-i*2.7,2.05,true);
            }
         if (icon == MENU_PLATFORM_JAGUAR)
         {
            OZ_BOX(32,45,10,11,3,false);
            for (i = 0; i < 12; i++)
               OZ_BOX(27+i%3*5,38+i/3*4,1.7,1.3,.5,true);
         }
         break;
      }
      case MENU_PLATFORM_N64:
      case MENU_PLATFORM_DD:
      {
         static const ozone_point_t half[] = {
            {32,7},{28,7},{24,7.5},{20,8.2},
            {15,8.8},{9,10.5},{9.2,11.7},
            {5,14},{3,21},{3,32},{3,41},{5,46.8},{8.9,46.8},{12.3,46.8},{14.2,39},{15.4,32.8},
            {17,33.2},{18.4,33.4},{20,33.8},{25,35},{23.5,60},{32,60},
            {32,45},{32,20},{32,7}};
         static const ozone_point_t shoulder[] = {
            {20,8.5},{20.5,7.4},{20.8,6},{21,5.9},
            {25,3.4},{39,3.4},{43,5.9},{43.2,6},{43.5,7.4},{44,8.5},
            {38,9},{26,9},{20,8.5}};
         static const ozone_point_t gate[] = {
            {32,30},{34.85,31.15},{36,34},{34.85,36.85},
            {32,38},{29.15,36.85},{28,34},{29.15,31.15}};
         OZ_CONTOUR(half,false,false);
         OZ_CONTOUR(half,true,false);
         OZ_CONTOUR(shoulder,false,false);
         ozone_system_dpad(p,14.5,20.5,4.5);
         OZ_DISC(32,22,2,true);
         OZ_POLY(gate,true);
         OZ_DISC(32,34,2,false);
         OZ_DISC(43.5,22.5,2.5,true);
         OZ_DISC(47.5,26.5,2.5,true);
         OZ_DISC(48.5,18.5,1.5,true);
         OZ_DISC(54.5,18.5,1.5,true);
         OZ_DISC(51.5,15.5,1.5,true);
         OZ_DISC(51.5,21.5,1.5,true);
         if (icon == MENU_PLATFORM_DD)
            OZ_BOX(32,17,8,1,.8,true);
         break;
      }
      case MENU_PLATFORM_VB:
         OZ_BOX(32,25,28,11,10,false);
         for (i = 0; i < 2; i++)
            ozone_icon_box(p,12+40*i,34,8,19,8,17,false);
         ozone_system_dpad(p,13,26,5);
         ozone_system_dpad(p,51,26,5);
         OZ_DISC(32,23,2.2,true);
         break;
      case MENU_PLATFORM_NES:
      case MENU_PLATFORM_SMS:
      case MENU_PLATFORM_SG1000:
      case MENU_PLATFORM_PCE:
      case MENU_PLATFORM_SGX:
      case MENU_PLATFORM_A7800:
      case MENU_PLATFORM_VECTREX:
         OZ_BOX(32,32,29,13,icon == MENU_PLATFORM_NES ? 1.6 : 4,false);
         if (icon == MENU_PLATFORM_SG1000 || icon == MENU_PLATFORM_SMS)
            ozone_system_stick(p,16,32,8);
         ozone_system_dpad(p,16,32,5.6);
         if (icon == MENU_PLATFORM_VECTREX)
            for (i = 0; i < 4; i++)
               OZ_DISC(34+6*i,36,2.3,true);
         else
         {
            OZ_DISC(44,34,3.35,true);
            OZ_DISC(54,34,3.35,true);
            if (icon == MENU_PLATFORM_PCE || icon == MENU_PLATFORM_SGX)
               for (i = 0; i < 2; i++)
                  OZ_BOX(44+10*i,25,1.45,3,.75,true);
            if (icon == MENU_PLATFORM_SG1000 || icon == MENU_PLATFORM_A7800)
               OZ_BOX(49,24,7,1.2,.9,true);
            if (icon != MENU_PLATFORM_SMS)
               for (i = 0; i < 2; i++)
                  OZ_BOX(28+7*i,36,2.3,1,1,true);
            if (icon == MENU_PLATFORM_NES || icon == MENU_PLATFORM_SGX)
               for (i = 0; i < 3; i++)
                  OZ_BOX(31.5,22+i*3.4,6,1,.8,true);
         }
         break;
      case MENU_PLATFORM_A5200:
      case MENU_PLATFORM_COLECO:
      case MENU_PLATFORM_INTELLIVISION:
      case MENU_PLATFORM_WII:
      {
         bool remote = icon == MENU_PLATFORM_WII;
         OZ_BOX(32,32,remote ? 9 : 14,28,4,false);
         if (remote)
         {
            ozone_system_dpad(p,32,16,5);
            OZ_DISC(32,27,3,true);
            OZ_DISC(32,44,2,true);
            OZ_DISC(32,51,2,true);
            for (i = 0; i < 3; i++)
               OZ_DISC(27+5*i,35,1.3,true);
         }
         else
         {
            bool disc = icon == MENU_PLATFORM_INTELLIVISION;
            ozone_system_stick(p,32,disc ? 47 : 17,9);
            for (i = 0; i < 12; i++)
               OZ_BOX(25+7*(i%3),(disc ? 11 : 33)+6*(i/3),2.6,2.1,1,true);
            if (icon == MENU_PLATFORM_COLECO)
               OZ_BOX(18,25,2,5,1,false);
         }
         break;
      }
      case MENU_PLATFORM_CPS1:
      case MENU_PLATFORM_CPS2:
      case MENU_PLATFORM_CPS3:
         OZ_BOX(32,32,29,18,8,false);
         OZ_BOX(21,30,8,9,5,true);
         OZ_BOX(22,30,4,5,2,false);
         OZ_BOX(28,30,3,2,0,false);
         OZ_BOX(34,30,2.4,9,1,true);
         OZ_BOX(40,27,7,6,4,true);
         OZ_BOX(39.5,27,3,2,1,false);
         for (i = 0; i <= icon - MENU_PLATFORM_CPS1; i++)
            OZ_BOX(32 + 10*i - 5*(icon - MENU_PLATFORM_CPS1),44,4,1.5,1,true);
         break;
      case MENU_PLATFORM_A2600:
      case MENU_PLATFORM_ODYSSEY:
      case MENU_PLATFORM_ARCADE:
         OZ_BOX(32,44,28,9,3,false);
         OZ_BOX(32,47,28,.9,0,true);
         OZ_BOX(19,27,3,11,1,false);
         if (icon == MENU_PLATFORM_ARCADE)
            OZ_DISC(19,16,7,false);
         else
            OZ_BOX(19,20,5,10,3,false);
         OZ_BOX(19,37,8,1.4,1,true);
         for (i = 0; i < (icon == MENU_PLATFORM_ARCADE ? 3u : 1u); i++)
            OZ_BOX(40+i*7,34,2.8,2,1,false);
         if (icon == MENU_PLATFORM_ODYSSEY)
            OZ_BOX(43,41,9,1,1,true);
         break;
      case MENU_PLATFORM_NAOMI2:
         OZ_BOX(32,32,27,22,2,false);
         OZ_BOX(27,24,19,10,1,true);
         OZ_BOX(24,20,14,4,.5,false);
         OZ_BOX(24,29,14,3.5,.5,false);
         OZ_BOX(42,24,2.5,8,.5,false);
         OZ_BOX(34,20,1,2,.4,true);
         for (i = 0; i < 4; i++)
            OZ_BOX(21,40+i*3,11,.75,.6,true);
         OZ_BOX(52,25,1.1,15,0,true);
         for (i = 0; i < 3; i++)
            OZ_DISC(42+i*5,47,1.5,true);
         break;
      case MENU_PLATFORM_CANNONBALL:
         OZ_DISC(32,32,28,false);
         OZ_DISC(32,32,23,true);
         ozone_icon_stroke(p,7,28,32,35,3);
         ozone_icon_stroke(p,57,28,32,35,3);
         ozone_icon_stroke(p,32,35,32,57,3);
         ozone_system_stick(p,32,34,6);
         break;
      case MENU_PLATFORM_Q1:
      case MENU_PLATFORM_Q2:
      case MENU_PLATFORM_Q3:
      {
         unsigned spikes = icon == MENU_PLATFORM_Q1 ? 1 : icon == MENU_PLATFORM_Q2 ? 2 : 3;
         OZ_DISC(32,27,22,false);
         OZ_DISC(32,24,20,true);
         for (i = 0; i < spikes; i++)
         {
            double x = 32 + 9.0*i - 4.5*(spikes - 1);
            static const ozone_point_t spike[] = {{-4,23},{0,18},{4,23},{2,23},
               {2,46},{0,60},{-2,46},{-2,23}};
            ozone_system_offset(p,spike,ARRAY_SIZE(spike),x,false);
         }
         break;
      }
      case MENU_PLATFORM_DOOM:
      {
         static const ozone_point_t d[] = {{6,10},{38,10},{55,20},{55,42},
            {20,56},{20,20}};
         static const ozone_point_t inset[] = {{30,18},{45,25},{45,37},{30,44}};
         OZ_POLY(d,false);
         OZ_POLY(inset,true);
         break;
      }
      case MENU_PLATFORM_WOLF:
      {
         static const ozone_point_t w[] = {{6,19},{15,9},{24,16},{21,19},
            {21,42},{29,34},{29,20},{38,12},{46,18},{42,21},{42,42},
            {50,33},{50,19},{56,23},{56,35},{40,54},{35,54},{35,40},
            {21,54},{14,54},{14,20},{10,23}};
         ozone_icon_outline(p,w,ARRAY_SIZE(w),1.6);
         break;
      }
   }
}

/* Compact top/front views for systems whose console profile is more
 * legible than the pad in Pix16's short rows. */
static bool menu_art_console(uint32_t *p, unsigned id)
{
   unsigned i;
   switch (id)
   {
      case MENU_PLATFORM_ARCADE:
      {
         static const ozone_point_t cabinet[] = {
            {15,4},{50,4},{53,12},{48,31},{54,38},{54,42},{49,42},
            {49,60},{15,60},{15,42},{10,42},{10,38},{16,31},{12,12}};
         OZ_POLY(cabinet,false);
         OZ_BOX(32,9,15,2,1,true);
         OZ_BOX(32,22,13,9,2,true);
         OZ_BOX(32,42,19,1,0,true);
         OZ_BOX(32,51,5,6,1,true);
         OZ_BOX(32,49,1,2,.6,false);
         OZ_DISC(21,35,2.4,true);
         for (i = 0; i < 3; i++)
            OZ_DISC(36+4*i,36-i,1.4,true);
         return true;
      }
      case MENU_PLATFORM_FAMICOM:
      case MENU_PLATFORM_FDS:
      case MENU_PLATFORM_SMS:
      case MENU_PLATFORM_PCE:
      case MENU_PLATFORM_PCECD:
         OZ_BOX(32,30,26,19,3,false);
         if (id == MENU_PLATFORM_FDS || id == MENU_PLATFORM_PCECD)
         {
            OZ_BOX(32,52,26,6,2,false);
            OZ_BOX(32,47,26,.8,0,true);
            OZ_BOX(28,52,14,1.4,.8,true);
            OZ_DISC(51,52,2,true);
         }
         if (id == MENU_PLATFORM_PCECD)
         {
            OZ_DISC(20,30,12,true);
            OZ_DISC(20,30,9,false);
            OZ_DISC(20,30,3,true);
            OZ_BOX(44,30,9,13,1,true);
            OZ_BOX(44,27,7,9,1,false);
         }
         else if (id == MENU_PLATFORM_PCE || id == MENU_PLATFORM_SMS)
         {
            for (i = 0; i < 5; i++)
               OZ_BOX(11+i*3,26,.8,11,.5,true);
            OZ_BOX(41,22,12,6,1,true);
            OZ_BOX(41,20,10,2,1,false);
            OZ_BOX(41,34,11,2,1,true);
            OZ_BOX(32,42,26,.8,0,true);
            OZ_BOX(17,45,5,1.2,.7,true);
         }
         else
         {
            OZ_BOX(32,22,16,5,1,true);
            OZ_BOX(32,36,6,3,.6,true);
            for (i = 0; i < 2; i++)
            {
               OZ_BOX(10+i*44,29,2.5,12,1,true);
               OZ_BOX(20+i*24,37,2.5,4,1,true);
            }
            OZ_BOX(32,43,20,1,0,true);
         }
         return true;
      case MENU_PLATFORM_A2600:
      case MENU_PLATFORM_A7800:
      case MENU_PLATFORM_THREE_DO:
      case MENU_PLATFORM_NEOGEO:
      case MENU_PLATFORM_NEOCD:
      case MENU_PLATFORM_MEGACD:
      case MENU_PLATFORM_S32X:
      {
         static const ozone_point_t deck[] = {
            {11,12},{53,12},{60,33},{60,50},{4,50},{4,33}};
         OZ_POLY(deck,false);
         OZ_BOX(32,39,28,1,0,true);
         if (id == MENU_PLATFORM_NEOCD || id == MENU_PLATFORM_MEGACD)
         {
            OZ_DISC(32,25,12,true);
            OZ_DISC(32,25,10,false);
            OZ_DISC(32,25,3,true);
            if (id == MENU_PLATFORM_MEGACD)
               OZ_BOX(32,52,28,3,1,false);
         }
         else
         {
            if (id == MENU_PLATFORM_S32X)
               OZ_BOX(32,14,17,8,4,false);
            for (i = 0; i < 12; i++)
               OZ_BOX(15+i*3,29,.7,6,.5,true);
            OZ_BOX(32,18,14,2.5,1,true);
         }
         if (id == MENU_PLATFORM_A2600)
            for (i = 0; i < 4; i++)
               OZ_DISC(13+i*12,44,1.8,true);
         else
            OZ_BOX(32,44,14,2,1,true);
         return true;
      }
      case MENU_PLATFORM_PCFX:
         OZ_BOX(32,34,17,25,3,false);
         OZ_BOX(32,8,14,3,1,false);
         OZ_BOX(32,17,17,.8,0,true);
         OZ_BOX(32,38,7,17,2,true);
         OZ_BOX(32,38,5,15,1,false);
         OZ_BOX(32,40,1.2,9,1,true);
         OZ_DISC(32,28,2,true);
         return true;
      case MENU_PLATFORM_VB:
         OZ_BOX(32,20,27,11,5,false);
         OZ_BOX(32,23,22,5,2,true);
         OZ_BOX(32,27,3,3,1,false);
         OZ_BOX(32,35,3,6,1,false);
         ozone_icon_stroke(p,32,39,15,56,1.8);
         ozone_icon_stroke(p,32,39,49,56,1.8);
         return true;

      case MENU_PLATFORM_PSX:
      case MENU_PLATFORM_SATURN:
      case MENU_PLATFORM_DC:
         OZ_BOX(32,32,25,21,id == MENU_PLATFORM_DC ? 7 : 3,false);
         OZ_DISC(32,30,16,true);
         OZ_DISC(32,30,14.4,false);
         if (id == MENU_PLATFORM_DC)
         {
            OZ_DISC(32,30,6,true);
            OZ_DISC(32,30,4,false);
            OZ_DISC(32,30,2,true);
         }
         if (id == MENU_PLATFORM_SATURN)
            OZ_BOX(32,17,7,1.8,1,true);
         OZ_DISC(11,39,2.6,true);
         OZ_DISC(53,39,2.6,true);
         OZ_BOX(32,47,25,.75,0,true);
         OZ_BOX(21,50,6,1,1,true);
         OZ_BOX(43,50,6,1,1,true);
         return true;
      case MENU_PLATFORM_PS2:
      case MENU_PLATFORM_PS3:
      case MENU_PLATFORM_PS4:
      case MENU_PLATFORM_ONE:
         OZ_BOX(32,41,26,10,2,false);
         if (id == MENU_PLATFORM_PS3)
            ozone_icon_box(p,32,28,27,15,27,14,false);
         else
            OZ_BOX(32,27,29,12,1.5,false);
         OZ_BOX(32,39,27,1,0,true);
         OZ_BOX(21,45,11,1,.6,true);
         OZ_DISC(53,45,1.5,true);
         if (id == MENU_PLATFORM_PS2 || id == MENU_PLATFORM_ONE)
            for (i = 0; i < 9; i++)
               OZ_BOX(34+i*2.7,27,.65,9,.5,true);
         if (id == MENU_PLATFORM_PS4)
            OZ_BOX(22,27,1,12,0,true);
         if (id == MENU_PLATFORM_PS2)
         {
            OZ_BOX(16,26,6,1,0,true);
            OZ_BOX(21,29,1,3,0,true);
            OZ_BOX(16,32,6,1,0,true);
         }
         return true;
      case MENU_PLATFORM_PS5:
      {
         static const ozone_point_t wing[] = {
            {12,6},{22,11},{27,12},{27,54},{19,54},{18,27}};
         OZ_BOX(32,33,8,23,2,false);
         OZ_POLY(wing,false);
         {
            ozone_point_t right[ARRAY_SIZE(wing)];
            for (i = 0; i < ARRAY_SIZE(wing); i++)
            {
               right[i] = wing[i];
               right[i].x = 64 - right[i].x;
            }
            OZ_POLY(right,false);
         }
         OZ_BOX(45,40,4,13,3,false);
         OZ_BOX(32,57,18,2,2,false);
         OZ_BOX(45,42,.9,9,.8,true);
         OZ_BOX(32,35,3,17,2,true);
         return true;
      }
      case MENU_PLATFORM_NES:
      case MENU_PLATFORM_SNES:
      case MENU_PLATFORM_SUFAMI:
      case MENU_PLATFORM_SATELLAVIEW:
         OZ_BOX(32,32,26,21,id == MENU_PLATFORM_NES ? 1 : 6,false);
         if (id == MENU_PLATFORM_NES)
         {
            OZ_BOX(32,38,26,1,0,true);
            OZ_BOX(24,28,13,5,1,true);
            OZ_BOX(24,27,11.5,3.8,.4,false);
            for (i = 0; i < 6; i++)
               OZ_BOX(48,15+i*3,5,.75,.3,true);
            OZ_BOX(15,46,3,2,.6,true);
            OZ_BOX(23,46,3,2,.6,true);
            OZ_BOX(47,46,6,2,.6,true);
         }
         else
         {
            OZ_BOX(32,25,16,11,5,true);
            OZ_BOX(32,25,14.5,9.5,4,false);
            OZ_BOX(32,23,12,2,1,true);
            OZ_BOX(32,40,6,2,.6,true);
            OZ_BOX(12,38,3,4,1,true);
            OZ_BOX(52,38,3,4,1,true);
            OZ_BOX(32,46,25,.8,0,true);
            for (i = 0; i < 2; i++)
               OZ_BOX(21+i*22,49,6,1.3,1,true);
         }
         return true;
      case MENU_PLATFORM_N64:
      case MENU_PLATFORM_DD:
      case MENU_PLATFORM_GC:
      case MENU_PLATFORM_GENESIS:
      case MENU_PLATFORM_XBOX:
         OZ_BOX(32,32,id == MENU_PLATFORM_GC ? 22 : 28,21,5,false);
         if (id == MENU_PLATFORM_GC || id == MENU_PLATFORM_GENESIS)
         {
            OZ_DISC(32,28,15,true);
            OZ_DISC(32,28,13,false);
            OZ_DISC(32,28,5,true);
         }
         if (id == MENU_PLATFORM_XBOX)
         {
            static const ozone_point_t cross[] = {{9,14},{16,14},{55,40},{48,40}};
            static const ozone_point_t other[] = {{48,14},{55,14},{16,40},{9,40}};
            OZ_POLY(cross,true);
            OZ_POLY(other,true);
            OZ_DISC(32,27,8,false);
            OZ_DISC(32,27,6,true);
         }
         if (id == MENU_PLATFORM_N64 || id == MENU_PLATFORM_DD
               || id == MENU_PLATFORM_GENESIS)
            OZ_BOX(32,22,14,2.3,1,true);
         if (id == MENU_PLATFORM_N64 || id == MENU_PLATFORM_DD)
         {
            OZ_BOX(32,33,8,4,1,true);
            for (i = 0; i < 5; i++)
               OZ_BOX(10+i*2.4,32,.65,6,.5,true);
         }
         OZ_BOX(32,43,27,.75,0,true);
         for (i = 0; i < 4; i++)
            OZ_DISC(17+i*10,48,2.6,true);
         return true;
      case MENU_PLATFORM_SERIES:
      case MENU_PLATFORM_WII:
         OZ_BOX(32,30,id == MENU_PLATFORM_WII ? 10 : 16,25,2,false);
         OZ_BOX(32,57,18,2,1,false);
         OZ_DISC(37,13,2.5,true);
         OZ_BOX(26,31,1,15,1,true);
         OZ_BOX(37,49,2,1,.6,true);
         return true;
      default:
         return false;
   }
}

/* Only redraw the small ZX ROM pack indicators in browser tiles.
 * The file viewer and full-size pictures keep the decoded image. */
void menu_tiles_media_icon(const char *path, struct texture_image *image)
{
   const char *name;
   char parent[7];
   uint32_t *p;
   unsigned i;
   bool cassette, drive;
   bool rgba = image->supports_rgba;
   if (!image->pixels || image->width > 64 || image->height > 64 || !path)
      return;
   name = path_basename(path);
   if (name - path < 7 || (name - path > 7 && !PATH_CHAR_IS_SLASH(name[-8])))
      return;
   memcpy(parent, name - 7, 6);
   parent[6] = '\0';
   if (!string_is_equal_noncase(parent, "zxroms"))
      return;
   cassette = string_is_equal_noncase(name, "cassette.bmp");
   drive    = string_is_equal_noncase(name, "microdrive.bmp");
   if (!cassette && !drive && !string_is_equal_noncase(name, "plus3disk.bmp"))
      return;

   p = (uint32_t*)calloc(MENU_ART_SIZE * MENU_ART_SIZE, sizeof(*p));
   if (!p)
      return;
   if (cassette)
   {
      static const ozone_point_t lip[] = {{10,52},{14,43},{50,43},{54,52}};
      OZ_BOX(32,32,31,20,3,false);
      OZ_BOX(32,28,26,11,2,true);
      OZ_BOX(32,29,21,6,6,false);
      OZ_DISC(18,29,3.8,true);
      OZ_DISC(46,29,3.8,true);
      OZ_BOX(32,29,7,2.5,1,true);
      OZ_POLY(lip,true);
      for (i = 0; i < 2; i++)
      {
         OZ_DISC(5+54*i,16,1.3,true);
         OZ_DISC(5+54*i,48,1.3,true);
         OZ_DISC(17+30*i,48,1.6,false);
         OZ_DISC(24+16*i,48,1.1,false);
      }
   }
   else if (drive)
   {
      OZ_BOX(32,32,22,30,5,false);
      OZ_BOX(32,9,13,4,2,true);
      OZ_DISC(32,9,2.5,false);
      OZ_BOX(32,34,19,17,2,true);
      OZ_BOX(32,20,8,1.5,1,false);
      OZ_BOX(13,19,4,7,2,false);
      OZ_BOX(10,19,3,4,1,true);
      OZ_BOX(32,56,12,1,1,true);
   }
   else
   {
      OZ_BOX(32,32,22,30,3,false);
      OZ_BOX(32,16,2.5,10,2.5,true);
      OZ_DISC(32,34,6,true);
      OZ_BOX(32,34,3,3,.5,false);
      OZ_BOX(32,52,17,7,1,true);
      OZ_BOX(32,50,13,1,1,false);
      OZ_BOX(29,54,10,1,1,false);
   }
   ozone_icon_resolve(p);
   for (i = 0; i < MENU_ART_SIZE * MENU_ART_SIZE; i++)
      p[i] = (p[i] & 0xff000000u) | (rgba ? 0x00bca342u : 0x0042a3bcu);
   image_texture_free(image);
   image->pixels = p;
   image->width = image->height = MENU_ART_SIZE;
   image->supports_rgba = rgba;
   menu_icon_reduce(image, icon_policy.grid_limit);
}

#undef OZ_BOX
#undef OZ_DISC
#undef OZ_POLY
#undef OZ_CONTOUR

/* The outline is shared, but surfaces are finished at the driver's
 * working resolution. Colours here are ARGB until the final upload. */
static uint32_t menu_art_mix(uint32_t a, uint32_t b, unsigned t)
{
   unsigned u = 255 - t;
   return (((((a >> 16) & 255) * u + ((b >> 16) & 255) * t) / 255) << 16)
        | (((((a >> 8) & 255) * u + ((b >> 8) & 255) * t) / 255) << 8)
        | (((a & 255) * u + (b & 255) * t) / 255);
}

static uint32_t menu_art_accent(unsigned id)
{
   switch (id)
   {
      case MENU_PLATFORM_PSX:
      case MENU_PLATFORM_PS2:
      case MENU_PLATFORM_PS3:
      case MENU_PLATFORM_PS4:
      case MENU_PLATFORM_PS5:
      case MENU_PLATFORM_VITA:
      case MENU_PLATFORM_PSP:
      case MENU_PLATFORM_PSP_PSN:
      case MENU_PLATFORM_POCKETSTATION:
         return 0x2858ba;
      case MENU_PLATFORM_XBOX:
      case MENU_PLATFORM_X360:
      case MENU_PLATFORM_ONE:
      case MENU_PLATFORM_SERIES:
         return 0x16734c;
      case MENU_PLATFORM_GB:
      case MENU_PLATFORM_GBC:
      case MENU_PLATFORM_GBA:
      case MENU_PLATFORM_GC:
      case MENU_PLATFORM_SNES:
      case MENU_PLATFORM_N64:
         return 0x6851b4;
      case MENU_PLATFORM_F_CPU:
      case MENU_PLATFORM_F_GPU:
      case MENU_PLATFORM_F_BARS:
      case MENU_PLATFORM_F_ENGINE:
      case MENU_PLATFORM_F_BOOK:
      case MENU_PLATFORM_F_CART:
         return 0x5851ac;
      case MENU_PLATFORM_F_TARGET:
      case MENU_PLATFORM_F_SHIP:
      case MENU_PLATFORM_F_PAD:
      case MENU_PLATFORM_F_PONG:
      case MENU_PLATFORM_F_PUZZLE:
      case MENU_PLATFORM_NES:
      case MENU_PLATFORM_SWITCH:
      case MENU_PLATFORM_FAMICOM:
      case MENU_PLATFORM_FDS:
      case MENU_PLATFORM_VB:
         return 0xbb3149;
      case MENU_PLATFORM_GENESIS:
      case MENU_PLATFORM_DC:
      case MENU_PLATFORM_SATURN:
      case MENU_PLATFORM_GG:
      case MENU_PLATFORM_SMS:
      case MENU_PLATFORM_MEGACD:
         return 0x1265ac;
      default:
         return 0x087874;
   }
}

/* Material's rounded tile uses the system as a white inset glyph.
 * The edge coverage is calculated at destination resolution. */
static void menu_art_material(uint32_t *p, unsigned id)
{
   unsigned x, y;
   const int side = MENU_ART_SIZE;
   const unsigned pad = side / 8;
   uint32_t accent = menu_art_accent(id);
   /* Keep source alpha intact while writing the inset into RGB.
    * Every four source columns yield three destination pixels. */
   for (y = pad; y < MENU_ART_SIZE - pad; y++)
   {
      uint32_t base = menu_art_mix(accent,0x101627,48*y/side);
      uint32_t *row = p + y*side;
      const uint32_t *src = p + (y-pad)*4/3*side;
      for (x = pad; x < MENU_ART_SIZE - pad; x += 3, src += 4)
      {
         unsigned j;
         unsigned left;
         /* A transparent 4x2 block contributes only the tile colour. */
         if (!((src[0] | src[1] | src[2] | src[3] |
                  src[side] | src[side+1] | src[side+2] | src[side+3]) >> 24))
         {
            row[x]   = (row[x]   & 0xff000000u) | base;
            row[x+1] = (row[x+1] & 0xff000000u) | base;
            row[x+2] = (row[x+2] & 0xff000000u) | base;
            continue;
         }
         /* A fully covered block needs no averaging or blending. */
         if ((src[0] & src[1] & src[2] & src[3] &
                  src[side] & src[side+1] & src[side+2] & src[side+3]) >= 0xff000000u)
         {
            row[x]   |= 0xffffffu;
            row[x+1] |= 0xffffffu;
            row[x+2] |= 0xffffffu;
            continue;
         }
         left = (src[0] >> 24) + (src[side] >> 24);
         for (j = 0; j < 3; j++)
         {
            unsigned right = (src[j+1] >> 24) + (src[side+j+1] >> 24);
            unsigned ink = (left + right + 2)/4;
            uint32_t color = !ink ? base : ink == 255 ? 0xffffffu :
                  menu_art_mix(base,0xffffff,ink);
            row[x+j] = (row[x+j] & 0xff000000u) | color;
            left = right;
         }
      }
   }
   /* The entire inset lies inside the opaque portion of the tile.
    * Evaluate the rounded boundary only in the surrounding margin. */
   for (y = 0; y < MENU_ART_SIZE/2; y++)
   {
      uint32_t *top = p + y*side;
      uint32_t *bottom = p + (side-1-y)*side;
      uint32_t upper = menu_art_mix(accent,0x101627,48*y/side);
      uint32_t lower = menu_art_mix(accent,0x101627,48*(side-1-y)/side);
      int dy = MAX(0,side/2-1-2*(int)y);
      int radius = side*7/16;
      unsigned limit = y < pad ? side/2u : pad;
      for (x = 0; x < limit; x++)
      {
         int dx = MAX(0,side/2-1-2*(int)x);
         int r2 = dx*dx + dy*dy;
         unsigned alpha;
         /* Distance only decreases towards the middle of the row. */
         if (r2 <= (radius-1)*(radius-1))
            break;
         alpha = r2 >= (radius+1)*(radius+1) ? 0 :
               (unsigned)((radius+1-sqrt((double)r2))*127.5);
         top[x] = top[side-1-x] = upper | (alpha << 24);
         bottom[x] = bottom[side-1-x] = lower | (alpha << 24);
      }
      upper |= 0xff000000u;
      lower |= 0xff000000u;
      for (; x < limit; x++)
      {
         top[x] = top[side-1-x] = upper;
         bottom[x] = bottom[side-1-x] = lower;
      }
      for (; x < side-limit; x++)
      {
         top[x] |= 0xff000000u;
         bottom[x] |= 0xff000000u;
      }
   }
}

#if MENU_ART_SIZE > 128
static INLINE bool menu_art_empty_row(const uint32_t *p)
{
   unsigned x;
   uint32_t bits = 0;
   for (x = 0; x < MENU_ART_SIZE; x++)
      bits |= p[x];
   return !(bits >> 24);
}
#endif

/* Find enclosed controls in the sampled shell. A four-connected fill
 * keeps gaps between grips transparent. The low bits temporarily hold
 * the control colour, leaving the coverage byte intact for bevels. */
static void menu_art_hardware(uint32_t *p, unsigned id, enum menu_art_style style)
{
   const unsigned side = MENU_ART_SIZE;
   const unsigned count = side*side;
   const unsigned step = style == MENU_ART_SPRITE ? side/48 : side/96;
   uint32_t accent;
   uint32_t shell = 0xd5dce5;
   unsigned i, first = 0, limit;
   if (style == MENU_ART_SILVER)
   {
      /* Keep the XMB theme tint and give inset controls a satin lip. */
      unsigned offset = side*step;
      for (i = 0; i < offset; i++)
         p[i] |= 0xffffffu;
      for (; i < count-offset; i += side)
      {
         unsigned x;
         uint32_t tone = (248 - 32*(i/side)/side)*0x010101u;
         uint32_t delta = tone ^ 0xa8a8a8u;
         for (x = 0; x < side; x++)
         {
            unsigned pos = i+x;
            /* Start with white RGB and preserve alpha. The lower neighbour
             * selects the XOR difference for shadow or tone. Without an
             * upper neighbour the highlight stays white. */
            uint32_t above = 0u - (p[pos-offset] >> 31);
            uint32_t below = 0u - (p[pos+offset] >> 31);
            uint32_t shade = (0xffffffu ^ 0xa8a8a8u) ^ (delta & below);
            p[pos] = (p[pos] | 0xffffffu) ^ (shade & above);
         }
      }
      for (; i < count; i++)
         p[i] = (p[i] & 0xff000000u) |
               (p[i-offset] < 0x80000000u ? 0xffffffu : 0xa8a8a8u);
      return;
   }
   accent = menu_art_accent(id);
   switch (id)
   {
      case MENU_PLATFORM_PS2:
      case MENU_PLATFORM_PS3:
      case MENU_PLATFORM_PS4:
      case MENU_PLATFORM_PSP:
      case MENU_PLATFORM_VITA:
      case MENU_PLATFORM_GENESIS:
      case MENU_PLATFORM_SATURN:
      case MENU_PLATFORM_XBOX:
      case MENU_PLATFORM_ONE:
      case MENU_PLATFORM_GG:
      case MENU_PLATFORM_N64:
      case MENU_PLATFORM_NEOGEO:
      case MENU_PLATFORM_MEGACD:
      case MENU_PLATFORM_THREE_DO:
      case MENU_PLATFORM_S32X:
      case MENU_PLATFORM_ARCADE:
         shell = 0x56627a;
         break;
      case MENU_PLATFORM_GC:
      case MENU_PLATFORM_GBA:
      case MENU_PLATFORM_GBC:
         shell = 0x8870c9;
         break;
      case MENU_PLATFORM_FAMICOM:
      case MENU_PLATFORM_FDS:
      case MENU_PLATFORM_VB:
         shell = 0xd05053;
         break;
      case MENU_PLATFORM_A2600:
      case MENU_PLATFORM_C64:
      case MENU_PLATFORM_VIC20:
         shell = 0xd6ae81;
         break;
   }
   /* Keep the original alpha. Solid pixels need one bit to remember
    * whether the row above was solid before shading changes its alpha. */
   for (i = 0; i < (style == MENU_ART_FLAT ? count : step*side); i++)
      p[i] &= 0xff000000u;
   for (; i < count; i++)
      p[i] = (p[i] & 0xff000000u) | ((p[i] & p[i-step*side]) >> 31);
   /* Leave one empty row on each side so the exterior stays connected
    * across the full width of the icon. */
#if MENU_ART_SIZE > 128
   /* Reduce a whole row at a time on large icons. The shorter scan
    * on 128-pixel targets is cheaper with the early exit below. */
   while (first < side && menu_art_empty_row(p + first*side))
      first++;
   if (first)
      first--;
   limit = side;
   while (limit > first+1 && menu_art_empty_row(p + (limit-1)*side))
      limit--;
   if (limit < side)
      limit++;
#else
   while (first < count && !p[first])
      first++;
   first /= side;
   if (first)
      first--;
   for (i = count; i > (first+1)*side && !p[i-1]; i--)
      ;
   limit = MIN(side, (i+side-1)/side+1);
#endif
   for (i = first*side; i < limit*side; i++)
   {
      unsigned pending = i, region = count;
      unsigned left = i%side, right = left, top = i/side, bottom = top;
      uint32_t ink = 0x192139;
      if (p[i] & 0x80ffffffu)
         continue;
      /* Link pending seeds and enclosed pixels through their unused
       * RGB bits. Zero means unvisited, so this relies on the forward
       * scan consuming pixel zero first. It is always on the border
       * and never becomes a link target. Both lists end at count. */
      p[i] |= count;
      while (pending != count)
      {
         unsigned pos = pending;
         unsigned y = pos / side;
         unsigned start = pos, end = pos+1, dir;
         pending = p[pos] & 0xffffffu;
         /* Mark the run as we expand it. Only a component that might
          * still be enclosed needs a list of pixels to recolour. */
         if (!left || top == first || right+1 == side || bottom+1 == limit)
         {
            p[pos] = (p[pos] & 0xff000000u) | 1;
            while (start > y*side && !(p[start-1] & 0x80ffffffu))
               p[--start] |= 1;
            while (end < (y+1)*side && !(p[end] & 0x80ffffffu))
               p[end++] |= 1;
         }
         else
         {
            p[pos] = (p[pos] & 0xff000000u) | region;
            region = pos;
            while (start > y*side && !(p[start-1] & 0x80ffffffu))
            {
               p[--start] |= region;
               region = start;
            }
            while (end < (y+1)*side && !(p[end] & 0x80ffffffu))
            {
               p[end] |= region;
               region = end++;
            }
            left = MIN(left,start-y*side);
            right = MAX(right,end-1-y*side);
            top = MIN(top,y);
            bottom = MAX(bottom,y);
         }
         /* Queue one seed per unvisited run in each adjacent row. */
         for (dir = 0; dir < 2; dir++)
         {
            unsigned stop;
            if (dir ? y+1 == limit : y == first)
               continue;
            stop = dir ? end + side : end - side;
            for (pos = dir ? start + side : start - side; pos < stop; pos++)
            {
               if (p[pos] & 0x80ffffffu)
                  continue;
               p[pos] |= pending;
               pending = pos;
               while (pos+1 < stop && !(p[pos+1] & 0x80ffffffu))
                  pos++;
            }
         }
      }
      if (!left || top == first || right+1 == side || bottom+1 == limit)
         ink = 1;
      else if (right-left > side/4 && bottom-top > side/5)
         ink = id == MENU_PLATFORM_GB ? 0x788e47 : 0x244456;
      else if (left > side*55/100 && bottom-top >= side/18
            && id != MENU_PLATFORM_AMIGA && id != MENU_PLATFORM_CPC
            && id != MENU_PLATFORM_C128 && id != MENU_PLATFORM_CBM
            && id != MENU_PLATFORM_PC88 && id != MENU_PLATFORM_J2ME
            && id != MENU_PLATFORM_ST
            && right-left <= side/9 && bottom-top <= side/9)
      {
         unsigned cx = (left+right)*32/side, cy = (top+bottom)*32/side;
         ink = cy < 24 ? 0x17a482 : cx >= 52 ? 0xe34954 :
               cy >= 35 ? 0x3876d8 : 0xf2b033;
      }
      while (region != count)
      {
         unsigned pos = region;
         region = p[pos] & 0xffffffu;
         p[pos] = (p[pos] & 0xff000000u) | ink;
      }
   }
   for (i = 0; i < count; i += side)
   {
      unsigned x = 0, y = i/side;
      unsigned shade = style == MENU_ART_SPRITE ? (y*4/side)*20 : y*50/side;
      while (x < side)
      {
         unsigned end = side;
         uint32_t body = shell;
         uint32_t light = 0, dark = 0;
         /* Switch controllers give the shell three colour bands.
          * Otherwise the entire row shares one set of bevel tones. */
         if (id == MENU_PLATFORM_SWITCH)
         {
            if (x < side/4)
            {
               body = 0x26bddd;
               end = side/4;
            }
            else if (x <= side*3/4)
            {
               body = 0x505568;
               end = side*3/4+1;
            }
            else
               body = 0xef4b46;
         }
         if (style == MENU_ART_FLAT)
            body = menu_art_mix(body,accent,28);
         else
         {
            body = menu_art_mix(body,0x12182c,shade);
            light = menu_art_mix(body,0xffffff,110);
            dark = menu_art_mix(body,0x101426,116);
         }
         if (y < first || y >= limit)
         {
            for (; x < end; x++)
               p[i+x] = body;
            continue;
         }
         for (; x < end; x++)
         {
            unsigned pos = i+x;
            uint32_t ink = p[pos] & 0xffffffu;
            unsigned coverage = p[pos] >> 24;
            uint32_t color = body;
            if (ink > 1)
            {
               if (style != MENU_ART_FLAT && ink == 0x244456 && (x+y)%side < side/2)
                  ink = 0x457489;
               color = coverage ? menu_art_mix(ink,body,coverage) : ink;
               coverage = 255;
            }
            else if (coverage >= 128 && style != MENU_ART_FLAT)
            {
               if (!ink)
                  color = light;
               else if (y+step >= side || p[pos+step*side] < 0x80000000u)
                  color = dark;
            }
            p[pos] = (coverage << 24) | color;
         }
      }
   }
}

#if defined(HAVE_OZONE) || defined(HAVE_MATERIALUI) || defined(HAVE_XMB)
#ifndef HAVE_XMB
#include "menu_monochrome.inc"
#endif

#include "../../gfx/gfx_mono_edge.h"

/* Mark crossings in the destination's 4 x 8 sample masks. Propagating
 * parity across each row preserves holes without a second image buffer. */
static bool menu_system_outline(uint32_t *p, unsigned id)
{
   struct gfx_mono_resume resume = {0};
   uint32_t first, next;
   unsigned count, i, y, end;
   const uint16_t *points = menu_system_contour(id, &count);
   const int unit = 4096 / (MENU_ART_SIZE * 8);
   if (!points)
      return false;
   first = next = gfx_mono_vertex(&points, &resume, 0);
   for (i = 0; i < count; i++)
   {
      uint32_t a, b;
      int x0, x1, y0, y1, dx, span, numerator;
      gfx_mono_edge(&points, &resume, count - i, &first, &next, &a, &b);
      if ((a >> 13) > (b >> 13))
      {
         uint32_t tmp = a;
         a = b;
         b = tmp;
      }
      x0 = a & 8191;
      x1 = b & 8191;
      y0 = (a >> 13) & 8191;
      y1 = (b >> 13) & 8191;
      y = (y0 + unit/2 - 1)/unit;
      dx = x1 - x0;
      span = y1 - y0;
      end = (y1 + unit/2 - 1)/unit;
      if (y >= end)
         continue;
      /* If both ends round to the same column, so does every crossing.
       * Combine consecutive nibbles into one XOR per pixel. */
      if ((x0 + unit) / (2 * unit) == (x1 + unit) / (2 * unit))
      {
         unsigned x = (x0 + unit) / (2 * unit);
         uint32_t mask = gfx_icon_crossing(x) * 0x11111111u;
         if (x >= MENU_ART_SIZE * 4)
            continue;
         while (y < end)
         {
            unsigned next = (y | 7) + 1;
            uint32_t bits = mask << (4 * (y & 7));
            if (next > end)
               bits &= (1u << (4 * (end & 7))) - 1;
            p[(y >> 3) * MENU_ART_SIZE + (x >> 2)] ^= bits;
            y = next;
         }
         continue;
      }
      /* Step the rounded intersection numerator by one subrow. */
      numerator = (x0 + unit) * span + ((int)y * unit + unit/2 - y0) * dx;
      for (; y < end; y++, numerator += unit * dx)
      {
         unsigned x = numerator / (2 * unit * span);
         if (x < MENU_ART_SIZE * 4)
            p[(y >> 3) * MENU_ART_SIZE + (x >> 2)] ^=
                  gfx_icon_crossing(x) << (4 * (y & 7));
      }
   }
   for (y = 0; y < MENU_ART_SIZE; y++)
   {
      /* XOR the raw crossings. Only the high bit of each nibble
       * carries into the next pixel, where it fills all four samples. */
      uint32_t parity = 0;
      /* Resolve coverage in place. Eight pixels without a crossing
       * share one colour, even on a partially covered scanline. */
      for (i = 0; i < MENU_ART_SIZE; i += 8, p += 8)
      {
         uint32_t carry = gfx_icon_carry(parity);
         if (!(p[0] | p[1] | p[2] | p[3] | p[4] | p[5] | p[6] | p[7]))
         {
            uint32_t color = carry == 0 ? 0xffffffu :
                  carry == 0xffffffffu ? carry : ozone_icon_color(carry);
            p[0] = p[1] = p[2] = p[3] = p[4] = p[5] = p[6] = p[7] = color;
         }
         else
         {
            unsigned j;
#if defined(__GNUC__) && __GNUC__ >= 8 && !defined(__clang__) \
      && defined(__OPTIMIZE__) && !defined(__OPTIMIZE_SIZE__)
            /* Unroll the parity scan so GCC can keep the eight masks
             * in registers for the colour conversion at -O2. */
#pragma GCC unroll 8
#endif
            for (j = 0; j < 8; j++)
            {
               uint32_t mask = p[j];
               p[j] = mask ^ gfx_icon_carry(parity);
               parity ^= mask;
            }
            /* Once parity is known the eight colours are independent. */
            for (j = 0; j < 8; j++)
               p[j] = ozone_icon_color(p[j]);
         }
      }
   }
   return true;
}
#endif

void menu_system_icon_render(uint32_t *pixels, unsigned id,
      enum menu_art_style style)
{
   unsigned platform = id % MENU_PLATFORM_COUNT;
#if defined(HAVE_OZONE) || defined(HAVE_MATERIALUI) || defined(HAVE_XMB)
   if (id == MENU_PLATFORM_SATURN && style != MENU_ART_SPRITE)
      menu_mono_saturn(pixels, MENU_ART_SIZE);
   else
#endif
   {
      bool resolved = false;
      memset(pixels, 0, MENU_ART_SIZE*MENU_ART_SIZE*sizeof(*pixels));
      if (style != MENU_ART_SPRITE || !menu_art_console(pixels, platform))
      {
#if defined(HAVE_OZONE) || defined(HAVE_MATERIALUI) || defined(HAVE_XMB)
         resolved = menu_system_outline(pixels, id);
         if (!resolved)
#endif
            ozone_system_mask(pixels, platform);
      }
      if (!resolved)
         ozone_icon_resolve(pixels);
#if defined(HAVE_OZONE) || defined(HAVE_MATERIALUI) || defined(HAVE_XMB)
      if (style != MENU_ART_SPRITE)
         menu_system_finish_mask(pixels, id);
#endif
   }
   if (style == MENU_ART_MATERIAL)
      menu_art_material(pixels, platform);
   else if (style != MENU_ART_MONO)
      menu_art_hardware(pixels, platform, style);
}
