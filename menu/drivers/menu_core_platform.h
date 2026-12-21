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

struct menu_system_icon
{
   const char *name;
   unsigned shape;
};

extern const char *const menu_platform_names[MENU_PLATFORM_COUNT];
extern const struct menu_system_icon menu_system_icons[];
extern const size_t menu_system_icon_count;

unsigned menu_system_platform(const char *name);
unsigned menu_system_platform_span(const char *name, size_t len);
unsigned menu_core_platform(const char *display);
unsigned menu_core_art_platform(const char *display);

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
