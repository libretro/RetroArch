#!/usr/bin/env python3
"""The music visualizer drawn through a real video driver's mesh path.

A WAV given on the command line opens in the menu's Media Player, and
its visualizer is a mesh each driver draws with its own mesh_draw: the
uniforms written where the GPU reads them, the MVP, the tint. The
visualizer_* tests in this directory stop at a recording driver; this
runs the shipping frontend on each driver named, on an Xvfb of its own,
with SDL2's dummy audio taking the mixer's output in real time.

Each run starts on a profile of its own, as a first start: the launch
covers the menu, and the first start's dialogs must not hold the
viewer back behind that cover.

Each driver must:
  - show the visualizer: enough lit, warm pixels where its scene is;
  - keep drawing it: two reads of the screen apart differ there;
  - log no Vulkan validation error (a VULKAN_DEBUG=1 build reports them)
    and no sanitizer finding, and not crash.

usage: live_run.py --retroarch ./retroarch [--log-dir DIR] DRIVER...
Exits 77 when Xvfb or ImageMagick's import is missing.
"""
import argparse
import math
import os
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import wave

W, H = 640, 480
# A lit pixel of the scene: warm, well above the dark backdrop
LIT_MIN = 400
MOVED_MIN = 200
BAD = ('Validation Error', 'ERROR: AddressSanitizer', 'runtime error:',
       'ERROR: LeakSanitizer')


def write_wav(path, seconds=40):
    """Tones stepping up a semitone four times a second"""
    rate = 44100
    out = bytearray()
    for i in range(rate * seconds):
        t = i / float(rate)
        f = 110.0 * 2.0 ** ((int(t * 4) % 24) / 12.0)
        v = int(9000 * math.sin(2 * math.pi * f * t)
                + 6000 * math.sin(2 * math.pi * f * 2.01 * t)
                * math.sin(t * 3))
        out += struct.pack('<hh', v, v)
    w = wave.open(path, 'wb')
    w.setnchannels(2)
    w.setsampwidth(2)
    w.setframerate(rate)
    w.writeframes(bytes(out))
    w.close()


def free_display():
    for n in range(90, 200):
        if not os.path.exists('/tmp/.X%d-lock' % n):
            return n
    raise RuntimeError('no free X display')


def grab(display):
    """The screen as RGB bytes, or None"""
    r = subprocess.run(['import', '-display', display, '-window', 'root',
                        '-depth', '8', 'rgb:-'],
                       stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    return r.stdout if r.returncode == 0 and len(r.stdout) == W * H * 3 \
        else None


def lit(rgb):
    """Pixels of the scene's warm light: grey text and black excluded"""
    n = 0
    for i in range(0, len(rgb), 3):
        r, b = rgb[i], rgb[i + 2]
        if r > 90 and r - b > 50:
            n += 1
    return n


def moved(a, b):
    n = 0
    for i in range(0, len(a), 3):
        if abs(a[i] - b[i]) + abs(a[i + 1] - b[i + 1]) \
                + abs(a[i + 2] - b[i + 2]) > 24:
            n += 1
    return n


def run(retroarch, driver, wav, log_dir):
    work = tempfile.mkdtemp(prefix='visualizer-%s-' % driver)
    cfg = os.path.join(work, 'retroarch.cfg')
    with open(cfg, 'w') as f:
        for k, v in (
                ('video_driver', driver), ('menu_driver', 'xmb'),
                ('video_threaded', 'false'), ('video_fullscreen', 'false'),
                ('video_windowed_position_width', str(W)),
                ('video_windowed_position_height', str(H)),
                ('audio_driver', 'sdl2'), ('input_driver', 'x'),
                ('builtin_mediaplayer_enable', 'true'),
                ('core_info_directory', work), ('libretro_directory', work),
                ('assets_directory', work), ('playlist_directory', work),
                ('content_music_history_path',
                 os.path.join(work, 'music.lpl')),
                ('menu_show_core_updater', 'false')):
            f.write('%s = "%s"\n' % (k, v))
    n = free_display()
    display = ':%d' % n
    xvfb = subprocess.Popen(['Xvfb', display, '-screen', '0',
                             '%dx%dx24' % (W, H), '-nolisten', 'tcp'],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    env = dict(os.environ, DISPLAY=display, SDL_AUDIODRIVER='dummy',
               XDG_RUNTIME_DIR=work, LIBGL_ALWAYS_SOFTWARE='1',
               HOME=work)
    env.pop('WAYLAND_DISPLAY', None)
    log_path = os.path.join(log_dir, 'visualizer-%s.log' % driver)
    errors = []
    proc = None
    try:
        for _ in range(50):
            if os.path.exists('/tmp/.X11-unix/X%d' % n):
                break
            time.sleep(0.1)
        log = open(log_path, 'w')
        proc = subprocess.Popen([retroarch, '-v', '--config=' + cfg, wav],
                                env=env, stdout=log,
                                stderr=subprocess.STDOUT)
        first, count = None, 0
        deadline = time.time() + 60
        while time.time() < deadline and proc.poll() is None:
            time.sleep(1.0)
            shot = grab(display)
            if shot and lit(shot) >= LIT_MIN:
                first, count = shot, lit(shot)
                break
        if first is None or proc.poll() is not None:
            subprocess.run(['import', '-display', display, '-window', 'root',
                            os.path.join(log_dir,
                                         'visualizer-%s.png' % driver)],
                           stderr=subprocess.DEVNULL)
        if proc.poll() is not None:
            errors.append('exited early (%d)' % proc.returncode)
        elif first is None:
            errors.append('no visualizer on screen within 60 s')
        else:
            time.sleep(1.5)
            second = grab(display)
            m = moved(first, second) if second else 0
            print('  %s: %d lit pixels, %d moved' % (driver, count, m))
            if m < MOVED_MIN:
                errors.append('visualizer not redrawn (%d pixels moved)'
                              % m)
    finally:
        if proc and proc.poll() is None:
            proc.send_signal(signal.SIGINT)
            try:
                proc.wait(timeout=20)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                errors.append('did not quit on SIGINT')
        xvfb.terminate()
        xvfb.wait()
        shutil.rmtree(work, ignore_errors=True)
    if proc and proc.returncode not in (0, None) and proc.returncode < 0 \
            and -proc.returncode != signal.SIGINT:
        errors.append('killed by signal %d' % -proc.returncode)
    with open(log_path, errors='replace') as f:
        for line in f:
            if any(b in line for b in BAD):
                errors.append(line.strip())
                break
    return errors


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--retroarch', required=True)
    p.add_argument('--log-dir')
    p.add_argument('drivers', nargs='+')
    a = p.parse_args()
    if not shutil.which('Xvfb') or not shutil.which('import'):
        print('skip: needs Xvfb and ImageMagick import')
        return 77
    retroarch = os.path.abspath(a.retroarch)
    log_dir = a.log_dir or tempfile.mkdtemp(prefix='visualizer-logs-')
    os.makedirs(log_dir, exist_ok=True)
    wav = os.path.join(log_dir, 'tones.wav')
    write_wav(wav)
    failed = 0
    for driver in a.drivers:
        errors = run(retroarch, driver, wav, log_dir)
        if errors:
            failed += 1
            print('FAIL %s: %s' % (driver, '; '.join(errors)))
        else:
            print('ok   %s' % driver)
    print('logs in %s' % log_dir)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
