#!/usr/bin/env python3
# Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: GPL-3.0-or-later
"""Console sessions of a core that draws with the GPU, in the real frontend.

Runs retroarch --session with session_hw_core and looks at the last frame's
screenshot: every console's picture, whole and the right way up, in its own
cell. --validation fails a run on any message of the Khronos layer.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import zlib

UPPER = (0xC00000, 0x00C000, 0x0000C0, 0xC0C000)


def read_png(path):
    data = open(path, 'rb').read()
    pos, idat = 8, b''
    while pos < len(data):
        size, kind = struct.unpack('>I4s', data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + size]
        if kind == b'IHDR':
            width, height, depth, color = struct.unpack('>IIBB', body[:10])
        elif kind == b'IDAT':
            idat += body
        pos += size + 12
    assert depth == 8 and color in (2, 6)
    bpp = 3 if color == 2 else 4
    raw, stride, rows = zlib.decompress(idat), width * bpp, []
    last = bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        row = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for x in range(stride):
            left = row[x - bpp] if x >= bpp else 0
            up = last[x]
            corner = last[x - bpp] if x >= bpp else 0
            if kind == 1:
                add = left
            elif kind == 2:
                add = up
            elif kind == 3:
                add = (left + up) // 2
            elif kind == 4:
                p = left + up - corner
                near = (abs(p - left), abs(p - up), abs(p - corner))
                add = (left, up, corner)[near.index(min(near))]
            else:
                add = 0
            row[x] = (row[x] + add) & 255
        rows.append(row)
        last = row
    return width, height, lambda x, y: (
        rows[y][x * bpp] << 16 | rows[y][x * bpp + 1] << 8
        | rows[y][x * bpp + 2])


def near(a, b):
    return all(abs((a >> s & 255) - (b >> s & 255)) <= 3 for s in (0, 8, 16))


def run(args, driver, consoles, threaded, negotiate=False):
    name = '%s, %d consoles%s' % (driver, consoles,
                                  ', threaded video' if threaded else '')
    if negotiate:
        name += ', a device of the core\'s own making'
    base = os.path.join(args.output, '%s%d%s' % (driver, consoles,
                                                 ('t' if threaded else '')
                                                 + ('n' if negotiate else '')))
    os.makedirs(base, exist_ok=True)
    roms = []
    for k in range(consoles):
        roms.append(os.path.join(base, 'abcd'[k] + '.bin'))
        open(roms[-1], 'wb').write(b'fixture')
    shot = os.path.join(base, 'shot.png')
    config = os.path.join(base, 'retroarch.cfg')
    if os.path.exists(shot):
        os.unlink(shot)
    keys = dict(video_driver=driver, video_threaded=threaded,
                video_vsync=False, video_fullscreen=False,
                video_font_enable=False, menu_enable_widgets=False,
                video_smooth=False, video_gpu_screenshot=False,
                input_driver='null', input_joypad_driver='null',
                audio_driver='null', menu_driver='null',
                config_save_on_exit=False, pause_nonactive=False,
                savefile_directory=base, savestate_directory=base,
                system_directory=base, screenshot_directory=base)
    with open(config, 'w') as out:
        for key, value in keys.items():
            if isinstance(value, bool):
                value = 'true' if value else 'false'
            out.write('%s = "%s"\n' % (key, value))
    env = dict(os.environ, SESSION_HW_CONTEXT=driver)
    if negotiate:
        env['SESSION_HW_NEGOTIATE'] = '1'
    if args.validation:
        env['VK_INSTANCE_LAYERS'] = 'VK_LAYER_KHRONOS_validation'
    log = os.path.join(base, 'log.txt')
    with open(log, 'w') as out:
        done = subprocess.run(
            [args.retroarch, '--config', config, '--verbose', '-L', args.core,
             '--max-frames', '240', '--max-frames-ss',
             '--max-frames-ss-path', shot, '--session'] + roms,
            stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL,
            env=env, timeout=120)
    text = open(log, errors='replace').read()
    bad = []
    if done.returncode:
        bad.append('exit status %d' % done.returncode)
    if 'Session closed' in text or '[Session] Closed' in text:
        bad.append('the session closed')
    if args.validation:
        bad += sorted(set(re.findall(r'(?:VUID|UNASSIGNED|SYNC)-[\w-]+', text)))
    if not os.path.exists(shot):
        bad.append('no screenshot')
    else:
        bad += pixels(shot, consoles)
    print('[%s] %s%s' % ('FAIL' if bad else 'pass', name,
                         ': ' + '; '.join(bad) if bad else ''))
    if bad:
        print('\n'.join(text.splitlines()[-40:]))
    return not bad


def pixels(shot, consoles):
    width, height, at = read_png(shot)
    # the consoles' cells: side by side, or two rows of two
    rows = 1 if consoles == 2 else 2
    lit = [(x, y) for y in range(0, height, 4) for x in range(0, width, 4)
           if at(x, y)]
    if not lit:
        return ['the screenshot is black']
    x0, y0 = min(x for x, _ in lit), min(y for _, y in lit)
    x1, y1 = max(x for x, _ in lit) + 4, max(y for _, y in lit) + 4
    w, h = (x1 - x0) / 2, (y1 - y0) / rows
    bad = []
    for k in range(consoles):
        left, top = x0 + w * (k % 2), y0 + h * (k // 2)
        for band in range(2):
            want = 0x404040 + k * 0x101010 if band else UPPER[k]
            for fx in (0.15, 0.5, 0.85):
                for fy in (0.1, 0.4):
                    got = at(int(left + w * fx),
                             int(top + h * (fy + band / 2)))
                    if not near(got, want):
                        bad.append('console %d, band %d: %06x, not %06x' % (
                            k + 1, band, got, want))
                        break
                else:
                    continue
                break
    return bad


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--retroarch', required=True)
    parser.add_argument('--core', required=True)
    parser.add_argument('--output', required=True)
    parser.add_argument('--drivers', default='gl,glcore,vulkan')
    parser.add_argument('--validation', action='store_true')
    args = parser.parse_args()
    args.output = os.path.abspath(args.output)
    good = True
    for driver in args.drivers.split(','):
        for consoles in (2, 4):
            for threaded in (False, True):
                good = run(args, driver, consoles, threaded) and good
        if driver == 'vulkan':
            good = run(args, driver, 2, False, True) and good
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
