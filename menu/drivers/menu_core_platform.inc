/* Shared by the menu drivers through menu_system_art.inc. */
/* Playlist names shared by Dot-Art and Monochrome. Look up the
 * complete core display name before removing implementation suffixes. */
const char *menu_core_playlist_alias(const char *display)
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
   size_t lo = 0, hi = ARRAY_SIZE(aliases);
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int diff = menu_art_name_compare(display, (size_t)-1, aliases[mid].display);
      if (!diff)
         return aliases[mid].name;
      if (diff < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

const char *menu_core_family(const char *display)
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
   size_t lo = 0, hi = ARRAY_SIZE(aliases);
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int diff = menu_art_name_compare(display, (size_t)-1, aliases[mid].display);
      if (!diff)
         return aliases[mid].name;
      if (diff < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return NULL;
}

const char *const menu_platform_names[MENU_PLATFORM_COUNT] = {
   NULL,
#define MENU_PLATFORM_NAME(key, name) name,
   MENU_CORE_PLATFORMS(MENU_PLATFORM_NAME)
#undef MENU_PLATFORM_NAME
};

const struct menu_system_icon menu_system_icons[] = {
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

const size_t menu_system_icon_count = ARRAY_SIZE(menu_system_icons);

/* Compare a whole playlist name or just the platform span of a core
 * display name. Reject different initials before comparing the rest. */
static unsigned menu_system_platform_span(const char *name, size_t len)
{
   size_t i;
   int first;
   if (!name || !*name || !len)
      return MENU_PLATFORM_NONE;
   first = tolower((unsigned char)*name);
   for (i = 0; i < ARRAY_SIZE(menu_system_icons); i++)
   {
      const char *key = menu_system_icons[i].name;
      if (first == tolower((unsigned char)*key)
            && !menu_art_name_compare(name + 1, len - 1, key + 1))
         return menu_system_icons[i].shape;
   }
   return MENU_PLATFORM_NONE;
}

unsigned menu_system_platform(const char *name)
{
   return menu_system_platform_span(name, (size_t)-1);
}

/* Both installed and downloadable cores keep the info display name
 * in the row's alt string. Match the complete platform before the core
 * suffix, including known multi-system groups, never a partial prefix. */
static unsigned menu_core_platform_span(const char *display, size_t len)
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
   unsigned i;
   int first;
   if (!len || len >= 128)
      return MENU_PLATFORM_NONE;
   first = tolower((unsigned char)*display);
   for (i = 0; i < ARRAY_SIZE(groups); i++)
      if (first == tolower((unsigned char)*groups[i].name)
            && !menu_art_name_compare(display + 1, len - 1, groups[i].name + 1))
         return groups[i].shape;
   return menu_system_platform_span(display, len);
}

static size_t menu_core_platform_length(const char *display)
{
   const char *suffix = strstr(display, " (");
   return suffix ? (size_t)(suffix - display) : strlen(display);
}

unsigned menu_core_platform(const char *display)
{
   if (!display || !*display)
      return MENU_PLATFORM_NONE;
   return menu_core_platform_span(display, menu_core_platform_length(display));
}

/* Resolve implementation-specific hardware first, then the platform
 * label. A family symbol is only used for a recognized core. */
unsigned menu_core_art_platform(const char *display)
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
   size_t i, len;
   const char *name;
   unsigned id;
   if (!display || !*display)
      return MENU_PLATFORM_NONE;
   name = menu_core_playlist_alias(display);
   if (name && (id = menu_system_platform(name)) != MENU_PLATFORM_NONE)
      return id;
   len = menu_core_platform_length(display);
   id = menu_core_platform_span(display, len);
   if (id)
      return id;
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
