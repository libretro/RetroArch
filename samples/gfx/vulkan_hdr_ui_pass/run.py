#!/usr/bin/env python3
"""The Vulkan driver's HDR10 frame under the validation layer, end to end.

The shipping frontend, built VULKAN_DEBUG=1, runs a software core on
lavapipe under an Xvfb of depth 30. fake_hdr_layer.c pairs the surface's
10-bit format with the HDR10 colour space, so the driver selects an HDR10
swapchain and takes its whole HDR path. Each case then draws the frame a
different way:

  shader-menu        a two-pass preset and the menu open: the game is
                     rendered to the offscreen buffer and composited,
                     then the UI is drawn into the SDR UI layer and
                     composited over it.
  shader-statistics  the same with the statistics overlay as the UI.
  shader-message     the same with an OSD message (the FPS counter).
  shader-plain       the preset with no UI: no UI layer at all.
  shader-menu-threaded
                     shader-menu with the driver on the video thread.
  stock-menu         no preset, the menu open: the frame goes straight
                     to the swapchain and the UI layer follows.

With a preset and any UI, the UI layer's render pass was left open
before the composite recorded its barriers and began its own render
pass inside it; the validation layer reports both. Every case must
select the HDR swapchain its surface offers, take the HDR path it is
meant to, and log no validation error.

The scrgb-only cases run on a surface with scRGB and no HDR10
(FAKE_HDR_SCRGB_ONLY=1, the layer's FAKE_HDR_SURFACES=scrgb: it stands
an FP16 swapchain in front of the real one), asking HDR10 or scRGB;
hdr10-only-scrgb-menu asks scRGB on the HDR10 surface. Each must come up
in the encoding its surface offers, warn once when that is not the one
asked, and run every HDR pass in it. The -pq cases have the core send
HDR10 PQ (HDR_UI_CORE_PQ=1). scrgb-only-hdr10-rebuilt has every 20th
present report suboptimal (FAKE_HDR_SUBOPTIMAL_EVERY), so the swapchain
is rebuilt with the same outcome; the warning must still be logged once.

The display- cases leave Game Screens off, so X11 lists no displays
and the main window takes the remembered display's own mode over
Video > HDR's: HDR10 there must make an HDR10 swapchain, Off there an
SDR one, and its own Brightness must light the brightest pixel of the
GPU screenshot taken at the last frame.

The shader-later cases leave the preset to the background load. Its
final pass must be built for the buffer it draws into, not built again
when the preset goes on screen; when the surface then stops offering
HDR10 (FAKE_HDR_DROP_AFTER) that pass alone is built again.

usage: run.py --retroarch ./retroarch --log-dir DIR [--only REGEX]
Needs Xvfb, lavapipe (VK_DRIVER_FILES is set to it when it is found)
and the Khronos validation layer. Exits 77 when Xvfb is missing.
"""
import argparse
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LVP = '/usr/share/vulkan/icd.d/lvp_icd.json'

# A two-pass preset: the driver runs a custom chain, which emits SDR,
# so HDR10 output goes through the offscreen buffer and the composite.
PASS = r'''#version 450
layout(std140, set = 0, binding = 0) uniform UBO
{
   mat4 MVP;
} global;

#pragma stage vertex
layout(location = 0) in vec4 Position;
layout(location = 1) in vec2 TexCoord;
layout(location = 0) out vec2 vTexCoord;

void main()
{
   gl_Position = global.MVP * Position;
   vTexCoord   = TexCoord;
}

#pragma stage fragment
layout(location = 0) in vec2 vTexCoord;
layout(location = 0) out vec4 FragColor;
layout(set = 0, binding = 2) uniform sampler2D Source;

void main()
{
   FragColor = vec4(texture(Source, vTexCoord).rgb, 1.0);
}
'''

PRESET = '''shaders = 2
shader0 = pass.slang
filter_linear0 = false
scale_type0 = source
scale0 = 1.0
shader1 = pass.slang
filter_linear1 = true
'''

# The main window's display, remembered as ra-e2e, with a slot of its own.
DISPLAY = {'video_windows_enable': 'false',
           'video_hdr_main_display': 'ra-e2e',
           'video_hdr_display1_name': 'ra-e2e'}

# The preset loaded beside the frames, and the driver's debug lines.
LATER = {'video_shader_deferred_loading': 'true', 'frontend_log_level': '0'}
RETARGET = 'final pass draws into another target'

# name, preset, settings, open the menu, UI drawn, surface, environment,
# HDR expected. OSD text is off except in the message case, so the menu
# is the only UI the menu cases draw and the plain case draws none.
CASES = [
    ('shader-menu', True, {}, True, True, 'hdr10', {}, True),
    ('shader-statistics', True, {'statistics_show': 'true'}, False, True,
     'hdr10', {}, True),
    ('shader-message', True,
     {'fps_show': 'true', 'video_font_enable': 'true'}, False, True,
     'hdr10', {}, True),
    ('shader-plain', True, {}, False, False, 'hdr10', {}, True),
    ('shader-menu-threaded', True, {'video_threaded': 'true'}, True, True,
     'hdr10', {}, True),
    ('shader-later', True, LATER, False, False, 'hdr10', {}, True),
    ('shader-later-threaded', True, dict(LATER, video_threaded='true'),
     False, False, 'hdr10', {}, True),
    ('shader-later-scrgb', True, dict(LATER, video_hdr_mode='2'), False,
     False, 'scrgb', {}, True),
    ('shader-later-dropped', True, LATER, False, False, 'hdr10',
     {'FAKE_HDR_DROP_AFTER': '60'}, True),
    ('stock-menu', False, {}, True, True, 'hdr10', {}, True),
    ('hdr10-only-scrgb-menu', True, {'video_hdr_mode': '2'}, True, True,
     'hdr10', {}, True),
    ('scrgb-only-hdr10-menu', True, {}, True, True, 'scrgb', {}, True),
    ('scrgb-only-hdr10-menu-threaded', True, {'video_threaded': 'true'},
     True, True, 'scrgb', {}, True),
    ('scrgb-only-hdr10-stock-menu', False, {}, True, True, 'scrgb', {},
     True),
    ('scrgb-only-hdr10-pq', False, {}, False, False, 'scrgb',
     {'HDR_UI_CORE_PQ': '1'}, True),
    ('scrgb-only-scrgb-menu', True, {'video_hdr_mode': '2'}, True, True,
     'scrgb', {}, True),
    ('scrgb-only-scrgb-pq', False, {'video_hdr_mode': '2'}, False, False,
     'scrgb', {'HDR_UI_CORE_PQ': '1'}, True),
    ('scrgb-only-hdr10-rebuilt', False, {}, False, False, 'scrgb',
     {'FAKE_HDR_SUBOPTIMAL_EVERY': '20'}, True),
    ('display-mode', False,
     dict(DISPLAY, video_hdr_mode='0', video_hdr_display1_mode='1'),
     False, False, 'hdr10', {}, True),
    ('display-off', False,
     dict(DISPLAY, video_hdr_mode='1', video_hdr_display1_mode='0'),
     False, False, 'hdr10', {}, False),
    ('display-brightness', False,
     dict(DISPLAY, video_hdr_display1_paper_white_nits='600',
          video_gpu_screenshot='true'),
     False, False, 'hdr10', {}, True),
]

# Cases that take an HDR screenshot at their last frame, and the key of
# the paper white its brightest pixel must be near rather than Video >
# HDR's.
SHOTS = {'display-brightness': 'video_hdr_display1_paper_white_nits'}

# Per surface: the swapchain the driver must report, the HDR pass
# modes allowed on it, and the layer's line for each swapchain.
SURFACES = {
    'hdr10': ('HDR10', (0, 1), 'fake-hdr: HDR10 swapchain'),
    'scrgb': ('scRGB', (0, 2, 3), 'fake-hdr: scRGB swapchain'),
}
MODE_NAMES = {'1': 'HDR10', '2': 'scRGB'}
FALLBACK_WARN = '[Vulkan] %s not available on this surface, using %s.'

# What the driver logs, once per change, as it takes each HDR pass.
GAME_PASS = '[Vulkan] HDR game pass:'
COMPOSITE_PASS = '[Vulkan] HDR composite pass:'

FRAMES = 90


def build_layer(d):
    """Builds the fake HDR10 layer and its manifest in d; returns the
    manifest's path."""
    cc = shlex.split(os.environ.get('CC', 'cc'))
    layer = d / 'libfake_hdr_layer.so'
    subprocess.run(cc + ['-std=gnu89', '-O2', '-shared', '-fPIC',
                         '-Wall', '-Wextra',
                         '-Werror=declaration-after-statement',
                         str(HERE / 'fake_hdr_layer.c'), '-o', str(layer)],
                   check=True)
    manifest = d / 'fake_hdr_layer.json'
    manifest.write_text('''{
 "file_format_version": "1.1.2",
 "layer": {
  "name": "VK_LAYER_RA_fake_hdr",
  "type": "GLOBAL",
  "library_path": "./libfake_hdr_layer.so",
  "api_version": "1.3.0",
  "implementation_version": "1",
  "description": "Pairs 10-bit surface formats with HDR10"
 }
}
''')
    return manifest


def build(d):
    cc = shlex.split(os.environ.get('CC', 'cc'))
    build_layer(d)
    core = d / 'hdr_ui_core.so'
    subprocess.run(cc + ['-std=gnu89', '-O1', '-shared', '-fPIC',
                         '-Wall', '-Wextra',
                         '-Werror=declaration-after-statement',
                         '-I' + str(ROOT / 'libretro-common/include'),
                         str(HERE / 'hdr_ui_core.c'), '-o', str(core)],
                   check=True)
    (d / 'pass.slang').write_text(PASS)
    (d / 'hdr_ui.slangp').write_text(PRESET)
    return core


def xvfb_start():
    """An Xvfb of depth 30 on a free display: its process and DISPLAY."""
    for n in range(140, 200):
        if os.path.exists('/tmp/.X%d-lock' % n):
            continue
        p = subprocess.Popen(['Xvfb', ':%d' % n, '-screen', '0',
                              '640x480x30', '-nolisten', 'tcp'],
                             stdout=subprocess.DEVNULL,
                             stderr=subprocess.DEVNULL)
        for _ in range(100):
            if p.poll() is not None:
                break
            if os.path.exists('/tmp/.X11-unix/X%d' % n):
                return p, ':%d' % n
            time.sleep(0.1)
        p.kill()
        p.wait()
    raise RuntimeError('no Xvfb display came up')


def write_cfg(path, d, settings, preset):
    cfg = {
        'video_driver': 'vulkan',
        'video_context_driver': 'vk_x',
        'video_hdr_enable': 'true',
        'video_hdr_mode': '1',
        'video_hdr_paper_white_nits': '203',
        'video_hdr_max_nits': '1000',
        'video_hdr_menu_nits': '203',
        'video_hdr_use_display_peak': 'false',
        'video_threaded': 'false',
        'video_fullscreen': 'false',
        'video_scale': '2',
        'video_vsync': 'false',
        'video_shader_enable': 'true' if preset else 'false',
        'video_shader_dir': str(d),
        'video_font_enable': 'false',
        'menu_enable_widgets': 'false',
        'menu_driver': 'rgui',
        'menu_show_start_screen': 'false',
        'menu_pause_libretro': 'false',
        'fps_show': 'false',
        'video_statistics_show': 'false',
        'input_driver': 'x',
        'input_joypad_driver': 'null',
        'input_autodetect_enable': 'false',
        'input_overlay_enable': 'false',
        'cheevos_enable': 'false',
        'audio_enable': 'false',
        'audio_driver': 'null',
        'microphone_enable': 'false',
        'pause_nonactive': 'false',
        'confirm_quit': 'false',
        'quit_press_twice': 'false',
        'config_save_on_exit': 'false',
        # a preset given at the start is up for the first frame
        'video_shader_deferred_loading': 'false',
        'stdin_cmd_enable': 'true',
        'network_cmd_enable': 'false',
        'history_list_enable': 'false',
        'auto_shaders_enable': 'false',
        'savefile_directory': str(d),
        'savestate_directory': str(d),
        'system_directory': str(d),
        'cache_directory': str(d),
        'screenshot_directory': str(d),
        'playlist_directory': str(d),
        'content_favorites_path': str(d / 'favorites.lpl'),
        'content_history_path': str(d / 'history.lpl'),
        'content_image_history_path': str(d / 'image_history.lpl'),
        'content_music_history_path': str(d / 'music_history.lpl'),
        'content_video_history_path': str(d / 'video_history.lpl'),
        'input_remapping_directory': str(d),
        'rgui_config_directory': str(d),
        'runtime_log_directory': str(d),
        'thumbnails_directory': str(d),
        'core_assets_directory': str(d),
        'core_options_path': str(d / 'opts.cfg'),
    }
    cfg.update(settings)
    with open(path, 'w') as f:
        for k in sorted(cfg):
            f.write('%s = "%s"\n' % (k, cfg[k]))


def max_cll(png):
    """A PNG's cLLI MaxCLL in nits, or None without the chunk."""
    data = png.read_bytes()
    i = 8
    while i + 8 <= len(data):
        n, kind = struct.unpack('>I4s', data[i:i + 8])
        if kind == b'cLLI':
            return struct.unpack('>I', data[i + 8:i + 12])[0] / 10000.0
        i += 12 + n
    return None


def cfg_value(path, key):
    with open(path) as f:
        for line in f:
            k, _, v = line.partition(' = ')
            if k == key:
                return v.strip().strip('"')
    return None


def run_case(exe, d, core, display, name, preset, settings, menu, ui,
             surface, case_env, hdr, logs):
    cfg = d / ('%s.cfg' % name)
    shot = SHOTS.get(name)
    shots = d / ('%s-shots' % name)
    if shot:
        shots.mkdir()
        write_cfg(cfg, d, dict(settings, screenshot_directory=str(shots)),
                  preset)
    else:
        write_cfg(cfg, d, settings, preset)
    env = dict(os.environ, DISPLAY=display,
               VK_ADD_LAYER_PATH=str(d),
               VK_INSTANCE_LAYERS='VK_LAYER_RA_fake_hdr',
               XDG_CONFIG_HOME=str(d), HOME=str(d))
    if surface == 'scrgb':
        env['FAKE_HDR_SCRGB_ONLY'] = '1'
    env.update(case_env)
    if not env.get('VK_DRIVER_FILES') and os.path.exists(LVP):
        env['VK_DRIVER_FILES'] = LVP
    cmd = [exe, '-v', '--config', str(cfg), '-L', str(core)]
    if preset:
        cmd += ['--set-shader', str(d / 'hdr_ui.slangp')]
    if not menu:
        cmd += ['--max-frames', str(FRAMES)]
    if shot:
        cmd += ['--max-frames-ss', '--max-frames-ss-path',
                str(shots / 'shot.png')]
    p = subprocess.Popen(cmd, cwd=d, env=env, stdin=subprocess.PIPE,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    timed_out = False
    try:
        if menu:
            # stdin commands are polled once a frame: the menu opens
            # with the first frames and is drawn until the quit.
            time.sleep(2)
            p.stdin.write(b'MENU_TOGGLE\n')
            p.stdin.flush()
            time.sleep(6)
            p.stdin.write(b'QUIT\n')
            p.stdin.flush()
        out, _ = p.communicate(timeout=120)
    except (subprocess.TimeoutExpired, BrokenPipeError) as e:
        timed_out = isinstance(e, subprocess.TimeoutExpired)
        p.kill()
        out, _ = p.communicate()
    log = logs / ('%s.log' % name)
    log.write_bytes(out)
    text = out.decode(errors='replace')

    errors = []
    asked = settings.get('video_hdr_mode', '1')
    want, modes, layer_line = SURFACES[surface]
    if p.returncode != 0:
        errors.append('exit status %d' % p.returncode)
    if hdr and layer_line not in text:
        errors.append('no %s swapchain was created (fell back to SDR?)'
                      % want)
    if not hdr:
        if layer_line in text:
            errors.append('an %s swapchain where the display has HDR off'
                          % want)
        want = 'SDR'
        modes = (0,)
    if surface == 'scrgb' and SURFACES['hdr10'][2] in text:
        errors.append('an HDR10 swapchain on a surface without HDR10')
    m = re.search(r'\[Vulkan\] Source is .*, swapchain (\w+)\.', text)
    if not m or m.group(1) != want:
        errors.append('the driver reports swapchain %s, not %s'
                      % (m.group(1) if m else '(none)', want))
    passes = re.findall(r'\[Vulkan\] HDR (\w+) pass: mode (\d+)', text)
    for kind, mode in sorted(set(passes)):
        if int(mode) not in modes:
            errors.append('HDR %s pass in mode %s on %s' % (kind, mode, want))
    if shot:
        if timed_out:
            errors.append('still running 120 s after the start')
        pngs = sorted(shots.glob('*.png'))
        cll = max_cll(pngs[0]) if pngs else None
        own = float(cfg_value(cfg, shot))
        video = float(cfg_value(cfg, 'video_hdr_paper_white_nits'))
        if cll is None:
            errors.append('no HDR screenshot with a cLLI chunk')
        elif abs(cll - own) > abs(cll - video):
            errors.append('brightest pixel %.0f nits, nearer Video > HDR\'s'
                          ' %.0f than the display\'s %.0f'
                          % (cll, video, own))
    if hdr and asked in MODE_NAMES and MODE_NAMES[asked] != want:
        warned = text.count(FALLBACK_WARN % (MODE_NAMES[asked], want))
        if warned != 1:
            errors.append('the warning that %s fell back to %s logged %d '
                          'times, not once'
                          % (MODE_NAMES[asked], want, warned))
    if name.startswith('shader-later'):
        if 'Deferred load complete' not in text:
            errors.append('the preset was not loaded beside the frames')
        want_retargets = 1 if 'FAKE_HDR_DROP_AFTER' in case_env else 0
        if text.count(RETARGET) != want_retargets:
            errors.append('the final pass was built again %d times, not %d'
                          % (text.count(RETARGET), want_retargets))
    if 'FAKE_HDR_SUBOPTIMAL_EVERY' in case_env \
            and text.count(layer_line) < 3:
        errors.append('the swapchain was not rebuilt twice')
    # Newer layers leave out the "Validation Error: [ ID ]" head when the
    # message names its VUID, which it does in the spec URL a line on.
    lines = text.splitlines()
    starts = [i for i, line in enumerate(lines)
              if 'Validation Error' in line
              or '[Vulkan] ERROR Validation' in line]
    if starts:
        errors.append('%d validation error(s)' % len(starts))
        vuids = {}
        for i in starts:
            j = i + 1
            while j < len(lines) and not lines[j].startswith('['):
                j += 1
            msg = '\n'.join(lines[i:j])
            m = (re.search(r'\[ (\S+) \]', msg)
                 or re.search(r'#(VUID-[\w-]+)', msg))
            vuid = m.group(1) if m else lines[i].strip()[:200]
            vuids[vuid] = vuids.get(vuid, 0) + 1
        for vuid in sorted(vuids):
            errors.append('  %s x%d' % (vuid, vuids[vuid]))
    # The preset is what puts the game through the offscreen buffer
    # and the game pass; any UI is what adds the UI layer and its
    # composite. A case that did not take the path it names proves
    # nothing, so it fails.
    if preset and GAME_PASS not in text:
        errors.append('no HDR game pass: the preset was not loaded')
    if not preset and GAME_PASS in text:
        errors.append('an HDR game pass with no preset')
    if ui and COMPOSITE_PASS not in text:
        errors.append('no HDR composite pass: no UI was drawn'
                      + (' (the menu did not open)' if menu else ''))
    if not ui and COMPOSITE_PASS in text:
        errors.append('an HDR composite pass with no UI')
    return errors


def main():
    a = argparse.ArgumentParser()
    a.add_argument('--retroarch', required=True)
    a.add_argument('--log-dir', required=True)
    a.add_argument('--only', default='')
    a = a.parse_args()
    if not shutil.which('Xvfb'):
        print('vulkan_hdr_ui_pass: no Xvfb, skipping')
        return 77
    exe = str(Path(a.retroarch).resolve())
    logs = Path(a.log_dir).resolve()
    logs.mkdir(parents=True, exist_ok=True)
    failed = 0
    xvfb, display = xvfb_start()
    try:
        with tempfile.TemporaryDirectory(prefix='ra-hdr-ui-') as d:
            d = Path(d)
            core = build(d)
            for (name, preset, settings, menu, ui, surface, env,
                 hdr) in CASES:
                if a.only and not re.search(a.only, name):
                    continue
                errors = run_case(exe, d, core, display, name, preset,
                                  settings, menu, ui, surface, env, hdr,
                                  logs)
                if errors:
                    failed += 1
                    print('FAIL: %s (%s)' % (name, logs / (name + '.log')))
                    for e in errors:
                        print('  ' + e)
                else:
                    print('PASS: %s' % name)
    finally:
        xvfb.terminate()
        xvfb.wait()
    if failed:
        print('vulkan_hdr_ui_pass: %d case(s) failed' % failed)
        return 1
    print('vulkan_hdr_ui_pass: all cases passed')
    return 0


if __name__ == '__main__':
    sys.exit(main())
