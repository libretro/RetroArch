#!/usr/bin/env python3
"""Convert RetroArch's built-in bitmap font between its three forms.

The font that gfx/bitmapfont.c compiles in is 256 glyphs of 5x10
pixels, drawn with horizontal and diagonal strokes. Two other
representations of the same data live beside this script:

  bitmapfont.bin   the raw 1792 bytes, in glyph order
  bitmapfont.bmp   a 256x256 4bpp sheet, 16x16 cells of 16x16 pixels,
                   glyph in the top-left 5x10 of each cell, palette
                   index 1 = ink. This is the form you can edit in an
                   image editor.

The --carray output is now a C drawing function.

Usage:
  bitmapfont_convert.py sheets <retroarch-assets/rgui/font> > rgui_strokes.h
  bitmapfont_convert.py export <bitmapfont.c> [--bin F] [--bmp F]
  bitmapfont_convert.py import <bitmapfont.bmp> [--bin F] [--carray F]
  bitmapfont_convert.py pix16-export <pix16_font.h> --bin rows.bin
  bitmapfont_convert.py pix16-import rows.bin --carray array.txt
  bitmapfont_convert.py check  <bitmapfont.c> <bitmapfont.bin> <bitmapfont.bmp>

'check' is the one worth wiring into anything automated: it verifies
all three agree, which they had not for some time - the C source had
been edited directly and the .bin/.bmp left behind.
"""
import sys, re, argparse

GLYPHS, GW, GH = 256, 5, 10
GBYTES         = (GW * GH + 7) // 8      # 7
CELL, COLS     = 16, 16
DIM            = CELL * COLS             # 256

def draw(rows, w, h, first, name, cell="uint8_t", initial=None):
    """Cover each glyph with strokes, reusing an earlier base if possible."""
    glyphs = []
    out = ['void ' + name + '(%s *rows)' % cell, '{', '   %s *g;' % cell,
           '   memset(rows, 0, %d * %d);' % (len(rows)//h, h)]
    unit = ' * sizeof(*rows)' if cell == 'uint16_t' else ''
    if initial is not None:
        out[-1] = '   bitmapfont_generate_builtin(rows);'
    elif unit:
        out[-1] = '   memset(rows, 0, %d * %d%s);' % (len(rows)//h, h, unit)
    for i in range(0, len(rows), h):
        c = first + i//h
        ink = {(x, y) for y in range(h) for x in range(w) if rows[i+y] >> x & 1}
        base = max((g for g in glyphs if g <= ink), key=len, default=set())
        glyphs.append(ink)
        if initial is not None:
            if rows[i:i+h] == initial[i:i+h]:
                continue
        elif not ink:
            continue
        label = 'U+' if first else 'code '
        out += ['', '   /* %s%04X%s */' % (label, c, ' '+chr(c) if 33 <= c <= 126 else ''),
                '   g = rows + %d * %d;' % (i//h, h)]
        if initial is not None:
            out.append('   memset(g, 0, %d);' % h)
        left = ink.copy()
        if len(base) >= 5 and len(base)*3 >= len(ink)*2:
            out.append('   memcpy(g, rows + %d * %d, %d%s);' % (glyphs.index(base), h, h, unit))
            left -= base

        # Enumerate only strokes contained entirely within the target.
        shapes = []
        for x, y in sorted(ink):
            for dx in (-1, 0, 1):
                for width in range(1, w-x+1):
                    pts = set()
                    for depth in range(1, h-y+1):
                        pts.update((x+xx+dx*(depth-1), y+depth-1) for xx in range(width))
                        if not pts <= ink:
                            break
                        if dx and depth < 2:
                            continue
                        shapes.append((pts.copy(), (x, y, width, depth, dx)))
        while left:
            pts, args = max(shapes, key=lambda t: (len(t[0] & left), -abs(t[1][-1]), len(t[0])))
            left -= pts
            if args[3] == 1:
                out.append('   INK(g, %d, %d, %d);' % args[:3])
            else:
                out.append('   STROKE(g, %d, %d, %d, %d, %d);' % args)
    return '\n'.join(out + ['}', ''])


def read_rows(path, name, count, h):
    """Replay the generated C drawing commands without a compiler."""
    with open(path, encoding='utf-8') as src:
        body = src.read().split('void ' + name + '(uint8_t *rows)\n{\n', 1)[1].split('\n}', 1)[0]
    rows = bytearray(count*h)
    for line in body.splitlines():
        line = line.strip()
        if not line or line.startswith(('/*', 'uint8_t *g;', 'memset(')):
            continue
        args = [int(x) for x in re.findall(r'-?\d+', line)]
        if line.startswith('g = rows +'):
            pos = args[0]*args[1]
        elif line.startswith('memcpy(g, rows +'):
            start = args[0]*args[1]
            rows[pos:pos+args[2]] = rows[start:start+args[2]]
        elif line.startswith(('INK(g,', 'STROKE(g,')):
            x, y, width, depth, step = args + [1, 0] if len(args) == 3 else args
            for j in range(depth):
                rows[pos+y+j] |= ((1 << width)-1) << (x+j*step)
        else:
            raise ValueError('unrecognized drawing command: ' + line)
    return rows


def carray_read(path):
    rows = read_rows(path, 'bitmapfont_generate_builtin', GLYPHS, GH)
    if len(rows) != GLYPHS * GH or max(rows) >= 1 << GW:
        raise SystemExit('invalid bitmap font rows')
    return b''.join(sum(rows[i+y] << (GW*y) for y in range(GH)).to_bytes(GBYTES, 'little')
                    for i in range(0, len(rows), GH))


def carray_write(data):
    rows = bytes((int.from_bytes(data[i:i+GBYTES], 'little') >> (GW*y)) & 31
                 for i in range(0, len(data), GBYTES) for y in range(GH))
    return draw(rows, GW, GH, 0, 'bitmapfont_generate_builtin')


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

def draw_sheets(directory):
    """Emit the shared RGUI/Pix16 stroke functions from retroarch-assets/rgui/font."""
    import zlib
    from pathlib import Path
    print('/* Generated by tools/bitmapfont_convert.py sheets from retroarch-assets/rgui/font. */')
    print('#include "../../gfx/bitmap_strokes.h"\n')
    for w, lang, first, count in ((6, 'eng', 0, 256), (6, 'lse', 256, 336),
                                  (6, 'cyr', 1024, 304), (10, 'eng', 0, 256),
                                  (10, 'rus', 1024, 96), (6, 'grk', 0x370, 144),
                                  (10, 'jpn', 0x3000, 256)):
        name = 'bitmap%dx10_%s' % (w, lang)
        data = (Path(directory) / (name + '.bin')).read_bytes()
        stride = (w*10+7)//8
        if data.startswith(b'#RZIPv\x01#'):
            # These small sheets each fit in one RZIP chunk.
            if int.from_bytes(data[20:24], 'little') != len(data)-24:
                raise ValueError('expected single RZIP chunk for ' + name)
            data = zlib.decompress(data[24:])
        if len(data) != count*stride:
            raise ValueError('unexpected sheet size for ' + name)
        rows = [(int.from_bytes(data[i:i+stride], 'little') >> (w*y)) & ((1 << w)-1)
                for i in range(0, len(data), stride) for y in range(10)]
        if lang == 'jpn':
            print('/* PixelMPlus, see retroarch-assets/rgui/font/bitmap10x10_jpn.txt. */')
        if w == 6:
            initial = None
            if first == 0:
                raw = Path(__file__).with_name('bitmapfont.bin').read_bytes()
                initial = [(int.from_bytes(raw[i:i+7], 'little') >> (5*y)) & 31
                           for i in range(0, len(raw), 7) for y in range(10)]
            print('static ' + draw(rows, w, 10, first, name + '_bytes', initial=initial))
            print('static void %s(uint16_t *rows)\n{' % name)
            print('   %s_bytes((uint8_t*)rows);' % name)
            print('   bitmapfont_widen_rows(rows, %d);\n}\n' % len(rows))
        else:
            print('static ' + draw(rows, w, 10, first, name, 'uint16_t'))
    print('#undef STROKE\n#undef INK')


def main():
    ap  = argparse.ArgumentParser(add_help=False)
    ap.add_argument('mode', choices=('sheets', 'export', 'import', 'check', 'pix16-export', 'pix16-import'))
    ap.add_argument('files', nargs='*')
    ap.add_argument('--bin'); ap.add_argument('--bmp'); ap.add_argument('--carray')
    a = ap.parse_args()

    if a.mode == 'sheets':
        draw_sheets(a.files[0])
    elif a.mode.startswith('pix16-'):
        importing = a.mode == 'pix16-import'
        if len(a.files) != 1 or not (a.carray if importing else a.bin):
            ap.error('expected one input and --carray for import or --bin for export')
        if importing:
            with open(a.files[0], 'rb') as src:
                rows = src.read()
        else:
            rows = read_rows(a.files[0], 'pix16_draw_font', 95, 8)
        if len(rows) != 95 * 8:
            ap.error('expected 95 Pix16 glyphs of eight rows each')
        if importing:
            with open(a.carray, 'w') as dst:
                dst.write('static ' + draw(rows, 8, 8, 32, 'pix16_draw_font'))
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
