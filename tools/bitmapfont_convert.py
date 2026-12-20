#!/usr/bin/env python3
"""Convert RetroArch's built-in bitmap font between its three forms.

The font that gfx/bitmapfont.c compiles in is 256 glyphs of 5x10
pixels described by strokes and shared base glyphs. Two other
representations of the same data live beside this script:

  bitmapfont.bin   the raw 1792 bytes, in glyph order
  bitmapfont.bmp   a 256x256 4bpp sheet, 16x16 cells of 16x16 pixels,
                   glyph in the top-left 5x10 of each cell, palette
                   index 1 = ink. This is the form you can edit in an
                   image editor.

Usage:
  bitmapfont_convert.py export <bitmapfont.c> [--bin F] [--bmp F]
  bitmapfont_convert.py import <bitmapfont.bmp> [--bin F] [--carray F]
  bitmapfont_convert.py check  <bitmapfont.c> <bitmapfont.bin> <bitmapfont.bmp>

'check' is the one worth wiring into anything automated: it verifies
all three agree, which they had not for some time - the C array had
been edited directly and the .bin/.bmp left behind.
"""
import sys, re, argparse
from itertools import combinations

GLYPHS, GW, GH = 256, 5, 10
GBYTES         = (GW * GH + 7) // 8      # 7
CELL, COLS     = 16, 16
DIM            = CELL * COLS             # 256

def stroke(a, b):
    x, y = a % GW, a // GW
    u, v = b % GW, b // GW
    n = max(abs(u - x), abs(v - y), 1)
    mask = 0
    for i in range(n + 1):
        col = (x * (n - i) + u * i + n // 2) // n
        row = (y * (n - i) + v * i + n // 2) // n
        mask |= 1 << (row * GW + col)
    return mask

def encode(mask):
    # Prefer long segments, joining them when endpoints coincide.
    points = [i for i in range(GW * GH) if mask & (1 << i)]
    lines = [(stroke(a, b), a, b) for a, b in combinations(points, 2)]
    lines = [(line, a, b) for line, a, b in lines if line & mask == line]
    ops = []
    last = None
    while mask:
        best = max(((bin(line & mask).count('1'), last in (a, b), a, b)
                    for line, a, b in lines), default=(0, False, 0, 0))
        count, join, a, b = best
        if count < 2:
            ops.extend(64 + i for i in points if mask & (1 << i))
            break
        if join:
            if last == b:
                a, b = b, a
        else:
            ops.append(64 + a)
        ops.append(b)
        mask &= ~stroke(a, b)
        last = b
    return ops

def carray_read(path):
    s = open(path, encoding='utf-8', errors='surrogateescape').read()
    def array(name):
        body = s.split(name + '[] = {', 1)[1].split('};', 1)[0]
        return [int(x) for x in re.findall(r'\d+', body)]
    offsets = array('bitmapfont_offsets')
    ops = array('bitmapfont_strokes')
    if len(offsets) != GLYPHS + 1 or offsets[0] or offsets[-1] != len(ops):
        raise SystemExit('Invalid glyph offsets')
    masks = []
    for g in range(GLYPHS):
        mask = 0
        last = None
        start, end = offsets[g:g + 2]
        if not 0 <= start <= end <= len(ops):
            raise SystemExit('Invalid glyph range')
        while start < end:
            op = ops[start]
            start += 1
            if op == 128:
                if start + 1 != end or ops[start] >= g:
                    raise SystemExit('Invalid base glyph')
                mask |= masks[ops[start]]
                break
            point = op & 63
            if op >= 128 or point >= GW * GH or (last is None and op < 64):
                raise SystemExit('Invalid stroke')
            mask |= stroke(point if op & 64 else last, point)
            last = point
        masks.append(mask)
    return b''.join(mask.to_bytes(GBYTES, 'little') for mask in masks)

def carray_write(data):
    masks = []
    offsets = [0]
    ops = []
    for g in range(GLYPHS):
        mask = int.from_bytes(data[g * GBYTES:(g + 1) * GBYTES], 'little')
        best = encode(mask)
        for base, part in enumerate(masks):
            if part and part & mask == part:
                candidate = encode(mask ^ part) + [128, base]
                if len(candidate) < len(best):
                    best = candidate
        masks.append(mask)
        ops.extend(best)
        offsets.append(len(ops))

    def array(decl, values):
        out = ['static const ' + decl + '[] = {']
        for i in range(0, len(values), 16):
            out.append('   ' + ', '.join(map(str, values[i:i + 16])) + ',')
        return '\n'.join(out) + '\n};\n'
    return (array('uint16_t bitmapfont_offsets', offsets) + '\n' +
            array('uint8_t bitmapfont_strokes', ops))

def get_px(data, g, x, y):
    p = x + y * GW
    return (data[g * GBYTES + (p >> 3)] >> (p & 7)) & 1

def set_px(buf, g, x, y):
    p = x + y * GW
    buf[g * GBYTES + (p >> 3)] |= 1 << (p & 7)

def bmp_write(data):
    stride = (DIM * 4 + 31) // 32 * 4          # 128
    pix    = bytearray(stride * DIM)
    for g in range(GLYPHS):
        ox, oy = (g % COLS) * CELL, (g // COLS) * CELL
        for y in range(GH):
            for x in range(GW):
                if not get_px(data, g, x, y):
                    continue
                px, py = ox + x, oy + y
                row    = DIM - 1 - py           # BMP rows are bottom-up
                idx    = row * stride + (px >> 1)
                pix[idx] |= 0x10 if (px & 1) == 0 else 0x01
    hdr  = bytearray()
    hdr += b'BM'
    hdr += (62 + len(pix)).to_bytes(4, 'little') + b'\0\0\0\0'
    hdr += (62).to_bytes(4, 'little')
    hdr += (40).to_bytes(4, 'little')
    hdr += DIM.to_bytes(4, 'little') + DIM.to_bytes(4, 'little')
    hdr += (1).to_bytes(2, 'little') + (4).to_bytes(2, 'little')
    hdr += (0).to_bytes(4, 'little') + len(pix).to_bytes(4, 'little')
    hdr += (0).to_bytes(4, 'little') * 2
    hdr += (2).to_bytes(4, 'little') + (2).to_bytes(4, 'little')
    hdr += bytes((255, 0, 0, 0)) + bytes((255, 255, 255, 0))
    return bytes(hdr) + bytes(pix)

def bmp_read(path):
    m = open(path, 'rb').read()
    if m[:2] != b'BM':
        raise SystemExit('%s: not a BMP' % path)
    off = int.from_bytes(m[10:14], 'little')
    w   = int.from_bytes(m[18:22], 'little')
    h   = int.from_bytes(m[22:26], 'little')
    bpp = int.from_bytes(m[28:30], 'little')
    if (w, h, bpp) != (DIM, DIM, 4):
        raise SystemExit('%s: expected %dx%d 4bpp, got %dx%d %dbpp'
                         % (path, DIM, DIM, w, h, bpp))
    stride = (w * 4 + 31) // 32 * 4
    out    = bytearray(GLYPHS * GBYTES)
    for g in range(GLYPHS):
        ox, oy = (g % COLS) * CELL, (g // COLS) * CELL
        for y in range(GH):
            for x in range(GW):
                px, py = ox + x, oy + y
                b = m[off + (h - 1 - py) * stride + (px >> 1)]
                v = (b >> 4) if (px & 1) == 0 else (b & 0xF)
                if v:
                    set_px(out, g, x, y)
    return bytes(out)

def main():
    ap  = argparse.ArgumentParser(add_help=False)
    ap.add_argument('mode', choices=('export', 'import', 'check'))
    ap.add_argument('files', nargs='*')
    ap.add_argument('--bin'); ap.add_argument('--bmp'); ap.add_argument('--carray')
    a = ap.parse_args()

    if a.mode == 'export':
        data = carray_read(a.files[0])
        if a.bin: open(a.bin, 'wb').write(data);      print('wrote', a.bin)
        if a.bmp: open(a.bmp, 'wb').write(bmp_write(data)); print('wrote', a.bmp)
    elif a.mode == 'import':
        data = bmp_read(a.files[0])
        if a.bin:    open(a.bin, 'wb').write(data);   print('wrote', a.bin)
        if a.carray: open(a.carray, 'w').write(carray_write(data)); print('wrote', a.carray)
    else:
        c, b, m = (carray_read(a.files[0]),
                   open(a.files[1], 'rb').read(),
                   bmp_read(a.files[2]))
        ok = True
        if c != b:
            n = sum(1 for i in range(len(c)) if c[i] != b[i])
            print('MISMATCH: C array vs .bin - %d bytes differ' % n); ok = False
        if c != m:
            n = sum(1 for i in range(len(c)) if c[i] != m[i])
            print('MISMATCH: C array vs .bmp - %d bytes differ' % n); ok = False
        print('all three agree' if ok else 'sources disagree')
        return 0 if ok else 1
    return 0

if __name__ == '__main__':
    sys.exit(main())
