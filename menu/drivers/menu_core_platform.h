#ifndef MENU_CORE_PLATFORM_H
#define MENU_CORE_PLATFORM_H

#include <string.h>
#include "menu_core_aliases.h"

static INLINE bool menu_core_art_row(unsigned type)
{
   return type == FILE_TYPE_CORE || type == FILE_TYPE_DOWNLOAD_CORE
      || type == MENU_SETTING_ACTION_CORE_MANAGER_OPTIONS;
}

/* Canonical asset basenames. Only these literals reach the file loaders.
 * Zero is the ordinary driver fallback, including for unlabelled rows. */
#define MENU_CORE_PLATFORMS(X) \
   X(CPC, "Amstrad - CPC") \
   X(A2600, "Atari - 2600") \
   X(A5200, "Atari - 5200") \
   X(A7800, "Atari - 7800") \
   X(A800, "Atari - 8-bit Family") \
   X(JAGUAR, "Atari - Jaguar") \
   X(LYNX, "Atari - Lynx") \
   X(ST, "Atari - ST") \
   X(WSC, "Bandai - WonderSwan Color") \
   X(WS, "Bandai - WonderSwan") \
   X(CANNONBALL, "Cannonball") \
   X(COLECO, "Coleco - ColecoVision") \
   X(C64, "Commodore - 64") \
   X(VIC20, "Commodore - VIC-20") \
   X(DOOM, "DOOM") \
   X(ARCADE, "FBNeo - Arcade Games") \
   X(VECTREX, "GCE - Vectrex") \
   X(ODYSSEY, "Magnavox - Odyssey2") \
   X(INTELLIVISION, "Mattel - Intellivision") \
   X(MSX, "Microsoft - MSX") \
   X(MSX2, "Microsoft - MSX2") \
   X(X360, "Microsoft - Xbox 360") \
   X(XBOX, "Microsoft - Xbox") \
   X(PCE, "NEC - PC Engine - TurboGrafx 16") \
   X(SGX, "NEC - PC Engine SuperGrafx") \
   X(GBA, "Nintendo - Game Boy Advance") \
   X(GBC, "Nintendo - Game Boy Color") \
   X(GB, "Nintendo - Game Boy") \
   X(GC, "Nintendo - GameCube") \
   X(N64, "Nintendo - Nintendo 64") \
   X(DD, "Nintendo - Nintendo 64DD") \
   X(DS, "Nintendo - Nintendo DS") \
   X(DSI, "Nintendo - Nintendo DSi") \
   X(NES, "Nintendo - Nintendo Entertainment System") \
   X(MINI, "Nintendo - Pokemon Mini") \
   X(SNES, "Nintendo - Super Nintendo Entertainment System") \
   X(VB, "Nintendo - Virtual Boy") \
   X(WIIU, "Nintendo - Wii U") \
   X(WII, "Nintendo - Wii") \
   X(Q2, "Quake II") \
   X(Q3, "Quake III") \
   X(S32X, "Sega - 32X") \
   X(DC, "Sega - Dreamcast") \
   X(GG, "Sega - Game Gear") \
   X(SMS, "Sega - Master System - Mark III") \
   X(GENESIS, "Sega - Mega Drive - Genesis") \
   X(NAOMI2, "Sega - Naomi 2") \
   X(SATURN, "Sega - Saturn") \
   X(SG1000, "Sega - SG-1000") \
   X(ZX, "Sinclair - ZX Spectrum") \
   X(NEOCD, "SNK - Neo Geo CD") \
   X(NGPC, "SNK - Neo Geo Pocket Color") \
   X(NGP, "SNK - Neo Geo Pocket") \
   X(PS2, "Sony - PlayStation 2") \
   X(PSP_PSN, "Sony - PlayStation Portable (PSN)") \
   X(PSP, "Sony - PlayStation Portable") \
   X(PSX, "Sony - PlayStation") \
   X(THREE_DO, "The 3DO Company - 3DO") \
   X(SUPERVISION, "Watara - Supervision") \
   X(WOLF, "Wolfenstein 3D") \
   X(ONE, "Microsoft - Xbox One") \
   X(SERIES, "Microsoft - Xbox Series") \
   X(PS3, "Sony - PlayStation 3") \
   X(PS4, "Sony - PlayStation 4") \
   X(PS5, "Sony - PlayStation 5") \
   X(VITA, "Sony - PlayStation Vita") \
   X(SWITCH, "Nintendo - Switch") \
   X(N3DS, "Nintendo - Nintendo 3DS") \
   X(NEW3DS, "Nintendo - New Nintendo 3DS") \
   X(WATCH, "Nintendo - Game & Watch") \
   X(VMU, "Sega - VMU") \
   X(GP2X, "GamePark - GP2X") \
   X(FAMICOM, "Nintendo - Family Computer") \
   X(FDS, "Nintendo - Family Computer Disk System") \
   X(SATELLAVIEW, "Nintendo - Satellaview") \
   X(SUFAMI, "Nintendo - Sufami Turbo") \
   X(MEGACD, "Sega - Mega-CD - Sega CD") \
   X(NAOMI, "SEGA - NAOMI") \
   X(NEOGEO, "SNK - Neo Geo") \
   X(PCECD, "NEC - PC Engine CD - TurboGrafx-CD") \
   X(PCFX, "NEC - PC-FX") \
   X(JAGCD, "Atari - Jaguar CD") \
   X(CD32, "Commodore - CD32") \
   X(CDTV, "Commodore - CDTV") \
   X(DOS, "DOS") \
   X(IBMPC, "IBM - PC and Compatibles") \
   X(AMIGA, "Commodore - Amiga") \
   X(APPLE2, "Apple - II") \
   X(PC98, "NEC - PC-98") \
   X(PC88, "NEC - PC-88") \
   X(C128, "Commodore - 128") \
   X(CBM, "Commodore - CBM-II") \
   X(PET, "Commodore - PET") \
   X(PLUS4, "Commodore - Plus-4") \
   X(CV, "Epoch - Cassette Vision") \
   X(SCV, "Epoch - Super Cassette Vision") \
   X(POCKETSTATION, "Sony - PocketStation") \
   X(ARDUBOY, "Arduboy Inc - Arduboy") \
   X(J2ME, "Mobile - J2ME") \
   X(PICO8, "PICO-8") \
   X(CDI, "Philips - CD-i") \
   X(ACAN, "Funtech - Super Acan") \
   X(CPS1, "Capcom - CP System I") \
   X(CPS2, "Capcom - CP System II") \
   X(CPS3, "Capcom - CP System III") \
   X(VIDEO, "FFmpeg") \
   X(IMAGE, "Imageviewer") \
   X(AUDIO, "Redbook Audio Player") \
   X(CAMERA, "Video Capture Device") \
   X(X68K, "Sharp - X68000") \
   X(FMT, "Fujitsu - FM Towns") \
   X(PCW, "Amstrad - PCW") \
   X(MAC, "Mac II") \
   X(TI83, "Texas Instruments TI-83") \
   X(PALM, "Palm OS") \
   X(JAVA, "Java ME") \
   X(TAMA, "Bandai - Tamagotchi P1") \
   X(CHIP8, "CHIP-8") \
   X(Q1, "Quake") \
   X(BBC, "Acorn - BBC Micro") \
   X(ZX81, "Sinclair - ZX 81") \
   X(X16, "Commander X16") \
   X(F_BARS, "~core-BARS") \
   X(F_ENGINE, "~core-ENGINE") \
   X(F_PONG, "~core-PONG") \
   X(F_CPU, "~core-CPU") \
   X(F_GPU, "~core-GPU") \
   X(F_AUDIO, "~core-AUDIO") \
   X(F_MULTI, "~core-MULTI") \
   X(F_BOOK, "~core-BOOK") \
   X(F_NET, "~core-NET") \
   X(F_TARGET, "~core-TARGET") \
   X(F_SHIP, "~core-SHIP") \
   X(F_PUZZLE, "~core-PUZZLE") \
   X(F_ROM, "~core-ROM") \
   X(F_CART, "~core-CART") \
   X(F_DICT, "~core-DICT") \
   X(F_PAD, "~core-PAD") \
   X(F_POCKET, "~core-POCKET") \
   X(F_KEYS, "~core-KEYS") \
   X(F_SAM, "~core-SAM") \
   X(F_ENTERPRISE, "~core-ENTERPRISE") \
   X(GAMECOM, "Tiger - Game.com") \
   X(DUCK, "Welback - Mega-Duck") \
   X(NGAGE, "Nokia - N-Gage") \
   X(ARCADIA, "Emerson - Arcadia 2001") \
   X(CHANNELF, "Fairchild - Channel F") \
   X(PLAYDIA, "Bandai - Playdia") \
   X(NUON, "VM-Labs - NUON") \
   X(X1, "Sharp - X1") \
   X(MOTO, "Thomson - MOTO")

enum menu_platform_id
{
   MENU_PLATFORM_NONE,
#define MENU_PLATFORM_ID(key, name) MENU_PLATFORM_##key,
   MENU_CORE_PLATFORMS(MENU_PLATFORM_ID)
#undef MENU_PLATFORM_ID
   MENU_PLATFORM_COUNT
};

static const char *const menu_platform_names[] = {
   NULL,
#define MENU_PLATFORM_NAME(key, name) name,
   MENU_CORE_PLATFORMS(MENU_PLATFORM_NAME)
#undef MENU_PLATFORM_NAME
};

static const struct
{
   const char *name;
   unsigned shape;
} menu_system_icons[] = {
#define MENU_SYSTEM_ENTRY(key, name) { name, MENU_PLATFORM_##key },
   MENU_CORE_PLATFORMS(MENU_SYSTEM_ENTRY)
#undef MENU_SYSTEM_ENTRY
   { "MAME", MENU_PLATFORM_ARCADE },
   { "Arcade", MENU_PLATFORM_ARCADE },
   { "FB Alpha - Arcade Games", MENU_PLATFORM_ARCADE },
   { "Sony - PlayStation (PocketStation)", MENU_PLATFORM_POCKETSTATION },
   { "Atari - ST (Tapes)", MENU_PLATFORM_ST },
   { "Commodore - 64 (PP)", MENU_PLATFORM_C64 },
   { "Commodore - 64 (Tapes)", MENU_PLATFORM_C64 },
   { "GamePark - GP2X (Digital)", MENU_PLATFORM_GP2X },
   { "Microsoft - Xbox (Development Kit Hard Drives)", MENU_PLATFORM_XBOX },
   { "Microsoft - Xbox 360 (Development Kit Hard Drives)", MENU_PLATFORM_X360 },
   { "Microsoft - Xbox 360 (Digital) (CDN)", MENU_PLATFORM_X360 },
   { "Microsoft - Xbox One (Digital)", MENU_PLATFORM_ONE },
   { "Nintendo - Game Boy Advance (e-Reader)", MENU_PLATFORM_GBA },
   { "Nintendo - Game Boy Advance (Multiboot)", MENU_PLATFORM_GBA },
   { "Nintendo - Game Boy Advance (Play-Yan)", MENU_PLATFORM_GBA },
   { "Nintendo - Game Boy Advance (Video)", MENU_PLATFORM_GBA },
   { "Nintendo - New Nintendo 3DS (Digital) (Deprecated)", MENU_PLATFORM_NEW3DS },
   { "Nintendo - Nintendo 3DS (Digital) (CDN)", MENU_PLATFORM_N3DS },
   { "Nintendo - Nintendo 3DS (Digital) (Deprecated)", MENU_PLATFORM_N3DS },
   { "Nintendo - Nintendo 3DS (Digital) (Dev ROMs)", MENU_PLATFORM_N3DS },
   { "Nintendo - Nintendo 3DS (Digital) (Pre Install)", MENU_PLATFORM_N3DS },
   { "Nintendo - Nintendo 3DS (Digital)", MENU_PLATFORM_N3DS },
   { "Nintendo - Nintendo 3DS (DLC)", MENU_PLATFORM_N3DS },
   { "Nintendo - Nintendo 64 (Mario no Photopi SmartMedia)", MENU_PLATFORM_N64 },
   { "Nintendo - Nintendo DS (Download Play) (BETA)", MENU_PLATFORM_DS },
   { "Nintendo - Nintendo DS (Download Play)", MENU_PLATFORM_DS },
   { "Nintendo - Nintendo DSi (Digital) (CDN)", MENU_PLATFORM_DSI },
   { "Nintendo - Nintendo DSi (Digital)", MENU_PLATFORM_DSI },
   { "Nintendo - Nintendo DSi (DLC)", MENU_PLATFORM_DSI },
   { "Nintendo - Wii (Digital) (CDN)", MENU_PLATFORM_WII },
   { "Nintendo - Wii (Digital)", MENU_PLATFORM_WII },
   { "Nintendo - Wii U (Digital) (CDN) (Dev)", MENU_PLATFORM_WIIU },
   { "Nintendo - Wii U (Digital) (CDN) (Lotcheck)", MENU_PLATFORM_WIIU },
   { "Nintendo - Wii U (Digital) (CDN)", MENU_PLATFORM_WIIU },
   { "Nintendo - Wii U (Digital)", MENU_PLATFORM_WIIU },
   { "Non Redump - Sony - PlayStation Portable", MENU_PLATFORM_PSP },
   { "Non-Redump - Microsoft - Xbox One", MENU_PLATFORM_ONE },
   { "Non-Redump - Nintendo - Wii U", MENU_PLATFORM_WIIU },
   { "Non-Redump - Nintendo - Wii", MENU_PLATFORM_WII },
   { "Non-Redump - Sega - Dreamcast", MENU_PLATFORM_DC },
   { "Non-Redump - Sony - PlayStation 2", MENU_PLATFORM_PS2 },
   { "Non-Redump - Sony - PlayStation 3", MENU_PLATFORM_PS3 },
   { "Non-Redump - Sony - PlayStation", MENU_PLATFORM_PSX },
   { "Sega - Dreamcast (Visual Memory Unit)", MENU_PLATFORM_VMU },
   { "Sony - PlayStation (PS one Classics) (PSN)", MENU_PLATFORM_PSX },
   { "Sony - PlayStation 3 (Development Kit Hard Drives) (Decrypted)", MENU_PLATFORM_PS3 },
   { "Sony - PlayStation 3 (DLC)", MENU_PLATFORM_PS3 },
   { "Sony - PlayStation 3 (Downloadable)", MENU_PLATFORM_PS3 },
   { "Sony - PlayStation 3 (PSN) (Content)", MENU_PLATFORM_PS3 },
   { "Sony - PlayStation 3 (PSN) (Updates)", MENU_PLATFORM_PS3 },
   { "Sony - PlayStation 3 (PSN)", MENU_PLATFORM_PS3 },
   { "Sony - PlayStation Portable (DLC)", MENU_PLATFORM_PSP },
   { "Sony - PlayStation Portable (PSN) (Encrypted)", MENU_PLATFORM_PSP_PSN },
   { "Sony - PlayStation Portable (PSX2PSP)", MENU_PLATFORM_PSP },
   { "Sony - PlayStation Portable (UMD Music)", MENU_PLATFORM_PSP },
   { "Sony - PlayStation Portable (UMD Video)", MENU_PLATFORM_PSP },
   { "Sony - PlayStation Vita (DLC)", MENU_PLATFORM_VITA },
   { "Sony - PlayStation Vita (PSN) (Content)", MENU_PLATFORM_VITA },
   { "Sony - PlayStation Vita (PSN) (Updates)", MENU_PLATFORM_VITA },
   { "Sony - PlayStation Vita (PSN)", MENU_PLATFORM_VITA },
   { "Unofficial - Microsoft - Xbox 360 (Title Updates)", MENU_PLATFORM_X360 },
   { "Unofficial - Nintendo - Nintendo 3DS (Digital) (Updates and DLC)", MENU_PLATFORM_N3DS },
   { "Unofficial - Nintendo - Wii (Digital) (Deprecated)", MENU_PLATFORM_WII },
   { "Unofficial - Nintendo - Wii (Digital) (Split DLC) (Deprecated)", MENU_PLATFORM_WII },
   { "Unofficial - Nintendo - Wii U (Digital) (Deprecated)", MENU_PLATFORM_WIIU },
   { "Unofficial - Sony - PlayStation 3 (PSN) (Decrypted)", MENU_PLATFORM_PS3 },
   { "Unofficial - Sony - PlayStation 4 (PSN)", MENU_PLATFORM_PS4 },
   { "Unofficial - Sony - PlayStation Portable (PSN) (Decrypted)", MENU_PLATFORM_PSP_PSN },
   { "Unofficial - Sony - PlayStation Portable (PSX2PSP)", MENU_PLATFORM_PSP },
   { "Unofficial - Sony - PlayStation Portable (UMD Music)", MENU_PLATFORM_PSP },
   { "Unofficial - Sony - PlayStation Portable (UMD Video)", MENU_PLATFORM_PSP },
   { "Unofficial - Sony - PlayStation Portable", MENU_PLATFORM_PSP },
   { "Unofficial - Sony - PlayStation Vita (PSN) (Decrypted)", MENU_PLATFORM_VITA },
   { "Unofficial - Sony - PlayStation Vita", MENU_PLATFORM_VITA },
   { "Atari - 800", MENU_PLATFORM_A800 },
   { "Commodore - C64", MENU_PLATFORM_C64 },
   { "Sega - Genesis", MENU_PLATFORM_GENESIS },
   { "Sega - Mega Drive", MENU_PLATFORM_GENESIS },
   { "Panasonic - 3DO Interactive Multiplayer", MENU_PLATFORM_THREE_DO }
};

static unsigned menu_system_platform(const char *name)
{
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(menu_system_icons); i++)
      if (string_is_equal_noncase(name, menu_system_icons[i].name))
         return menu_system_icons[i].shape;
   return MENU_PLATFORM_NONE;
}

/* Both installed and downloadable cores keep the info display name
 * in the row's alt string. Match the complete platform before the core
 * suffix, including known multi-system groups, never a partial prefix. */
static INLINE unsigned menu_core_platform(const char *display)
{
   static const struct
   {
      const char *name;
      unsigned shape;
   } groups[] = {
      { "Amstrad - CPC/GX4000", MENU_PLATFORM_CPC },
      { "Atari - 400/800/600XL/800XL/130XE/5200", MENU_PLATFORM_A800 },
      { "Atari - ST / STE / TT / Falcon", MENU_PLATFORM_ST },
      { "Bandai - WonderSwan/Color", MENU_PLATFORM_WSC },
      { "Coleco - ColecoVision / ADAM", MENU_PLATFORM_COLECO },
      { "Commodore - C64 SuperCPU", MENU_PLATFORM_C64 },
      { "Commodore - C64DTV", MENU_PLATFORM_C64 },
      { "Magnavox - Odyssey2 / Philips Videopac+", MENU_PLATFORM_ODYSSEY },
      { "Microsoft - MSX/MSX2/MSX2+/turbo R", MENU_PLATFORM_MSX },
      { "Microsoft - Xbox / Sega Chihiro", MENU_PLATFORM_XBOX },
      { "NEC - PC Engine / CD", MENU_PLATFORM_PCE },
      { "NEC - PC Engine / SuperGrafx / CD", MENU_PLATFORM_PCE },
      { "NEC - PC Engine / SuperGrafx / CD / LaserActive", MENU_PLATFORM_PCE },
      { "Nintendo - 3DS", MENU_PLATFORM_N3DS },
      { "Nintendo - DS", MENU_PLATFORM_DS },
      { "Nintendo - Game Boy / Color", MENU_PLATFORM_GB },
      { "Nintendo - Game Boy / Color / Advance", MENU_PLATFORM_GBA },
      { "Nintendo - Game Boy / Color / Super Game Boy", MENU_PLATFORM_GB },
      { "Nintendo - Game Boy/GBA/NDS", MENU_PLATFORM_DS },
      { "Nintendo - GameCube / Wii", MENU_PLATFORM_GC },
      { "Nintendo - GameCube / Wii / Game Boy Advance", MENU_PLATFORM_GC },
      { "Nintendo - NES / Famicom", MENU_PLATFORM_NES },
      { "Nintendo - SNES / Famicom", MENU_PLATFORM_SNES },
      { "Nintendo - SNES / SFC", MENU_PLATFORM_SNES },
      { "Nintendo - SNES / SFC / Game Boy / Color", MENU_PLATFORM_SNES },
      { "Nintendo - SNES / SFC / SGB / GB / GBC", MENU_PLATFORM_SNES },
      { "SNK - Neo Geo AES/MVS/CD/CDZ", MENU_PLATFORM_NEOGEO },
      { "SNK - Neo Geo Pocket / Color", MENU_PLATFORM_NGPC },
      { "Sega - Dreamcast/Naomi", MENU_PLATFORM_DC },
      { "Sega - MD/CD", MENU_PLATFORM_GENESIS },
      { "Sega - MS/GG", MENU_PLATFORM_SMS },
      { "Sega - MS/GG/MD/CD", MENU_PLATFORM_GENESIS },
      { "Sega - MS/GG/MD/CD/32X", MENU_PLATFORM_GENESIS },
      { "Sega - MS/GG/SG-1000", MENU_PLATFORM_SMS },
      { "Sega - Master System", MENU_PLATFORM_SMS },
      { "Sega - Saturn/ST-V", MENU_PLATFORM_SATURN },
      { "Commodore - C64", MENU_PLATFORM_C64 },
      { "Sega - Genesis", MENU_PLATFORM_GENESIS },
      { "Sega - Mega Drive", MENU_PLATFORM_GENESIS },
      { "Atari - 800", MENU_PLATFORM_A800 },
      { "Panasonic - 3DO Interactive Multiplayer", MENU_PLATFORM_THREE_DO },
      { "MPV", MENU_PLATFORM_VIDEO },
      { "Game Music Emu", MENU_PLATFORM_AUDIO },
      { "Internet Radio", MENU_PLATFORM_AUDIO },
      { "PocketCDG", MENU_PLATFORM_AUDIO },
      { "Video Processor", MENU_PLATFORM_CAMERA },
      { "CHIP-8/S-CHIP/XO-CHIP", MENU_PLATFORM_CHIP8 },
      { "Commodore - PLUS/4", MENU_PLATFORM_PLUS4 },
      { "VeMUlator", MENU_PLATFORM_VMU },
      { "Philips CDi", MENU_PLATFORM_CDI },
      { "Handheld Electronic", MENU_PLATFORM_WATCH },
      { "PSP RemotePlay", MENU_PLATFORM_PSP },
      { "Sega - Model 1", MENU_PLATFORM_ARCADE },
      { "Sega - Model 2", MENU_PLATFORM_ARCADE },
      { "Sega - Model 3", MENU_PLATFORM_ARCADE },
      { "Sega - Lindbergh", MENU_PLATFORM_ARCADE },
      { "Sega - Hikaru / Gaelco", MENU_PLATFORM_ARCADE },
      { "Laserdisc arcade game", MENU_PLATFORM_ARCADE },
      { "Doom 3", MENU_PLATFORM_DOOM },
      { "Doom 3: Resurrection of Evil", MENU_PLATFORM_DOOM },
      { "IBM PC compatible", MENU_PLATFORM_IBMPC },
      { "Apple II", MENU_PLATFORM_APPLE2 },
      { "Arduboy", MENU_PLATFORM_ARDUBOY },
      { "EPOCH/YENO Super Cassette Vision", MENU_PLATFORM_SCV },
      { "Funtech - Super A'Can", MENU_PLATFORM_ACAN },
      { "NEC - PC-88 series", MENU_PLATFORM_PC88 },
      { "Philips - CDi", MENU_PLATFORM_CDI },
      { "Commodore - C128", MENU_PLATFORM_C128 },
      { "Commodore - CBM-II 6x0/7x0", MENU_PLATFORM_CBM },
      { "Commodore - CBM-II 5x0", MENU_PLATFORM_CBM },
      { "Mattel Intellivision", MENU_PLATFORM_INTELLIVISION },
      { "mGBA Splitscreen", MENU_PLATFORM_GBA },
      { "MSX/SVI/ColecoVision/SG-1000", MENU_PLATFORM_MSX },
      { "ColecoVision/CreatiVision/My Vision", MENU_PLATFORM_COLECO },
      { "Quake III: Arena", MENU_PLATFORM_Q3 },
      { "Quake II - Ground Zero", MENU_PLATFORM_Q2 },
      { "Quake II - The Reckoning", MENU_PLATFORM_Q2 },
      { "Quake II - Zaero", MENU_PLATFORM_Q2 },
   };
   char platform[128];
   const char *suffix;
   size_t len;
   unsigned i;
   if (!display || !*display)
      return MENU_PLATFORM_NONE;
   suffix = strstr(display, " (");
   len = suffix ? (size_t)(suffix - display) : strlen(display);
   if (!len || len >= sizeof(platform))
      return MENU_PLATFORM_NONE;
   memcpy(platform, display, len);
   platform[len] = '\0';
   for (i = 0; i < ARRAY_SIZE(groups); i++)
      if (string_is_equal_noncase(platform, groups[i].name))
         return groups[i].shape;
   return menu_system_platform(platform);
}

/* Resolve implementation-specific hardware first, then the platform
 * label. A family symbol is only used for a recognized core. */
static INLINE unsigned menu_core_art_platform(const char *display)
{
   static const struct
   {
      const char *name;
      unsigned id;
   } fallback[] = {
      { "Mobile - J2ME", MENU_PLATFORM_JAVA },
      { "ScummVM", MENU_PLATFORM_F_ENGINE },
      { "ChaiLove", MENU_PLATFORM_F_ENGINE },
      { "Lutro", MENU_PLATFORM_F_ENGINE },
      { "RPG Maker", MENU_PLATFORM_F_ENGINE },
      { "TIC-80", MENU_PLATFORM_F_CART },
      { "Uzebox", MENU_PLATFORM_F_CART },
      { "Dungeon Crawl Stone Soup", MENU_PLATFORM_F_BOOK },
      { "2048", MENU_PLATFORM_F_PUZZLE },
      { "Minecraft", MENU_PLATFORM_F_PUZZLE },
      { "MrBoom", MENU_PLATFORM_F_PUZZLE },
      { "Dinothawr", MENU_PLATFORM_F_PUZZLE },
      { "Cave Story", MENU_PLATFORM_F_PAD },
      { "Flashback", MENU_PLATFORM_F_PAD },
      { "Tomb Raider", MENU_PLATFORM_F_PAD },
      { "Jump 'n Bump", MENU_PLATFORM_F_PAD },
      { "Rick Dangerous", MENU_PLATFORM_F_PAD },
      { "Libretro - Pad", MENU_PLATFORM_F_PAD },
   };
   const char *suffix;
   size_t i, len;
   const char *name;
   unsigned id;
   if (!display || !*display)
      return MENU_PLATFORM_NONE;
   name = menu_core_playlist_alias(display);
   if (name && (id = menu_system_platform(name)) != MENU_PLATFORM_NONE)
      return id;
   id = menu_core_platform(display);
   if (id)
      return id;
   suffix = strstr(display, " (");
   len = suffix ? (size_t)(suffix - display) : strlen(display);
   for (i = 0; i < ARRAY_SIZE(fallback); i++)
      if ((name && string_is_equal_noncase(name, fallback[i].name))
            || !menu_art_name_compare(display, len, fallback[i].name))
         return fallback[i].id;
   name = menu_core_family(display);
   if (!name)
      return MENU_PLATFORM_NONE;
   if (string_is_equal_noncase(name, "~core-PHONE"))
      return MENU_PLATFORM_JAVA;
   if (string_is_equal_noncase(name, "~core-DISC"))
      return MENU_PLATFORM_AUDIO;
   return menu_system_platform(name);
}

enum menu_art_style
{
   MENU_ART_MONO,
   MENU_ART_SILVER,
   MENU_ART_MATERIAL,
   MENU_ART_FLAT,
   MENU_ART_HARDWARE,
   MENU_ART_SPRITE
};

#if defined(WIIU) || defined(VITA)
#define MENU_ART_SIZE 128
#else
#define MENU_ART_SIZE 256
#endif

/* Playlist-only IDs are for rendering, never platform cache indices. */
unsigned menu_playlist_icon_id(const char *name);
const uint32_t *menu_system_contour(unsigned id, unsigned *count);

void menu_mono_saturn(uint32_t *pixels, unsigned side);
void menu_system_finish_mask(uint32_t *pixels, unsigned id);
void menu_system_icon_render(uint32_t *pixels, unsigned id,
      enum menu_art_style style);

#endif
