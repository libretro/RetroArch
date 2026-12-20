# Generated menu fonts

This optional Makefile.common build embeds a dictionary of hinted glyphs.
It reconstructs the selected TrueType subset in memory for the existing
rasterizer. The stock menu and OSD paths need no external font files at
runtime. Ordinary builds are unchanged.

## Build

Use an asset tree matching the target. Generation needs Python 3 and
fontTools (tested with 4.69.1). Pick the same OSD face the original build
loads. For example, on a local Windows installation that uses Consolas,

    python tools/generate_menu_fonts.py ../retroarch-assets ../recipes --osd C:/Windows/Fonts/consola.ttf

For CoreText-only Apple builds, use --builtin-osd to preserve the original
stroke OSD when no custom font is configured. This option also works with
STB stroke builds (HAVE_LANGEXTRA, except Wii U). It skips system font
discovery. A configured custom OSD font still wins.

Use --packaged-osd if the reference uses pkg/osd-font.ttf. That
face is always included for screensaver symbols. The OSD size still comes
from video_font_size. Supply a single TrueType face with glyf outlines.
Font collections and platform-specific font discovery are outside this mode.

Start from a clean build and append MENU_FONT_RECIPES=/absolute/path/to/recipes
to the usual make command. In an Apple Griffin target with 7-Zip enabled,
add the recipes directory to Header Search Paths and define
HAVE_GENERATED_MENU_FONTS=1 in Preprocessor Macros, preserving inherited
settings. Regenerate and clean rebuild after changes to
the assets, translations or options. Keep the generated header outside the
source tree. It contains font data. Check redistribution and modification
rights for every source and retain required notices. Do not distribute a
build containing system font data without permission.

## Visual Studio 2022

Pass /t:Rebuild and /p:MenuFontRecipes=C:\path\to\recipes to MSBuild
for the desktop solution. Use a clean rebuild when changing the recipe
directory or returning to ordinary builds. No generation runs inside
MSBuild. Run retroarch.exe --features to check the compiled result.
The Generated menu fonts line reports the four package source hashes
after reconstructing all faces. An older recipe reports unknown and a
failed reconstruction reports invalid.

## Scope and validation

The generator covers Ozone regular and bold, widgets, MaterialUI, eight
XMB theme fonts, five language fallbacks, the packaged OSD, and optionally
a separate default OSD. Pixel has no bundled XMB font. RGUI and Pix16 use
the nine original bitmap sheets. Custom paths, custom XMB themes and media
font attachments remain external choices. Native OS controls use their own
fonts. Regular installers still include font assets. See the Windows ARM64
packaging instructions for verified omission of redundant files.

Each face includes the intersection of its original character map with
the requested repertoire, plus dependencies. The repertoire includes
RetroArch translations, UI literals, Arabic presentation forms and
auto-hint reference characters. Use --extra file.txt to add UTF-8 titles,
filenames or subtitle text. Arbitrary external content can require omitted
characters. This is a glyph renderer, with no OpenType layout tables.
Matching the original depends on the same renderer, font version, face,
hinting settings and glyph coverage.

For validation compare captures against the file-backed build with the
same configuration, renderer and assets, removing the fonts from the
generated build's asset directory. Use reduced motion in Pix16 and the
PSP layout in XMB to avoid comparing different animation phases. Check
multiple OSD sizes and language changes. The decoder verifies each
reconstructed face against the generated subset checksum.
