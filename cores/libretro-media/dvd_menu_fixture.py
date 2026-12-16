#!/usr/bin/env python3
# Copyright (C) 2026 The RetroArch team. SPDX-License-Identifier: MIT
"""Author an original PAL DVD menu fixture; developer tools only.

Usage: python3 cores/libretro-media/dvd_menu_fixture.py /tmp/native-dvd-menu
Requires ffmpeg, spumux, dvdauthor and genisoimage in PATH. No runtime library
uses these programs. All pictures, PCM tones and commands originate here;
no commercial DVD data, firmware or keys are included. Output is semantically
deterministic; exact encoded bytes depend on recorded authoring tool versions.
"""

import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import zlib
import xml.etree.ElementTree as ET

WIDTH, HEIGHT = 720, 576
GLYPHS = {
    'A': ('01110', '10001', '10001', '11111', '10001', '10001', '10001'),
    'C': ('01111', '10000', '10000', '10000', '10000', '10000', '01111'),
    'E': ('11111', '10000', '10000', '11110', '10000', '10000', '11111'),
    'H': ('10001', '10001', '10001', '11111', '10001', '10001', '10001'),
    'L': ('10000', '10000', '10000', '10000', '10000', '10000', '11111'),
    'M': ('10001', '11011', '10101', '10101', '10001', '10001', '10001'),
    'P': ('11110', '10001', '10001', '11110', '10000', '10000', '10000'),
    'R': ('11110', '10001', '10001', '11110', '10100', '10010', '10001'),
    'S': ('01111', '10000', '10000', '01110', '00001', '00001', '11110'),
    'T': ('11111', '00100', '00100', '00100', '00100', '00100', '00100'),
    'U': ('10001', '10001', '10001', '10001', '10001', '10001', '01110'),
    'Y': ('10001', '10001', '01010', '00100', '00100', '00100', '00100'),
    '1': ('00100', '01100', '00100', '00100', '00100', '00100', '01110'),
    '2': ('01110', '10001', '00001', '00010', '00100', '01000', '11111'),
    ' ': ('00000',) * 7,
}


def run(command, cwd, stdin=None, stdout=None):
    print('+', ' '.join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), cwd=cwd, stdin=stdin,
                   stdout=stdout, check=True)


def png(path, pixels, colors, transparent=False):
    def chunk(tag, data):
        return (struct.pack('>I', len(data)) + tag + data
                + struct.pack('>I', zlib.crc32(tag + data) & 0xffffffff))
    data = b''.join(b'\0' + pixels[y * WIDTH:(y + 1) * WIDTH]
                    for y in range(HEIGHT))
    image = b'\x89PNG\r\n\x1a\n'
    image += chunk(b'IHDR', struct.pack('>IIBBBBB', WIDTH, HEIGHT, 8, 3, 0, 0, 0))
    image += chunk(b'PLTE', bytes(v for color in colors for v in color))
    if transparent:
        image += chunk(b'tRNS', b'\0' + b'\xff' * (len(colors) - 1))
    image += chunk(b'IDAT', zlib.compress(data, 9)) + chunk(b'IEND', b'')
    path.write_bytes(image)


def artwork(folder, name, buttons):
    background = bytearray(WIDTH * HEIGHT)
    mask = bytearray(WIDTH * HEIGHT)
    for label, y in buttons:
        for row in range(y, y + 73):
            for x in range(120, 600):
                if row < y + 3 or row >= y + 70 or x < 123 or x >= 597:
                    mask[row * WIDTH + x] = 1
        scale = 5
        start = (WIDTH - len(label) * 6 * scale) // 2
        for n, char in enumerate(label):
            for gy, line in enumerate(GLYPHS[char]):
                for gx, bit in enumerate(line):
                    if bit == '1':
                        for dy in range(scale):
                            at = (y + 18 + gy * scale + dy) * WIDTH
                            at += start + n * 6 * scale + gx * scale
                            background[at:at + scale] = b'\1' * scale
    png(folder / (name + '-base.png'), background,
        [(32, 48, 64), (235, 235, 235)])
    for state, color in [('normal', (128, 128, 128)),
                         ('highlight', (255, 255, 0)), ('select', (0, 255, 255))]:
        png(folder / (name + '-' + state + '.png'), mask,
            [(0, 0, 0), color], transparent=True)
    root = ET.Element('subpictures', {'format': 'PAL'})
    stream = ET.SubElement(root, 'stream')
    spu = ET.SubElement(stream, 'spu', {
        'start': '00:00:00.00', 'force': 'yes',
        'image': name + '-normal.png', 'highlight': name + '-highlight.png',
        'select': name + '-select.png'})
    names = [label.replace(' ', '').lower() for label, y in buttons]
    for n, (label, y) in enumerate(buttons):
        ET.SubElement(spu, 'button', {
            'name': names[n], 'x0': '120', 'x1': '599', 'y0': str(y),
            'y1': str(y + 72), 'up': names[(n - 1) % len(names)],
            'down': names[(n + 1) % len(names)], 'left': names[n], 'right': names[n]})
    ET.ElementTree(root).write(folder / (name + '-spu.xml'), encoding='utf-8',
                               xml_declaration=True)


def encode(folder, name, source, tone, menu=False):
    command = ['ffmpeg', '-hide_banner', '-loglevel', 'warning', '-nostdin', '-y']
    if menu:
        command += ['-loop', '1', '-framerate', '25', '-i', name + '-base.png',
                    '-f', 'lavfi', '-i', 'anullsrc=r=48000:cl=stereo', '-t', '1']
    else:
        command += ['-f', 'lavfi', '-i',
                    'color=c=' + source + ':s=720x576:r=25:d=2',
                    '-f', 'lavfi', '-i', 'color=c=white:s=64x64:r=25:d=2',
                    '-f', 'lavfi', '-i', 'sine=frequency=' + str(tone) + ':sample_rate=48000:duration=2',
                    '-filter_complex', '[0:v][1:v]overlay=x=40+100*t:y=240:shortest=1[v]',
                    '-map', '[v]', '-map', '2:a', '-t', '2']
    command += ['-target', 'pal-dvd', '-aspect', '4:3', '-pix_fmt', 'yuv420p',
                '-b:v', '2000k', '-maxrate:v', '8000k', '-g', '12', '-threads', '1',
                '-c:a', 'ac3', '-b:a', '192k', '-ac', '2', '-ar', '48000',
                '-fflags', '+bitexact', '-flags:v', '+bitexact', '-flags:a', '+bitexact',
                '-metadata', 'title=Original libretro DVD test', name + '-raw.mpg']
    run(command, folder)
    if menu:
        with (folder / (name + '-raw.mpg')).open('rb') as src:
            with (folder / (name + '.mpg')).open('wb') as dst:
                run(['spumux', name + '-spu.xml'], folder, stdin=src, stdout=dst)
    else:
        (folder / (name + '-raw.mpg')).rename(folder / (name + '.mpg'))


def author(folder):
    root = ET.Element('dvdauthor', {'dest': str(folder / 'dvd'), 'jumppad': '0'})
    vmgm = ET.SubElement(root, 'vmgm')
    ET.SubElement(vmgm, 'fpc').text = 'jump vmgm menu entry title;'
    menus = ET.SubElement(vmgm, 'menus', {'lang': 'en'})
    ET.SubElement(menus, 'video', {'format': 'pal', 'aspect': '4:3'})
    pgc = ET.SubElement(menus, 'pgc', {'entry': 'title', 'pause': 'inf'})
    ET.SubElement(pgc, 'pre').text = 'button = 1024;'
    ET.SubElement(pgc, 'vob', {'file': str(folder / 'vmgm.mpg')})
    ET.SubElement(pgc, 'button', {'name': 'play'}).text = 'jump title 1;'
    ET.SubElement(pgc, 'button', {'name': 'chapters'}).text = 'jump titleset 1 menu entry root;'
    titleset = ET.SubElement(root, 'titleset')
    menus = ET.SubElement(titleset, 'menus', {'lang': 'en'})
    ET.SubElement(menus, 'video', {'format': 'pal', 'aspect': '4:3'})
    pgc = ET.SubElement(menus, 'pgc', {'entry': 'root', 'pause': 'inf'})
    ET.SubElement(pgc, 'pre').text = 'button = 1024;'
    ET.SubElement(pgc, 'vob', {'file': str(folder / 'vtsm.mpg')})
    ET.SubElement(pgc, 'button', {'name': 'chapter1'}).text = 'jump title 1 chapter 1;'
    ET.SubElement(pgc, 'button', {'name': 'chapter2'}).text = 'jump title 1 chapter 2;'
    ET.SubElement(pgc, 'button', {'name': 'resume'}).text = 'resume;'
    titles = ET.SubElement(titleset, 'titles')
    ET.SubElement(titles, 'video', {'format': 'pal', 'aspect': '4:3'})
    ET.SubElement(titles, 'audio', {'format': 'ac3', 'channels': '2', 'samplerate': '48khz'})
    pgc = ET.SubElement(titles, 'pgc')
    for name in ['chapter1', 'chapter2']:
        ET.SubElement(pgc, 'vob', {'file': str(folder / (name + '.mpg')),
                                  'chapters': '00:00:00.00'})
    ET.SubElement(pgc, 'post').text = 'call vmgm menu entry title;'
    ET.ElementTree(root).write(folder / 'author.xml', encoding='utf-8', xml_declaration=True)
    run(['dvdauthor', '-x', 'author.xml'], folder)
    # Stable filesystem dates; genisoimage/DVD authoring versions are in manifest.
    for path in (folder / 'dvd').rglob('*'):
        os.utime(path, (946684800, 946684800))
    run(['genisoimage', '-quiet', '-dvd-video', '-V', 'LC_DVD_MENU', '-o',
         folder / 'dvd-menu.iso', folder / 'dvd'], folder)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    folder = args.output.resolve()
    if folder.exists() and any(folder.iterdir()):
        parser.error('output directory must be empty')
    tools = ['ffmpeg', 'spumux', 'dvdauthor', 'genisoimage']
    for tool in tools:
        if not shutil.which(tool):
            parser.error('missing developer tool: ' + tool)
    folder.mkdir(parents=True, exist_ok=True)
    artwork(folder, 'vmgm', [('PLAY', 160), ('CHAPTERS', 280)])
    artwork(folder, 'vtsm', [('CHAPTER 1', 130), ('CHAPTER 2', 250), ('RESUME', 370)])
    encode(folder, 'vmgm', None, None, menu=True)
    encode(folder, 'vtsm', None, None, menu=True)
    encode(folder, 'chapter1', '0x802020', 440)
    encode(folder, 'chapter2', '0x202080', 880)
    author(folder)
    # A hybrid with a synthetic PS2 boot marker must stay on the game path
    # when a core asks whether automatic movie fallback is appropriate.
    boot_marker = folder / 'dvd' / 'SYSTEM.CNF'
    boot_marker.write_text('BOOT2 = cdrom0:\\SYNTHETIC.ELF;1\n', encoding='ascii')
    run(['genisoimage', '-quiet', '-dvd-video', '-V', 'LC_DVD_HYBRID', '-o',
         str(folder / 'dvd-hybrid.iso'), str(folder / 'dvd')], folder)
    boot_marker.unlink()
    versions = {}
    for tool in tools:
        process = subprocess.run([tool, '-version' if tool == 'ffmpeg' else '--version'],
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, check=False)
        versions[tool] = process.stdout.splitlines()[0] if process.stdout else 'unknown'
    manifest = {
        'provenance': 'Original generated images, moving square, 440/880 Hz PCM tones and VM commands.',
        'license': 'MIT; same as this generator. No commercial content, firmware or keys.',
        'tools': versions,
        'outputs': {'directory': 'dvd/VIDEO_TS', 'iso': 'dvd-menu.iso',
                    'hybrid': 'dvd-hybrid.iso'},
        'video': {'format': 'PAL', 'width': 720, 'height': 576, 'fps': 25,
                  'chapter_seconds': 2, 'square': '64x64 white; x=40+100*t, y=240'},
        'audio': {'rate': 48000, 'channels': 2, 'codec': 'AC3', 'chapter_hz': [440, 880]},
        'expected': [
            'First play reaches VMGM title menu, with infinite still after one second.',
            'Button 1 Play reaches title 1 chapter 1; button 2 Chapters reaches VTS root.',
            'VTS root has Chapter 1, Chapter 2 and Resume, with wrapped Up/Down neighbors.',
            'Menu borders: normal gray, selected yellow, activated cyan; SPU display is forced.',
            'Chapter 1 background RGB~128,32,32 and 440 Hz; chapter 2 RGB~32,32,128 and 880 Hz.',
            'PCM AC3 samples have codec delay; compare steady state, not the first frame.',
            'Title post-command calls the VMGM title menu.',
            'During title playback, call VTS root via the player menu API then choose Resume.',
            'Do not choose Resume before a title menu call has established a resume point.'
        ],
    }
    (folder / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    print('Authored original DVD fixture:', folder / 'dvd-menu.iso')


if __name__ == '__main__':
    main()
