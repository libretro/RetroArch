#!/usr/bin/env python3
"""Views and screen windows under HDR output on D3D11 and D3D12, end to
end.

Under HDR output both drivers draw a core's views into their back
buffer, which the HDR pass encodes into the swapchain, and give each
screen window its own display's HDR mode: an HDR swapchain of its own,
reached through the window's own HDR pass. Views used to be switched
off under HDR, and screen windows with them.

retroarch.exe runs under Wine (vkd3d, lavapipe) on an Xvfb screen of its
own, with the display taken as HDR-capable (RETROARCH_DXGI_HDR=1), on
samples/cores/video_views' DS map: screen 1 green, screen 2 yellow. For
each driver, with HDR10 and with scRGB out:

- main: both screens in the main window. The driver must log that it
  drew the views, and both screens must show in their colours.
- window: screen 2 in a window of its own. The main window must show
  screen 1, the window screen 2, each in its colour.
- none, HDR10 only: the core's noshader screens, screen 2 drawn without
  a shader, under half.slangp, a main preset that writes HDR10 and halves
  each code. The HDR pass reads the views as that preset's output, so
  both screens must show the same halved codes: a screen drawn past the
  preset would show its own codes, twice as bright.
- image, HDR10 and d3d11 only (d3d12 draws no image screens): the
  core's image screens under half.slangp, screen 3 a picture on Same as
  Game, which goes through a copy of the preset. Its red and blue
  quarters must show, at screen 1's halved codes.
- source: the core's frame in HDR10 under HDR10 out, and in scRGB under
  scRGB out, with the screens laid out side by side. Neither driver
  draws views from an HDR10 frame, nor d3d11 from an scRGB one: the core
  must be told no PRESENTS, SCREENS or IMAGES, and its frame must show
  whole, its screens one above the other. d3d12 draws views from an
  scRGB frame, as main has them.

Colours are judged by hue, not by value: what Wine shows of an HDR
swapchain is its codes (PQ for HDR10, clamped linear for scRGB), and
both keep green green and yellow yellow. Neither may log a window that
can't be drawn or made, or an HDR pass that can't be made.

Usage: run.py <retroarch.exe> <output dir> [driver ...]
       (drivers: d3d11 d3d12, both by default)

Needs wine, Xvfb, ImageMagick, the core built as a DLL
(samples/cores/video_views, as Windows-wine-views.yml builds it) and a
D3DCompiler_47.dll Wine can load next to retroarch.exe.
"""

import ctypes
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location(
    'views_e2e', os.path.join(HERE, '..', '..', 'cores', 'video_views',
                              'e2e', 'run.py'))
E2E = importlib.util.module_from_spec(_spec)
os.environ['RA_E2E_WINE'] = '1'
_spec.loader.exec_module(E2E)

W, H = 960, 540
MODES = (('hdr10', '1'), ('scrgb', '2'))
LAYOUTS = (('main', 'false'), ('window', 'true'))
# Lines no case may log
ABSENT = ("A screen window can't be drawn", "A screen window can't be made",
          "A screen window's HDR pass can't be made", "Views can't")
# Shares of the main window's pixels each screen must take at least
MAIN_SHARE = 0.05
# Of the points read on screen 2's window, the share that must be yellow
WINDOW_SHARE = 0.75
HALF = os.path.join(HERE, 'half.slangp')
# The most the two screens' brightest codes may differ by under HALF
HALF_SPREAD = 32
# Cases under HALF, HDR10 only: name, video_views_test_screens, drivers
HALF_CASES = (('none', 'noshader', ('d3d11', 'd3d12')),
              ('image', 'image', ('d3d11',)))
# The share of the main window each of the picture's red and blue
# quarters must take at least
IMAGE_SHARE = 0.002
# The core's frame in an HDR format (video_views_test_format) under the
# HDR output of its kind: format, mode, the drivers that draw views
SOURCE_CASES = (('hdr10', '1', ()), ('scrgb', '2', ('d3d12',)))
# The core's ds frame drawn whole: screen 1 above screen 2, black where
# the views, side by side, would put screen 1. (x, y, hue or 'black')
WHOLE_POINTS = ((480, 135, 'green'), (480, 405, 'yellow'), (100, 270, 'black'))


def winpath(v):
    return 'Z:' + v.replace('/', '\\') if v.startswith('/') else v


def hue(r, g, b):
    """'green', 'yellow' or None"""
    if g > r + 12 and g > b + 12:
        return 'green'
    if min(r, g) > b + 24 and abs(r - g) < 32:
        return 'yellow'
    return None


def write_cfg(d, driver, mode, windows, screens=None, preset=False,
              fmt=None):
    cfg = {
        'video_driver': driver,
        'video_context_driver': '',
        'input_driver': 'dinput',
        'input_joypad_driver': 'null',
        'input_autodetect_enable': 'false',
        'menu_driver': 'rgui',
        'menu_enable_widgets': 'false',
        'ui_menubar_enable': 'false',
        'video_fullscreen': 'true',
        'video_windowed_fullscreen': 'true',
        'video_font_enable': 'false',
        'video_stereo_mode': '0',
        # Side by side for a core's HDR frame, so that its views and the
        # frame drawn whole differ
        'video_screen_layout': '1' if fmt else '0',
        'video_windows_enable': windows,
        # Screen 2's window in the lower right, clear of most of the main
        # window, at a size the points read on it fit in
        'video_screen2_window_x': '600',
        'video_screen2_window_y': '300',
        'video_screen2_window_width': '320',
        'video_screen2_window_height': '220',
        'video_hdr_mode': mode,
        'video_threaded': 'false',
        'audio_enable': 'false',
        'audio_driver': 'null',
        'microphone_enable': 'false',
        'microphone_driver': 'null',
        'pause_nonactive': 'false',
        'confirm_quit': 'false',
        'config_save_on_exit': 'false',
        'rgui_show_start_screen': 'false',
        'cheevos_enable': 'false',
        'history_list_enable': 'false',
        'global_core_options': 'true',
        'core_options_path': winpath(os.path.join(d, 'opts.cfg')),
        'log_dir': winpath(d),
        'log_to_file': 'true',
        'savefile_directory': winpath(d),
        'savestate_directory': winpath(d),
        'system_directory': winpath(d),
        'cache_directory': winpath(d),
        'playlist_directory': winpath(d),
    }
    if preset:
        cfg['video_shader_enable'] = 'true'
    with open(os.path.join(d, 'retroarch.cfg'), 'w') as f:
        for k in sorted(cfg):
            f.write('%s = "%s"\n' % (k, cfg[k]))
    with open(os.path.join(d, 'opts.cfg'), 'w') as f:
        f.write('video_views_test_map = "ds"\n'
                'video_views_test_hw = "off"\n')
        if screens:
            f.write('video_views_test_screens = "%s"\n' % screens)
        if fmt:
            f.write('video_views_test_format = "%s"\n' % fmt)


def status_errors(text, views):
    """The views status the core logged, against whether @views are
    drawn: PRESENTS and SCREENS once up, or nothing of them ever"""
    statuses = E2E.STATUS_RE.findall(text)
    if not statuses:
        return ['the core logged no views status']
    for presents, _, _, screens, images in statuses:
        if not views and '1' in (presents, screens, images):
            return ['the core was told presents=%s screens=%s images=%s'
                    % (presents, screens, images)]
    if views and (statuses[-1][0], statuses[-1][3]) != ('1', '1'):
        return ['the core was last told presents=%s screens=%s'
                % (statuses[-1][0], statuses[-1][3])]
    return []


def whole_errors(shot, text):
    """The frame drawn whole, not as views"""
    errors = []
    if 'Views drawn straight from the frame.' in text:
        errors.append('views drawn from the frame')
    for x, y, want in WHOLE_POINTS:
        i = (y * W + x) * 3
        rgb = tuple(shot[i:i + 3])
        got = 'black' if max(rgb) < 16 else hue(*rgb)
        if got != want:
            errors.append('the frame is not drawn whole: (%d, %d) reads %s, '
                          'not %s' % (x, y, rgb, want))
    return errors


def grab(display):
    """The screen as rows of (r, g, b) bytes, or None"""
    p = subprocess.run(['import', '-display', display, '-window', 'root',
                        '-depth', '8', 'rgb:-'], stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    if p.returncode or len(p.stdout) != W * H * 3:
        return None
    return p.stdout


def shares(shot):
    """The shares of green and yellow pixels in a root grab"""
    n = {'green': 0, 'yellow': 0, None: 0}
    for i in range(0, len(shot), 3 * 7):
        n[hue(shot[i], shot[i + 1], shot[i + 2])] += 1
    total = float(sum(n.values()))
    return n['green'] / total, n['yellow'] / total


def brightest(shot):
    """The brightest code of the green and of the yellow pixels"""
    top = {'green': 0, 'yellow': 0, None: 0}
    for i in range(0, len(shot), 3 * 7):
        r, g, b = shot[i], shot[i + 1], shot[i + 2]
        c = hue(r, g, b)
        top[c] = max(top[c], g if c == 'green' else max(r, g))
    return top['green'], top['yellow']


def picture(shot):
    """The shares of red and of blue pixels in a root grab, and the
    brightest red code"""
    red, blue, top, total = 0, 0, 0, 0
    for i in range(0, len(shot), 3 * 7):
        r, g, b = shot[i], shot[i + 1], shot[i + 2]
        total += 1
        if r > g + 24 and r > b + 24:
            red += 1
            top = max(top, r)
        elif b > r + 24 and b > g + 24:
            blue += 1
    return red / float(total), blue / float(total), top


def window_yellow(display, shot):
    """The share of a grid of points on screen 2's window that read
    yellow in the screen grab @shot, where the window is; None without
    the window"""
    x11 = E2E.x11_lib()
    dpy = x11.XOpenDisplay(display.encode())
    if not dpy:
        return None
    try:
        win = E2E.screen2_window(x11, dpy)
        if win is None:
            return None
        x, y, child = ctypes.c_int(), ctypes.c_int(), ctypes.c_ulong()
        x11.XTranslateCoordinates(dpy, win, x11.XDefaultRootWindow(dpy), 0,
                                  0, ctypes.byref(x), ctypes.byref(y),
                                  ctypes.byref(child))
    finally:
        x11.XCloseDisplay(dpy)
    yellow, points = 0, 0
    for py in range(y.value + 16, y.value + 112, 16):
        for px in range(x.value + 16, x.value + 144, 16):
            if not (0 <= px < W and 0 <= py < H):
                continue
            i = (py * W + px) * 3
            points += 1
            if hue(shot[i], shot[i + 1], shot[i + 2]) == 'yellow':
                yellow += 1
    return yellow / float(points) if points else None


def run_case(exe, out_dir, driver, mode_name, mode, layout, windows,
             screens=None, preset=None, source=None):
    """A case's errors. source, (format, whether views are drawn), has
    the core send its frame in that format."""
    name = '%s-%s-%s' % (driver, mode_name, layout)
    d = tempfile.mkdtemp(prefix='ra-hdr-views-')
    write_cfg(d, driver, mode, windows, screens, preset is not None,
              source[0] if source else None)
    display = ':%d' % (90 + os.getpid() % 50)
    xvfb = subprocess.Popen(['Xvfb', display, '-screen', '0',
                             '%dx%dx24' % (W, H)],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    env = dict(os.environ, DISPLAY=display, WINEDEBUG='-all',
               WINEDLLOVERRIDES='d3dcompiler_47=n', RETROARCH_DXGI_HDR='1')
    run_log = open(os.path.join(out_dir, name + '.run.log'), 'w')
    ra, shot, window = None, None, None
    errors = []
    try:
        time.sleep(1)
        ra = subprocess.Popen(['wine', exe, '--config',
                               winpath(os.path.join(d, 'retroarch.cfg')),
                               '-L', winpath(E2E.CORE), '--verbose']
                              + (['--set-shader=' + winpath(preset)]
                                 if preset else []),
                              cwd=os.path.dirname(exe), env=env,
                              stdout=run_log, stderr=subprocess.STDOUT)
        # Settled: the same screen twice, two seconds apart, with screen
        # 2's window up where one is wanted
        deadline = time.monotonic() + 90
        last = None
        while time.monotonic() < deadline and ra.poll() is None:
            time.sleep(2)
            cur = grab(display)
            if cur is None:
                continue
            if windows == 'true':
                window = window_yellow(display, cur)
                if window is None:
                    last = None
                    continue
            if cur == last:
                shot = cur
                break
            last = cur
    finally:
        if ra and ra.poll() is None:
            ra.kill()
        subprocess.run(['wineserver', '-k'], env=env,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        xvfb.kill()
        xvfb.wait()
        run_log.close()
    text = ''
    for f in sorted(os.listdir(d)):
        if f.endswith('.log'):
            shutil.copy(os.path.join(d, f),
                        os.path.join(out_dir, '%s.%s' % (name, f)))
            with open(os.path.join(d, f), errors='replace') as fh:
                text += fh.read()
    shutil.rmtree(d, ignore_errors=True)
    errors += ['"%s" in the log' % line for line in ABSENT if line in text]
    if source:
        errors += status_errors(text, source[1])
    if shot is None:
        return errors + ['no settled screen'
                         + (" with screen 2's window" if windows == 'true'
                            else '')]
    subprocess.run(['convert', '-size', '%dx%d' % (W, H), '-depth', '8',
                    'rgb:-', os.path.join(out_dir, name + '.png')],
                   input=shot)
    green, yellow = shares(shot)
    if green < MAIN_SHARE:
        errors.append('screen 1 does not show green in the main window '
                      '(%.1f%% of it)' % (green * 100))
    if source and not source[1]:
        errors += whole_errors(shot, text)
        if yellow < MAIN_SHARE:
            errors.append('screen 2 does not show yellow in the main window '
                          '(%.1f%% of it)' % (yellow * 100))
    elif preset and screens == 'image':
        top = brightest(shot)
        red, blue, top_red = picture(shot)
        if red < IMAGE_SHARE or blue < IMAGE_SHARE:
            errors.append("screen 3's picture does not show (red %.2f%%, "
                          'blue %.2f%% of the window)'
                          % (red * 100, blue * 100))
        elif abs(top[0] - top_red) > HALF_SPREAD:
            errors.append("screen 3's picture shows other codes than "
                          'screen 1 under the preset: green %d, red %d'
                          % (top[0], top_red))
    elif preset:
        top = brightest(shot)
        if abs(top[0] - top[1]) > HALF_SPREAD:
            errors.append('the screens show different codes under the '
                          'preset: green %d, yellow %d' % top)
    elif windows == 'false':
        if 'Views drawn straight from the frame.' not in text:
            errors.append('no views drawn: "Views drawn straight from the '
                          'frame." not in the log')
        if yellow < MAIN_SHARE:
            errors.append('screen 2 does not show yellow in the main window '
                          '(%.1f%% of it)' % (yellow * 100))
    elif window is None or window < WINDOW_SHARE:
        errors.append("screen 2's window does not show yellow (%.0f%% of "
                      'its points)' % (window * 100))
    return errors


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    exe = os.path.abspath(sys.argv[1])
    out_dir = os.path.abspath(sys.argv[2])
    drivers = sys.argv[3:] or ['d3d11', 'd3d12']
    os.makedirs(out_dir, exist_ok=True)
    fails = 0
    for driver in drivers:
        for mode_name, mode in MODES:
            for layout, windows in LAYOUTS:
                errors = run_case(exe, out_dir, driver, mode_name, mode,
                                  layout, windows)
                what = '%s %s %s' % (driver, mode_name, layout)
                if errors:
                    fails += 1
                    print('FAIL %s' % what)
                    for e in errors:
                        print('    ' + e)
                else:
                    print('PASS %s' % what)
        for name, screens, only in HALF_CASES:
            if driver not in only:
                continue
            errors = run_case(exe, out_dir, driver, 'hdr10', '1', name,
                              'false', screens, HALF)
            if errors:
                fails += 1
                print('FAIL %s hdr10 %s' % (driver, name))
                for e in errors:
                    print('    ' + e)
            else:
                print('PASS %s hdr10 %s' % (driver, name))
        for fmt, mode, views in SOURCE_CASES:
            errors = run_case(exe, out_dir, driver, fmt, mode, 'source',
                              'false', source=(fmt, driver in views))
            if errors:
                fails += 1
                print('FAIL %s %s source' % (driver, fmt))
                for e in errors:
                    print('    ' + e)
            else:
                print('PASS %s %s source' % (driver, fmt))
    print('d3d_hdr_views: %s' % ('%d case(s) failed' % fails if fails
                                  else 'all cases passed'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
