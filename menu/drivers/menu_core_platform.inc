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

/* Sorted by complete display name. Keep the compact platform IDs
 * separate from the pointers to avoid padding each entry. */
#define MENU_CORE_FAMILIES(X) \
   X("Anarch", F_TARGET) \
   X("Aquaplus - P/ECE (piece-emu)", F_POCKET) \
   X("BBKEmu (BBK Electronic Dictionary)", F_DICT) \
   X("Bennu Game Development", F_ENGINE) \
   X("Clydeware - GameTank (GameTank)", F_CART) \
   X("Color TV-Game Simulator", F_PONG) \
   X("Coolbar (CoolbarEmu)", JAVA) \
   X("Cruzes", F_PUZZLE) \
   X("Dingoo A320 / Gemei A330 (DingooEmu)", F_POCKET) \
   X("Duke Nukem 3D (EDuke32)", F_TARGET) \
   X("Elektronika - BK-0010/BK-0011(M)", F_KEYS) \
   X("Elektronika Inženjering - Galaksija (Galaksija)", F_KEYS) \
   X("Enterprise - 64/128 (ep128emu)", F_ENTERPRISE) \
   X("Eternal Computer", F_KEYS) \
   X("GAM4980", F_POCKET) \
   X("GameMaker (AnyGM)", F_ENGINE) \
   X("Gong", F_PONG) \
   X("HyperScan (HyperScanEmu)", AUDIO) \
   X("Infocom Z-Machine (MojoZork)", F_BOOK) \
   X("LavaX (LavaXEmu)", JAVA) \
   X("LowRes NX", F_CART) \
   X("MakeCode Arcade (unofficial)", F_CART) \
   X("McSoftServe", F_ENGINE) \
   X("MicroW8", F_CART) \
   X("Moonlight", F_NET) \
   X("MRP (MrpEmu)", JAVA) \
   X("Multi (jgenesis)", F_MULTI) \
   X("Multi (MESS 2015)", F_MULTI) \
   X("Multi (UME 2015)", F_MULTI) \
   X("Native32 (Native32Emu)", JAVA) \
   X("Nicai (NicaiEmu)", JAVA) \
   X("Nintendo - NES / FC / FDS / SNES / SFC / GB / GBC / GBA / NEC - PCE / PCE-CD / Sega - SMS / GG / Bandai - Wswan (MesenCE)", F_MULTI) \
   X("Oberon RISC Emulator", F_CPU) \
   X("Omicron", F_PUZZLE) \
   X("ONScripter", F_BOOK) \
   X("ONScripter Yuri", F_BOOK) \
   X("OpenBOR (AnyBOR)", F_ENGINE) \
   X("PascalPong", F_PONG) \
   X("Philips - P2000T (M2000)", F_KEYS) \
   X("Picocomputer 6502", F_KEYS) \
   X("PuzzleScript (pzretro)", F_ENGINE) \
   X("QEMU", F_CPU) \
   X("ROM Cleaner", F_ROM) \
   X("RVVM", F_CPU) \
   X("SAM Coupe (SimCoupe)", F_SAM) \
   X("SDLPAL", F_PAD) \
   X("SnowFish (SnowFishEmu)", JAVA) \
   X("SPMP8000 (SPMP8000Emu)", F_POCKET) \
   X("Star Trek: Voyager - Elite Force (vitaVoyager)", F_TARGET) \
   X("Super Bros War", F_PAD) \
   X("Syobon Action", F_PAD) \
   X("Test", F_BARS) \
   X("Test Core - 3D Engine", F_BARS) \
   X("Test Core - Advanced Test", F_BARS) \
   X("Test for netplay", F_NET) \
   X("Test RetroLuxury", F_BARS) \
   X("TestAudio Callback", F_AUDIO) \
   X("TestAudio NoCallback", F_AUDIO) \
   X("TestAudio Playback Wav", F_AUDIO) \
   X("TestGL", F_GPU) \
   X("TestGL (FF)", F_GPU) \
   X("TestGL ComputeShaders", F_GPU) \
   X("TestSW", F_BARS) \
   X("TestSW VRAM", F_BARS) \
   X("TestVulkan", F_GPU) \
   X("TestVulkan AsyncCompute", F_GPU) \
   X("The Powder Toy", F_PUZZLE) \
   X("Tyrian (OpenTyrian)", F_SHIP) \
   X("Uxn / Varvara (zuxn)", F_CART) \
   X("VaporSpec", F_CART) \
   X("VidTest", F_BARS) \
   X("Vircon32", F_CART) \
   X("VTech - V.Flash (FlashEm)", AUDIO) \
   X("VXP (VxpEmu)", JAVA) \
   X("WASM-4", F_CART) \
   X("Wenquxing (WQXEmu)", F_DICT)

static unsigned menu_core_family_id(const char *display)
{
   static const char *const names[] = {
#define MENU_FAMILY_NAME(name, id) name,
      MENU_CORE_FAMILIES(MENU_FAMILY_NAME)
#undef MENU_FAMILY_NAME
   };
   static const uint16_t ids[] = {
#define MENU_FAMILY_ID(name, id) MENU_PLATFORM_##id,
      MENU_CORE_FAMILIES(MENU_FAMILY_ID)
#undef MENU_FAMILY_ID
   };
   size_t lo = 0, hi = ARRAY_SIZE(names);
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int diff = menu_art_name_compare(display, (size_t)-1, names[mid]);
      if (!diff)
         return ids[mid];
      if (diff < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
   return MENU_PLATFORM_NONE;
}
#undef MENU_CORE_FAMILIES

const char *menu_core_family(const char *display)
{
   unsigned id = menu_core_family_id(display);
   /* Dot-Art and Monochrome use dedicated symbols for these families. */
   if (id == MENU_PLATFORM_JAVA)
      return "~core-PHONE";
   if (id == MENU_PLATFORM_AUDIO)
      return "~core-DISC";
   return menu_platform_names[id];
}

const char *const menu_platform_names[MENU_PLATFORM_COUNT] = {
   NULL,
#define MENU_PLATFORM_NAME(key, name) name,
   MENU_CORE_PLATFORMS(MENU_PLATFORM_NAME)
#undef MENU_PLATFORM_NAME
};

#define MENU_PLAYLIST_ALIASES(X) \
   X(ARCADE, "MAME") \
   X(ARCADE, "Arcade") \
   X(ARCADE, "FB Alpha - Arcade Games") \
   X(POCKETSTATION, "Sony - PlayStation (PocketStation)") \
   X(ST, "Atari - ST (Tapes)") \
   X(C64, "Commodore - 64 (PP)") \
   X(C64, "Commodore - 64 (Tapes)") \
   X(GP2X, "GamePark - GP2X (Digital)") \
   X(XBOX, "Microsoft - Xbox (Development Kit Hard Drives)") \
   X(X360, "Microsoft - Xbox 360 (Development Kit Hard Drives)") \
   X(X360, "Microsoft - Xbox 360 (Digital) (CDN)") \
   X(ONE, "Microsoft - Xbox One (Digital)") \
   X(GBA, "Nintendo - Game Boy Advance (e-Reader)") \
   X(GBA, "Nintendo - Game Boy Advance (Multiboot)") \
   X(GBA, "Nintendo - Game Boy Advance (Play-Yan)") \
   X(GBA, "Nintendo - Game Boy Advance (Video)") \
   X(NEW3DS, "Nintendo - New Nintendo 3DS (Digital) (Deprecated)") \
   X(N3DS, "Nintendo - Nintendo 3DS (Digital) (CDN)") \
   X(N3DS, "Nintendo - Nintendo 3DS (Digital) (Deprecated)") \
   X(N3DS, "Nintendo - Nintendo 3DS (Digital) (Dev ROMs)") \
   X(N3DS, "Nintendo - Nintendo 3DS (Digital) (Pre Install)") \
   X(N3DS, "Nintendo - Nintendo 3DS (Digital)") \
   X(N3DS, "Nintendo - Nintendo 3DS (DLC)") \
   X(N64, "Nintendo - Nintendo 64 (Mario no Photopi SmartMedia)") \
   X(DS, "Nintendo - Nintendo DS (Download Play) (BETA)") \
   X(DS, "Nintendo - Nintendo DS (Download Play)") \
   X(DSI, "Nintendo - Nintendo DSi (Digital) (CDN)") \
   X(DSI, "Nintendo - Nintendo DSi (Digital)") \
   X(DSI, "Nintendo - Nintendo DSi (DLC)") \
   X(WII, "Nintendo - Wii (Digital) (CDN)") \
   X(WII, "Nintendo - Wii (Digital)") \
   X(WIIU, "Nintendo - Wii U (Digital) (CDN) (Dev)") \
   X(WIIU, "Nintendo - Wii U (Digital) (CDN) (Lotcheck)") \
   X(WIIU, "Nintendo - Wii U (Digital) (CDN)") \
   X(WIIU, "Nintendo - Wii U (Digital)") \
   X(PSP, "Non Redump - Sony - PlayStation Portable") \
   X(ONE, "Non-Redump - Microsoft - Xbox One") \
   X(WIIU, "Non-Redump - Nintendo - Wii U") \
   X(WII, "Non-Redump - Nintendo - Wii") \
   X(DC, "Non-Redump - Sega - Dreamcast") \
   X(PS2, "Non-Redump - Sony - PlayStation 2") \
   X(PS3, "Non-Redump - Sony - PlayStation 3") \
   X(PSX, "Non-Redump - Sony - PlayStation") \
   X(VMU, "Sega - Dreamcast (Visual Memory Unit)") \
   X(PSX, "Sony - PlayStation (PS one Classics) (PSN)") \
   X(PS3, "Sony - PlayStation 3 (Development Kit Hard Drives) (Decrypted)") \
   X(PS3, "Sony - PlayStation 3 (DLC)") \
   X(PS3, "Sony - PlayStation 3 (Downloadable)") \
   X(PS3, "Sony - PlayStation 3 (PSN) (Content)") \
   X(PS3, "Sony - PlayStation 3 (PSN) (Updates)") \
   X(PS3, "Sony - PlayStation 3 (PSN)") \
   X(PSP, "Sony - PlayStation Portable (DLC)") \
   X(PSP_PSN, "Sony - PlayStation Portable (PSN) (Encrypted)") \
   X(PSP, "Sony - PlayStation Portable (PSX2PSP)") \
   X(PSP, "Sony - PlayStation Portable (UMD Music)") \
   X(PSP, "Sony - PlayStation Portable (UMD Video)") \
   X(VITA, "Sony - PlayStation Vita (DLC)") \
   X(VITA, "Sony - PlayStation Vita (PSN) (Content)") \
   X(VITA, "Sony - PlayStation Vita (PSN) (Updates)") \
   X(VITA, "Sony - PlayStation Vita (PSN)") \
   X(X360, "Unofficial - Microsoft - Xbox 360 (Title Updates)") \
   X(N3DS, "Unofficial - Nintendo - Nintendo 3DS (Digital) (Updates and DLC)") \
   X(WII, "Unofficial - Nintendo - Wii (Digital) (Deprecated)") \
   X(WII, "Unofficial - Nintendo - Wii (Digital) (Split DLC) (Deprecated)") \
   X(WIIU, "Unofficial - Nintendo - Wii U (Digital) (Deprecated)") \
   X(PS3, "Unofficial - Sony - PlayStation 3 (PSN) (Decrypted)") \
   X(PS4, "Unofficial - Sony - PlayStation 4 (PSN)") \
   X(PSP_PSN, "Unofficial - Sony - PlayStation Portable (PSN) (Decrypted)") \
   X(PSP, "Unofficial - Sony - PlayStation Portable (PSX2PSP)") \
   X(PSP, "Unofficial - Sony - PlayStation Portable (UMD Music)") \
   X(PSP, "Unofficial - Sony - PlayStation Portable (UMD Video)") \
   X(PSP, "Unofficial - Sony - PlayStation Portable") \
   X(VITA, "Unofficial - Sony - PlayStation Vita (PSN) (Decrypted)") \
   X(VITA, "Unofficial - Sony - PlayStation Vita") \
   X(A800, "Atari - 800") \
   X(C64, "Commodore - C64") \
   X(GENESIS, "Sega - Genesis") \
   X(GENESIS, "Sega - Mega Drive") \
   X(THREE_DO, "Panasonic - 3DO Interactive Multiplayer")

const struct menu_system_icon menu_system_icons[] = {
#define MENU_SYSTEM_ENTRY(key, name) { name, MENU_PLATFORM_##key },
   MENU_CORE_PLATFORMS(MENU_SYSTEM_ENTRY)
   MENU_PLAYLIST_ALIASES(MENU_SYSTEM_ENTRY)
#undef MENU_SYSTEM_ENTRY
};

/* Keep lengths in the same order as the canonical names and aliases. */
static const uint8_t menu_system_lengths[] = {
#define MENU_SYSTEM_LENGTH(key, name) sizeof(name) - 1,
   MENU_CORE_PLATFORMS(MENU_SYSTEM_LENGTH)
   MENU_PLAYLIST_ALIASES(MENU_SYSTEM_LENGTH)
#undef MENU_SYSTEM_LENGTH
};
#undef MENU_PLAYLIST_ALIASES

const size_t menu_system_icon_count = ARRAY_SIZE(menu_system_icons);

/* Search the compact length table before touching the name strings. */
unsigned menu_system_platform_span(const char *name, size_t len)
{
   const uint8_t *p = menu_system_lengths;
   const uint8_t *end = p + sizeof(menu_system_lengths);
   if (!name || !len || len > UINT8_MAX)
      return MENU_PLATFORM_NONE;
   while ((p = (const uint8_t*)memchr(p, (int)len, end - p)) != NULL)
   {
      const struct menu_system_icon *icon = &menu_system_icons[p - menu_system_lengths];
      if (!menu_art_name_compare(name, len, icon->name))
         return icon->shape;
      p++;
   }
   return MENU_PLATFORM_NONE;
}

unsigned menu_system_platform(const char *name)
{
   return name ? menu_system_platform_span(name, strlen(name)) : MENU_PLATFORM_NONE;
}

/* Both installed and downloadable cores keep the info display name
 * in the row's alt string. Match the complete platform before the core
 * suffix, including known multi-system groups, never a partial prefix. */
static unsigned menu_core_platform_span(const char *display, size_t len)
{
   /* Sorted by display name, ahead of the playlist lookup. */
   static const struct menu_system_icon groups[] = {
      { "Amstrad - CPC/GX4000", MENU_PLATFORM_CPC },
      { "Apple II", MENU_PLATFORM_APPLE2 },
      { "Arduboy", MENU_PLATFORM_ARDUBOY },
      { "Atari - 400/800/600XL/800XL/130XE/5200", MENU_PLATFORM_A800 },
      { "Atari - 800", MENU_PLATFORM_A800 },
      { "Atari - ST / STE / TT / Falcon", MENU_PLATFORM_ST },
      { "Bandai - WonderSwan/Color", MENU_PLATFORM_WSC },
      { "CHIP-8/S-CHIP/XO-CHIP", MENU_PLATFORM_CHIP8 },
      { "Coleco - ColecoVision / ADAM", MENU_PLATFORM_COLECO },
      { "ColecoVision/CreatiVision/My Vision", MENU_PLATFORM_COLECO },
      { "Commodore - C128", MENU_PLATFORM_C128 },
      { "Commodore - C64", MENU_PLATFORM_C64 },
      { "Commodore - C64 SuperCPU", MENU_PLATFORM_C64 },
      { "Commodore - C64DTV", MENU_PLATFORM_C64 },
      { "Commodore - CBM-II 5x0", MENU_PLATFORM_CBM },
      { "Commodore - CBM-II 6x0/7x0", MENU_PLATFORM_CBM },
      { "Commodore - PLUS/4", MENU_PLATFORM_PLUS4 },
      { "Doom 3", MENU_PLATFORM_DOOM },
      { "Doom 3: Resurrection of Evil", MENU_PLATFORM_DOOM },
      { "EPOCH/YENO Super Cassette Vision", MENU_PLATFORM_SCV },
      { "Funtech - Super A'Can", MENU_PLATFORM_ACAN },
      { "Game Music Emu", MENU_PLATFORM_AUDIO },
      { "Handheld Electronic", MENU_PLATFORM_WATCH },
      { "IBM PC compatible", MENU_PLATFORM_IBMPC },
      { "Internet Radio", MENU_PLATFORM_AUDIO },
      { "Laserdisc arcade game", MENU_PLATFORM_ARCADE },
      { "Magnavox - Odyssey2 / Philips Videopac+", MENU_PLATFORM_ODYSSEY },
      { "Mattel Intellivision", MENU_PLATFORM_INTELLIVISION },
      { "mGBA Splitscreen", MENU_PLATFORM_GBA },
      { "Microsoft - MSX/MSX2/MSX2+/turbo R", MENU_PLATFORM_MSX },
      { "Microsoft - Xbox / Sega Chihiro", MENU_PLATFORM_XBOX },
      { "MPV", MENU_PLATFORM_VIDEO },
      { "MSX/SVI/ColecoVision/SG-1000", MENU_PLATFORM_MSX },
      { "NEC - PC Engine / CD", MENU_PLATFORM_PCE },
      { "NEC - PC Engine / SuperGrafx / CD", MENU_PLATFORM_PCE },
      { "NEC - PC Engine / SuperGrafx / CD / LaserActive", MENU_PLATFORM_PCE },
      { "NEC - PC-88 series", MENU_PLATFORM_PC88 },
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
      { "Panasonic - 3DO Interactive Multiplayer", MENU_PLATFORM_THREE_DO },
      { "Philips - CDi", MENU_PLATFORM_CDI },
      { "Philips CDi", MENU_PLATFORM_CDI },
      { "PocketCDG", MENU_PLATFORM_AUDIO },
      { "PSP RemotePlay", MENU_PLATFORM_PSP },
      { "Quake II - Ground Zero", MENU_PLATFORM_Q2 },
      { "Quake II - The Reckoning", MENU_PLATFORM_Q2 },
      { "Quake II - Zaero", MENU_PLATFORM_Q2 },
      { "Quake III: Arena", MENU_PLATFORM_Q3 },
      { "Sega - Dreamcast/Naomi", MENU_PLATFORM_DC },
      { "Sega - Genesis", MENU_PLATFORM_GENESIS },
      { "Sega - Hikaru / Gaelco", MENU_PLATFORM_ARCADE },
      { "Sega - Lindbergh", MENU_PLATFORM_ARCADE },
      { "Sega - Master System", MENU_PLATFORM_SMS },
      { "Sega - MD/CD", MENU_PLATFORM_GENESIS },
      { "Sega - Mega Drive", MENU_PLATFORM_GENESIS },
      { "Sega - Model 1", MENU_PLATFORM_ARCADE },
      { "Sega - Model 2", MENU_PLATFORM_ARCADE },
      { "Sega - Model 3", MENU_PLATFORM_ARCADE },
      { "Sega - MS/GG", MENU_PLATFORM_SMS },
      { "Sega - MS/GG/MD/CD", MENU_PLATFORM_GENESIS },
      { "Sega - MS/GG/MD/CD/32X", MENU_PLATFORM_GENESIS },
      { "Sega - MS/GG/SG-1000", MENU_PLATFORM_SMS },
      { "Sega - Saturn/ST-V", MENU_PLATFORM_SATURN },
      { "SNK - Neo Geo AES/MVS/CD/CDZ", MENU_PLATFORM_NEOGEO },
      { "SNK - Neo Geo Pocket / Color", MENU_PLATFORM_NGPC },
      { "VeMUlator", MENU_PLATFORM_VMU },
      { "Video Processor", MENU_PLATFORM_CAMERA }
   };
   size_t lo = 0, hi = ARRAY_SIZE(groups);
   if (!len || len >= 128)
      return MENU_PLATFORM_NONE;
   while (lo < hi)
   {
      size_t mid = lo + (hi - lo) / 2;
      int diff = menu_art_name_compare(display, len, groups[mid].name);
      if (!diff)
         return groups[mid].shape;
      if (diff < 0)
         hi = mid;
      else
         lo = mid + 1;
   }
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
      uint16_t id;
      uint16_t len;
   } fallback[] = {
#define MENU_FALLBACK(name, id) { name, MENU_PLATFORM_##id, sizeof(name) - 1 }
      MENU_FALLBACK("Mobile - J2ME", JAVA),
      MENU_FALLBACK("ScummVM", F_ENGINE),
      MENU_FALLBACK("ChaiLove", F_ENGINE),
      MENU_FALLBACK("Lutro", F_ENGINE),
      MENU_FALLBACK("RPG Maker", F_ENGINE),
      MENU_FALLBACK("TIC-80", F_CART),
      MENU_FALLBACK("Uzebox", F_CART),
      MENU_FALLBACK("Dungeon Crawl Stone Soup", F_BOOK),
      MENU_FALLBACK("2048", F_PUZZLE),
      MENU_FALLBACK("Minecraft", F_PUZZLE),
      MENU_FALLBACK("MrBoom", F_PUZZLE),
      MENU_FALLBACK("Dinothawr", F_PUZZLE),
      MENU_FALLBACK("Cave Story", F_PAD),
      MENU_FALLBACK("Flashback", F_PAD),
      MENU_FALLBACK("Tomb Raider", F_PAD),
      MENU_FALLBACK("Jump 'n Bump", F_PAD),
      MENU_FALLBACK("Rick Dangerous", F_PAD),
      MENU_FALLBACK("Libretro - Pad", F_PAD),
#undef MENU_FALLBACK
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
            || (len == fallback[i].len
               && !menu_art_name_compare(display, len, fallback[i].name)))
         return fallback[i].id;
   return menu_core_family_id(display);
}
