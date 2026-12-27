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
E2E_DIR = os.path.join(HERE, '..', '..', 'cores', 'video_views', 'e2e')
STACK_SDR_INIT = os.path.join(E2E_DIR, 'pass.slangp')
STACK_SDR_RECOVER = os.path.join(E2E_DIR, 'screen_a.slangp')
# Stack HDR transitions: mode_name, video_hdr_mode, hdr-writing preset,
# drivers that advertise L2 blends on SDR presets.
STACK_CASES = (
    ('hdr10', '1', os.path.join(E2E_DIR, 'hdr10_pass.slangp'), ('d3d11',)),
    ('scrgb', '2', os.path.join(E2E_DIR, 'stack_scrgb.slangp'), ('d3d11',)),
)
# Secondary-window stack under HDR output with an SDR preset.
WINDOW_STACK_CASES = (
    ('hdr10', '1', ('d3d11',)),
    ('scrgb', '2', ('d3d11',)),
)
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
              fmt=None, port=None, extra_cfg=None):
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
        # a preset given at the start is up for the first frame
        'video_shader_deferred_loading': 'false',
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
    if port is not None:
        cfg['network_cmd_enable'] = 'true'
        cfg['network_cmd_port'] = str(port)
    if extra_cfg:
        cfg.update(extra_cfg)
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


def pq_encode(y):
    """ST.2084 PQ OETF for luminance normalized to 10000 nits."""
    m1 = 2610.0 / 16384.0
    m2 = 2523.0 / 32.0
    c1 = 3424.0 / 4096.0
    c2 = 2413.0 / 128.0
    c3 = 2392.0 / 128.0
    ym = max(y, 0.0) ** m1
    return ((c1 + c2 * ym) / (1.0 + c3 * ym)) ** m2


def sdr_to_hdr_byte(v, mode_name, paper_white=400.0, max_nits=1000.0):
    """Expected 8-bit swapchain code for grey SDR code v (0..255)."""
    lin = (v / 255.0) ** 2.4
    if mode_name == 'scrgb':
        out = min(max(lin * (paper_white / 80.0), 0.0), 1.0)
        return int(round(out * 255.0))
    peak_ratio = max_nits / paper_white
    if lin >= 0.0001:
        denom = max(1.0 - lin * (1.0 - 1.0 / peak_ratio), 0.0001)
        lin = lin / denom
    out = min(max(pq_encode(lin * (paper_white / 10000.0)), 0.0), 1.0)
    return int(round(out * 255.0))


def log_text_in(d):
    text = ''
    for f in sorted(os.listdir(d)):
        if f.endswith('.log'):
            with open(os.path.join(d, f), errors='replace') as fh:
                text += fh.read()
    return text


def center_rgb(shot):
    i = ((H // 2) * W + (W // 2)) * 3
    return (shot[i], shot[i + 1], shot[i + 2])


def wait_settled(display, ra, timeout=45):
    deadline = time.monotonic() + timeout
    last = None
    while time.monotonic() < deadline and ra.poll() is None:
        time.sleep(1.5)
        cur = grab(display)
        if cur is None:
            continue
        if cur == last:
            return cur
        last = cur
    return None


def wait_log(d, ra, pred, timeout=45):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and ra.poll() is None:
        if pred(log_text_in(d)):
            return True
        time.sleep(0.3)
    return pred(log_text_in(d))


def check_grey(errors, label, rgb, want, tol=6):
    if any(abs(c - want) > tol for c in rgb):
        errors.append('%s center pixel %s, want (%d, %d, %d) +/-%d'
                      % (label, rgb, want, want, want, tol))


def run_stack_case(exe, out_dir, driver, mode_name, mode, hdr_preset,
                   supports_blends):
    """Exercise SDR -> HDR-writing -> SDR preset transitions on stack_hdr."""
    name = '%s-%s-stack' % (driver, mode_name)
    d = tempfile.mkdtemp(prefix='ra-hdr-stack-')
    port = E2E.free_port()
    extra_cfg = {
        'video_hdr_paper_white_nits': '400',
        'video_hdr_max_nits': '1000',
        'video_hdr_use_display_peak': 'false',
        'video_hdr_expand_gamut': '0',
        'video_scale_integer': 'false',
        'aspect_ratio_index': '22',
        'video_smooth': 'false',
    }
    write_cfg(d, driver, mode, 'false', 'stack_hdr', True,
              port=port, extra_cfg=extra_cfg)
    display = ':%d' % (90 + os.getpid() % 50)
    xvfb = subprocess.Popen(['Xvfb', display, '-screen', '0',
                             '%dx%dx24' % (W, H)],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    env = dict(os.environ, DISPLAY=display, WINEDEBUG='-all',
               WINEDLLOVERRIDES='d3dcompiler_47=n', RETROARCH_DXGI_HDR='1')
    run_log = open(os.path.join(out_dir, name + '.run.log'), 'w')
    ra = None
    shots = {}
    errors = []
    try:
        time.sleep(1)
        ra = subprocess.Popen(
            ['wine', exe, '--config',
             winpath(os.path.join(d, 'retroarch.cfg')),
             '-L', winpath(E2E.CORE), '--verbose',
             '--set-shader=' + winpath(STACK_SDR_INIT)],
            cwd=os.path.dirname(exe), env=env,
            stdout=run_log, stderr=subprocess.STDOUT)
        if not wait_log(d, ra, lambda t: bool(E2E.STACK_RE.search(t))):
            errors.append('core never logged stack state in SDR init phase')
        shots['sdr0'] = wait_settled(display, ra)

        applied = len(E2E.SHADER_APPLIED_RE.findall(log_text_in(d)))
        E2E.send('SET_SHADER ' + winpath(hdr_preset), port)
        if not wait_log(d, ra, lambda t: (
                len(E2E.SHADER_APPLIED_RE.findall(t)) > applied)):
            errors.append('HDR preset %s never applied'
                          % os.path.basename(hdr_preset))
        if not wait_log(d, ra, lambda t: any(
                int(m[1]) == 1 and int(m[3], 16) == 0 and int(m[4], 16) == 0
                for m in E2E.STACK_RE.findall(t))):
            errors.append('core never entered baked phase=1 sent=0x0 under %s'
                          % os.path.basename(hdr_preset))
        shots['hdr'] = wait_settled(display, ra)

        applied = len(E2E.SHADER_APPLIED_RE.findall(log_text_in(d)))
        E2E.send('SET_SHADER ' + winpath(STACK_SDR_RECOVER), port)
        if not wait_log(d, ra, lambda t: (
                len(E2E.SHADER_APPLIED_RE.findall(t)) > applied)):
            errors.append('SDR recovery preset never applied')
        if supports_blends and not wait_log(d, ra, lambda t: any(
                int(m[1]) == 1 and int(m[3], 16) == 4 and int(m[4], 16) == 0
                for m in E2E.STACK_RE.findall(t))):
            errors.append('core never resumed sending layer after SDR recovery')
        shots['sdr1'] = wait_settled(display, ra)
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

    for tag, shot in shots.items():
        if shot is None:
            errors.append('no settled screen for phase %s' % tag)
            continue
        subprocess.run(['convert', '-size', '%dx%d' % (W, H), '-depth', '8',
                        'rgb:-',
                        os.path.join(out_dir, '%s-%s.png' % (name, tag))],
                       input=shot)

    caps = []
    for m in E2E.BLEND_RE.findall(text):
        val = int(m, 16)
        if not caps or caps[-1] != val:
            caps.append(val)
    matches = E2E.STACK_RE.findall(text)
    if sum(row[0] == '1' for row in matches) != 1:
        errors.append('expected one uninterrupted core run starting at frame 1')

    want_caps = [E2E.ALL_BLENDS, 0, E2E.ALL_BLENDS] if supports_blends else [0]
    if caps != want_caps:
        errors.append('blend masks %s, want %s'
                      % ([hex(v) for v in caps], [hex(v) for v in want_caps]))

    if shots.get('hdr') is not None:
        check_grey(errors, 'hdr preset', center_rgb(shots['hdr']), 100, tol=5)
    if supports_blends:
        if shots.get('sdr0') is not None:
            want0 = sdr_to_hdr_byte(100, mode_name)
            check_grey(errors, 'sdr init', center_rgb(shots['sdr0']),
                       want0, tol=6)
        if shots.get('sdr1') is not None:
            want1 = sdr_to_hdr_byte(28, mode_name)
            check_grey(errors, 'sdr recover', center_rgb(shots['sdr1']),
                       want1, tol=6)
    else:
        if shots.get('sdr1') is not None:
            want1 = sdr_to_hdr_byte(155, mode_name)
            check_grey(errors, 'control sdr recover',
                       center_rgb(shots['sdr1']), want1, tol=6)
    return errors


def grab_window(display, title):
    """(width, height, rgb_bytes) for the X11 window named title, or None."""
    x11 = E2E.x11_lib()
    dpy = x11.XOpenDisplay(display.encode())
    if not dpy:
        return None
    try:
        win = E2E.screen2_window(x11, dpy, title)
    finally:
        x11.XCloseDisplay(dpy)
    if win is None:
        return None
    p = subprocess.run(['import', '-display', display, '-window', hex(win),
                        'PNG24:-'], stdout=subprocess.PIPE,
                       stderr=subprocess.DEVNULL)
    if p.returncode or not p.stdout:
        return None
    return p.stdout


def run_window_stack_case(exe, out_dir, driver, mode_name, mode):
    """Route an intact SDR stack to a secondary HDR window under an SDR preset."""
    name = '%s-%s-window-stack' % (driver, mode_name)
    d = tempfile.mkdtemp(prefix='ra-hdr-winstack-')
    extra_cfg = {
        'video_hdr_paper_white_nits': '400',
        'video_hdr_max_nits': '1000',
        'video_hdr_use_display_peak': 'false',
        'video_hdr_expand_gamut': '0',
        'video_scale_integer': 'false',
        'aspect_ratio_index': '22',
        'video_smooth': 'false',
        'video_screen2_window_x': '600',
        'video_screen2_window_y': '300',
        'video_screen2_window_width': '320',
        'video_screen2_window_height': '160',
    }
    write_cfg(d, driver, mode, 'true', 'stack_window', True,
              extra_cfg=extra_cfg)
    display = ':%d' % (90 + os.getpid() % 50)
    xvfb = subprocess.Popen(['Xvfb', display, '-screen', '0',
                             '%dx%dx24' % (W, H)],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    env = dict(os.environ, DISPLAY=display, WINEDEBUG='-all',
               WINEDLLOVERRIDES='d3dcompiler_47=n', RETROARCH_DXGI_HDR='1')
    run_log = open(os.path.join(out_dir, name + '.run.log'), 'w')
    ra, shot, win_png = None, None, None
    errors = []
    try:
        time.sleep(1)
        ra = subprocess.Popen(
            ['wine', exe, '--config',
             winpath(os.path.join(d, 'retroarch.cfg')),
             '-L', winpath(E2E.CORE), '--verbose',
             '--set-shader=' + winpath(STACK_SDR_INIT)],
            cwd=os.path.dirname(exe), env=env,
            stdout=run_log, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + 90
        last = None
        while time.monotonic() < deadline and ra.poll() is None:
            time.sleep(2)
            cur = grab(display)
            wp = grab_window(display, E2E.BOTTOM_WINDOW)
            if cur is None or wp is None:
                last = None
                continue
            if cur == last:
                shot = cur
                win_png = wp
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
    if shot is None or win_png is None:
        return errors + ['no settled screen with %s' % E2E.BOTTOM_WINDOW.decode()]

    subprocess.run(['convert', '-size', '%dx%d' % (W, H), '-depth', '8',
                    'rgb:-', os.path.join(out_dir, name + '.png')],
                   input=shot)
    win_path = os.path.join(out_dir, name + '-window.png')
    with open(win_path, 'wb') as fh:
        fh.write(win_png)

    caps = []
    for m in E2E.BLEND_RE.findall(text):
        val = int(m, 16)
        if not caps or caps[-1] != val:
            caps.append(val)
    if caps != [E2E.ALL_BLENDS]:
        errors.append('blend masks %s, want [%s]'
                      % ([hex(v) for v in caps], hex(E2E.ALL_BLENDS)))

    w, h, bpp, rows = E2E.read_png(win_path)
    if (w, h) != (320, 160):
        errors.append('window shot is %dx%d, want 320x160' % (w, h))
        return errors

    def px(x, y):
        return tuple(rows[y][x * bpp:x * bpp + 3])

    def check_encoding(c200, c100, c50):
        errs = []
        red = px(26, 80)
        if abs(red[0] - c200) > 8 or red[1] > 8 or red[2] > 8:
            errs.append('left bezel %s, want (%d, 0, 0)' % (red, c200))
        green = px(294, 80)
        if green[0] > 8 or abs(green[1] - c200) > 8 or green[2] > 8:
            errs.append('right bezel %s, want (0, %d, 0)' % (green, c200))
        check_grey(errs, 'add', px(106, 40), c200, tol=8)
        check_grey(errs, 'plain', px(106, 120), c100, tol=8)
        check_grey(errs, 'multiply', px(213, 80), c50, tol=8)
        return errs

    # The secondary window encodes for its own display mode: HDR10/scRGB
    # where DXGI exposes color space on the secondary swapchain, or SDR
    # through the window HDR pass otherwise. All five stack probes must
    # match consistently in that encoding.
    hdr_errs = check_encoding(sdr_to_hdr_byte(200, mode_name),
                              sdr_to_hdr_byte(100, mode_name),
                              sdr_to_hdr_byte(50, mode_name))
    sdr_errs = check_encoding(200, 100, 50)
    if hdr_errs and sdr_errs:
        errors += hdr_errs
    # Main window shows HDR-encoded blue screen 1 (no duplicate art or bezels)
    mi = (270 * W + 240) * 3
    mrgb = (shot[mi], shot[mi + 1], shot[mi + 2])
    if not (mrgb[2] > mrgb[1] + 24 and mrgb[1] > mrgb[0] + 6):
        errors.append('main window (240,270) %s, want blue screen 1' % (mrgb,))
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
        for mode_name, mode, hdr_preset, blend_drivers in STACK_CASES:
            errors = run_stack_case(exe, out_dir, driver, mode_name, mode,
                                    hdr_preset, driver in blend_drivers)
            what = '%s %s stack' % (driver, mode_name)
            if errors:
                fails += 1
                print('FAIL %s' % what)
                for e in errors:
                    print('    ' + e)
            else:
                print('PASS %s' % what)
        for mode_name, mode, only in WINDOW_STACK_CASES:
            if driver not in only:
                continue
            errors = run_window_stack_case(exe, out_dir, driver, mode_name,
                                           mode)
            what = '%s %s window-stack' % (driver, mode_name)
            if errors:
                fails += 1
                print('FAIL %s' % what)
                for e in errors:
                    print('    ' + e)
            else:
                print('PASS %s' % what)
    print('d3d_hdr_views: %s' % ('%d case(s) failed' % fails if fails
                                  else 'all cases passed'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
