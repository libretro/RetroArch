#ifndef MENU_CORE_ALIASES_H
#define MENU_CORE_ALIASES_H

#include <ctype.h>

static INLINE int menu_art_name_compare(const char *name, size_t len, const char *key)
{
   size_t i;
   for (i = 0; ; i++)
   {
      int ch = i < len ? (unsigned char)name[i] : 0;
      int diff = tolower(ch) - tolower((unsigned char)key[i]);
      if (diff || !ch)
         return diff;
   }
}

/* Playlist names shared by Dot-Art and Monochrome. Look up the
 * complete core display name before removing implementation suffixes. */
static INLINE const char *menu_core_playlist_alias(const char *display)
{
   static const struct
   {
      const char *display;
      const char *name;
   } aliases[] = {
      { "Arcade (FB Alpha 2012 CPS-1)", "Capcom - CP System I" },
      { "Arcade (FB Alpha 2012 CPS-2)", "Capcom - CP System II" },
      { "Arcade (FB Alpha 2012 CPS-3)", "Capcom - CP System III" },
      { "Arcade (FB Alpha 2012 Neo Geo)", "SNK - Neo Geo" },
      { "Arcade (FB Alpha 2012)", "FB Alpha 2012 - Arcade Games" },
      { "Arcade (FinalBurn Neo) (Neo-Geo)", "SNK - Neo Geo" },
      { "Arcade (HBMAME)", "MAME" },
      { "Arcade (MAME 2000)", "MAME 2000" },
      { "Arcade (MAME 2003 Midway)", "MAME 2003" },
      { "Arcade (MAME 2003)", "MAME 2003" },
      { "Arcade (MAME 2003-Plus)", "MAME 2003-Plus" },
      { "Arcade (MAME 2009)", "MAME" },
      { "Arcade (MAME 2010)", "MAME 2010" },
      { "Arcade (MAME 2015)", "MAME 2015" },
      { "Arcade (MAME 2016)", "MAME 2016" },
      { "Arcade (MAME)", "MAME" },
      { "Arcade (MAME/Arcade)", "MAME" },
      { "Arcadia 2001 / Interton VC 4000 (AmiArcadia)", "Emerson - Arcadia 2001" },
      { "Button Test", "Libretro - Pad" },
      { "Fairchild - ChannelF (FreeChaF)", "Fairchild - Channel F" },
      { "Handheld Electronic (GW)", "Handheld Electronic Game" },
      { "Java ME (SquirrelJME)", "Mobile - J2ME" },
      { "Lua Engine (Lutro)", "Lutro" },
      { "Mac II (minivmac)", "Apple - Macintosh" },
      { "Mega Duck / Cougar Boy (SameDuck)", "Welback - Mega-Duck" },
      { "Mr.Boom (Bomberman)", "MrBoom" },
      { "Multi (MAME/MESS)", "MAME" },
      { "My386", "IBM - PC and Compatibles" },
      { "Nokia - Symbian / N-Gage (EKA2L1)", "Nokia - N-Gage" },
      { "Palm OS (Mu)", "Mobile - Palm OS" },
      { "PC (PCem)", "IBM - PC and Compatibles" },
      { "Playdia (PlaydiaEmu)", "Bandai - Playdia" },
      { "RPG Maker 2000/2003 (EasyRPG)", "RPG Maker" },
      { "RPG Maker XP/VX/VX Ace (mkxp-z)", "RPG Maker" },
      { "Sharp X1 (X Millennium)", "Sharp - X1" },
      { "Thomson - MO/TO (Theodore)", "Thomson - MOTO" },
      { "VeMUlator", "Sega - Dreamcast (Visual Memory Unit)" },
      { "VirtualXT", "IBM - PC and Compatibles" },
      { "VM Labs - NUON (Nuance)", "VM-Labs - NUON" },
   };
   size_t len = strlen(display), lo = 0, hi = ARRAY_SIZE(aliases);
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int diff = menu_art_name_compare(display, len, aliases[mid].display);
      if (!diff)
         return aliases[mid].name;
      if (diff < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

static INLINE const char *menu_core_family(const char *display)
{
   static const struct
   {
      const char *display;
      const char *name;
   } aliases[] = {
      /* Sorted by display name. Keys select shared core families. */
      { "Anarch", "~core-TARGET" },
      { "Aquaplus - P/ECE (piece-emu)", "~core-POCKET" },
      { "BBKEmu (BBK Electronic Dictionary)", "~core-DICT" },
      { "Bennu Game Development", "~core-ENGINE" },
      { "Clydeware - GameTank (GameTank)", "~core-CART" },
      { "Color TV-Game Simulator", "~core-PONG" },
      { "Coolbar (CoolbarEmu)", "~core-PHONE" },
      { "Cruzes", "~core-PUZZLE" },
      { "Dingoo A320 / Gemei A330 (DingooEmu)", "~core-POCKET" },
      { "Duke Nukem 3D (EDuke32)", "~core-TARGET" },
      { "Elektronika - BK-0010/BK-0011(M)", "~core-KEYS" },
      { "Elektronika Inženjering - Galaksija (Galaksija)", "~core-KEYS" },
      { "Enterprise - 64/128 (ep128emu)", "~core-ENTERPRISE" },
      { "Eternal Computer", "~core-KEYS" },
      { "GAM4980", "~core-POCKET" },
      { "GameMaker (AnyGM)", "~core-ENGINE" },
      { "Gong", "~core-PONG" },
      { "HyperScan (HyperScanEmu)", "~core-DISC" },
      { "Infocom Z-Machine (MojoZork)", "~core-BOOK" },
      { "LavaX (LavaXEmu)", "~core-PHONE" },
      { "LowRes NX", "~core-CART" },
      { "MakeCode Arcade (unofficial)", "~core-CART" },
      { "McSoftServe", "~core-ENGINE" },
      { "MicroW8", "~core-CART" },
      { "Moonlight", "~core-NET" },
      { "MRP (MrpEmu)", "~core-PHONE" },
      { "Multi (jgenesis)", "~core-MULTI" },
      { "Multi (MESS 2015)", "~core-MULTI" },
      { "Multi (UME 2015)", "~core-MULTI" },
      { "Native32 (Native32Emu)", "~core-PHONE" },
      { "Nicai (NicaiEmu)", "~core-PHONE" },
      { "Nintendo - NES / FC / FDS / SNES / SFC / GB / GBC / GBA / NEC - PCE / PCE-CD / Sega - SMS / GG / Bandai - Wswan (MesenCE)", "~core-MULTI" },
      { "Oberon RISC Emulator", "~core-CPU" },
      { "Omicron", "~core-PUZZLE" },
      { "ONScripter", "~core-BOOK" },
      { "ONScripter Yuri", "~core-BOOK" },
      { "OpenBOR (AnyBOR)", "~core-ENGINE" },
      { "PascalPong", "~core-PONG" },
      { "Philips - P2000T (M2000)", "~core-KEYS" },
      { "Picocomputer 6502", "~core-KEYS" },
      { "PuzzleScript (pzretro)", "~core-ENGINE" },
      { "QEMU", "~core-CPU" },
      { "ROM Cleaner", "~core-ROM" },
      { "RVVM", "~core-CPU" },
      { "SAM Coupe (SimCoupe)", "~core-SAM" },
      { "SDLPAL", "~core-PAD" },
      { "SnowFish (SnowFishEmu)", "~core-PHONE" },
      { "SPMP8000 (SPMP8000Emu)", "~core-POCKET" },
      { "Star Trek: Voyager - Elite Force (vitaVoyager)", "~core-TARGET" },
      { "Super Bros War", "~core-PAD" },
      { "Syobon Action", "~core-PAD" },
      { "Test", "~core-BARS" },
      { "Test Core - 3D Engine", "~core-BARS" },
      { "Test Core - Advanced Test", "~core-BARS" },
      { "Test for netplay", "~core-NET" },
      { "Test RetroLuxury", "~core-BARS" },
      { "TestAudio Callback", "~core-AUDIO" },
      { "TestAudio NoCallback", "~core-AUDIO" },
      { "TestAudio Playback Wav", "~core-AUDIO" },
      { "TestGL", "~core-GPU" },
      { "TestGL (FF)", "~core-GPU" },
      { "TestGL ComputeShaders", "~core-GPU" },
      { "TestSW", "~core-BARS" },
      { "TestSW VRAM", "~core-BARS" },
      { "TestVulkan", "~core-GPU" },
      { "TestVulkan AsyncCompute", "~core-GPU" },
      { "The Powder Toy", "~core-PUZZLE" },
      { "Tyrian (OpenTyrian)", "~core-SHIP" },
      { "Uxn / Varvara (zuxn)", "~core-CART" },
      { "VaporSpec", "~core-CART" },
      { "VidTest", "~core-BARS" },
      { "Vircon32", "~core-CART" },
      { "VTech - V.Flash (FlashEm)", "~core-DISC" },
      { "VXP (VxpEmu)", "~core-PHONE" },
      { "WASM-4", "~core-CART" },
      { "Wenquxing (WQXEmu)", "~core-DICT" },
   };
   size_t len = strlen(display), lo = 0, hi = ARRAY_SIZE(aliases);
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int diff = menu_art_name_compare(display, len, aliases[mid].display);
      if (!diff)
         return aliases[mid].name;
      if (diff < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

#endif
