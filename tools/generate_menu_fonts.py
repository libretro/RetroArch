#!/usr/bin/env python3
"""Build a local, lossless glyph dictionary for RetroArch's menu text.

Requires Python 3 and fontTools. Run explicitly, never as a normal build
step. Use an assets checkout matching the target and retain all applicable
font notices. Do not distribute system fonts without the requisite rights.
"""
import argparse
import ast
import hashlib
import io
import lzma
import re
from pathlib import Path
import struct
import zlib

from fontTools import subset
from fontTools.ttLib import TTFont
from fontTools.ttLib.tables.DefaultTable import DefaultTable

ROOT = Path(__file__).resolve().parents[1]
GROUPS = [
    ["ozone/regular.ttf", "ozone/bold.ttf"],
    ["glui/font.ttf", "xmb/daite/font.ttf", "xmb/dot-art/font.ttf",
     "xmb/monochrome/font.ttf"],
    ["xmb/flatui/font.ttf", "xmb/flatux/font.ttf"],
    ["xmb/automatic/font.ttf", "xmb/systematic/font.ttf"],
    ["xmb/retrosystem/font.ttf"],
    ["pkg/osd-font.ttf"],
]
GROUPS.extend([f"pkg/{name}.ttf"] for name in (
    "chinese-fallback-font", "ethiopic-fallback-font", "fallback-font",
    "korean-fallback-font", "thai-fallback-font"))
SHEETS = ["bitmap6x10_" + s + ".bin" for s in ("eng", "lse", "cyr", "grk")]
SHEETS += ["bitmap10x10_" + s + ".bin" for s in ("eng", "chn", "jpn", "kor", "rus")]


def characters():
    result = set(range(32, 127))
    for path in sorted((ROOT / "intl").glob("msg_hash_*.h")):
        text = path.read_text(encoding="utf-8")
        if "blob =\n{" in text:
            body = text.split("blob =\n{", 1)[1].split("};", 1)[0]
            text = "".join(ast.literal_eval("[" + body + "]")).encode("latin1").decode()
        elif path.name != "msg_hash_us.h":
            continue
        result.update(map(ord, text))
    if len(result) < 1000:
        raise ValueError("packed translations not found")
    # Keep contextual presentation forms and the reference glyphs used
    # by auto-hinting even when they are absent from translated strings.
    result.update(range(0xfb50, 0xfe00))
    result.update(range(0xfe70, 0xff00))
    result.update(int(s, 16) for s in HINT_REFERENCES.split())
    result.update(map(ord, "❄❅❆★✦✴✶✷✸✹●❋✽✻◉◆"))
    # Include UI literals outside the translation tables, including the
    # wide-glyph layout probes and escaped UTF-8 symbols.
    paths = [ROOT / "msg_hash.c", ROOT / "retroarch.c", ROOT / "runloop.c"]
    for directory in ("menu", "gfx"):
        paths.extend((ROOT / directory).rglob("*.[ch]"))
    for path in paths:
        text = path.read_text(encoding="utf-8", errors="replace")
        for literal in re.findall(r'"([^"\n]*)"', text):
            result.update(ord(c) for c in literal if ord(c) > 127)
            for seq in re.findall(r"(?:\\x[0-9a-fA-F]{2}){2,}", literal):
                raw = bytes.fromhex(seq.replace("\\x", ""))
                result.update(map(ord, raw.decode("utf-8", "ignore")))
    return {c for c in result if c >= 32}


HINT_REFERENCES = """
00b2 00b3 00b9 02b0 02b2 02b3 02b8 02e2 02e3 0392 0393 0394 0395 0396 0398
039e 039f 03a9 03b1 03b2 03b3 03b4 03b5 03b6 03b7 03b8 03b9 03bb 03bc 03be
03bf 03c0 03c1 03c3 03c4 03c6 03c7 03c8 03c9 0411 0412 0415 0417 041e 041f
0421 0428 042d 0435 0437 043d 043e 043f 0440 0441 0443 0444 0445 0448 0531
0532 0533 0534 0543 0544 0547 0548 054d 054f 0552 0555 0561 0562 0563 0565
0567 0568 056b 056c 056e 0570 0572 0573 0574 0575 0577 0578 057a 057d 057e
0580 0581 0582 0583 0585 0586 05d1 05d3 05d4 05d7 05d8 05da 05db 05dd 05df
05e1 05e3 05e5 05e6 05e7 0625 0627 062a 062b 062d 0637 0638 0640 0643 0644
07c0 07c9 07cb 07ce 07cf 07d0 07d2 07d6 07d8 07db 07dc 07df 07e0 07e1 07e5
0e01 0e0d 0e0e 0e0f 0e10 0e1a 0e1b 0e1d 0e1f 0e22 0e24 0e26 0e29 0e2d 0e2e
0e2f 0e32 0e40 0e41 0e42 0e43 0e44 0e45 0e50 0e51 0e53 0e87 0e8a 0e8d 0e94
0e96 0e9a 0e9b 0e9d 0e9f 0ea1 0ea2 0ea3 0ea5 0ea7 0ead 0eae 0eaf 0eb2 0ebd
0ec2 0ec3 0ec4 0ec6 0ed0 10a4 10a5 10a6 10a7 10a8 10aa 10ab 10b1 10b3 10b6
10b9 10ba 10bc 10d0 10d2 10d3 10d4 10d5 10d6 10d7 10d8 10db 10dd 10de 10df
10e1 10e2 10e3 10e4 10e5 10e6 10e7 10e8 10e9 10eb 10ec 10ee 1200 1203 1208
1210 121b 122a 1260 12cb 12d0 12d8 1328 1350 1401 1403 141e 1422 142a 144c
144e 146b 148d 14a1 14a2 14a3 14a7 14bb 14c0 14c2 14c4 14d1 14d3 14d5 14d7
14da 1506 1511 1542 1543 1544 1546 1646 1d31 1d34 1d38 1d3c 1d40 1d41 1d47
1d48 1d49 1d4d 1d4f 1d52 1d56 1d62 1d63 1d64 1d65 1d66 1d67 1d68 1d69 1d9c
1da0 1dbb 200d 2070 2071 2075 2077 2080 2081 2082 2083 2085 2087 2088 2090
2091 2092 2093 2095 2096 2097 2099 209a 209b 2c7c 2d01 2d02 2d03 2d04 2d05
2d06 2d07 2d08 2d0b 2d0c 2d0e 2d10 2d11 2d13 2d14 2d15 2d16 2d17 2d18 2d19
2d1b 2d1d 2d21 2d22 2d23 2d35 2d39 2d3c 2d4e 2d54 2d59 2d5b 2d5e 4e2a 4e3a
4e3b 4e8b 4e9b 4eba 4ed6 4ee5 4eec 4f60 4f86 4f8b 500b 5011 519b 5225 522b
5230 5236 524d 52a8 52d5 5373 540c 5417 5427 542c 5462 548c 54c1 54cd 55ce
56d7 56e0 5730 589e 5927 5979 5b78 5b83 5bf9 5c06 5c07 5c0d 5c31 5df2 5e08
5e2b 5e2d 5e74 5f97 60c5 60f3 610f 613f 6211 6216 6307 6536 653f 65ad 65af
65b0 65b7 65e2 65f6 660e 661f 662f 6642 666f 6700 6703 6709 671d 671f 6765
6784 6837 6a23 6c11 6c92 6ca1 70ba 7136 7167 7269 7279 73b0 73fe 7403 7406
751f 7528 7530 7576 770b 773c 7740 786e 79cd 7b2c 7d93 7f6e 8005 80fd 81ea
8230 8457 88e1 8981 8aaa 8abf 8bf4 8c01 8c03 8cbb 8d39 8d77 8ecd 8fc7 8fd8
8fd9 8fdb 9019 901a 9032 904e 9053 9084 90a3 90fd 914d 91cc 958b 9593 95f4
9645 9648 9650 9664 9673 968f 969b 96a8 96f7 9732 9762 987e 9f4a a4d5 a4da
a4db a4dc a4de a4e1 a4e2 a4e7 a4e9 a4f1 a4f3 a4f4 a4f5 a4f6 10400 10428
"""


def build_face(path, chars):
    font = TTFont(path, recalcBBoxes=False, recalcTimestamp=False)
    required = chars.intersection(font.getBestCmap())
    options = subset.Options()
    options.layout_features = []
    options.drop_tables += ["GPOS", "GSUB", "GDEF", "FFTM"]
    options.name_IDs = ["*"]
    options.hinting = True
    worker = subset.Subsetter(options=options)
    worker.populate(unicodes=chars)
    worker.subset(font)
    buf = io.BytesIO()
    font.save(buf)
    font = TTFont(buf, recalcBBoxes=False, recalcTimestamp=False)
    if not required.issubset(font.getBestCmap()):
        raise ValueError(f"{path}: character map changed")
    # Use a four-byte slot per glyph, initially holding its dictionary
    # reference. At runtime the slots become offsets in the new outline.
    if not font["head"].indexToLocFormat:
        table = DefaultTable("loca")
        table.data = b"".join(struct.pack(">I", x) for x in font["loca"].locations)
        font["head"].indexToLocFormat = 1
        font["loca"] = table
        buf = io.BytesIO()
        font.save(buf)
        font = TTFont(buf, recalcTimestamp=False)
    return buf.getvalue(), font


def face_recipe(path, chars, pool, offsets):
    data, font = build_face(path, chars)
    glyf = font.reader.tables["glyf"]
    loca = font.reader.tables["loca"]
    positions = font["loca"].locations
    if (positions[0] or positions[-1] > glyf.length or
            len(positions) * 4 != loca.length):
        raise ValueError(f"{path}: invalid glyph locations")
    skeleton = bytearray(data)
    for i, (start, end) in enumerate(zip(positions, positions[1:])):
        shape = data[glyf.offset + start:glyf.offset + end]
        if shape not in offsets:
            offsets[shape] = len(pool)
            pool.extend(struct.pack(">H", len(shape)))
            pool.extend(shape)
        struct.pack_into(">I", skeleton, loca.offset + 4*i, offsets[shape])
    skeleton[glyf.offset:glyf.offset + positions[-1]] = bytes(positions[-1])
    return skeleton, (glyf.offset, positions[-1], loca.offset,
                      len(positions) - 1, zlib.crc32(data))


def unpack_sheet(path):
    data = path.read_bytes()
    if not data.startswith(b"#RZIP"):
        return data
    size = int.from_bytes(data[12:20], "little")
    out = bytearray()
    pos = 20
    while pos < len(data):
        length = int.from_bytes(data[pos:pos+4], "little")
        pos += 4
        out.extend(zlib.decompress(data[pos:pos+length]))
        pos += length
    if len(out) != size or pos != len(data):
        raise ValueError(f"{path}: invalid sheet")
    return out


def emit(out, key, raw):
    def pack(lc, pb):
        props = dict(id=lzma.FILTER_LZMA1, preset=7, dict_size=1 << 21,
                     lc=lc, pb=pb)
        return lzma.compress(raw, format=lzma.FORMAT_ALONE, filters=[props])

    data = min((pack(c, p) for c, p in ((0, 0), (3, 0), (3, 2))), key=len)
    print(f"static const uint8_t {key}[] = {{", file=out)
    for start in range(0, len(data), 24):
        print("   " + ",".join(map(str, data[start:start+24])) + ",", file=out)
    print("};", file=out)
    return f"{{ {key}, sizeof({key}), {len(raw)}u }}"


def generate(args):
    chars = characters()
    if args.extra:
        chars.update(map(ord, args.extra.read_text(encoding="utf-8")))
    known = {name for group in GROUPS for name in group}
    for pattern in ("ozone/*.ttf", "pkg/*.ttf", "glui/*.ttf", "xmb/*/font.ttf"):
        for path in args.assets.glob(pattern):
            name = path.relative_to(args.assets).as_posix()
            if name not in known and name != "xmb/custom/font.ttf":
                raise ValueError(f"Unclassified asset font: {name}")
    faces = []
    groups = list(GROUPS)
    if args.osd:
        groups.append(["osd"])
    out = io.StringIO()
    print("/* Generated locally by tools/generate_menu_fonts.py. */", file=out)
    # Match the ARM64 package's four source files in a stable order.
    packaged = ("ozone/regular.ttf", "ozone/bold.ttf", "pkg/fallback-font.ttf",
                "pkg/chinese-fallback-font.ttf")
    hashes = [hashlib.sha256((args.assets / name).read_bytes()).hexdigest()
              for name in packaged]
    print(f'#define MENU_FONT_PACKAGE_HASHES "{",".join(hashes)}"', file=out)
    for i, names in enumerate(groups):
        offsets, pool = {}, bytearray()
        records = []
        for name in names:
            path = args.osd if name == "osd" else args.assets / name
            skeleton, fields = face_recipe(path, chars, pool, offsets)
            start, size = fields[:2]
            del skeleton[start:start+size]
            records.append((name, skeleton, fields))
        for name, skeleton, fields in records:
            pool.extend(skeleton)
        shapes = emit(out, f"font_shapes_{i}", pool)
        offset = len(pool) - sum(len(r[1]) for r in records)
        for name, skeleton, fields in records:
            values = ", ".join(str(x) + "u" for x in (offset, len(skeleton), *fields))
            faces.append(f'   {{ "{name}", {shapes}, {values} }},')
            offset += len(skeleton)
    print("static const struct menu_font_face menu_font_faces[] = {", file=out)
    print(*faces, sep="\n", file=out)
    print("};", file=out)
    if args.builtin_osd:
        print("#define MENU_BUILTIN_OSD 1", file=out)
    else:
        default = "osd" if args.osd else "pkg/osd-font.ttf"
        print(f'#define MENU_DEFAULT_OSD "{default}"', file=out)
    sheets = []
    for i, name in enumerate(SHEETS):
        raw = unpack_sheet(args.assets / "rgui/font" / name)
        blob = emit(out, f"font_sheet_{i}", raw)
        sheets.append(f'   {{ "{name}", {blob} }},')
    print("static const struct menu_font_sheet menu_font_sheets[] = {", file=out)
    print(*sheets, sep="\n", file=out)
    print("};", file=out)
    args.output.mkdir(parents=True, exist_ok=True)
    print(f"{len(faces)} faces, {len(sheets)} sheets, {len(chars)} requested codepoints")
    (args.output / "menu_font_recipes.h").write_text(out.getvalue(), encoding="ascii")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("assets", type=Path)
    parser.add_argument("output", type=Path)
    osd = parser.add_mutually_exclusive_group(required=True)
    osd.add_argument("--osd", type=Path, help="Local default OSD face")
    osd.add_argument("--packaged-osd", action="store_true",
                     help="Use pkg/osd-font.ttf for the default OSD")
    osd.add_argument("--builtin-osd", action="store_true",
                     help="Keep the file-free CoreText or STB stroke OSD")
    parser.add_argument("--extra", type=Path, help="Additional UTF-8 text to cover")
    generate(parser.parse_args())
