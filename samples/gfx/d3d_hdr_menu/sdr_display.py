#!/usr/bin/env python3
"""Video > HDR stays as set on a display that cannot show HDR (D3D11, D3D12).

Whether the display can show HDR is the driver's to find out; the setting
is the user's, and a config saved on exit keeps it, so the next run on an
HDR display comes up in HDR.

retroarch.exe runs under Wine (vkd3d, lavapipe) on an Xvfb screen of its
own, which no DXGI output reports as HDR (RETROARCH_DXGI_HDR unset), with
HDR10 and then scRGB asked for and the config saved on exit, for 120
frames of the menu each. Each run must exit cleanly with the saved config
still at the mode asked, having rebuilt its swapchain no more than a few
times, and leave it at the SDR format the driver made it with: a rebuild
for the mode asked would take the HDR format on a display that cannot
show it.

Rebuilds are the driver's ResizeBuffers calls, which Wine's dxgi trace
channel logs on entry with the format asked (":trace:dxgi:" and the
swapchain's method, d3d11_swapchain_ResizeBuffers and the like). The
swapchain's creation is not traced with its format, so the format is
the last rebuild's, or the one made at init when there was none. Calls
are counted by the method's name alone, Present calls too, and a
ResizeBuffers line whose format cannot be read fails, so a trace worded
otherwise fails instead of counting nothing.

Usage: sdr_display.py <retroarch.exe> <output dir> [driver ...]
       (drivers: d3d11 d3d12, both by default)

Needs wine, Xvfb and a D3DCompiler_47.dll Wine can load (vkd3d's, next to
retroarch.exe, as Windows-wine-views.yml builds it).
"""

import os
import re
import subprocess
import sys
import time

FRAMES = 120
TIMEOUT = 120
# HDR10 and scRGB
MODES = ('1', '2')
# A few for the window settling; a rebuild each frame is FRAMES
MAX_REBUILDS = 8
# video_swapchain_bit_depth's default, 8-bit
SDR_FORMAT = 'DXGI_FORMAT_R8G8B8A8_UNORM'
RESIZE = re.compile(r':trace:dxgi:\w+_ResizeBuffers1? ')
FORMAT = re.compile(r'\bformat (DXGI_FORMAT_\w+)')
PRESENT = re.compile(r':trace:dxgi:\w+_Present1? ')


def winpath(v):
    return 'Z:' + v if v.startswith('/') else v


def write_cfg(path, out_dir, driver, mode):
    cfg = {
        'video_driver': driver,
        'video_context_driver': '',
        'menu_driver': 'rgui',
        'video_hdr_mode': mode,
        'config_save_on_exit': 'true',
        'video_threaded': 'false',
        'video_fullscreen': 'false',
        'menu_enable_widgets': 'false',
        'rgui_show_start_screen': 'false',
        'audio_enable': 'false',
        'audio_driver': 'null',
        'microphone_enable': 'false',
        'microphone_driver': 'null',
        'input_joypad_driver': 'null',
        'input_autodetect_enable': 'false',
        'pause_nonactive': 'false',
        'confirm_quit': 'false',
        'gamemode_enable': 'false',
        'suspend_screensaver_enable': 'false',
        'log_to_file': 'false',
        'savefile_directory': winpath(out_dir),
        'savestate_directory': winpath(out_dir),
        'system_directory': winpath(out_dir),
        'cache_directory': winpath(out_dir),
        'playlist_directory': winpath(out_dir),
        'thumbnails_directory': winpath(out_dir),
        'screenshot_directory': winpath(out_dir),
    }
    with open(path, 'w') as f:
        for k in sorted(cfg):
            f.write('%s = "%s"\n' % (k, cfg[k]))


def saved_hdr_mode(path):
    with open(path) as f:
        for line in f:
            m = re.match(r'\s*video_hdr_mode\s*=\s*"([^"]*)"', line)
            if m:
                return m.group(1)
    return None


def dxgi_calls(path):
    """ResizeBuffers and Present calls in a run's log, the format of the
    last ResizeBuffers (None without one) and the ResizeBuffers lines
    whose format could not be read"""
    resizes = presents = unread = 0
    last = None
    with open(path, errors='replace') as f:
        for line in f:
            if RESIZE.search(line):
                resizes += 1
                m = FORMAT.search(line)
                if m:
                    last = m.group(1)
                else:
                    unread += 1
            elif PRESENT.search(line):
                presents += 1
    return resizes, presents, last, unread


def run(exe, out_dir, driver, mode):
    """Exit code (None on timeout), the saved video_hdr_mode, and
    dxgi_calls() of the run's log"""
    name = '%s-hdr%s' % (driver, mode)
    cfg = os.path.join(out_dir, name + '.cfg')
    write_cfg(cfg, out_dir, driver, mode)
    display = ':%d' % (90 + os.getpid() % 50)
    overrides = 'd3dcompiler_47=n'
    if os.environ.get('WINEDLLOVERRIDES'):
        overrides = os.environ['WINEDLLOVERRIDES'] + ';' + overrides
    env = dict(os.environ, DISPLAY=display, WINEDEBUG='-all,trace+dxgi',
               WINEDLLOVERRIDES=overrides)
    env.pop('RETROARCH_DXGI_HDR', None)
    log_path = os.path.join(out_dir, name + '.log')
    xvfb = log = ra = None
    code = None
    try:
        xvfb = subprocess.Popen(['Xvfb', display, '-screen', '0',
                                 '960x540x24'],
                                stdout=subprocess.DEVNULL,
                                stderr=subprocess.DEVNULL)
        log = open(log_path, 'w')
        time.sleep(1)
        ra = subprocess.Popen(['wine', exe, '--config', winpath(cfg), '-v',
                               '--max-frames=%d' % FRAMES],
                              cwd=os.path.dirname(exe), env=env,
                              stdout=log, stderr=subprocess.STDOUT)
        try:
            code = ra.wait(timeout=TIMEOUT)
        except subprocess.TimeoutExpired:
            pass
    finally:
        if ra and ra.poll() is None:
            ra.kill()
            ra.wait()
        subprocess.run(['wineserver', '-k'], env=env,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        if xvfb:
            xvfb.kill()
            xvfb.wait()
        if log:
            log.close()
    return (code, saved_hdr_mode(cfg)) + dxgi_calls(log_path)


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
        for asked in MODES:
            what = '%s, video_hdr_mode "%s"' % (driver, asked)
            code, mode, resizes, presents, last, unread = run(
                exe, out_dir, driver, asked)
            if code is None:
                print('FAIL %s: still running after %d s' % (what, TIMEOUT))
                fails += 1
            elif code != 0:
                print('FAIL %s: exit code %d' % (what, code))
                fails += 1
            if mode != asked:
                print('FAIL %s: saved video_hdr_mode = %s'
                      % (what, '"%s"' % mode if mode is not None
                         else 'nothing'))
                fails += 1
            elif code == 0:
                print('PASS %s: kept in the saved config on an SDR display'
                      % what)
            if not presents:
                print('FAIL %s: no Present in the dxgi trace, so no count of'
                      ' swapchain rebuilds and no format' % what)
                fails += 1
                continue
            if resizes > MAX_REBUILDS:
                print('FAIL %s: swapchain rebuilt %d times in %d presents'
                      % (what, resizes, presents))
                fails += 1
            else:
                print('PASS %s: swapchain rebuilt %d times in %d presents'
                      % (what, resizes, presents))
            if unread:
                print('FAIL %s: %d ResizeBuffers line(s) in the dxgi trace'
                      ' with no format to read' % (what, unread))
                fails += 1
            elif last and last != SDR_FORMAT:
                print('FAIL %s: swapchain left at %s on an SDR display,'
                      ' not %s' % (what, last, SDR_FORMAT))
                fails += 1
            else:
                print('PASS %s: swapchain at %s' % (what, last or
                                                    'the format made at init'))
    print('sdr_display: %s' % ('%d check(s) failed' % fails if fails
                                else 'all checks passed'))
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
