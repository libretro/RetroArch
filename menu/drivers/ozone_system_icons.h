#ifndef OZONE_SYSTEM_ICONS_H
#define OZONE_SYSTEM_ICONS_H

#include <string.h>

static const struct
{
   const char *name;
   unsigned shape;
} ozone_system_icons[] = {
   { "Amstrad - CPC", OZ_SYS_CPC },
   { "Atari - 2600", OZ_SYS_A2600 },
   { "Atari - 5200", OZ_SYS_A5200 },
   { "Atari - 7800", OZ_SYS_A7800 },
   { "Atari - 8-bit Family", OZ_SYS_A800 },
   { "Atari - Jaguar", OZ_SYS_JAGUAR },
   { "Atari - Lynx", OZ_SYS_LYNX },
   { "Atari - ST", OZ_SYS_ST },
   { "Bandai - WonderSwan Color", OZ_SYS_WSC },
   { "Bandai - WonderSwan", OZ_SYS_WS },
   { "Cannonball", OZ_SYS_CANNONBALL },
   { "Coleco - ColecoVision", OZ_SYS_COLECO },
   { "Commodore - 64", OZ_SYS_C64 },
   { "Commodore - VIC-20", OZ_SYS_VIC20 },
   { "DOOM", OZ_SYS_DOOM },
   { "FBNeo - Arcade Games", OZ_SYS_ARCADE },
   { "GCE - Vectrex", OZ_SYS_VECTREX },
   { "Magnavox - Odyssey2", OZ_SYS_ODYSSEY },
   { "Mattel - Intellivision", OZ_SYS_INTELLIVISION },
   { "Microsoft - MSX", OZ_SYS_MSX },
   { "Microsoft - MSX2", OZ_SYS_MSX2 },
   { "Microsoft - Xbox 360", OZ_SYS_X360 },
   { "Microsoft - Xbox", OZ_SYS_XBOX },
   { "NEC - PC Engine - TurboGrafx 16", OZ_SYS_PCE },
   { "NEC - PC Engine SuperGrafx", OZ_SYS_SGX },
   { "Nintendo - Game Boy Advance", OZ_SYS_GBA },
   { "Nintendo - Game Boy Color", OZ_SYS_GBC },
   { "Nintendo - Game Boy", OZ_SYS_GB },
   { "Nintendo - GameCube", OZ_SYS_GC },
   { "Nintendo - Nintendo 64", OZ_SYS_N64 },
   { "Nintendo - Nintendo 64DD", OZ_SYS_DD },
   { "Nintendo - Nintendo DS", OZ_SYS_DS },
   { "Nintendo - Nintendo DSi", OZ_SYS_DSI },
   { "Nintendo - Nintendo Entertainment System", OZ_SYS_NES },
   { "Nintendo - Pokemon Mini", OZ_SYS_MINI },
   { "Nintendo - Super Nintendo Entertainment System", OZ_SYS_SNES },
   { "Nintendo - Virtual Boy", OZ_SYS_VB },
   { "Nintendo - Wii U", OZ_SYS_WIIU },
   { "Nintendo - Wii", OZ_SYS_WII },
   { "Quake II", OZ_SYS_Q2 },
   { "Quake III", OZ_SYS_Q3 },
   { "Sega - 32X", OZ_SYS_S32X },
   { "Sega - Dreamcast", OZ_SYS_DC },
   { "Sega - Game Gear", OZ_SYS_GG },
   { "Sega - Master System - Mark III", OZ_SYS_SMS },
   { "Sega - Mega Drive - Genesis", OZ_SYS_GENESIS },
   { "Sega - Naomi 2", OZ_SYS_NAOMI2 },
   { "Sega - Saturn", OZ_SYS_SATURN },
   { "Sega - SG-1000", OZ_SYS_SG1000 },
   { "Sinclair - ZX Spectrum", OZ_SYS_ZX },
   { "SNK - Neo Geo CD", OZ_SYS_NEOCD },
   { "SNK - Neo Geo Pocket Color", OZ_SYS_NGPC },
   { "SNK - Neo Geo Pocket", OZ_SYS_NGP },
   { "Sony - PlayStation 2", OZ_SYS_PS2 },
   { "Sony - PlayStation Portable (PSN)", OZ_SYS_PSP_PSN },
   { "Sony - PlayStation Portable", OZ_SYS_PSP },
   { "Sony - PlayStation", OZ_SYS_PSX },
   { "The 3DO Company - 3DO", OZ_SYS_THREE_DO },
   { "Watara - Supervision", OZ_SYS_SUPERVISION },
   { "Wolfenstein 3D", OZ_SYS_WOLF },
   { "Microsoft - Xbox One", OZ_SYS_ONE },
   { "Microsoft - Xbox Series", OZ_SYS_SERIES },
   { "Sony - PlayStation 3", OZ_SYS_PS3 },
   { "Sony - PlayStation 4", OZ_SYS_PS4 },
   { "Sony - PlayStation 5", OZ_SYS_PS5 },
   { "Sony - PlayStation Vita", OZ_SYS_VITA },
   { "Nintendo - Switch", OZ_SYS_SWITCH },
   { "Nintendo - Nintendo 3DS", OZ_SYS_N3DS },
   { "Nintendo - New Nintendo 3DS", OZ_SYS_NEW3DS },
   { "Nintendo - Game & Watch", OZ_SYS_WATCH },
   { "Sega - VMU", OZ_SYS_VMU },
   { "GamePark - GP2X", OZ_SYS_GP2X },
   { "Nintendo - Family Computer", OZ_SYS_FAMICOM },
   { "Nintendo - Family Computer Disk System", OZ_SYS_FDS },
   { "Nintendo - Satellaview", OZ_SYS_SATELLAVIEW },
   { "Nintendo - Sufami Turbo", OZ_SYS_SUFAMI },
   { "Sega - Mega-CD - Sega CD", OZ_SYS_MEGACD },
   { "SEGA - NAOMI", OZ_SYS_NAOMI },
   { "SNK - Neo Geo", OZ_SYS_NEOGEO },
   { "NEC - PC Engine CD - TurboGrafx-CD", OZ_SYS_PCECD },
   { "NEC - PC-FX", OZ_SYS_PCFX },
   { "Atari - Jaguar CD", OZ_SYS_JAGCD },
   { "Commodore - CD32", OZ_SYS_CD32 },
   { "Commodore - CDTV", OZ_SYS_CDTV },
   { "DOS", OZ_SYS_DOS },
   { "IBM - PC and Compatibles", OZ_SYS_IBMPC },
   { "Commodore - Amiga", OZ_SYS_AMIGA },
   { "Apple - II", OZ_SYS_APPLE2 },
   { "NEC - PC-98", OZ_SYS_PC98 },
   { "NEC - PC-88", OZ_SYS_PC88 },
   { "Commodore - 128", OZ_SYS_C128 },
   { "Commodore - CBM-II", OZ_SYS_CBM },
   { "Commodore - PET", OZ_SYS_PET },
   { "Commodore - Plus-4", OZ_SYS_PLUS4 },
   { "Epoch - Cassette Vision", OZ_SYS_CV },
   { "Epoch - Super Cassette Vision", OZ_SYS_SCV },
   { "Sony - PocketStation", OZ_SYS_POCKETSTATION },
   { "Arduboy Inc - Arduboy", OZ_SYS_ARDUBOY },
   { "Mobile - J2ME", OZ_SYS_J2ME },
   { "PICO-8", OZ_SYS_PICO8 },
   { "Philips - CD-i", OZ_SYS_CDI },
   { "Funtech - Super Acan", OZ_SYS_ACAN },
   { "Sony - PlayStation (PocketStation)", OZ_SYS_POCKETSTATION },
   { "Atari - ST (Tapes)", OZ_SYS_ST },
   { "Commodore - 64 (PP)", OZ_SYS_C64 },
   { "Commodore - 64 (Tapes)", OZ_SYS_C64 },
   { "GamePark - GP2X (Digital)", OZ_SYS_GP2X },
   { "Microsoft - Xbox (Development Kit Hard Drives)", OZ_SYS_XBOX },
   { "Microsoft - Xbox 360 (Development Kit Hard Drives)", OZ_SYS_X360 },
   { "Microsoft - Xbox 360 (Digital) (CDN)", OZ_SYS_X360 },
   { "Microsoft - Xbox One (Digital)", OZ_SYS_ONE },
   { "Nintendo - Game Boy Advance (e-Reader)", OZ_SYS_GBA },
   { "Nintendo - Game Boy Advance (Multiboot)", OZ_SYS_GBA },
   { "Nintendo - Game Boy Advance (Play-Yan)", OZ_SYS_GBA },
   { "Nintendo - Game Boy Advance (Video)", OZ_SYS_GBA },
   { "Nintendo - New Nintendo 3DS (Digital) (Deprecated)", OZ_SYS_NEW3DS },
   { "Nintendo - Nintendo 3DS (Digital) (CDN)", OZ_SYS_N3DS },
   { "Nintendo - Nintendo 3DS (Digital) (Deprecated)", OZ_SYS_N3DS },
   { "Nintendo - Nintendo 3DS (Digital) (Dev ROMs)", OZ_SYS_N3DS },
   { "Nintendo - Nintendo 3DS (Digital) (Pre Install)", OZ_SYS_N3DS },
   { "Nintendo - Nintendo 3DS (Digital)", OZ_SYS_N3DS },
   { "Nintendo - Nintendo 3DS (DLC)", OZ_SYS_N3DS },
   { "Nintendo - Nintendo 64 (Mario no Photopi SmartMedia)", OZ_SYS_N64 },
   { "Nintendo - Nintendo DS (Download Play) (BETA)", OZ_SYS_DS },
   { "Nintendo - Nintendo DS (Download Play)", OZ_SYS_DS },
   { "Nintendo - Nintendo DSi (Digital) (CDN)", OZ_SYS_DSI },
   { "Nintendo - Nintendo DSi (Digital)", OZ_SYS_DSI },
   { "Nintendo - Nintendo DSi (DLC)", OZ_SYS_DSI },
   { "Nintendo - Wii (Digital) (CDN)", OZ_SYS_WII },
   { "Nintendo - Wii (Digital)", OZ_SYS_WII },
   { "Nintendo - Wii U (Digital) (CDN) (Dev)", OZ_SYS_WIIU },
   { "Nintendo - Wii U (Digital) (CDN) (Lotcheck)", OZ_SYS_WIIU },
   { "Nintendo - Wii U (Digital) (CDN)", OZ_SYS_WIIU },
   { "Nintendo - Wii U (Digital)", OZ_SYS_WIIU },
   { "Non Redump - Sony - PlayStation Portable", OZ_SYS_PSP },
   { "Non-Redump - Microsoft - Xbox One", OZ_SYS_ONE },
   { "Non-Redump - Nintendo - Wii U", OZ_SYS_WIIU },
   { "Non-Redump - Nintendo - Wii", OZ_SYS_WII },
   { "Non-Redump - Sega - Dreamcast", OZ_SYS_DC },
   { "Non-Redump - Sony - PlayStation 2", OZ_SYS_PS2 },
   { "Non-Redump - Sony - PlayStation 3", OZ_SYS_PS3 },
   { "Non-Redump - Sony - PlayStation", OZ_SYS_PSX },
   { "Sega - Dreamcast (Visual Memory Unit)", OZ_SYS_VMU },
   { "Sony - PlayStation (PS one Classics) (PSN)", OZ_SYS_PSX },
   { "Sony - PlayStation 3 (Development Kit Hard Drives) (Decrypted)", OZ_SYS_PS3 },
   { "Sony - PlayStation 3 (DLC)", OZ_SYS_PS3 },
   { "Sony - PlayStation 3 (Downloadable)", OZ_SYS_PS3 },
   { "Sony - PlayStation 3 (PSN) (Content)", OZ_SYS_PS3 },
   { "Sony - PlayStation 3 (PSN) (Updates)", OZ_SYS_PS3 },
   { "Sony - PlayStation 3 (PSN)", OZ_SYS_PS3 },
   { "Sony - PlayStation Portable (DLC)", OZ_SYS_PSP },
   { "Sony - PlayStation Portable (PSN) (Encrypted)", OZ_SYS_PSP_PSN },
   { "Sony - PlayStation Portable (PSX2PSP)", OZ_SYS_PSP },
   { "Sony - PlayStation Portable (UMD Music)", OZ_SYS_PSP },
   { "Sony - PlayStation Portable (UMD Video)", OZ_SYS_PSP },
   { "Sony - PlayStation Vita (DLC)", OZ_SYS_VITA },
   { "Sony - PlayStation Vita (PSN) (Content)", OZ_SYS_VITA },
   { "Sony - PlayStation Vita (PSN) (Updates)", OZ_SYS_VITA },
   { "Sony - PlayStation Vita (PSN)", OZ_SYS_VITA },
   { "Unofficial - Microsoft - Xbox 360 (Title Updates)", OZ_SYS_X360 },
   { "Unofficial - Nintendo - Nintendo 3DS (Digital) (Updates and DLC)", OZ_SYS_N3DS },
   { "Unofficial - Nintendo - Wii (Digital) (Deprecated)", OZ_SYS_WII },
   { "Unofficial - Nintendo - Wii (Digital) (Split DLC) (Deprecated)", OZ_SYS_WII },
   { "Unofficial - Nintendo - Wii U (Digital) (Deprecated)", OZ_SYS_WIIU },
   { "Unofficial - Sony - PlayStation 3 (PSN) (Decrypted)", OZ_SYS_PS3 },
   { "Unofficial - Sony - PlayStation 4 (PSN)", OZ_SYS_PS4 },
   { "Unofficial - Sony - PlayStation Portable (PSN) (Decrypted)", OZ_SYS_PSP_PSN },
   { "Unofficial - Sony - PlayStation Portable (PSX2PSP)", OZ_SYS_PSP },
   { "Unofficial - Sony - PlayStation Portable (UMD Music)", OZ_SYS_PSP },
   { "Unofficial - Sony - PlayStation Portable (UMD Video)", OZ_SYS_PSP },
   { "Unofficial - Sony - PlayStation Portable", OZ_SYS_PSP },
   { "Unofficial - Sony - PlayStation Vita (PSN) (Decrypted)", OZ_SYS_VITA },
   { "Unofficial - Sony - PlayStation Vita", OZ_SYS_VITA },
   { "Atari - 800", OZ_SYS_A800 },
   { "Commodore - C64", OZ_SYS_C64 },
   { "Sega - Genesis", OZ_SYS_GENESIS },
   { "Sega - Mega Drive", OZ_SYS_GENESIS },
   { "Panasonic - 3DO Interactive Multiplayer", OZ_SYS_THREE_DO }
};

static unsigned ozone_system_shape(const char *name)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(ozone_system_icons); i++)
      if (string_is_equal_noncase(name, ozone_system_icons[i].name))
         return ozone_system_icons[i].shape;
   return OZONE_SHAPE_LAST;
}

/* Both installed and downloadable cores keep the info display name
 * in the row's alt string. Match the complete platform before the core
 * suffix, including known multi-system groups, never a partial prefix. */
static unsigned ozone_core_shape(const char *display)
{
   static const struct
   {
      const char *name;
      unsigned shape;
   } groups[] = {
      { "Amstrad - CPC/GX4000", OZ_SYS_CPC },
      { "Atari - 400/800/600XL/800XL/130XE/5200", OZ_SYS_A800 },
      { "Atari - ST / STE / TT / Falcon", OZ_SYS_ST },
      { "Bandai - WonderSwan/Color", OZ_SYS_WSC },
      { "Coleco - ColecoVision / ADAM", OZ_SYS_COLECO },
      { "Commodore - C64 SuperCPU", OZ_SYS_C64 },
      { "Commodore - C64DTV", OZ_SYS_C64 },
      { "Magnavox - Odyssey2 / Philips Videopac+", OZ_SYS_ODYSSEY },
      { "Microsoft - MSX/MSX2/MSX2+/turbo R", OZ_SYS_MSX },
      { "Microsoft - Xbox / Sega Chihiro", OZ_SYS_XBOX },
      { "NEC - PC Engine / CD", OZ_SYS_PCE },
      { "NEC - PC Engine / SuperGrafx / CD", OZ_SYS_PCE },
      { "NEC - PC Engine / SuperGrafx / CD / LaserActive", OZ_SYS_PCE },
      { "Nintendo - 3DS", OZ_SYS_N3DS },
      { "Nintendo - DS", OZ_SYS_DS },
      { "Nintendo - Game Boy / Color", OZ_SYS_GB },
      { "Nintendo - Game Boy / Color / Advance", OZ_SYS_GBA },
      { "Nintendo - Game Boy / Color / Super Game Boy", OZ_SYS_GB },
      { "Nintendo - Game Boy/GBA/NDS", OZ_SYS_DS },
      { "Nintendo - GameCube / Wii", OZ_SYS_GC },
      { "Nintendo - GameCube / Wii / Game Boy Advance", OZ_SYS_GC },
      { "Nintendo - NES / Famicom", OZ_SYS_NES },
      { "Nintendo - SNES / Famicom", OZ_SYS_SNES },
      { "Nintendo - SNES / SFC", OZ_SYS_SNES },
      { "Nintendo - SNES / SFC / Game Boy / Color", OZ_SYS_SNES },
      { "Nintendo - SNES / SFC / SGB / GB / GBC", OZ_SYS_SNES },
      { "SNK - Neo Geo AES/MVS/CD/CDZ", OZ_SYS_NEOGEO },
      { "SNK - Neo Geo Pocket / Color", OZ_SYS_NGPC },
      { "Sega - Dreamcast/Naomi", OZ_SYS_DC },
      { "Sega - MD/CD", OZ_SYS_GENESIS },
      { "Sega - MS/GG", OZ_SYS_SMS },
      { "Sega - MS/GG/MD/CD", OZ_SYS_GENESIS },
      { "Sega - MS/GG/MD/CD/32X", OZ_SYS_GENESIS },
      { "Sega - MS/GG/SG-1000", OZ_SYS_SMS },
      { "Sega - Master System", OZ_SYS_SMS },
      { "Sega - Saturn/ST-V", OZ_SYS_SATURN },
      { "Arcade", OZ_SYS_ARCADE },
      { "IBM PC compatible", OZ_SYS_IBMPC },
      { "Apple II", OZ_SYS_APPLE2 },
      { "Arduboy", OZ_SYS_ARDUBOY },
      { "EPOCH/YENO Super Cassette Vision", OZ_SYS_SCV },
      { "Funtech - Super A'Can", OZ_SYS_ACAN },
      { "NEC - PC-88 series", OZ_SYS_PC88 },
      { "Philips - CDi", OZ_SYS_CDI },
      { "Commodore - C128", OZ_SYS_C128 },
      { "Commodore - CBM-II 6x0/7x0", OZ_SYS_CBM },
      { "Commodore - CBM-II 5x0", OZ_SYS_CBM },
      { "Mattel Intellivision", OZ_SYS_INTELLIVISION },
      { "mGBA Splitscreen", OZ_SYS_GBA },
      { "MSX/SVI/ColecoVision/SG-1000", OZ_SYS_MSX },
      { "ColecoVision/CreatiVision/My Vision", OZ_SYS_COLECO },
      { "Quake III: Arena", OZ_SYS_Q3 },
      { "Quake II - Ground Zero", OZ_SYS_Q2 },
      { "Quake II - The Reckoning", OZ_SYS_Q2 },
      { "Quake II - Zaero", OZ_SYS_Q2 },
   };
   char platform[128];
   const char *suffix;
   size_t len;
   unsigned i;
   if (!display || !*display)
      return OZONE_SHAPE_LAST;
   suffix = strstr(display, " (");
   len = suffix ? (size_t)(suffix - display) : strlen(display);
   if (!len || len >= sizeof(platform))
      return OZONE_SHAPE_LAST;
   memcpy(platform, display, len);
   platform[len] = '\0';
   for (i = 0; i < ARRAY_SIZE(groups); i++)
      if (string_is_equal_noncase(platform, groups[i].name))
         return groups[i].shape;
   return ozone_system_shape(platform);
}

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
      case OZ_SYS_CPC:
      case OZ_SYS_A800:
      case OZ_SYS_ST:
      case OZ_SYS_C64:
      case OZ_SYS_VIC20:
      case OZ_SYS_MSX:
      case OZ_SYS_MSX2:
      case OZ_SYS_ZX:
      {
         bool commodore = icon == OZ_SYS_C64 || icon == OZ_SYS_VIC20;
         double edge = icon == OZ_SYS_ST || icon == OZ_SYS_CPC ? 45 : 57;
         double step = (edge - 7) / 11;
         OZ_BOX(32,32,28,commodore ? 17 : 19,commodore ? 5 : 2,false);
         OZ_BOX(32,22,28,.8,0,true);
         OZ_BOX(13,18.5,5,.9,.6,true);
         if (icon == OZ_SYS_A800 || icon == OZ_SYS_ST || icon == OZ_SYS_MSX2)
            for (i = 0; i < 10; i++)
               OZ_BOX(31+i*2.6,18.5,.65,2,.4,true);
         if (icon == OZ_SYS_VIC20)
            OZ_BOX(32,18,6,1,1,true);
         if (icon == OZ_SYS_VIC20 || icon == OZ_SYS_ZX)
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
         if (edge < 57)
            for (i = 0; i < 12; i++)
               OZ_BOX(48+(i%3)*4,27+(i/3)*5,1.45,1.95,.5,true);
         if (icon == OZ_SYS_MSX || icon == OZ_SYS_MSX2)
            ozone_system_dpad(p,52,44,3);
         break;
      }
      case OZ_SYS_GB:
      case OZ_SYS_GBC:
      case OZ_SYS_MINI:
      case OZ_SYS_SUPERVISION:
      {
         bool wide = icon == OZ_SYS_SUPERVISION;
         OZ_BOX(32,36,15,24,icon == OZ_SYS_GB ? 4 : 9,false);
         OZ_BOX(32,20,wide ? 18 : 15,16,3,false);
         OZ_BOX(32,20,wide ? 13 : 11,11,1.5,true);
         ozone_system_dpad(p,24,43,4.4);
         OZ_DISC(36.5,44,2.1,true);
         OZ_DISC(42,41,2.1,true);
         OZ_BOX(29,51,2,.85,.85,true);
         OZ_BOX(35,51,2,.85,.85,true);
         if (icon == OZ_SYS_GBC)
            OZ_BOX(32,34,4,1,1,true);
         if (icon == OZ_SYS_MINI)
            OZ_DISC(32,34,2,true);
         else
            for (i = 0; i < 4; i++)
               OZ_BOX(36+i*2,56-i*.65,.55,1.35,.5,true);
         break;
      }
      case OZ_SYS_DS:
      case OZ_SYS_DSI:
         for (i = 0; i < 2; i++)
         {
            double y = 18.5+27*i;
            OZ_BOX(32,y,23,12.8,2.6,false);
            OZ_BOX(32,y,13.4,10,1,true);
         }
         if (icon == OZ_SYS_DSI)
            OZ_DISC(32,7.1,1,true);
         for (i = 0; i < 3; i++)
         {
            OZ_BOX(14,16+i*2.5,1.6,.6,.5,true);
            OZ_BOX(50,16+i*2.5,1.6,.6,.5,true);
         }
         ozone_system_dpad(p,14,44,3.8);
         ozone_system_buttons(p,50,44,3);
         break;
      case OZ_SYS_PSP:
      case OZ_SYS_PSP_PSN:
      case OZ_SYS_GG:
      case OZ_SYS_GBA:
      case OZ_SYS_NGP:
      case OZ_SYS_NGPC:
      case OZ_SYS_WS:
      case OZ_SYS_WSC:
      case OZ_SYS_LYNX:
      case OZ_SYS_WIIU:
      {
         bool psp = icon == OZ_SYS_PSP || icon == OZ_SYS_PSP_PSN;
         bool swan = icon == OZ_SYS_WS || icon == OZ_SYS_WSC;
         bool pocket = icon == OZ_SYS_NGP || icon == OZ_SYS_NGPC;
         double h = psp ? 14 : icon == OZ_SYS_WIIU ? 20 : 17;
         double w = psp || icon == OZ_SYS_WIIU ? 17 : pocket ? 12 : 14;
         if (icon == OZ_SYS_GBA)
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
         if (pocket || icon == OZ_SYS_WIIU || psp)
            ozone_system_stick(p,10,psp ? 39 : icon == OZ_SYS_WIIU ? 23 : 32,psp ? 2 : 4);
         if (swan)
         {
            ozone_system_buttons(p,10,25,3.4);
            ozone_system_buttons(p,10,36,3.4);
         }
         else if (!pocket)
            ozone_system_dpad(p,psp ? 8.5 : 10,psp ? 30 : icon == OZ_SYS_WIIU ? 37 : 32,psp ? 3.6 : 4.5);
         if (psp || icon == OZ_SYS_WIIU)
            ozone_system_buttons(p,55,psp ? 30 : 37,3.6);
         else
         {
            OZ_DISC(51,34,2.1,true);
            OZ_DISC(56,30,2.1,true);
         }
         if (icon == OZ_SYS_WIIU)
            ozone_system_stick(p,54,23,4);
         if (icon == OZ_SYS_PSP_PSN)
         {
            static const ozone_point_t tri[] = {{28,23},{24,30},{32,30}};
            OZ_POLY(tri,false);
            OZ_DISC(37,27,3.35,false);
            OZ_BOX(28,35,3.1,3.1,.5,false);
            ozone_icon_stroke(p,35,33,39,37,1.2);
            ozone_icon_stroke(p,35,37,39,33,1.2);
         }
         if (icon == OZ_SYS_WSC || icon == OZ_SYS_NGPC)
            for (i = 0; i < 3; i++)
               OZ_DISC(49+i*3,21,1,true);
         if (icon == OZ_SYS_LYNX)
            OZ_BOX(10,21,4,1,1,true);
         if (icon == OZ_SYS_GG || icon == OZ_SYS_LYNX)
            for (i = 0; i < 5; i++)
               OZ_BOX(50+i*1.9,42,.55,2,.5,true);
         OZ_BOX(32,psp ? 44 : 46,3,.75,.75,true);
         break;
      }
      case OZ_SYS_FAMICOM:
      case OZ_SYS_FDS:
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
         if (icon == OZ_SYS_FDS)
         {
            OZ_BOX(41,24.5,12,1,.8,true);
            OZ_DISC(56,24.5,1.1,true);
         }
         break;
      }
      case OZ_SYS_SATELLAVIEW:
      case OZ_SYS_SUFAMI:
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
         if (icon == OZ_SYS_SUFAMI)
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
      case OZ_SYS_MEGACD:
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
      case OZ_SYS_NAOMI:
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
      case OZ_SYS_NEOGEO:
         OZ_BOX(32,32,29,17,1.6,false);
         OZ_DISC(19,30,7.5,true);
         OZ_DISC(19,30,3.5,false);
         for (i = 0; i < 4; i++)
            OZ_DISC(36+i*4.3,36-i*4,2.25,true);
         OZ_BOX(30,18,2,.75,.75,true);
         OZ_BOX(37,18,2,.75,.75,true);
         break;
      case OZ_SYS_PCECD:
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
      case OZ_SYS_PCFX:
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
      case OZ_SYS_JAGCD:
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
      case OZ_SYS_CD32:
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
      case OZ_SYS_DOS:
      case OZ_SYS_IBMPC:
         OZ_BOX(32,27,24,20,4,false);
         OZ_BOX(32,26,20,16,2,true);
         if (icon == OZ_SYS_DOS)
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
      case OZ_SYS_AMIGA:
      case OZ_SYS_APPLE2:
      case OZ_SYS_C128:
      case OZ_SYS_CBM:
      case OZ_SYS_PLUS4:
      case OZ_SYS_PC88:
      case OZ_SYS_PC98:
      {
         bool keypad = icon == OZ_SYS_AMIGA || icon == OZ_SYS_C128
                    || icon == OZ_SYS_CBM || icon == OZ_SYS_PC88;
         double step = keypad ? 3.5 : 4.65;
         double top = icon == OZ_SYS_CBM ? 10 : icon == OZ_SYS_C128 ? 12 : 16;
         double bottom = icon == OZ_SYS_CBM ? 54 : icon == OZ_SYS_C128 ? 52 : 48;
         double start = bottom - 20;
         OZ_BOX(32,32,29,(bottom-top)*.5,2.4,false);
         if (icon == OZ_SYS_CBM)
         {
            for (i = 0; i < 20; i++)
               OZ_BOX(9+i*2.4,17,.6,4,.5,true);
            OZ_BOX(32,24,29,.8,0,true);
         }
         else if (icon == OZ_SYS_AMIGA || icon == OZ_SYS_C128)
         {
            for (i = 0; i < 3; i++)
               OZ_BOX(32,top+2.6+i*2.3,25,.6,.4,true);
            if (icon == OZ_SYS_C128)
               OZ_BOX(53,24,5,1.1,.5,true);
         }
         else if (icon == OZ_SYS_PLUS4)
         {
            OZ_BOX(32,22,25,2.5,1,true);
            OZ_BOX(19,22,10,.75,.5,false);
         }
         else if (icon == OZ_SYS_PC88 || icon == OZ_SYS_PC98)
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
      case OZ_SYS_PET:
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
      case OZ_SYS_CV:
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
      case OZ_SYS_SCV:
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
      case OZ_SYS_POCKETSTATION:
         ozone_icon_box(p,32,32,18,28,18,16,false);
         OZ_BOX(32,21,13,10,3,true);
         OZ_BOX(32,8,4,1.1,.8,true);
         OZ_BOX(32,34,18,.75,0,true);
         ozone_system_buttons(p,26,43,5.3);
         OZ_DISC(43,43,3,true);
         OZ_BOX(32,55,5,.9,.8,true);
         break;
      case OZ_SYS_ARDUBOY:
         OZ_BOX(32,32,17,27,2,false);
         OZ_BOX(32,17,11,7.5,.7,true);
         OZ_BOX(32,26,6,.75,.4,true);
         ozone_system_dpad(p,24,38,5.3);
         OZ_DISC(37,40,2.5,true);
         OZ_DISC(43,37,2.5,true);
         for (i = 0; i < 4; i++)
            OZ_DISC(18+28*(i%2),8+48*(i/2),1.25,true);
         break;
      case OZ_SYS_J2ME:
         OZ_BOX(32,32,14,28,4,false);
         OZ_BOX(32,8,4,1,1,true);
         OZ_BOX(32,21,10,9,.8,true);
         OZ_BOX(32,36,10,3,1,true);
         OZ_DISC(32,36,4.5,false);
         OZ_DISC(32,36,3,true);
         for (i = 0; i < 12; i++)
            OZ_BOX(25+7*(i%3),43+4.3*(i/3),2.7,1.45,.8,true);
         break;
      case OZ_SYS_PICO8:
         OZ_BOX(22,31,15,10,5,false);
         OZ_BOX(22,47,18,11,5,false);
         OZ_BOX(22,30,7,3.5,1,true);
         OZ_BOX(22,47,8,4,1,true);
         OZ_BOX(48,17,6,11,1,false);
         OZ_BOX(48,17,11,6,1,false);
         OZ_BOX(48,17,5,5,.6,true);
         break;
      case OZ_SYS_CDI:
      case OZ_SYS_ACAN:
      {
         static const ozone_point_t pad[] = {
            {32,17},{54,17},{62,23},{62,36},{62,45},{58,49},{53,49},
            {46,49},{45,42},{32,42},{19,42},{18,49},{11,49},
            {6,49},{2,45},{2,36},{2,23},{10,17},{32,17}};
         OZ_CONTOUR(pad,false,false);
         if (icon == OZ_SYS_ACAN)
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
      case OZ_SYS_CDTV:
         OZ_BOX(32,32,29,10,2,false);
         OZ_BOX(32,23,7,1.3,.5,true);
         ozone_system_dpad(p,10,33,3.6);
         for (i = 0; i < 9; i++)
            for (j = 0; j < 3; j++)
               OZ_BOX(17+3.4*i,30+j*3.6,1.05,.95,.25,true);
         OZ_DISC(51,36,2.2,true);
         OZ_DISC(57,36,2.2,true);
         break;
      case OZ_SYS_ONE:
      case OZ_SYS_SERIES:
      case OZ_SYS_PS3:
      case OZ_SYS_PS4:
      case OZ_SYS_PS5:
      {
         bool xbox = icon == OZ_SYS_ONE || icon == OZ_SYS_SERIES;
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
         if (icon == OZ_SYS_PS3)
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
            if (icon == OZ_SYS_SERIES)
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
            if (icon == OZ_SYS_PS3)
            {
               OZ_BOX(27,26,2,1,.4,true);
               OZ_BOX(37,26,2,1,.4,true);
            }
            else if (icon == OZ_SYS_PS4)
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
      case OZ_SYS_SWITCH:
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
      case OZ_SYS_VITA:
      case OZ_SYS_GP2X:
      case OZ_SYS_WATCH:
      {
         bool watch = icon == OZ_SYS_WATCH;
         bool vita = icon == OZ_SYS_VITA;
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
      case OZ_SYS_N3DS:
      case OZ_SYS_NEW3DS:
         OZ_BOX(32,18,24,13.2,3,false);
         OZ_BOX(32,46,24,13.2,3,false);
         OZ_BOX(32,18.5,18,10,1,true);
         OZ_BOX(32,45,13,10,1,true);
         OZ_DISC(32,6.7,.95,true);
         ozone_system_stick(p,13.5,40,3.7);
         ozone_system_dpad(p,14,51,3.6);
         ozone_system_buttons(p,50.5,45,3.6);
         if (icon == OZ_SYS_NEW3DS)
            OZ_DISC(48,37,1.9,true);
         OZ_BOX(32,57,3,.8,.8,true);
         for (i = 0; i < 3; i++)
         {
            OZ_DISC(11,15+i*3,.9,true);
            OZ_DISC(53,15+i*3,.9,true);
         }
         break;
      case OZ_SYS_VMU:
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
      case OZ_SYS_PSX:
      case OZ_SYS_PS2:
      case OZ_SYS_XBOX:
      case OZ_SYS_X360:
      case OZ_SYS_DC:
      case OZ_SYS_GC:
      {
         bool sony = icon == OZ_SYS_PSX || icon == OZ_SYS_PS2;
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
            if (icon == OZ_SYS_GC)
            {
               OZ_DISC(47,28,3.8,true);
               OZ_DISC(40.5,31,2,true);
               OZ_BOX(47,22,3.3,1.35,1.3,true);
               OZ_BOX(53,27,1.35,3.3,1.3,true);
            }
            else
               ozone_system_buttons(p,49,28,5);
            OZ_DISC(32,27,icon == OZ_SYS_XBOX ? 5 : 2.4,true);
         }
         if (icon != OZ_SYS_PSX)
         {
            OZ_DISC(24,38,6,false);
            if (sony)
               ozone_system_stick(p,24,38,4.3);
            else
               ozone_system_dpad(p,24,38,4);
            if (icon != OZ_SYS_DC)
            {
               OZ_DISC(40,38,6,false);
               ozone_system_stick(p,40,38,4.3);
            }
            else
               OZ_BOX(32,19,6,6,1,false);
            if (icon == OZ_SYS_DC)
               OZ_BOX(32,20,4.5,4,1,true);
         }
         break;
      }
      case OZ_SYS_GENESIS:
      case OZ_SYS_S32X:
      case OZ_SYS_SATURN:
      case OZ_SYS_NEOCD:
      case OZ_SYS_THREE_DO:
      case OZ_SYS_SNES:
      case OZ_SYS_JAGUAR:
      {
         static const ozone_point_t pad[] = {
            {32,13},{50,13},{62,21},{62,33},{62,44},{55,51},{49,51},
            {42,51},{44,41},{32,41},{20,41},{22,51},{15,51},
            {9,51},{2,44},{2,33},{2,21},{14,13},{32,13}};
         static const ozone_point_t saturn[] = {
            {32,18},{44,18},{52,3},{61,39},{63,49},{55,54},{48,50},
            {43,47},{38,41},{32,41},{26,41},{21,47},{16,50},
            {9,54},{1,49},{3,39},{12,3},{20,18},{32,18}};
         if (icon == OZ_SYS_SNES || icon == OZ_SYS_THREE_DO || icon == OZ_SYS_NEOCD)
            OZ_BOX(32,32,30,icon == OZ_SYS_THREE_DO ? 14 : 17,14,false);
         else if (icon == OZ_SYS_SATURN)
            OZ_CONTOUR(saturn,false,false);
         else
            OZ_CONTOUR(pad,false,false);
         if (icon == OZ_SYS_NEOCD)
            ozone_system_stick(p,16,31,6);
         else
            ozone_system_dpad(p,16,32,5.4);
         OZ_BOX(32,29,2.6,.95,.9,true);
         if (icon == OZ_SYS_SNES)
         {
            ozone_system_buttons(p,48,32,6);
            OZ_BOX(32,34,2.6,.95,.9,true);
         }
         else if (icon == OZ_SYS_NEOCD)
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
               if (icon == OZ_SYS_SATURN || icon == OZ_SYS_S32X)
                  OZ_DISC(39+i*6.8,29-i*2.7,2.05,true);
            }
         if (icon == OZ_SYS_JAGUAR)
         {
            OZ_BOX(32,45,10,11,3,false);
            for (i = 0; i < 12; i++)
               OZ_BOX(27+i%3*5,38+i/3*4,1.7,1.3,.5,true);
         }
         break;
      }
      case OZ_SYS_N64:
      case OZ_SYS_DD:
      case OZ_SYS_VB:
         OZ_BOX(32,25,28,11,10,false);
         for (i = 0; i < 2; i++)
            ozone_icon_box(p,12+40*i,34,8,19,8,17,false);
         ozone_system_dpad(p,13,26,5);
         if (icon == OZ_SYS_VB)
            ozone_system_dpad(p,51,26,5);
         else
         {
            OZ_BOX(32,39,7,17,7,false);
            ozone_system_stick(p,32,35,4.6);
            ozone_system_buttons(p,51,24,4);
            OZ_DISC(42,30,2.1,true);
            OZ_DISC(46,34,2.1,true);
         }
         OZ_DISC(32,23,2.2,true);
         if (icon == OZ_SYS_DD)
            OZ_BOX(32,17,8,1,.8,true);
         break;
      case OZ_SYS_NES:
      case OZ_SYS_SMS:
      case OZ_SYS_SG1000:
      case OZ_SYS_PCE:
      case OZ_SYS_SGX:
      case OZ_SYS_A7800:
      case OZ_SYS_VECTREX:
         OZ_BOX(32,32,29,13,icon == OZ_SYS_NES ? 1.6 : 4,false);
         if (icon == OZ_SYS_SG1000 || icon == OZ_SYS_SMS)
            ozone_system_stick(p,16,32,8);
         ozone_system_dpad(p,16,32,5.6);
         if (icon == OZ_SYS_VECTREX)
            for (i = 0; i < 4; i++)
               OZ_DISC(34+6*i,36,2.3,true);
         else
         {
            OZ_DISC(44,34,3.35,true);
            OZ_DISC(54,34,3.35,true);
            if (icon == OZ_SYS_PCE || icon == OZ_SYS_SGX)
               for (i = 0; i < 2; i++)
                  OZ_BOX(44+10*i,25,1.45,3,.75,true);
            if (icon == OZ_SYS_SG1000 || icon == OZ_SYS_A7800)
               OZ_BOX(49,24,7,1.2,.9,true);
            if (icon != OZ_SYS_SMS)
               for (i = 0; i < 2; i++)
                  OZ_BOX(28+7*i,36,2.3,1,1,true);
            if (icon == OZ_SYS_NES || icon == OZ_SYS_SGX)
               for (i = 0; i < 3; i++)
                  OZ_BOX(31.5,22+i*3.4,6,1,.8,true);
         }
         break;
      case OZ_SYS_A5200:
      case OZ_SYS_COLECO:
      case OZ_SYS_INTELLIVISION:
      case OZ_SYS_WII:
      {
         bool remote = icon == OZ_SYS_WII;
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
            bool disc = icon == OZ_SYS_INTELLIVISION;
            ozone_system_stick(p,32,disc ? 47 : 17,9);
            for (i = 0; i < 12; i++)
               OZ_BOX(25+7*(i%3),(disc ? 11 : 33)+6*(i/3),2.6,2.1,1,true);
            if (icon == OZ_SYS_COLECO)
               OZ_BOX(18,25,2,5,1,false);
         }
         break;
      }
      case OZ_SYS_A2600:
      case OZ_SYS_ODYSSEY:
      case OZ_SYS_ARCADE:
         OZ_BOX(32,44,28,9,3,false);
         OZ_BOX(32,47,28,.9,0,true);
         OZ_BOX(19,27,3,11,1,false);
         if (icon == OZ_SYS_ARCADE)
            OZ_DISC(19,16,7,false);
         else
            OZ_BOX(19,20,5,10,3,false);
         OZ_BOX(19,37,8,1.4,1,true);
         for (i = 0; i < (icon == OZ_SYS_ARCADE ? 3u : 1u); i++)
            OZ_BOX(40+i*7,34,2.8,2,1,false);
         if (icon == OZ_SYS_ODYSSEY)
            OZ_BOX(43,41,9,1,1,true);
         break;
      case OZ_SYS_NAOMI2:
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
      case OZ_SYS_CANNONBALL:
         OZ_DISC(32,32,28,false);
         OZ_DISC(32,32,23,true);
         ozone_icon_stroke(p,7,28,32,35,3);
         ozone_icon_stroke(p,57,28,32,35,3);
         ozone_icon_stroke(p,32,35,32,57,3);
         ozone_system_stick(p,32,34,6);
         break;
      case OZ_SYS_Q2:
      case OZ_SYS_Q3:
         OZ_DISC(32,27,22,false);
         OZ_DISC(32,24,20,true);
         for (i = 0; i < (icon == OZ_SYS_Q2 ? 2u : 3u); i++)
         {
            double x = 32 + 9.0*i - (icon == OZ_SYS_Q2 ? 4.5 : 9);
            static const ozone_point_t spike[] = {{-4,23},{0,18},{4,23},{2,23},
               {2,46},{0,60},{-2,46},{-2,23}};
            ozone_system_offset(p,spike,ARRAY_SIZE(spike),x,false);
         }
         break;
      case OZ_SYS_DOOM:
      {
         static const ozone_point_t d[] = {{6,10},{38,10},{55,20},{55,42},
            {20,56},{20,20}};
         static const ozone_point_t inset[] = {{30,18},{45,25},{45,37},{30,44}};
         OZ_POLY(d,false);
         OZ_POLY(inset,true);
         break;
      }
      case OZ_SYS_WOLF:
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
#endif
