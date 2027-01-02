#!/usr/bin/env python3
"""End-to-end check of RetroArch's view presentation.

Runs the video_views test core in headless gamescope for each case,
takes a GPU screenshot over the network command port (gamescope's own
with the menu open), checks the colour where each view should land,
and checks the views status the core logged; a case is shot once that
status is final, not after a fixed wait. One case also bounds the GPU
memory RetroArch holds, and the pointer cases move the pointer of
gamescope's own X server and look for the menu's cursor under it. The
exact cases check every pixel of
views filled with noise, drawn straight from the frame by the stock
chain and for a preset copied out of it, on glcore once for each way it
copies them, or a software frame's written straight in; and, on glcore,
a frame drawn whole out of a core's larger framebuffer.
The screens cases check what the frontend makes of the screens the
core describes: which maps it accepts and the log of the screens it
keeps, a light gun kept off a screen that takes no input, which
screens it lays out, leaves out or draws black by the core's show and
state, the user's setting and the core's own file of choices, where each
screen layout puts them, which layout the window's monitor and the game
have, and the pictures of image screens on the drivers that draw them.
In full it needs a GPU, gamescope and a RetroArch build.

With RA_E2E_XVFB=1 each case runs on an Xvfb server of its own instead
of gamescope, with Mesa's software renderers where there is no GPU:
the screen is read with ImageMagick's import and the pointer moved on
that server, several cases at once (RA_E2E_JOBS, 4 by default). The
GPU memory cases are left out there. Xvfb has no XVideo adaptor: for
the xvideo driver RA_E2E_XV_STANDIN names samples/gfx/xv_standin's
library, preloaded to be one. RA_E2E_ONLY, a
regular expression, runs only the cases whose names it finds; CI runs a
set of them that way (Linux-vulkan-validation.yml).

With RA_E2E_WINE=1 the binary is a retroarch.exe run under Wine, on
Xvfb as above, each worker in a copy of WINEPREFIX of its own, with
the core built by make DLL=1 and paths given as
Wine's Z: drive has them; a D3DCompiler_47.dll next to the binary is
taken over Wine's own (Windows-wine-views.yml). The cases that need a
preset run only on drivers whose views take one.

With RA_E2E_HDR=1 the vulkan cases have HDR10 output, HDR_CASES and
HDR_MENU_CASES with them: in gamescope with its HDR on, or on an Xvfb
of depth 30 through samples/gfx/vulkan_hdr_ui_pass's fake HDR10 layer.
The 16-bit PQ screenshots are decoded back to the SDR colours the
points name; on Xvfb a screen window's pixels are read as the 10-bit
codes its swapchain holds. A case fails on an HDR pass it should not
take, and every vulkan case on any validation error or warning.

Usage: run.py <retroarch binary> <output dir> <driver> [driver ...]
"""

import collections
import contextlib
import ctypes
import importlib.util
import itertools
import os
import pathlib
import random
import re
import shlex
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
WINE = os.environ.get('RA_E2E_WINE') == '1'
CORE = os.path.normpath(os.path.join(
    HERE, '..', 'video_views_libretro.' + ('dll' if WINE else 'so')))
W, H = 1600, 960
TOLERANCE = 8
# A 16-bit PQ screenshot decoded back to SDR: the 10-bit swapchain's
# rounding lifts a saturated colour's zero channel by up to 10.
HDR_TOLERANCE = 16
# A screen window's 10-bit codes against its colour's PQ codes: an SDR
# copy of the colour is hundreds of codes away.
WINDOW_TOLERANCE = 8
# How long a case runs on once its views status is final: the frames
# that take up the layout, with threaded video's one behind. Wine's
# software D3D draws a frame in far longer.
SETTLE = 2.0 if WINE else 0.5
# Between the commands of a burst: fewer frames than a load takes
BURST_GAP = 0.25

RED, BLUE, GREEN = (255, 0, 0), (0, 0, 255), (0, 255, 0)
YELLOW, WHITE = (255, 255, 0), (255, 255, 255)
BLACK, GREY = (0, 0, 0), (32, 32, 32)

# Aspect Ratio: Custom.
CUSTOM_VP = {'aspect_ratio_index': '23'}

# name, map option, settings, [(x, y, rgb)] in a 1600x960 window
CASES = [
    ('3ds-2d', '3ds', {'video_stereo_mode': '0'},
     [(800, 240, GREEN), (800, 720, YELLOW), (200, 240, BLACK),
      (404, 4, WHITE)]),
    ('3ds-force-2d', '3ds_force', {'video_stereo_mode': '0'},
     [(800, 240, RED), (800, 720, YELLOW)]),
    ('3ds-sbs-full', '3ds', {'video_stereo_mode': '2'},
     [(400, 240, RED), (1200, 240, BLUE), (400, 720, YELLOW),
      (1200, 720, YELLOW), (20, 720, BLACK), (4, 4, WHITE),
      (804, 4, WHITE)]),
    ('3ds-sbs-full-threaded', '3ds',
     {'video_stereo_mode': '2', 'video_threaded': 'true'},
     [(400, 240, RED), (1200, 240, BLUE), (400, 720, YELLOW),
      (1200, 720, YELLOW)]),
    ('3ds-sbs-full-swap', '3ds',
     {'video_stereo_mode': '2', 'video_stereo_swap_eyes': 'true'},
     [(400, 240, BLUE), (1200, 240, RED)]),
    ('3ds-sbs-half', '3ds', {'video_stereo_mode': '1'},
     [(400, 240, RED), (1200, 240, BLUE), (400, 720, YELLOW),
      (1200, 720, YELLOW), (100, 240, BLACK)]),
    ('3ds-top-bottom', '3ds', {'video_stereo_mode': '3'},
     [(800, 120, RED), (800, 360, YELLOW), (800, 600, BLUE),
      (800, 840, YELLOW)]),
    ('3ds-anaglyph', '3ds', {'video_stereo_mode': '4'},
     [(800, 240, (116, 0, 255)), (800, 720, (210, 255, 0))]),
    ('3ds-interlaced', '3ds', {'video_stereo_mode': '5'},
     [(800, 240, RED), (800, 241, BLUE), (800, 720, YELLOW)]),
    ('3ds-interlaced-swap', '3ds',
     {'video_stereo_mode': '5', 'video_stereo_swap_eyes': 'true'},
     [(800, 240, BLUE), (800, 241, RED)]),
    ('ds-horizontal', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '1'},
     [(400, 480, GREEN), (1200, 480, YELLOW), (400, 100, BLACK)]),
    ('ds-auto', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '2'},
     [(400, 480, GREEN), (1200, 480, YELLOW), (400, 100, BLACK)]),
    # At ratio 2 the large screen is x 0-1067, y 80-880, and the small
    # ones 533x400 right of it: one at y 280, Hybrid's two at 80 and 480.
    ('ds-large', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '3'},
     [(533, 480, GREEN), (1333, 480, YELLOW), (1333, 180, BLACK)]),
    ('ds-large-swap', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '3',
      'video_screen_swap': 'true'},
     [(533, 480, YELLOW), (1333, 480, GREEN)]),
    ('ds-hybrid', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '4'},
     [(533, 480, GREEN), (1333, 280, GREEN), (1333, 680, YELLOW)]),
    ('ds-single', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '5'},
     [(800, 480, GREEN), (100, 480, BLACK)]),
    # At 2x, 192 pixels of black between the screens.
    ('ds-gap', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '0',
      'video_screen_gap': '96'},
     [(800, 480, BLACK), (800, 200, GREEN), (800, 760, YELLOW)]),
    ('vb-sbs-full', 'vb', {'video_stereo_mode': '2'},
     [(400, 480, RED), (1200, 480, BLUE)]),
    # A custom viewport larger than the window is cropped, not squeezed:
    # the 8-pixel marker is 66 wide, and an origin left of the window or
    # of an eye's half shows the picture's right part.
    ('vb-custom-crop', 'vb',
     dict(CUSTOM_VP, video_stereo_mode='0', custom_viewport_x='0',
          custom_viewport_y='0', custom_viewport_width='3200',
          custom_viewport_height='1920'),
     [(50, 50, WHITE), (100, 100, GREEN), (1500, 900, GREEN)]),
    ('vb-custom-offset', 'vb',
     dict(CUSTOM_VP, video_stereo_mode='0', custom_viewport_x='-1600',
          custom_viewport_y='-960', custom_viewport_width='3200',
          custom_viewport_height='1920'),
     [(50, 50, GREEN), (800, 480, GREEN)]),
    ('vb-custom-sbs-offset', 'vb',
     dict(CUSTOM_VP, video_stereo_mode='1', custom_viewport_x='-1600',
          custom_viewport_y='0', custom_viewport_width='3200',
          custom_viewport_height='960'),
     [(400, 480, RED), (1200, 480, BLUE), (50, 50, RED)]),
    ('no-map', 'none', {'video_stereo_mode': '2'},
     [(400, 240, RED), (1200, 240, BLUE), (800, 720, YELLOW),
      (100, 720, GREY)]),
    ('invalid-map', 'invalid', {'video_stereo_mode': '2'},
     [(400, 240, RED), (1200, 240, GREY)]),
    # Threaded video crops this frame above its second screen, so the map
    # no longer fits and the cropped frame shows whole, not laid out.
    ('crop-threaded', 'crop',
     {'video_stereo_mode': '0', 'video_screen_layout': '1',
      'video_threaded': 'true'},
     [(800, 100, GREEN), (800, 900, YELLOW), (1500, 480, GREEN)]),
]

# Drivers that clamp layout rotation to 0 (no VIDEO_VIEWS_CAP_ROTATION).
NO_ROTATION_DRIVERS = ('gdi', 'xvideo', 'exynos', 'oga')
# DS layouts turned CCW: Vertical (2x 256x192) is 720x960 per screen on
# odd turns (x 80..800, 800..1520, marker 30x30) and 640x480 on 180 (x
# 480..1120, marker 20x20); Single on 90 is (440, 0, 720, 960).
ROTATION_CASES = [
    ('ds-rot-90', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '0',
      'video_screen_rotation': '1'},
     [(440, 480, GREEN), (95, 945, WHITE),
      (1160, 480, YELLOW), (815, 945, WHITE),
      (40, 480, BLACK), (1560, 480, BLACK)]),
    ('ds-rot-180', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '0',
      'video_screen_rotation': '2'},
     [(800, 240, YELLOW), (1110, 470, WHITE),
      (800, 720, GREEN), (1110, 950, WHITE),
      (400, 480, BLACK), (1200, 480, BLACK)]),
    ('ds-rot-270', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '0',
      'video_screen_rotation': '3'},
     [(440, 480, YELLOW), (785, 15, WHITE),
      (1160, 480, GREEN), (1505, 15, WHITE),
      (40, 480, BLACK), (1560, 480, BLACK)]),
    ('ds-single-rot-90', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '5',
      'video_screen_rotation': '1'},
     [(800, 480, GREEN), (460, 480, GREEN), (1140, 480, GREEN),
      (455, 945, WHITE), (420, 480, BLACK), (1180, 480, BLACK)]),
    # Plain non-stacked net-0 cancellation: video_rotation=2 + layout_rotation=2
    # swaps Top/Bottom positions (180 CCW) while keeping content upright (TL markers).
    ('ds-rot-cancel', 'ds',
     {'video_stereo_mode': '0', 'video_screen_layout': '0',
      'video_rotation': '2', 'video_screen_rotation': '2'},
     [(800, 240, YELLOW), (490, 10, WHITE),
      (800, 720, GREEN), (490, 490, WHITE),
      (400, 480, BLACK), (1200, 480, BLACK)]),
]

# The same cases drawn in hardware: through a GL compatibility context on
# gl, a core context with each origin on glcore, and into the core's own
# images on vulkan.
# {driver: [(case, video_views_test_hw)]}
HW_CASES = {
    'gl': [(name, 'gl_compat')
           for name in ('3ds-2d', '3ds-sbs-full', '3ds-anaglyph',
                        '3ds-interlaced')],
    'glcore': [(name, hw) for hw in ('gl', 'gl_topleft')
               for name in ('3ds-2d', '3ds-sbs-full', '3ds-anaglyph',
                            '3ds-interlaced')],
    'vulkan': [(name, 'vulkan')
               for name in ('3ds-2d', '3ds-sbs-full', '3ds-anaglyph',
                            '3ds-interlaced', '3ds-sbs-full-threaded')],
    'd3d11': [(name, 'd3d11')
              for name in ('3ds-2d', '3ds-sbs-full', '3ds-anaglyph',
                           '3ds-interlaced', '3ds-sbs-full-threaded')],
    'd3d12': [(name, 'd3d12')
              for name in ('3ds-2d', '3ds-sbs-full', '3ds-anaglyph',
                           '3ds-interlaced', '3ds-sbs-full-threaded')],
    # The core's own Direct3D 9 textures, its views drawn straight from
    # them
    'd3d9_hlsl': [(name, 'd3d9')
                  for name in ('3ds-2d', '3ds-sbs-full', '3ds-anaglyph',
                               '3ds-interlaced', '3ds-sbs-full-threaded')],
}

# A frame past the declared maximum in the core's own Vulkan image.
# Nothing is copied out of it, so threaded video does not crop it, and
# it is laid out as any other.
VULKAN_CROP_CASES = [
    ('crop', 'crop', {'video_stereo_mode': '0', 'video_screen_layout': '1'},
     [(400, 480, GREEN), (1200, 480, YELLOW), (400, 100, BLACK)]),
    ('crop-threaded', 'crop',
     {'video_stereo_mode': '0', 'video_screen_layout': '1',
      'video_threaded': 'true'},
     [(400, 480, GREEN), (1200, 480, YELLOW), (400, 100, BLACK)]),
]

# A frame a driver can't lay out is drawn whole, and the menu then lays
# out as for a frame without views. Threaded video crops every crop-map
# frame, so the menu in each stereo mode must match the first mode's.
# gamescope captures it: a GPU screenshot leaves the menu out.
# [(name, map option, settings, stereo modes)]
MENU_CASES = [
    ('crop-threaded-menu', 'crop',
     {'video_screen_layout': '1', 'video_threaded': 'true',
      'menu_driver': 'ozone', 'menu_timedate_enable': 'false'},
     ('0', '2')),
]
# Pixels allowed to differ from the first mode's menu: the cursor's
# border pulses. A menu laid out for one eye differs in over 200000.
MENU_DIFF_MAX = 20000
# How far the menu's brightness, the 99th percentile of max(r, g, b)
# over the window in raw codes, may move from the first mode's.
MENU_BRIGHTNESS_MAX = 2

# RGUI is drawn in the picture's rectangle, not the whole window: a 4:3
# picture on the 5:3 screen leaves 160-pixel black strips either side.
# (name, map option, settings, points)
MENU_FIT_CASE = ('no-map-rgui-fit', 'none',
                 {'aspect_ratio_index': '0', 'menu_driver': 'rgui',
                  'rgui_menu_color_theme': '4', 'rgui_particle_effect': '0',
                  'menu_timedate_enable': 'false'}, [])
MENU_FIT_DRIVERS = ('d3d10', 'd3d11', 'd3d12')
MENU_FIT_STRIP = 150

# The menu draws its own cursor where it has the pointer: with a per-eye
# UI, at the pointer in the copy it is over and at the matching place in
# the other. Each case holds the pointer at two window points on one menu
# row, the second in the second eye's area, so only the cursor differs
# between the two screens. The ds map is not the window's shape, so
# there RGUI, fitted to the core's aspect, does not fill the window.
# [(name, map option, settings, eye areas (x, y, w, h), points)]
POINTER_CASES = [
    ('pointer-2d', '3ds', {'video_stereo_mode': '0'},
     [(0, 0, 1600, 960)], [(900, 420), (1050, 420)]),
    ('pointer-sbs-half', '3ds', {'video_stereo_mode': '1'},
     [(0, 0, 800, 960), (800, 0, 800, 960)], [(450, 420), (1325, 420)]),
    ('pointer-sbs-full', '3ds', {'video_stereo_mode': '2'},
     [(0, 0, 800, 960), (800, 0, 800, 960)], [(450, 420), (1400, 420)]),
    ('pointer-top-bottom', '3ds', {'video_stereo_mode': '3'},
     [(0, 0, 1600, 480), (0, 480, 1600, 480)], [(900, 210), (1050, 690)]),
    ('pointer-anaglyph', '3ds', {'video_stereo_mode': '4'},
     [(0, 0, 1600, 960)], [(900, 420), (1050, 420)]),
    ('pointer-ds-2d', 'ds', {'video_stereo_mode': '0'},
     [(0, 0, 1600, 960)], [(960, 420), (1090, 420)]),
    ('pointer-ds-anaglyph', 'ds', {'video_stereo_mode': '4'},
     [(0, 0, 1600, 960)], [(960, 420), (1090, 420)]),
]
# Themes with a white cursor, which is how the check tells it apart.
POINTER_MENUS = {
    'ozone': {'menu_driver': 'ozone',
              'ozone_menu_color_theme': 'basic_black'},
    'rgui': {'menu_driver': 'rgui', 'rgui_menu_color_theme': '4',
             'rgui_particle_effect': '0'},
}
POINTER_SETTINGS = {'menu_mouse_enable': 'true',
                    'menu_pointer_enable': 'false',
                    'menu_timedate_enable': 'false'}
POINTER_PARK = (40, 900)
# How far the drawn cursor may sit from the pointer, and how much of the
# screen around the pointer counts as that cursor.
POINTER_TOLERANCE = 6
POINTER_REACH = 48

# The core declares Azahar's 8000x4800 maximum, draws its usual frame in
# hardware as Azahar does, and runs a preset keeping eight frames of
# history. Sized for that maximum, the history is 1.75 GiB a chain: the
# limit leaves room for the main chain's, not for a view's.
# [(name, map option, settings, points, GPU memory limit in MiB)]
HISTORY_PRESET = os.path.join(HERE, 'history.slangp')
MEMORY_CASES = [
    ('3ds-sbs-full-history', '3ds',
     {'video_stereo_mode': '2', 'video_shader_enable': 'true'},
     [(400, 240, RED), (1200, 240, BLUE), (400, 720, YELLOW),
      (1200, 720, YELLOW), (4, 4, WHITE), (804, 4, WHITE)],
     3072),
]
MEMORY_HW = {'glcore': 'gl', 'vulkan': 'vulkan'}

# Views arrive pixel for pixel: the core fills each view with noise,
# drawn unfiltered at an integer scale, and every pixel of each view on
# screen must be its source pixel. The stock chain's views are drawn
# straight from the frame; each case runs again with a passthrough
# preset, whose views are copied out of it, and on glcore once more with
# Mesa hiding glCopyImageSubData, so the views are blitted instead. The
# screenshots must match.
# [(name, map option, core options, hw)]
EXACT_SETTINGS = {'video_stereo_mode': '0', 'video_scale_integer': 'true',
                  'video_smooth': 'false'}
NOISE = {'video_views_test_pattern': 'noise'}
NOISE_565 = dict(NOISE, video_views_test_format='rgb565')
NOISE_LARGE = dict(NOISE, video_views_test_max='large')
EXACT_CASES = [
    ('exact-ds', 'ds', NOISE, 'off'),
    ('exact-ds-rgb565', 'ds', NOISE_565, 'off'),
    # The second screen starts 240 columns in.
    ('exact-3ds-rgb565', '3ds', NOISE_565, 'off'),
    # Rows counted from the frame's bottom, and from its top.
    ('exact-3ds', '3ds', NOISE, 'gl'),
    ('exact-3ds', '3ds', NOISE, 'gl_topleft'),
    ('exact-3ds', '3ds', NOISE, 'gl_compat'),
    ('exact-3ds', '3ds', NOISE, 'vulkan'),
    ('exact-3ds', '3ds', NOISE, 'd3d11'),
    ('exact-3ds', '3ds', NOISE, 'd3d12'),
    ('exact-3ds', '3ds', NOISE, 'd3d9'),
    # No map: the frame drawn whole. A core's GL framebuffer as large as
    # its maximum holds the frame in a corner, so the stock chain would
    # copy it out; glcore draws it straight from there instead.
    ('whole-3ds', 'none', NOISE_LARGE, 'gl'),
    ('whole-3ds', 'none', NOISE_LARGE, 'gl_topleft'),
]
EXACT_HW = {'gl': ('off', 'gl_compat'),
            'glcore': ('off', 'gl', 'gl_topleft'), 'vulkan': ('off', 'vulkan'),
            'gl1': ('off',), 'd3d10': ('off',), 'd3d11': ('off', 'd3d11'),
            'd3d12': ('off', 'd3d12'), 'd3d9_hlsl': ('off', 'd3d9'),
            'sdl2': ('off',), 'sdl3': ('off',), 'd3d8': ('off',),
            'gdi': ('off',), 'sdl': ('off',), 'x11': ('off',)}
# Drivers whose views take a preset: on the others a preset draws the
# frame whole, so the cases that need one are left out there.
PRESET_DRIVERS = ('glcore', 'vulkan', 'd3d10', 'd3d11', 'd3d12')
# gl takes GLSL presets: views through two passes, the first into a
# framebuffer at the view's size or its placement's, and through one,
# each with earlier frames and feedback of its own.
GL_PRESETS = [('-preset', os.path.join(HERE, 'pass.glslp')),
              ('-preset-viewport', os.path.join(HERE, 'pass_viewport.glslp')),
              ('-preset-one', os.path.join(HERE, 'pass_one.glslp')),
              # Each view's own earlier frames and feedback
              ('-preset-prev', os.path.join(HERE, 'prev.glslp')),
              ('-preset-prev-one', os.path.join(HERE, 'prev_one.glslp')),
              ('-preset-feedback', os.path.join(HERE, 'feedback.glslp'))]
# d3d9_hlsl takes Cg presets the same, but for feedback, which it has not.
D3D9_PRESETS = [('-preset', os.path.join(HERE, 'pass.cgp')),
                ('-preset-viewport', os.path.join(HERE, 'pass_viewport.cgp')),
                ('-preset-one', os.path.join(HERE, 'pass_one.cgp')),
                ('-preset-prev', os.path.join(HERE, 'prev.cgp')),
                ('-preset-prev-one', os.path.join(HERE, 'prev_one.cgp'))]
# {driver: its presets of its own shader language}
DRIVER_PRESETS = {'gl': GL_PRESETS, 'd3d9_hlsl': D3D9_PRESETS}
GL_PRESET_CASES = ('3ds-sbs-full', '3ds-top-bottom', '3ds-anaglyph',
                   '3ds-interlaced', 'ds-horizontal')
# Drivers whose views' presets have each view of a software frame written
# straight out of it into a texture of its own, not read in place. Not
# vulkan's, which does from a staging buffer but copies from a linear
# image, as for lavapipe's XRGB8888 frames.
WRITE_SW_VIEWS = ('gl', 'glcore', 'd3d9_hlsl', 'd3d10', 'd3d11', 'd3d12')
# Drivers whose views' presets read a software frame's views where they
# lie when they can.
SW_IN_PLACE_DRIVERS = ('glcore', 'vulkan')
WRITE_SW_RE = re.compile(
    r'\] Views\' presets have each view of a software frame written '
    r'straight in\.')
# d3d9_hlsl's presets on a core's Direct3D 9 texture: each view copied
# out of it on the GPU
D3D9_HW_COPY_RE = re.compile(
    r'\] Views\' presets have each view of a hardware frame copied out '
    r'of the core\'s texture\.')
# Drivers on shader model 4, where the rect presets' gathers of more than
# the red component do not compile.
SM4_DRIVERS = ('d3d10',)
# Drivers that draw anaglyph's frames whole: no blend of theirs makes its
# colours, which mix the channels.
WHOLE_ANAGLYPH_DRIVERS = ('d3d8', 'sdl2', 'sdl3')
# Drivers left out of the pointer cases: on Xvfb SDL 1.2's fullscreen
# window (SDL2's sdl12-compat) reports no pointer motion, even with a
# window manager.
NO_POINTER_DRIVERS = ('sdl',)
# Filtered, a view drawn straight from the frame must stop at its edge
# as its copy does: the ds screens touch in the frame, so a bottom row
# blended with the other screen's top shows. Compared, not checked
# pixel for pixel. [(name, map option, core options, hw)]
SMOOTH_CASES = [
    ('smooth-ds', 'ds', NOISE, 'off'),
    ('smooth-3ds', '3ds', NOISE, 'gl'),
    ('smooth-3ds', '3ds', NOISE, 'vulkan'),
    ('smooth-3ds', '3ds', NOISE, 'd3d11'),
    ('smooth-3ds', '3ds', NOISE, 'd3d12'),
    ('smooth-whole-3ds', 'none', NOISE_LARGE, 'gl'),
]
SMOOTH_SETTINGS = dict(EXACT_SETTINGS, video_smooth='true')
LINEAR_PRESET = os.path.join(HERE, 'history_linear.slangp')
# Drivers that draw the stock chain's views straight from the frame,
# and that draw a frame whole straight from a larger texture.
DIRECT_DRIVERS = ('gl1', 'gl', 'glcore', 'vulkan', 'd3d9_hlsl', 'd3d10',
                  'd3d11', 'd3d12', 'sdl2', 'sdl3', 'd3d8', 'gdi', 'sdl',
                  'x11', 'xvideo')
DIRECT_RE = re.compile(r'\] Views drawn straight from the frame\.')
WINDOW_DIRECT_RE = re.compile(
    r'\] Screen windows draw views straight from the frame\.')
# The drivers that log it
WINDOW_DIRECT_DRIVERS = ('vulkan', 'gl')
PRESET_RE = re.compile(r'\] Views drawn through the preset')
WHOLE_DRIVERS = ('glcore',)
WHOLE_RE = re.compile(r'\] Frames drawn straight from the core\'s texture\.')
# The core's 2D maps, as (x, y, width, height) in the packed frame.
EXACT_VIEWS = {'ds': [(0, 0, 256, 192), (0, 192, 256, 192)],
               '3ds': [(0, 0, 400, 240), (240, 240, 320, 240)]}
# Without a map the core still draws its 2D 3ds screens.
EXACT_VIEWS['none'] = EXACT_VIEWS['3ds']
NOISE_COLOURS = [BLACK, RED, GREEN, BLUE, (0, 255, 255), (255, 0, 255),
                 YELLOW]
# A preset reads a frame inside a larger texture where it lies. Each
# preset runs on the core's frame drawn in hardware into a framebuffer
# as large as its maximum, and again on its software frame, which comes
# on its own: the screenshots must match, but for linear filtering with
# border wrap, whose blend of the edge texels with the border is the
# shader's and may round a step from the sampler's.
# [(preset, read in place, tolerance)]
RECT_PRESETS = [('rect_nearest.slangp', True, 0),
                ('rect_nearest_edge.slangp', True, 0),
                ('rect_nearest_repeat.slangp', True, 0),
                ('rect_nearest_mirror.slangp', True, 0),
                ('rect_linear.slangp', True, 0),
                ('rect_linear_border.slangp', True, 1),
                ('rect_hist_linear_repeat.slangp', False, 0),
                ('rect_full.slangp', True, 0),
                ('rect_two.slangp', True, 0)]
RECT_HW = {'glcore': ('gl', 'gl_topleft')}
IN_PLACE_RE = re.compile(
    r'\[GLCore\] Preset reads frames where the core leaves them\.')
# A view's preset reads the view where it lies in the frame. Each runs
# a rect preset and its rect_hist twin, which reads a frame of history
# too (read in place by HISTORY_IN_PLACE_DRIVERS, copied out by the
# others), and its rect_copy twin, whose one read that can't be made in
# place has the views copied out: the screenshots must match that one's,
# linear with border to within a step as above.
# [(name, map option, core options, hw)]
VIEW_RECT_CASES = [('view-rect-ds', 'ds', NOISE, 'off'),
                   ('view-rect-ds-rgb565', 'ds', NOISE_565, 'off'),
                   ('view-rect-3ds', '3ds', NOISE, 'gl'),
                   ('view-rect-3ds', '3ds', NOISE, 'gl_topleft'),
                   ('view-rect-3ds', '3ds', NOISE, 'vulkan'),
                   ('view-rect-3ds', '3ds', NOISE, 'd3d11'),
                   ('view-rect-3ds', '3ds', NOISE, 'd3d12')]
VIEW_RECT_PRESETS = (('nearest', 0), ('nearest_repeat', 0), ('linear', 0),
                     ('linear_border', 1))
HISTORY_IN_PLACE_DRIVERS = ('glcore', 'vulkan')
VIEW_IN_PLACE_RE = re.compile(
    r'\] Views\' presets read the frame where it lies\.')

# Mesa without GL 4.3 and ARB_copy_image: glcore must blit.
NO_COPY_IMAGE = {'MESA_GL_VERSION_OVERRIDE': '4.2',
                 'MESA_EXTENSION_OVERRIDE': '-GL_ARB_copy_image'}
COPY_RE = re.compile(r'\[GLCore\] Views copied by ([\w ]+)\.')

STATUS_RE = re.compile(
    r'\[video_views\] presents=(\d) stereo=(\d) accepted=(\d) views=\d+ '
    r'screens=(\d) images=(\d)')

# RA_E2E_HDR=1: the vulkan cases with HDR10 output, and HDR_CASES too.
HDR = os.environ.get('RA_E2E_HDR') == '1'
# Gamut 0 is "Accurate": plain Rec.709 to Rec.2020.
HDR10_SETTINGS = {'video_hdr_mode': '1', 'video_hdr_paper_white_nits': '203',
                  'video_hdr_max_nits': '1000', 'video_hdr_menu_nits': '203',
                  'video_hdr_use_display_peak': 'false',
                  'video_hdr_expand_gamut': '0'}
# Builds the fake HDR10 layer for Xvfb.
HDR_UI_PASS = os.path.normpath(os.path.join(
    HERE, '../../../gfx/vulkan_hdr_ui_pass/run.py'))
# What the driver logs as it takes each HDR pass.
GAME_PASS = '[Vulkan] HDR game pass:'
COMPOSITE_PASS = '[Vulkan] HDR composite pass:'
# What it logs as stock views go straight into the swapchain, encoded,
# with no game pass.
STOCK_DIRECT = '[Vulkan] Stock views encoded straight into the HDR swapchain'
# What it logs the first time a screen window draws views straight from
# the frame.
WINDOW_DIRECT = '[Vulkan] Screen windows draw views straight from the frame.'
# What it logs as a screen window's output is made in SDR or HDR10, and
# for a window it can't draw.
SECOND_OUTPUT_SDR = '[Vulkan] Second output: SDR, format'
SECOND_OUTPUT_HDR10 = '[Vulkan] Second output: HDR10'
WINDOW_NOT_DRAWN = "A screen window can't be drawn"
# The X window x11_video_window_create() makes for screen 2.
SCREEN2_WINDOW = b'RetroArch - Screen 2'
BOTTOM_WINDOW = b'RetroArch - Bottom'
# The fake HDR layer's line once screen 2's window, the second surface
# made, has presented a frame
WINDOW_PRESENTED = 'fake-hdr: surface 2 presented'
# The HDR10 pairs on the main window's surface only, so a screen
# window's output is SDR.
SDR_WINDOWS = {'FAKE_HDR_FIRST_SURFACE_ONLY': '1'}
# Two monitors side by side: RA-A, the main window's, and RA-B, which
# screen 2's window is put on.
TWO_MONITORS = (('RA-A', 0), ('RA-B', W))
RA_B_WINDOW = {'video_windows_enable': 'true', 'video_stereo_mode': '0',
               'video_screen2_display': 'RA-B'}
# What the driver logs once per init, with the swapchain it made.
DRIVER_INIT = '[Vulkan] Source is '
# Video > HDR's mode, and RA-B's own mode and Brightness on its display
# page: the titles of the menu's lists down to the entry, and the
# entry's label.
VIDEO_HDR_MODE = (('Settings', 'Video', 'HDR'), 'HDR')
RA_B_HDR_MODE = (('Settings', 'Video', 'HDR', 'RA-B'), 'HDR Mode')
RA_B_BRIGHTNESS = (('Settings', 'Video', 'HDR', 'RA-B'), 'Brightness')
# Screen 2's Display on its page, and its window's X, listed once the
# window has a size.
SCREEN2_DISPLAY = (('Quick Menu', 'Game Screens', 'Screen 2'),
                   'Display')
SCREEN2_WINDOW_X = (('Quick Menu', 'Game Screens', 'Screen 2'),
                    'Window X')
# A change that leaves the main window's scRGB swapchain as it is, and
# one that leaves a screen window's output as it is, its swapchain
# included.
MAIN_KEPT = {DRIVER_INIT: 0, 'fake-hdr: scRGB swapchain': 0}
WINDOW_KEPT = {DRIVER_INIT: 0, 'Second output:': 0, 'fake-hdr: surface': 0,
               'fake-hdr: swapchain': 0}
# A screen window's output rebuilt in another format on the surface it
# has: its swapchain made again once, no surface, no driver init.
WINDOW_REBUILT = {DRIVER_INIT: 0, 'Second output:': 1, 'fake-hdr: surface': 0,
                  'fake-hdr: swapchain': 1}
# Each swapchain the fake layer makes: its handle, its surface's number,
# its format and the oldSwapchain it was given.
SWAPCHAIN_MADE = re.compile(
    r'fake-hdr: swapchain (\w+) on surface (\d+), format (\d+), old (\w+)')
# Video > HDR, whose display rows show each display's HDR output, and
# settings that list the displays there.
HDR_PAGE = ('Settings', 'Video', 'HDR')
MAIN_ROWS = {'video_windows_enable': 'true', 'video_stereo_mode': '0',
             'menu_driver': 'rgui'}
# Run only with RA_E2E_HDR=1.
# [(name, map option, settings, points, extra)]. extra may hold preset
# (a preset's path), menu (opened, as in MENU_CASES), env (added to
# RetroArch's), opts (added to the core's options), left_out (the
# screens_left_out values the core logs, as left_out_errors() checks),
# raw (points are the PQ codes' top bytes, not decoded),
# game and composite (whether the HDR game pass and composite are taken:
# True and menu by default), log (lines the log holds, in order), absent
# (lines it does not hold), after (a line the screenshot waits for),
# window (points on screen 2's window, read on Xvfb only: see
# window_errors()), window_title (that window's title, when it is not
# SCREEN2_WINDOW), window_white (the paper white those are encoded at,
# 203 by default), surface ('scrgb' when the main window's surface
# offers scRGB only, so its swapchain is the fake layer's scRGB one)
# and monitors (the Xvfb screen split into (name, x) monitors; the case
# runs on Xvfb only), flips (menu presses and the log lines each must
# add, as flip_errors() takes them; Xvfb only), moves (screen 2's
# window moved as a drag is and the log lines each must add, as
# move_errors() takes them, before flips; Xvfb only), chained (the fake
# layer's number of a surface whose swapchains must each hand over the
# one before it, across a change of format: see chain_errors(); Xvfb
# only), shown ((path, label, value) menu entries, read after after and
# flips: each must show its value; Xvfb only) and files (as run_case()
# has them).
# The fake layer's own lines, and the log, after and absent (but
# WINDOW_NOT_DRAWN) of a case whose env sets one of its FAKE_HDR_ knobs,
# are checked on Xvfb only, where the layer is.
HDR_CASES = [
    ('hdr-preset-menu-sbs', '3ds',
     {'video_stereo_mode': '2', 'video_shader_enable': 'true',
      'menu_driver': 'rgui'}, [],
     {'preset': os.path.join(HERE, 'pass.slangp'), 'menu': True}),
    # An SDR preset's views are drawn in FP16 and encoded by the game
    # pass, as the preset's whole frame would be. The anaglyph's points
    # are the 3ds map's only colours with a channel neither 0 nor 255,
    # which a wrong encode moves.
    ('hdr-preset-3ds', '3ds',
     {'video_stereo_mode': '4', 'video_shader_enable': 'true'},
     [c for c in CASES if c[0] == '3ds-anaglyph'][0][3],
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'log': ["Views' presets read the frame where it lies."]}),
    # A preset that writes HDR10 itself draws its views straight into the
    # swapchain: its codes are the frame's colours, with no game pass.
    ('hdr-emit-preset', '3ds',
     {'video_stereo_mode': '0', 'video_shader_enable': 'true'},
     [(800, 240, GREEN), (800, 720, YELLOW)],
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'raw': True,
      'game': False}),
    # Screen 2 in a window of its own in SDR, its stock screen, as the
    # main window's, drawn straight into its swapchain. A depth-30 Xvfb
    # surface lists no 8-bit format, so the window's SDR output is
    # 10-bit, its codes sRGB.
    ('hdr-window-ds', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0'},
     [(800, 480, GREEN)],
     {'env': SDR_WINDOWS, 'log': [STOCK_DIRECT, SECOND_OUTPUT_SDR],
      'absent': [WINDOW_NOT_DRAWN], 'game': False,
      'window': [(800, 480, YELLOW, 'sdr')]}),
    # An SDR preset's screen in an SDR window: its chain's final pass
    # straight into the window's swapchain.
    ('hdr-preset-window-ds', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0',
      'video_shader_enable': 'true'},
     [(800, 480, GREEN)],
     {'preset': os.path.join(HERE, 'pass.slangp'), 'env': SDR_WINDOWS,
      'log': [SECOND_OUTPUT_SDR], 'absent': [WINDOW_NOT_DRAWN],
      'window': [(800, 480, YELLOW, 'sdr')]}),
    # The window draws its screen with the stock chain instead.
    ('hdr-emit-preset-window', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0',
      'video_shader_enable': 'true'}, [],
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'game': False,
      'env': SDR_WINDOWS,
      'log': [SECOND_OUTPUT_SDR, "Views' preset writes HDR: screen windows"],
      'absent': [WINDOW_NOT_DRAWN]}),
    # Screen 2's window takes the main window's HDR10 and encodes as it
    # does, its stock screen straight into its swapchain: two HDR10
    # swapchains, PQ codes in the window's, no game pass in either.
    ('hdr-window-hdr', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0'},
     [(800, 480, GREEN)],
     {'log': ['fake-hdr: HDR10 swapchain', 'fake-hdr: HDR10 swapchain',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN], 'window': [(800, 480, YELLOW)],
      'game': False}),
    # The display loses HDR10 with the window up: the window, made in
    # HDR10, is made again in SDR after the main window falls back, and
    # its FP16 image is freed. No points: the main window is then 10-bit
    # SDR, whose screenshots are not taken.
    ('hdr-window-drop', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0'}, [],
     # run.log, then retroarch.log
     {'env': {'FAKE_HDR_DROP_AFTER': '120'},
      'log': ['fake-hdr: HDR10 dropped', SECOND_OUTPUT_HDR10,
              'HDR10 not available on this surface, using SDR.',
              SECOND_OUTPUT_SDR],
      'absent': [WINDOW_NOT_DRAWN], 'game': False,
      'after': 'HDR10 not available on this surface, using SDR.'}),
    # HDR10 asked where every surface offers scRGB only, as on the AYN
    # Thor: both outputs come up scRGB, the window encodes for its own.
    ('hdr-window-scrgb-fallback', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0'}, [],
     # run.log, then retroarch.log
     {'env': {'FAKE_HDR_SCRGB_ONLY': '1'}, 'surface': 'scrgb',
      'log': ['fake-hdr: scRGB swapchain', 'fake-hdr: scRGB swapchain',
              'HDR10 not available on this surface, using scRGB.',
              '[Vulkan] Second output: scRGB'],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR',
                 'HDR game pass: mode 1'],
      'game': False,
      'after': '[Vulkan] Second output: scRGB'}),
    # Screen 2's window on RA-B, whose slot has paper white 400: its PQ
    # codes are 400 nits' while the main window, on RA-A with no slot,
    # keeps Video > HDR's 203. Its stock screen goes straight in.
    ('hdr-window-own-brightness', 'ds',
     dict(RA_B_WINDOW, video_hdr_display1_name='RA-B',
          video_hdr_display1_paper_white_nits='400'),
     [(800, 480, GREEN)],
     {'monitors': TWO_MONITORS,
      'log': ['fake-hdr: HDR10 swapchain', 'fake-hdr: HDR10 swapchain',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN], 'window': [(800, 480, YELLOW)],
      'window_white': 400.0, 'game': False}),
    # The same through the threaded wrapper's redraw.
    ('hdr-window-own-brightness-threaded', 'ds',
     dict(RA_B_WINDOW, video_hdr_display1_name='RA-B',
          video_hdr_display1_paper_white_nits='400',
          video_threaded='true'),
     [(800, 480, GREEN)],
     {'monitors': TWO_MONITORS,
      'log': ['fake-hdr: HDR10 swapchain', 'fake-hdr: HDR10 swapchain',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN], 'window': [(800, 480, YELLOW)],
      'window_white': 400.0, 'game': False}),
    # A preset's screen on RA-B: drawn in the window's FP16 image, then
    # encoded by its own HDR pass at RA-B's paper white.
    ('hdr-preset-window-own-brightness', 'ds',
     dict(RA_B_WINDOW, video_hdr_display1_name='RA-B',
          video_hdr_display1_paper_white_nits='400',
          video_shader_enable='true'),
     [(800, 480, GREEN)],
     {'preset': os.path.join(HERE, 'pass.slangp'), 'monitors': TWO_MONITORS,
      'log': ['fake-hdr: HDR10 swapchain', 'fake-hdr: HDR10 swapchain',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN], 'window': [(800, 480, YELLOW)],
      'window_white': 400.0}),
    # scRGB asked where the main window's surface offers it and the
    # window's HDR10 only: the main window is scRGB, the window HDR10.
    ('hdr-window-scrgb-main-hdr10', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0',
      'video_hdr_mode': '2'}, [],
     # run.log, then retroarch.log
     {'env': {'FAKE_HDR_SURFACES': 'scrgb,hdr10'}, 'surface': 'scrgb',
      'log': ['fake-hdr: surface 1 lists scrgb', 'fake-hdr: scRGB swapchain',
              'fake-hdr: surface 2 lists hdr10', 'fake-hdr: HDR10 swapchain',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR'],
      'window': [(800, 480, YELLOW)], 'game': False}),
    # The same with a preset: the HDR10 window's screen drawn in its FP16
    # image and encoded by HDR10's own HDR pass beside the scRGB main
    # window's.
    ('hdr-preset-window-scrgb-main-hdr10', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0',
      'video_hdr_mode': '2', 'video_shader_enable': 'true'}, [],
     # run.log, then retroarch.log
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'env': {'FAKE_HDR_SURFACES': 'scrgb,hdr10'}, 'surface': 'scrgb',
      'log': ['fake-hdr: surface 1 lists scrgb', 'fake-hdr: scRGB swapchain',
              'fake-hdr: surface 2 lists hdr10', 'fake-hdr: HDR10 swapchain',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR'],
      'window': [(800, 480, YELLOW)]}),
    # HDR10 asked where the window's surface offers scRGB only: the
    # window is scRGB beside the HDR10 main window.
    ('hdr-window-hdr10-on-scrgb', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0'}, [],
     # run.log, then retroarch.log
     {'env': {'FAKE_HDR_SURFACES': 'hdr10,scrgb'},
      'log': ['fake-hdr: surface 1 lists hdr10', 'fake-hdr: HDR10 swapchain',
              'fake-hdr: surface 2 lists scrgb', 'fake-hdr: scRGB swapchain',
              '[Vulkan] Second output: scRGB'],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR'], 'game': False}),
    # Screen 2's window on RA-B, whose slot turns HDR off: SDR there,
    # though its surface lists HDR10, while the main window keeps it.
    ('hdr-window-display-off', 'ds',
     dict(RA_B_WINDOW, video_hdr_display1_name='RA-B',
          video_hdr_display1_mode='0'),
     [(800, 480, GREEN)],
     {'monitors': TWO_MONITORS,
      'log': ['fake-hdr: surface 2 lists hdr10', SECOND_OUTPUT_SDR],
      'absent': [WINDOW_NOT_DRAWN, SECOND_OUTPUT_HDR10], 'game': False}),
    # Video > HDR Off and RA-B's slot HDR10, as on a desk with one HDR
    # monitor: the main window is SDR, its chains made without HDR, and
    # screen 2's window on RA-B encodes HDR10. No main points: the main
    # window is 10-bit SDR.
    ('hdr-window-display-hdr10', 'ds',
     dict(RA_B_WINDOW, video_hdr_mode='0', video_hdr_display1_name='RA-B',
          video_hdr_display1_mode='1'), [],
     {'monitors': TWO_MONITORS, 'game': None, 'composite': None,
      'log': ['fake-hdr: HDR10 swapchain', SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR'],
      'window': [(800, 480, YELLOW)]}),
    # HDR10 asked where the main window's surface offers SDR only and the
    # window's HDR10: the main window falls back to SDR, the window draws
    # its screen into an image of its own and encodes it in HDR10. No
    # main points: the main window is then 10-bit SDR.
    ('hdr-window-sdr-main', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0'}, [],
     # run.log, then retroarch.log
     {'env': {'FAKE_HDR_SURFACES': 'sdr,hdr10'}, 'game': None,
      'composite': None,
      'log': ['fake-hdr: surface 1 lists sdr',
              'fake-hdr: surface 2 lists hdr10', 'fake-hdr: HDR10 swapchain',
              '[Vulkan] HDR10 not available on this surface, using SDR.',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR'],
      'window': [(800, 480, YELLOW)]}),
    # The same through the threaded video wrapper.
    ('hdr-window-sdr-main-threaded', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0',
      'video_threaded': 'true'}, [],
     # run.log, then retroarch.log
     {'env': {'FAKE_HDR_SURFACES': 'sdr,hdr10'}, 'game': None,
      'composite': None,
      'log': ['fake-hdr: surface 1 lists sdr',
              'fake-hdr: surface 2 lists hdr10', 'fake-hdr: HDR10 swapchain',
              '[Vulkan] HDR10 not available on this surface, using SDR.',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR'],
      'window': [(800, 480, YELLOW)]}),
    # The same with a preset: its chain draws the window's screen into
    # an image in the main window's format, which the window's own HDR
    # pass encodes in HDR10.
    ('hdr-preset-window-sdr-main', 'ds',
     {'video_windows_enable': 'true', 'video_stereo_mode': '0',
      'video_shader_enable': 'true'}, [],
     # run.log, then retroarch.log
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'env': {'FAKE_HDR_SURFACES': 'sdr,hdr10'}, 'game': None,
      'composite': None,
      'log': ['fake-hdr: surface 1 lists sdr',
              'fake-hdr: surface 2 lists hdr10', 'fake-hdr: HDR10 swapchain',
              '[Vulkan] HDR10 not available on this surface, using SDR.',
              SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN, 'Second output: SDR'],
      'window': [(800, 480, YELLOW)]}),
    # Video > HDR's mode changed while the surface offers scRGB only, as
    # on the AYN Thor: HDR10 and scRGB make the same swapchain, so the
    # driver is not restarted for either, nor the swapchain made again;
    # Off restarts it once, in SDR.
    ('hdr-mode-kept', 'ds', {'video_stereo_mode': '0', 'menu_driver': 'rgui'},
     [],
     {'env': {'FAKE_HDR_SCRGB_ONLY': '1'}, 'surface': 'scrgb',
      'game': None, 'composite': None,
      'log': ['fake-hdr: scRGB swapchain', DRIVER_INIT],
      'after': 'fake-hdr: scRGB swapchain',
      'flips': [(VIDEO_HDR_MODE, 'right', 'scRGB', MAIN_KEPT),
                (VIDEO_HDR_MODE, 'left', 'HDR10 - scRGB (HDR10 not available)',
                 MAIN_KEPT),
                (VIDEO_HDR_MODE, 'left', 'Off',
                 {DRIVER_INIT: 1, 'swapchain SDR.': 1,
                  'fake-hdr: scRGB swapchain': 0})]}),
    # The same through the threaded video wrapper.
    ('hdr-mode-kept-threaded', 'ds',
     {'video_stereo_mode': '0', 'video_threaded': 'true',
      'menu_driver': 'rgui'}, [],
     {'env': {'FAKE_HDR_SCRGB_ONLY': '1'}, 'surface': 'scrgb',
      'game': None, 'composite': None,
      'log': ['fake-hdr: scRGB swapchain', DRIVER_INIT],
      'after': 'fake-hdr: scRGB swapchain',
      'flips': [(VIDEO_HDR_MODE, 'right', 'scRGB', MAIN_KEPT),
                (VIDEO_HDR_MODE, 'left', 'HDR10 - scRGB (HDR10 not available)',
                 MAIN_KEPT),
                (VIDEO_HDR_MODE, 'left', 'Off',
                 {DRIVER_INIT: 1, 'swapchain SDR.': 1,
                  'fake-hdr: scRGB swapchain': 0})]}),
    # Screen 2's window on RA-B, whose surface offers scRGB only: its
    # output stays as RA-B's Brightness changes, and as its page asks
    # scRGB, HDR10, Default (Video > HDR's HDR10) by turns. Off and then
    # scRGB each make its swapchain again on the same surface, handing
    # over the old one. The main window, on RA-A, is not restarted.
    ('hdr-window-mode-kept', 'ds',
     dict(RA_B_WINDOW, video_hdr_display1_name='RA-B',
          video_hdr_display1_mode='1', menu_driver='rgui'), [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SURFACES': 'hdr10,scrgb'},
      'game': False, 'composite': None,
      'log': ['fake-hdr: surface 2 lists scrgb',
              '[Vulkan] Second output: scRGB'],
      'absent': [WINDOW_NOT_DRAWN, 'fake-hdr: surface 3'],
      'after': '[Vulkan] Second output: scRGB',
      'chained': 2,
      'flips': [(RA_B_BRIGHTNESS, 'right', '200', WINDOW_KEPT),
                (RA_B_BRIGHTNESS, 'right', '210', WINDOW_KEPT),
                (RA_B_HDR_MODE, 'right', 'scRGB', WINDOW_KEPT),
                (RA_B_HDR_MODE, 'left', 'HDR10', WINDOW_KEPT),
                (RA_B_HDR_MODE, 'left', 'Default', WINDOW_KEPT),
                (RA_B_HDR_MODE, 'right', 'HDR10', WINDOW_KEPT),
                (RA_B_HDR_MODE, 'right', 'scRGB', WINDOW_KEPT),
                (RA_B_HDR_MODE, 'right', 'Off',
                 dict(WINDOW_REBUILT, **{SECOND_OUTPUT_SDR: 1})),
                (RA_B_HDR_MODE, 'left', 'scRGB',
                 dict(WINDOW_REBUILT,
                      **{'[Vulkan] Second output: scRGB': 1}))]}),
    # HDR10 asked where the main window's surface offers scRGB only: its
    # display's row says so, and RA-B's for screen 2's window there, read
    # once that window is made.
    ('hdr-shown-main', 'ds', MAIN_ROWS, [],
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SCRGB_ONLY': '1'},
      'surface': 'scrgb', 'game': None, 'composite': None,
      'log': ['[Vulkan] Second output: scRGB'],
      'after': '[Vulkan] Second output: scRGB',
      'shown': [(HDR_PAGE, 'RA-A', 'scRGB (HDR10 not available)'),
                (HDR_PAGE, 'RA-B', 'scRGB (HDR10 not available)')]}),
    # The same through the threaded video wrapper, whose menu draws on
    # the video thread.
    ('hdr-shown-main-threaded', 'ds', dict(MAIN_ROWS, video_threaded='true'),
     [],
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SCRGB_ONLY': '1'},
      'surface': 'scrgb', 'game': None, 'composite': None,
      'after': 'fake-hdr: scRGB swapchain',
      'shown': [(HDR_PAGE, 'RA-A', 'scRGB (HDR10 not available)')]}),
    # HDR10 asked and made: the bare mode.
    ('hdr-shown-main-asked', 'ds', MAIN_ROWS, [],
     {'monitors': TWO_MONITORS, 'game': None, 'composite': None,
      'after': 'fake-hdr: HDR10 swapchain',
      'shown': [(HDR_PAGE, 'RA-A', 'HDR10')]}),
    # The main window's surface lists no HDR pair; screen 2's window, on
    # RA-B's HDR10 surface, offers the menu. X11 cannot tell an SDR
    # display from a missing HDR path: not supported.
    ('hdr-shown-main-sdr', 'ds', dict(RA_B_WINDOW, menu_driver='rgui'), [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SURFACES': 'sdr,hdr10'},
      'game': None, 'composite': None,
      'log': ['fake-hdr: surface 1 lists sdr', SECOND_OUTPUT_HDR10],
      'after': SECOND_OUTPUT_HDR10,
      'shown': [(HDR_PAGE, 'RA-A', 'SDR (not supported)')]}),
    # scRGB asked on the same surface: served without a rebuild, and the
    # row follows the new ask.
    ('hdr-shown-main-kept', 'ds', MAIN_ROWS, [],
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SCRGB_ONLY': '1'},
      'surface': 'scrgb', 'game': None, 'composite': None,
      'after': 'fake-hdr: scRGB swapchain',
      'flips': [(VIDEO_HDR_MODE, 'right', 'scRGB', MAIN_KEPT)],
      'shown': [(HDR_PAGE, 'RA-A', 'scRGB')]}),
    # One display and no display rows: Video > HDR's Mode row says it.
    ('hdr-shown-mode-row', 'ds',
     {'video_stereo_mode': '0', 'menu_driver': 'rgui'}, [],
     {'env': {'FAKE_HDR_SCRGB_ONLY': '1'}, 'surface': 'scrgb',
      'game': None, 'composite': None,
      'after': 'fake-hdr: scRGB swapchain',
      'shown': [(HDR_PAGE, 'HDR', 'HDR10 - scRGB (HDR10 not available)')]}),
    # HDR10 asked where screen 2's window, on RA-B, has a surface with
    # scRGB only: RA-B's row says so, RA-A's shows the main window's.
    ('hdr-shown-window', 'ds', dict(RA_B_WINDOW, menu_driver='rgui'), [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SURFACES': 'hdr10,scrgb'},
      'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists scrgb',
              '[Vulkan] Second output: scRGB'],
      'after': '[Vulkan] Second output: scRGB',
      'shown': [(HDR_PAGE, 'RA-A', 'HDR10'),
                (HDR_PAGE, 'RA-B', 'scRGB (HDR10 not available)')]}),
    # The same through the threaded video wrapper, which makes the
    # window's output on the video thread.
    ('hdr-shown-window-threaded', 'ds',
     dict(RA_B_WINDOW, menu_driver='rgui', video_threaded='true'), [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SURFACES': 'hdr10,scrgb'},
      'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists scrgb',
              '[Vulkan] Second output: scRGB'],
      'after': '[Vulkan] Second output: scRGB',
      'shown': [(HDR_PAGE, 'RA-A', 'HDR10'),
                (HDR_PAGE, 'RA-B', 'scRGB (HDR10 not available)')]}),
    # The window's surface lists no HDR pair, read on X11 as for the
    # main window.
    ('hdr-shown-window-sdr', 'ds', dict(RA_B_WINDOW, menu_driver='rgui'), [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SURFACES': 'hdr10,sdr'},
      'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists sdr', SECOND_OUTPUT_SDR],
      'after': SECOND_OUTPUT_SDR,
      'shown': [(HDR_PAGE, 'RA-B', 'SDR (not supported)')]}),
    # RA-B's page turns HDR off: SDR as asked, no reason.
    ('hdr-shown-window-off', 'ds',
     dict(RA_B_WINDOW, video_hdr_display1_name='RA-B',
          video_hdr_display1_mode='0', menu_driver='rgui'), [],
     {'monitors': TWO_MONITORS, 'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists hdr10', SECOND_OUTPUT_SDR],
      'after': SECOND_OUTPUT_SDR,
      'shown': [(HDR_PAGE, 'RA-B', 'SDR')]}),
    # RA-B's page asks scRGB where its window's scRGB output serves it:
    # no rebuild, and the row follows the new ask.
    ('hdr-shown-window-kept', 'ds',
     dict(RA_B_WINDOW, video_hdr_display1_name='RA-B',
          video_hdr_display1_mode='1', menu_driver='rgui'), [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SURFACES': 'hdr10,scrgb'},
      'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists scrgb',
              '[Vulkan] Second output: scRGB'],
      'after': '[Vulkan] Second output: scRGB',
      'flips': [(RA_B_HDR_MODE, 'right', 'scRGB', WINDOW_KEPT)],
      'shown': [(HDR_PAGE, 'RA-B', 'scRGB')]}),
    # Screen 2's window, put on RA-B by Auto, sent back to the main
    # window without a driver init: RA-B's row no longer shows its output.
    ('hdr-shown-window-retired', 'ds', MAIN_ROWS, [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists hdr10', SECOND_OUTPUT_HDR10],
      'after': SECOND_OUTPUT_HDR10,
      'flips': [(SCREEN2_DISPLAY, 'right', 'Main Window', {DRIVER_INIT: 0})],
      'shown': [(HDR_PAGE, 'RA-B', '...')]}),
    # Screen 2's window, put on RA-B by Auto, dragged onto RA-A with no
    # remake: its saved bounds name no display, so RA-B's row no longer
    # shows its output and no other row does (RA-A's is the main
    # window's).
    ('hdr-shown-window-moved', 'ds', MAIN_ROWS, [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists hdr10', SECOND_OUTPUT_HDR10],
      'after': SECOND_OUTPUT_HDR10,
      'moves': [((100, 100), WINDOW_KEPT)],
      'shown': [(HDR_PAGE, 'RA-A', 'HDR10'), (HDR_PAGE, 'RA-B', '...')]}),
    # The same from the menu: a position given to the window, which has a
    # size, moves it off RA-B with no remake.
    ('hdr-shown-window-bounds', 'ds',
     dict(MAIN_ROWS, video_screen2_window_width='640',
          video_screen2_window_height='480'), [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'game': None, 'composite': None,
      'log': ['fake-hdr: surface 2 lists hdr10', SECOND_OUTPUT_HDR10],
      'after': SECOND_OUTPUT_HDR10,
      'flips': [(SCREEN2_WINDOW_X, 'right', '10', WINDOW_KEPT)],
      'shown': [(HDR_PAGE, 'RA-A', 'HDR10'), (HDR_PAGE, 'RA-B', '...')]}),
    # A guard: screen 2's window on RA-A, the main window's display, gets
    # HDR10 on its own surface; RA-A's row keeps the main window's.
    ('hdr-shown-window-same-display', 'ds',
     dict(RA_B_WINDOW, video_screen2_display='RA-A', menu_driver='rgui'),
     [],
     # run.log, then retroarch.log
     {'monitors': TWO_MONITORS, 'env': {'FAKE_HDR_SURFACES': 'scrgb,hdr10'},
      'surface': 'scrgb', 'game': None, 'composite': None,
      'log': ['fake-hdr: surface 1 lists scrgb',
              'fake-hdr: surface 2 lists hdr10', SECOND_OUTPUT_HDR10],
      'after': SECOND_OUTPUT_HDR10,
      'shown': [(HDR_PAGE, 'RA-A', 'scRGB (HDR10 not available)')]}),
]
# (game, composite) for the other cases that check the HDR passes they
# take; the runs made from a case (crop-threaded-menu-0,
# view-rect-ds-rect-nearest) take its entry. Stock views go straight
# into the swapchain; the anaglyph's canvas through the game pass.
HDR_PASSES = {'3ds-top-bottom': (False, False), '3ds-anaglyph': (True, False),
              'view-rect-ds': (True, False),
              # drawn whole, so straight to the swapchain
              'crop-threaded-menu': (False, True),
              # a None screen beside an SDR preset's, in FP16; stock
              # screens alone straight in
              'screens-shader-none': (True, False),
              'screens-shader-none-threaded': (True, False),
              'screens-shader-threaded': (True, False),
              'screens-shader-restart': (True, False),
              'screens-shader-game-entry': (True, False),
              'screens-shader-inset': (True, False),
              'screens-shader-filter': (False, False),
              'screens-shader-filter-smooth': (False, False),
              'screens-shader-filter-game': (True, False),
              'screens-shader-filter-toggle': (True, False),
              'screens-shader-filter-toggle-back': (True, False),
              'screens-shader-window': (True, False),
              'hdr-menu-brightness': (None, True)}
# Run only with RA_E2E_HDR=1, as MENU_CASES but compared by brightness:
# the menu in a views UI layer is encoded at menu nits, as without views.
# Menu nits apart from paper white show a layer encoded at paper white.
# [(name, map option, settings, stereo modes)]
HDR_MENU_CASES = [
    ('hdr-menu-brightness', '3ds',
     {'menu_driver': 'rgui', 'video_hdr_menu_nits': '400'}, ('0', '2')),
    ('hdr-menu-brightness-threaded', '3ds',
     {'menu_driver': 'rgui', 'video_hdr_menu_nits': '400',
      'video_threaded': 'true'}, ('0', '2')),
]
# PQ (SMPTE ST 2084), and Rec.2020 primaries to Rec.709 and back as
# hdr_common.glsl has them.
M1, M2 = 2610 / 16384, 2523 / 4096 * 128
C1, C2, C3 = 3424 / 4096, 2413 / 4096 * 32, 2392 / 4096 * 32
BT709_TO_2020 = ((0.6274040, 0.3292820, 0.0433136),
                 (0.0690970, 0.9195400, 0.0113612),
                 (0.0163916, 0.0880132, 0.8955950))
BT2020_TO_709 = ((1.6604910, -0.5876411, -0.0728499),
                 (-0.1245505, 1.1328999, -0.0083494),
                 (-0.0181508, -0.1005789, 1.1187297))
# The fake HDR10 layer's environment once built, and the directory it
# is built in, which main() removes.
HDR_LAYER_ENV = {}
HDR_LAYER_DIRS = []
HDR_LAYER_LOCK = threading.Lock()
# The core's rules cases (video_views_test_screens rules), each sent on
# the ds map for a frame, with whether the frontend must accept it and
# the screens_left_out it must leave: a number, 'sentinel' (not written:
# a refused map, or one without FLAG_SCREENS) or None (0 on
# IMAGES_DRIVERS, 0x4 elsewhere); then the full map.
SCREENS_SENTINEL = 0xa5a5a5a5
SCREENS_RULES = [
    ('no-flag', 1, 'sentinel'), ('zero-screens', 1, 0),
    ('absent-viewless', 1, 0), ('swap-one-side', 1, 0),
    ('swap-both', 1, 0), ('unknown-flags', 1, 0),
    ('too-many', 0, 'sentinel'), ('null-screens', 0, 'sentinel'),
    ('view-past-count', 0, 'sentinel'),
    # Screen 2's picture: left out wherever the frontend cannot take it
    ('image-null-unheld', 1, 0x4), ('image', 1, None),
    ('image-null-held', 1, None), ('image-null-serial', 1, 0x4),
    ('image-format', 1, 0x4), ('image-large', 1, 0x4),
    ('image-argb', 1, 0x4),
    # Screen 2 a LAYER: left out, no blend being drawn
    ('layer-placeholder', 1, 0x4), ('layer-styles', 1, 0x7c),
    ('layer-argb', 1, 0x4), ('layer-one-side-image', 1, 0x4),
    ('layer-order', 1, 0x4), ('layer-off', 1, 0x4),
    ('layer-upright', 1, 0x4), ('layer-upright-clear', 1, 0x4),
    ('layer-self', 0, 'sentinel'), ('layer-on-layer', 0, 'sentinel'),
    ('layer-on-over', 0, 'sentinel'), ('layer-range', 0, 'sentinel'),
    ('layer-nan', 0, 'sentinel'), ('layer-one-side', 0, 'sentinel'),
    ('layer-swap', 0, 'sentinel'), ('layer-group', 0, 'sentinel'),
    ('active-viewless', 0, 'sentinel'), ('blank-viewless', 0, 'sentinel'),
    ('eye-unpaired', 0, 'sentinel'), ('base-past-count', 0, 'sentinel'),
    ('over-self', 0, 'sentinel'), ('over-over', 0, 'sentinel'),
    ('size-negative', 0, 'sentinel'), ('anchor', 0, 'sentinel'),
    ('over-size', 0, 'sentinel'), ('opacity', 0, 'sentinel'),
    ('private-owners', 0, 'sentinel'), ('swap-self', 0, 'sentinel'),
    ('swap-past-count', 0, 'sentinel'), ('swap-disagree', 0, 'sentinel'),
    ('show-unknown', 0, 'sentinel'), ('state-unknown', 0, 'sentinel'),
    ('state-unknown-viewed', 0, 'sentinel'), ('order-mixed', 0, 'sentinel'),
    ('order-mixed-first', 0, 'sentinel'), ('full', 1, 0)]
SCREENS_CASE_RE = re.compile(
    r'\[video_views\] screens case=([\w-]+) accepted=(\d) '
    r'left_out=0x([0-9a-f]+)')
# layer-styles' five layers, screen and blend, as the frontend logs them.
SCREENS_LAYER_STYLES = [(3, 0), (4, 1), (5, 2), (6, 3), (7, 7)]
SCREENS_LAYER_RE = re.compile(r'\[Video\] Screen (\d+) layer: blend (\d+),')
SCREENS_FULL_RE = re.compile(r'\[video_views\] screens case=full ')
SCREEN_BUFFER_RE = re.compile(r'\[video_views\] screen_buffer=(\d)')
# The full map's screens as the frontend logs them.
SCREENS_FULL_LOG = [
    '[Video] Screen 1: "Top", flags 0x22, state 0, show 0, base 0, '
    'size 0.000, anchor 0, opacity 0.000, order 2, owners 0x0, '
    'swap with 2, group 1.',
    '[Video] Screen 2: "Bottom", flags 0x19, state 1, show 0, base 0, '
    'size 0.500, anchor 0, opacity 0.000, order 1, owners 0x0, '
    'swap with 0, group 1.',
    '[Video] Screen 3: "VMU A1", flags 0xd, state 2, show 2, base 0, '
    'size 0.250, anchor 8, opacity 0.750, order 3, owners 0x1, '
    'swap with 0, group 0.']
SCREEN_LOG_RE = re.compile(r'\[Video\] Screen \d+: .*')
# GET_VIDEO_SCREEN_BUFFER, which the frontend knows
SCREEN_BUFFER_UNSUPPORTED_RE = re.compile(
    r'\[Environ\] UNSUPPORTED \(#(?:108|65644)\)')
SCREENS_SWITCHED_RE = re.compile(r'\[video_views\] screens switched')
# The light gun aimed, with the menu closed, at the top screen's centre
# and then the bottom one's, as ds-horizontal lays them out. Aimed at
# the top first, so the second aim reads differently whatever the
# pointer's start. A blank screen still takes the gun.
# [(name, video_views_test_screens, the screen the second aim lands
# in: 'bottom', 'top' or None, points, what run_case() is given
# besides, with 'aim' the two points instead)]
SCREENS_AIM_SETTINGS = {'video_stereo_mode': '0', 'video_screen_layout': '1'}
SCREENS_AIM_POINTS = [(400, 480, GREEN), (1200, 480, YELLOW)]
# The bottom screen blank: black, in its place.
SCREENS_BOTTOM_BLANK = [(400, 480, GREEN), (1200, 480, BLACK)]
SCREENS_AIM_CASES = [
    ('screens-no-input', 'no_input', None, SCREENS_AIM_POINTS, {}),
    ('screens-no-input-off', 'no_input_off', 'bottom', SCREENS_AIM_POINTS,
     {}),
    ('screens-blank-aim', 'blank', 'bottom', SCREENS_BOTTOM_BLANK, {}),
    # NO_INPUT sent with a NULL refresh, aimed after it
    ('screens-no-input-null', 'no_input_null', None, SCREENS_AIM_POINTS,
     {'until': SCREENS_SWITCHED_RE})]
SCREENS_AIM = ((400, 480), (1200, 480))
GUN_RE = re.compile(r'\[video_views\] lightgun x=(-?\d+) y=(-?\d+) '
                    r'offscreen=(\d) trigger=(\d) '
                    r'packed=\((-?\d+),(-?\d+)\)')
# What the screens cases check is the frontend's, the same on every
# driver: they run on those of Linux-vulkan-validation.yml's views step.
SCREENS_DRIVERS = ('gl', 'glcore', 'vulkan', 'sdl2')
# Those and the drivers whose SCREENS bit the draw and status cases
# check on every status line: the bit comes from each driver's FALLBACK.
SCREENS_STATUS_DRIVERS = SCREENS_DRIVERS + (
    'sdl3', 'gdi', 'd3d8', 'd3d9_hlsl', 'd3d10', 'd3d11', 'd3d12', 'xvideo')
# Those of them that draw image screens: IMAGES set, lends given.
IMAGES_DRIVERS = ('gl', 'glcore', 'vulkan', 'd3d11')
# What the window shows of the ds map's two screens, laid out as
# SCREENS_AIM_SETTINGS has them. Screen 0 alone is 4:3, 1280 wide from
# x 160.
SCREENS_BOTH = SCREENS_AIM_POINTS
SCREENS_TOP_ALONE = [(800, 480, GREEN), (1200, 480, GREEN),
                     (100, 480, BLACK)]
SCREENS_NONE = [(400, 480, BLACK), (800, 480, BLACK), (1200, 480, BLACK)]
# Screen 1 over screen 0's bottom right corner at a quarter of its
# height (x 1120-1440, y 720-960): points 20 pixels either side of its
# edges, and its centre. Those in it take the colour it is drawn in.
SCREENS_INSET_AROUND = [(800, 480, GREEN), (1000, 840, GREEN),
                        (1100, 840, GREEN), (1280, 700, GREEN),
                        (1460, 840, BLACK)]
SCREENS_INSET_IN = [(1140, 840), (1280, 740), (1280, 840)]
SCREENS_INSET = SCREENS_INSET_AROUND + [
    (x, y, YELLOW) for x, y in SCREENS_INSET_IN]
SCREENS_INSET_BLANK = SCREENS_INSET_AROUND + [
    (x, y, BLACK) for x, y in SCREENS_INSET_IN]
# At half opacity, over GREEN.
SCREENS_INSET_HALF = SCREENS_INSET_AROUND + [
    (x, y, (128, 255, 0)) for x, y in SCREENS_INSET_IN]
SCREENS_INSET_BLANK_HALF = SCREENS_INSET_AROUND + [
    (x, y, (0, 128, 0)) for x, y in SCREENS_INSET_IN]
# Aimed at the inset's centre: it takes the gun, or with NO_INPUT the
# top screen under it does.
SCREENS_INSET_AIM = ((400, 480), (1280, 840))
SCREENS_AIM_CASES += [
    ('screens-over-aim', 'over', 'bottom', SCREENS_INSET,
     {'aim': SCREENS_INSET_AIM}),
    ('screens-over-no-input-aim', 'over_no_input', 'top', SCREENS_INSET,
     {'aim': SCREENS_INSET_AIM}),
    # Vertical layout turned 90 CCW: Bottom is (800, 0, 720, 960) at 3.75x,
    # so (980, 720) maps to core (64, 192 + 48) = (64, 240).
    ('screens-aim-layout-rot', 'shown', 'bottom',
     [(440, 480, GREEN), (95, 945, WHITE),
      (1160, 480, YELLOW), (815, 945, WHITE)],
     {'settings': {'video_screen_layout': '0', 'video_screen_rotation': '1'},
      'aim': ((440, 480), (980, 720)),
      'aim_expect': ((128, 96), (64, 240))}),
    # Choice A (libretro.h): Single plain screen with SET_ROTATION=1 and
    # layout_rotation=1 draws at 180 CCW in (160, 0, 1280, 960), while
    # touch undoes only layout_rotation=1: (1120, 240) -> (192, 144) and
    # (480, 720) -> (64, 48).
    ('screens-aim-core-layout-rot', 'image_turned', 'top',
     [(800, 480, GREEN), (1420, 940, WHITE), (80, 480, BLACK)],
     {'settings': {'video_screen_layout': '5', 'video_screen_rotation': '1'},
      'aim': ((1120, 240), (480, 720)),
      'aim_expect': ((192, 144), (64, 48))})]


def screens_over_points(stereo, colour):
    """The over cases' points, the inset's in @colour: in one picture
    ('0'), side by side ('1') or interlaced ('5', each again a row down,
    in the other eye's rows)."""
    if stereo == '1':
        inside = [(640, 840), (1440, 840), (640, 760), (1440, 760)]
        return [(300, 480, GREEN), (1100, 480, GREEN), (540, 840, GREEN),
                (1340, 840, GREEN)] + [(x, y, colour) for x, y in inside]
    points = SCREENS_INSET_AROUND + [
        (x, y, colour) for x, y in SCREENS_INSET_IN]
    if stereo == '5':
        points += [(x, y + 1, c) for x, y, c in points]
    return points


# The over modes: the inset's colour, and solid where the driver draws
# it so.
SCREENS_OVER_MODES = [('over', YELLOW, YELLOW), ('over_blank', BLACK, BLACK),
                      ('over_half', (128, 255, 0), YELLOW),
                      ('over_blank_half', (0, 128, 0), BLACK)]
# Drivers that draw an inset at its opacity; the rest draw it solid.
OPACITY_DRIVERS = ('gl', 'glcore', 'gl1', 'vulkan', 'd3d8', 'd3d9_hlsl',
                   'd3d10', 'd3d11', 'd3d12', 'sdl', 'sdl2', 'sdl3')
# The core's own screen choices, under the case directory. A file the
# frontend wrote again would have lost the comment.
CORE_FILE = os.path.join('video_views test', 'video_views test.screens.cfg')
CORE_FILE_OFF = {CORE_FILE: '# kept\nvideo_screen2_display = "off"\n'}
# A screen left out, blanked or drawn over another, drawn by the driver:
# on every driver. [(name, video_views_test_screens, points, what
# run_case() is given besides, with 'settings' added to
# SCREENS_AIM_SETTINGS, 'solid' the points instead on a driver not in
# OPACITY_DRIVERS and 'map' the map option instead of ds)]
SCREENS_DRAW_CASES = [
    ('screens-hidden', 'hidden', SCREENS_TOP_ALONE, {}),
    ('screens-blank-late', 'blank_late', SCREENS_BOTTOM_BLANK,
     {'until': SCREENS_SWITCHED_RE}),
    # Sent with a NULL refresh, every refresh after it NULL
    ('screens-hide-null', 'hide_null', SCREENS_TOP_ALONE,
     {'until': SCREENS_SWITCHED_RE}),
    ('screens-blank-null', 'blank_null', SCREENS_BOTTOM_BLANK,
     {'until': SCREENS_SWITCHED_RE}),
    # Threaded NULL-refresh redraw keeps layout_rotation=1 on Top.
    ('screens-rot-threaded', 'blank_null',
     [(440, 480, GREEN), (95, 945, WHITE), (1160, 480, BLACK),
      (40, 480, BLACK), (1560, 480, BLACK)],
     {'until': SCREENS_SWITCHED_RE,
      'settings': {'video_screen_layout': '0', 'video_screen_rotation': '1',
                   'video_threaded': 'true'}}),
    ('screens-none-shown', 'none_shown', SCREENS_NONE, {}),
    ('screens-over', 'over', SCREENS_INSET, {}),
    ('screens-over-blank', 'over_blank', SCREENS_INSET_BLANK, {}),
    ('screens-over-half', 'over_half', SCREENS_INSET_HALF,
     {'solid': SCREENS_INSET}),
    ('screens-over-blank-half', 'over_blank_half', SCREENS_INSET_BLANK_HALF,
     {'solid': SCREENS_INSET_BLANK}),
] + [
    # The over cases side by side and interlaced: an inset in each eye's
    # area, after its base there.
    ('screens-%s-%s' % (mode.replace('_', '-'), kind), mode,
     screens_over_points(stereo, colour),
     {'solid': screens_over_points(stereo, solid),
      'settings': {'video_stereo_mode': stereo}})
    for kind, stereo in (('sbs', '1'), ('interlaced', '5'))
    for mode, colour, solid in SCREENS_OVER_MODES]
# Not on the drivers that draw views straight from the frame and keep
# nothing to draw them again from: a NULL refresh leaves their last
# picture, or on XShm black.
SCREENS_NULL_CASES = ('screens-hide-null', 'screens-blank-null',
                      'screens-rot-threaded')
NO_REDRAW_DRIVERS = ('sdl', 'x11', 'xvideo', 'gdi')
# xvideo's interlaced path places and clears by itself: the late blank
# again there, in each eye's rows. An entry as above.
SCREENS_XV_INTERLACED_CASE = (
    'screens-blank-late-interlaced', 'blank_late',
    SCREENS_BOTTOM_BLANK + [(400, 481, GREEN), (1200, 481, BLACK)],
    {'until': SCREENS_SWITCHED_RE, 'settings': {'video_stereo_mode': '5'}})
# Through the pass preset of each driver whose views take one, which
# draws one view's passes after another: Top (view 0), made Bottom's
# inset by the user, must still go over it; on the 3ds map side by
# side, Bottom made Top's inset goes over each eye's Top, blank too;
# and the over cases. Entries as above.
SCREENS_PRESETS = {'gl': 'pass.glslp', 'glcore': 'pass.slangp',
                   'vulkan': 'pass.slangp', 'd3d9_hlsl': 'pass.cgp',
                   'd3d10': 'pass.slangp', 'd3d11': 'pass.slangp',
                   'd3d12': 'pass.slangp'}
SCREENS_STEREO_OVER = {
    'map': '3ds',
    'files': {CORE_FILE: 'video_screen2_display = "over:1"\n'},
    'settings': {'video_shader_enable': 'true', 'video_stereo_mode': '1'}}
SCREENS_PRESET_CASES = [
    ('screens-user-over-preset', 'shown',
     [(800, 480, YELLOW), (1280, 840, GREEN)],
     {'files': {CORE_FILE: 'video_screen1_display = "over:2"\n'},
      'settings': {'video_shader_enable': 'true'}}),
    ('screens-user-over-stereo-preset', 'shown',
     [(400, 480, RED), (1200, 480, BLUE), (720, 840, YELLOW),
      (1520, 840, YELLOW)], SCREENS_STEREO_OVER),
    ('screens-user-over-blank-stereo-preset', 'blank',
     [(400, 480, RED), (1200, 480, BLUE), (720, 840, BLACK),
      (1520, 840, BLACK)], SCREENS_STEREO_OVER),
] + [
    (name + '-preset', mode, points,
     dict(extra, settings=dict(extra.get('settings', {}),
                               video_shader_enable='true')))
    for name, mode, points, extra in SCREENS_DRAW_CASES
    if mode in [m for m, _, _ in SCREENS_OVER_MODES]]
# Not on glcore and vulkan: their preset's last pass draws a translucent
# inset solid.
SCREENS_PRESET_HALF = ('screens-over-half-preset',
                       'screens-over-half-sbs-preset',
                       'screens-over-half-interlaced-preset')
SCREENS_PRESET_SOLID = {'glcore': SCREENS_PRESET_HALF,
                        'vulkan': SCREENS_PRESET_HALF}
# A screen drawn without a shader (the core's NO_SHADER, the user's
# "none") and a screen's Filter: on the drivers that draw them.
SCREEN_NONE_DRIVERS = ('gl', 'glcore', 'vulkan', 'd3d9_hlsl', 'd3d10',
                       'd3d11', 'd3d12')
SCREEN_FILTER_DRIVERS = ('gl', 'glcore', 'vulkan', 'd3d9_hlsl', 'd3d10',
                         'd3d11', 'd3d12')
# A screen's own preset file: drivers that run one for a screen, that
# draw an image screen through a preset, and that give an own preset's
# passes that set no filter the screen's Filter.
SCREEN_OWN_SLANG_DRIVERS = ('vulkan', 'glcore', 'd3d10', 'd3d11', 'd3d12')
SCREEN_OWN_DRIVERS = SCREEN_OWN_SLANG_DRIVERS + ('gl',)
SCREEN_IMAGE_SHADER_DRIVERS = ('vulkan', 'glcore', 'd3d11', 'gl')
SCREEN_OWN_FILTER_DRIVERS = SCREEN_OWN_DRIVERS
# Own drivers that make every chain of a file from its one load, or on
# gl its one build in the frame
SCREEN_OWN_CLONE_DRIVERS = ('d3d10', 'd3d11', 'd3d12', 'gl')
# HISTORY_PRESET in the languages of the drivers that take no slang
SCREEN_HISTORY_PRESETS = {'gl': 'prev.glslp', 'd3d9_hlsl': 'prev.cgp'}
# Runs of pixels, (first x, last x + 1, y, colour, colour): across the
# white marker's right edge in each screen as SCREENS_AIM_SETTINGS lays
# them out, 3.125 pixels to a core pixel from (0, 180) and (800, 180),
# and across each one's middle, which the checker pattern fills. Sampled
# nearest a run has only its two colours; bilinear blends them.
SCREEN_TOP_EDGE = (15, 35, 192, WHITE, GREEN)
SCREEN_BOTTOM_EDGE = (815, 835, 192, WHITE, YELLOW)
SCREEN_TOP_CHECKER = (380, 420, 480, BLACK, WHITE)
SCREEN_BOTTOM_CHECKER = (1180, 1220, 480, BLACK, WHITE)
SCREEN_CHECKER = {'video_views_test_pattern': 'checker'}
SCREEN_SMOOTH = {'video_smooth': 'true'}
# The marker's edges with Bottom in a Game Screens window of its own: each
# screen alone, 5 pixels to a core pixel from x 160.
SCREEN_TOP_ALONE_EDGE = (185, 215, 17, WHITE, GREEN)
SCREEN_WINDOW_EDGE = (185, 215, 17, WHITE, YELLOW)
SCREEN_WINDOW_POINTS = [(800, 480, YELLOW), (100, 480, BLACK)]
SCREEN_WINDOWS = dict(SCREEN_SMOOTH, video_windows_enable='true')
# Bottom's Display row
SCREEN2_DISPLAY = (('Quick Menu', 'Game Screens', 'Bottom'),
                   'Display')
# video_driver_init_internal's line, once per init: after the switch,
# noshader_restart's restart.
SCREENS_RESTARTED_RE = re.compile(r'\[video_views\] screens switched'
                                  r'[\s\S]*\[Video\] Set video size to:')
# image_restart's or noshader_restart's restart, then the new driver's
# first views: the line above logs before that driver exists, and a
# screenshot asked for in between is lost with the old one.
SCREENS_SHADER_RESTARTED_RE = re.compile(SCREENS_RESTARTED_RE.pattern
                                         + r'[\s\S]*' + DIRECT_RE.pattern)
# Entries as SCREENS_DRAW_CASES', with 'preset' True to draw through the
# driver's SCREENS_PRESETS preset, whose passes sample nearest, or
# 'linear' through it sampling linear; 'opts' added to the core's
# options; 'hard' and 'blended' runs as above; 'window' those runs on
# the one screen window's shot, read on Xvfb in SDR only, with 'points'
# in place of SCREEN_WINDOW_POINTS where given, 'title' the window's
# title where given, and with 'wait' shot again until they pass, for at
# most 20 s; 'direct' a
# regex for the driver's line saying a view was drawn straight from the
# frame; 'until' as run_case() has it, which the logs must have; and
# 'toggle' how many times to toggle the shader before the screenshot,
# with 'burst' BURST_GAP apart.
SCREEN_NONE_CASES = [
    ('screens-shader-none', 'noshader', SCREENS_BOTH,
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE]}),
    # The user's Same as Game beats NO_SHADER.
    ('screens-shader-game-entry', 'noshader', SCREENS_BOTH,
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "game"\n'},
      'hard': [SCREEN_TOP_EDGE, SCREEN_BOTTOM_EDGE]}),
    # Threaded, the frame put off until the views are known, beside a
    # preset with history: the None screen reads the frame.
    ('screens-shader-none-threaded', 'noshader', SCREENS_BOTH,
     {'preset': HISTORY_PRESET,
      'drivers': ('gl', 'glcore', 'vulkan', 'd3d9_hlsl', 'd3d10',
                  'd3d11', 'd3d12'),
      'settings': dict(SCREEN_SMOOTH, video_threaded='true'),
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE]}),
    # Threaded beside SCREENS_PRESETS' preset: the map's None crosses
    # the wrapper.
    ('screens-shader-threaded', 'noshader', SCREENS_BOTH,
     {'preset': True, 'drivers': ('gl', 'vulkan'),
      'settings': dict(SCREEN_SMOOTH, video_threaded='true'),
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE]}),
    # Both screens None under a preset gl's views cannot take: drawn per
    # view, unshaded, not whole.
    ('screens-shader-none-mipmap', 'noshader', SCREENS_BOTH,
     {'preset': os.path.join(HERE, 'mipmap.glslp'), 'drivers': ('gl',),
      'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "none"\n'},
      'direct': DIRECT_RE,
      'blended': [SCREEN_TOP_EDGE, SCREEN_BOTTOM_EDGE]}),
    # Over a shaded Top: blended at its opacity, glcore's and vulkan's too.
    ('screens-shader-inset', 'noshader_inset', SCREENS_INSET_HALF,
     {'preset': True, 'solid': SCREENS_INSET}),
    # Bottom in its own window beside the preset's Top: drawn there
    # straight from the frame, in its Filter.
    ('screens-shader-window', 'noshader', SCREENS_TOP_ALONE,
     {'preset': True, 'drivers': ('vulkan', 'gl', 'd3d11', 'd3d12'),
      'settings': SCREEN_WINDOWS,
      'hard': [SCREEN_TOP_ALONE_EDGE], 'direct': WINDOW_DIRECT_RE,
      'window': {'blended': [SCREEN_WINDOW_EDGE]}}),
    ('screens-shader-window-sharp', 'noshader', SCREENS_TOP_ALONE,
     {'preset': True, 'drivers': ('vulkan', 'gl', 'd3d11', 'd3d12'),
      'settings': SCREEN_WINDOWS,
      'files': {CORE_FILE: 'video_screen2_filter = "sharp"\n'},
      'hard': [SCREEN_TOP_ALONE_EDGE], 'direct': WINDOW_DIRECT_RE,
      'window': {'hard': [SCREEN_WINDOW_EDGE]}}),
    ('screens-shader-window-threaded', 'noshader', SCREENS_TOP_ALONE,
     {'preset': HISTORY_PRESET,
      'drivers': ('vulkan', 'gl', 'd3d11', 'd3d12'),
      'settings': dict(SCREEN_WINDOWS, video_threaded='true'),
      'hard': [SCREEN_TOP_ALONE_EDGE], 'direct': WINDOW_DIRECT_RE,
      'window': {'blended': [SCREEN_WINDOW_EDGE]}}),
]
SCREEN_FILTER_CASES = [
    # No preset loaded: SHARP's Bottom nearest, Top bilinear.
    ('screens-shader-filter', 'sharp_view', [],
     {'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'hard': [SCREEN_BOTTOM_CHECKER], 'blended': [SCREEN_TOP_CHECKER]}),
    # The user's Smooth beats SHARP and Bilinear Filtering off.
    ('screens-shader-filter-smooth', 'sharp_view', [],
     {'opts': SCREEN_CHECKER, 'settings': {'video_smooth': 'false'},
      'files': {CORE_FILE: 'video_screen2_filter = "smooth"\n'},
      'hard': [SCREEN_TOP_CHECKER], 'blended': [SCREEN_BOTTOM_CHECKER]}),
    # The user's Sharp on a Same as Game Top beside NO_SHADER's Bottom,
    # Bilinear Filtering off: Top blended by the preset alone, also after
    # the shader is toggled off and on again; toggled off with Bilinear
    # Filtering on, Top drawn in its Filter and Bottom as before.
    ('screens-shader-filter-game', 'noshader', [],
     {'preset': 'linear', 'opts': SCREEN_CHECKER,
      'settings': {'video_smooth': 'false'},
      'files': {CORE_FILE: 'video_screen1_filter = "sharp"\n'},
      'hard': [SCREEN_BOTTOM_CHECKER], 'blended': [SCREEN_TOP_CHECKER]}),
    ('screens-shader-filter-toggle-back', 'noshader', [],
     {'preset': 'linear', 'opts': SCREEN_CHECKER,
      'settings': {'video_smooth': 'false'},
      'files': {CORE_FILE: 'video_screen1_filter = "sharp"\n'},
      'toggle': 2,
      'hard': [SCREEN_BOTTOM_CHECKER], 'blended': [SCREEN_TOP_CHECKER]}),
    ('screens-shader-filter-toggle', 'noshader', [],
     {'preset': 'linear', 'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_filter = "sharp"\n'},
      'toggle': 1,
      'hard': [SCREEN_TOP_CHECKER], 'blended': [SCREEN_BOTTOM_CHECKER]}),
    # Video Shaders off, so the preset is not loaded: the Same as Game Top
    # drawn stock in the user's Sharp, not Bilinear Filtering, which Bottom
    # takes.
    ('screens-shader-filter-off', 'noshader', [],
     {'preset': 'linear', 'drivers': ('vulkan', 'glcore', 'gl'),
      'opts': SCREEN_CHECKER,
      'settings': dict(SCREEN_SMOOTH, video_shader_enable='false'),
      'files': {CORE_FILE: 'video_screen1_filter = "sharp"\n'},
      'hard': [SCREEN_TOP_CHECKER], 'blended': [SCREEN_BOTTOM_CHECKER]}),
    # NO_SHADER's Bottom in the user's Sharp beside the linear preset's
    # Top, Bilinear Filtering on: after a restart of the driver, still
    # unshaded and nearest.
    ('screens-shader-restart', 'noshader_restart', [],
     {'preset': 'linear', 'drivers': ('vulkan', 'glcore', 'gl'),
      'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_filter = "sharp"\n'},
      'until': SCREENS_SHADER_RESTARTED_RE,
      'hard': [SCREEN_BOTTOM_CHECKER], 'blended': [SCREEN_TOP_CHECKER]}),
]
# Drivers that read the shader toggle each frame: it rebuilds no chain
# and logs nothing. The others log this once the toggle's chain is up,
# or has failed.
FAST_TOGGLE_DRIVERS = ('glcore', 'vulkan', 'd3d11', 'd3d12')
SHADER_APPLIED_RE = re.compile(r'\[Shaders\] (?:Applying shader: '
                               r'|Deferred load complete: '
                               r'|Deferred shader load failed\.)')
# Their views ignore the toggle: no case left toggled off.
SCREEN_NO_TOGGLE_DRIVERS = ('d3d9_hlsl', 'd3d10')
# A None screen drawn straight from a software frame beside a preset's
# views: the frame uploaded once, the preset's views copied out of it on
# the GPU, none written straight in.
SCREEN_MIXED_CASES = ('screens-shader-none', 'screens-shader-none-threaded',
                      'screens-shader-threaded', 'screens-shader-inset',
                      'screens-shader-filter-game',
                      'screens-shader-filter-toggle',
                      'screens-shader-filter-toggle-back',
                      'screens-shader-window', 'screens-shader-window-sharp',
                      'screens-shader-window-threaded')
# Bottom's own preset in its window, on drivers that build a window's
# own chain once the window has drawn: until it is logged built, the
# window draws Bottom straight from the frame, so no frame is written
# straight in. Checked from each driver init on: a window a restarted
# driver takes has no chain yet.
SCREEN_OWN_WINDOW_CASES = ('screens-shader-own-window',
                           'screens-shader-own-window-restart')
SCREEN_OWN_WINDOW_DRIVERS = ('d3d11', 'd3d12')
# A screen's Integer Scale, laid out as video_views_test's
# test_layout_integer_* cases have it: Bottom sent with INTEGER, Top
# without. Entries as SCREEN_NONE_CASES', with 'rects' the rectangles
# (x, y, w, h, colour) the screens fill, as rect_errors() reads them.
SCREEN_INTEGER_DRIVERS = ('gl', 'vulkan', 'd3d11')
SCREEN_INTEGER_CASES = [
    # Alone in each eye's 800x960 half: 3 pixels to a core pixel, not
    # 3.125.
    ('screens-integer-alone', 'integer', [],
     {'settings': {'video_stereo_mode': '2'},
      'files': {CORE_FILE: 'video_screen1_display = "off"\n'},
      'rects': [(16, 192, 768, 576, YELLOW), (816, 192, 768, 576, YELLOW)]}),
    # Sharing the window, the core's INTEGER is skipped: not integer,
    # though the user has Top On.
    ('screens-integer-shared', 'integer', [],
     {'files': {CORE_FILE: 'video_screen1_integer = "true"\n'},
      'rects': [(0, 180, 800, 600, GREEN), (800, 180, 800, 600, YELLOW)]}),
    # The user's On on both: integer.
    ('screens-integer-shared-on', 'integer', [],
     {'files': {CORE_FILE: 'video_screen1_integer = "true"\n'
                           'video_screen2_integer = "true"\n'},
      'rects': [(32, 192, 768, 576, GREEN), (800, 192, 768, 576, YELLOW)]}),
    # Made Top's inset by the user: 192 high, not 240, its bottom right
    # corner where it was.
    ('screens-integer-inset', 'integer', [],
     {'files': {CORE_FILE: 'video_screen2_display = "over:1"\n'},
      'rects': [(160, 0, 1280, 960, GREEN),
                (1184, 768, 256, 192, YELLOW)]}),
]
# What the frontend makes of show, state, the user's setting and the
# core's file: on SCREENS_DRIVERS. Each file a case starts with must be
# the same after it. Entries as SCREENS_DRAW_CASES'.
SCREENS_STATE_CASES = [
    ('screens-shown', 'shown', SCREENS_BOTH, {}),
    ('screens-absent', 'absent', SCREENS_TOP_ALONE, {}),
    ('screens-blank', 'blank', SCREENS_BOTTOM_BLANK, {}),
    ('screens-absent-back', 'absent_back', SCREENS_BOTH,
     {'until': SCREENS_SWITCHED_RE}),
    ('screens-user-off', 'shown', SCREENS_TOP_ALONE,
     {'settings': {'video_screen2_display': 'off'}}),
    # The user's Auto in the core's file beats the core's HIDDEN.
    ('screens-core-beaten', 'hidden', SCREENS_BOTH,
     {'files': {CORE_FILE: '# kept\nvideo_screen2_display = ""\n'}}),
    ('screens-per-core-own', 'shown', SCREENS_TOP_ALONE,
     {'files': CORE_FILE_OFF}),
    # A core of another name does not read it.
    ('screens-per-core-other', 'shown', SCREENS_BOTH,
     {'files': CORE_FILE_OFF,
      'env_extra': {'VIDEO_VIEWS_TEST_LIBRARY_NAME': 'video_views test B'}}),
    # Bottom made Top's inset by the user, at the default corner and
    # size, then at the top left at half Top's height.
    ('screens-user-over', 'shown', SCREENS_INSET,
     {'files': {CORE_FILE: 'video_screen2_display = "over:1"\n'}}),
    ('screens-user-over-corner', 'shown',
     [(480, 240, YELLOW), (1000, 700, GREEN)],
     {'files': {CORE_FILE: 'video_screen2_display = "over:1"\n'
                           'video_screen2_corner = "1"\n'
                           'video_screen2_size = "50"\n'}}),
    # Bottom SHOWN at a quarter of Top's height, beside it.
    ('screens-shown-sized', 'shown_sized',
     [(1440, 480, YELLOW), (640, 480, GREEN), (1440, 200, BLACK)], {}),
]
# What the core says of where its screens go, on every driver, and the
# two hotkeys. Large + Small and Hybrid put the screens where ds-large
# and ds-hybrid have them. Entries as SCREENS_DRAW_CASES'.
HOTKEY_RE = re.compile(r'\[Video\] (?:Screens swapped|Layout: )')
EMPHASIS_MOVED_RE = re.compile(r'\[video_views\] emphasis has moved for')


def hotkey_steps(how, swap, next_layout):
    """run_case()'s screen_steps for the ds map in Vertical: Swap Screens
    twice, then Next Screen Layout, each sent as send_hotkey() has it.
    The points at x 600 are in both layouts: a hotkey that did the
    other's work would leave another colour there."""
    rest = [(600, 240, GREEN), (600, 720, YELLOW)]
    return [('rest', None, [], rest),
            ('swapped', None, [(how, swap)],
             [(600, 240, YELLOW), (600, 720, GREEN)]),
            ('back', None, [(how, swap)], rest),
            ('next', None, [(how, next_layout)], None)]


# After hotkey_steps(): Horizontal, not swapped
HOTKEY_POINTS = [(400, 480, GREEN), (1200, 480, YELLOW), (600, 720, GREEN),
                 (400, 100, BLACK)]
SCREENS_LAYOUT_CASES = [
    ('ds-hotkeys', 'off', HOTKEY_POINTS,
     {'settings': {'video_screen_layout': '0'},
      'screen_steps': hotkey_steps('command', 'SWAP_SCREENS',
                                   'SCREEN_LAYOUT_NEXT')}),
    # The pair the third screen alone declares, with Top: in place until
    # Swap trades the two. Without it Swap would trade Top and Bottom
    ('screens-layout-pair', 'pair',
     [(533, 480, RED), (1333, 280, YELLOW), (1333, 680, GREEN)],
     {'settings': {'video_screen_layout': '3'},
      'screen_steps': [
          ('rest', None, [],
           [(533, 480, GREEN), (1333, 280, YELLOW), (1333, 680, RED)]),
          ('swapped', None, [('command', 'SWAP_SCREENS')], None)]}),
    # Bottom large; the small ones stay in the screens' order
    ('screens-layout-emphasis', 'emphasis',
     [(533, 480, YELLOW), (1333, 280, GREEN), (1333, 680, YELLOW)],
     {'settings': {'video_screen_layout': '4'}}),
    # Bottom first everywhere
    ('screens-layout-order', 'order',
     [(533, 480, YELLOW), (1333, 280, YELLOW), (1333, 680, GREEN)],
     {'settings': {'video_screen_layout': '4'}}),
    # Both others small; Swap trades the first two and leaves the third
    ('screens-layout-three', 'three',
     [(533, 480, YELLOW), (1333, 280, GREEN), (1333, 680, RED)],
     {'settings': {'video_screen_layout': '3', 'video_screen_swap': 'true'}}),
    # Bottom, held first, stays large while the emphasis is on Top and on
    # none in turn: taken once, either would leave Top large for good
    ('screens-layout-emphasis-flip', 'emphasis-flip',
     [(533, 480, YELLOW), (1333, 480, GREEN)],
     {'settings': {'video_screen_layout': '3'},
      'screen_steps': [('moved', EMPHASIS_MOVED_RE, [], None)]}),
]
# The hotkeys again by the keys bound to them, on SCREENS_DRIVERS on Xvfb
SCREENS_KEY_CASE = (
    'ds-hotkeys-keys', 'off', HOTKEY_POINTS,
    {'settings': {'video_screen_layout': '0', 'input_swap_screens': 'f10',
                  'input_screen_layout_next': 'f12'},
     'screen_steps': hotkey_steps('key', 'F10', 'F12')})
# Hybrid through a preset that draws each copy's own width as red, and as
# blue a FinalViewportSize that is not the copy's size. Side by side each
# eye is 800 wide and draws Top twice: a view's four draws, at two sizes.
# Entries as SCREENS_PRESET_CASES'.
HYBRID_SHADER = {'video_screen_layout': '4', 'video_shader_enable': 'true'}
SCREENS_LAYOUT_PRESET_CASES = [
    ('ds-hybrid-shader', 'off',
     [(533, 480, (133, 255, 0)), (1333, 280, (66, 255, 0)),
      (1333, 680, (66, 255, 0))],
     {'settings': HYBRID_SHADER, 'preset': 'output_size'}),
    ('ds-hybrid-shader-sbs', 'off',
     [(eye + x, y, (red, 255, 0)) for eye in (0, 800)
      for x, y, red in ((266, 480, 66), (666, 380, 33), (666, 580, 33))],
     {'settings': dict(HYBRID_SHADER, video_stereo_mode='2'),
      'preset': 'output_size'}),
    # 2-pass viewport-scaled preset on Vertical layout turned 90 CCW:
    # Rotation=1 (R=64), OriginalAspectRotated==1/OriginalAspect (G=255),
    # and pass-0 viewport-scaled OutputSize==480x360 (B=255) on all drivers.
    ('ds-rot-shader', 'off',
     [(440, 480, (64, 255, 255)), (1160, 480, (64, 255, 255))],
     {'settings': {'video_screen_layout': '0', 'video_screen_rotation': '1',
                   'video_shader_enable': 'true'},
      'preset': 'rot_info',
      'drivers': ('gl', 'glcore', 'vulkan', 'd3d10', 'd3d11', 'd3d12')}),
]
# On xvideo: a layout whose image is larger than the adaptor gives, then no
# map from the core. The SCREENS status stays off while the same settings
# would fail again: a change of one turns it on, the change back off.
# [(name, map, settings, the adaptor's longest side, [(menu entry, its
# value, the action that changes it, the value then, the action back)])]
GAME_SCREENS = ('Settings', 'Video', 'Game Screens')
XV_FAILED_CASES = [
    # An image 3200 wide
    ('screens-layout-failed-large', 'ds',
     {'video_screen_layout': '3', 'video_screen_ratio': '5.0'}, 3000,
     [('Large Screen Ratio', '5.0', 'left', '4.5', 'right'),
      ('Small Screen Position', 'Right', 'right', 'Right, Bottom', 'left'),
      ('Screen Gap', '0', 'right', '1', 'left')]),
    # 2518 wide
    ('screens-layout-failed-small', 'ds',
     {'video_screen_layout': '1', 'video_screen_small_size': '50',
      'video_screen_gap': '245'}, 2400,
     [('Small Screen Size', '50%', 'right', '55%', 'left')]),
    # 2246 wide, and 2082 with the smaller screen large
    ('screens-layout-failed-swap', '3ds', {'video_screen_layout': '3'}, 2160,
     [('Swap Screens', 'OFF', 'right', 'ON', 'left')]),
]
# The left button at the centre of each copy of Top in Hybrid, with the
# menu closed: at the centre of Top's view both times.
LAYOUT_TOUCH_CASE = (
    'ds-hybrid-touch', 'ds',
    {'video_stereo_mode': '0', 'video_screen_layout': '4'},
    [(533, 480, GREEN), (1333, 280, GREEN)])
LAYOUT_TOUCH_POINTS = ((533, 480), (1333, 280))
LAYOUT_TOUCH_AT = (128, 96)
TOUCH_RE = re.compile(r'\[video_views\] pointer x=-?\d+ y=-?\d+ '
                      r'pressed=1 packed=\((\d+),(\d+)\)')
RELEASED_RE = re.compile(r'\[video_views\] pointer pressed=0')
# The layout for the monitor the window is on, RA-A, on Xvfb and the
# drivers that learn its name there. Each source has a layout of its own,
# so the picture says which was used: Horizontal the settings', Vertical
# the core's default, Hybrid the core's for a monitor, Single the game's
# default, Large + Small the game's for RA-A.
# [(name, the layout shown, files, settings)]
DISPLAY_LAYOUT_DRIVERS = ('gl', 'glcore', 'vulkan')
DISPLAY_LAYOUT_MONITOR = 'RA-A'
DISPLAY_LAYOUT_MONITORS = ((DISPLAY_LAYOUT_MONITOR, 0),)
DISPLAY_LAYOUT_POINTS = {
    'Vertical': [(600, 240, GREEN), (600, 720, YELLOW), (200, 240, BLACK)],
    'Horizontal': HOTKEY_POINTS,
    'Large + Small': [(533, 480, GREEN), (1333, 480, YELLOW),
                      (1333, 180, BLACK)],
    'Hybrid': [(533, 480, GREEN), (1333, 280, GREEN), (1333, 680, YELLOW)],
    'Single': [(800, 480, GREEN), (100, 480, BLACK)],
    'Vertical-rot-270': [(440, 480, YELLOW), (785, 15, WHITE),
                         (1160, 480, GREEN), (1505, 15, WHITE),
                         (40, 480, BLACK), (1560, 480, BLACK)]}
DISPLAY_LAYOUT_FILE = ('# kept\nvideo_screen_layout = "%d"\n'
                       'video_layout_display1_name = "%s"\n'
                       'video_layout_display1_layout = "%d"\n')
DISPLAY_ROT_FILE = ('# kept\nvideo_screen_layout = "0"\n'
                    'video_screen_rotation = "%d"\n'
                    'video_layout_display1_name = "%s"\n'
                    'video_layout_display1_layout = "0"\n'
                    'video_layout_display1_rotation = "%d"\n')
GAME = 'Game.bin'
GAME_FILE = os.path.join('video_views test', 'layouts', 'Game.layouts.cfg')
DISPLAY_LAYOUT_CASES = [
    ('screens-display-layout', 'Hybrid',
     {CORE_FILE: DISPLAY_LAYOUT_FILE % (0, DISPLAY_LAYOUT_MONITOR, 4)}, {}),
    ('screens-display-layout-threaded', 'Hybrid',
     {CORE_FILE: DISPLAY_LAYOUT_FILE % (0, DISPLAY_LAYOUT_MONITOR, 4)},
     {'video_threaded': 'true'}),
    # A monitor that is not connected
    ('screens-display-layout-other', 'Vertical',
     {CORE_FILE: DISPLAY_LAYOUT_FILE % (0, 'RA-B', 4)}, {}),
    ('screens-game-layout', 'Large + Small',
     {CORE_FILE: DISPLAY_LAYOUT_FILE % (0, DISPLAY_LAYOUT_MONITOR, 4),
      GAME: 'game',
      GAME_FILE: DISPLAY_LAYOUT_FILE % (5, DISPLAY_LAYOUT_MONITOR, 3)}, {}),
    # Game RA-A rotation (3) beats core RA-A (2), defaults (0), and global (1).
    ('screens-display-rot', 'Vertical-rot-270',
     {CORE_FILE: DISPLAY_ROT_FILE % (0, DISPLAY_LAYOUT_MONITOR, 2),
      GAME: 'game',
      GAME_FILE: DISPLAY_ROT_FILE % (0, DISPLAY_LAYOUT_MONITOR, 3)},
     {'video_screen_layout': '0', 'video_screen_rotation': '1'}),
]
# A LAYER while RetroArch draws no blend, on SCREENS_LAYER_DRIVERS: the
# core that reads the status sends none and multiplies Top by Gel
# itself; one sent anyway is left out, Top as it was. Entries as
# SCREENS_DRAW_CASES', with 'left_out' each screens_left_out the core
# must log, in order, and no other.
SCREENS_LAYER_DRIVERS = SCREENS_DRIVERS + (
    'sdl3', 'gdi', 'd3d8', 'd3d9_hlsl', 'd3d10', 'd3d11', 'd3d12')
SCREENS_TOP_GEL = [(x, y, (0, 128, 0) if c == GREEN else c)
                   for x, y, c in SCREENS_TOP_ALONE]
SCREENS_LAYER_CASES = [
    ('screens-layer-fallback', 'layer', SCREENS_TOP_GEL,
     {'left_out': [0x0]}),
    ('screens-layer-sent', 'layer_sent', SCREENS_TOP_ALONE,
     {'left_out': [0x4]}),
]
# A core that turns itself with Bottom UPRIGHT, on SCREENS_DRIVERS and sdl3:
# Bottom is left out while the core is turned and drawn once it is not.
# Entries as SCREENS_LAYER_CASES'.
SCREENS_TURNED_CASES = [
    ('screens-upright-turned', 'upright_turned', SCREENS_BOTH,
     {'left_out': [0x2, 0x0], 'until': SCREENS_SWITCHED_RE}),
]
LEFT_OUT_RE = re.compile(r'\[video_views\] left_out=0x([0-9a-f]+)')
BLEND_RE = re.compile(r'\[video_views\] blend=0x([0-9a-f]+)')
GEL_RE = re.compile(r'\[video_views\] gel sent=(\d) baked=(\d)')
ALL_BLENDS = 0x1e0
# Add a driver here when its L2 compositor is ready to run the oracle.
SCREENS_STACK_DRIVERS = ('vulkan', 'glcore', 'gl', 'd3d11')
STACK_RE = re.compile(
    r'\[video_views\] stack frame=(\d+) phase=(\d+) accepted=(\d+)'
    r' sent=0x([0-9a-f]+) left_out=0x([0-9a-f]+)'
    r' held=0x([0-9a-f]+) lent=0x([0-9a-f]+)')
STACK_LATE_RE = re.compile(r'\[video_views\] stack frame=\d+ phase=1')
STACK_GREY = (100, 100, 100)
STACK_BLUE = (40, 100, 220)
STACK_GEL = (50, 50, 50)
STACK_SWITCH_ART = [
    (80, 480, (200, 0, 0)), (240, 480, (200, 0, 0)),
    (640, 480, STACK_GREY), (1120, 480, STACK_GEL),
    (1520, 480, STACK_GEL),
]
STACK_SWITCH_BEZEL_OFF = [
    (80, 480, BLACK), (240, 480, STACK_GREY),
    (640, 480, STACK_GREY), (1120, 480, STACK_GEL),
    (1520, 480, BLACK),
]
STACK_SWITCH_ALL_OFF = [
    (80, 480, BLACK), (240, 480, STACK_GREY),
    (640, 480, STACK_GREY), (1120, 480, STACK_GREY),
    (1520, 480, BLACK),
]
# Run-ahead two frames on, through its second instance
RUN_AHEAD_SECOND = {'run_ahead_enabled': 'true', 'run_ahead_frames': '2',
                    'run_ahead_secondary_instance': 'true'}
STACK_PRESET_FILES = {CORE_FILE: 'video_screen3_shader = "{art}"\n'}
STACK_ALPHA_POINTS = [
    (240, 240, STACK_GREY), (478, 240, (60,) * 3),
    (660, 240, (20,) * 3), (1118, 240, STACK_GREY),
    (1122, 240, (20,) * 3), (320, 720, (108,) * 3),
    (640, 720, (220, 100, 20)), (960, 720, (100, 0, 100)),
    (1280, 720, (70, 100, 160)),
]
STACK_PLACEMENT_POINTS = [
    (800, 80, (0, 0, 200)), (800, 880, (200, 200, 0)),
    (1300, 480, (0, 200, 0)), (800, 480, STACK_GREY),
    (100, 480, BLACK), (300, 100, BLACK),
]
STACK_TURN_ART = [
    (755, 420, (200, 0, 0)), (845, 420, (0, 200, 0)),
    (755, 540, (0, 0, 200)), (845, 540, (200, 200, 0)),
]
STACK_OFF_POINTS = [
    (230, 480, BLACK), (330, 480, STACK_GREY),
    (800, 80, (0, 0, 200)), (1240, 480, (0, 200, 0)),
]
STACK_WINDOW_MAIN = [
    (80, 480, BLACK), (800, 480, STACK_BLUE), (1520, 480, BLACK),
]
STACK_WINDOW_POINTS = [
    (800, 30, BLACK), (800, 930, BLACK),
    (130, 480, (200, 0, 0)), (1470, 480, (0, 200, 0)),
    (530, 280, (200, 200, 200)), (530, 680, STACK_GREY),
    (1060, 480, (50, 50, 50)),
]
STACK_WINDOW_AIM_POINTS = [
    (400, 20, (200, 200, 200)), (400, 580, STACK_GREY),
    (100, 300, (200, 0, 0)), (1100, 300, (0, 200, 0)),
    (400, 150, (200, 200, 200)), (400, 450, STACK_GREY),
    (800, 300, (50, 50, 50)),
]
STACK_WINDOW_RESIZE_POINTS = [
    (80, 200, BLACK), (1120, 200, BLACK),
    (260, 200, (200, 0, 0)), (940, 200, (0, 200, 0)),
    (460, 100, (200, 200, 200)), (460, 300, STACK_GREY),
    (730, 200, (50, 50, 50)),
]
STACK_WINDOW_REATTACH = [
    (800, 100, BLACK), (800, 860, BLACK),
    (320, 480, STACK_BLUE), (720, 480, (200, 0, 0)),
    (960, 360, (200, 200, 200)), (960, 600, STACK_GREY),
    (1280, 480, (50, 50, 50)), (1520, 480, (0, 200, 0)),
]
STACK_WINDOW_REPEAT_POINTS = [
    (800, 30, BLACK), (800, 930, BLACK),
    (130, 480, (200, 0, 0)), (1470, 480, (0, 200, 0)),
    (530, 480, STACK_GREY), (1060, 480, (100, 61, 80)),
]
STACK_WINDOW_REPEAT_RESIZE = [
    (80, 200, BLACK), (1120, 200, BLACK),
    (260, 200, (200, 0, 0)), (940, 200, (0, 200, 0)),
    (460, 200, STACK_GREY), (730, 200, (100, 61, 80)),
]
STACK_WINDOW_REPEAT_REATTACH = [
    (800, 100, BLACK), (800, 860, BLACK),
    (320, 480, STACK_BLUE), (720, 480, (200, 0, 0)),
    (960, 480, STACK_GREY), (1280, 480, (100, 61, 80)),
    (1520, 480, (0, 200, 0)),
]
# (name, core mode, raw layer mask, points, run settings). Rectangles
# are projected from a 4:3 root into 1600x960, or once into each eye.
SCREENS_STACK_CASES = [
    ('screens-stack-styles', 'stack_styles', 0xfc, [
        (320, 240, (150,) * 3), (640, 240, (200,) * 3),
        (960, 240, (89,) * 3), (1280, 240, (200,) * 3),
        (320, 720, (255,) * 3), (640, 720, (200,) * 3),
        (960, 720, STACK_GREY)], {}),
    ('screens-stack-order', 'stack_order', 0xfc, [
        (370, 480, (90,) * 3), (800, 480, (70,) * 3),
        (1230, 480, (70,) * 3)], {'point_tolerance': 4}),
    ('screens-stack-alpha', 'stack_alpha', 0x7e, STACK_ALPHA_POINTS,
     {'settings': {'video_smooth': 'true'}, 'lent': 0x3c}),
    ('screens-stack-alpha-copy', 'stack_alpha', 0x7e, STACK_ALPHA_POINTS,
     {'settings': {'video_smooth': 'true'}, 'copy': True, 'lent': 0}),
    ('screens-stack-blank', 'stack_blank', 0x3c, [
        (320, 480, BLACK), (640, 480, STACK_GREY),
        (960, 480, BLACK), (1280, 480, BLACK)], {}),
    ('screens-stack-blank-root', 'stack_blank_root', 0x4,
     [(400, 480, BLACK), (1000, 480, (40,) * 3)], {}),
    ('screens-stack-placement', 'stack_placement', 0x7c,
     STACK_PLACEMENT_POINTS + [(300, 480, (200, 0, 0))], {}),
    ('screens-stack-placement-aim', 'stack_placement', 0x7c,
     STACK_PLACEMENT_POINTS + [(300, 480, (200, 0, 0))],
     {'gun': [((820, 490), (134, 99)), ((300, 480), None)]}),
    ('screens-stack-placement-absent', 'stack_absent', 0x7c,
     STACK_PLACEMENT_POINTS + [(330, 480, BLACK)], {}),
    ('screens-stack-placement-off', 'stack_placement', 0x7c, STACK_OFF_POINTS,
     {'files': {CORE_FILE: 'video_screen3_display = "off"\n'}}),
    ('screens-stack-placement-off-default', 'stack_layer_off', 0x7c,
     STACK_OFF_POINTS, {}),
    ('screens-stack-placement-on', 'stack_layer_off', 0x7c,
     STACK_PLACEMENT_POINTS + [(300, 480, (200, 0, 0))],
     {'files': {CORE_FILE: 'video_screen3_display = "auto"\n'}}),
    ('screens-stack-placement-full', 'stack_placement', 0x7c, [
        (200, 480, (200, 0, 0)), (1400, 480, (0, 200, 0)),
        (320, 480, STACK_GREY), (230, 100, BLACK)],
     {'settings': {'aspect_ratio_index': '24'}}),
    ('screens-stack-placement-custom', 'stack_placement', 0x7c, [
        (190, 480, BLACK), (250, 480, (200, 0, 0)),
        (800, 180, (0, 0, 200)), (800, 480, STACK_GREY),
        (1350, 480, (0, 200, 0)), (1410, 480, BLACK)],
     {'settings': dict(CUSTOM_VP, custom_viewport_x='200',
                       custom_viewport_y='120', custom_viewport_width='1200',
                       custom_viewport_height='720')}),
    # 256x192 at 3x with its 1/4 borders: x224..1376, y48..912.
    ('screens-stack-placement-integer', 'stack_placement', 0x7c, [
        (200, 480, BLACK), (240, 480, (200, 0, 0)),
        (405, 480, (200, 0, 0)), (430, 480, STACK_GREY),
        (800, 40, BLACK), (800, 58, (0, 0, 200))],
     {'settings': {'video_scale_integer': 'true'}}),
    ('screens-stack-placement-crop', 'stack_crop', 0xc, [
        (10, 480, (200, 0, 0)), (650, 480, (200, 0, 0)),
        (700, 480, STACK_GREY), (900, 480, STACK_GREY),
        (950, 480, (0, 200, 0)), (1590, 480, (0, 200, 0))], {}),
    ('screens-stack-placement-derived', 'stack_derived', 0x4, [
        (550, 480, STACK_GREY), (565, 480, (0, 200, 200)),
        (800, 247, (0, 200, 200)), (800, 727, STACK_GREY)], {}),
    ('screens-stack-placement-derived-wide', 'stack_derived', 0x4, [
        (565, 480, STACK_GREY), (585, 480, (0, 200, 200)),
        (800, 247, STACK_GREY), (800, 262, (0, 200, 200))],
     {'settings': {'aspect_ratio_index': '1'}}),
    ('screens-stack-placement-over-game', 'stack_over_game', 0x4, [
        (650, 840, (200, 0, 0)), (1250, 840, STACK_BLUE),
        (1250, 480, STACK_GREY)],
     {'point_tolerance': 4,
      'gun': [((840, 500), (136, 100)), ((400, 480), (48, 96))]}),
    ('screens-stack-placement-over-art', 'stack_over_art', 0x4, [
        (400, 840, (200, 0, 0)), (650, 840, STACK_BLUE),
        (1250, 840, STACK_GREY)],
     {'point_tolerance': 4}),
    ('screens-stack-turn', 'stack_turn', 0xc,
     STACK_TURN_ART + [(520, 840, (0, 200, 200)), (1080, 120, STACK_GREY)],
     {}),
    ('screens-stack-turn-back', 'stack_turn_back', 0xc,
     STACK_TURN_ART + [(1080, 120, (0, 200, 200)), (520, 840, STACK_GREY)],
     {}),
    ('screens-stack-turn-user', 'stack_turn', 0xc, [
        (720, 420, (0, 200, 0)), (880, 420, (200, 200, 0)),
        (720, 540, (200, 0, 0)), (880, 540, (0, 0, 200)),
        (1280, 840, (0, 200, 200)), (320, 120, STACK_GREY)],
     {'settings': {'video_rotation': '1'}}),
    # stack_turn (core_rot=1) + layout_rotation=1: root and cyan layer turn
    # by 2 (180 CCW) in (160, 0, 1280, 960); UPRIGHT art turns by 1 (90 CCW).
    ('screens-stack-layout-rot', 'stack_turn', 0xc, [
        (720, 420, (0, 200, 0)), (880, 420, (200, 200, 0)),
        (720, 540, (200, 0, 0)), (880, 540, (0, 0, 200)),
        (1280, 840, (0, 200, 200)), (320, 120, STACK_GREY),
        (80, 480, BLACK), (1520, 480, BLACK)],
     {'settings': {'video_screen_rotation': '1'}}),
    # Net-0 cancellation: stack_turn (core_rot=1) + layout_rotation=3 ->
    # root and cyan layer draw at 0 deg in (160, 0, 1280, 960); UPRIGHT art
    # draws at 270 CCW.
    ('screens-rot-cancel', 'stack_turn', 0xc, [
        (720, 420, (0, 0, 200)), (880, 420, (200, 0, 0)),
        (720, 540, (200, 200, 0)), (880, 540, (0, 200, 0)),
        (320, 120, (0, 200, 200)), (1280, 840, STACK_GREY),
        (80, 480, BLACK), (1520, 480, BLACK)],
     {'settings': {'video_screen_rotation': '3'},
      'gun': [((320, 120), (32, 24)), ((1280, 840), (224, 168))]}),
    ('screens-stack-turn-upright-root', 'stack_upright_root', 0xc, [
        (320, 120, (0, 200, 200)), (715, 420, (200, 0, 0)),
        (885, 540, (200, 200, 0)), (1280, 840, STACK_GREY)], {}),
    ('screens-stack-turn-image-root', 'stack_image_root', 0xc, [
        (320, 120, (0, 200, 200)), (715, 420, (200, 0, 0)),
        (885, 540, (200, 200, 0)), (1280, 840, STACK_GREY)], {}),
    ('screens-stack-turn-aim', 'stack_turn_aim', 0x2, [
        (760, 420, STACK_BLUE), (520, 840, STACK_GREY)],
     {'gun': [((670, 430), (36, 268)), ((845, 540), (160, 312))]}),
    ('screens-stack-stereo', 'stack_stereo', 0x4, [
        (400, 480, (240, 140, 90)), (1200, 480, (90, 140, 240)),
        (120, 480, (200, 100, 50)), (1480, 480, (50, 100, 200))],
     {'map': '3ds', 'settings': {'video_stereo_mode': '1'}}),
    ('screens-stack-preset', 'stack_preset', 0x4, [
        (400, 480, (155, 94, 125)), (120, 480, (155,) * 3),
        (1200, 480, STACK_BLUE)],
     {'preset': 'screen_a.slangp', 'files': STACK_PRESET_FILES}),
    ('screens-stack-state', 'stack_state', 0x4, [
        (400, 480, (155, 94, 125)), (120, 480, (155,) * 3),
        (1000, 330, STACK_BLUE), (1450, 630, (140, 150, 120))],
     {'preset': 'screen_a.slangp', 'files': STACK_PRESET_FILES}),
    ('screens-stack-gl-edge', 'stack_gl_edge', 0x6, [
        (400, 0, (240, 0, 0)), (400, 2, (240, 0, 0)),
        (400, 957, (0, 240, 0)), (400, 959, (0, 240, 0)),
        (1120, 0, (240, 240, 0)), (1120, 2, (240, 240, 0)),
        (1120, 957, (240, 0, 240)), (1120, 959, (240, 0, 240)),
        (480, 240, (130, 10, 10)), (640, 360, (130, 10, 10)),
        (1119, 240, (20, 20, 200)), (960, 360, (20, 20, 200)),
        (480, 719, (10, 10, 130)), (640, 600, (10, 10, 130)),
        (1119, 719, (20, 240, 240)), (960, 600, (20, 240, 240)),
        (798, 359, (76, 15, 15))],
     {'settings': {'video_smooth': 'true'}}),
    ('screens-stack-preset-stereo', 'stack_preset', 0x4, [
        (220, 480, (55, 94, 165)), (1020, 480, (205, 94, 44)),
        (80, 480, (55, 155, 205)), (880, 480, (205, 155, 55)),
        (620, 480, STACK_BLUE), (1420, 480, STACK_BLUE)],
     {'preset': 'screen_a.slangp', 'files': STACK_PRESET_FILES,
      'map': '3ds', 'settings': {'video_stereo_mode': '1'}}),
    ('screens-stack-repeat', 'stack_repeat', 0x4, [
        (400, 480, STACK_GREY), (1200, 480, (50,) * 3)],
     {'until': STACK_LATE_RE}),
    ('screens-stack-nolayer', 'stack_nolayer', 0x0, STACK_SWITCH_ALL_OFF, {}),
    ('screens-stack-switch', 'stack_switch', 0xc, STACK_SWITCH_ART,
     {'switch': True}),
    ('screens-stack-threaded', 'stack_switch', 0xc, STACK_SWITCH_ART,
     {'switch': True, 'settings': {'video_threaded': 'true'}}),
    ('screens-stack-runahead', 'stack_switch', 0xc, STACK_SWITCH_ART,
     {'switch': True, 'settings': RUN_AHEAD_SECOND,
      'drivers': ('gl', 'glcore', 'vulkan')}),
    ('screens-stack-cfinal', 'stack_preset', 0x4, [
        (400, 480, (155, 94, 125)), (120, 480, (155,) * 3),
        (1200, 480, STACK_BLUE)],
     {'preset': 'stack_root_final.slangp', 'art': 'stack_art_final',
      'files': STACK_PRESET_FILES, 'drivers': ('d3d11',)}),
    ('screens-stack-srgb', 'stack_srgb', 0x4, [
        (400, 480, STACK_GREY), (1200, 480, (50,) * 3)],
     {'hw': {'vulkan': 'vulkan_srgb', 'd3d11': 'd3d11_srgb'},
      'drivers': ('vulkan', 'd3d11')}),
    # Intact stack routed to Screen 2's own window.
    ('screens-stack-window', 'stack_window', 0x3c, STACK_WINDOW_MAIN,
     {'preset': HISTORY_PRESET, 'drivers': ('vulkan', 'glcore', 'gl', 'd3d11'),
      'settings': SCREEN_WINDOWS, 'point_tolerance': 4,
      'stack_window': {
          'title': BOTTOM_WINDOW, 'points': STACK_WINDOW_POINTS,
          'aim_points': STACK_WINDOW_AIM_POINTS,
          'aim': [((600, 300), (128, 288)), ((100, 300), None)],
          'resize': (1200, 400), 'resize_points': STACK_WINDOW_RESIZE_POINTS,
          'resize_aim': [((600, 200), (128, 288)), ((260, 200), None)],
          'reattach': STACK_WINDOW_REATTACH}}),
    ('screens-stack-window-threaded', 'stack_window_repeat', 0x1c,
     STACK_WINDOW_MAIN,
     {'preset': HISTORY_PRESET, 'drivers': ('vulkan', 'glcore', 'gl', 'd3d11'),
      'settings': dict(SCREEN_WINDOWS, video_threaded='true'),
      'files': STACK_PRESET_FILES, 'until': STACK_LATE_RE,
      'point_tolerance': 4,
      'stack_window': {
          'title': BOTTOM_WINDOW, 'points': STACK_WINDOW_REPEAT_POINTS,
          'resize': (1200, 400), 'resize_points': STACK_WINDOW_REPEAT_RESIZE,
          'reattach': STACK_WINDOW_REPEAT_REATTACH}}),
]
HDR_STACK_CASES = [
    # Fake HDR10 output with an SDR stack still needs all four styles.
    ('hdr-stack-sdr', 'stack_hdr_raw', STACK_GREY, [ALL_BLENDS],
     [(0, 1, 4, 0), (1, 1, 4, 0)], {}),
    # The raw HDR10 codes are deliberately passed through unencoded:
    # the fallback supplies 100, neither the un-gelled 200 nor SDR PQ.
    ('hdr-stack-hdr10', 'stack_hdr', STACK_GREY, [0],
     [(0, 1, 4, 4), (1, 1, 0, 0)],
     {'preset': 'hdr10_pass.slangp', 'raw': True, 'passes': (False, False)}),
    # scRGB passthrough sends 100/255 * 80 nits. The PNG decoder
    # normalizes by the 203-nit paper white and applies gamma 1/2.4.
    ('hdr-stack-scrgb', 'stack_hdr', (117,) * 3, [0],
     [(0, 1, 4, 4), (1, 1, 0, 0)],
     {'preset': 'stack_scrgb.slangp', 'passes': (False, False),
      'surface': 'scrgb', 'settings': {'video_hdr_mode': '2'},
      'env_extra': {'FAKE_HDR_SURFACES': 'scrgb'}}),
    ('hdr-stack-layer-hdr10', 'stack_hdr', STACK_GREY, [0],
     [(0, 1, 4, 4), (1, 1, 0, 0)],
     {'preset': 'pass.slangp',
      'files': {CORE_FILE: 'video_screen3_shader = "%s"\n'
                % os.path.join(HERE, 'hdr10_pass.slangp')}}),
    # After the core starts baking for HDR10, switch just the preset.
    # The SDR preset inverts un-baked 200 to 55, then one gel gives 28.
    ('hdr-stack-recover', 'stack_hdr', (28,) * 3, [0, ALL_BLENDS],
     [(0, 1, 4, 4), (1, 1, 0, 0), (1, 1, 4, 0)],
     {'preset': 'hdr10_pass.slangp', 'switch': 'screen_a.slangp',
      'pre_shot': ([(800, 480, STACK_GREY)], True)}),
]
# With no screen placed the menu still lays out over the whole window,
# as it does over a frame without views: the second case, which the
# first one's menu must match. Opaque, so the frame behind is not seen.
SCREENS_MENU_SETTINGS = dict(SCREENS_AIM_SETTINGS, menu_driver='ozone',
                             menu_timedate_enable='false',
                             menu_framebuffer_opacity='1.000000')
SCREENS_MENU_CASE = ('screens-none-shown-menu', 'ds',
                     SCREENS_MENU_SETTINGS, [])
SCREENS_MENU_REF = ('screens-none-shown-menu-ref', 'none',
                    SCREENS_MENU_SETTINGS, [])
# With no map set, SCREENS says whether one sent now would have its
# views drawn: on SCREENS_STATUS_DRIVERS, unset on the drivers that
# would draw it whole. [(name, settings, those drivers, RetroArch's arguments)]
SCREENS_STATUS_CASES = [
    ('screens-status-no-map', {'video_stereo_mode': '0'}, (), ()),
    ('screens-status-no-map-anaglyph', {'video_stereo_mode': '4'},
     WHOLE_ANAGLYPH_DRIVERS, ()),
    ('screens-status-no-map-rolling',
     {'video_shader_subframes': '2', 'video_scan_subframes': 'true'},
     ('d3d10', 'd3d11', 'd3d12'), ()),
]
# gl draws a map whole under a preset that mipmaps the frame.
SCREENS_GL_STATUS_CASES = [
    ('screens-status-no-map-mipmap', {'video_shader_enable': 'true'},
     ('gl',), ('--set-shader=' + os.path.join(HERE, 'mipmap.glslp'),)),
]

# The image modes' screen 2, a 48x32 picture in quadrants: top left, top
# right, bottom left, bottom right. Mirrored by image_null's switch; at
# half opacity over GREEN.
MAGENTA = (255, 0, 255)
IMAGE_QUADRANTS = (RED, BLUE, WHITE, MAGENTA)
IMAGE_MIRRORED = (BLUE, RED, MAGENTA, WHITE)
IMAGE_HALF = ((128, 128, 0), (0, 128, 128), (128, 255, 128),
              (128, 128, 128))
# Where it lands, (x, y, width, height): beside Top, five pixels to a
# core pixel as Top, which moves to x 40 for it; and over Top's bottom
# right corner at a quarter of its height, 3:2.
SCREENS_IMAGE_BESIDE = (1320, 400, 240, 160)
SCREENS_IMAGE_INSET = (1080, 720, 360, 240)
# Top around each, and what lies past each edge of the picture: left,
# top, right, bottom (None: off the window).
SCREENS_IMAGE_BESIDE_TOP = [(680, 480, GREEN), (100, 480, GREEN),
                            (20, 480, BLACK)]
SCREENS_IMAGE_BESIDE_OUT = (GREEN, BLACK, BLACK, BLACK)
SCREENS_IMAGE_INSET_TOP = [(800, 480, GREEN)]
SCREENS_IMAGE_INSET_OUT = (GREEN, GREEN, BLACK, None)
# Under video_rotation 1 Top turns to 192x256 and the picture stays
# 48x32, side by side at 3.75 pixels to a core pixel, Top at x 350.
SCREENS_IMAGE_ROTATED = (1070, 420, 180, 120)
SCREENS_IMAGE_ROTATED_TOP = [(710, 480, GREEN), (360, 480, GREEN),
                             (340, 480, BLACK)]
# Top alone, turned: 720 wide from x 440. Past its sides, in from each
# corner past the marker, and where the picture is beside it or over a
# corner of it.
SCREENS_TOP_TURNED = [(800, 480, GREEN), (460, 480, GREEN),
                      (1140, 480, GREEN), (420, 480, BLACK),
                      (1180, 480, BLACK), (500, 60, GREEN),
                      (1100, 60, GREEN), (500, 900, GREEN),
                      (1100, 900, GREEN), (1205, 450, BLACK),
                      (1205, 510, BLACK), (300, 480, BLACK)]
IMAGE_SENT_RE = re.compile(r'\[video_views\] image serial=(\d+) '
                           r'accepted=(\d)')
IMAGE_NOT_LENT_RE = re.compile(r'\[video_views\] image buffer refused')
# image_lend_open's restart, then its hand-in.
SCREENS_LEND_OPEN_RE = re.compile(
    SCREENS_RESTARTED_RE.pattern
    + r'[\s\S]*\[video_views\] image serial=1 accepted=1')
# image_null's switch in each of run-ahead's two instances.
SCREENS_SWITCHED_TWICE_RE = re.compile(r'(\[video_views\] screens switched'
                                       r'[\s\S]*){2}')


def image_quadrants(rect):
    """The quadrants of the picture at rect, in IMAGE_QUADRANTS' order."""
    x, y, w, h = rect
    return [(x + w // 2 * i, y + h // 2 * j, w // 2, h // 2)
            for j in (0, 1) for i in (0, 1)]


def image_centres(rect, colours):
    """Each quadrant's centre in its colour."""
    return [(x + w // 2, y + h // 2, c)
            for (x, y, w, h), c in zip(image_quadrants(rect), colours)]


def image_points(rect, colours, out):
    """Each quadrant's centre and the second pixel in from each of its
    edges in its colour, and the second pixel past each edge of the
    picture in out's colour for that edge."""
    x, y, w, h = rect
    points = image_centres(rect, colours)
    for (qx, qy, qw, qh), c in zip(image_quadrants(rect), colours):
        cx, cy = qx + qw // 2, qy + qh // 2
        points += [(qx + 1, cy, c), (qx + qw - 2, cy, c),
                   (cx, qy + 1, c), (cx, qy + qh - 2, c)]
    cx, cy = x + w // 2, y + h // 2
    past = ((x - 2, cy), (cx, y - 2), (x + w + 1, cy), (cx, y + h + 1))
    return points + [(px, py, c) for (px, py), c in zip(past, out)
                     if c is not None]


def image_blends(rect, colours):
    """Across each edge between two quadrants, level with their centres:
    the second pixel each side, and the two quadrants' colours."""
    tl, tr, bl, br = colours
    x, y, w, h = rect
    mx, my = x + w // 2, y + h // 2
    top, bottom = y + h // 4, y + 3 * h // 4
    left, right = x + w // 4, x + 3 * w // 4
    return [((mx - 2, top), (mx + 1, top), tl, tr),
            ((mx - 2, bottom), (mx + 1, bottom), bl, br),
            ((left, my - 2), (left, my + 1), tl, bl),
            ((right, my - 2), (right, my + 1), tr, br)]


def screens_image_beside(colours):
    return SCREENS_IMAGE_BESIDE_TOP + image_points(
        SCREENS_IMAGE_BESIDE, colours, SCREENS_IMAGE_BESIDE_OUT)


def screens_image_rotated(colours):
    return SCREENS_IMAGE_ROTATED_TOP + image_points(
        SCREENS_IMAGE_ROTATED, colours, SCREENS_IMAGE_BESIDE_OUT)


def screens_image_inset(colours):
    return SCREENS_IMAGE_INSET_TOP + image_points(
        SCREENS_IMAGE_INSET, colours, SCREENS_IMAGE_INSET_OUT)


def screens_image_sbs(colours):
    """SCREENS_IMAGE_BESIDE's layout halved into each eye's half."""
    x, y, w, h = SCREENS_IMAGE_BESIDE
    points = []
    for eye in (0, W // 2):
        points += [(px // 2 + eye, py, c)
                   for px, py, c in SCREENS_IMAGE_BESIDE_TOP]
        points += image_points((x // 2 + eye, y, w // 2, h), colours,
                               SCREENS_IMAGE_BESIDE_OUT)
    return points


# The image modes, on IMAGES_DRIVERS. Entries as SCREENS_DRAW_CASES',
# with 'opts' added to the core's options, 'blends' pixels that must be
# neither side's colour, 'handins' how many pictures the core sends,
# 'preset' True to draw through the driver's SCREENS_PRESETS preset,
# 'hw' True to run once for each hardware kind EXACT_HW gives the driver,
# 'drivers' those of IMAGES_DRIVERS the case runs on, 'window' the
# colours of the picture's quadrants in screen 2's own window, which
# only the Xvfb runs can find, and 'left_out' as SCREENS_LAYER_CASES'.
SCREENS_IMAGE_CASES = [
    ('screens-image', 'image', screens_image_beside(IMAGE_QUADRANTS), {}),
    ('screens-image-over', 'image_over',
     screens_image_inset(IMAGE_QUADRANTS), {}),
    ('screens-image-over-half', 'image_over_half',
     screens_image_inset(IMAGE_HALF), {}),
    ('screens-image-over-blank', 'image_over_blank',
     screens_image_inset((BLACK,) * 4), {}),
    ('screens-image-smooth', 'image',
     SCREENS_IMAGE_BESIDE_TOP
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_QUADRANTS),
     {'opts': {'video_views_test_image_sharp': 'off'},
      'settings': {'video_smooth': 'true'},
      'blends': image_blends(SCREENS_IMAGE_BESIDE, IMAGE_QUADRANTS)}),
    ('screens-image-sharp-smooth', 'image',
     screens_image_beside(IMAGE_QUADRANTS),
     {'settings': {'video_smooth': 'true'}}),
    ('screens-image-copy', 'image', screens_image_beside(IMAGE_QUADRANTS),
     {'opts': {'video_views_test_image': 'copy'}}),
    ('screens-image-null', 'image_null',
     screens_image_beside(IMAGE_MIRRORED), {'until': SCREENS_SWITCHED_RE}),
    ('screens-image-restart', 'image_restart',
     screens_image_beside(IMAGE_QUADRANTS),
     {'until': SCREENS_SHADER_RESTARTED_RE, 'handins': 1}),
    # A buffer lent before a restart of the driver, handed in after it.
    ('screens-image-lend-open', 'image_lend_open',
     screens_image_beside(IMAGE_QUADRANTS),
     {'until': SCREENS_LEND_OPEN_RE, 'handins': 1, 'left_out': [0x0]}),
    ('screens-image-over-threaded', 'image_over',
     screens_image_inset(IMAGE_QUADRANTS),
     {'settings': {'video_threaded': 'true'}}),
    # The inset over Top's passes.
    ('screens-image-over-preset', 'image_over',
     screens_image_inset(IMAGE_QUADRANTS), {'preset': True}),
    # Placed in each eye, whose rows interlace: a picture missing from
    # either loses every other row.
    ('screens-image-interlaced', 'image',
     screens_image_beside(IMAGE_QUADRANTS),
     {'settings': {'video_stereo_mode': '5'}}),
    # Side by side under the preset: each eye's picture follows a pass
    # of Top's, which may leave the driver's own state behind.
    ('screens-image-stereo-preset', 'image',
     screens_image_sbs(IMAGE_QUADRANTS),
     {'preset': True, 'settings': {'video_stereo_mode': '1'}}),
    # Side by side straight from the frame: the right eye's Top follows
    # the left eye's picture, whose texture and filter it must not keep.
    ('screens-image-sbs', 'image', screens_image_sbs(IMAGE_QUADRANTS),
     {'settings': {'video_stereo_mode': '1'}}),
    # Over the core's own frame, bottom up or top down: the picture's
    # first row stays at the top.
    ('screens-image-hw', 'image', screens_image_beside(IMAGE_QUADRANTS),
     {'hw': True}),
    # The user's rotation turns Top, never the picture.
    ('screens-image-rotated', 'image',
     screens_image_rotated(IMAGE_QUADRANTS),
     {'settings': {'video_rotation': '1'}}),
    # video_rotation=1 + layout_rotation=1: Top turns by 2 (180 CCW),
    # standalone image ignores video_rotation and turns by 1 (90 CCW).
    ('screens-image-layout-rot', 'image',
     [(800, 576, GREEN), (1296, 944, WHITE), (250, 480, BLACK),
      (1350, 480, BLACK)]
     + image_points((736, 0, 128, 192), (BLUE, MAGENTA, RED, WHITE),
                    (BLACK, None, BLACK, GREEN)),
     {'settings': {'video_rotation': '1', 'video_screen_rotation': '1'}}),
    # A core that turns itself turns Top, never the picture, UPRIGHT or
    # not.
    ('screens-image-turned', 'image_turned',
     screens_image_rotated(IMAGE_QUADRANTS), {'left_out': [0x0]}),
    ('screens-image-upright-turned', 'image_upright_turned',
     screens_image_rotated(IMAGE_QUADRANTS), {'left_out': [0x0]}),
    # Bottom UPRIGHT in a turned core is left out, and the picture OVER
    # it is not drawn.
    ('screens-upright-over', 'upright_over', SCREENS_TOP_TURNED,
     {'left_out': [0x2]}),
    # In a Game Screens window of its own, Top alone in the main one.
    ('screens-image-window', 'image', SCREENS_TOP_ALONE,
     {'window': IMAGE_QUADRANTS, 'drivers': ('gl', 'vulkan'),
      'settings': {'video_windows_enable': 'true'}}),
    # The window drawn again for a picture changed on a NULL refresh.
    ('screens-image-window-null', 'image_null', SCREENS_TOP_ALONE,
     {'window': IMAGE_MIRRORED, 'drivers': ('gl', 'vulkan'),
      'settings': {'video_windows_enable': 'true'},
      'until': SCREENS_SWITCHED_RE}),
    # Run-ahead's second instance runs two frames ahead and is shown:
    # the main one sends its first picture's serial after the second
    # has switched, which only a store for each instance accepts.
    ('screens-image-runahead', 'image_null',
     screens_image_beside(IMAGE_MIRRORED),
     {'drivers': ('gl', 'glcore', 'vulkan'),
      'settings': RUN_AHEAD_SECOND,
      'until': SCREENS_SWITCHED_TWICE_RE}),
]
# Through screen_a each channel is inverted; through screen_b only green
# is left. The picture's quadrants through each, and in
# SCREENS_AIM_SETTINGS' layout each screen's marker, white, and the
# checker runs through screen_b.
CYAN = (0, 255, 255)
IMAGE_SCREEN_A = (CYAN, YELLOW, BLACK, GREEN)
IMAGE_SCREEN_A_MIRRORED = (YELLOW, CYAN, GREEN, BLACK)
# Across the edge of its top quadrants, beside the top screen
IMAGE_SCREEN_A_EDGE = (1430, 1450, 440, CYAN, YELLOW)
IMAGE_SCREEN_B = (BLACK, BLACK, GREEN, BLACK)
SCREEN_TOP_MARKER = (12, 192)
SCREEN_BOTTOM_MARKER = (812, 192)
SCREEN_TOP_CHECKER_B = (380, 420, 480, BLACK, GREEN)
SCREEN_BOTTOM_CHECKER_B = (1180, 1220, 480, BLACK, GREEN)
SCREEN_A_FILE = 'video_screen%d_shader = "{screen_a}"\n'
# screen_a loaded again after hide_back's Bottom came back, and settled
SCREEN_OWN_RELOADED_RE = re.compile(
    r'screen 1 shown again\n[\s\S]*Deferred: prepared [^\n]*screen_a'
    r'[\s\S]*screen 1 settled')
SCREEN_GAP_SETTLED_RE = re.compile(r'screen 1 settled')
# hide_back's Bottom back and settled
SCREEN_OWN_BACK_RE = re.compile(r'screen 1 shown again\n[\s\S]*screen 1 settled')
# A load of screen_a begun by the driver, or gl's build of it in the
# frame, and its first chain built
SCREEN_A_LOAD_RE = re.compile(
    r'(?:Deferred: prepared|\[GL\] Screen preset made:) [^\n]*screen_a\.')
SCREEN_A_BUILT_RE = re.compile(r'shader preset built: screen_a\.')
SCREEN_B_BUILT_RE = re.compile(r'shader preset built: screen_b\.')
SCREEN_LUT_BUILT_RE = re.compile(r'shader preset built: screen_lut\.')
SCREEN_SENSOR_BUILT_RE = re.compile(r'shader preset built: screen_sensor\.')
SCREEN_LONG_BUILT_RE = re.compile(r'shader preset built: screen_long\.')
SCREEN_LONG_TWO_BUILT_RE = re.compile(
    r'shader preset built: screen_long_[ab]\.[\s\S]*'
    r'shader preset built: screen_long_[ab]\.')
SCREEN_B_SCALED_BUILT_RE = re.compile(
    r'shader preset built: screen_b_scaled\.')
# screen_b_linear and screen_b_nearest both built
SCREEN_B_SET_BUILT_RE = re.compile(
    r'\A(?=[\s\S]*shader preset built: screen_b_linear\.)'
    r'(?=[\s\S]*shader preset built: screen_b_nearest\.)')
SCREEN_HISTORY_BUILT_RE = re.compile(r'shader preset built: screen_history\.')
SCREEN_ASPECT_BUILT_RE = re.compile(r'shader preset built: screen_aspect\.')
SCREEN_ONCE_BUILT_RE = re.compile(r'shader preset built: screen_once\.')
SCREEN_SIZE_BUILT_RE = re.compile(r'shader preset built: screen_size\.')
SCREEN_SIZE_UBO_BUILT_RE = re.compile(
    r'shader preset built: screen_size_ubo\.')
# noshader_restart's restart, then screen_a built by the new driver
SCREEN_A_RESTARTED_RE = re.compile(SCREENS_RESTARTED_RE.pattern + r'[\s\S]*'
                                   + SCREEN_A_BUILT_RE.pattern)
# screen_history, or screen_a, built, and image_null's switch in each of
# run-ahead's two instances
SCREEN_HISTORY_SWITCHED_RE = re.compile(
    r'\A(?=[\s\S]*shader preset built: screen_history\.)'
    r'(?=[\s\S]*' + SCREENS_SWITCHED_TWICE_RE.pattern + ')')
SCREEN_A_SWITCHED_RE = re.compile(
    r'\A(?=[\s\S]*shader preset built: screen_a\.)'
    r'(?=[\s\S]*' + SCREENS_SWITCHED_TWICE_RE.pattern + ')')
# Built, then VMU's SHARP on for SCR_GAP_SETTLED frames
SCREEN_HISTORY_SHARP_RE = re.compile(
    r'shader preset built: screen_history_unspec\.[\s\S]*'
    r'VMU SHARP on[\s\S]*VMU SHARP settled')
# Built, then VMU's SHARP turned on and off again
SCREEN_A_FLIPPED_RE = re.compile(r'shader preset built: screen_a\.[\s\S]*'
                                 r'VMU SHARP on[\s\S]*VMU SHARP off')
SCREEN_FEEDBACK_BUILT_RE = re.compile(
    r'shader preset built: screen_feedback\.')
SCREEN_SUBFRAME_BUILT_RE = re.compile(
    r'shader preset built: screen_subframe\.')
# gl's views of a hardware frame read where they lie, through the main
# preset or a screen's own
GL_VIEWS_IN_PLACE_RE = re.compile(
    r"\[GL\] Views' presets read the hardware frame where it lies\.")
GL_OWN_IN_PLACE_RE = re.compile(
    r'\[GL\] Screen presets read the hardware frame where it lies\.')
# A rewrite of a preset's passes for that made
GLSL_IN_PLACE_RE = re.compile(r'passes read a hardware frame\'s views where')
# Built, then sharp_late's screens SHARP for 120 frames
SCREEN_FEEDBACK_SHARP_RE = re.compile(
    r'shader preset built: screen_feedback\.[\s\S]*screens SHARP'
    r'[\s\S]*screen 1 settled')
# Two loads of screen_b begun by the driver
SCREEN_B_LOADS_RE = re.compile(
    r'Deferred: prepared [^\n]*screen_b\.[\s\S]*'
    r'Deferred: prepared [^\n]*screen_b\.')
# video_driver_init_internal's line when the wrapper starts
THREADED_VIDEO_RE = re.compile(r'\[Video\] Starting threaded video driver')
# The test input's accelerometer at 1 g from frame 2
SCREEN_SENSOR_INPUT = {
    'input_driver': 'test',
    'test_input_file_general': ('Z:' if WINE else '')
    + os.path.join(HERE, 'screen_sensor.ratst')}
# A screen's own file, named in the core's file as screen_own_paths()
# has {screen_a} and the rest. Entries as SCREEN_NONE_CASES', with
# 'logged' how many "could not be loaded" lines the log must have and
# 'loads' how many loads of screen_a; 'until_cloned' and 'loads_cloned'
# those on SCREEN_OWN_CLONE_DRIVERS.
# On SCREEN_OWN_DRIVERS:
SCREEN_OWN_CASES = [
    # Top's own screen_a beside Bottom's main preset, also threaded
    ('screens-shader-own', 'shown', [(400, 480, MAGENTA), (1200, 480, YELLOW)],
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: SCREEN_A_FILE % 1}, 'until': SCREEN_A_BUILT_RE,
      'hard': [SCREEN_BOTTOM_EDGE]}),
    ('screens-shader-own-threaded', 'shown',
     [(400, 480, MAGENTA), (1200, 480, YELLOW)],
     {'preset': True, 'settings': dict(SCREEN_SMOOTH, video_threaded='true'),
      'files': {CORE_FILE: SCREEN_A_FILE % 1}, 'until': SCREEN_A_BUILT_RE,
      'hard': [SCREEN_BOTTOM_EDGE], 'most': (THREADED_VIDEO_RE, 1),
      'logged': 0}),
    # The same past noshader_restart's restart, Bottom's Same as Game
    # beating NO_SHADER: screen_a built again by the new driver
    ('screens-shader-own-restart', 'noshader_restart',
     [(400, 480, MAGENTA), (1200, 480, YELLOW)],
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: SCREEN_A_FILE % 1
                + 'video_screen2_shader = "game"\n'},
      'until': SCREEN_A_RESTARTED_RE, 'hard': [SCREEN_BOTTOM_EDGE],
      'logged': 0}),
    # Top's own screen_a under run-ahead's second instance, loaded once,
    # on the d3d drivers, Top alone read: image_null for its saved state
    ('screens-shader-own-runahead', 'image_null', [(680, 480, MAGENTA)],
     {'drivers': ('d3d10', 'd3d11', 'd3d12'),
      'settings': RUN_AHEAD_SECOND,
      'files': {CORE_FILE: SCREEN_A_FILE % 1},
      'until': SCREEN_A_SWITCHED_RE, 'loads': 1, 'logged': 0}),
    # Video Shaders off from the start, or toggled off: Top drawn without
    # its file, in its Filter. The toggle is never skipped on
    # SCREEN_NO_TOGGLE_DRIVERS.
    ('screens-shader-off-cold', 'shown', SCREENS_BOTH,
     {'preset': True,
      'settings': dict(SCREEN_SMOOTH, video_shader_enable='false'),
      'files': {CORE_FILE: SCREEN_A_FILE % 1},
      'blended': [SCREEN_TOP_EDGE]}),
    ('screens-shader-toggle', 'shown', SCREENS_BOTH,
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: SCREEN_A_FILE % 1}, 'toggle': 1,
      'blended': [SCREEN_TOP_EDGE]}),
    # Top's own screen_lut: its LUT's blue at the file's LUT_MIX, 1,
    # where the default 0 leaves Top green
    ('screens-shader-own-lut', 'shown', [(400, 480, BLUE), (1200, 480, YELLOW)],
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_lut}"\n'},
      'until': SCREEN_LUT_BUILT_RE}),
    # Top's own screen_feedback, one pass that reads its own feedback:
    # cyan, where without it Top stays green
    ('screens-shader-own-feedback', 'shown',
     [(400, 480, CYAN), (1200, 480, YELLOW)],
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_feedback}"\n'},
      'until': SCREEN_FEEDBACK_BUILT_RE}),
    # Top's own screen_sensor, the one reader of the accelerometer: magenta
    # at the test input's 1 g, where read as noughts Top stays blue
    ('screens-shader-own-sensor', 'shown',
     [(400, 480, MAGENTA), (1200, 480, YELLOW)],
     {'preset': True, 'drivers': SCREEN_OWN_SLANG_DRIVERS,
      'settings': dict(SCREEN_SMOOTH, **SCREEN_SENSOR_INPUT),
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_sensor}"\n'},
      'until': SCREEN_SENSOR_BUILT_RE, 'logged': 0}),
    # Both on screen_feedback, then both SHARP: every target its pass
    # draws into, which take turns as the views' feedback, sampled
    # nearest from then on
    ('screens-shader-own-feedback-sharp', 'sharp_late', [],
     {'preset': True, 'drivers': ('gl', 'vulkan', 'glcore'),
      'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_feedback}"\n'
                           'video_screen2_shader = "{screen_feedback}"\n'},
      'hard': [SCREEN_TOP_CHECKER, SCREEN_BOTTOM_CHECKER],
      'until': SCREEN_FEEDBACK_SHARP_RE, 'logged': 0}),
    # Both on screen_a over the core's own GL frame, beside a main preset
    # no view draws through: each read where it lies, and no rewrite
    # asked of the main preset
    ('screens-shader-own-hw', 'shown',
     [(400, 480, MAGENTA), (1200, 480, BLUE)],
     {'preset': True, 'drivers': ('gl',), 'hw': 'gl_compat',
      'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: SCREEN_A_FILE % 1 + SCREEN_A_FILE % 2},
      'until': GL_OWN_IN_PLACE_RE, 'unlogged': GL_VIEWS_IN_PLACE_RE}),
    # screen_b clamped to its edge on both over the core's own GL frame,
    # Top Sharp, Bottom Smooth: a rewrite for whichever screen is drawn
    # first, the other copied, not a rewrite each view
    ('screens-shader-own-hw-filters', 'shown',
     [SCREEN_TOP_MARKER + (GREEN,), SCREEN_BOTTOM_MARKER + (GREEN,)],
     {'preset': True, 'drivers': ('gl',), 'hw': 'gl_compat',
      'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_b_edge}"\n'
                           'video_screen1_filter = "sharp"\n'
                           'video_screen2_shader = "{screen_b_edge}"\n'
                           'video_screen2_filter = "smooth"\n'},
      'hard': [SCREEN_TOP_CHECKER_B], 'blended': [SCREEN_BOTTOM_CHECKER_B],
      'until': GL_OWN_IN_PLACE_RE, 'most': (GLSL_IN_PLACE_RE, 2)}),
    # Both on screen_a without a main preset: each view of a software
    # frame written straight in, the frame not uploaded whole
    ('screens-shader-own-written', 'shown',
     [(400, 480, MAGENTA), (1200, 480, BLUE)],
     {'drivers': ('gl',),
      'settings': dict(SCREEN_SMOOTH, video_shader_enable='true'),
      'files': {CORE_FILE: SCREEN_A_FILE % 1 + SCREEN_A_FILE % 2},
      'until': SCREEN_A_BUILT_RE, 'direct': WRITE_SW_RE}),
    # Bottom's own screen_a, hidden a while and shown again: its chain
    # goes while it is hidden and is built again for its return, on
    # SCREEN_OWN_CLONE_DRIVERS cloned from the one load
    ('screens-shader-own-hidden', 'hide_back', [(400, 480, GREEN), (1200, 480, BLUE)],
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: SCREEN_A_FILE % 2},
      'until': SCREEN_OWN_RELOADED_RE, 'loads': 2,
      'until_cloned': SCREEN_OWN_BACK_RE, 'loads_cloned': 1}),
    # Blanked a while instead: its place stays, and its chain
    ('screens-shader-own-blank', 'blank_back', [(400, 480, GREEN), (1200, 480, BLUE)],
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: SCREEN_A_FILE % 2},
      'until': SCREEN_GAP_SETTLED_RE, 'loads': 1}),
    # Both on screen_a, Top's Display off: Bottom, alone, takes the one
    # load, which Top, placed nowhere, never takes
    ('screens-shader-own-shared-off', 'shown', [(800, 480, BLUE), (1200, 480, BLUE)],
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_display = "off"\n'
                           + SCREEN_A_FILE % 1 + SCREEN_A_FILE % 2},
      'until': SCREEN_A_BUILT_RE, 'loads': 1}),
    # Bottom's own screen_a in its own window, titled with its name, Top's
    # main preset in the main window, also threaded; then kept through the
    # sub-frame calls that leave the window's image as it was
    ('screens-shader-own-window', 'shown', SCREENS_TOP_ALONE,
     {'preset': True,
      'drivers': ('vulkan', 'gl', 'glcore', 'd3d11', 'd3d12'),
      'settings': SCREEN_WINDOWS,
      'files': {CORE_FILE: SCREEN_A_FILE % 2},
      'hard': [SCREEN_TOP_ALONE_EDGE],
      'window': {'points': [(800, 480, BLUE), (100, 480, BLACK)],
                 'title': 'RetroArch - Bottom'},
      'until': SCREEN_A_BUILT_RE, 'logged': 0}),
    ('screens-shader-own-window-threaded', 'shown', SCREENS_TOP_ALONE,
     {'preset': True,
      'drivers': ('vulkan', 'gl', 'glcore', 'd3d11', 'd3d12'),
      'settings': dict(SCREEN_WINDOWS, video_threaded='true'),
      'files': {CORE_FILE: SCREEN_A_FILE % 2},
      'hard': [SCREEN_TOP_ALONE_EDGE], 'most': (THREADED_VIDEO_RE, 1),
      'window': {'points': [(800, 480, BLUE), (100, 480, BLACK)]},
      'until': SCREEN_A_BUILT_RE, 'logged': 0}),
    # The same past noshader_restart's restart: the new driver takes the
    # window
    ('screens-shader-own-window-restart', 'noshader_restart',
     SCREENS_TOP_ALONE,
     {'preset': True, 'drivers': SCREEN_OWN_WINDOW_DRIVERS,
      'settings': SCREEN_WINDOWS,
      'files': {CORE_FILE: SCREEN_A_FILE % 2},
      'hard': [SCREEN_TOP_ALONE_EDGE],
      'window': {'points': [(800, 480, BLUE), (100, 480, BLACK)]},
      'until': SCREEN_A_RESTARTED_RE, 'logged': 0}),
    ('screens-shader-own-window-subframes', 'shown', SCREENS_TOP_ALONE,
     {'preset': True, 'drivers': ('vulkan', 'gl', 'glcore'),
      'settings': dict(SCREEN_WINDOWS, video_shader_subframes='2'),
      'files': {CORE_FILE: SCREEN_A_FILE % 2},
      'window': {'points': [(800, 480, BLUE), (100, 480, BLACK)]},
      'until': SCREEN_A_BUILT_RE, 'loads': 1}),
    # Bottom's own screen_a on Both, then in its window alone: the chain
    # the window draws stays
    ('screens-shader-own-window-from-both', 'shown', SCREENS_TOP_ALONE,
     {'preset': True, 'drivers': ('vulkan', 'gl', 'glcore'),
      'settings': dict(SCREEN_WINDOWS, menu_driver='rgui'),
      'files': {CORE_FILE: SCREEN_A_FILE % 2
                + 'video_screen2_display = "both"\n'},
      'after': 'shader preset built: screen_a.',
      'flips': [(SCREEN2_DISPLAY, 'left',
                 'Display: screen (%dx%d)' % (W, H), {})],
      'files_after': {CORE_FILE: 'video_screen2_display = "screen"\n'
                                 + SCREEN_A_FILE % 2},
      'cmds': ('MENU close',),
      'window': {'points': [(800, 480, BLUE), (100, 480, BLACK)]},
      'until': SCREEN_A_BUILT_RE, 'loads': 1}),
    # Top's own screen_subframe in three sub-frames: blue only while
    # the later two draw with their own numbers
    ('screens-shader-own-subframes', 'shown',
     [(400, 480, BLUE), (1200, 480, YELLOW)],
     {'preset': True, 'drivers': ('vulkan',),
      'settings': dict(SCREEN_SMOOTH, video_shader_subframes='3'),
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_subframe}"\n'},
      'until': SCREEN_SUBFRAME_BUILT_RE}),
    # Top's own screen_long, 33 passes; then a file of 17 passes a
    # screen, sampled two ways, at once
    ('screens-shader-own-long', 'shown',
     [(400, 480, MAGENTA), (1200, 480, YELLOW)],
     {'preset': True, 'drivers': SCREEN_OWN_SLANG_DRIVERS,
      'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_long}"\n'},
      'until': SCREEN_LONG_BUILT_RE, 'logged': 0}),
    ('screens-shader-own-long-two', 'shown',
     [(400, 480, MAGENTA), (1200, 480, BLUE)],
     {'preset': True, 'drivers': SCREEN_OWN_SLANG_DRIVERS,
      'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_long_a}"\n'
                           'video_screen2_shader = "{screen_long_b}"\n'},
      'until': SCREEN_LONG_TWO_BUILT_RE, 'logged': 0}),
    # A file the driver's create refuses: Bottom drawn as None. d3d11
    # lets two passes share an alias.
    ('screens-shader-own-bad-alias', 'shown', SCREENS_BOTH,
     {'preset': True, 'drivers': ('vulkan', 'glcore'),
      'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{screen_alias}"\n'},
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE],
      'logged': 1}),
    # A file whose passes declare one parameter two ways, which the
    # driver's main path refuses: Bottom drawn as None
    ('screens-shader-own-dup-mismatch', 'shown', SCREENS_BOTH,
     {'preset': True, 'drivers': SCREEN_OWN_SLANG_DRIVERS,
      'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{screen_dup}"\n'},
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE],
      'logged': 1}),
    # A file that writes HDR10: drawn as None, without HDR10 output and,
    # since a screen's own passes draw SDR, with it
    ('screens-shader-own-hdr10', 'shown', SCREENS_BOTH,
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{hdr10_pass}"\n'},
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE],
      'logged': 1}),
]
# On SCREEN_NONE_DRIVERS, SCREEN_UNRUN_CASES not on SCREEN_OWN_SLANG_DRIVERS:
# Bottom's file drawn as None beside Top's main preset, never through
# the main preset: screen_a.slangp on a driver that runs no slang for a
# screen, and a file that is not there.
SCREEN_OWN_NONE_CASES = [
    ('screens-shader-unsupported', 'shown', SCREENS_BOTH,
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{screen_a_slang}"\n'},
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE],
      'logged': 1}),
    ('screens-shader-missing', 'shown', SCREENS_BOTH,
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{missing}"\n'},
      'hard': [SCREEN_TOP_EDGE], 'blended': [SCREEN_BOTTOM_EDGE],
      'logged': 1}),
]
SCREEN_UNRUN_CASES = ('screens-shader-unsupported',)
# On SCREEN_IMAGE_SHADER_DRIVERS, entries as SCREENS_IMAGE_CASES', with
# 'preset' a path, 'cmds' as run_case() has them, and 'window_wait' True
# to shoot the window again until its colours pass, for at most 20 s:
SCREEN_IMAGE_SHADER_CASES = [
    # VMU, Same as Game, through the main preset, which is screen_a here;
    # with NO_SHADER, at its own colours.
    ('screens-shader-image', 'image',
     [(680, 480, MAGENTA)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_SCREEN_A),
     {'preset': '{screen_a}'}),
    ('screens-shader-image-noshader', 'image_noshader',
     [(680, 480, MAGENTA)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_QUADRANTS),
     {'preset': '{screen_a}'}),
    # VMU's own screen_a beside Top's main preset
    ('screens-shader-image-own', 'image',
     [(680, 480, GREEN)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_SCREEN_A),
     {'preset': True, 'files': {CORE_FILE: SCREEN_A_FILE % 3},
      'until': SCREEN_A_BUILT_RE}),
    # The same, VMU's SHARP turned over every 45 frames under Bilinear
    # Filtering: d3d11 and gl set the filter at the draw, so the chain
    # and the one load are kept
    ('screens-shader-image-own-flip', 'image',
     [(680, 480, GREEN)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_SCREEN_A),
     {'preset': True, 'drivers': ('d3d11', 'gl'), 'settings': SCREEN_SMOOTH,
      'opts': {'video_views_test_image_sharp': 'flip'},
      'files': {CORE_FILE: SCREEN_A_FILE % 3},
      'until': SCREEN_A_FLIPPED_RE, 'loads': 1}),
    # VMU's own screen_aspect, the picture's aspect_ratio 2:1 against its
    # pixels' 3:2: green where OriginalAspect is the screen's
    ('screens-shader-image-own-aspect', 'image_aspect',
     [(680, 480, GREEN), (1440, 480, GREEN)],
     {'preset': True,
      'files': {CORE_FILE: 'video_screen3_shader = "{screen_aspect}"\n'},
      'until': SCREEN_ASPECT_BUILT_RE}),
    # VMU's own screen_history, the picture a frame back inverted
    ('screens-shader-image-own-history', 'image',
     [(680, 480, GREEN)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_SCREEN_A),
     {'preset': True,
      'files': {CORE_FILE: 'video_screen3_shader = "{screen_history}"\n'},
      'until': SCREEN_HISTORY_BUILT_RE}),
    # The same through gl's screen_history_unspec, whose pass sets no
    # filter, under Bilinear Filtering until VMU's SHARP comes on: the
    # kept picture is sampled nearest from then on
    ('screens-shader-image-own-history-sharp', 'image',
     [(680, 480, GREEN)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_SCREEN_A),
     {'preset': True, 'drivers': ('gl',), 'settings': SCREEN_SMOOTH,
      'opts': {'video_views_test_image_sharp': 'late'},
      'files': {CORE_FILE:
                'video_screen3_shader = "{screen_history_unspec}"\n'},
      'until': SCREEN_HISTORY_SHARP_RE, 'hard': [IMAGE_SCREEN_A_EDGE]}),
    # The same history under run-ahead's second instance, shown from a
    # picture store, and so a texture, of its own: image_null's mirrored
    # picture a frame back inverted
    ('screens-shader-image-own-history-runahead', 'image_null',
     [(680, 480, GREEN)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_SCREEN_A_MIRRORED),
     {'preset': True, 'drivers': ('gl', 'glcore', 'vulkan'),
      'settings': RUN_AHEAD_SECOND,
      'files': {CORE_FILE: 'video_screen3_shader = "{screen_history}"\n'},
      'until': SCREEN_HISTORY_SWITCHED_RE}),
    # Top's own screen_a under run-ahead's second instance, loaded once;
    # VMU as the shown instance's store has it
    ('screens-shader-runahead', 'image_null',
     [(680, 480, MAGENTA)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_MIRRORED),
     {'drivers': ('gl', 'glcore', 'vulkan', 'd3d11'),
      'settings': RUN_AHEAD_SECOND,
      'files': {CORE_FILE: SCREEN_A_FILE % 1},
      'until': SCREEN_A_SWITCHED_RE, 'loads': 1, 'logged': 0}),
    # A core that turns itself turns Top, never VMU's picture through its
    # own screen_a
    ('screens-shader-image-own-turned', 'image_turned',
     [(710, 480, GREEN)]
     + image_centres(SCREENS_IMAGE_ROTATED, IMAGE_SCREEN_A),
     {'preset': True, 'files': {CORE_FILE: SCREEN_A_FILE % 3},
      'until': SCREEN_A_BUILT_RE, 'left_out': [0x0]}),
    # The main preset changed to screen_b: VMU follows it, Top keeps its
    # own screen_a. No view is drawn through the main preset, which
    # 'preset' would check.
    ('screens-shader-image-main-change', 'image',
     [(680, 480, MAGENTA)]
     + image_centres(SCREENS_IMAGE_BESIDE, IMAGE_SCREEN_B),
     {'args': ('--set-shader={main}',),
      'settings': {'video_shader_enable': 'true'},
      'files': {CORE_FILE: SCREEN_A_FILE % 1},
      'until': SCREEN_A_BUILT_RE, 'cmds': ('SET_SHADER {screen_b}',)}),
    # VMU in a window of its own: through the main preset there too, Top
    # alone in the main window; through its own screen_a beside Top's
    # main preset
    ('screens-shader-image-window', 'image',
     [(800, 480, MAGENTA), (1200, 480, MAGENTA), (100, 480, BLACK)],
     {'preset': '{screen_a}', 'window': IMAGE_SCREEN_A, 'window_wait': True,
      'drivers': ('gl', 'glcore', 'vulkan', 'd3d11'),
      'settings': {'video_windows_enable': 'true'}}),
    ('screens-shader-image-own-window', 'image', SCREENS_TOP_ALONE,
     {'preset': True, 'window': IMAGE_SCREEN_A, 'window_wait': True,
      'drivers': ('gl', 'glcore', 'vulkan', 'd3d11'),
      'settings': {'video_windows_enable': 'true'},
      'files': {CORE_FILE: SCREEN_A_FILE % 3}, 'until': SCREEN_A_BUILT_RE}),
    # VMU's own screen_once on Both: its passes run once a frame, and
    # both windows draw what they drew
    ('screens-shader-image-both', 'image',
     [(680, 480, GREEN)] + image_centres(SCREENS_IMAGE_BESIDE, (GREEN,) * 4),
     {'preset': True, 'window': (GREEN,) * 4, 'window_wait': True,
      'drivers': ('glcore', 'vulkan', 'd3d11'),
      'settings': {'video_windows_enable': 'true'},
      'files': {CORE_FILE: 'video_screen3_shader = "{screen_once}"\n'
                           'video_screen3_display = "both"\n'},
      'until': SCREEN_ONCE_BUILT_RE}),
    # The same with screen_size, VMU's window larger than its place in
    # the main window: each draws at its own OutputSize
    ('screens-shader-image-both-size', 'image',
     [(680, 480, GREEN)] + image_centres(SCREENS_IMAGE_BESIDE, (GREEN,) * 4),
     {'preset': True, 'window': (GREEN,) * 4, 'window_wait': True,
      'drivers': ('glcore', 'vulkan', 'd3d11'),
      'settings': {'video_windows_enable': 'true'},
      'files': {CORE_FILE: 'video_screen3_shader = "{screen_size}"\n'
                           'video_screen3_display = "both"\n'},
      'until': SCREEN_SIZE_BUILT_RE}),
    # The same with the sizes in the UBO
    ('screens-shader-image-both-size-ubo', 'image',
     [(680, 480, GREEN)] + image_centres(SCREENS_IMAGE_BESIDE, (GREEN,) * 4),
     {'preset': True, 'window': (GREEN,) * 4, 'window_wait': True,
      'drivers': ('glcore', 'vulkan', 'd3d11'),
      'settings': {'video_windows_enable': 'true'},
      'files': {CORE_FILE: 'video_screen3_shader = "{screen_size_ubo}"\n'
                           'video_screen3_display = "both"\n'},
      'until': SCREEN_SIZE_UBO_BUILT_RE}),
]
# On SCREEN_OWN_FILTER_DRIVERS: screen_b sets no filter, so SHARP's
# Bottom samples it nearest beside Top's main preset, Bilinear Filtering
# on, and with the user's Smooth bilinear; then screen_b on both
# screens, Top Sharp and Bottom Smooth, shot once the second load has
# begun, or on SCREEN_OWN_CLONE_DRIVERS once the one load is built: no
# line marks a second chain of a built file.
SCREEN_OWN_FILTER_CASES = [
    ('screens-shader-own-filter', 'sharp_view',
     [SCREEN_BOTTOM_MARKER + (GREEN,)],
     {'preset': True, 'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{screen_b}"\n'},
      'hard': [SCREEN_BOTTOM_CHECKER_B], 'until': SCREEN_B_BUILT_RE}),
    # Its last pass drawn at the game's size, then into Bottom in
    # Bottom's filter
    ('screens-shader-own-filter-scaled', 'sharp_view',
     [SCREEN_BOTTOM_MARKER + (GREEN,)],
     {'preset': True, 'drivers': ('d3d10', 'd3d11', 'd3d12'),
      'opts': SCREEN_CHECKER,
      'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{screen_b_scaled}"\n'},
      'hard': [SCREEN_BOTTOM_CHECKER_B], 'until': SCREEN_B_SCALED_BUILT_RE}),
    ('screens-shader-own-filter-smooth', 'sharp_view',
     [SCREEN_BOTTOM_MARKER + (GREEN,)],
     {'preset': True, 'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen2_shader = "{screen_b}"\n'
                           'video_screen2_filter = "smooth"\n'},
      'blended': [SCREEN_BOTTOM_CHECKER_B], 'until': SCREEN_B_BUILT_RE}),
    # The same over a hardware core's frame with Bilinear Filtering off:
    # screen_b's pass, rewritten to read the frame where it lies, still
    # samples it in Bottom's Filter
    ('screens-shader-own-filter-smooth-hw', 'sharp_view',
     [SCREEN_BOTTOM_MARKER + (GREEN,)],
     {'preset': True, 'drivers': ('d3d11',), 'hw': 'd3d11',
      'opts': SCREEN_CHECKER, 'settings': {'video_smooth': 'false'},
      'files': {CORE_FILE: 'video_screen2_shader = "{screen_b}"\n'
                           'video_screen2_filter = "smooth"\n'},
      'blended': [SCREEN_BOTTOM_CHECKER_B], 'until': SCREEN_B_BUILT_RE}),
    ('screens-shader-own-filters', 'shown',
     [SCREEN_TOP_MARKER + (GREEN,), SCREEN_BOTTOM_MARKER + (GREEN,)],
     {'preset': True, 'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_b}"\n'
                           'video_screen1_filter = "sharp"\n'
                           'video_screen2_shader = "{screen_b}"\n'
                           'video_screen2_filter = "smooth"\n'},
      'hard': [SCREEN_TOP_CHECKER_B], 'blended': [SCREEN_BOTTOM_CHECKER_B],
      'until': SCREEN_B_LOADS_RE, 'until_cloned': SCREEN_B_BUILT_RE}),
    # Top Sharp on screen_b_linear, Bottom Smooth on screen_b_nearest:
    # a pass's own filter wins over its screen's
    ('screens-shader-own-filter-wins', 'shown',
     [SCREEN_TOP_MARKER + (GREEN,), SCREEN_BOTTOM_MARKER + (GREEN,)],
     {'preset': True, 'opts': SCREEN_CHECKER, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_b_linear}"\n'
                           'video_screen1_filter = "sharp"\n'
                           'video_screen2_shader = "{screen_b_nearest}"\n'
                           'video_screen2_filter = "smooth"\n'},
      'blended': [SCREEN_TOP_CHECKER_B], 'hard': [SCREEN_BOTTOM_CHECKER_B],
      'until': SCREEN_B_SET_BUILT_RE}),
    # Both on screen_b, Bottom Sharp, Top SHARP every other 45 frames and
    # Bottom hidden every other 10 for 6 s, then Video Shaders toggled 9
    # times in a burst: chains replaced and retired and loads let go
    # throughout, none failed. At the end, off, each drawn without its
    # file in its Filter.
    ('screens-shader-own-churn', 'hide_churn', SCREENS_BOTH,
     {'preset': True, 'settings': SCREEN_SMOOTH,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_b}"\n'
                           'video_screen2_shader = "{screen_b}"\n'
                           'video_screen2_filter = "sharp"\n'},
      'until': SCREEN_GAP_SETTLED_RE, 'toggle': 9, 'burst': True,
      'blended': [SCREEN_TOP_EDGE], 'hard': [SCREEN_BOTTOM_EDGE],
      'logged': 0}),
    # Bottom Sharp in its own window beside Top's Smooth: the window asks
    # for the second chain, and is shot once it draws it
    ('screens-shader-own-window-filters', 'shown', SCREENS_TOP_ALONE,
     {'preset': True,
      'drivers': ('vulkan', 'gl', 'glcore', 'd3d11', 'd3d12'),
      'settings': SCREEN_WINDOWS,
      'files': {CORE_FILE: 'video_screen1_shader = "{screen_b}"\n'
                           'video_screen2_shader = "{screen_b}"\n'
                           'video_screen2_filter = "sharp"\n'},
      'window': {'points': [(800, 480, GREEN), (100, 480, BLACK)],
                 'wait': True},
      'until': SCREEN_B_LOADS_RE, 'until_cloned': SCREEN_B_BUILT_RE}),
]
SCREEN_PRESET_FAILED_RE = re.compile(
    r'\[Video\] Screen \d+ shader preset could not be loaded: ')
# A screen's own window, as video_window_title() names it.
SCREEN_WINDOW_RE = re.compile(r'^\s*(0x[0-9a-f]+) "RetroArch - [^"]*":',
                              re.M)
# The contexts the window cases need where the driver's default makes no
# screen windows: GLX's.
WINDOW_CONTEXTS = {'gl': 'egl_x', 'glcore': 'egl_x'}


# The last few files read_png() decoded on this thread, by path, with
# the stat that says they are the same file: a pointer case reads each
# screenshot to wait on it and again to check it.
PNG_CACHE = threading.local()


def read_png(path, raw=False):
    """8-bit RGB or RGBA, or 16-bit PQ RGB as read_png_file() reads it;
    non-interlaced: what rpng writes."""
    st    = os.stat(path)
    key   = (st.st_mtime_ns, st.st_size, st.st_ino, raw)
    cache = PNG_CACHE.__dict__.setdefault('files', {})
    hit   = cache.get(path)
    if hit and hit[0] == key:
        return hit[1]
    png = read_png_file(path, raw)
    if len(cache) >= 8:
        cache.pop(next(iter(cache)))
    cache[path] = (key, png)
    return png


def read_png_file(path, raw=False):
    """read_png() without the cache. A 16-bit PQ screenshot (HDR10 or
    scRGB) comes back as 8-bit RGB: the SDR colours it was encoded from,
    or with raw the codes' top bytes."""
    with open(path, 'rb') as f:
        data = f.read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('not a PNG')
    pos, idat = 8, b''
    w = h = ct = bd = cicp = None
    while pos < len(data):
        ln, = struct.unpack('>I', data[pos:pos + 4])
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b'IHDR':
            w, h, bd, ct = struct.unpack('>IIBB', body[:10])
        elif typ == b'IDAT':
            idat += body
        elif typ == b'cICP':
            cicp = body[:2]
        elif typ == b'IEND':
            break
    if (bd, ct) not in ((8, 2), (8, 6), (16, 2)):
        raise ValueError('unsupported PNG: depth %s type %s' % (bd, ct))
    # cICP primaries 9 (Rec.2020) or 1 (scRGB's Rec.709), transfer PQ
    if bd == 16 and (not cicp or cicp[0] not in (1, 9) or cicp[1] != 16):
        raise ValueError('16-bit PNG without PQ in its cICP')
    bpp = (3 if ct == 2 else 4) * bd // 8
    data = zlib.decompress(idat)
    stride = w * bpp
    rows, prev, i = [], bytearray(stride), 0
    # Up rows add the row above a byte at a time, with no carry between
    # bytes: done on the whole row as one integer, low 7 bits and top bit
    # apart, instead of byte by byte.
    low = int.from_bytes(b'\x7f' * stride, 'little')
    top = int.from_bytes(b'\x80' * stride, 'little')
    for _ in range(h):
        f = data[i]
        line = bytearray(data[i + 1:i + 1 + stride])
        i += 1 + stride
        if f == 2:
            p = int.from_bytes(line, 'little')
            q = int.from_bytes(prev, 'little')
            line = bytearray((((p & low) + (q & low)) ^ ((p ^ q) & top))
                             .to_bytes(stride, 'little'))
        for x in range(stride if f not in (0, 2) else 0):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + ((a + b) >> 1)) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[x] = (line[x] + pr) & 255
        rows.append(line)
        prev = line
    if bd == 16:
        memo = {}
        rows = [pq_row(line, cicp[0] == 9, raw, memo) for line in rows]
        bpp = 3
    return w, h, bpp, rows


def png_depth(path):
    """A PNG's bit depth, from its IHDR."""
    with open(path, 'rb') as f:
        return f.read(25)[24]


def pq16_to_srgb8(code16, bt2020):
    """The SDR colour hdr.frag encoded as a 16-bit PQ pixel (r, g, b):
    PQ to nits, paper white to 1.0, Rec.2020 primaries to Rec.709 when
    bt2020, gamma 2.4."""
    white = float(HDR10_SETTINGS['video_hdr_paper_white_nits'])
    lin = []
    for c in code16:
        e = (c / 65535) ** (1 / M2)
        nits = 10000 * (max(e - C1, 0) / (C2 - C3 * e)) ** (1 / M1)
        lin.append(nits / white)
    if bt2020:
        lin = [sum(m * v for m, v in zip(row, lin)) for row in BT2020_TO_709]
    return tuple(round(255 * min(max(v, 0.0), 1.0) ** (1 / 2.4))
                 for v in lin)


def srgb8_to_pq10(rgb, white=None):
    """The 10-bit codes HDR10 encodes an SDR colour (r, g, b) as, at paper
    white nits (Video > HDR's by default): pq16_to_srgb8() backwards."""
    if white is None:
        white = float(HDR10_SETTINGS['video_hdr_paper_white_nits'])
    lin = [(c / 255) ** 2.4 for c in rgb]
    lin = [sum(m * v for m, v in zip(row, lin)) for row in BT709_TO_2020]
    codes = []
    for v in lin:
        y = (max(v, 0.0) * white / 10000) ** M1
        codes.append(round(1023 * ((C1 + C2 * y) / (1 + C3 * y)) ** M2))
    return tuple(codes)


def pq_row(line, bt2020, raw, memo):
    """A row of 16-bit PQ RGB as read_png_file() returns it; memo holds
    the pixels decoded so far."""
    if raw:
        return line[0::2]
    out = bytearray(len(line) // 2)
    for i in range(0, len(line), 6):
        px = bytes(line[i:i + 6])
        rgb = memo.get(px)
        if rgb is None:
            rgb = memo[px] = bytes(pq16_to_srgb8(struct.unpack('>3H', px),
                                                 bt2020))
        out[i // 2:i // 2 + 3] = rgb
    return out


# The picture alone, read raw: Same as Game, through a preset that
# writes HDR10 itself, it keeps its colours there, as Top does.
HDR_IMAGE_RAW = image_points(SCREENS_IMAGE_BESIDE, IMAGE_QUADRANTS,
                             (None,) * 4)
HDR_YELLOW_PQ = tuple(c >> 2 for c in srgb8_to_pq10(YELLOW))
# The screens modes in the main window under HDR10 output, entries as
# HDR_CASES'. A translucent inset or picture blends on SDR values in
# FP16, before the HDR game pass.
HDR_CASES += [
    ('hdr-screens-over-half', 'ds', dict(SCREENS_AIM_SETTINGS),
     SCREENS_INSET_HALF,
     {'opts': {'video_views_test_screens': 'over_half'}}),
    ('hdr-screens-over-blank-half', 'ds', dict(SCREENS_AIM_SETTINGS),
     SCREENS_INSET_BLANK_HALF,
     {'opts': {'video_views_test_screens': 'over_blank_half'}}),
    ('hdr-screens-over-blank-half-preset', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_shader_enable='true'),
     SCREENS_INSET_BLANK_HALF,
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'opts': {'video_views_test_screens': 'over_blank_half'}}),
    ('hdr-screens-over-blank-half-interlaced', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_stereo_mode='5'),
     screens_over_points('5', (0, 128, 0)),
     {'opts': {'video_views_test_screens': 'over_blank_half'}}),
    # Opaque, the picture goes straight into the swapchain with Top.
    ('hdr-screens-image', 'ds', dict(SCREENS_AIM_SETTINGS),
     screens_image_beside(IMAGE_QUADRANTS),
     {'opts': {'video_views_test_screens': 'image'}, 'game': False,
      'log': [STOCK_DIRECT]}),
    ('hdr-screens-image-over-half', 'ds', dict(SCREENS_AIM_SETTINGS),
     screens_image_inset(IMAGE_HALF),
     {'opts': {'video_views_test_screens': 'image_over_half'}}),
    # Under a preset that writes HDR10 the picture goes through it, in
    # one picture and through the interlaced canvas, and a translucent
    # inset is drawn solid.
    ('hdr-emit-preset-image', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_shader_enable='true'),
     HDR_IMAGE_RAW,
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'raw': True,
      'opts': {'video_views_test_screens': 'image'}, 'game': False}),
    ('hdr-emit-preset-image-interlaced', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_shader_enable='true',
          video_stereo_mode='5'),
     HDR_IMAGE_RAW,
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'raw': True,
      'opts': {'video_views_test_screens': 'image'}, 'game': False}),
    ('hdr-emit-preset-over-blank-half', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_shader_enable='true'),
     SCREENS_INSET_BLANK,
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'raw': True,
      'opts': {'video_views_test_screens': 'over_blank_half'},
      'game': False}),
    # A NO_SHADER screen beside it is encoded as the picture is, its
    # inset solid.
    ('hdr-emit-preset-shader-none', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_shader_enable='true'),
     [(400, 480, GREEN), (1200, 480, HDR_YELLOW_PQ)],
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'raw': True,
      'opts': {'video_views_test_screens': 'noshader'}, 'game': False}),
    # Bottom's own screen_a likewise, not through its chain, which draws
    # SDR
    ('hdr-emit-preset-shader-own', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_shader_enable='true'),
     [(400, 480, GREEN), (1200, 480, HDR_YELLOW_PQ)],
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'raw': True,
      'opts': {'video_views_test_screens': 'shown'},
      'files': {CORE_FILE: 'video_screen2_shader = "%s"\n'
                % os.path.join(HERE, 'screen_a.slangp')}, 'game': False}),
    ('hdr-emit-preset-shader-inset', 'ds',
     dict(SCREENS_AIM_SETTINGS, video_shader_enable='true'),
     SCREENS_INSET_AROUND + [(x, y, HDR_YELLOW_PQ)
                             for x, y in SCREENS_INSET_IN],
     {'preset': os.path.join(HERE, 'hdr10_pass.slangp'), 'raw': True,
      'opts': {'video_views_test_screens': 'noshader_inset'},
      'game': False}),
    # Bottom UPRIGHT in a turned core is left out, and the picture OVER
    # it is not drawn.
    ('hdr-screens-upright-over', 'ds', dict(SCREENS_AIM_SETTINGS),
     SCREENS_TOP_TURNED,
     {'opts': {'video_views_test_screens': 'upright_over'},
      'left_out': [0x2], 'game': None}),
]
# The screens modes with screen windows under HDR10 output, entries as
# HDR_CASES'. Top alone in the main window; the picture in a window of
# its own, or OVER the bottom screen's corner in the bottom screen's, as
# SCREENS_IMAGE_INSET over Top's. A point tagged 'sdr' is an sRGB code.
SCREENS_WINDOWS = {'video_windows_enable': 'true', 'video_stereo_mode': '0'}
VMU_WINDOW = b'RetroArch - VMU'
# The picture alone in its window, 30 pixels to a core pixel.
WINDOW_IMAGE = (80, 0, 1440, 960)
# At half opacity over YELLOW.
IMAGE_HALF_YELLOW = ((255, 128, 0), (128, 128, 128), (255, 255, 128),
                     (255, 128, 128))
BLANK_HALF_YELLOW = ((128, 128, 0),) * 4


def window_image(tag):
    return [p + tag for p in image_points(WINDOW_IMAGE, IMAGE_QUADRANTS,
                                          (BLACK, None, BLACK, None))]


def window_inset(colours, tag):
    return [p + tag for p in [(800, 480, YELLOW)] + image_points(
        SCREENS_IMAGE_INSET, colours, (YELLOW, YELLOW, BLACK, None))]


HDR_CASES += [
    # A NO_SHADER Bottom in its SDR window beside an SDR preset's Top:
    # straight from the frame into the window's swapchain, with its pass's
    # pipelines.
    ('hdr-screens-shader-window', 'ds',
     dict(SCREENS_WINDOWS, video_shader_enable='true'), [(800, 480, GREEN)],
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'opts': {'video_views_test_screens': 'noshader'}, 'env': SDR_WINDOWS,
      'log': [SECOND_OUTPUT_SDR, WINDOW_DIRECT], 'absent': [WINDOW_NOT_DRAWN],
      'window': [(800, 480, YELLOW, 'sdr')], 'window_title': BOTTOM_WINDOW}),
    # In an SDR window, straight and through an SDR preset's chain.
    ('hdr-window-image', 'ds', SCREENS_WINDOWS, [(800, 480, GREEN)],
     {'opts': {'video_views_test_screens': 'image'}, 'env': SDR_WINDOWS,
      'log': [STOCK_DIRECT, SECOND_OUTPUT_SDR], 'absent': [WINDOW_NOT_DRAWN],
      'game': False, 'window': window_image(('sdr',)),
      'window_title': VMU_WINDOW}),
    ('hdr-preset-window-image', 'ds',
     dict(SCREENS_WINDOWS, video_shader_enable='true'), [(800, 480, GREEN)],
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'opts': {'video_views_test_screens': 'image'}, 'env': SDR_WINDOWS,
      'log': [SECOND_OUTPUT_SDR], 'absent': [WINDOW_NOT_DRAWN],
      'window': window_image(('sdr',)), 'window_title': VMU_WINDOW}),
    ('hdr-window-over-bottom-half', 'ds', SCREENS_WINDOWS,
     [(800, 480, GREEN)],
     {'opts': {'video_views_test_screens': 'image_over_bottom_half'},
      'env': SDR_WINDOWS, 'log': [STOCK_DIRECT, SECOND_OUTPUT_SDR],
      'absent': [WINDOW_NOT_DRAWN], 'game': False,
      'window': window_inset(IMAGE_HALF_YELLOW, ('sdr',)),
      'window_title': BOTTOM_WINDOW}),
    ('hdr-window-over-bottom-blank-half', 'ds', SCREENS_WINDOWS,
     [(800, 480, GREEN)],
     {'opts': {'video_views_test_screens': 'image_over_bottom_blank_half'},
      'env': SDR_WINDOWS, 'log': [STOCK_DIRECT, SECOND_OUTPUT_SDR],
      'absent': [WINDOW_NOT_DRAWN], 'game': False,
      'window': window_inset(BLANK_HALF_YELLOW, ('sdr',)),
      'window_title': BOTTOM_WINDOW}),
    # In the main window's HDR pair a translucent inset blends in the
    # window's FP16 image before the encode.
    ('hdr-window-hdr-over-bottom-half', 'ds', SCREENS_WINDOWS,
     [(800, 480, GREEN)],
     {'opts': {'video_views_test_screens': 'image_over_bottom_half'},
      'log': [STOCK_DIRECT, SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN], 'game': False,
      'window': window_inset(IMAGE_HALF_YELLOW, ()),
      'window_title': BOTTOM_WINDOW}),
    ('hdr-window-hdr-over-bottom-blank-half', 'ds', SCREENS_WINDOWS,
     [(800, 480, GREEN)],
     {'opts': {'video_views_test_screens': 'image_over_bottom_blank_half'},
      'log': [STOCK_DIRECT, SECOND_OUTPUT_HDR10],
      'absent': [WINDOW_NOT_DRAWN], 'game': False,
      'window': window_inset(BLANK_HALF_YELLOW, ()),
      'window_title': BOTTOM_WINDOW}),
    ('hdr-window-hdr-over-bottom-blank-half-preset', 'ds',
     dict(SCREENS_WINDOWS, video_shader_enable='true'), [(800, 480, GREEN)],
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'opts': {'video_views_test_screens': 'image_over_bottom_blank_half'},
      'log': [SECOND_OUTPUT_HDR10], 'absent': [WINDOW_NOT_DRAWN],
      'window': window_inset(BLANK_HALF_YELLOW, ()),
      'window_title': BOTTOM_WINDOW}),
    # Bottom UPRIGHT in a turned core is left out: no window is made for
    # it and the picture OVER it, as without HDR.
    ('hdr-window-upright-over', 'ds', SCREENS_WINDOWS, SCREENS_TOP_TURNED,
     {'opts': {'video_views_test_screens': 'upright_over'},
      'env': SDR_WINDOWS, 'left_out': [0x2],
      'absent': [SECOND_OUTPUT_SDR, SECOND_OUTPUT_HDR10], 'game': None}),
    # SDR stack routed to an SDR or HDR10 secondary window beside an HDR10
    # main window with an SDR preset.
    ('hdr-window-stack-sdr', 'ds',
     dict(SCREENS_WINDOWS, video_shader_enable='true'), STACK_WINDOW_MAIN,
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'opts': {'video_views_test_screens': 'stack_window'},
      'env': SDR_WINDOWS, 'log': [SECOND_OUTPUT_SDR],
      'absent': [WINDOW_NOT_DRAWN],
      'window': [p + ('sdr',) for p in STACK_WINDOW_POINTS],
      'window_title': BOTTOM_WINDOW}),
    ('hdr-window-stack-hdr', 'ds',
     dict(SCREENS_WINDOWS, video_shader_enable='true'), STACK_WINDOW_MAIN,
     {'preset': os.path.join(HERE, 'pass.slangp'),
      'opts': {'video_views_test_screens': 'stack_window'},
      'log': [SECOND_OUTPUT_HDR10], 'absent': [WINDOW_NOT_DRAWN],
      'window': STACK_WINDOW_POINTS, 'window_title': BOTTOM_WINDOW}),
]


def send(cmd, port):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.sendto(cmd.encode(), ('127.0.0.1', port))
    s.close()


def menu_listing(reply):
    """A MENU reply's title and entries, {label: (index, value)}."""
    title, rows = None, {}
    for line in reply.splitlines():
        if title is None and line.startswith('MENU '):
            title = line[5:]
        cols = line.split('\t')
        if len(cols) == 3 and cols[0].isdigit():
            rows[cols[1]] = (int(cols[0]), cols[2])
    return title, rows


def menu_named(name, text):
    """Whether a menu title or entry is name: a display's has its size
    after it."""
    return text == name or (text or '').startswith(name + ' (')


def menu_press(port, d, path, label, action):
    """Opens the menu, goes down to the list titled path[-1] through the
    lists path names, presses action (left or right) on its entry label
    and gives that entry's value after it; with action None, gives the
    value of its entry menu_named() label and presses nothing. The MENU
    commands and their replies go to d/menu.log."""
    def ask(line):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            s.settimeout(10)
            s.sendto((line + '\n').encode(), ('127.0.0.1', port))
            reply = s.recv(65536).decode('utf-8', errors='replace')
        finally:
            s.close()
        with open(os.path.join(d, 'menu.log'), 'a') as f:
            f.write('> %s\n%s\n' % (line, reply))
        return reply

    def listing():
        reply = ask('MENU show from 0')
        title, rows = menu_listing(reply)
        more = re.search(r'^MORE (\d+)$', reply, re.M)
        while more:
            reply = ask('MENU show from ' + more.group(1))
            rows.update(menu_listing(reply)[1])
            more = re.search(r'^MORE (\d+)$', reply, re.M)
        return title, rows

    ask('MENU open')
    for _ in range(3 * len(path) + 3):
        title, rows = listing()
        named = [row for row in rows if menu_named(label, row)]
        if menu_named(path[-1], title) and action is None and named:
            return rows[named[0]][1]
        if menu_named(path[-1], title) and label in rows:
            ask('MENU %s %d' % (action, rows[label][0]))
            return listing()[1].get(label, (0, None))[1]
        at = [i + 1 for i, name in enumerate(path) if menu_named(name, title)]
        down = [row for row in rows
                if at and at[-1] < len(path) and menu_named(path[at[-1]], row)
                or not at and menu_named(path[0], row)]
        if down:
            ask('MENU a %d' % rows[down[0]][0])
        else:
            ask('MENU b')
    raise RuntimeError('no "%s" under %s' % (label, ' > '.join(path)))


def menu_value(port, d, path, label):
    """The value the entry label (a display's has its size after it)
    shows in the list titled path[-1], as menu_press() reaches it."""
    return menu_press(port, d, path, label, None)


def log_sizes(d):
    """How far run.log and retroarch.log have got."""
    return [os.path.getsize(os.path.join(d, name))
            if os.path.exists(os.path.join(d, name)) else 0
            for name in ('run.log', 'retroarch.log')]


def log_since(d, sizes):
    """What run.log and retroarch.log have had since sizes, one after
    the other."""
    text = ''
    for name, size in zip(('run.log', 'retroarch.log'), sizes):
        path = os.path.join(d, name)
        if os.path.exists(path):
            with open(path, errors='replace') as f:
                f.seek(size)
                text += f.read()
    return text


def flip_errors(port, d, flips):
    """Each of flips, ((path, label), action, value, counts), pressed in
    the menu in turn: the entry must then show value, and the logs must
    gain each line of counts that many times before the next."""
    errors = []
    for (path, label), action, value, counts in flips:
        sizes = log_sizes(d)
        try:
            got = menu_press(port, d, path, label, action)
        except (OSError, RuntimeError) as e:
            return errors + ['%s %s: %s (see menu.log)' % (label, action, e)]
        if got != value:
            return errors + ['%s %s gave %s, not %s (see menu.log)'
                             % (label, action, got, value)]
        time.sleep(max(SETTLE, 2.0))
        text = log_since(d, sizes)
        for line in sorted(counts):
            if text.count(line) != counts[line]:
                errors.append('%s %s: "%s" logged %d times, not %d'
                              % (label, value, line, text.count(line),
                                 counts[line]))
    return errors


def shown_errors(port, d, shown):
    """Each of shown, (path, label, value): the entry must show value."""
    errors = []
    for path, label, value in shown:
        try:
            got = menu_value(port, d, path, label)
        except (OSError, RuntimeError) as e:
            errors.append('%s: %s (see menu.log)' % (label, e))
            continue
        if got != value:
            errors.append('%s shows %s, not %s (see menu.log)'
                          % (label, got, value))
    return errors


# libXext up to 1.3.7 keeps a record for all connections, made by the first
# to use an extension and freed as the last of them closes, and locks
# neither: held over every extension call and over the close.
X_EXTENSION_LOCK = threading.Lock()
# Ports and displays handed to cases running side by side.
TAKEN_LOCK = threading.Lock()
TAKEN_PORTS = set()
TAKEN_DISPLAYS = set()


def free_port():
    with TAKEN_LOCK:
        while True:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.bind(('127.0.0.1', 0))
            port = s.getsockname()[1]
            s.close()
            if port not in TAKEN_PORTS:
                TAKEN_PORTS.add(port)
                return port


def write_cfg(path, d, driver, settings, port):
    cfg = {
        'video_driver': driver,
        # vk_wayland segfaults on teardown in headless gamescope; stay on X.
        'video_context_driver': 'vk_x' if driver == 'vulkan' else 'x',
        'input_driver': 'x',
        # Keep real controllers and achievements out of the run: the test
        # joypad driver has no pads without a test file ('null' falls
        # back to udev).
        'input_joypad_driver': 'test',
        'input_autodetect_enable': 'false',
        'cheevos_enable': 'false',
        'video_fullscreen': 'true',
        'video_windowed_fullscreen': 'true',
        'video_gpu_screenshot': 'true',
        'video_font_enable': 'false',
        'menu_enable_widgets': 'false',
        'video_stereo_mode': '0',
        'video_stereo_swap_eyes': 'false',
        'video_screen_layout': '0',
        'video_scale_integer': 'false',
        'aspect_ratio_index': '22',
        'audio_enable': 'false',
        'audio_driver': 'null',
        # A core asking for the microphone made ALSA's default capture
        # device block the main thread once.
        'microphone_enable': 'false',
        'microphone_driver': 'null',
        'pause_nonactive': 'false',
        'gamemode_enable': 'false',
        'suspend_screensaver_enable': 'false',
        'confirm_quit': 'false',
        'quit_press_twice': 'false',
        'config_save_on_exit': 'false',
        # a preset given at the start is up for the first frame
        'video_shader_deferred_loading': 'false',
        # A first run offers the missing downloads in a dialog over the
        # menu, which then holds the menu's input.
        'rgui_show_start_screen': 'false',
        'network_cmd_enable': 'true',
        'network_cmd_port': str(port),
        'history_list_enable': 'false',
        'savestate_thumbnail_enable': 'false',
        'global_core_options': 'true',
        'core_options_path': os.path.join(d, 'opts.cfg'),
        'screenshot_directory': os.path.join(d, 'shots'),
        'savefile_directory': d,
        'savestate_directory': d,
        'system_directory': d,
        'cache_directory': d,
        'log_dir': d,
        'log_to_file': 'true',
        'libretro_log_level': '0',
        # Everything else RetroArch can write by default lives under
        # ~/.config/retroarch; keep it all in the case directory instead.
        # config_set_defaults() computes content_favorites_path etc. from
        # playlist_directory before this file is even parsed, so the
        # playlist paths need setting directly, not just their directory.
        'playlist_directory': d,
        'content_favorites_path': os.path.join(d, 'content_favorites.lpl'),
        'content_history_path': os.path.join(d, 'content_history.lpl'),
        'content_image_history_path':
            os.path.join(d, 'content_image_history.lpl'),
        'content_music_history_path':
            os.path.join(d, 'content_music_history.lpl'),
        'content_video_history_path':
            os.path.join(d, 'content_video_history.lpl'),
        'input_remapping_directory': d,
        'rgui_config_directory': d,
        'video_shader_dir': d,
        'cheat_database_path': d,
        'recording_output_directory': d,
        'recording_config_directory': d,
        'runtime_log_directory': d,
        'thumbnails_directory': d,
        'core_assets_directory': d,
        'dynamic_wallpapers_directory': d,
    }
    if WINE:
        cfg = {k: winpath(v) for k, v in cfg.items()}
        cfg.update(video_context_driver='', input_driver='dinput')
    if HDR and driver == 'vulkan':
        cfg.update(HDR10_SETTINGS)
    cfg.update(settings)
    with open(path, 'w') as f:
        for k in sorted(cfg):
            f.write('%s = "%s"\n' % (k, cfg[k]))


def winpath(v):
    """An absolute path as Wine's Z: drive has it; anything else as is."""
    return 'Z:' + v if WINE and v.startswith('/') else v


def expected_status(driver, settings):
    """(presents, stereo) the frontend should report for these settings."""
    return (1, 0 if settings.get('video_stereo_mode', '0') == '0' else 1)


def wait_for_views(p, d, timeout=60, regex=STATUS_RE):
    """Wait for initialization to reach the core before timing the case,
    or for the logs to have regex."""
    deadline = time.monotonic() + timeout
    while p.poll() is None:
        for name in ('run.log', 'retroarch.log'):
            path = os.path.join(d, name)
            if os.path.exists(path):
                with open(path, errors='replace') as f:
                    if regex.search(f.read()):
                        return True
        if time.monotonic() >= deadline:
            return False
        time.sleep(0.1)



def startup_stack(p, d):
    """Keep the native initialization fault site before terminating a case."""
    if WINE or not XVFB or os.name != 'posix' or p.poll() is not None:
        return
    debugger = shutil.which('gdb')
    if not debugger:
        return
    command = [debugger, '-batch', '-ex', 'set pagination off',
               '-ex', 'thread apply all bt', '-p', str(p.pid)]
    if os.environ.get('GITHUB_ACTIONS') == 'true' and os.geteuid() != 0:
        command = ['sudo', '-n'] + command
    with open(os.path.join(d, 'startup-stack.log'), 'w') as log:
        try:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT,
                           timeout=15)
        except (OSError, subprocess.TimeoutExpired) as error:
            log.write(str(error) + '\n')


def statuses(d):
    """Every views status the core logged, in order."""
    found = []
    for name in ('run.log', 'retroarch.log'):
        path = os.path.join(d, name)
        if os.path.exists(path):
            with open(path, errors='replace') as f:
                found += [tuple(int(g) for g in m.groups())
                          for m in STATUS_RE.finditer(f.read())]
    return found


def wait_matched(p, d, regex, count, timeout=20, settle=SETTLE):
    """Until the logs hold count lines regex matches, and the frames
    after the last are drawn; at most timeout seconds. Whether they
    came."""
    deadline = time.monotonic() + timeout
    while p.poll() is None and time.monotonic() < deadline:
        if len(regex.findall(log_text(d))) >= count:
            time.sleep(settle)
            return True
        time.sleep(0.05)
    return False


def send_burst_prefix(p, d, port, driver, commands):
    # SHADER_TOGGLE is edge-triggered. A slow rebuild can queue two
    # presses in one poll. Leave a release gap after each application.
    for index, cmd in enumerate(commands, 1):
        logged = cmd == 'SHADER_TOGGLE' and driver not in FAST_TOGGLE_DRIVERS
        if logged:
            count = len(SHADER_APPLIED_RE.findall(log_text(d))) + 1
        send(cmd, port)
        if logged:
            if not wait_matched(p, d, SHADER_APPLIED_RE, count, settle=BURST_GAP):
                return '%s burst command %d was not applied' % (cmd, index)
        else:
            time.sleep(BURST_GAP)
    return None


def wait_logged(p, d, line, timeout=20):
    """Until the logs hold line, and the frames after it are drawn; at
    most timeout seconds."""
    deadline = time.monotonic() + timeout
    while p.poll() is None and time.monotonic() < deadline:
        if line in log_text(d):
            time.sleep(SETTLE)
            return
        time.sleep(0.05)


def last_status(d):
    """The last views status the core logged, or None."""
    found = statuses(d)
    return found[-1] if found else None


def wait_settled(p, d, want, timeout=20):
    """Until the core reports the views status want, and the frames
    that take up its layout are drawn; at most timeout seconds, after
    which the case's checks report what went wrong."""
    deadline = time.monotonic() + timeout
    while p.poll() is None and time.monotonic() < deadline:
        found = last_status(d)
        if found and found[:2] == want:
            time.sleep(SETTLE)
            return
        time.sleep(0.05)


def png_done(path):
    """Whether the PNG at path is written to its end."""
    try:
        with open(path, 'rb') as f:
            f.seek(-12, os.SEEK_END)
            return f.read(12)[4:8] == b'IEND'
    except OSError:
        return False


# What RetroArch logs when the driver asked for is not in the build: it
# goes on with another, whose results would pass for the one asked for.
MISSING_DRIVER_RE = re.compile(r"Couldn't find any video driver named")


def status_errors(d, driver, settings, screens=None):
    """Check the last views status the core logged, and when screens is
    given the SCREENS bit of every status it logged: one that went on
    and off at load is wrong too."""
    found = last_status(d)
    if direct_drawn(d, MISSING_DRIVER_RE):
        return ['video driver "%s" is not in this build' % driver]
    if found is None:
        return ['no "[video_views] presents=" line in the logs']
    want = expected_status(driver, settings)
    errors = []
    if found[:2] != want:
        errors.append('status presents=%d stereo=%d, want presents=%d '
                      'stereo=%d' % (found[0], found[1], want[0], want[1]))
    seen = [s[3] for s in statuses(d)]
    if screens is not None and any(s != screens for s in seen):
        errors.append('status screens=%s, want screens=%d'
                      % (','.join(str(s) for s in seen), screens))
    return errors


def log_text(d):
    """A case's run.log and retroarch.log, one after the other."""
    text = ''
    for name in ('run.log', 'retroarch.log'):
        path = os.path.join(d, name)
        if os.path.exists(path):
            with open(path, errors='replace') as f:
                text += f.read()
    return text


def hdr_env():
    """The environment that loads the fake HDR10 layer, built the first
    time it is asked for."""
    with HDR_LAYER_LOCK:
        if not HDR_LAYER_ENV:
            spec = importlib.util.spec_from_file_location(
                'vulkan_hdr_ui_pass', HDR_UI_PASS)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            d = tempfile.mkdtemp(prefix='ra-e2e-hdr-')
            HDR_LAYER_DIRS.append(d)
            manifest = mod.build_layer(pathlib.Path(d))
            HDR_LAYER_ENV.update(VK_ADD_LAYER_PATH=str(manifest.parent),
                                 VK_INSTANCE_LAYERS='VK_LAYER_RA_fake_hdr')
        return dict(HDR_LAYER_ENV)


def hdr_passes(name):
    """(game, composite) from HDR_PASSES for a run named name; None for
    a pass it does not check."""
    found = [k for k in HDR_PASSES
             if name == k or name.startswith(k + '-')]
    return HDR_PASSES[max(found, key=len)] if found else (None, None)


# A validation message's ID, of any kind, as its log line carries it.
VALIDATION_ID_RE = re.compile(r'\[ ([A-Za-z][A-Za-z0-9_.-]*) \]')
# An INFO message: the layer's name for it, or the severity the driver
# logs.
VALIDATION_INFO_RE = re.compile(
    r'Validation Information|\[Vulkan\] (INFO|VERBOSE) ')
# The music pipeline declares a vertex attribute its shader does not read.
VALIDATION_SKIPPED = ('WARNING-Shader-OutputNotConsumed',)


def validation_errors(text):
    """Each validation error or warning in text (a line with its ID, not
    an INFO one or one in VALIDATION_SKIPPED), counted by ID."""
    vuids = {}
    for line in text.splitlines():
        m = VALIDATION_ID_RE.search(line)
        if (m and m.group(1) not in VALIDATION_SKIPPED
                and not VALIDATION_INFO_RE.search(line)):
            vuids[m.group(1)] = vuids.get(m.group(1), 0) + 1
    if not vuids:
        return []
    return (['%d validation error(s) or warning(s)' % sum(vuids.values())]
            + ['  %s x%d' % (v, vuids[v]) for v in sorted(vuids)])


def hdr_errors(d, game, composite, surface=None):
    """A run with HDR10 output must have it (on Xvfb the fake layer logs
    its HDR10 swapchain, or its scRGB one when surface is 'scrgb'), log
    no validation error or warning and log each pass's mode once, not
    per frame (no case changes it mid-run). game and composite say
    whether it takes the HDR game pass and composite; None checks
    neither way."""
    text = log_text(d)
    errors = []
    swapchain = 'scRGB' if surface == 'scrgb' else 'HDR10'
    if XVFB and 'fake-hdr: %s swapchain' % swapchain not in text:
        errors.append('no %s swapchain was created (fell back to SDR?)'
                      % swapchain)
    errors += validation_errors(text)
    for line, want, what in ((GAME_PASS, game, 'game pass'),
                             (COMPOSITE_PASS, composite, 'composite')):
        if want is not None and (line in text) != want:
            errors.append('%s HDR %s' % ('no' if want else 'an', what))
        modes = re.findall(re.escape(line) + r' mode (\d+)', text)
        for mode in sorted(set(modes)):
            if modes.count(mode) > 1:
                errors.append('"%s mode %s" logged %d times'
                              % (line, mode, modes.count(mode)))
    return errors


# Headless gamescope still opens the display, session bus and runtime
# dir it inherits; give it none. Short and private: a socket path holds
# 108 bytes, so not under the case directory.
DESKTOP_ENV = ('DISPLAY', 'WAYLAND_DISPLAY', 'WAYLAND_SOCKET',
               'DBUS_SESSION_BUS_ADDRESS', 'XAUTHORITY')


def isolated_env():
    env = {k: v for k, v in os.environ.items() if k not in DESKTOP_ENV}
    env['XDG_RUNTIME_DIR'] = tempfile.mkdtemp(
        prefix='ra-e2e-', dir=os.environ.get('RA_E2E_RUNTIME_BASE', '/tmp'))
    # Unset means autolaunch, not no session bus.
    env['DBUS_SESSION_BUS_ADDRESS'] = 'unix:path=' + os.path.join(
        env['XDG_RUNTIME_DIR'], 'no-session-bus')
    return env


XVFB = WINE or os.environ.get('RA_E2E_XVFB') == '1'
# samples/gfx/xv_standin's library, for the xvideo driver on Xvfb
XV_STANDIN = os.environ.get('RA_E2E_XV_STANDIN')
# Cases run side by side, each on an Xvfb of its own, four at a time:
# most of a case is waiting, so more than the cores still gains. One at
# a time in gamescope, whose screenshot names one display. Under Wine
# each worker has a prefix of its own: cases sharing a wineserver move
# each other's pointer. RA_E2E_JOBS sets how many.
JOBS = int(os.environ.get('RA_E2E_JOBS') or 0) or (4 if XVFB else 1)
WINE_PREFIXES = []
WINE_COPIES = []
WINE_WORKER = threading.local()
ONLY = os.environ.get('RA_E2E_ONLY')


def wanted(name):
    """Whether RA_E2E_ONLY lets case @name run."""
    return not ONLY or re.search(ONLY, name) is not None


def wine_prefixes():
    """Gives each worker a copy of the prepared prefix, or the prefix
    itself when there is one worker. The copies go in WINE_COPIES."""
    base = os.environ.get('WINEPREFIX') or os.path.expanduser('~/.wine')
    if JOBS == 1:
        WINE_PREFIXES.append(base)
        return
    prepared = os.path.isdir(base)
    if prepared:
        subprocess.run(['wineserver', '-w'],
                       env=dict(os.environ, WINEPREFIX=base))
    for _ in range(JOBS):
        p = os.path.join(tempfile.mkdtemp(prefix='ra-e2e-wine-'), 'prefix')
        WINE_COPIES.append(p)
        # With no prefix prepared, Wine makes each worker its own.
        if prepared:
            shutil.copytree(base, p, symlinks=True)
        WINE_PREFIXES.append(p)


def wine_prefix():
    """This worker's prefix."""
    if not hasattr(WINE_WORKER, 'prefix'):
        with TAKEN_LOCK:
            WINE_WORKER.prefix = WINE_PREFIXES.pop()
    return WINE_WORKER.prefix


def free_display():
    """An X display number nothing serves, kept for the caller until
    release_display()."""
    with TAKEN_LOCK:
        for n in range(90, 190):
            if n not in TAKEN_DISPLAYS and \
                    not os.path.exists('/tmp/.X11-unix/X%d' % n) and \
                    not os.path.exists('/tmp/.X%d-lock' % n):
                TAKEN_DISPLAYS.add(n)
                return n
    raise RuntimeError('no free X display')


# Drivers whose fullscreen window a window manager sizes: SDL 1.2's
# (SDL2's sdl12-compat) stays 1x1 without one.
WM_DRIVERS = ('sdl',)


def wm_ready_probe(timeout=10):
    """Require the WM to manage a new client, not just publish its identity."""
    x11 = ctypes.CDLL('libX11.so.6')
    pointer, window_type = ctypes.c_void_p, ctypes.c_ulong
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    x11.XOpenDisplay.restype = pointer
    x11.XDefaultRootWindow.argtypes = [pointer]
    x11.XDefaultRootWindow.restype = window_type
    x11.XCreateSimpleWindow.argtypes = [
        pointer, window_type, ctypes.c_int, ctypes.c_int,
        ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, window_type, window_type]
    x11.XCreateSimpleWindow.restype = window_type
    for name in ('XMapWindow', 'XDestroyWindow'):
        getattr(x11, name).argtypes = [pointer, window_type]
    for name in ('XFlush', 'XCloseDisplay'):
        getattr(x11, name).argtypes = [pointer]
    display = x11.XOpenDisplay(os.environ['DISPLAY'].encode())
    if not display:
        return 1
    window = x11.XCreateSimpleWindow(
        display, x11.XDefaultRootWindow(display), 0, 0, 32, 32, 0, 0, 0)
    try:
        x11.XMapWindow(display, window)
        x11.XFlush(display)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            state = subprocess.run(
                ['xprop', '-id', hex(window), 'WM_STATE'],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                timeout=3, text=True)
            if state.returncode == 0 and 'window state: Normal' in state.stdout:
                return 0
            time.sleep(0.02)
        return 1
    finally:
        x11.XDestroyWindow(display, window)
        x11.XCloseDisplay(display)


def wm_start(env, starts=3):
    """openbox on env's display. One that exits before it is ready is
    started again, until the deadline."""
    deadline = time.monotonic() + 30
    why = 'not ready in time'
    for _ in range(starts):
        log = tempfile.TemporaryFile()
        p = subprocess.Popen(['openbox'], stdout=subprocess.DEVNULL,
                             stderr=log, env=env, start_new_session=True)
        try:
            while p.poll() is None and time.monotonic() < deadline:
                # A probe that is slow to answer on a loaded runner, with
                # the other cases' servers and players beside it, is not
                # an answer: ask again until the deadline.
                try:
                    probe = subprocess.run(
                        ['xprop', '-root', '_NET_SUPPORTING_WM_CHECK'],
                        env=env, stdout=subprocess.PIPE,
                        stderr=subprocess.DEVNULL, timeout=5, text=True)
                except subprocess.TimeoutExpired:
                    continue
                if probe.returncode == 0 and 'window id #' in probe.stdout:
                    ready = subprocess.run(
                        [sys.executable, os.path.abspath(__file__),
                         '--wm-ready'], env=env,
                        timeout=max(0.1, deadline - time.monotonic()))
                    if ready.returncode == 0 and p.poll() is None:
                        log.close()
                        return p
                time.sleep(0.05)
            code = p.poll()
            if code is None:
                raise RuntimeError('openbox did not become ready on ' +
                                   env['DISPLAY'])
            try:
                log.seek(0)
                said = log.read()[-500:].decode(errors='replace').strip()
            except (OSError, AttributeError, TypeError):
                said = ''
            why = 'exited with %s%s' % (code, ': ' + said if said else '')
        except BaseException:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
            raise
        finally:
            log.close()
        if time.monotonic() >= deadline:
            break
    raise RuntimeError('openbox did not become ready on %s: %s' %
                       (env['DISPLAY'], why))


def release_display(display):
    with TAKEN_LOCK:
        TAKEN_DISPLAYS.discard(int(display.lstrip(':')))


def xvfb_listening(n):
    """X11 may expose only the abstract Unix socket, without a pathname."""
    for address in ('\0/tmp/.X11-unix/X%d' % n, '/tmp/.X11-unix/X%d' % n):
        try:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                client.settimeout(0.1)
                client.connect(address)
                return True
        except OSError:
            pass
    return False


def xvfb_start(env, depth=24, width=W):
    """An Xvfb of the window's height, width wide: its process and
    DISPLAY."""
    n = free_display()
    # A client disconnect must not reset the server during startup.
    p = subprocess.Popen(['Xvfb', ':%d' % n, '-screen', '0',
                          '%dx%dx%d' % (width, H, depth), '-nolisten', 'tcp',
                          '-noreset'],
                         stdout=subprocess.DEVNULL,
                         stderr=subprocess.DEVNULL, env=env,
                         start_new_session=True)
    deadline = time.time() + 10
    ready = False
    while p.poll() is None and time.time() < deadline:
        if xvfb_listening(n):
            ready = True
            break
        time.sleep(0.1)
    time.sleep(0.5)
    if p.poll() is not None or not ready:
        if p.poll() is None:
            p.terminate()
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        release_display(':%d' % n)
        raise RuntimeError('Xvfb did not become ready on :%d' % n)
    return p, ':%d' % n


def gamescope_shot(d, env, name='menu.png'):
    """What gamescope shows, menu included, in d/name."""
    out = os.path.join(d, name)
    if XVFB:
        try:
            # PNG24: read_png takes 8-bit RGB, not a palette.
            subprocess.run(['import', '-display', env['DISPLAY'], '-window',
                            'root', 'PNG24:' + out], stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, timeout=20)
        except (OSError, subprocess.TimeoutExpired):
            return None
        return out if os.path.exists(out) else None
    try:
        subprocess.run(['gamescopectl', 'screenshot', out],
                       env=dict(env, GAMESCOPE_WAYLAND_DISPLAY='gamescope-0'),
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                       timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return None
    deadline = time.time() + 5
    while time.time() < deadline and not os.path.exists(out):
        time.sleep(0.5)
    if not os.path.exists(out):
        return None
    time.sleep(1)
    return out


# Xlib's handler for the errors window_errors() can meet (a window gone,
# a point off it), which would otherwise end the runner. Global: Xlib
# keeps the pointer.
X_IGNORE_ERRORS = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p,
                                   ctypes.c_void_p)(lambda dpy, err: 0)


class XImage(ctypes.Structure):
    """Xlib's XImage, up to its channel masks."""
    _fields_ = [('width', ctypes.c_int), ('height', ctypes.c_int),
                ('xoffset', ctypes.c_int), ('format', ctypes.c_int),
                ('data', ctypes.c_void_p), ('byte_order', ctypes.c_int),
                ('bitmap_unit', ctypes.c_int),
                ('bitmap_bit_order', ctypes.c_int),
                ('bitmap_pad', ctypes.c_int), ('depth', ctypes.c_int),
                ('bytes_per_line', ctypes.c_int),
                ('bits_per_pixel', ctypes.c_int),
                ('red_mask', ctypes.c_ulong), ('green_mask', ctypes.c_ulong),
                ('blue_mask', ctypes.c_ulong)]


def x11_lib():
    """libX11, its calls the window checks make typed, with errors
    ignored."""
    x11 = ctypes.CDLL('libX11.so.6')
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    x11.XSetErrorHandler.argtypes = [ctypes.c_void_p]
    x11.XDefaultRootWindow.restype = ctypes.c_ulong
    x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
    x11.XQueryTree.argtypes = [
        ctypes.c_void_p, ctypes.c_ulong, ctypes.POINTER(ctypes.c_ulong),
        ctypes.POINTER(ctypes.c_ulong),
        ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong)),
        ctypes.POINTER(ctypes.c_uint)]
    x11.XFetchName.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                               ctypes.POINTER(ctypes.c_char_p)]
    x11.XGetImage.restype = ctypes.POINTER(XImage)
    x11.XGetImage.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                              ctypes.c_int, ctypes.c_uint, ctypes.c_uint,
                              ctypes.c_ulong, ctypes.c_int]
    x11.XGetPixel.restype = ctypes.c_ulong
    x11.XGetPixel.argtypes = [ctypes.POINTER(XImage), ctypes.c_int,
                              ctypes.c_int]
    x11.XDestroyImage.argtypes = [ctypes.POINTER(XImage)]
    x11.XTranslateCoordinates.argtypes = [
        ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_int,
        ctypes.c_int, ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_int), ctypes.POINTER(ctypes.c_ulong)]
    x11.XInternAtom.restype = ctypes.c_ulong
    x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
                                ctypes.c_int]
    x11.XFree.argtypes = [ctypes.c_void_p]
    x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
    x11.XMoveWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                                ctypes.c_int]
    x11.XResizeWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                  ctypes.c_uint, ctypes.c_uint]
    x11.XRaiseWindow.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    x11.XSendEvent.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                               ctypes.c_long, ctypes.c_void_p]
    x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
    x11.XSetErrorHandler(ctypes.cast(X_IGNORE_ERRORS, ctypes.c_void_p))
    return x11


@contextlib.contextmanager
def held(display, key=None):
    """Holds down key, an X keysym's name, or the left button, on a
    case's own Xvfb."""
    x11 = x11_lib()
    # On the runners it comes with x11-utils
    xtst = ctypes.CDLL('libXtst.so.6')
    x11.XStringToKeysym.restype = ctypes.c_ulong
    x11.XStringToKeysym.argtypes = [ctypes.c_char_p]
    x11.XKeysymToKeycode.restype = ctypes.c_ubyte
    x11.XKeysymToKeycode.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
    fake = xtst.XTestFakeKeyEvent if key else xtst.XTestFakeButtonEvent
    fake.argtypes = [ctypes.c_void_p, ctypes.c_uint, ctypes.c_int,
                     ctypes.c_ulong]
    dpy = x11.XOpenDisplay(display.encode())
    if not dpy:
        raise RuntimeError("can't open %s to press on" % display)
    code = x11.XKeysymToKeycode(
        dpy, x11.XStringToKeysym(key.encode())) if key else 1
    try:
        with X_EXTENSION_LOCK:
            fake(dpy, code, 1, 0)
        x11.XSync(dpy, 0)
        yield
    finally:
        with X_EXTENSION_LOCK:
            fake(dpy, code, 0, 0)
            x11.XSync(dpy, 0)
            x11.XCloseDisplay(dpy)


def screen2_window(x11, dpy, title=SCREEN2_WINDOW):
    """The window named title on dpy (screen 2's by default), None when
    it has none."""
    unused, kids = ctypes.c_ulong(), ctypes.POINTER(ctypes.c_ulong)()
    count, win = ctypes.c_uint(), None
    if x11.XQueryTree(dpy, x11.XDefaultRootWindow(dpy),
                      ctypes.byref(unused), ctypes.byref(unused),
                      ctypes.byref(kids), ctypes.byref(count)):
        for i in range(count.value):
            name = ctypes.c_char_p()
            if x11.XFetchName(dpy, kids[i], ctypes.byref(name)):
                if name.value == title:
                    win = kids[i]
                x11.XFree(name)
        if kids:
            x11.XFree(kids)
    return win


def window_errors(display, points, paper_white=203.0,
                  title=SCREEN2_WINDOW):
    """Points (x, y, colour) on the window named title on the depth-30
    Xvfb display, read as the 10-bit codes its swapchain wrote there:
    each colour is wanted PQ-encoded at paper_white nits, or as sRGB
    codes for a point (x, y, colour, 'sdr')."""
    x11 = x11_lib()
    what = '"%s"' % title.decode()
    dpy = x11.XOpenDisplay(display.encode())
    if not dpy:
        return ["can't open %s for %s" % (display, what)]
    errors = []
    try:
        win = screen2_window(x11, dpy, title)
        if win is None:
            return ['no window named %s' % what]
        for point in points:
            x, y, colour = point[:3]
            # AllPlanes, ZPixmap
            img = x11.XGetImage(dpy, win, x, y, 1, 1,
                                ctypes.c_ulong(-1).value, 2)
            if not img:
                errors.append('%s has no pixel at (%d,%d)' % (what, x, y))
                continue
            px = x11.XGetPixel(img, 0, 0)
            masks = (img.contents.red_mask, img.contents.green_mask,
                     img.contents.blue_mask)
            x11.XDestroyImage(img)
            if not all(masks) or any(m // (m & -m) != 1023 for m in masks):
                return errors + ['%s is not 10-bit' % what]
            got = tuple((px & m) // (m & -m) for m in masks)
            if point[3:] == ('sdr',):
                want = tuple(int(c * 1023 / 255.0 + 0.5) for c in colour)
            else:
                want = srgb8_to_pq10(colour, paper_white)
            if any(abs(g - e) > WINDOW_TOLERANCE for g, e in zip(got, want)):
                errors.append('%s (%d,%d) got codes %s want %s'
                              % (what, x, y, got, want))
    finally:
        x11.XCloseDisplay(dpy)
    return errors


def move_errors(p, d, display, moves):
    """Each of moves, ((x, y), counts): screen 2's window, once it has
    presented and settled, moved to (x, y) on the root window, as a drag
    is with no window manager. The logs must gain each line of counts
    that many times before the next, and the window must stay where the
    last one put it."""
    wait_logged(p, d, WINDOW_PRESENTED)
    if WINDOW_PRESENTED not in log_text(d):
        return ["screen 2's window not moved: '%s' not logged within 20 s"
                % WINDOW_PRESENTED]
    # A move before the window has settled is where it was put, no drag
    time.sleep(max(SETTLE, 2.0))
    x11 = x11_lib()
    dpy = x11.XOpenDisplay(display.encode())
    if not dpy:
        return ["can't open %s for screen 2's window" % display]
    errors = []
    try:
        for (x, y), counts in moves:
            win = screen2_window(x11, dpy)
            if win is None:
                return errors + ['no window named "%s"'
                                 % SCREEN2_WINDOW.decode()]
            sizes = log_sizes(d)
            x11.XMoveWindow(dpy, win, x, y)
            x11.XSync(dpy, 0)
            time.sleep(max(SETTLE, 2.0))
            text = log_since(d, sizes)
            for line in sorted(counts):
                if text.count(line) != counts[line]:
                    errors.append('move to (%d,%d): "%s" logged %d times, '
                                  'not %d' % (x, y, line, text.count(line),
                                              counts[line]))
    finally:
        x11.XCloseDisplay(dpy)
    x = moves[-1][0][0]
    return errors + window_on_errors(display, (x, x + 1))


def window_on_errors(display, span):
    """Screen 2's window must have its left edge in span (x0, x1) of the
    root window: on the monitor there."""
    x11 = x11_lib()
    dpy = x11.XOpenDisplay(display.encode())
    if not dpy:
        return ["can't open %s for screen 2's window" % display]
    try:
        win = screen2_window(x11, dpy)
        if win is None:
            return ['no window named "%s"' % SCREEN2_WINDOW.decode()]
        x, y, child = ctypes.c_int(), ctypes.c_int(), ctypes.c_ulong()
        x11.XTranslateCoordinates(dpy, win, x11.XDefaultRootWindow(dpy), 0,
                                  0, ctypes.byref(x), ctypes.byref(y),
                                  ctypes.byref(child))
        if not span[0] <= x.value < span[1]:
            return ["screen 2's window is at x %d, not on its monitor "
                    "(%d to %d)" % (x.value, span[0], span[1])]
        return []
    finally:
        x11.XCloseDisplay(dpy)


class XRRMonitorInfo(ctypes.Structure):
    """Xrandr's XRRMonitorInfo."""
    _fields_ = [('name', ctypes.c_ulong), ('primary', ctypes.c_int),
                ('automatic', ctypes.c_int), ('noutput', ctypes.c_int),
                ('x', ctypes.c_int), ('y', ctypes.c_int),
                ('width', ctypes.c_int), ('height', ctypes.c_int),
                ('mwidth', ctypes.c_int), ('mheight', ctypes.c_int),
                ('outputs', ctypes.POINTER(ctypes.c_ulong))]


class XRRScreenResources(ctypes.Structure):
    """Xrandr's XRRScreenResources, up to its outputs."""
    _fields_ = [('timestamp', ctypes.c_ulong),
                ('configTimestamp', ctypes.c_ulong),
                ('ncrtc', ctypes.c_int),
                ('crtcs', ctypes.POINTER(ctypes.c_ulong)),
                ('noutput', ctypes.c_int),
                ('outputs', ctypes.POINTER(ctypes.c_ulong))]


def xvfb_monitors(display, monitors):
    """Splits the Xvfb display into RandR monitors (name, x), W x H each,
    the first holding the screen's output, as
    samples/settings/video_screens/native_x11.c does; RetroArch lists
    them through Xinerama, by those names."""
    x11 = x11_lib()
    xrr = ctypes.CDLL('libXrandr.so.2')
    xrr.XRRAllocateMonitor.restype = ctypes.POINTER(XRRMonitorInfo)
    xrr.XRRAllocateMonitor.argtypes = [ctypes.c_void_p, ctypes.c_int]
    xrr.XRRSetMonitor.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                  ctypes.POINTER(XRRMonitorInfo)]
    xrr.XRRFreeMonitors.argtypes = [ctypes.POINTER(XRRMonitorInfo)]
    xrr.XRRGetMonitors.restype = ctypes.POINTER(XRRMonitorInfo)
    xrr.XRRGetMonitors.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                   ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
    xrr.XRRGetScreenResourcesCurrent.restype = \
        ctypes.POINTER(XRRScreenResources)
    xrr.XRRGetScreenResourcesCurrent.argtypes = [ctypes.c_void_p,
                                                 ctypes.c_ulong]
    xrr.XRRFreeScreenResources.argtypes = [
        ctypes.POINTER(XRRScreenResources)]
    dpy = x11.XOpenDisplay(display.encode())
    if not dpy:
        raise RuntimeError("can't open %s to set its monitors" % display)
    try:
        root = x11.XDefaultRootWindow(dpy)
        output = 0
        res = xrr.XRRGetScreenResourcesCurrent(dpy, root)
        if res:
            if res.contents.noutput > 0:
                output = res.contents.outputs[0]
            xrr.XRRFreeScreenResources(res)
        for i, (name, x) in enumerate(monitors):
            held = 1 if i == 0 and output else 0
            mon = xrr.XRRAllocateMonitor(dpy, held)
            mon.contents.name = x11.XInternAtom(dpy, name.encode(), 0)
            mon.contents.x, mon.contents.y = x, 0
            mon.contents.width, mon.contents.height = W, H
            mon.contents.mwidth = W * 254 // 960
            mon.contents.mheight = H * 286 // 1080
            if held:
                mon.contents.outputs[0] = output
            xrr.XRRSetMonitor(dpy, root, mon)
            xrr.XRRFreeMonitors(mon)
        x11.XSync(dpy, 0)
        count = ctypes.c_int()
        mons = xrr.XRRGetMonitors(dpy, root, 1, ctypes.byref(count))
        got = sorted((mons[i].x, mons[i].width) for i in range(count.value))
        if mons:
            xrr.XRRFreeMonitors(mons)
        if got != sorted((x, W) for _, x in monitors):
            raise RuntimeError('%s has monitors %s, not %s'
                               % (display, got, monitors))
    finally:
        x11.XCloseDisplay(dpy)


def screen_window_shots(d, env):
    """Each screen's own window on the case's Xvfb, as import reads it,
    in d/window-N.png, and the window tree in d/xwininfo.txt."""
    try:
        tree = subprocess.run(['xwininfo', '-root', '-tree'], env=env,
                              stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL,
                              universal_newlines=True, timeout=10).stdout
    except (OSError, subprocess.TimeoutExpired):
        tree = ''
    with open(os.path.join(d, 'xwininfo.txt'), 'w') as f:
        f.write(tree)
    for i, wid in enumerate(SCREEN_WINDOW_RE.findall(tree)):
        try:
            subprocess.run(['import', '-display', env['DISPLAY'], '-window',
                            wid, 'PNG24:' + os.path.join(
                                d, 'window-%d.png' % i)],
                           stdout=subprocess.DEVNULL,
                           stderr=subprocess.DEVNULL, timeout=20)
        except (OSError, subprocess.TimeoutExpired):
            pass


# Rounds of screenshots a pointer case takes before it gives up on the
# cursor showing where its check wants it.
POINTER_ROUNDS = 5


def pointer_shot(d, env, name, seq, point, before):
    """A screenshot in d/name, and its rows, once the menu has drawn the
    pointer put at a window point: white pixels within POINTER_REACH of
    it changed since @before, the rows of the screenshot before it (none:
    the first, taken as it comes). A loaded runner can show a frame from
    before the move for seconds; this waits on the screen, not a clock."""
    out = os.path.join(d, name)
    if not move_pointer(d, next(seq), point):
        return None, None
    deadline = time.time() + 60
    while time.time() < deadline:
        try:
            os.remove(out)
        except OSError:
            pass
        if not gamescope_shot(d, env, name):
            return None, None
        try:
            w, h, bpp, rows = read_png(out)
        except (OSError, ValueError):
            return None, None
        if before is None:
            return out, rows
        if w == W and h == H and cursor_near(rows, before, bpp, point):
            return out, rows
    return None, None


def move_pointer(d, n, point):
    """Has the case's pointer helper put the pointer at a window point."""
    tmp = os.path.join(d, 'pointer.tmp')
    with open(tmp, 'w') as f:
        f.write('%d %d %d\n' % ((n,) + tuple(point)))
    os.replace(tmp, os.path.join(d, 'pointer.at'))
    # The helper polls every 20 ms, but a loaded runner can keep it off
    # the CPU for seconds
    deadline = time.time() + 30
    while time.time() < deadline:
        try:
            with open(os.path.join(d, 'pointer.done')) as f:
                if f.read().split() == [str(n)]:
                    return True
        except OSError:
            pass
        time.sleep(0.1)
    return False


def retroarch_pid(gamescope_pid, cfg):
    """The RetroArch gamescope runs with config cfg, or None: the one
    whose arguments start with it, not the shell or gamescope's reaper
    that pass it on. A wrapper script that execs RetroArch counts."""
    parents = {}
    for p in os.listdir('/proc'):
        try:
            with open('/proc/%s/stat' % p) as f:
                parents[int(p)] = int(f.read().rsplit(')', 1)[1].split()[1])
        except (OSError, ValueError, IndexError):
            continue
    ours, found = {gamescope_pid}, True
    while found:
        found = False
        for pid, ppid in parents.items():
            if ppid in ours and pid not in ours:
                ours.add(pid)
                found = True
    for pid in ours:
        try:
            with open('/proc/%d/cmdline' % pid, 'rb') as f:
                argv = f.read().split(b'\0')
        except OSError:
            continue
        if argv[1:3] == [b'--config', cfg.encode()]:
            return pid
    return None


def gpu_mib(pid):
    """GPU memory pid holds, in MiB: drm fdinfo's GTT and VRAM over its
    unique clients. None without a client."""
    d = '/proc/%d/fdinfo' % pid
    seen, kib = set(), 0
    try:
        fds = os.listdir(d)
    except OSError:
        return None
    for fd in fds:
        try:
            with open(os.path.join(d, fd)) as f:
                kv = dict(line.split(':', 1) for line in f if ':' in line)
        except OSError:
            continue
        kv = {k.strip(): v.split() for k, v in kv.items()}
        client = (tuple(kv.get('drm-pdev', ())),
                  tuple(kv.get('drm-client-id', ())))
        if not client[1] or client in seen:
            continue
        seen.add(client)
        for key in ('drm-memory-gtt', 'drm-memory-vram'):
            v = kv.get(key)
            if v:
                unit = v[1] if len(v) > 1 else ''
                kib += int(v[0]) * {'': 1.0 / 1024, 'KiB': 1, 'MiB': 1024,
                                    'GiB': 1 << 20}.get(unit, 1)
    return kib / 1024.0 if seen else None


def case_dir(root, driver, name, hw='off'):
    """The directory a case runs in."""
    if hw != 'off':
        name += '-hw-' + hw
    return os.path.realpath(os.path.join(root, driver + '-' + name))


def take_shot(port, d, dest, p, timeout=10, skip=()):
    """Ask RetroArch for a screenshot and move it out of d/shots/."""
    shots_dir = os.path.join(d, 'shots')
    before = set(skip) | set(x for x in os.listdir(shots_dir)
                             if x.endswith('.png'))
    # RetroArch names screenshots by wall-clock second; wait out the same
    # second so SCREENSHOT never overwrites an existing shot in d/shots/.
    while before and any(time.strftime('%y%m%d-%H%M%S') in x for x in before):
        time.sleep(0.1)
    send('SCREENSHOT', port)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and p.poll() is None:
        pngs = sorted(x for x in os.listdir(shots_dir)
                      if x.endswith('.png') and x not in before)
        if pngs:
            src = os.path.join(shots_dir, pngs[0])
            if png_done(src):
                os.replace(src, dest)
                return dest
        time.sleep(0.05)
    return None


def send_screen_cmd(script_path, ack_path, serial, text, p, timeout=20):
    """Write one acknowledged runtime harness script command and wait."""
    tmp = script_path + '.tmp'
    with open(tmp, 'w') as f:
        f.write('%d %s\n' % (serial, text))
    os.replace(tmp, script_path)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline and p.poll() is None:
        if os.path.exists(ack_path):
            with open(ack_path, errors='replace') as f:
                body = f.read()
            if body.endswith('\n'):
                parts = body.strip().split()
                if parts and parts[0].isdigit() and int(parts[0]) >= serial:
                    return True
        time.sleep(0.02)
    return False


def send_hotkey(p, d, env, port, how, what):
    """Swap Screens or Next Screen Layout, by 'command' what or 'key'
    what held down, until the logs have its notice and the frames after
    it are drawn. Whether they came."""
    count = len(HOTKEY_RE.findall(log_text(d))) + 1
    if how == 'key':
        with held(env['DISPLAY'], what):
            return wait_matched(p, d, HOTKEY_RE, count)
    send(what, port)
    return wait_matched(p, d, HOTKEY_RE, count)


def check_png_points(path, points, raw, tolerance, label=''):
    """Verify (x, y, rgb) probes against one captured screenshot."""
    prefix = (label + ': ') if label else ''
    if not path or not os.path.exists(path):
        return [prefix + 'no screenshot']
    try:
        w, h, bpp, rows = read_png(path, raw)
    except (OSError, ValueError) as e:
        return [prefix + str(e)]
    if (w, h) != (W, H):
        return [prefix + 'screenshot is %dx%d, want %dx%d' % (w, h, W, H)]
    if tolerance is None:
        tolerance = HDR_TOLERANCE if png_depth(path) == 16 and not raw \
            else TOLERANCE
    errors = []
    for x, y, want in points:
        got = tuple(rows[y][x * bpp:x * bpp + 3])
        if any(abs(g - e) > tolerance for g, e in zip(got, want)):
            errors.append(prefix + '(%d,%d) got %s want %s' % (x, y, got, want))
    return errors


def send_wm_delete(x11, dpy, win):
    """Send WM_DELETE_WINDOW to close a secondary window like a user click."""
    class XClientMessageEvent(ctypes.Structure):
        _fields_ = [('type', ctypes.c_int), ('serial', ctypes.c_ulong),
                    ('send_event', ctypes.c_int), ('display', ctypes.c_void_p),
                    ('window', ctypes.c_ulong),
                    ('message_type', ctypes.c_ulong), ('format', ctypes.c_int),
                    ('l', ctypes.c_long * 5)]
    ev = XClientMessageEvent()
    ev.type = 33  # ClientMessage
    ev.window = win
    ev.message_type = x11.XInternAtom(dpy, b'WM_PROTOCOLS', 0)
    ev.format = 32
    ev.l[0] = x11.XInternAtom(dpy, b'WM_DELETE_WINDOW', 0)
    x11.XSendEvent(dpy, win, 0, 0, ctypes.byref(ev))
    x11.XSync(dpy, 0)


def check_window_shot_points(path, want_size, points, tolerance, label='',
                             allow_frame=False):
    """Verify (x, y, rgb) probes against a secondary window capture."""
    prefix = (label + ': ') if label else ''
    if not path or not os.path.exists(path):
        return [prefix + 'no window shot']
    try:
        w, h, bpp, rows = read_png(path)
    except (OSError, ValueError) as e:
        return [prefix + str(e)]
    # A Wine window's non-client frame takes a small border from W x H.
    framed = (WINE and allow_frame and want_size == (W, H)
              and W - 64 <= w <= W and H - 64 <= h <= H)
    if (w, h) != want_size and not framed:
        return [prefix + 'shot is %dx%d, want %dx%d'
                % (w, h, want_size[0], want_size[1])]
    errors = []
    for x, y, want in points:
        px = int(x * w / want_size[0]) if framed else x
        py = int(y * h / want_size[1]) if framed else y
        got = tuple(rows[py][px * bpp:px * bpp + 3])
        if any(abs(g - e) > tolerance for g, e in zip(got, want)):
            errors.append(prefix + '(%d,%d) got %s want %s' % (px, py, got, want))
    return errors


def stack_window_errors(p, d, env, port, spec, tolerance):
    """Check one root window, resize, secondary pointer hits, and reattach."""
    title = spec['title']
    want_title = '"%s"' % title.decode()
    seq = itertools.count()

    def poll_window_shot(want_size, points, dest, label, timeout=20,
                         allow_frame=False, resize_fn=None):
        deadline = time.monotonic() + timeout
        last = [label + ': timed out']
        while time.monotonic() < deadline and p.poll() is None:
            screen_window_shots(d, env)
            tree = open(os.path.join(d, 'xwininfo.txt')).read()
            wins = SCREEN_WINDOW_RE.findall(tree)
            if len(wins) != 1:
                last = ['%s: %d screen windows, want 1 (see %s)'
                        % (label, len(wins), os.path.join(d, 'xwininfo.txt'))]
                time.sleep(0.15)
                continue
            if want_title not in tree:
                last = ['%s: window not titled %s' % (label, want_title)]
                time.sleep(0.15)
                continue
            shot = os.path.join(d, 'window-0.png')
            if dest and os.path.exists(shot):
                shutil.copyfile(shot, dest)
            last = check_window_shot_points(shot, want_size, points, tolerance,
                                            label, allow_frame=allow_frame)
            if not last:
                return []
            if resize_fn and any('shot is ' in e for e in last):
                resize_fn()
            time.sleep(0.15)
        return last

    def check_window_aim(x11, dpy, win, checks, label):
        errs = []
        x11.XRaiseWindow(dpy, win)
        x11.XSync(dpy, 0)
        wx, wy, child = ctypes.c_int(), ctypes.c_int(), ctypes.c_ulong()
        x11.XTranslateCoordinates(dpy, win, x11.XDefaultRootWindow(dpy), 0, 0,
                                  ctypes.byref(wx), ctypes.byref(wy),
                                  ctypes.byref(child))
        for (lx, ly), want in checks:
            before = len(GUN_RE.findall(log_text(d)))
            if not move_pointer(d, next(seq), (wx.value + lx, wy.value + ly)):
                errs.append('%s: pointer helper failed at (%d,%d)'
                            % (label, lx, ly))
                continue
            deadline = time.monotonic() + 10
            matched = False
            last_rep = None
            while time.monotonic() < deadline and p.poll() is None:
                reports = GUN_RE.findall(log_text(d))
                if len(reports) > before:
                    last_rep = reports[-1]
                    _, _, offscreen, _, gx, gy = map(int, last_rep)
                    if want is None:
                        if offscreen:
                            matched = True
                            break
                    elif (not offscreen and abs(gx - want[0]) <= 3
                          and abs(gy - want[1]) <= 3):
                        matched = True
                        break
                time.sleep(0.15)
            if not matched:
                if last_rep is None:
                    errs.append('%s: (%d,%d) produced no gun report'
                                % (label, lx, ly))
                else:
                    _, _, offscreen, _, gx, gy = map(int, last_rep)
                    errs.append('%s: (%d,%d) packed=(%d,%d) off=%d want %s'
                                % (label, lx, ly, gx, gy, offscreen, want))
        return errs

    errors = poll_window_shot((W, H), spec['points'],
                              os.path.join(d, 'window-initial.png'), 'window',
                              allow_frame=True)
    x11 = x11_lib()
    dpy = x11.XOpenDisplay(env['DISPLAY'].encode())
    if not dpy:
        return errors + ["can't open %s" % env['DISPLAY']]
    try:
        win = screen2_window(x11, dpy, title)
        if win is None:
            return errors + ['no window named %s' % want_title]
        if spec.get('aim'):
            # Shrink slightly so the pointer can cross into the window cleanly.
            def resize_aim_win():
                x11.XResizeWindow(dpy, win, 1200, 600)
                x11.XSync(dpy, 0)
            resize_aim_win()
            if WINE or spec.get('aim_points'):
                errors += poll_window_shot(
                    (1200, 600), spec.get('aim_points', ()), None, 'aim-size',
                    timeout=15, resize_fn=resize_aim_win if WINE else None)
            else:
                time.sleep(0.3)
            move_pointer(d, next(seq), (1400, 300))
            time.sleep(0.2)
            errors += check_window_aim(x11, dpy, win, spec['aim'], 'aim')
        if spec.get('resize'):
            rw, rh = spec['resize']
            def resize_win():
                x11.XResizeWindow(dpy, win, rw, rh)
                x11.XSync(dpy, 0)
            resize_win()
            errors += poll_window_shot((rw, rh), spec['resize_points'],
                                       os.path.join(d, 'window-resized.png'),
                                       'resize', timeout=15,
                                       resize_fn=resize_win if WINE else None)
            if spec.get('resize_aim'):
                errors += check_window_aim(x11, dpy, win, spec['resize_aim'],
                                           'resize-aim')
        if spec.get('reattach'):
            send_wm_delete(x11, dpy, win)
            deadline = time.monotonic() + 10
            while (screen2_window(x11, dpy, title) is not None
                   and time.monotonic() < deadline and p.poll() is None):
                time.sleep(0.1)
            if screen2_window(x11, dpy, title) is not None:
                errors.append('reattach: %s stayed open' % want_title)
            else:
                re_err = ['reattach: no screenshot']
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline and p.poll() is None:
                    dest = os.path.join(d, 'reattach.png')
                    if take_shot(port, d, dest, p):
                        re_err = check_png_points(dest, spec['reattach'],
                                                  False, tolerance, 'reattach')
                        if not re_err:
                            break
                    time.sleep(0.2)
                errors += re_err
    finally:
        x11.XCloseDisplay(dpy)
    return errors


def run_case(retroarch, root, driver, case, hw='off', menu=False,
             opts=None, args=(), gpu=None, pointer=(), env_extra=None,
             pointer_check=None, raw=False, passes=None, after=None,
             window=(), surface=None, window_white=203.0, monitors=None,
             flips=(), shown=(), moves=(), until=None, aim=(), aimed=None,
             files=None, screens=None, screenshot=True, window_shots=False,
             window_title=SCREEN2_WINDOW, cmds=(), window_wait=None,
             point_tolerance=None, aim_check=None, pre_shot=None,
             screen_steps=None, bin_override=None, window_hook=None,
             need_pointer=False):
    """gpu, a list, gets RetroArch's GPU memory in MiB sampled while it
    settles. pointer, window points, has the menu open with the pointer
    at each in turn, in d/pointer-N.png; pointer_check(d) gives the
    errors of a round of those, which is taken again, at most
    POINTER_ROUNDS times, until it has none: a frame the menu had not
    drawn the cursor in yet is not the code's failure. env_extra is
    added to RetroArch's environment. With HDR10 output raw reads the
    points as read_png() does, and passes, (game, composite), are what
    hdr_errors() checks; hdr_passes() gives them by default, and surface
    is the main window's for it. The screenshot waits for the log line
    after, when given. window, points on the window_title window, are
    checked by window_errors() at paper white window_white on Xvfb, with
    RetroArch still up, once the window has presented. On Xvfb,
    monitors, (name, x) each, split the screen into those RandR monitors
    before RetroArch starts, and screen 2's window must be on the one
    its video_screen2_display names. moves are made on Xvfb as
    move_errors() has them, after the line after; flips are pressed in
    the menu as flip_errors() has them, and then shown read as
    shown_errors() has them. until, a regex, keeps the case running
    until the logs have it. aim, window points, has the pointer at each
    in turn with the menu closed, until the core logs a light gun line
    after the move; aimed gets each report's index. With aim_check,
    wait for a report for the intended point within the same deadline.
    files, {path under the case directory: text}, are there when it starts.
    screens, given, is the SCREENS bit every status must have. screenshot False takes
    none: the statuses alone are checked. window_shots True takes the
    screens' own windows on Xvfb as screen_window_shots() does, before
    the screenshot, and with window_wait(d) given takes them again until
    it is true, for at most 20 s. cmds, commands, are sent once it has
    settled, a SET_SHADER, and a SHADER_TOGGLE where the driver logs it,
    waited on until SHADER_APPLIED_RE logs, any other given 3 s; a tuple
    of them is sent BURST_GAP apart, its last waited on so. screen_steps,
    (label, regex the logs must have first or None, commands, points or
    None) each, come before them: a command is a line for the test
    binary's script, or send_hotkey()'s last two arguments, and the
    points are checked in a shot taken after the step's."""
    name, mapopt, settings, points = case
    hdr = HDR and driver == 'vulkan'
    d = case_dir(root, driver, name, hw)
    if os.path.commonpath([root, d]) != root or d == root:
        raise RuntimeError('refusing to touch ' + d)
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(os.path.join(d, 'shots'))
    port = free_port()
    cfg = os.path.join(d, 'retroarch.cfg')
    write_cfg(cfg, d, driver, settings, port)
    with open(os.path.join(d, 'opts.cfg'), 'w') as f:
        f.write('video_views_test_map = "%s"\n' % mapopt)
        f.write('video_views_test_hw = "%s"\n' % hw)
        for k in sorted(opts or {}):
            f.write('%s = "%s"\n' % (k, opts[k]))
    for path in sorted(files or {}):
        os.makedirs(os.path.dirname(os.path.join(d, path)), exist_ok=True)
        with open(os.path.join(d, path), 'w', newline='') as f:
            f.write(files[path])

    # gamescope runs under isolated_env() below, so it can't probe the
    # desktop's display, bus or PipeWire. RetroArch, run as its child,
    # still gets whatever DISPLAY gamescope sets for it, so this guard
    # refuses if that ever turns out to be the desktop's, and points
    # RetroArch's Wayland at a socket that does not exist (unset,
    # libwayland falls back to wayland-0).
    helper = ''
    if pointer or aim or need_pointer:
        helper = ' %s %s --pointer %s &' % (
            shlex.quote(sys.executable),
            shlex.quote(os.path.abspath(__file__)), shlex.quote(d))
    guard = ('case "$DISPLAY" in ""|:0) echo "refusing DISPLAY=$DISPLAY" >&2;'
             ' exit 99;; esac;' + helper +
             ' WAYLAND_DISPLAY=video-views-e2e-no-socket; export WAYLAND_DISPLAY;'
             ' exec "$0" "$@"')
    exe = bin_override or retroarch
    cmd = ['gamescope', '--backend', 'headless',
           '-w', str(W), '-h', str(H), '-W', str(W), '-H', str(H),
           '-r', '60'] + \
        (['--hdr-enabled', '--hdr-debug-force-support'] if hdr else []) + \
        ['--', 'sh', '-c', guard,
         exe, '--config', cfg, '-L', CORE, '--verbose'] + list(args)
    env = isolated_env()
    if hdr:
        env.update(hdr_env() if XVFB else {'ENABLE_GAMESCOPE_WSI': '1'})
    script_path = ack_path = None
    if screen_steps:
        script_path = os.path.join(d, 'screens.txt')
        ack_path = os.path.join(d, 'screens.ack')
        open(script_path, 'w').close()
        env['RA_SCREEN_TEST_SCRIPT'] = winpath(script_path) if WINE else script_path
        env['RA_SCREEN_TEST_ACK'] = winpath(ack_path) if WINE else ack_path
    env.update(env_extra or {})
    # Xvfb has no XVideo adaptor: the stand-in's, preloaded
    if driver == 'xvideo' and XV_STANDIN:
        env['LD_PRELOAD'] = XV_STANDIN
    xvfb = wm = None
    if XVFB:
        xvfb, env['DISPLAY'] = xvfb_start(
            env, 30 if hdr else 24,
            max(x for _, x in monitors) + W if monitors else W)
        try:
            if monitors:
                with X_EXTENSION_LOCK:
                    xvfb_monitors(env['DISPLAY'], monitors)
        except Exception:
            xvfb.terminate()
            xvfb.wait(5)
            release_display(env['DISPLAY'])
            shutil.rmtree(env['XDG_RUNTIME_DIR'], ignore_errors=True)
            raise
        if driver in WM_DRIVERS:
            # sdl12-compat otherwise creates a GL renderer on Xvfb.
            env['SDL_RENDER_DRIVER'] = 'software'
            env['SDL_FRAMEBUFFER_ACCELERATION'] = '0'
            try:
                wm = wm_start(env)
            except Exception:
                xvfb.terminate()
                xvfb.wait(5)
                release_display(env['DISPLAY'])
                shutil.rmtree(env['XDG_RUNTIME_DIR'], ignore_errors=True)
                raise
        cmd = cmd[cmd.index('--') + 1:]
    if WINE:
        env['WINEPREFIX'] = wine_prefix()
        env['WINEDEBUG'] = '-all'
        # A D3DCompiler_47.dll next to the binary (vkd3d-utils, say)
        # over Wine's own.
        env['WINEDLLOVERRIDES'] = 'd3dcompiler_47=n,b'
        if bin_override:
            front_dir = winpath(os.path.dirname(retroarch))
            env['WINEPATH'] = front_dir + (
                ';' + env['WINEPATH'] if env.get('WINEPATH') else '')
        cmd = cmd[:cmd.index(exe)] + [
            'wine', exe, '--config', winpath(cfg), '-L',
            winpath(CORE), '--verbose'] + [
                a.replace('=/', '=Z:/') for a in args]
    log = open(os.path.join(d, 'run.log'), 'w')
    p = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT,
                         env=env, start_new_session=True)
    shot, pre_path, step_shots = None, None, []
    window_got, flipped, unlogged = [], [], []
    try:
        if not wait_for_views(p, d):
            startup_stack(p, d)
        if gpu is None:
            wait_settled(p, d, expected_status(driver, settings))
        if after:
            wait_logged(p, d, after)
        if moves and XVFB:
            flipped = move_errors(p, d, env['DISPLAY'], moves)
        if flips:
            flipped += flip_errors(port, d, flips)
        if shown:
            flipped += shown_errors(port, d, shown)
        if until and wait_for_views(p, d, regex=until):
            # The frames after the line take up what it logged.
            time.sleep(SETTLE)
        for i, point in enumerate(aim):
            before = len(GUN_RE.findall(log_text(d)))
            if not move_pointer(d, i, point):
                break
            index = before
            deadline = time.time() + 10
            while True:
                reports = GUN_RE.findall(log_text(d))
                if len(reports) > before:
                    if aim_check is None:
                        break
                    # X may still deliver a wiggle at the previous aim point.
                    index = len(reports) - 1
                    if aim_check(i, reports[index]):
                        break
                if time.time() >= deadline or p.poll() is not None:
                    break
                time.sleep(0.2)
            aimed.append(index)
        settle = time.time() + 5
        while gpu is not None and time.time() < settle:
            time.sleep(0.5)
            pid = retroarch_pid(p.pid, cfg)
            mib = gpu_mib(pid) if pid else None
            if mib is not None:
                gpu.append(mib)
        if pre_shot:
            pre_path = take_shot(port, d, os.path.join(d, 'pre-cmd.png'), p)
        if screen_steps:
            serial = 0
            for label, wait_re, step_cmds, step_pts in screen_steps:
                if wait_re and not wait_for_views(p, d, regex=wait_re):
                    unlogged.append('%s: never logged /%s/'
                                    % (label, wait_re.pattern))
                    break
                ok = True
                for sc in step_cmds:
                    serial += 1
                    if not (send_hotkey(p, d, env, port, *sc)
                            if isinstance(sc, tuple) else
                            send_screen_cmd(script_path, ack_path, serial,
                                            sc, p)):
                        unlogged.append('%s: "%s" not acknowledged' % (label, sc))
                        ok = False
                        break
                if not ok:
                    break
                if step_pts is not None:
                    dest = os.path.join(d, 'step-%s.png' % label)
                    step_shots.append((label, take_shot(port, d, dest, p), step_pts))
        for c in cmds:
            if isinstance(c, tuple):
                error = send_burst_prefix(p, d, port, driver, c[:-1])
                if error:
                    unlogged.append(error)
                    break
                c = c[-1]
            applied = len(SHADER_APPLIED_RE.findall(log_text(d)))
            send(c, port)
            if not (c.startswith('SET_SHADER ')
                    or c == 'SHADER_TOGGLE'
                    and driver not in FAST_TOGGLE_DRIVERS):
                time.sleep(3)
            elif not wait_matched(p, d, SHADER_APPLIED_RE, applied + 1):
                unlogged.append('%s never logged /%s/'
                                % (c, SHADER_APPLIED_RE.pattern))
        if window_shots and XVFB:
            screen_window_shots(d, env)
            deadline = time.monotonic() + 20
            while (window_wait and not window_wait(d) and p.poll() is None
                   and time.monotonic() < deadline):
                screen_window_shots(d, env)
        if pointer:
            send('MENU_TOGGLE', port)
            time.sleep(3)
            # The menu takes the pointer once it has seen it move.
            seq = itertools.count()
            shot, rows = pointer_shot(d, env, 'pointer-park.png', seq,
                                      POINTER_PARK, None)
            for _ in range(POINTER_ROUNDS if pointer_check else 1):
                for i, point in enumerate(pointer):
                    if shot:
                        shot, rows = pointer_shot(
                            d, env, 'pointer-%d.png' % i, seq, point, rows)
                if not shot or not pointer_check or not pointer_check(d):
                    break
            if not shot:
                shot = None
        elif menu:
            send('MENU_TOGGLE', port)
            time.sleep(3)
            shot = gamescope_shot(d, env)
        elif screenshot:
            send('SCREENSHOT', port)
        deadline = time.time() + 10
        while screenshot and time.time() < deadline and not shot:
            time.sleep(0.05)
            pngs = [x for x in os.listdir(os.path.join(d, 'shots'))
                    if x.endswith('.png')]
            if pngs and png_done(os.path.join(d, 'shots', pngs[0])):
                shot = os.path.join(d, 'shots', pngs[0])
        if window and XVFB:
            # Read before its first frame, the window is black
            if hdr:
                wait_logged(p, d, WINDOW_PRESENTED)
            if hdr and WINDOW_PRESENTED not in log_text(d):
                window_got = ["screen 2's window not read: '%s' not logged "
                              "within 20 s" % WINDOW_PRESENTED]
            else:
                window_got = window_errors(env['DISPLAY'], window,
                                           window_white, window_title)
        elif window:
            print('[e2e] %s: window points not checked' % name, flush=True)
        on = [x for n, x in monitors or ()
              if n == settings.get('video_screen2_display')]
        if on and XVFB:
            window_got += window_on_errors(env['DISPLAY'], (on[0], on[0] + W))
        if window_hook and XVFB:
            window_got += window_hook(p, d, env, port)
        send('QUIT', port)
        try:
            p.wait(10)
        except subprocess.TimeoutExpired:
            pass
    finally:
        if pointer or aim or need_pointer:
            open(os.path.join(d, 'pointer.quit'), 'w').close()
        if p.poll() is None:
            os.killpg(p.pid, signal.SIGTERM)
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
        log.close()
        if wm:
            wm.terminate()
            try:
                wm.wait(5)
            except subprocess.TimeoutExpired:
                wm.kill()
        if xvfb:
            xvfb.terminate()
            try:
                xvfb.wait(5)
            except subprocess.TimeoutExpired:
                xvfb.kill()
            release_display(env['DISPLAY'])
        runtime_dir = env['XDG_RUNTIME_DIR']
        if os.path.basename(runtime_dir).startswith('ra-e2e-'):
            shutil.rmtree(runtime_dir, ignore_errors=True)

    errors = status_errors(d, driver, settings, screens) + window_got \
        + flipped + unlogged
    if hdr:
        errors += hdr_errors(d, *(passes or hdr_passes(name)),
                             surface=surface)
    elif driver == 'vulkan':
        errors += validation_errors(log_text(d))
    if pre_shot:
        pre_pts, pre_raw = pre_shot
        errors += check_png_points(pre_path, pre_pts, pre_raw,
                                   point_tolerance, 'pre-switch')
    for label, path, step_pts in step_shots:
        errors += check_png_points(path, step_pts, raw,
                                   point_tolerance, label)
    if screen_steps and len(step_shots) < sum(
            1 for _, _, _, pts in screen_steps if pts is not None):
        errors.append('not all screen_steps completed')
    if not screenshot:
        return errors
    if not shot:
        return errors + ['no screenshot (see %s)'
                         % os.path.join(d, 'run.log')]
    return errors + check_png_points(
        shot, points(d) if callable(points) else points, raw, point_tolerance)


def noise(x, y):
    """The core's noise_colour()."""
    h = (x * 0x9E3779B1 + y * 0x85EBCA77) & 0xffffffff
    h ^= h >> 15
    h = (h * 0x2C1B3C6D) & 0xffffffff
    h ^= h >> 12
    return NOISE_COLOURS[h % 7]


def rgb_row(rows, bpp, y, x, w):
    """w pixels of row y from column x, as RGB bytes."""
    seg = bytearray(rows[y][x * bpp:(x + w) * bpp])
    if bpp == 4:
        del seg[3::4]
    return seg


def white_boxes(rows, bpp):
    """(x, y, width, height) of each white rectangle, from its top-left
    pixel: the views' markers, which no noise colour matches."""
    white = bytes(WHITE)

    def is_white(x, y):
        return x >= 0 and y >= 0 and rows[y][x * bpp:x * bpp + 3] == white

    boxes = []
    for y, row in enumerate(rows):
        i = row.find(white)
        while i >= 0:
            x = i // bpp
            if (i % bpp == 0 and not is_white(x - 1, y)
                    and not is_white(x, y - 1)):
                w = h = 1
                while x + w < W and is_white(x + w, y):
                    w += 1
                while y + h < H and is_white(x, y + h):
                    h += 1
                boxes.append((x, y, w, h))
            i = row.find(white, i + 1)
    return boxes


def view_mismatches(rows, bpp, box, view):
    """Pixels of view, at the scale of the marker box from its corner,
    that are not their source pixel; None when box can't be its
    marker."""
    bx, by, bw, bh = box
    vx, vy, vw, vh = view
    if bw != bh or bw % 8:
        return None
    k = bw // 8
    if bx + vw * k > W or by + vh * k > H:
        return None
    bad = 0
    for sy in range(vh):
        want = b''.join(
            bytes(WHITE if sx < 8 and sy < 8 else noise(vx + sx, vy + sy)) * k
            for sx in range(vw))
        for r in range(k):
            got = rgb_row(rows, bpp, by + sy * k + r, bx, vw * k)
            if got != want:
                bad += sum(got[i:i + 3] != want[i:i + 3]
                           for i in range(0, len(want), 3))
    return bad


def exact_errors(rows, bpp, views):
    """Each view must show every one of its pixels at some integer scale,
    found by its marker, and the screens, one view each, stack in order
    from the top."""
    boxes = white_boxes(rows, bpp)
    errors = []
    tops = []
    for view in views:
        found = [(view_mismatches(rows, bpp, b, view), b) for b in boxes]
        found = [(m, b) for m, b in found if m is not None]
        exact = [b for m, b in found if m == 0]
        if exact:
            tops.append(exact[0][1])
        else:
            errors.append('view %s: %s' % (
                view, 'no marker found' if not found else
                'best match has %d wrong pixels' % min(found)[0]))
    if not errors and tops != sorted(tops):
        errors.append('screens out of order: tops at %s' % tops)
    return errors


def copy_path(d):
    """How glcore's log says it copies views out of the frame."""
    found = None
    for name in ('run.log', 'retroarch.log'):
        path = os.path.join(d, name)
        if os.path.exists(path):
            with open(path, errors='replace') as f:
                for m in COPY_RE.finditer(f.read()):
                    found = m.group(1)
    return found


def direct_drawn(d, regex):
    """Whether the log says the frame or its views were drawn straight
    from the frame's texture, by regex."""
    for name in ('run.log', 'retroarch.log'):
        path = os.path.join(d, name)
        if os.path.exists(path):
            with open(path, errors='replace') as f:
                if regex.search(f.read()):
                    return True
    return False


def run_exact_case(retroarch, root, driver, case, suffix='',
                   env_extra=None, path=None, preset=None, exact=True,
                   in_place=False):
    """The errors, and the screenshot's rows for comparing runs. path is
    how glcore must say it copies views. preset, a preset's path, has the
    views copied; without one a driver in DIRECT_DRIVERS must draw them
    straight from the frame. exact checks each view pixel for pixel.
    in_place: the preset can read views where they lie."""
    name, mapopt, opts, hw = case
    name += suffix
    settings = EXACT_SETTINGS if exact else SMOOTH_SETTINGS
    args = ()
    if preset:
        settings = dict(settings, video_shader_enable='true')
        args = ('--set-shader=' + preset,)
    errors = run_case(retroarch, root, driver,
                      (name, mapopt, settings, []), hw, opts=opts,
                      args=args, env_extra=env_extra)
    d = case_dir(root, driver, name, hw)
    if path and copy_path(d) != path:
        errors.append('views copied by %s, want %s' % (copy_path(d), path))
    if mapopt == 'none':
        regex, drivers, what = WHOLE_RE, WHOLE_DRIVERS, 'frame'
    else:
        regex, drivers, what = DIRECT_RE, DIRECT_DRIVERS, 'views'
    direct = direct_drawn(d, regex)
    if direct != (driver in drivers and not preset):
        errors.append('%s %s straight from the frame' %
                      (what, 'drawn' if direct else 'not drawn'))
    written = bool(preset) and mapopt != 'none' and hw == 'off' \
        and driver in WRITE_SW_VIEWS \
        and not (in_place and driver in SW_IN_PLACE_DRIVERS)
    if driver in WRITE_SW_VIEWS and direct_drawn(d, WRITE_SW_RE) != written:
        errors.append('views %s straight in'
                      % ('not written' if written else 'written'))
    if driver == 'd3d9_hlsl' and hw == 'd3d9' and mapopt != 'none' \
            and direct_drawn(d, D3D9_HW_COPY_RE) != bool(preset):
        errors.append('views %s out of the core\'s texture'
                      % ('copied' if not preset else 'not copied'))
    shots = sorted(x for x in os.listdir(os.path.join(d, 'shots'))
                   if x.endswith('.png'))
    if not shots:
        return errors, None
    w, h, bpp, rows = read_png(os.path.join(d, 'shots', shots[0]))
    if (w, h) != (W, H):
        return errors, None
    rows = [bytes(rgb_row(rows, bpp, y, 0, W)) for y in range(H)]
    if exact:
        errors += exact_errors(rows, 3, EXACT_VIEWS[mapopt])
    return errors, rows


def rows_differ(a, b, tolerance):
    """How many pixels of two screenshots' RGB rows differ by more than
    tolerance in a channel."""
    bad = 0
    for ra, rb in zip(a, b):
        if ra == rb:
            continue
        for i in range(0, len(ra), 3):
            if any(abs(ra[i + c] - rb[i + c]) > tolerance for c in range(3)):
                bad += 1
    return bad


def max_rgb_p99(rows, bpp):
    """The 99th percentile of max(r, g, b) over a screenshot's pixels."""
    counts = collections.Counter()
    for row in rows:
        counts.update(map(max, row[0::bpp], row[1::bpp], row[2::bpp]))
    total, seen = sum(counts.values()), 0
    for v in sorted(counts):
        seen += counts[v]
        if seen * 100 >= total * 99:
            return v
    return 0


def menu_diff(ref, shot):
    """How many pixels of two menu screenshots, as read_png() gives
    them, differ."""
    w, h, bpp, rows_a = ref
    sw, sh, sbpp, rows_b = shot
    if (sw, sh) != (w, h):
        return w * h
    diff = 0
    for y in range(h):
        if rows_b[y] == rows_a[y] and sbpp == bpp:
            continue
        for x in range(w):
            a = rows_a[y][x * bpp:x * bpp + 3]
            b = rows_b[y][x * sbpp:x * sbpp + 3]
            if any(abs(p - q) > TOLERANCE for p, q in zip(a, b)):
                diff += 1
    return diff


def run_menu_case(retroarch, root, driver, case, brightness=False):
    """The case with the menu open in each of its stereo modes; each
    mode's screen must match the first's, or with brightness be as
    bright, read in raw codes."""
    name, mapopt, settings, modes = case
    errors, images = [], []
    for mode in modes:
        c = ('%s-%s' % (name, mode), mapopt,
             dict(settings, video_stereo_mode=mode), [])
        errors += run_case(retroarch, root, driver, c, menu=True)
        path = os.path.join(root, '%s-%s-%s' % (driver, name, mode),
                            'menu.png')
        try:
            images.append(read_png(path, brightness)
                          if os.path.exists(path) else None)
        except ValueError:
            images.append(None)
    if errors or None in images:
        return errors or ['no menu screenshot']
    if brightness:
        ref = max_rgb_p99(images[0][3], images[0][2])
        for mode, (_, _, bpp, rows) in zip(modes[1:], images[1:]):
            p99 = max_rgb_p99(rows, bpp)
            if abs(p99 - ref) > MENU_BRIGHTNESS_MAX:
                errors.append('stereo mode %s: menu brightness %d, mode '
                              '%s has %d' % (mode, p99, modes[0], ref))
        return errors
    for mode, image in zip(modes[1:], images[1:]):
        diff = menu_diff(images[0], image)
        if diff > MENU_DIFF_MAX:
            errors.append('stereo mode %s: %d pixels differ from mode %s'
                          % (mode, diff, modes[0]))
    return errors


def run_hdr_case(retroarch, root, driver, case):
    """An HDR_CASES case."""
    name, mapopt, settings, points, extra = case
    if name == 'hdr-screens-upright-over':
        points = upright_over_points
    if 'monitors' in extra and not XVFB:
        print('[e2e] %s: its monitors need Xvfb; not run' % name, flush=True)
        return []
    if 'flips' in extra and not XVFB:
        print('[e2e] %s: its log counts need the fake layer; not run'
              % name, flush=True)
        return []
    if 'shown' in extra and not XVFB:
        print('[e2e] %s: its values need the fake layer; not run'
              % name, flush=True)
        return []
    if 'moves' in extra and not XVFB:
        print('[e2e] %s: its moves need Xvfb; not run' % name, flush=True)
        return []
    menu = extra.get('menu', False)
    args = ('--set-shader=' + extra['preset'],) if 'preset' in extra else ()
    knobs = any(k.startswith('FAKE_HDR_') for k in extra.get('env', {}))
    lines = [line for line in extra.get('log', ())
             if XVFB or not (knobs or line.startswith('fake-hdr:'))]
    absent = [line for line in extra.get('absent', ())
              if XVFB or not knobs or line == WINDOW_NOT_DRAWN]
    if (len(lines) < len(extra.get('log', ()))
            or len(absent) < len(extra.get('absent', ()))):
        print('[e2e] %s: log lines that need the fake layer not checked'
              % name, flush=True)
    errors = run_case(retroarch, root, driver,
                      (name, mapopt, settings, points), menu=menu,
                      opts=extra.get('opts'), args=args,
                      env_extra=extra.get('env'),
                      raw=extra.get('raw', False),
                      passes=(extra.get('game', True),
                              extra.get('composite', menu)),
                      after=extra.get('after') if XVFB or not knobs
                      else None,
                      window=extra.get('window', ()),
                      surface=extra.get('surface'),
                      window_white=extra.get('window_white', 203.0),
                      monitors=extra.get('monitors'),
                      flips=extra.get('flips', ()),
                      shown=extra.get('shown', ()),
                      moves=extra.get('moves', ()),
                      window_title=extra.get('window_title', SCREEN2_WINDOW),
                      files=extra.get('files'))
    d = case_dir(root, driver, name)
    upright_usable = (name in ('hdr-screens-upright-over', 'hdr-window-upright-over')
                      and blend_caps(d) == [ALL_BLENDS])
    if name == 'hdr-window-upright-over' and upright_usable:
        lines = list(lines) + [SECOND_OUTPUT_SDR]
        absent = [line for line in absent if line != SECOND_OUTPUT_SDR]
    text, at = log_text(d), 0
    for line in lines:
        at = text.find(line, at)
        if at < 0:
            errors.append('no "%s" in the log after the lines before it'
                          % line)
            break
        at += len(line)
    errors += ['"%s" in the log' % line for line in absent if line in text]
    if 'chained' in extra and XVFB:
        errors += chain_errors(text, extra['chained'])
    if 'left_out' in extra:
        errors += left_out_errors(d, [0] if upright_usable else extra['left_out'])
    if name.startswith('hdr-window-stack-'):
        status, _ = stack_status_errors(d, [ALL_BLENDS], [(0, 1, 0x3c, 0)],
                                        phases=False)
        errors += status
    return errors


def chain_errors(text, surface):
    """The swapchains made on the fake layer's surface number surface:
    each after the first was given the one before it as oldSwapchain,
    and their formats differ, so a change of format kept the surface."""
    made = [(handle, fmt, old) for handle, n, fmt, old
            in SWAPCHAIN_MADE.findall(text) if int(n) == surface]
    if len(made) < 2:
        return ['%d swapchains made on surface %d' % (len(made), surface)]
    errors = ['swapchain %s on surface %d was given old %s, not %s'
              % (cur[0], surface, cur[2], prev[0])
              for prev, cur in zip(made, made[1:]) if cur[2] != prev[0]]
    if len(set(fmt for _, fmt, _ in made)) < 2:
        errors.append('no change of format on surface %d' % surface)
    return errors


def run_menu_fit_case(retroarch, root, driver, case):
    """RGUI over a picture narrower than the window stays inside it."""
    errors = run_case(retroarch, root, driver, case, menu=True)
    path = os.path.join(root, '%s-%s' % (driver, case[0]), 'menu.png')
    if errors or not os.path.exists(path):
        return errors or ['no menu screenshot']
    w, h, bpp, rows = read_png(path)
    lit = 0
    for x in list(range(MENU_FIT_STRIP)) + list(range(w - MENU_FIT_STRIP, w)):
        for y in range(h):
            if max(rows[y][x * bpp:x * bpp + 3]) > TOLERANCE:
                lit += 1
    if lit:
        errors.append('%d lit pixels in the strips beside the picture' % lit)
    if max(rows[h // 2][w // 2 * bpp:(w // 2 + 40) * bpp]) <= TOLERANCE:
        errors.append('nothing drawn in the middle of the screen')
    return errors


def cursor_pixels(rows, others, bpp):
    """Where one screen has the cursor and the other doesn't: the white
    pixels that differ. The box around the row under the pointer pulses
    between the two as well, in colour."""
    found = []
    for y in range(H):
        if rows[y] == others[y]:
            continue
        for x in range(W):
            a = rows[y][x * bpp:x * bpp + 3]
            if min(a) < 200:
                continue
            b = others[y][x * bpp:x * bpp + 3]
            if any(abs(p - q) > TOLERANCE for p, q in zip(a, b)):
                found.append((x, y))
    return found


def cursor_near(rows, others, bpp, point):
    """Whether cursor_pixels() would find one within POINTER_REACH of
    @point, looking only there."""
    x0 = max(0, point[0] - POINTER_REACH)
    x1 = min(W, point[0] + POINTER_REACH + 1)
    for y in range(max(0, point[1] - POINTER_REACH),
                   min(H, point[1] + POINTER_REACH + 1)):
        a_row, b_row = rows[y], others[y]
        if a_row[x0 * bpp:x1 * bpp] == b_row[x0 * bpp:x1 * bpp]:
            continue
        for x in range(x0, x1):
            a = a_row[x * bpp:x * bpp + 3]
            if min(a) < 200:
                continue
            b = b_row[x * bpp:x * bpp + 3]
            if any(abs(p - q) > TOLERANCE for p, q in zip(a, b)):
                return True
    return False


def box_of(pixels):
    xs, ys = [p[0] for p in pixels], [p[1] for p in pixels]
    return (min(xs), min(ys), max(xs), max(ys))


def pointer_errors(d, areas, points):
    """What is wrong with a pointer case's screenshots in d: each must
    show the cursor at the pointer and at the same place in every other
    eye's area, and nowhere else."""
    images = []
    for i in range(len(points)):
        try:
            images.append(read_png(os.path.join(d, 'pointer-%d.png' % i)))
        except (OSError, ValueError):
            return ['no screenshot with the pointer']
    if any(im[:3] != (W, H, images[0][2]) for im in images):
        return ['a screenshot is not %dx%d' % (W, H)]
    errors = []
    shapes = []
    for i, pt in enumerate(points):
        bpp, rows = images[i][2:]
        home = [a for a in areas
                if a[0] <= pt[0] < a[0] + a[2]
                and a[1] <= pt[1] < a[1] + a[3]][0]
        pixels = cursor_pixels(rows, images[1 - i][3], bpp)
        for area in areas:
            want = (pt[0] - home[0] + area[0], pt[1] - home[1] + area[1])
            near = set(p for p in pixels
                       if max(abs(p[0] - want[0]),
                              abs(p[1] - want[1])) <= POINTER_REACH)
            pixels = [p for p in pixels if p not in near]
            if not near:
                errors.append('pointer (%d,%d): no cursor at (%d,%d)'
                              % (pt + want))
                continue
            box = box_of(near)
            # The pointer is the arrow's tip, or without the assets the
            # middle of a square.
            if not (box[0] - POINTER_TOLERANCE <= want[0]
                    <= box[2] + POINTER_TOLERANCE
                    and box[1] - POINTER_TOLERANCE <= want[1]
                    <= box[3] + POINTER_TOLERANCE):
                errors.append('pointer (%d,%d): cursor in (%d,%d)-(%d,%d), '
                              'want it at (%d,%d)' % (pt + box + want))
            shapes.append((box[0] - want[0], box[1] - want[1],
                           box[2] - want[0], box[3] - want[1]))
        if pixels:
            errors.append('pointer (%d,%d): a cursor in (%d,%d)-(%d,%d)'
                          % (pt + box_of(pixels)))
    # The same cursor about every pointer, in every copy.
    if any(abs(p - q) > 2 for s in shapes for p, q in zip(s, shapes[0])):
        errors.append('cursors differ about the pointer: %s' % shapes)
    return errors


def run_pointer_case(retroarch, root, driver, menu, case):
    """The case's menu with the pointer at each of its points, checked
    by pointer_errors()."""
    name, mapopt, settings, areas, points = case
    c = ('%s-%s' % (name, menu), mapopt,
         dict(POINTER_SETTINGS, **dict(POINTER_MENUS[menu], **settings)), [])
    errors = run_case(retroarch, root, driver, c, pointer=points,
                      pointer_check=lambda d: pointer_errors(d, areas, points))
    if errors:
        return errors
    return pointer_errors(os.path.join(root, '%s-%s' % (driver, c[0])),
                          areas, points)


def run_memory_case(retroarch, root, driver, case):
    """The case with the large maximum and the history preset, and
    RetroArch's peak GPU memory in MiB."""
    name, mapopt, settings, points, limit = case
    gpu = []
    errors = run_case(retroarch, root, driver,
                      (name, mapopt, settings, points), MEMORY_HW[driver],
                      opts={'video_views_test_max': 'large'},
                      args=('--set-shader=' + HISTORY_PRESET,), gpu=gpu)
    peak = max(gpu) if gpu else None
    if peak is None:
        errors.append('no GPU memory reading')
    elif peak > limit:
        errors.append('GPU memory peaked at %d MiB, limit %d'
                      % (peak, limit))
    return errors, peak


def run_screens_rules_case(retroarch, root, driver):
    """The rules cases: which maps the frontend accepts and the screens
    it leaves out of each, the screens it logs for the full map, and
    GET_VIDEO_SCREEN_BUFFER known, lending on IMAGES_DRIVERS only."""
    images = 1 if driver in IMAGES_DRIVERS else 0
    case = ('screens-rules', 'ds', {'video_stereo_mode': '0'}, [])
    errors = run_case(retroarch, root, driver, case,
                      opts={'video_views_test_screens': 'rules'},
                      until=SCREENS_FULL_RE)
    d = case_dir(root, driver, case[0])
    text = log_text(d)
    caps = blend_caps(d)
    if caps != [0] and (driver not in SCREENS_STACK_DRIVERS
                       or caps != [ALL_BLENDS]):
        errors.append('unexpected blend masks: %s' % [hex(v) for v in caps])
    alpha = bool(caps and caps[0] & 0x20)
    logged = {}
    for name, accepted, left_out in SCREENS_CASE_RE.findall(text):
        logged.setdefault(name, []).append(
            (int(accepted), int(left_out, 16)))
    for name, accepted, left_out in SCREENS_RULES:
        if name == 'layer-styles' and alpha:
            left_out = 0x40  # The unknown blend is still always left out.
        elif name.startswith('layer-') and left_out == 0x4 and alpha:
            left_out = 0
        if left_out is None:
            left_out = 0 if images else 0x4
        elif left_out == 'sentinel':
            left_out = SCREENS_SENTINEL
        if name not in logged:
            errors.append('case %s not logged' % name)
        elif any(a != (accepted, left_out) for a in logged[name]):
            errors.append(
                'case %s accepted, left_out=%s, want %d, 0x%x'
                % (name, ['%d, 0x%x' % a for a in logged[name]],
                   accepted, left_out))
    known = set(rule[0] for rule in SCREENS_RULES)
    for name in sorted(set(logged) - known):
        errors.append('case %s not in SCREENS_RULES' % name)
    layers = [(int(n), int(b)) for n, b in SCREENS_LAYER_RE.findall(text)]
    if not any(layers[i:i + 5] == SCREENS_LAYER_STYLES
               for i in range(len(layers))):
        errors.append('layer lines %s, want %s among them'
                      % (layers, SCREENS_LAYER_STYLES))
    answers = set(SCREEN_BUFFER_RE.findall(text))
    if answers != {str(images)}:
        errors.append('screen_buffer=%s, want %d' % (sorted(answers), images))
    lines = SCREEN_LOG_RE.findall(text)[-3:]
    if lines != SCREENS_FULL_LOG:
        errors.append('the last screen lines are %s, want %s'
                      % (lines, SCREENS_FULL_LOG))
    if SCREEN_BUFFER_UNSUPPORTED_RE.search(text):
        errors.append('GET_VIDEO_SCREEN_BUFFER logged as unsupported')
    return errors


def run_screens_aim_case(retroarch, root, driver, case):
    """The light gun aimed at the bottom screen's centre with the menu
    closed: on that screen only when it takes input."""
    name, mode, lands, points, extra = case
    extra = dict(extra)
    aim = extra.pop('aim', SCREENS_AIM)
    aim_expect = extra.pop('aim_expect', None)
    settings = dict(SCREENS_AIM_SETTINGS, **extra.pop('settings', {}))
    aimed = []

    def aim_hit(i, report):
        _, _, offscreen, _, x, y = map(int, report)
        wx, wy = aim_expect[i]
        return not offscreen and abs(x - wx) <= 3 and abs(y - wy) <= 3

    errors = run_case(retroarch, root, driver,
                      (name, 'ds', settings, points),
                      opts={'video_views_test_screens': mode},
                      aim=aim, aimed=aimed,
                      aim_check=aim_hit if aim_expect else None, **extra)
    guns = GUN_RE.findall(log_text(case_dir(root, driver, name)))
    if len(aimed) < len(aim):
        return errors + ['the pointer did not move']
    if len(guns) <= aimed[-1]:
        return errors + ['no light gun line after the aim at the %s '
                         'screen' % (lands or 'bottom')]
    if aim_expect:
        for i, (want_x, want_y) in enumerate(aim_expect):
            if len(guns) <= aimed[i]:
                errors.append('no light gun line for aim %s' % (aim[i],))
                continue
            gun = guns[aimed[i]]
            offscreen, px, py = int(gun[2]), int(gun[4]), int(gun[5])
            if offscreen or abs(px - want_x) > 3 or abs(py - want_y) > 3:
                errors.append('aim %s packed=(%d, %d) offscreen=%d, '
                              'want (%d, %d)'
                              % (aim[i], px, py, offscreen, want_x, want_y))
        return errors
    gun = guns[aimed[-1]]
    offscreen, px, py = int(gun[2]), int(gun[4]), int(gun[5])
    if lands == 'bottom' and not 192 <= py < 384:
        errors.append('the gun at the bottom screen has packed y %d, '
                      'want 192 to 383' % py)
    if lands == 'top' and (offscreen or not 0 <= py < 192):
        errors.append('the gun at the bottom screen is at packed '
                      '(%d, %d) offscreen=%d, want y below 192 on-screen'
                      % (px, py, offscreen))
    # Off-screen, or at the top screen's right edge; not at its centre,
    # where the first aim's line is.
    if lands is None and not (offscreen or px >= 250):
        errors.append('the gun at the bottom screen is at packed '
                      '(%d, %d), want x 250 or more, or off-screen'
                      % (px, py))
    return errors


def run_screens_show_case(retroarch, root, driver, case, screens=None):
    """A screens draw or state case: the window's points, each file the
    case started with left as it was, or as 'files_after' has it, and
    screens as run_case() has it."""
    name, mode, points, extra = case
    extra = dict(extra)
    files_after = extra.pop('files_after', {})
    solid = extra.pop('solid', points)
    if driver not in OPACITY_DRIVERS:
        points = solid
    mapopt = extra.pop('map', 'ds')
    settings = dict(SCREENS_AIM_SETTINGS, **extra.pop('settings', {}))
    opts = dict(extra.pop('opts', {}), video_views_test_screens=mode)
    errors = run_case(retroarch, root, driver,
                      (name, mapopt, settings, points), opts=opts,
                      screens=screens, **extra)
    d = case_dir(root, driver, name, extra.get('hw', 'off'))
    for path in sorted(extra.get('files', {})):
        want = files_after.get(path, extra['files'][path])
        try:
            with open(os.path.join(d, path), newline='') as f:
                found = f.read()
        except OSError:
            found = None
        if found != want:
            errors.append('%s is %r after the run, want %r'
                          % (path, found, want))
    return errors


def run_layout_touch_case(retroarch, root, driver):
    """Both copies of a screen Hybrid shows twice take touch: a press at
    either's centre is at the centre of the screen's view."""
    def touch_errors(p, d, env, port):
        errors = []
        for i, point in enumerate(LAYOUT_TOUCH_POINTS):
            if not move_pointer(d, i, point):
                return errors + ['the pointer did not move']
            text = log_text(d)
            touches = len(TOUCH_RE.findall(text))
            released = len(RELEASED_RE.findall(text))
            sizes = log_sizes(d)
            with held(env['DISPLAY']):
                wait_matched(p, d, TOUCH_RE, touches + 1)
            # No line of this press is left to come once this one is
            wait_matched(p, d, RELEASED_RE, released + 1)
            at = sorted(set((int(x), int(y)) for x, y in
                            TOUCH_RE.findall(log_since(d, sizes))))
            if not at or any(abs(got - want) > 2 for xy in at
                             for got, want in zip(xy, LAYOUT_TOUCH_AT)):
                errors.append('the press at %s is at packed %s, want %s'
                              % (point, at, LAYOUT_TOUCH_AT))
        return errors

    return run_case(retroarch, root, driver, LAYOUT_TOUCH_CASE,
                    need_pointer=True, window_hook=touch_errors)


def run_display_layout_case(retroarch, root, driver, case):
    """The layout for the monitor the window is on. X11 names it only
    after the first frames, which are drawn without it: two shots in a
    row must show want, both asked for once the log has the name, as the
    first can still be of a frame before it."""
    name, want, files, settings = case
    named = '[Video] Main window display: "%s"' % DISPLAY_LAYOUT_MONITOR
    game = os.path.join(case_dir(root, driver, name), GAME)

    def shown(path):
        for layout, points in DISPLAY_LAYOUT_POINTS.items():
            if not check_png_points(path, points, False, None):
                return layout
        return None

    def layout_errors(p, d, env, port):
        known, path, count = False, None, 0
        deadline = time.monotonic() + 60
        while (count < 2 and p.poll() is None
               and time.monotonic() < deadline):
            known = named in log_text(d)
            path = take_shot(port, d, os.path.join(d, 'layout.png'), p)
            count = count + 1 if known and shown(path) == want else 0
        if count == 2:
            return []
        if p.poll() is not None:
            return ['RetroArch exited before two shots showed %s' % want]
        found = shown(path)
        return ['the window shows %s%s, want %s, its monitor %s'
                % (found or 'no known layout',
                   ' in only one shot' if count else '', want,
                   'named' if known else 'never named in the log')] + \
            ([] if found else check_png_points(
                path, DISPLAY_LAYOUT_POINTS[want], False, None))

    return run_screens_show_case(
        retroarch, root, driver,
        (name, 'off', [],
         {'settings': settings, 'files': files, 'screenshot': False,
          'monitors': DISPLAY_LAYOUT_MONITORS, 'window_hook': layout_errors,
          'args': (game,) if GAME in files else ()}), 1)


def run_xv_failed_case(retroarch, root, driver, case):
    """The SCREENS status after an image that failed and a map that went:
    off, and on only while a setting differs from what failed."""
    name, mapopt, settings, longest, entries = case

    def screens_errors(p, d, env, port):
        steps = [(None, None, None, 0)]
        for label, value, change, changed, back in entries:
            steps += [(label, change, changed, 1), (label, back, value, 0)]
        for label, action, value, want in steps:
            if label:
                try:
                    got = menu_press(port, d, GAME_SCREENS, label, action)
                except (OSError, RuntimeError) as e:
                    return ['%s %s: %s (see menu.log)' % (label, action, e)]
                if got != value:
                    return ['%s %s gave %s, not %s (see menu.log)'
                            % (label, action, got, value)]
                send('MENU close', port)
            deadline = time.monotonic() + 10
            found = last_status(d)
            while ((not found or found[3] != want) and p.poll() is None
                   and time.monotonic() < deadline):
                time.sleep(0.05)
                found = last_status(d)
            if not found:
                return ['the core logged no views status']
            if found[3] != want:
                return ['status screens=%d after %s, want screens=%d'
                        % (1 - want, '%s %s' % (label, value) if label
                           else 'the image failed', want)]
        return []

    return run_case(retroarch, root, driver,
                    (name, mapopt, dict(settings, video_stereo_mode='0',
                                        menu_driver='rgui'),
                     [(400, 240, GREEN), (800, 720, YELLOW)]),
                    opts={'video_views_test_map_change': 'none'},
                    env_extra={'XV_STANDIN_MAX': str(longest)},
                    after='[video_views] map changed at frame',
                    window_hook=screens_errors)


def screen_linear_files(driver):
    """SCREENS_PRESETS[driver] sampling linear in every pass, and its
    shader, as run_case()'s files: a preset nearest would change."""
    name = SCREENS_PRESETS[driver]
    with open(os.path.join(HERE, name), newline='') as f:
        text = f.read()
    files = {os.path.join('linear', name):
             re.sub(r'(filter_linear\d+ = )false', r'\1true', text)}
    for shader in re.findall(r'^shader\d+ = (\S+)$', text, re.M):
        with open(os.path.join(HERE, shader), newline='') as f:
            files[os.path.join('linear', shader)] = f.read()
    return files


def run_errors(rows, bpp, runs, blended, tolerance=TOLERANCE):
    """The errors of @runs: with @blended each must have a pixel of
    neither colour, without it none may and each colour must be there,
    so an undrawn screen's black is not taken for one."""
    errors = []
    for x0, x1, y, a, b in runs:
        pixels = [tuple(rows[y][x * bpp:x * bpp + 3]) for x in range(x0, x1)]
        has = [[all(abs(g - e) <= tolerance for g, e in zip(p, c))
                for c in (a, b)] for p in pixels]
        odd = [x0 + i for i, h in enumerate(has) if not any(h)]
        if blended and not odd:
            errors.append('(%d-%d,%d) has only %s and %s, want a blend'
                          % (x0, x1 - 1, y, a, b))
        elif not blended and odd:
            errors.append('(%d,%d) got %s, want %s or %s'
                          % (odd[0], y, pixels[odd[0] - x0], a, b))
        elif not blended:
            errors += ['(%d-%d,%d) has no %s' % (x0, x1 - 1, y, c)
                       for i, c in enumerate((a, b))
                       if not any(h[i] for h in has)]
    return errors


def rect_errors(rows, bpp, rects, tolerance=TOLERANCE):
    """The errors of @rects, (x, y, w, h, colour) each: the run of the
    colour through the rectangle's centre, across and down, must end at
    its edges, give or take a pixel."""
    errors = []
    for x, y, w, h, colour in rects:
        def has(px, py, colour=colour):
            p = rows[py][px * bpp:px * bpp + 3]
            return all(abs(g - e) <= tolerance for g, e in zip(p, colour))
        cx, cy = x + w // 2, y + h // 2
        if not has(cx, cy):
            errors.append('(%d,%d) got %s, want %s'
                          % (cx, cy, tuple(rows[cy][cx * bpp:cx * bpp + 3]),
                             colour))
            continue
        x0, x1, y0, y1 = cx, cx, cy, cy
        while x0 > 0 and has(x0 - 1, cy):
            x0 -= 1
        while x1 < W - 1 and has(x1 + 1, cy):
            x1 += 1
        while y0 > 0 and has(cx, y0 - 1):
            y0 -= 1
        while y1 < H - 1 and has(cx, y1 + 1):
            y1 += 1
        got = (x0, y0, x1 + 1 - x0, y1 + 1 - y0)
        if any(abs(g - e) > 1 for g, e in zip(got, (x, y, w, h))):
            errors.append('%s at (%d,%d %dx%d), want (%d,%d %dx%d)'
                          % ((colour,) + got + (x, y, w, h)))
    return errors


def run_screen_shader_case(retroarch, root, driver, case):
    """A SCREEN_NONE_CASES, SCREEN_FILTER_CASES or SCREEN_INTEGER_CASES
    entry: as run_screens_show_case() has it, with its preset, toggle,
    runs and rectangles."""
    name, mode, points, extra = case
    extra = dict(extra)
    preset = extra.pop('preset', False)
    hard = extra.pop('hard', ())
    blended = extra.pop('blended', ())
    rects = extra.pop('rects', ())
    window = extra.pop('window', None)
    direct = extra.pop('direct', None)
    unlogged = extra.pop('unlogged', None)
    most = extra.pop('most', None)
    until = extra.get('until')
    extra.pop('drivers', None)
    d = case_dir(root, driver, name, extra.get('hw', 'off'))
    settings = dict(extra.get('settings', {}))
    if preset:
        path = os.path.join(HERE, SCREENS_PRESETS[driver])
        if preset not in (True, 'linear'):
            path = (os.path.join(HERE, SCREEN_HISTORY_PRESETS[driver])
                    if driver in SCREEN_HISTORY_PRESETS
                    and preset == HISTORY_PRESET else preset)
        elif preset == 'linear':
            files = screen_linear_files(driver)
            extra['files'] = dict(extra.get('files', {}), **files)
            path = os.path.join(d, 'linear', SCREENS_PRESETS[driver])
        settings.setdefault('video_shader_enable', 'true')
        extra['args'] = ('--set-shader=' + path,)
    extra['settings'] = settings
    toggles = ('SHADER_TOGGLE',) * extra.pop('toggle', 0)
    extra['cmds'] = ((toggles,) if toggles and extra.pop('burst', False)
                     else toggles)
    extra['window_shots'] = window is not None
    if window is not None and window.get('wait'):
        extra['window_wait'] = lambda d: not window_run_errors(d, window)
    errors = run_screens_show_case(retroarch, root, driver,
                                   (name, mode, points, extra))
    if direct is WINDOW_DIRECT_RE and driver not in WINDOW_DIRECT_DRIVERS:
        direct = None
    if direct and not direct_drawn(d, direct):
        errors.append('never logged /%s/' % direct.pattern)
    if unlogged and direct_drawn(d, unlogged):
        errors.append('logged /%s/' % unlogged.pattern)
    if most and not 0 < len(most[0].findall(log_text(d))) <= most[1]:
        errors.append('%d lines /%s/, want 1 to %d'
                      % (len(most[0].findall(log_text(d))), most[0].pattern,
                         most[1]))
    if until and not direct_drawn(d, until):
        errors.append('never logged /%s/' % until.pattern)
    if name in SCREEN_MIXED_CASES and driver in WRITE_SW_VIEWS \
            and direct_drawn(d, WRITE_SW_RE):
        errors.append('views written straight in beside views drawn '
                      'straight from the frame')
    if name in SCREEN_OWN_WINDOW_CASES \
            and driver in SCREEN_OWN_WINDOW_DRIVERS:
        for text in log_text(d).split('[Video] Set video size to:'):
            written = WRITE_SW_RE.search(text)
            built = SCREEN_A_BUILT_RE.search(text)
            if written and (not built or written.start() < built.start()):
                errors.append('views written straight in before the '
                              'window\'s own chain was built')
                break
    if window is not None and HDR and driver == 'vulkan':
        print('[e2e] %s: window runs not checked under HDR10' % name,
              flush=True)
    elif window is not None:
        errors += window_run_errors(d, window)
    shots = sorted(x for x in os.listdir(os.path.join(d, 'shots'))
                   if x.endswith('.png'))
    if shots:
        shot = os.path.join(d, 'shots', shots[0])
        w, h, bpp, rows = read_png(shot)
        # A PQ screenshot decoded back to SDR, as run_case() reads it
        tolerance = HDR_TOLERANCE if png_depth(shot) == 16 else TOLERANCE
        if (w, h) == (W, H):
            errors += run_errors(rows, bpp, hard, False, tolerance)
            errors += run_errors(rows, bpp, blended, True, tolerance)
            errors += rect_errors(rows, bpp, rects, tolerance)
    return errors


def screen_own_paths(driver):
    """The paths SCREEN_OWN cases name: {main}, the driver's
    SCREENS_PRESETS preset, {screen_a} and {screen_b} in its language,
    {screen_a_slang} and {missing}, a file of that language that is not
    there, {screen_lut}, {screen_feedback}, which reads its own feedback,
    {screen_sensor}, which reads the accelerometer,
    {screen_once}, green where it ran a frame before, else red,
    {screen_size}, green where it draws at its OutputSize,
    {screen_size_ubo}, screen_size with the sizes in its UBO,
    {screen_subframe}, which reads its sub-frames, {screen_history}, which keeps history, {screen_history_unspec}, gl's
    screen_history with no filter set, {screen_aspect}, which shows
    OriginalAspect, {screen_alias}, whose passes
    share an alias, {screen_dup}, whose passes declare a parameter two
    ways, {hdr10_pass}, a slang file that writes HDR10, and
    the slang files {screen_long}, 33 passes of screen_a, {screen_long_a}
    and {screen_long_b}, 17 each, sampled two ways, and {screen_b_scaled},
    screen_b drawn at the game's size, {screen_b_edge}, gl's screen_b
    clamped to its edge, and {screen_b_linear} and {screen_b_nearest},
    screen_b with its pass's filter set."""
    ext = os.path.splitext(SCREENS_PRESETS[driver])[1]
    return {'main': os.path.join(HERE, SCREENS_PRESETS[driver]),
            'screen_a': os.path.join(HERE, 'screen_a' + ext),
            'screen_b': os.path.join(HERE, 'screen_b' + ext),
            'screen_b_edge': os.path.join(HERE, 'screen_b_edge.glslp'),
            'screen_b_linear': os.path.join(HERE, 'screen_b_linear' + ext),
            'screen_b_nearest': os.path.join(HERE, 'screen_b_nearest' + ext),
            'screen_a_slang': os.path.join(HERE, 'screen_a.slangp'),
            'screen_lut': os.path.join(HERE, 'screen_lut' + ext),
            'screen_feedback': os.path.join(HERE, 'screen_feedback' + ext),
            'screen_sensor': os.path.join(HERE, 'screen_sensor.slangp'),
            'screen_once': os.path.join(HERE, 'screen_once.slangp'),
            'screen_size': os.path.join(HERE, 'screen_size.slangp'),
            'screen_size_ubo': os.path.join(HERE, 'screen_size_ubo.slangp'),
            'screen_subframe': os.path.join(HERE, 'screen_subframe.slangp'),
            'screen_history': os.path.join(HERE, 'screen_history' + ext),
            'screen_history_unspec': os.path.join(
                HERE, 'screen_history_unspec.glslp'),
            'screen_aspect': os.path.join(HERE, 'screen_aspect' + ext),
            'screen_alias': os.path.join(HERE, 'screen_alias' + ext),
            'screen_dup': os.path.join(HERE, 'screen_dup.slangp'),
            'hdr10_pass': os.path.join(HERE, 'hdr10_pass.slangp'),
            'screen_long': os.path.join(HERE, 'screen_long.slangp'),
            'screen_long_a': os.path.join(HERE, 'screen_long_a.slangp'),
            'screen_long_b': os.path.join(HERE, 'screen_long_b.slangp'),
            'screen_b_scaled': os.path.join(HERE, 'screen_b_scaled.slangp'),
            'missing': os.path.join(HERE, 'missing' + ext)}


def run_screen_own_case(retroarch, root, driver, case, image=False):
    """A SCREEN_OWN case, its paths screen_own_paths()' for the driver,
    as run_screen_shader_case() has it, or with image as
    run_screens_image_case() does, and the lines 'logged' asks for."""
    name, mode, points, extra = case
    extra = dict(extra)
    logged = extra.pop('logged', None)
    loads = extra.pop('loads', None)
    loads_cloned = extra.pop('loads_cloned', loads)
    cloned = extra.pop('until_cloned', None)
    if driver in SCREEN_OWN_CLONE_DRIVERS:
        loads = loads_cloned
    if cloned and driver in SCREEN_OWN_CLONE_DRIVERS:
        extra['until'] = cloned
    paths = screen_own_paths(driver)
    named = {k: winpath(v) for k, v in paths.items()}
    if extra.get('preset') not in (True, 'linear', None):
        extra['preset'] = extra['preset'].format(**paths)
    extra['files'] = {path: text.format(**named)
                      for path, text in extra.get('files', {}).items()}
    if 'files_after' in extra:
        extra['files_after'] = {path: text.format(**named) for path, text
                                in extra['files_after'].items()}
    if 'cmds' in extra:
        extra['cmds'] = tuple(c.format(**named) for c in extra['cmds'])
    if 'args' in extra:
        extra['args'] = tuple(a.format(**paths) for a in extra['args'])
    run = run_screens_image_case if image else run_screen_shader_case
    errors = run(retroarch, root, driver, (name, mode, points, extra))
    d = case_dir(root, driver, name, extra.get('hw', 'off'))
    found = len(SCREEN_PRESET_FAILED_RE.findall(log_text(d)))
    if logged is not None and found != logged:
        errors.append('%d lines /%s/, want %d'
                      % (found, SCREEN_PRESET_FAILED_RE.pattern, logged))
    found = len(SCREEN_A_LOAD_RE.findall(log_text(d)))
    if loads is not None and found != loads:
        errors.append('%d lines /%s/, want %d'
                      % (found, SCREEN_A_LOAD_RE.pattern, loads))
    return errors


def window_runs(runs, w, h):
    """runs laid out for W x H, in a w x h window: the same picture
    scaled to its height and centred."""
    k = float(h) / H
    dx = (w - W * k) / 2.0
    return [(int(dx + x0 * k + 0.5), int(dx + x1 * k + 0.5),
             int(y * k + 0.5), a, b) for x0, x1, y, a, b in runs]


def window_run_errors(d, runs):
    """The errors of the one screen window's shot in d: Bottom alone in
    it, and runs, a SCREEN_NONE_CASES 'window' entry."""
    shots = sorted(x for x in os.listdir(d)
                   if x.startswith('window-') and x.endswith('.png'))
    if len(shots) != 1:
        return ['%d screen windows shot, want 1 (see %s)'
                % (len(shots), os.path.join(d, 'xwininfo.txt'))]
    w, h, bpp, rows = read_png(os.path.join(d, shots[0]))
    errors = ['(%d,%d) got %s want %s' % (x, y, got, want)
              for x, y, want in runs.get('points', SCREEN_WINDOW_POINTS)
              for got in [tuple(rows[y][x * bpp:x * bpp + 3])]
              if any(abs(g - e) > TOLERANCE for g, e in zip(got, want))]
    # Laid out for W x H, which a Wine window's frame takes from
    if WINE:
        errors += run_errors(rows, bpp, window_runs(runs.get('hard', ()), w, h),
                             False)
        errors += run_errors(rows, bpp,
                             window_runs(runs.get('blended', ()), w, h), True)
    elif (w, h) != (W, H):
        errors.append('shot %dx%d, want %dx%d' % (w, h, W, H))
    else:
        errors += run_errors(rows, bpp, runs.get('hard', ()), False)
        errors += run_errors(rows, bpp, runs.get('blended', ()), True)
    title = runs.get('title')
    if title:
        with open(os.path.join(d, 'xwininfo.txt')) as f:
            if '"%s"' % title not in f.read():
                errors.append('not titled "%s"' % title)
    return ['window ' + e for e in errors]


def left_out_errors(d, want):
    """The screens_left_out values the core logged against want."""
    found = [int(v, 16) for v in LEFT_OUT_RE.findall(log_text(d))]
    if found == want:
        return []
    return ['left_out logged %s, want %s'
            % tuple('[%s]' % ', '.join('0x%x' % v for v in values)
                   for values in (found, want))]


def blend_caps(d):
    """Distinct consecutive style masks reported by GET, in run order."""
    found = []
    for v in BLEND_RE.findall(log_text(d)):
        mask = int(v, 16)
        if not found or mask != found[-1]:
            found.append(mask)
    return found


def upright_over_points(d):
    if blend_caps(d) != [ALL_BLENDS]:
        return SCREENS_TOP_TURNED
    # 192x256 rotated game at left, 256x192 upright screen at right.
    # The upright screen's 3:2 picture is at its bottom right.
    return [(350, 480, GREEN), (1050, 480, YELLOW),
            (1405, 694, RED), (1535, 694, BLUE),
            (1405, 780, WHITE), (1535, 780, MAGENTA)]


def stack_status_errors(d, caps, want, phases=True):
    errors = []
    got_caps = blend_caps(d)
    if got_caps != caps:
        errors.append('blend caps %s, want %s' %
                      ([hex(v) for v in got_caps], [hex(v) for v in caps]))
    got = []
    matches = STACK_RE.findall(log_text(d))
    for _, phase, accepted, sent, left_out, _, _ in matches:
        state = (int(phase) if phases else 0, int(accepted),
                 int(sent, 16), int(left_out, 16))
        if not got or got[-1] != state:
            got.append(state)
    if got != want:
        def summary(states):
            return ['phase=%d accepted=%d sent=0x%x left_out=0x%x' % s
                    for s in states]
        errors.append('stack %s, want %s' % (summary(got), summary(want)))
    return errors, matches


def run_screens_stack_case(retroarch, root, driver, case):
    """Check raw members, accepted maps and composed RGB independently."""
    name, mode, sent, points, extra = case
    extra = dict(extra)
    hw = extra.pop('hw', 'off')
    if isinstance(hw, dict):
        hw = hw[driver]
    extra.pop('drivers', None)
    switch = extra.pop('switch', False)
    mapopt = extra.pop('map', 'ds')
    gun = extra.pop('gun', ())
    if not XVFB or WINE:
        gun = ()
    aimed = []

    def gun_hit(i, report):
        _, _, offscreen, _, x, y = map(int, report)
        want = gun[i][1]
        if want is None:
            return bool(offscreen)
        return not offscreen and abs(x - want[0]) <= 2 and abs(y - want[1]) <= 2

    settings = dict(SCREENS_AIM_SETTINGS, **extra.pop('settings', {}))
    run_ahead = 'run_ahead_enabled' in settings
    if run_ahead and not WINE:
        env_extra = dict(extra.get('env_extra') or {})
        env_extra['TMPDIR'] = case_dir(root, driver, name, hw)
        extra['env_extra'] = env_extra
    opts = {'video_views_test_screens': mode}
    if extra.pop('copy', False):
        opts['video_views_test_image'] = 'copy'
    lent = extra.pop('lent', None)
    art_name = extra.pop('art', 'stack_art')
    preset = extra.pop('preset', None)
    stack_win = extra.pop('stack_window', None)
    if stack_win:
        if driver in WINDOW_CONTEXTS and XVFB:
            settings['video_context_driver'] = WINDOW_CONTEXTS[driver]
        tol = extra.get('point_tolerance', 2)
        extra['window_hook'] = (
            lambda p, d, env, port: stack_window_errors(
                p, d, env, port, stack_win, tol))
        extra['need_pointer'] = bool(
            stack_win.get('aim') or stack_win.get('resize_aim'))
    if preset:
        ext = os.path.splitext(SCREENS_PRESETS[driver])[1]
        if preset == HISTORY_PRESET:
            preset_path = (os.path.join(HERE, SCREEN_HISTORY_PRESETS[driver])
                           if driver in SCREEN_HISTORY_PRESETS
                           else preset)
        else:
            preset_path = os.path.join(HERE, os.path.splitext(preset)[0] + ext)
        settings['video_shader_enable'] = 'true'
        extra['args'] = ('--set-shader=' + preset_path,)
        art = winpath(os.path.join(HERE, art_name + ext))
        extra['files'] = {p: v.format(art=art)
                          for p, v in extra.get('files', {}).items()}
    if switch:
        runtime = os.environ.get('RA_E2E_RUNTIME')
        if not runtime and os.path.basename(retroarch).startswith('video_screens_test'):
            runtime = retroarch
        if not runtime or not os.path.exists(runtime):
            return ['%s requires RA_E2E_RUNTIME (build with '
                    'samples/settings/video_screens/build.py --runtime)' % name]
        fallback = 'gdi' if WINE else 'sdl2'
        extra['bin_override'] = runtime
        extra['screenshot'] = False
        extra['screen_steps'] = [
            ('art', None, ['sync 4'], STACK_SWITCH_ART),
            ('bezel-off', STACK_LATE_RE,
             ['display 3 off', 'sync 6'], STACK_SWITCH_BEZEL_OFF),
            ('all-off', None,
             ['display 2 off', 'sync 6'], STACK_SWITCH_ALL_OFF),
            ('reenabled', None,
             ['display 2 auto', 'display 3 auto', 'sync 6'], STACK_SWITCH_ART),
            ('restarted', None,
             ['restart', 'sync 8'], STACK_SWITCH_ART),
            ('fallback', None,
             ['driver ' + fallback, 'sync 12'], STACK_SWITCH_BEZEL_OFF),
            ('restored', None,
             ['driver ' + driver, 'sync 12'], STACK_SWITCH_ART),
        ]
    extra.setdefault('point_tolerance', 2)
    errors = run_case(retroarch, root, driver, (name, mapopt, settings, points),
                      hw=hw, opts=opts, screens=1, aim=[p for p, _ in gun],
                      aimed=aimed, aim_check=gun_hit, **extra)
    d = case_dir(root, driver, name, hw)
    if switch:
        if run_ahead:
            states = [(0, 1, sent, 0), (0, 1, 0, 0), (0, 1, sent, 0)]
        else:
            states = [(0, 1, sent, 0), (1, 1, sent, 0),
                      (1, 1, 0, 0), (1, 1, sent, 0)]
        got, matches = stack_status_errors(d, [ALL_BLENDS, 0, ALL_BLENDS],
                                           states, phases=not run_ahead)
        errors += got
        if matches:
            if matches[0][0] != '1':
                errors.append('no first-frame stack result')
            if not any(int(row[1]) == 1 for row in matches):
                errors.append('switch never reached NULL-refresh phase 1')
            if any(int(row[3], 16) == sent and int(row[5], 16) != sent
                   for row in matches):
                errors.append('switch did not retain images on sent=0x%x' % sent)
        gels = []
        for g in GEL_RE.findall(log_text(d)):
            if not gels or gels[-1] != g:
                gels.append(g)
        want_gels = [('1', '0'), ('0', '1'), ('1', '0')]
        if gels != want_gels:
            errors.append('gel (sent, baked) %s, want %s' % (gels, want_gels))
        imgs = []
        for s in statuses(d):
            if not imgs or imgs[-1] != s[4]:
                imgs.append(s[4])
        if imgs != [1, 0, 1]:
            errors.append('images status %s, want [1, 0, 1]' % imgs)
        return errors
    repeat = mode in ('stack_repeat', 'stack_window_repeat')
    states = [(0, 1, sent, 0)]
    if repeat:
        states.append((1, 1, sent, 0))
    got, matches = stack_status_errors(d, [ALL_BLENDS], states, phases=repeat)
    errors += got
    if matches:
        if matches[0][0] != '1':
            errors.append('no first-frame stack result')
        if lent is not None and int(matches[-1][-1], 16) != lent:
            errors.append('lent=0x%s, want 0x%x' % (matches[-1][-1], lent))
        if repeat and any(int(row[-2], 16) != sent for row in matches):
            errors.append('repeat did not retain images 0x%x from frame 1' % sent)
    if not statuses(d) or any(s[4] != 1 for s in statuses(d)):
        errors.append('missing images=1 in views status')
    if gun:
        shots = GUN_RE.findall(log_text(d))
        if len(aimed) != len(gun) or len(shots) <= aimed[-1]:
            errors.append('not all aim positions produced light gun reports')
        else:
            for i, ((point, want), index) in enumerate(zip(gun, aimed)):
                if gun_hit(i, shots[index]):
                    continue
                _, _, offscreen, _, x, y = map(int, shots[index])
                if want is None:
                    errors.append('aim %s hit (%d, %d), want off-screen'
                                  % (point, x, y))
                else:
                    errors.append('aim %s packed=(%d, %d) off-screen=%d, '
                                  'want %s on-screen' %
                                  (point, x, y, offscreen, want))
    return errors


def run_screens_layer_case(retroarch, root, driver, case):
    """A show case with SCREENS in every status, every map accepted and
    the core's screens_left_out as 'left_out' has it."""
    name, mode, points, extra = case
    extra = dict(extra)
    left_out = extra.pop('left_out')
    fallback = name == 'screens-layer-fallback'
    sent = name == 'screens-layer-sent'
    if sent:
        points = lambda d: (SCREENS_TOP_GEL if ALL_BLENDS in blend_caps(d)
                            else SCREENS_TOP_ALONE)
    errors = run_screens_show_case(retroarch, root, driver,
                                   (name, mode, points, extra), 1)
    d = case_dir(root, driver, name)
    caps = blend_caps(d)
    if driver in SCREENS_STACK_DRIVERS and caps == [ALL_BLENDS]:
        if sent or name == 'screens-upright-turned':
            left_out = [0]
    elif (sent or fallback) and caps != [0]:
        errors.append('unexpected blend masks: %s' % [hex(v) for v in caps])
    if sent or fallback:
        got = set(GEL_RE.findall(log_text(d)))
        want = {('1', '0')} if sent or caps == [ALL_BLENDS] else {('0', '1')}
        if got != want:
            errors.append('gel (sent, baked) %s, want %s'
                          % (sorted(got), sorted(want)))
    if any(s[2] != 1 for s in statuses(d)):
        errors.append('a status with accepted=0')
    return errors + left_out_errors(d, left_out)


def run_hdr_stack_case(retroarch, root, driver, case):
    name, mode, colour, caps, states, extra = case
    if not XVFB:
        return ['stack HDR needs the Xvfb fake HDR layer']
    extra = dict(extra)
    settings = dict(SCREENS_AIM_SETTINGS, **extra.pop('settings', {}))
    preset = extra.pop('preset', None)
    switch = extra.pop('switch', None)
    if preset:
        settings['video_shader_enable'] = 'true'
        extra['args'] = ('--set-shader=' + os.path.join(HERE, preset),)
    if switch:
        extra['cmds'] = ('SET_SHADER ' + os.path.join(HERE, switch),)
    extra.setdefault('passes', (True, False))
    errors = run_case(retroarch, root, driver,
                      (name, 'ds', settings, [(800, 480, colour)]),
                      opts={'video_views_test_screens': mode}, screens=1,
                      until=STACK_LATE_RE, point_tolerance=2, **extra)
    d = case_dir(root, driver, name)
    status, matches = stack_status_errors(d, caps, states)
    errors += status
    if sum(row[0] == '1' for row in matches) != 1:
        errors.append('expected one uninterrupted core run starting at frame 1')
    if not statuses(d) or any(s[4] != 1 for s in statuses(d)):
        errors.append('missing images=1 in views status')
    return errors


def run_screens_image_case(retroarch, root, driver, case, hw='off'):
    """An image case: the window's points, IMAGES in every status, each
    picture the core sent taken, through a lend unless it copies, and
    its blends, number of pictures, preset, until line, screen window
    and left_out where it has them, and its 'hard' runs as run_errors()
    has them."""
    name, mode, points, extra = case
    if name == 'screens-upright-over':
        points = upright_over_points
    extra = dict(extra)
    until = extra.get('until')
    preset = extra.pop('preset', False)
    blends = extra.pop('blends', ())
    hard = extra.pop('hard', ())
    handins = extra.pop('handins', None)
    window = extra.pop('window', None)
    window_wait = extra.pop('window_wait', False)
    left_out = extra.pop('left_out', None)
    extra.pop('drivers', None)
    extra.pop('hw', None)
    opts = dict(extra.pop('opts', {}), video_views_test_screens=mode)
    settings = dict(SCREENS_AIM_SETTINGS, **extra.pop('settings', {}))
    if 'run_ahead_enabled' in settings and not WINE:
        # The second instance's copy of the core goes in TMPDIR. Wine
        # keeps it in its own and fails to start with this one set.
        extra['env_extra'] = {'TMPDIR': case_dir(root, driver, name, hw)}
    if window:
        extra['window_shots'] = True
        if window_wait:
            extra['window_wait'] = (
                lambda d: not screen_window_errors(d, window))
        if driver in WINDOW_CONTEXTS:
            settings['video_context_driver'] = WINDOW_CONTEXTS[driver]
    if preset:
        settings['video_shader_enable'] = 'true'
        extra['args'] = ('--set-shader=' + (
            os.path.join(HERE, SCREENS_PRESETS[driver]) if preset is True
            else preset),)
    errors = run_case(retroarch, root, driver,
                      (name, 'ds', settings, points), hw=hw, opts=opts,
                      screens=1, **extra)
    d = case_dir(root, driver, name, hw)
    text = log_text(d)
    if until and not until.search(text):
        errors.append('never logged /%s/' % until.pattern)
    if (preset and driver in DRIVER_PRESETS
            and not direct_drawn(d, PRESET_RE)):
        errors.append('views not drawn through the preset')
    if preset and direct_drawn(d, DIRECT_RE):
        errors.append('views drawn straight from the frame')
    images = [s[4] for s in statuses(d)]
    if any(i != 1 for i in images):
        errors.append('status images=%s, want images=1'
                      % ','.join(str(i) for i in images))
    if any(s[2] != 1 for s in statuses(d)):
        errors.append('a status with accepted=0')
    sent = IMAGE_SENT_RE.findall(text)
    if not sent:
        errors.append('no picture sent')
    refused = [int(s) for s, a in sent if a != '1']
    if refused:
        errors.append('%d maps with the picture refused, serials %s'
                      % (len(refused), sorted(set(refused))))
    if handins is not None and len(sent) != handins:
        errors.append('%d pictures sent, want %d' % (len(sent), handins))
    if opts.get('video_views_test_image') != 'copy' \
            and IMAGE_NOT_LENT_RE.search(text):
        errors.append('the picture was not lent')
    shots = sorted(x for x in os.listdir(os.path.join(d, 'shots'))
                   if x.endswith('.png'))
    if blends and shots:
        w, h, bpp, rows = read_png(os.path.join(d, 'shots', shots[0]))
        if (w, h) != (W, H):
            blends = ()
        for a, b, ca, cb in blends:
            for x, y in (a, b):
                got = tuple(rows[y][x * bpp:x * bpp + 3])
                if any(all(abs(g - e) <= TOLERANCE for g, e in zip(got, c))
                       for c in (ca, cb)):
                    errors.append('(%d,%d) got %s, want a blend of %s and '
                                  '%s' % (x, y, got, ca, cb))
    if hard and shots:
        w, h, bpp, rows = read_png(os.path.join(d, 'shots', shots[0]))
        if (w, h) == (W, H):
            errors += run_errors(rows, bpp, hard, False)
    if window:
        errors += screen_window_errors(d, window)
    if left_out is not None:
        if name == 'screens-upright-over' and blend_caps(d) == [ALL_BLENDS]:
            left_out = [0]
        errors += left_out_errors(d, left_out)
    return errors


def screen_window_errors(d, colours):
    """What is wrong with the one screen window's shot in d: the centres
    of the quadrants of its picture, the box its lit pixels fill, must
    be in colours."""
    shots = sorted(x for x in os.listdir(d)
                   if x.startswith('window-') and x.endswith('.png'))
    if len(shots) != 1:
        return ['%d screen windows shot, want 1 (see %s)'
                % (len(shots), os.path.join(d, 'xwininfo.txt'))]
    w, h, bpp, rows = read_png(os.path.join(d, shots[0]))
    lit = [(x, y) for y in range(h) for x in range(w)
           if any(v > TOLERANCE for v in rows[y][x * bpp:x * bpp + 3])]
    if not lit:
        return ['the screen window is black']
    x0, y0, x1, y1 = box_of(lit)
    errors = []
    for x, y, want in image_centres((x0, y0, x1 - x0 + 1, y1 - y0 + 1),
                                    colours):
        got = tuple(rows[y][x * bpp:x * bpp + 3])
        if any(abs(g - e) > TOLERANCE for g, e in zip(got, want)):
            errors.append('window (%d,%d) got %s want %s'
                          % (x, y, got, want))
    return errors


def run_screens_menu_case(retroarch, root, driver):
    """The menu with no screen placed: drawn in the window's left third
    and in its right one, and the same as over a frame without views."""
    errors = run_case(retroarch, root, driver, SCREENS_MENU_CASE, menu=True,
                      opts={'video_views_test_screens': 'none_shown'})
    errors += run_case(retroarch, root, driver, SCREENS_MENU_REF, menu=True)
    paths = [os.path.join(case_dir(root, driver, c[0]), 'menu.png')
             for c in (SCREENS_MENU_CASE, SCREENS_MENU_REF)]
    if errors or not all(os.path.exists(p) for p in paths):
        return errors or ['no menu screenshot']
    try:
        shot, ref = [read_png(p) for p in paths]
    except ValueError:
        return ['no menu screenshot']
    w, h, bpp, rows = shot
    diff = menu_diff(ref, shot)
    if diff > MENU_DIFF_MAX:
        errors.append('%d pixels differ from the menu without views' % diff)
    for side, x0 in (('left', 0), ('right', w - w // 3)):
        if not any(max(rows[y][x * bpp:x * bpp + 3]) > TOLERANCE
                   for y in range(0, h, 4)
                   for x in range(x0, x0 + w // 3, 4)):
            errors.append('nothing drawn in the %s third of the menu' % side)
    return errors


def gamescope_root(x11, dpy):
    """dpy's root window if this process runs inside the gamescope that
    owns it, else None: the server names its gamescope on its root."""
    x11.XInternAtom.restype = ctypes.c_ulong
    x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p,
                                ctypes.c_int]
    x11.XDefaultRootWindow.restype = ctypes.c_ulong
    x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
    x11.XGetWindowProperty.argtypes = [
        ctypes.c_void_p, ctypes.c_ulong, ctypes.c_ulong, ctypes.c_long,
        ctypes.c_long, ctypes.c_int, ctypes.c_ulong,
        ctypes.POINTER(ctypes.c_ulong), ctypes.POINTER(ctypes.c_int),
        ctypes.POINTER(ctypes.c_ulong), ctypes.POINTER(ctypes.c_ulong),
        ctypes.POINTER(ctypes.POINTER(ctypes.c_ulong))]
    root = x11.XDefaultRootWindow(dpy)
    atom = x11.XInternAtom(dpy, b'GAMESCOPE_PID', 1)
    kind, fmt = ctypes.c_ulong(0), ctypes.c_int(0)
    count, left = ctypes.c_ulong(0), ctypes.c_ulong(0)
    value = ctypes.POINTER(ctypes.c_ulong)()
    if not atom or x11.XGetWindowProperty(
            dpy, root, atom, 0, 1, 0, 6, ctypes.byref(kind),
            ctypes.byref(fmt), ctypes.byref(count), ctypes.byref(left),
            ctypes.byref(value)) or fmt.value != 32 or count.value != 1:
        return None
    owner, pid = value[0], os.getpid()
    while pid > 1:
        try:
            with open('/proc/%d/stat' % pid) as f:
                pid = int(f.read().rsplit(')', 1)[1].split()[1])
        except (OSError, ValueError, IndexError):
            return None
        if pid == owner:
            return root
    return None


def pointer_helper(d):
    """Inside a case's gamescope: puts the pointer of gamescope's own X
    server at each point the runner writes to d/pointer.at, and keeps it
    moving there, between the point and the pixel right of it at uneven
    intervals: the menu hides a cursor that has not moved for 4 s
    (MENU_INPUT_HIDE_CURSOR_DELAY), and a screenshot of a loaded runner
    can come later than that. Never on a display that isn't this
    gamescope's."""
    if os.environ.get('DISPLAY', '') in ('', ':0'):
        return 99
    x11 = ctypes.CDLL('libX11.so.6')
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    x11.XWarpPointer.argtypes = [ctypes.c_void_p, ctypes.c_ulong,
                                 ctypes.c_ulong] + [ctypes.c_int] * 6
    x11.XSync.argtypes = [ctypes.c_void_p, ctypes.c_int]
    deadline = time.monotonic() + 5
    dpy = x11.XOpenDisplay(None)
    while not dpy and time.monotonic() < deadline:
        time.sleep(0.05)
        dpy = x11.XOpenDisplay(None)
    if not dpy:
        print('[e2e] pointer helper cannot open DISPLAY=%s'
              % os.environ['DISPLAY'], flush=True)
        return 1
    x11.XDefaultRootWindow.restype = ctypes.c_ulong
    x11.XDefaultRootWindow.argtypes = [ctypes.c_void_p]
    root = (x11.XDefaultRootWindow(dpy) if XVFB
            else gamescope_root(x11, dpy))
    if root is None:
        print('[e2e] refusing %s: not this gamescope\'s X server.'
              % os.environ['DISPLAY'], flush=True)
        return 99
    # The first point comes once RetroArch is up and its menu open, which
    # a loaded runner can take minutes over; the runner's pointer.quit
    # ends the helper in any case
    done, deadline = None, time.time() + 600
    at, off, wiggle = None, 0, 0.0
    while (time.time() < deadline
           and not os.path.exists(os.path.join(d, 'pointer.quit'))):
        try:
            with open(os.path.join(d, 'pointer.at')) as f:
                n, x, y = (int(v) for v in f.read().split())
        except (OSError, ValueError):
            n = done
        if n != done:
            x11.XWarpPointer(dpy, 0, root, 0, 0, 0, 0, x, y)
            x11.XSync(dpy, 0)
            done, at, off = n, (x, y), 0
            # Alive while the runner keeps moving it, however slowly
            deadline = time.time() + 120
            wiggle = time.time() + random.uniform(0.05, 0.15)
            tmp = os.path.join(d, 'pointer.done.tmp')
            with open(tmp, 'w') as f:
                f.write('%d\n' % n)
            os.replace(tmp, os.path.join(d, 'pointer.done'))
            print('[e2e] pointer at (%d,%d).' % (x, y), flush=True)
        elif at and time.time() >= wiggle:
            off = 1 - off
            x11.XWarpPointer(dpy, 0, root, 0, 0, 0, 0, at[0] + off, at[1])
            x11.XSync(dpy, 0)
            wiggle = time.time() + random.uniform(0.05, 0.15)
        time.sleep(0.02)
    return 0


def report(name, errors):
    """A case's result lines."""
    return ['%s %s' % ('FAIL' if errors else 'pass', name)] + \
        ['    ' + e for e in errors]


def driver_jobs(retroarch, root, driver):
    """The driver's cases as jobs that can run side by side, each
    returning its result lines and how many of them failed."""
    jobs = []

    def plain(case, hw):
        errors = run_case(retroarch, root, driver, case, hw)
        return report('%s/%s%s' % (driver, case[0], '' if hw == 'off'
                                   else ' (hw ' + hw + ')'), errors), \
            bool(errors)

    def own_preset(case, suffix, preset):
        name, mapopt, settings, points = case
        c = (name + suffix, mapopt,
             dict(settings, video_shader_enable='true'), points)
        errors = run_case(retroarch, root, driver, c,
                          args=('--set-shader=' + preset,))
        if not direct_drawn(case_dir(root, driver, c[0]), PRESET_RE):
            errors.append('views not drawn through the preset')
        if not direct_drawn(case_dir(root, driver, c[0]), WRITE_SW_RE):
            errors.append('views not written straight in')
        return report('%s/%s' % (driver, c[0]), errors), bool(errors)

    def exact(case):
        hw = '' if case[3] == 'off' else ' (hw ' + case[3] + ')'
        copy = 'glCopyImageSubData' if driver == 'glcore' else None
        runs = [('', None, copy, None)]
        if driver in PRESET_DRIVERS:
            runs.append(('-preset', None, copy, HISTORY_PRESET))
        if driver == 'glcore':
            runs.append(('-preset-blit', NO_COPY_IMAGE,
                         'framebuffer blits', HISTORY_PRESET))
        runs += [(suffix, None, None, preset)
                 for suffix, preset in DRIVER_PRESETS.get(driver, [])]
        first, lines, failed = None, [], 0
        for suffix, env_extra, path, preset in runs:
            errors, rows = run_exact_case(
                retroarch, root, driver, case, suffix, env_extra, path,
                preset)
            if first is None:
                first = rows
            elif rows and first and rows != first:
                errors.append('screenshot differs from %s/%s\'s'
                              % (driver, case[0]))
            lines += report('%s/%s%s%s' % (driver, case[0], suffix, hw),
                            errors)
            failed += bool(errors)
        return lines, failed

    def rect(preset, in_place, tolerance):
        name = 'rect-' + preset[:-len('.slangp')]
        path = os.path.join(HERE, preset)
        errors, first = run_exact_case(
            retroarch, root, driver, (name, 'none', NOISE_LARGE, 'off'),
            preset=path, exact=False)
        lines = report('%s/%s' % (driver, name), errors)
        failed = bool(errors)
        for hw in RECT_HW[driver]:
            case = (name, 'none', NOISE_LARGE, hw)
            errors, rows = run_exact_case(retroarch, root, driver, case,
                                          preset=path, exact=False)
            d = case_dir(root, driver, name, hw)
            if direct_drawn(d, IN_PLACE_RE) != in_place:
                errors.append('frame %s where it lies' %
                              ('not read' if in_place else 'read'))
            # A copied frame upside down filters to within a step of the
            # software frame's: weights round the other way.
            bad = rows_differ(rows, first, tolerance if in_place else 1) \
                if rows and first else None
            if bad is None:
                errors.append('no screenshot to compare')
            elif bad:
                errors.append('%d pixels differ from the software '
                              'frame\'s' % bad)
            lines += report('%s/%s (hw %s)' % (driver, name, hw), errors)
            failed += bool(errors)
        return lines, failed

    def view_rect(case, mode, tolerance):
        name, mapopt, opts, hw = case
        rows = {}
        errors = []
        for kind, in_place in (
                ('rect', True),
                ('rect_hist', driver in HISTORY_IN_PLACE_DRIVERS),
                ('rect_copy', False)):
            preset = os.path.join(HERE, '%s_%s.slangp' % (kind, mode))
            c = ('%s-%s-%s' % (name, kind, mode), mapopt, opts, hw)
            e, rows[kind] = run_exact_case(retroarch, root, driver, c,
                                           preset=preset, exact=False,
                                           in_place=in_place)
            errors += e
            d = case_dir(root, driver, c[0], hw)
            sw_out = hw == 'off' and driver not in SW_IN_PLACE_DRIVERS
            if direct_drawn(d, VIEW_IN_PLACE_RE) != (in_place and not sw_out):
                errors.append('%s: views %s where they lie' % (
                    kind, 'not read' if in_place else 'read'))
        for kind in ('rect', 'rect_hist'):
            if not rows[kind] or not rows['rect_copy']:
                errors.append('%s: no screenshot to compare' % kind)
                continue
            bad = rows_differ(rows[kind], rows['rect_copy'], tolerance)
            if bad:
                errors.append('%s: %d pixels differ from the copied '
                              'views\'' % (kind, bad))
        return report('%s/%s-%s%s' % (driver, name, mode, '' if hw == 'off'
                                      else ' (hw ' + hw + ')'), errors), \
            bool(errors)

    def smooth(case):
        hw = '' if case[3] == 'off' else ' (hw ' + case[3] + ')'
        errors, rows = run_exact_case(retroarch, root, driver, case,
                                      exact=False)
        copy_errors, copy_rows = run_exact_case(
            retroarch, root, driver, case, '-preset',
            preset=LINEAR_PRESET, exact=False)
        errors += copy_errors
        if not rows or not copy_rows:
            errors.append('no screenshot to compare')
        else:
            bad = rows_differ(rows, copy_rows, TOLERANCE)
            if bad:
                errors.append('%d pixels differ from the preset\'s copies'
                              % bad)
        return report('%s/%s%s' % (driver, case[0], hw), errors), \
            bool(errors)

    def memory(case):
        errors, peak = run_memory_case(retroarch, root, driver, case)
        return report('%s/%s (hw %s, GPU %s MiB)'
                      % (driver, case[0], MEMORY_HW[driver],
                         '?' if peak is None else '%d' % peak), errors), \
            bool(errors)

    def menu_case(case, brightness=False):
        errors = run_menu_case(retroarch, root, driver, case, brightness)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def hdr_case(case):
        errors = run_hdr_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def hdr_stack(case):
        errors = run_hdr_stack_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def menu_fit():
        errors = run_menu_fit_case(retroarch, root, driver, MENU_FIT_CASE)
        return report('%s/%s' % (driver, MENU_FIT_CASE[0]), errors), \
            bool(errors)

    def pointer(menu, case):
        errors = run_pointer_case(retroarch, root, driver, menu, case)
        return report('%s/%s-%s' % (driver, case[0], menu), errors), \
            bool(errors)

    def screens_rules():
        errors = run_screens_rules_case(retroarch, root, driver)
        return report('%s/screens-rules' % driver, errors), bool(errors)

    def screens_aim(case):
        errors = run_screens_aim_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def screens_show(case, screens=None):
        errors = run_screens_show_case(retroarch, root, driver, case,
                                       screens)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def screens_layer(case):
        errors = run_screens_layer_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def screens_stack(case):
        errors = run_screens_stack_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def screens_status(case):
        name, settings, whole, args = case
        errors = run_case(retroarch, root, driver,
                          (name, 'none', settings, []), args=args,
                          screens=0 if driver in whole else 1,
                          screenshot=False)
        return report('%s/%s' % (driver, name), errors), bool(errors)

    def screens_preset(case):
        name, mode, points, extra = case
        stem, ext = os.path.splitext(SCREENS_PRESETS[driver])
        extra = dict(extra)
        extra.pop('drivers', None)
        preset = os.path.join(HERE, extra.pop('preset', stem) + ext)
        extra['args'] = ('--set-shader=' + preset,)
        errors = run_screens_show_case(retroarch, root, driver,
                                       (name, mode, points, extra))
        d = case_dir(root, driver, name)
        if driver in DRIVER_PRESETS and not direct_drawn(d, PRESET_RE):
            errors.append('views not drawn through the preset')
        if direct_drawn(d, DIRECT_RE):
            errors.append('views drawn straight from the frame')
        return report('%s/%s' % (driver, name), errors), bool(errors)

    def screen_shader(case):
        errors = run_screen_shader_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def screen_own(case, image=False):
        errors = run_screen_own_case(retroarch, root, driver, case, image)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def screens_image(case, hw):
        errors = run_screens_image_case(retroarch, root, driver, case, hw)
        name = case[0] if hw == 'off' else '%s (hw %s)' % (case[0], hw)
        return report('%s/%s' % (driver, name), errors), bool(errors)

    def xv_failed(case):
        errors = run_xv_failed_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def left_out(names, reason):
        for name in names:
            if wanted(name):
                print('[e2e] %s/%s: %s; not run' % (driver, name, reason),
                      flush=True)

    def layout_touch():
        errors = run_layout_touch_case(retroarch, root, driver)
        return report('%s/%s' % (driver, LAYOUT_TOUCH_CASE[0]), errors), \
            bool(errors)

    def display_layout(case):
        errors = run_display_layout_case(retroarch, root, driver, case)
        return report('%s/%s' % (driver, case[0]), errors), bool(errors)

    def screens_menu():
        errors = run_screens_menu_case(retroarch, root, driver)
        return report('%s/%s' % (driver, SCREENS_MENU_CASE[0]), errors), \
            bool(errors)

    runs = [(case, 'off') for case in CASES
            if not (driver in WHOLE_ANAGLYPH_DRIVERS and 'anaglyph' in case[0])]
    if driver not in NO_ROTATION_DRIVERS:
        runs += [(case, 'off') for case in ROTATION_CASES]
    runs += [(case, hw) for name, hw in HW_CASES.get(driver, [])
             for case in CASES if case[0] == name]
    if driver == 'vulkan':
        runs += [(case, 'vulkan') for case in VULKAN_CROP_CASES]
    jobs += [lambda c=c, hw=hw: plain(c, hw)
             for c, hw in runs if wanted(c[0])]
    jobs += [lambda c=c, x=x, p=p: own_preset(c, x, p)
             for c in (CASES if driver in DRIVER_PRESETS else [])
             if c[0] in GL_PRESET_CASES and wanted(c[0])
             for x, p in DRIVER_PRESETS[driver]]
    jobs += [lambda c=c: exact(c) for c in EXACT_CASES
             if c[3] in EXACT_HW.get(driver, ()) and wanted(c[0])]
    jobs += [lambda p=p, i=i, t=t: rect(p, i, t)
             for p, i, t in (RECT_PRESETS if driver in RECT_HW else [])
             if wanted('rect-' + p[:-len('.slangp')])]
    jobs += [lambda c=c, m=m, t=t: view_rect(c, m, t)
             for c in VIEW_RECT_CASES
             if c[3] in EXACT_HW.get(driver, ())
             and driver in PRESET_DRIVERS and driver not in SM4_DRIVERS
             and wanted(c[0])
             for m, t in VIEW_RECT_PRESETS]
    jobs += [lambda c=c: smooth(c) for c in SMOOTH_CASES
             if c[3] in EXACT_HW.get(driver, ())
             and driver in PRESET_DRIVERS and wanted(c[0])]
    jobs += [lambda c=c: memory(c)
             for c in (MEMORY_CASES if driver in MEMORY_HW and not XVFB
                       else []) if wanted(c[0])]
    jobs += [lambda c=c: menu_case(c) for c in MENU_CASES if wanted(c[0])]
    jobs += [lambda c=c: menu_case(c, True)
             for c in (HDR_MENU_CASES if HDR and driver == 'vulkan' else [])
             if wanted(c[0])]
    jobs += [lambda c=c: hdr_case(c)
             for c in (HDR_CASES if HDR and driver == 'vulkan' else [])
             if wanted(c[0])]
    jobs += [lambda c=c: hdr_stack(c)
             for c in (HDR_STACK_CASES if HDR and driver == 'vulkan' else [])
             if wanted(c[0])]
    if driver in MENU_FIT_DRIVERS and wanted(MENU_FIT_CASE[0]):
        jobs.append(menu_fit)
    jobs += [lambda m=m, c=c: pointer(m, c) for m in sorted(POINTER_MENUS)
             for c in POINTER_CASES
             if wanted(c[0]) and driver not in NO_POINTER_DRIVERS]
    if driver in SCREENS_STATUS_DRIVERS and wanted('screens-rules'):
        jobs.append(screens_rules)
    jobs += [lambda c=c: screens_aim(c)
             for c in (SCREENS_AIM_CASES if driver in SCREENS_DRIVERS
                       else []) if wanted(c[0])]
    jobs += [lambda c=c: screens_show(
                 c, 1 if driver in SCREENS_STATUS_DRIVERS else None)
             for c in SCREENS_DRAW_CASES + SCREENS_LAYOUT_CASES
             + ([SCREENS_KEY_CASE] if driver in SCREENS_DRIVERS
                and XVFB and not WINE else [])
             if wanted(c[0]) and not (driver in NO_REDRAW_DRIVERS
                                      and c[0] in SCREENS_NULL_CASES)
             and not (driver in NO_ROTATION_DRIVERS
                      and c[0] == 'screens-rot-threaded')]
    if (driver in SCREENS_DRIVERS and XVFB and not WINE
            and wanted(LAYOUT_TOUCH_CASE[0])):
        jobs.append(layout_touch)
    if WINE or (driver in SCREENS_DRIVERS and not XVFB):
        left_out((SCREENS_KEY_CASE[0], LAYOUT_TOUCH_CASE[0]),
                 'it needs Xvfb, and not Wine')
    if driver in DISPLAY_LAYOUT_DRIVERS:
        if XVFB and not WINE:
            jobs += [lambda c=c: display_layout(c)
                     for c in DISPLAY_LAYOUT_CASES if wanted(c[0])]
        else:
            left_out([c[0] for c in DISPLAY_LAYOUT_CASES],
                     'it needs Xvfb, and not Wine')
    if driver == 'xvideo' and wanted(SCREENS_XV_INTERLACED_CASE[0]):
        jobs.append(lambda: screens_show(SCREENS_XV_INTERLACED_CASE))
    if driver == 'xvideo':
        if XVFB and XV_STANDIN:
            jobs += [lambda c=c: xv_failed(c) for c in XV_FAILED_CASES
                     if wanted(c[0])]
        else:
            left_out([c[0] for c in XV_FAILED_CASES],
                     'it needs the XVideo stand-in and Xvfb')
    jobs += [lambda c=c: screens_preset(c)
             for c in (SCREENS_PRESET_CASES + SCREENS_LAYOUT_PRESET_CASES
                       if driver in SCREENS_PRESETS else [])
             if wanted(c[0])
             and driver in c[3].get('drivers', SCREENS_PRESETS)
             and c[0] not in SCREENS_PRESET_SOLID.get(driver, ())]
    jobs += [lambda c=c: screens_show(c)
             for c in (SCREENS_STATE_CASES if driver in SCREENS_DRIVERS
                       else []) if wanted(c[0])]
    jobs += [lambda c=c: screens_layer(c)
             for c in (SCREENS_LAYER_CASES
                       if driver in SCREENS_LAYER_DRIVERS else [])
             + (SCREENS_TURNED_CASES
                if driver in SCREENS_DRIVERS + ('sdl3',) else [])
             if wanted(c[0])]
    jobs += [lambda c=c: screens_stack(c)
             for c in (SCREENS_STACK_CASES
                       if driver in SCREENS_STACK_DRIVERS else [])
             if wanted(c[0]) and driver in c[4].get('drivers', (driver,))
             and (XVFB or 'stack_window' not in c[4])]
    if driver in SCREENS_DRIVERS and wanted(SCREENS_MENU_CASE[0]):
        jobs.append(screens_menu)
    jobs += [lambda c=c: screen_shader(c)
             for c in (SCREEN_NONE_CASES
                       if driver in SCREEN_NONE_DRIVERS else [])
             + (SCREEN_FILTER_CASES
                if driver in SCREEN_FILTER_DRIVERS else [])
             + (SCREEN_INTEGER_CASES
                if driver in SCREEN_INTEGER_DRIVERS else [])
             if wanted(c[0]) and driver in c[3].get('drivers', (driver,))
             and (XVFB or 'window' not in c[3])
             and not (driver in SCREEN_NO_TOGGLE_DRIVERS
                      and c[3].get('toggle', 0) % 2)]
    jobs += [lambda c=c: screen_own(c)
             for c in (SCREEN_OWN_CASES
                       if driver in SCREEN_OWN_DRIVERS else [])
             + (SCREEN_OWN_NONE_CASES
                if driver in SCREEN_NONE_DRIVERS else [])
             + (SCREEN_OWN_FILTER_CASES
                if driver in SCREEN_OWN_FILTER_DRIVERS else [])
             if wanted(c[0]) and not (driver in SCREEN_OWN_SLANG_DRIVERS
                                      and c[0] in SCREEN_UNRUN_CASES)
             and driver in c[3].get('drivers', (driver,))
             and (XVFB or 'window' not in c[3])]
    jobs += [lambda c=c: screen_own(c, True)
             for c in (SCREEN_IMAGE_SHADER_CASES
                       if driver in SCREEN_IMAGE_SHADER_DRIVERS else [])
             if wanted(c[0]) and driver in c[3].get('drivers', (driver,))
             and (XVFB or 'window' not in c[3])]
    jobs += [lambda c=c, hw=hw: screens_image(c, hw)
             for c in SCREENS_IMAGE_CASES
             if driver in c[3].get('drivers', IMAGES_DRIVERS)
             and wanted(c[0])
             and (XVFB or 'window' not in c[3])
             for hw in ([h for h in EXACT_HW[driver] if h != 'off']
                        if c[3].get('hw') else ['off'])]
    jobs += [lambda c=c: screens_status(c)
             for c in (SCREENS_STATUS_CASES
                       if driver in SCREENS_STATUS_DRIVERS else [])
             + (SCREENS_GL_STATUS_CASES if driver == 'gl' else [])
             if wanted(c[0])]
    return jobs


def main():
    if len(sys.argv) == 2 and sys.argv[1] == '--wm-ready':
        return wm_ready_probe()
    if sys.argv[1:2] == ['--pointer']:
        return pointer_helper(sys.argv[2])
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    if XVFB and not shutil.which('import'):
        # The menu and pointer cases read the screen through
        # ImageMagick's import.
        print('import (ImageMagick) is needed under Xvfb')
        return 1
    retroarch = os.path.abspath(sys.argv[1])
    root = os.path.realpath(sys.argv[2])
    os.makedirs(root, exist_ok=True)
    jobs = [j for driver in sys.argv[3:]
            for j in driver_jobs(retroarch, root, driver)]
    failed = 0
    try:
        if WINE:
            wine_prefixes()
        with ThreadPoolExecutor(max_workers=JOBS) as pool:
            for future in [pool.submit(j) for j in jobs]:
                lines, n = future.result()
                for line in lines:
                    print(line, flush=True)
                failed += n
    finally:
        for p in WINE_COPIES:
            subprocess.run(['wineserver', '-k'],
                           env=dict(os.environ, WINEPREFIX=p),
                           stderr=subprocess.DEVNULL)
            shutil.rmtree(os.path.dirname(p), ignore_errors=True)
        for p in HDR_LAYER_DIRS:
            shutil.rmtree(p, ignore_errors=True)
    print('%d failed' % failed)
    return 1 if failed else 0

if __name__ == '__main__':
    sys.exit(main())
