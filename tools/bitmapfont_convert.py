#!/usr/bin/env python3
"""Convert RetroArch's built-in bitmap font between its three forms.

The font that gfx/bitmapfont.c compiles in is 256 glyphs of 5x10
pixels, encoded as shared row strips. Two other
representations of the same data live beside this script:

  bitmapfont.bin   the raw 1792 bytes, in glyph order
  bitmapfont.bmp   a 256x256 4bpp sheet, 16x16 cells of 16x16 pixels,
                   glyph in the top-left 5x10 of each cell, palette
                   index 1 = ink. This is the form you can edit in an
                   image editor.

Usage:
  bitmapfont_convert.py export <bitmapfont.c> [--bin F] [--bmp F]
  bitmapfont_convert.py import <bitmapfont.bmp> [--bin F] [--carray F]
  bitmapfont_convert.py pix16-export <pix16_font.h> --bin rows.bin
  bitmapfont_convert.py pix16-import rows.bin --carray array.txt
  bitmapfont_convert.py check  <bitmapfont.c> <bitmapfont.bin> <bitmapfont.bmp>

'check' is the one worth wiring into anything automated: it verifies
all three agree, which they had not for some time - the C array had
been edited directly and the .bin/.bmp left behind.
"""
import sys, re, argparse

GLYPHS, GW, GH = 256, 5, 10
GBYTES         = (GW * GH + 7) // 8      # 7
CELL, COLS     = 16, 16
DIM            = CELL * COLS             # 256

def encode(rows):
    # Choose the cheapest suffix at each row, allowing overlapping strips.
    size = len(rows)
    cost = [0] * (size + 1)
    steps = [None] * size
    for i in reversed(range(size)):
        literal = rows[i:i+1]
        if rows[i] >= 128:
            literal = b'\x80' + literal
        best = (len(literal) + cost[i+1], literal, 1)
        for n in range(2, min(18, size-i) + 1):
            j = rows.rfind(rows[i:i+n], max(0, i-1024), i+n-1)
            if j < 0:
                break
            gap = i - j - 1
            if gap < 8 and n <= 9 and (gap or n > 2):
                op = bytes([128 + gap*8 + n-2])
            elif n >= 3:
                op = bytes([192 + (gap >> 8)*16 + n-3, gap & 255])
            else:
                continue
            best = min(best, (len(op) + cost[i+n], op, n))
        cost[i], op, n = best
        steps[i] = op, n
    result = bytearray()
    i = 0
    while i < size:
        op, n = steps[i]
        result.extend(op)
        i += n
    return result


def decode(program):
    rows = bytearray()
    stream = iter(program)
    for op in stream:
        if op <= 128:
            rows.append(op if op < 128 else next(stream))
            continue
        if op < 192:
            distance, length = (op-128)//8 + 1, (op & 7) + 2
        else:
            distance, length = (op-192)//16*256 + next(stream) + 1, (op & 15) + 3
        for _ in range(length):
            rows.append(rows[-distance])
    return rows


def read_rows(path, name):
    s = open(path, encoding='utf-8').read()
    body = s.split(name + '[] = {', 1)[1].split('};', 1)[0]
    return decode(bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', body)))


def carray_read(path):
    rows = read_rows(path, 'bitmapfont_program')
    if len(rows) != GLYPHS * GH or max(rows) >= 1 << GW:
        raise SystemExit('invalid bitmap font rows')
    return b''.join(sum(rows[i+y] << (GW*y) for y in range(GH)).to_bytes(GBYTES, 'little')
                    for i in range(0, len(rows), GH))


def row_array(rows, name):
    program = encode(rows)
    assert decode(program) == rows
    out = ['static const uint8_t %s[] = {' % name]
    for i in range(0, len(program), 12):
        out.append('   ' + ', '.join('0x%02x' % b for b in program[i:i+12]) + ',')
    return '\n'.join(out + ['};', ''])


def carray_write(data):
    rows = bytes((int.from_bytes(data[i:i+GBYTES], 'little') >> (GW*y)) & 31
                 for i in range(0, len(data), GBYTES) for y in range(GH))
    return row_array(rows, 'bitmapfont_program')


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
    ap.add_argument('mode', choices=('export', 'import', 'check', 'pix16-export', 'pix16-import'))
    ap.add_argument('files', nargs='*')
    ap.add_argument('--bin'); ap.add_argument('--bmp'); ap.add_argument('--carray')
    a = ap.parse_args()

    if a.mode.startswith('pix16-'):
        importing = a.mode == 'pix16-import'
        if len(a.files) != 1 or not (a.carray if importing else a.bin):
            ap.error('expected one input and --carray for import or --bin for export')
        if importing:
            with open(a.files[0], 'rb') as src:
                rows = src.read()
        else:
            rows = read_rows(a.files[0], 'pix16_program')
        if len(rows) != 95 * 8:
            ap.error('expected 95 Pix16 glyphs of eight rows each')
        if importing:
            with open(a.carray, 'w') as dst:
                dst.write(row_array(rows, 'pix16_program'))
        else:
            with open(a.bin, 'wb') as dst:
                dst.write(rows)
    elif a.mode == 'export':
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
