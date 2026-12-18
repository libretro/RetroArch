#!/usr/bin/env python3
"""Regenerate network/discord_icons.h from a retroarch-assets Git checkout."""

from pathlib import Path
import re
import subprocess
import sys

# Matching assets in the default Discord application (475456035851599874).
KEYS = {
    "2048": "2048",
    "Amstrad - CPC": "cpc",
    "Atari - 2600": "atari_2600",
    "Atari - 5200": "atari_5200",
    "Atari - 7800": "atari_7800",
    "Atari - Jaguar": "atari_jaguar",
    "Atari - Lynx": "atari_lynx",
    "Atari - ST": "atari_st",
    "Bandai - WonderSwan": "wonderswan",
    "CHIP-8": "chip_8",
    "Cave Story": "nxengine",
    "ChaiLove": "chailove",
    "Commodore - 64": "commodore_64",
    "Commodore - Amiga": "amiga",
    "Commodore - Plus-4": "commodore_plus_4",
    "Commodore - VIC-20": "commodore_vic_20",
    "DOOM": "doom",
    "DOS": "dos",
    "Dinothawr": "dinothawr",
    "FB Alpha - Arcade Games": "fb_alpha",
    "FB Alpha 2012 - Arcade Games": "fb_alpha",
    "FBNeo - Arcade Games": "fb_alpha",
    "GCE - Vectrex": "vectrex",
    "MAME": "mame",
    "MAME 2000": "mame",
    "MAME 2003": "mame",
    "MAME 2003 Midway": "mame",
    "MAME 2003-Plus": "mame",
    "MAME 2010": "mame",
    "MAME 2015": "mame",
    "MAME 2016": "mame",
    "Magnavox - Odyssey2": "odyssey2",
    "Mattel - Intellivision": "intellivision",
    "Microsoft - MSX": "msx",
    "Minecraft": "craft",
    "MrBoom": "bomberman",
    "NEC - PC Engine - TurboGrafx 16": "pc_engine",
    "NEC - PC-98": "pc_98",
    "NEC - PC-FX": "pc_fx",
    "Nintendo - Game Boy": "game_boy",
    "Nintendo - Game Boy Advance": "game_boy_advance",
    "Nintendo - GameCube": "gamecube",
    "Nintendo - Nintendo 3DS": "3ds",
    "Nintendo - Nintendo 64": "nintendo_64",
    "Nintendo - Nintendo DS": "nds",
    "Nintendo - Nintendo Entertainment System": "nes",
    "Nintendo - Pokemon Mini": "pokemini",
    "Nintendo - Super Nintendo Entertainment System": "super_nes",
    "Nintendo - Virtual Boy": "virtual_boy",
    "Quake": "quake_1",
    "Rick Dangerous": "xrick",
    "SNK - Neo Geo Pocket": "neo_geo_pocket",
    "ScummVM": "scummvm",
    "Sega - Dreamcast": "dreamcast",
    "Sega - Game Gear": "game_gear",
    "Sega - Master System - Mark III": "master_system",
    "Sega - Mega Drive - Genesis": "mega_drive",
    "Sega - Saturn": "sega_saturn",
    "Sharp - X68000": "sharp_x68000",
    "Sinclair - ZX 81": "zx81",
    "Sinclair - ZX Spectrum": "zx_spectrum",
    "Sony - PlayStation": "playstation",
    "Sony - PlayStation Portable": "playstation_portable",
    "The 3DO Company - 3DO": "3do",
    "Tomb Raider": "openlara",
    "Uzebox": "uzebox",
}

ALIASES = {
    "Nintendo - Nintendo Switch": "Nintendo - Switch",
    "Nintendo - Game Boy Advance (e-Cards)": "Nintendo - Game Boy Advance (e-Reader)",
    "MAME 2003 (Midway)": "MAME 2003 Midway",
    "J2ME": "Mobile - J2ME",
    "HyperScan": "Mattel - HyperScan",
}

# Searched in order; earlier themes win.
THEMES = ["monochrome", "automatic", "daite", "dot-art", "flatui",
          "flatux", "pixel", "retrosystem", "systematic"]


def menu_aliases():
    # Keep manual scan aliases available in builds without a menu.
    menu = Path(__file__).resolve().parents[1] / "menu/drivers/pix16.c"
    match = re.search(r"pix16_aliases\s*\[\]\s*\[2\]\s*=\s*\{(.*?)\};",
                      menu.read_text(encoding="utf-8"), re.S)
    if not match:
        raise ValueError("Cannot find pix16_aliases in %s" % menu)
    pairs = re.findall(r'\{\s*"([^"]+)"\s*,\s*"([^"]+)"', match.group(1))
    if not pairs:
        raise ValueError("No playlist aliases found in %s" % menu)
    return pairs


def c_literal(s):
    for ch in s:
        if not (0x20 <= ord(ch) < 0x7f):
            raise ValueError("Non-ASCII or control character in %r" % s)
    return '"%s\\0"' % s.replace("\\", "\\\\").replace('"', '\\"')


def generate(repo):
    files = set(subprocess.check_output(
        ["git", "-C", repo, "ls-tree", "-r", "--name-only", "HEAD:xmb"],
        text=True).splitlines())
    icons = {}
    names = {}
    # Paired playlist and content icons distinguish systems from menu controls.
    for path in files:
        parts = path.split("/")
        if (len(parts) == 3 and parts[1] == "png"
                and path.endswith("-content.png") and parts[0] not in THEMES):
            raise ValueError("Unknown theme %s, add it to THEMES" % parts[0])
    for path in sorted(files, key=lambda p: (
            THEMES.index(p.split("/")[0]) if p.split("/")[0] in THEMES
            else len(THEMES), p)):
        parts = path.split("/")
        if len(parts) != 3 or parts[1] != "png" or not path.endswith("-content.png"):
            continue
        name = parts[2][:-len("-content.png")]
        if path[:-len("-content.png")] + ".png" not in files:
            continue
        icons.setdefault(name, parts[0])
        names.setdefault(name.lower(), (name, name))

    for alias, name in list(ALIASES.items()) + menu_aliases():
        names.setdefault(alias.lower(), (alias, name))

    blob = []
    offsets = {}

    def intern(s):
        if s not in offsets:
            offsets[s] = sum(len(b) + 1 for b in blob)
            blob.append(s)
        return offsets[s]

    rows = []
    for lower in sorted(names):
        key, name = names[lower]
        if name in KEYS:
            theme, stem = 0, KEYS[name]
        else:
            theme, stem = THEMES.index(icons[name]) + 1, name
        rows.append((intern(key), intern(stem), theme, lower))

    size = sum(len(b) + 1 for b in blob)
    if size > 0xffff:
        raise ValueError("String blob is %d bytes, over 64 KiB" % size)

    lines = [
        "/* Generated by tools/gen_discord_icons.py. Sorted by playlist name. */",
        "#ifndef RARCH_DISCORD_ICONS_H",
        "#define RARCH_DISCORD_ICONS_H",
        "",
        "/* Theme 0 is a Discord asset key; others are XMB theme directories. */",
        "static const char *const discord_icon_themes[] = {",
        "   \"\", " + ", ".join('"%s"' % t for t in THEMES),
        "};",
        "",
        "static const char discord_icon_blob[] =",
    ]
    lines += ["   " + c_literal(s) for s in blob]
    lines[-1] += ";"
    lines += [
        "",
        "struct discord_icon",
        "{",
        "   unsigned short key;",
        "   unsigned short stem;",
        "   unsigned char  theme;",
        "};",
        "",
        "static const struct discord_icon discord_icons[] = {",
    ]
    for key, stem, theme, lower in rows:
        lines.append("   { %5d, %5d, %d }, /* %s */" % (key, stem, theme, lower))
    lines += ["};", "", "#endif", ""]
    return "\n".join(lines)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("Usage: gen_discord_icons.py <retroarch-assets checkout>")
    header = Path(__file__).resolve().parents[1] / "network" / "discord_icons.h"
    header.write_bytes(generate(sys.argv[1]).encode("ascii"))
