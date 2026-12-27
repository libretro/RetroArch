#!/usr/bin/env python3
"""A picture opened from the command line, driven over the command port.

Runs a built frontend on a display (xvfb-run -a on a runner) and checks
what a picture in the fullscreen viewer has to keep doing while it is up,
or with --movie what a movie has to:

  - the menu toggle opens its shader options, and Back or the toggle
    again returns to it;
  - a preset set from outside (SET_SHADER) is built over frames, the
    default, and the picture is still the viewer's once it is through;
  - SET_SHADER takes a path with blanks after it;
  - the next and previous shader hotkeys reach it, and the toggle
    leaves it up.

The picture itself is checked pixel for pixel by shader_media_run.py;
here the viewer's state is read through the menu the toggle opens: only
a picture that is still shown has shader options to open.
"""

import argparse
import os
from pathlib import Path
import shlex
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

SLANG = '''#version 450
layout(push_constant) uniform Push { vec4 SourceSize; vec4 OriginalSize; vec4 OutputSize; uint FrameCount; } params;
layout(std140, set = 0, binding = 0) uniform UBO { mat4 MVP; } global;
#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 uv;
void main() { gl_Position = global.MVP * Position; uv = TexCoord; }
#pragma stage fragment
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Source;
void main() { FragColor = vec4(COLOUR, 1.0); }
'''
GLSL = '''#version 130
#if defined(VERTEX)
in vec4 VertexCoord;
in vec2 TexCoord;
out vec2 uv;
uniform mat4 MVPMatrix;
void main() { gl_Position = MVPMatrix * VertexCoord; uv = TexCoord; }
#elif defined(FRAGMENT)
in vec2 uv;
out vec4 FragColor;
uniform sampler2D Texture;
void main() { FragColor = vec4(COLOUR, 1.0); }
#endif
'''


def chunk(kind, data):
    return (struct.pack('>I', len(data)) + kind + data
            + struct.pack('>I', zlib.crc32(kind + data)))


def free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
        probe.bind(('127.0.0.1', 0))
        return probe.getsockname()[1]


class Frontend:
    def __init__(self, command, work, port):
        self.work = work
        self.port = port
        self.log = work / 'retroarch.log'
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.settimeout(1.0)
        env = os.environ.copy()
        for kind in ('CONFIG', 'CACHE', 'DATA', 'STATE'):
            path = work / kind.lower()
            path.mkdir()
            env['XDG_' + kind + '_HOME'] = str(path)
        self.process = subprocess.Popen(
            command, cwd=str(work), env=env, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def ask(self, line):
        """One command and its answer: the frontend takes a command, and
        answers it, once per frame."""
        self.sock.sendto(line.encode('utf-8'), ('127.0.0.1', self.port))
        try:
            return self.sock.recvfrom(65536)[0].decode('utf-8', 'replace')
        except socket.timeout:
            return ''

    def press(self, hotkey):
        self.sock.sendto(hotkey.encode('utf-8'), ('127.0.0.1', self.port))

    def title(self):
        for line in self.ask('MENU show').splitlines():
            if line.startswith('MENU '):
                return line[5:]
        return ''

    def frames(self, count):
        for _ in range(count):
            self.title()

    def logged(self):
        try:
            return self.log.read_text(encoding='utf-8', errors='replace')
        except OSError:
            return ''

    def wait(self, what, test, seconds=30):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            if self.process.poll() is not None:
                raise AssertionError('the frontend exited (%d) before %s\n%s'
                                     % (self.process.returncode, what,
                                        self.logged()[-4000:]))
            if test():
                return
            time.sleep(0.05)
        raise AssertionError('timed out before %s; menu shows "%s"\n%s'
                             % (what, self.title(), self.logged()[-4000:]))

    def loads(self, preset):
        """How many loads of @preset the log has seen through."""
        name = preset.name
        return sum(1 for line in self.logged().splitlines()
                   if '[Shaders]' in line and name in line
                   and ('load complete' in line or 'Applying' in line))

    def toggle_opens_shaders(self, what):
        """Presses the menu toggle until the shader options are up. Before
        the picture is there the toggle has nothing to open and, with no
        game running, nothing to close."""
        def opened():
            if self.title() == 'Shaders':
                return True
            self.press('MENU_TOGGLE')
            self.frames(3)
            return self.title() == 'Shaders'
        self.wait(what, opened)

    def enter(self, label):
        """Opens the row named @label, once the page lists it."""
        def entered():
            if self.title() == label:
                return True
            for line in self.ask('MENU show').splitlines():
                row = line.split('\t')
                if len(row) > 1 and row[0].isdigit() and row[1] == label:
                    self.ask('MENU a ' + row[0])
            return self.title() == label
        self.wait('%s opens' % label, entered)

    def back(self):
        self.ask('MENU b')
        self.frames(3)

    def close(self):
        if self.process.poll() is None:
            self.press('QUIT')
            try:
                self.process.wait(10)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.sock.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('retroarch', type=Path)
    parser.add_argument('--runner', default='', help='for example, wine')
    parser.add_argument('--video-driver', default='glcore')
    parser.add_argument('--driver', default='ozone',
                        help='menu driver: ozone, xmb or glui')
    parser.add_argument('--movie', type=Path,
                        help='a movie to open in place of the picture')
    args = parser.parse_args()
    glsl = args.video_driver == 'gl'
    ext = 'glsl' if glsl else 'slang'
    sample = 'texture(Texture, uv)' if glsl else 'texture(Source, uv)'

    with tempfile.TemporaryDirectory(prefix='picture-shaders-') as directory:
        work = Path(directory).resolve()
        port = free_port()
        picture = work / 'pictures' / 'red.png'
        picture.parent.mkdir()
        picture.write_bytes(
            b'\x89PNG\r\n\x1a\n'
            + chunk(b'IHDR', struct.pack('>IIBBBBB', 64, 48, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress((b'\0' + b'\xff\0\0' * 64) * 48))
            + chunk(b'IEND', b''))
        if args.movie:
            picture = args.movie.resolve()
        presets = work / 'presets'
        presets.mkdir()
        for name, colour in (('a', 'vec3(1.0) - %s.rgb' % sample),
                             ('b', '%s.bgr' % sample)):
            (presets / (name + '.' + ext)).write_text(
                (GLSL if glsl else SLANG).replace('COLOUR', colour))
            (presets / (name + '.' + ext + 'p')).write_text(
                'shaders = "1"\nshader0 = "%s.%s"\n' % (name, ext))
        first = presets / ('a.' + ext + 'p')
        second = presets / ('b.' + ext + 'p')
        values = {
            'video_driver': args.video_driver, 'menu_driver': args.driver,
            'audio_driver': 'null', 'audio_enable': 'false',
            'input_joypad_driver': 'null', 'video_fullscreen': 'false',
            'video_vsync': 'false', 'video_threaded': 'false',
            'pause_nonactive': 'false', 'video_shader_enable': 'true',
            'video_shader_delay': '0', 'video_hdr_enable': 'false',
            'network_cmd_enable': 'true', 'network_cmd_port': str(port),
            'menu_show_start_screen': 'false',
            'menu_ignore_missing_assets': 'true',
            'config_save_on_exit': 'false',
            # a preset given at the start is up for the first frame
            'video_shader_deferred_loading': 'false',
            'history_list_enable': 'false',
            'quit_press_twice': 'false',
            'video_shader_dir': str(presets),
            'screenshot_directory': str(work),
        }
        cfg = work / 'retroarch.cfg'
        cfg.write_text(''.join('%s = "%s"\n' % (key, value.replace('\\', '/'))
                               for key, value in values.items()),
                       encoding='utf-8')
        command = shlex.split(args.runner) + [
            str(args.retroarch.resolve()), '-v', '--log-file',
            str(work / 'retroarch.log'), '-c', str(cfg),
            '--set-shader', str(first), str(picture)]
        frontend = Frontend(command, work, port)
        try:
            frontend.wait('the command port answers',
                          lambda: frontend.ask('VERSION') != '')
            frontend.toggle_opens_shaders(
                "the menu toggle opens the picture's shader options")
            print("[pass] the menu toggle opens the picture's shader options")
            frontend.back()
            if not frontend.title().startswith('Select File'):
                raise AssertionError('Back left the shader options for "%s"'
                                     % frontend.title())
            frontend.toggle_opens_shaders('Back returns to the picture')
            print('[pass] Back from the shader options returns to the picture')
            frontend.enter('Shader Parameters')
            frontend.press('MENU_TOGGLE')
            frontend.frames(3)
            if not frontend.title().startswith('Select File'):
                raise AssertionError('the menu toggle left a page of the '
                                     'shader options for "%s"'
                                     % frontend.title())
            frontend.toggle_opens_shaders('the menu toggle returns to the picture')
            print('[pass] the menu toggle returns from the shader options '
                  'to the picture')
            frontend.back()

            before = frontend.loads(second)
            frontend.press('SET_SHADER ' + str(second))
            frontend.wait('the preset set from outside is loaded',
                          lambda: frontend.loads(second) > before)
            frontend.frames(8)
            frontend.press('MENU_TOGGLE')
            frontend.frames(3)
            if frontend.title() != 'Shaders':
                raise AssertionError(
                    'the picture was gone after SET_SHADER: the menu toggle '
                    'left "%s"\n%s' % (frontend.title(),
                                       frontend.logged()[-4000:]))
            print('[pass] a preset set over the command port keeps the picture')
            frontend.back()

            before = frontend.loads(first)
            frontend.press('SET_SHADER ' + str(first) + ' \t')
            frontend.wait('a preset named with blanks after it is loaded',
                          lambda: frontend.loads(first) > before)
            print('[pass] SET_SHADER takes a path with blanks after it')
            before = frontend.loads(second)
            frontend.press('SET_SHADER ' + str(second))
            frontend.wait('the second preset is loaded again',
                          lambda: frontend.loads(second) > before)

            for hotkey, preset in (('SHADER_PREV', first),
                                   ('SHADER_NEXT', second)):
                before = frontend.loads(preset)
                frontend.press(hotkey)
                frontend.wait('%s loads %s' % (hotkey, preset.name),
                              lambda: frontend.loads(preset) > before)
            frontend.frames(8)
            frontend.press('MENU_TOGGLE')
            frontend.frames(3)
            if frontend.title() != 'Shaders':
                raise AssertionError('the picture was gone after the shader '
                                     'hotkeys: "%s"' % frontend.title())
            print('[pass] the next and previous shader hotkeys reach the picture')
            frontend.back()

            frontend.press('SHADER_TOGGLE')
            frontend.frames(8)
            frontend.press('MENU_TOGGLE')
            frontend.frames(3)
            if frontend.title() != 'Shaders':
                raise AssertionError('the picture was gone after the shader '
                                     'toggle: "%s"' % frontend.title())
            print('[pass] the shader toggle hotkey keeps the picture')
        finally:
            frontend.close()
    return 0


if __name__ == '__main__':
    sys.exit(main())
