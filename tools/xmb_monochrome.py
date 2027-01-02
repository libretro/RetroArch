"""Construct XMB Monochrome symbols and trace remaining asset contours.

Usage: python tools/xmb_monochrome.py PATH_TO_RETROARCH_ASSETS
       python tools/xmb_monochrome.py --pads  (no assets or Pillow required)
"""
import re
import sys
from collections import Counter
from pathlib import Path
pads_only = sys.argv[1:] == ["--pads"]
if not pads_only:
    from PIL import Image, ImageOps

if __package__:
    from .controller_geometry import ellipse, rotate_pad, rounded_box
else:
    from controller_geometry import ellipse, rotate_pad, rounded_box

root = Path(__file__).resolve().parents[1] / "menu/drivers"
assets = Path(sys.argv[1]) / "xmb/monochrome/png"


def simplify(points):
    """Keep corners and approximate curves to within 0.3 source pixels."""
    x, y = points[0]
    dx, dy = points[-1][0] - x, points[-1][1] - y
    longest = 0
    for i, (u, v) in enumerate(points[1:-1], 1):
        dist = abs(dx*(v-y) - dy*(u-x))
        if dist > longest:
            longest, split = dist, i
    if longest**2 <= 0.09 * (dx*dx + dy*dy):
        return points[:1]
    return simplify(points[:split+1]) + simplify(points[split:])


def trace(image):
    # March around half-coverage crossings. Edge identifiers use twice
    # the grid coordinates to distinguish horizontal and vertical edges.
    assert image.size == (256, 256)
    alpha = ImageOps.expand(image.convert("RGBA").getchannel("A"), 1).load()
    links, points = {}, {}
    for y in range(257):
        for x in range(257):
            a, b = alpha[x, y], alpha[x+1, y]
            c, d = alpha[x+1, y+1], alpha[x, y+1]
            if (a ^ b | b ^ c | c ^ d) < 128:
                continue
            edges = []
            for u, v, i, j, dx, dy in (
                    (a, b, x, y, 1, 0), (b, c, x+1, y, 0, 1),
                    (d, c, x, y+1, 1, 0), (a, d, x, y, 0, 1)):
                if (u ^ v) < 128:
                    continue
                edge = (2*i+dx, 2*j+dy)
                t = (127.5-u)/(v-u)
                points[edge] = (i-0.5+t*dx, j-0.5+t*dy)
                edges.append(edge)
            if len(edges) == 4 and a >= 128:
                edges = edges[1:] + edges[:1]
            for u, v in zip(edges[::2], edges[1::2]):
                links.setdefault(u, []).append(v)
                links.setdefault(v, []).append(u)

    while links:
        start = edge = next(iter(links))
        loop = []
        prev = None
        while edge in links:
            loop.append(points[edge])
            a, b = links.pop(edge)
            prev, edge = edge, b if a == prev else a
        assert edge == start
        x, y = loop[0]
        k = max(range(len(loop)), key=lambda i:
                (loop[i][0]-x)**2 + (loop[i][1]-y)**2)
        path = simplify(loop[:k+1]) + simplify(loop[k:] + loop[:1])
        if len(path) >= 3:
            yield [(round(u*16), round(v*16)) for u, v in path]


def box(x, y, w, h, r=0):
    from math import cos, sin, pi
    if not r:
        return [(x, y), (x+w, y), (x+w, y+h), (x, y+h)]
    points = []
    for i, (cx, cy) in enumerate(((x+w-r, y+r), (x+w-r, y+h-r),
                                  (x+r, y+h-r), (x+r, y+r))):
        for j in range(9):
            a = (i-1+j/8)*pi/2
            points.append((cx+r*cos(a), cy+r*sin(a)))
    return points

def arc(x, y, r, start, end, steps=12):
    """Circular arc in clockwise quarter turns on the design canvas."""
    from math import cos, sin, pi
    return [(x+r*cos(t*pi/2), y+r*sin(t*pi/2))
            for t in (start+(end-start)*i/steps for i in range(steps+1))]


def rounded_cross(cx, cy, reach, radius, diagonal):
    """Trace all four arms together to keep the centre solid."""
    from math import cos, sin, pi, sqrt
    path = []
    for arm in range(4):
        t = arm + (0.5 if diagonal else 0)
        x = cx + reach*cos(t*pi/2)
        y = cy + reach*sin(t*pi/2)
        path.extend(arc(x, y, radius, t-1, t+1, 24))
        d = radius*sqrt(2)
        path.append((cx+d*cos((t+0.5)*pi/2), cy+d*sin((t+0.5)*pi/2)))
    return path


def volume_paths(name):
    from math import sqrt

    # The same horn and cabinet stay fixed as the volume changes.
    yield (arc(56, 110, 4, 2, 3) + [(80, 106)]
           + arc(111, 85, 3, 2.58, 4)
           + arc(111, 171, 3, 0, 1.42) + [(80, 150)]
           + arc(56, 146, 4, 1, 2))
    if name == "menu_volume_mute.png":
        yield rounded_cross(162, 128, 24*sqrt(2), 6, True)
        return

    # Concentric wavefronts, with wider strokes on the longer arcs.
    count = {"menu_volume_min.png": 1, "menu_volume_med.png": 2,
             "menu_volume_max.png": 3}[name]
    for outer, inner in ((34, 22), (60, 44), (92, 72))[:count]:
        yield (arc(110, 128, outer, -0.5, 0.5, 32)
               + arc(110, 128, inner, 0.5, -0.5, 32))


def curve(a, b, c, d, steps=20):
    """Sample a cubic Bezier between adjacent contour landmarks."""
    points = []
    for i in range(steps+1):
        t = i/steps
        u = 1-t
        points.append(tuple(u**3*x + 3*u*u*t*y + 3*u*t*t*z + t**3*w
                            for x, y, z, w in zip(a, b, c, d)))
    return points


def mirrored(path):
    return [(256-x, y) for x, y in reversed(path)]


def hourglass_paths():
    side = (arc(72, 56, 8, 3, 1, 24)
            + curve((74, 64), (74, 91), (86, 114), (110, 127))
            + curve((110, 127), (86, 140), (74, 164), (74, 192))
            + arc(72, 200, 8, 3, 1, 24))
    yield side + mirrored(side)
    top = curve((86, 64), (86, 73), (88, 82), (91, 89), 10)
    yield top + [(128, 98)] + mirrored(top)
    # Leave a continuous stream of sand attached to the neck.
    bottom = curve((86, 192), (86, 163), (99, 143), (124, 133))
    yield bottom + arc(128, 148, 4, 2, 0) + mirrored(bottom)
    yield box(124, 160, 8, 12, 4)
    yield (arc(112, 192, 8, 2, 2.7) + arc(128, 184, 8, 2.7, 3.3)
           + arc(144, 192, 8, 3.3, 4))


def trophy_paths():
    side = (curve((64, 72), (64, 100), (77, 123), (104, 128))
            + curve((104, 128), (109, 134), (115, 138), (123, 139), 10)
            + [(123, 141)] + arc(128, 150, 10, 2.67, 1.53)
            + curve((121.26, 157.4), (119, 170), (115, 181), (107, 188)))
    yield side + mirrored(side)
    handle = (curve((72, 80), (74, 99), (83, 115), (99, 120))
              + curve((99, 120), (92, 109), (89, 95), (87, 80)))
    yield handle
    yield mirrored(handle)


def notification_paths(name):
    from math import sqrt

    if name == "menu_add.png":
        yield rounded_cross(128, 128, 64, 8, False)
    elif name == "menu_exit.png":
        yield rounded_cross(128, 128, 56*sqrt(2), 8, True)
    elif name == "menu_info.png":
        for radius in (64, 52):
            yield arc(128, 128, radius, 0, 4, 128)[:-1]
        yield box(120, 96, 16, 16, 2)
        yield box(120, 120, 16, 40, 2)
    elif name == "menu_check.png":
        # Retain the short, tapered leading stroke.
        yield (arc(72, 144, 8, 1.5, 3.2, 20) + [(102, 145)]
               + arc(184, 80, 8, 2.5, 4.5, 24)
               + arc(103, 172, 12, 0.46, 1.5))


def playback_paths(name):
    if name == "queue_playing.png":
        for x, top in ((36, 112), (108, 28), (180, 76)):
            yield box(x, top, 40, 228-top, 20)
        return
    if name == "queue_paused.png":
        for x in (60, 156):
            yield box(x, 28, 40, 200, 20)
        return
    if name in ("queue_up.png", "queue_down.png"):
        # A continuous rounded stroke keeps the stem and head joined
        # at small widget sizes. Mirror the contour for the lower cue.
        arrow = (arc(128, 40, 17, 2.5, 3.5) + arc(211, 123, 17, 3.5, 5.5)
                 + [(145, 81)] + arc(128, 216, 17, 0, 2)
                 + [(111, 81)] + arc(45, 123, 17, 0.5, 2.5))
        yield arrow if name == "queue_up.png" else [(x, 256-y) for x, y in arrow]
        return
    from math import atan2, pi

    def arrow(left, right, half_height, r):
        # The arc centres form a triangle. Its outward normals give
        # the tangent points where the straight edges meet each arc.
        angle = atan2(right-left-2*r, half_height-r)*2/pi
        return (arc(left+r, 128-half_height+r, r, 2, 4-angle)
                + arc(right-r, 128, r, -angle, angle)
                + arc(left+r, 128+half_height-r, r, angle, 2))

    if name == "menu_pause.png":
        for x in (92, 148):
            yield box(x, 80, 16, 96, 8)
    elif name == "queue_list.png":
        yield arrow(12, 94, 51, 8)
        for y in (48, 112, 176):
            yield box(112, y, 132, 32, 16)
    elif name == "run.png":
        yield arrow(71.5, 184.5, 64, 9)
    elif name == "resume.png":
        yield box(64, 64, 16, 128, 8)
        yield arrow(104, 192, 64, 8)
    elif name == "menu_record.png":
        # One outer contour keeps the reels, lens and tripod joined
        # under even-odd fill. Cut the hubs and the gap above the case separately.
        yield (arc(96, 80, 32, 1.5, 4, 60) + arc(160, 80, 32, 2, 4.5, 60)
               + arc(168, 112, 16, -0.375, 0)
               + arc(184, 120, 8, 3, 4)
               + [(216, 112), (216, 144)]
               + arc(184, 136, 8, 0, 1) + arc(168, 144, 16, 0, 1)
               + arc(128, 160, 16, 0, 0.45)
               + arc(160, 208, 4, -0.375, 1.625)
               + [(132, 175)] + arc(128, 208, 4, 0, 2) + [(124, 175)]
               + arc(96, 208, 4, 0.375, 2.375)
               + arc(128, 160, 16, 1.55, 2) + arc(88, 144, 16, 1, 2)
               + arc(88, 112, 16, 2, 2.375))
        # Reel inner edges meet the top of the case at y = 96.
        yield arc(96, 80, 32, 0, 1/3) + arc(160, 80, 32, 5/3, 2)
        for x in (96, 160):
            yield arc(x, 80, 8, 0, 4, 48)[:-1]
    else:
        for x in (64, 131):
            path = arrow(x, x+61, 45, 6)
            if name == "menu_rewind.png":
                path = [(256-u, v) for u, v in path]
            yield path


def status_paths(name):
    """Keep the original status margins on the 256-unit canvas."""
    if name == "clock.png":
        for radius in (28, 23):
            yield arc(126, 118, radius, 0, 4, 96)[:-1]
        # One continuous outline avoids even-odd cancellation at the elbow.
        yield (arc(126, 103, 2.5, 2, 4) + arc(126, 118, 2.5, 0, 1)
               + arc(114, 118, 2.5, 1, 3) + [(123.5, 115.5)])
        return

    # Integrate the terminal into the case to avoid a hairline seam.
    yield (arc(122, 87, 3, 2, 3) + arc(130, 87, 3, 3, 4)
           + [(133, 90)] + arc(135, 99, 9, 3, 4)
           + arc(135, 137, 9, 0, 1) + arc(117, 137, 9, 1, 2)
           + arc(117, 99, 9, 2, 3) + [(119, 90)])
    yield box(112, 94, 28, 48, 5)
    if name == "battery-charging.png":
        yield [(129, 99), (116, 121), (124, 121),
               (121, 137), (136, 114), (127, 114)]
    else:
        percent = 100 if name == "battery-full.png" else int(name[8:-4])
        height = 40 * percent / 100
        yield box(116, 138-height, 20, height, 3)


def core_symbols():
    """Original Monochrome core family silhouettes on a 64-unit grid.

    Contours use even-odd fill. A second outline inside the first cuts
    a hole, and a third restores an island such as a speaker cone.
    """
    from math import cos, sin, pi

    def disc(x, y, r):
        return [(x+r*cos(i*pi/32), y+r*sin(i*pi/32)) for i in range(64)]

    def pad(x, y):
        return [(x+a, y+b) for a, b in (
            (-2,-6), (2,-6), (2,-2), (6,-2), (6,2), (2,2),
            (2,6), (-2,6), (-2,2), (-6,2), (-6,-2), (-2,-2))]

    def keys(x, y, cols, rows, dx, dy):
        return [box(x+i*dx, y+j*dy, dx-1.6, dy-1.6, 0.6)
                for i in range(cols) for j in range(rows)]

    monitor = [box(4, 9, 56, 39, 4), box(9, 14, 46, 28, 1),
               box(21, 51, 22, 4, 1)]
    yield "BARS", monitor + [box(12+i*6, 17, 4, 17+i%3*2) for i in range(7)]
    yield "ENGINE", monitor + [[(16, 20), (20, 20), (29, 28), (20, 36),
                                (16, 36), (24, 28)], box(30, 33, 14, 3)]
    yield "PONG", monitor + [box(14, 18, 4, 13), box(46, 25, 4, 13),
                             disc(25, 25, 2.5)] + [box(31, 17+i*5, 2, 3) for i in range(5)]
    yield "AUDIO", [box(13, 5, 38, 54, 4), disc(32, 16, 6), disc(32, 16, 2),
                    disc(32, 39, 14), disc(32, 39, 9), disc(32, 39, 5)]
    yield "NET", [disc(32, 49, 5)] + [
        [(32+r*cos(a*pi/96), 49+r*sin(a*pi/96))
         for r, steps in ((radius, range(119, 170)), (radius-5, range(169, 118, -1)))
         for a in steps] for radius in (15, 25, 35)]
    for kind in ("CPU", "GPU"):
        chip = [box(11, 11, 42, 42, 3), box(18, 18, 28, 28, 2)]
        for t in (5, 54):
            for i in range(5):
                chip.extend([box(t, 14+i*8, 5, 4), box(14+i*8, t, 4, 5)])
        if kind == "CPU":
            chip.append(box(23, 23, 18, 18, 2))
        else:
            chip.extend(box(22+i*8, 22, 4, 20) for i in range(3))
        yield kind, chip

    for kind in ("KEYS", "ENTERPRISE", "SAM", "DICT"):
        dictionary = kind == "DICT"
        shell = [box(4, 7 if dictionary else 15, 56, 42 if dictionary else 34, 3)]
        if dictionary:
            shell.extend([box(9, 11, 46, 11, 1), box(4, 24, 56, 2)])
        else:
            shell.append(box(8, 19, 14, 3, 1))
        if kind == "SAM":
            shell.extend(box(39+i*4, 18, 2, 5) for i in range(4))
        cols = 8 if kind == "ENTERPRISE" else 10
        shell.extend(keys(8, 28, cols, 3, 5, 5))
        shell.append(box(16, 44, 26, 2.5, 1))
        if kind == "ENTERPRISE":
            shell.extend([disc(52, 33, 4), box(50, 38, 4, 6)])
        yield kind, shell
    yield "PCW", [box(5, 6, 54, 38, 3), box(9, 10, 34, 29, 3),
                  box(46, 12, 10, 3, 1), box(46, 22, 10, 3, 1),
                  disc(53, 36, 1.5), box(3, 46, 58, 13, 2),
                  box(20, 55, 24, 2, 1)] + keys(6, 48, 13, 2, 4.1, 3.5)
    yield "X16", [box(3, 12, 58, 40, 4), box(7, 16, 13, 3, 1),
                  box(16, 45, 24, 3, 1), box(7, 45, 7, 3, 1),
                  box(42, 45, 6, 3, 1)] + keys(7, 24, 10, 4, 4.3, 5) + [
                      box(52, 24+i*6, 5, 4, 1) for i in range(4)] + [
                      box(34+i*3, 15, 1.5, 5) for i in range(8)]
    yield "RADIO", [[(9, 18), (49, 3), (50, 6), (19, 18)],
                    box(4, 20, 56, 35, 5), disc(21, 38, 12), disc(21, 38, 9),
                    disc(21, 38, 4), box(37, 27, 18, 5, 1), box(43, 27, 2, 5),
                    disc(41, 43, 4), disc(52, 43, 3)]
    yield "CAPTURE", [box(3, 14, 42, 36, 5), disc(24, 32, 12),
                      disc(24, 32, 8), disc(21, 29, 2.5), disc(39, 20, 2),
                      [(48, 26), (61, 18), (61, 46), (48, 38)]]
    yield "PHONE", [box(15, 4, 34, 56, 7), box(20, 13, 24, 22, 2),
                    box(27, 8, 10, 2, 1)] + keys(21, 39, 3, 3, 8, 6)
    yield "POCKET", [box(3, 15, 58, 34, 6), box(18, 20, 28, 24, 1),
                     pad(11, 32), disc(51, 35, 2.8), disc(56, 29, 2.8)]
    yield "PAD", [box(4, 16, 56, 32, 11), pad(16, 32), disc(44, 35, 3),
                  disc(51, 29, 3), box(27, 36, 10, 2, 1)]
    yield "CART", [box(11, 7, 42, 50, 4), box(16, 13, 32, 23, 2),
                   box(16, 43, 32, 11, 1)] + [box(19+i*4, 46, 2, 6) for i in range(7)]
    yield "ROM", [box(9, 9, 46, 46, 3), box(17, 9, 29, 17),
                  box(35, 12, 6, 11), box(16, 33, 32, 19, 2)]
    yield "MULTI", [[(32, 5), (60, 19), (32, 33), (4, 19)]] + [
        [(4, y), (32, y+14), (60, y), (60, y+7), (32, y+21), (4, y+7)]
        for y in (25, 36)]
    yield "DISC", [disc(32, 32, 27), disc(32, 32, 12), disc(32, 32, 9),
                   disc(32, 32, 4), [(12, 24), (20, 14), (25, 20), (19, 27)]]
    yield "BOOK", [box(x, 12, 26, 40, 3) for x in (4, 34)] + [
        box(x, 20+i*6, 16 if i < 3 else 10, 2) for x in (9, 39) for i in range(4)]
    yield "PUZZLE", [box(10+i*15, 10+j*15, 13, 13, 2)
                     for i in range(3) for j in range(3) if i+j < 4]
    yield "TARGET", [disc(32, 32, 24), disc(32, 32, 19), disc(32, 32, 4)] + [
        shape for t in (16, 38) for shape in (box(t, 30, 10, 4), box(30, t, 4, 10))]
    yield "SHIP", [[(32, 4), (39, 26), (55, 42), (55, 49), (37, 43),
                    (32, 59), (27, 43), (9, 49), (9, 42), (25, 26)],
                   box(30, 21, 4, 14, 2)]


source = (root / "xmb.c").read_text(encoding="utf-8")
switch = source.split("static const char *xmb_texture_path(")[1].split("\n}")[0]
names = sorted(set(re.findall(r'return "([^"]+\.png)"', switch))
               - {"pointer.png", "key.png", "key-hover.png"})
# Append optional Monochrome settings artwork after the existing contours
# to preserve the order of the other drawings.
extras = sorted(set(re.findall(
    r'case XMB_TEXTURE_MONO_\w+:\s+return "([^"]+)"', switch)))
names = sorted(set(names) - set(extras))
# Include matched system and content pairs. Variants often reuse the
# same art, so store each outline once even across different systems.
playlists = {p.name for p in assets.glob("*-content.png")}
names = sorted(set(names) | playlists |
               {n[:-len("-content.png")] + ".png" for n in playlists})
paths, index, unique = [], [], {}
files = {p.name: p for p in assets.glob("*.png")}
# Match the paired name on case-sensitive filesystems too.
digital = "Microsoft - Xbox 360 (Digital).png"
if not pads_only and digital not in files:
    files[digital] = files["Microsoft - XBOX 360 (Digital).png"]


def wifi_settings(disconnect):
    """Three circular bands with a clear channel around the disconnect slash."""
    from math import asin, cos, pi, sin, sqrt

    for radius in (36, 26, 16):
        for side in ((-1, 1) if disconnect else (0,)):
            band = []
            for r, steps in ((radius, range(33)), (radius-5, range(32, -1, -1))):
                lo, hi = -0.84, 0.84
                if side:
                    # Clip each edge against x - y = 4 +/- 7.
                    cut = asin(min(1, (21 + side*7) / (r*sqrt(2)))) - pi/4
                    if side < 0:
                        hi = cut
                    else:
                        lo = cut
                for step in steps:
                    t = lo + (hi-lo)*step/32
                    band.append((32+r*sin(t), 49-r*cos(t)))
            yield band
    yield [(32+4*cos(i*pi/24), 46+4*sin(i*pi/24)) for i in range(48)]
    if disconnect:
        yield [(12, 12), (16, 8), (56, 48), (52, 52)]


def media_tab():
    # Mirror one continuous corner to keep all four edges symmetric.
    corner = (curve((128, 20), (83, 20), (56, 23), (40, 40))
              + curve((40, 40), (23, 56), (20, 83), (20, 128)))
    left = corner + [(x, 256-y) for x, y in reversed(corner)]
    return left + mirrored(left)


def music_note():
    # The stems meet both circular heads at the same chord. Follow
    # their outside edges so there is no overlap at the joints.
    return (arc(68, 196, 16, 0, 10/3, 60)
            + arc(85, 68, 9, 2, 2.91)
            + arc(177, 52, 7, 2.91, 4)
            + arc(168, 180, 16, 0, 10/3, 60)
            + arc(169, 89, 7, 0, -1.09)
            + arc(93, 103, 9, 2.91, 2))


def browser_paths(name):
    if name in ("images.png", "musics.png", "movies.png"):
        yield media_tab()

    if name == "file.png":
        yield from folded_page_paths(72, 56, 112, 144)
    elif name in ("folder.png", "menu_browser.png"):
        yield ([(64, 108)] + arc(80, 84, 16, 2, 3)
               + arc(112, 84, 16, 3, 4) + arc(176, 100, 16, 3, 4)
               + [(192, 108)])
        left = arc(56, 124, 8, 3, 1.82) + arc(73, 180, 8, 1.82, 1)
        yield left + mirrored(left)
    elif name == "zip.png":
        yield box(72, 56, 112, 144, 8)
        for y in (72, 136):
            yield box(88, y, 80, 48, 2)
            yield box(96, y+8, 64, 32, 1)
            yield box(120, y+16, 16, 8, 1)
    elif name == "image.png":
        yield box(64, 56, 128, 144, 8)
        yield box(72, 64, 112, 112, 4)
        yield arc(100, 92, 12, 0, 4, 48)[:-1]
        yield [(80, 168), (80, 148), (108, 128), (120, 140),
               (144, 116), (176, 140), (176, 168)]
    elif name in ("music.png", "musics.png"):
        yield music_note()
    elif name in ("movie.png", "menu_video.png"):
        yield box(52, 76, 152, 104, 8)
        yield box(84, 84, 88, 88, 4)
        yield [(116, 112), (148, 128), (116, 144)]
        for x in (60, 180):
            for y in range(84, 157, 24):
                yield box(x, y, 16, 16, 4)
    elif name == "disc.png":
        for radius in (96, 36, 28, 12):
            yield arc(128, 128, radius, 0, 4, max(48, radius*2))[:-1]
    elif name == "images.png":
        yield (arc(64, 88, 16, 2, 3) + arc(128, 72, 16, 2, 3)
               + arc(176, 72, 16, 3, 4) + arc(192, 88, 16, 3, 4)
               + arc(192, 168, 16, 0, 1) + arc(64, 168, 16, 1, 2))
        yield arc(72, 96, 8, 0, 4, 40)[:-1]
        for radius in (40, 24):
            yield arc(152, 128, radius, 0, 4, 96)[:-1]
    elif name == "movies.png":
        yield from playback_paths("menu_record.png")


def gear(cx, cy, radius, hole, phase):
    # Six teeth with concentric tips, roots and hub.
    outline = []
    for tooth in range(6):
        t = phase + tooth*2/3
        outline.extend(arc(cx, cy, radius, t-0.137, t+0.137, 8))
        outline.extend(arc(cx, cy, radius*0.81, t+0.177, t+2/3-0.177, 12))
    yield outline
    if hole:
        yield arc(cx, cy, hole, 0, 4, 80)[:-1]


def dashed_tab():
    # Space the dashes by distance along the curve, including corners.
    from bisect import bisect_right
    from math import hypot
    path = media_tab()
    lengths = [0]
    edges = []
    for (x, y), (u, v) in zip(path, path[1:]+path[:1]):
        length = hypot(u-x, v-y)
        if length:
            edges.append((x, y, (u-x)/length, (v-y)/length))
            lengths.append(lengths[-1]+length)

    period = lengths[-1]/24
    for i in range(24):
        left, right = [], []
        for j in range(13):
            d = (i+0.125+j/16)*period
            k = bisect_right(lengths, d)-1
            x, y, dx, dy = edges[k]
            x += dx*(d-lengths[k])
            y += dy*(d-lengths[k])
            left.append((x-4*dy, y+4*dx))
            right.append((x+4*dy, y-4*dx))
        yield left + right[::-1]


def rocket_paths():
    yield (curve((83.7, 153), (83.7, 91), (125, 64), (192, 64))
           + curve((192, 64), (187, 131), (157, 173), (103.5, 173)))
    yield arc(152.5, 99, 10, 0, 4, 48)[:-1]
    yield (curve((64, 128), (70, 113), (79, 103), (93, 99))
           + curve((93, 99), (87, 108), (84, 117), (81, 128)))
    yield (curve((128, 192), (143, 184), (152, 174), (156.5, 160))
           + curve((156.5, 160), (147, 167), (139, 171), (129, 175)))
    yield (curve((69, 187), (74, 168), (81, 160), (89, 168))
           + curve((89, 168), (97, 176), (88, 182), (69, 187)))


def navigation_paths(name):
    if name not in ("core.png", "database.png", "add.png", "menu_quickmenu.png"):
        yield media_tab()
    if name in ("retroarch.png", "menu_quickmenu.png"):
        half = [(116.3, 97.3), (103.7, 82.8), (93, 82.8), (105, 97.3),
                (78.8, 97.3), (73.3, 119), (55.3, 119), (60.7, 97.3),
                (50, 97.3), (40, 137), (69, 137), (65.4, 151.5),
                (92, 151.5), (73.2, 173.2), (89.6, 173.2), (107.5, 151.5)]
        yield half + mirrored(half)
        for x in (89, 149):
            yield box(x, 108, 18, 18)
    elif name == "settings.png":
        yield from gear(108.8, 107.2, 51.2, 27.2, 1)
        yield from gear(164.5, 167.8, 32, 15.2, 0.94)
    elif name == "history.png":
        for radius in (84, 76):
            yield arc(128, 128, radius, 0, 4, 160)[:-1]
        yield (arc(128, 64, 4, 2, 4) + [(132, 118.34)]
               + arc(160, 96, 4, 2.5, 4.5, 24)
               + arc(128, 128, 12, -0.284, 2.784, 56))
        yield arc(128, 128, 4, 0, 4, 32)[:-1]
    elif name == "favorites.png":
        yield from content_paths("favorites-content.png")
    elif name == "add.png":
        yield from dashed_tab()
        yield rounded_cross(128, 128, 48, 4, False)
    elif name == "database.png":
        # Stack three elliptical drum sections. Only the top face
        # curves upward, the others follow the preceding lower rim.
        for y in (80, 120, 160):
            top = arc(128, y, 64, 2, 4 if y == 80 else 0, 48)
            bottom = arc(128, y+16, 64, 0, 2, 48)
            offset = 0 if y == 80 else -8
            yield ([(x, y+offset+(v-y)/4) for x, v in top]
                   + [(x, y+16+(v-y-16)/4) for x, v in bottom])
    elif name == "core.png":
        yield from rocket_paths()
    elif name == "default.png":
        yield from content_paths("default-content.png")
    elif name == "netplay.png":
        yield (arc(128, 112, 64, 2.08, 3.92, 72)
               + arc(192, 120, 16, 3, 4) + arc(192, 136, 16, 0, 1)
               + [(155, 181)] + arc(148, 184, 8, -0.25, 1)
               + arc(136, 184, 8, 1, 3) + [(146, 176), (176, 146)]
               + arc(128, 112, 48, 4, 2, 64) + [(80, 152)]
               + arc(64, 136, 16, 1, 2) + arc(64, 120, 16, 2, 3))
    elif name == "lakka.png":
        yield arc(128, 84, 28, 0, 4, 72)[:-1]
        yield arc(128, 132, 28, -0.46, 2.46, 60) + arc(128, 84, 36, 1.4, 0.6)
        leaf = (arc(96, 108, 28, 1.09, 2.91, 40) + [(92, 84)]
                + arc(128, 84, 36, 2, 1.54) + arc(128, 132, 36, 2.46, 2))
        yield leaf
        yield mirrored(leaf)
        base = (arc(96, 156, 28, 2, 2.45) + arc(96, 108, 36, 1.4, 1.06)
                + arc(128, 132, 36, 1.79, 1.12) + arc(96, 156, 28, 0.27, 1)
                + [(68, 184)])
        yield base
        yield mirrored(base)
        yield [(128, 172), (136, 183)] + arc(128, 196, 8, 0, 2) + [(120, 183)]


def monitor_frame():
    return (arc(60, 68, 8, 2, 3) + arc(196, 68, 8, 3, 4)
            + arc(196, 156, 8, 0, 1) + [(136, 164), (136, 172)]
            + arc(158, 178, 6, 3, 5) + arc(98, 178, 6, 1, 3)
            + [(120, 172), (120, 164)] + arc(60, 156, 8, 1, 2))


def globe_paths():
    # Build one quadrant of the graticule. Reflect its four windows
    # to leave the meridians and parallels as continuous solid bands.
    yield arc(128, 128, 64, 0, 4, 160)[:-1]
    windows = [
        curve((133, 78), (139, 83), (145, 90), (148, 99))
        + curve((148, 99), (143, 100), (138, 101), (133, 101)),
        curve((133, 111), (140, 111), (146, 110), (151, 108))
        + curve((151, 108), (153, 113), (154, 118), (154, 123)) + [(133, 123)],
        curve((146, 78), (154, 81), (161, 85), (166, 90))
        + [(157, 95)] + curve((157, 95), (154, 88), (150, 82), (146, 78)),
        curve((161, 105), (165, 103), (169, 101), (173, 98))
        + curve((173, 98), (178, 106), (181, 114), (181.5, 123))
        + curve((164, 123), (164, 117), (163, 111), (161, 105))]
    for window in windows:
        for side in (window, mirrored(window)):
            yield side
            yield [(x, 256-y) for x, y in side]


def system_settings_paths(name):
    from math import cos, sin, pi
    if name == "menu_drivers.png":
        # Open wrench with the screwdriver split behind its handle.
        yield (curve((87, 71), (92, 66), (109, 68), (117, 76))
               + curve((117, 76), (124, 84), (129, 99), (124, 108))
               + arc(180, 180, 8, -0.5, 1.5, 32)
               + curve((108, 120), (85, 130), (62, 105), (70, 87))
               + [(83, 99), (90, 100), (100, 90), (99, 83)])
        yield arc(180, 180, 4, 0, 4, 32)[:-1]
        yield [(138, 111), (160, 89), (161, 80), (179, 70), (186, 77),
               (176, 95), (167, 96), (145, 118)]
        yield ([(107, 130), (126, 149)] + arc(87, 182, 4, 0.5, 1.5)
               + arc(74, 169, 4, 1.5, 2.5))
    elif name == "menu_latency.png":
        for radius in (64, 52):
            yield arc(127, 140, radius, 0, 4, 144)[:-1]
        yield [(88, 136), (128, 136), (154, 167), (148, 172),
               (124, 144), (88, 144)]
        yield box(112, 60, 32, 12, 4)
        button = [(81+x*0.8+y*0.6, 81.5-x*0.6+y*0.8)
                  for x, y in box(-16, -6, 32, 12, 4)]
        yield button
        yield [(254-x, y) for x, y in button]
    elif name == "menu_network.png":
        for radius in (112, 80, 48):
            # Quarter-circle tips tangent to the outer wavefront.
            inset = (radius-3)/2**0.5
            tip = arc(128-inset, 184-inset, 3, 1.5, 2.5)
            yield (tip + arc(128, 184, radius, 2.5, 3.5, 48)
                   + mirrored(tip) + arc(128, 184, radius-16, 3.5, 2.5, 48))
        yield arc(128, 184, 16, 2.5, 3.5) + [(128, 184)]
    elif name == "menu_saving.png":
        yield (arc(116, 56, 8, 2, 3) + arc(140, 56, 8, 3, 4)
               + [(148, 112), (184, 112), (128, 176), (72, 112), (108, 112)])
        yield box(52, 192, 152, 16, 8)
    elif name == "menu_updater.png":
        yield from globe_paths()
    elif name in ("menu_log.png", "menu_playlist.png"):
        yield from browser_paths("file.png")
        if name == "menu_log.png":
            yield [(96, 158), (139, 116), (152, 118), (162, 128),
                   (164, 141), (122, 184), (96, 184)]
            yield [(104, 162), (142, 124), (149, 126), (154, 131),
                   (156, 138), (118, 176), (104, 176)]
        else:
            yield (arc(113, 130, 5, 2, 3.3) + arc(146, 146.5, 5, -0.7, 0.7)
                   + arc(113, 163, 5, 0.7, 2))
    elif name == "menu_osd.png":
        yield monitor_frame()
        edge = [(80, 68), (68, 80)] + [(80 if i%2 else 68, 80+8*i)
                                      for i in range(1, 9)] + [(80, 156)]
        yield edge + mirrored(edge)
        yield [(96+x, 128+y) for x, y in
               ((-4,-12), (4,-12), (4,-4), (12,-4), (12,4), (4,4),
                (4,12), (-4,12), (-4,4), (-12,4), (-12,-4), (-4,-4))]
        for x in (116, 132):
            yield box(x, 136, 8, 4)
        for x, y in ((160, 120), (152, 128), (168, 128), (160, 136)):
            yield arc(x, y, 4, 0, 4, 24)[:-1]
    elif name == "menu_ui.png":
        yield box(64, 60, 128, 136, 16)
        yield ([(72, 99), (184, 99)] + arc(176, 180, 8, 0, 1)
               + arc(80, 180, 8, 1, 2))
        for y in (114, 142, 170):
            yield box(80, y-10, 20, 20)
            yield box(87, y-3, 6, 6)
            yield box(112, y-4, 52, 8)
    elif name == "menu_stream.png":
        yield arc(128, 128, 16, 0, 4, 64)[:-1]
        # Circular wavefronts and tangent end caps.
        for cx, radius, r, angle in ((138, 68, 6, 0.48), (132, 42, 4, 0.54)):
            dx = radius*cos(angle*pi/2)
            dy = radius*sin(angle*pi/2)
            wave = (arc(cx, 128, radius+r, -angle, angle, 48)
                    + arc(cx+dx, 128+dy, r, angle, angle+2, 20)
                    + arc(cx, 128, radius-r, angle, -angle, 48)
                    + arc(cx+dx, 128-dy, r, 2-angle, 4-angle, 20))
            yield wave
            yield mirrored(wave)


def settings_paths(name):
    from math import acos, cos, pi, sin

    if name == "menu_audio.png":
        # The settings note has thicker stems than the browser note.
        end = 4-2*acos(4/16)/pi
        yield (arc(80, 196, 16, 0, end, 64) + arc(94, 68, 10, 2, 2.91)
               + arc(185, 51, 7, 2.91, 4) + arc(176, 180, 16, 0, end, 64)
               + arc(178, 83, 2, 0, -1.09) + arc(100, 97, 4, 2.91, 2))
    elif name == "menu_mixer.png":
        # Trace each slider and thumb as one contour.
        for x, y in ((72, 160), (128, 112), (184, 136)):
            yield (arc(x, 72, 8, 2, 4) + [(x+8, y-8)]
                   + arc(x+16, y, 8, 3, 5) + [(x+8, y+8)]
                   + arc(x, 184, 8, 0, 2) + [(x-8, y+8)]
                   + arc(x-16, y, 8, 1, 3) + [(x-8, y-8)])
    elif name == "menu_power.png":
        yield [(128, 32), (128, 106), (170, 85),
               (128, 220), (128, 126), (86, 147)]
    elif name == "menu_shutdown.png":
        # Round both ends of the open ring at the same stroke width.
        y = 128-58*sin(pi/3)
        yield (arc(128, 128, 64, -2/3, 8/3, 144)
               + arc(99, y, 6, 8/3, 14/3, 20)
               + arc(128, 128, 52, 8/3, -2/3, 144)
               + arc(157, y, 6, 4/3, 10/3, 20))
        yield box(122, 48, 12, 64, 6)
    elif name == "menu_brightness.png":
        yield arc(128, 128, 35, 0, 4, 96)[:-1]
        for i in range(8):
            c, s = cos(i*pi/4), sin(i*pi/4)
            yield [(128+x*c-y*s, 128+x*s+y*c)
                   for x, y in box(48, -6, 32, 12, 3)]
    elif name == "menu_user.png":
        yield arc(128, 96, 48, 0, 4, 128)[:-1]
        collar = arc(128, 96, 64, 1.57, 0.43, 48)
        shoulder = [(64, 208)] + curve((64, 164), (64, 152), (69, 142), collar[0])
        yield shoulder + collar + mirrored(shoulder)
    elif name == "menu_privacy.png":
        half = (curve((128, 123), (115, 103), (88, 96), (53, 103))
                + curve((53, 103), (36, 106), (31, 99), (29, 89))
                + curve((29, 89), (16, 152), (79, 191), (128, 149), 48))
        yield half + mirrored(half)
        eye = (curve((57, 124), (76, 122), (94, 121), (106, 132))
               + curve((106, 132), (90, 145), (77, 154), (57, 124)))
        yield eye
        yield mirrored(eye)
    elif name == "menu_notifications.png":
        yield monitor_frame()
        yield box(60, 68, 136, 88, 4)
        yield box(68, 136, 76, 8)
    else:
        for radius in (64, 52):
            yield arc(128, 128, radius, 0, 4, 128)[:-1]
        if name == "menu_accessibility.png":
            yield arc(128, 96, 9, 0, 4, 40)[:-1]
            side = ([(128, 110)] + arc(97, 110, 5, 3.1, 1.1, 20)
                    + [(118, 119), (117, 136)] + arc(113, 162, 5, 2.2, 0.2, 20)
                    + [(128, 139)])
            yield side + mirrored(side)
        else:
            yield (curve((104, 91), (126, 77), (159, 81), (159, 108))
                   + curve((159, 108), (159, 129), (136, 132), (136, 145))
                   + [(136, 152), (120, 152), (120, 145)]
                   + curve((120, 145), (120, 125), (142, 122), (142, 108))
                   + curve((142, 108), (142, 96), (125, 99), (111, 106)))
            yield box(120, 156, 16, 16)


def stick_arrow():
    return (arc(118, 114, 2, 1, 2) + [(116, 96)]
            + arc(106, 94, 2, 1, 2.43) + arc(128, 66, 2, 2.43, 3.57)
            + arc(150, 94, 2, 3.57, 5) + [(140, 96)]
            + arc(138, 114, 2, 0, 1))


def direction_paths(control):
    # Draw Up once. Rotating the whole mask also rotates its cutouts.
    if control == "DPAD":
        arm = arc(110, 62, 10, 2, 3) + arc(146, 62, 10, 3, 4) + [(156, 100)]
        yield [point for i in range(4) for point in rotate_pad(arm, i, 256)]
        yield (arc(194, 110, 2, 3, 4) + arc(194, 146, 2, 0, 1)
               + [(148, 148)] + arc(146, 194, 2, 0, 1)
               + arc(110, 194, 2, 1, 2) + [(108, 148)]
               + arc(62, 146, 2, 1, 2) + arc(62, 110, 2, 2, 3))
    elif control == "BTN":
        for x, y in ((128, 72), (72, 128), (184, 128), (128, 184)):
            yield ellipse(x, y, 32, 32)
            if y != 72:
                yield ellipse(x, y, 24, 24, 80)
    else:
        from math import sqrt
        d = 36/sqrt(2)
        yield stick_arrow()
        yield ellipse(128, 144, 24, 24, 80)
        yield (arc(128, 152, 40, -0.5, 2.5, 80)
               + arc(128-d, 152-d, 4, 2.5, 4.5, 16)
               + arc(128, 152, 32, 2.5, -0.5, 80)
               + arc(128+d, 152-d, 4, 1.5, 3.5, 16))


def shoulder_paths(trigger):
    # Left controller profile. The unselected button has an inset.
    yield (curve((111, 43), (141, 51), (140, 51), (167, 53))
           + curve((167, 53), (166, 81), (166, 108), (167, 137))
           + curve((167, 137), (139, 135), (136, 135), (111, 123))
           + curve((111, 123), (108, 94), (108, 72), (111, 43)))
    yield (curve((86, 140), (107, 148), (145, 154), (181, 157))
           + [(183, 213)] + curve((183, 213), (137, 211), (118, 204), (81, 196))
           + curve((81, 196), (69, 184), (71, 154), (86, 140)))
    if trigger:
        yield (curve((88, 149), (114, 157), (143, 162), (173, 164))
               + [(175, 204)] + curve((175, 204), (139, 202), (111, 195), (86, 189))
               + curve((86, 189), (79, 177), (80, 161), (88, 149)))
    else:
        yield (curve((119, 54), (134, 58), (144, 59), (159, 60))
               + [(159, 128)] + curve((159, 128), (140, 127), (133, 124), (119, 118))
               + curve((119, 118), (117, 96), (117, 76), (119, 54)))


def input_paths(key):
    if key == "STCK-P":
        yield [(256-x, 192-y) for x, y in stick_arrow()]
        yield (arc(108, 143, 8, 1, 3) + arc(148, 143, 8, 3, 5)
               + [(134, 151), (134, 160)] + arc(160, 168, 8, 3, 5)
               + arc(96, 168, 8, 1, 3) + [(122, 160), (122, 151)])
    elif key.startswith(("DPAD-", "STCK-", "BTN-")):
        control, direction = key.split("-")
        for path in direction_paths(control):
            yield rotate_pad(path, "URDL".index(direction), 256)
    elif key in ("LB", "RB", "LT", "RT"):
        for path in shoulder_paths(key[1] == "T"):
            yield mirrored(path) if key[0] == "R" else path
    elif key in ("SELECT", "START"):
        for x in (64, 136):
            yield rounded_box(x, 112, x + 56, 144, 16)
        x = 144 if key == "SELECT" else 72
        yield rounded_box(x, 120, x + 40, 136, 8)
    elif key == "MOUSE":
        button = (curve((92, 112), (91, 85), (90, 73), (126, 72))
                  + arc(128, 88, 8, 2.84, 2) + arc(128, 96, 8, 2, 1.16)
                  + [(126, 113.5)])
        yield button
        yield mirrored(button)
        yield (curve((92, 116), (116, 118), (140, 118), (164, 116))
               + arc(128, 156, 36, 0, 2, 80))
    elif key == "ADC":
        top = [(48, 123)]
        for x, w in ((140, 8), (164, 16), (196, 8)):
            top.extend([(x, 123), (x, 96), (x+w, 96), (x+w, 123)])
        yield (top + [(208, 123), (208, 131)]
               + curve((131, 131), (120, 154), (110, 168), (96, 168))
               + curve((96, 168), (82, 168), (72, 154), (61, 131)) + [(48, 131)])
    elif key == "BIND_ALL":
        for i in range(3):
            yield box(88-8*i, 72+16*i, 80+16*i, 12 if i < 2 else 80)
        for radius in (32, 28):
            yield arc(128, 144, radius, 0, 4, 96)[:-1]
        yield (arc(112, 149, 3, 1.5, 3.5) + [(121, 154)]
               + arc(144, 133, 3, 2.5, 4.5) + [(121, 162)])
    elif key == "TURBO":
        # A single outer edge keeps the three stacked arrows solid.
        left = []
        for y in (72, 96, 120):
            left.extend(arc(106, y, 4, 3, 1.58))
            if y != 120:
                left.append((117, y+20))
        yield left + arc(128, 148, 4, 1.58, 0.42) + mirrored(left)
        foot = arc(92, 172, 4, 1, 3) + curve((96, 168), (104, 158), (112, 156), (128, 156))
        yield foot + mirrored(foot)
    elif key == "LGUN":
        slide = [(40, 104), (49, 85), (65, 90), (145, 89), (141, 96)]
        for x in range(147, 167, 5):
            slide.extend([(x, 87), (x+3, 87), (x-3, 96), (x-1, 96)])
        yield (slide + [(168, 86), (195, 86), (199, 82), (211, 89),
                        (217, 89), (221, 97), (215, 109)]
               + curve((215, 109), (197, 106), (190, 118), (201, 129))
               + curve((201, 129), (214, 141), (222, 155), (222, 172))
               + curve((222, 172), (211, 172), (200, 170), (188, 166))
               + [(188, 161), (170, 128), (153, 128), (157, 124), (157, 116),
                  (103, 112), (100, 107), (49, 107), (47, 104)])
        yield [(160, 116), (162, 116), (167, 125), (159, 125)]
        yield (curve((172, 120), (195, 126), (214, 145), (217, 167))
               + [(197, 164)])
        yield arc(51, 89, 1.6, 0, 4, 24)[:-1]


def action_paths(name):
    if name in ("savestate.png", "loadstate.png"):
        arrow = (arc(118, 58, 10, 2, 3) + arc(138, 58, 10, 3, 4)
                 + [(148, 112), (184, 112), (128, 176), (72, 112), (108, 112)])
        yield arrow if name == "savestate.png" else [(x, 224-y) for x, y in arrow]
        yield box(52, 192, 152, 16, 8)
    elif name == "close.png":
        yield rounded_cross(128, 128, 56*2**0.5, 8, True)
    elif name == "reload.png":
        half = (arc(128, 128, 64, 1.5, 3, 32)
                + [(128, 47), (176, 71.5), (128, 96)]
                + arc(128, 128, 48, 3, 1.5, 32))
        yield half
        yield [(256-x, 256-y) for x, y in half]
    elif name == "undo.png":
        yield (arc(128, 137, 64, -1, 2, 64)
               + [(64, 128), (81, 128)] + arc(128, 137, 47, 2, -1, 64)
               + [(128, 105), (81, 81), (128, 57)])
    elif name == "screenshot.png":
        yield (arc(68, 100, 12, 2, 3) + arc(128, 88, 16, 2, 3)
               + arc(172, 88, 16, 3, 4) + arc(188, 100, 12, 3, 4)
               + arc(186, 170, 14, 0, 1) + arc(70, 170, 14, 1, 2))
        yield arc(76, 108, 9.5, 0, 4, 48)
        for radius in (36, 21):
            yield arc(148, 136, radius, 0, 4, 80)
    elif name == "rename.png":
        yield [(60, 146), (144, 64), (164, 64), (196, 96),
               (196, 116), (110, 196), (60, 196)]
        yield ([(75, 151), (148, 80), (160, 80), (180, 100),
                (180, 112), (105, 181)]
               + curve((91, 181), (88, 173), (83, 169), (75, 166)))
    elif name in ("on.png", "off.png"):
        for r in (36, 28):
            yield arc(84, 128, r, 1, 3, 40) + arc(172, 128, r, 3, 5, 40)
        if name == "on.png":
            yield arc(172, 128, 20, 0, 4, 64)
        else:
            for r in (20, 13):
                yield arc(84, 128, r, 0, 4, 64)
    elif name == "arrow.png":
        yield (arc(140, 100, 4, 2.5, 4.5) + [(117.66, 128)]
               + arc(140, 156, 4, -0.5, 1.5) + arc(112, 128, 4, 1.5, 2.5))
    elif name == "bluetooth.png":
        # Reflect the upper ribbon around the central crossing.
        top = (arc(76.5, 99, 8, 1.38, 3.38) + [(112.5, 114)]
               + arc(120.5, 50, 8, 2, 3.38) + arc(179, 89, 8, -0.62, 0.62))
        yield top + [(135, 129)] + [(x, 258-y) for x, y in reversed(top)] + [(106, 129)]
        triangle = [(128.5, 65), (165, 89), (128.5, 114)]
        yield triangle
        yield [(x, 258-y) for x, y in triangle]


def remap_controller():
    # Keep both grips and shoulder buttons symmetric about the centre.
    half = (arc(90, 134, 42, 3, 2, 28) + arc(74, 146, 26, 2, 1, 24)
            + [(116, 172), (120, 166)])
    yield half + mirrored(half)
    shoulder = (curve((55, 102.5), (56, 94), (73, 85), (88, 85))
                + curve((88, 88), (74, 88), (62, 95), (55, 102.5)))
    yield shoulder
    yield mirrored(shoulder)
    for x in (92, 148):
        yield box(x, 85, 16, 3, 1)
    for x in (108, 132):
        yield box(x, 128, 16, 8, 4)
    for x in (108, 148):
        for r in (12, 8):
            yield arc(x, 156, r, 0, 4, 48)[:-1]
    for x, y in ((178, 114), (164, 128), (192, 128), (178, 142)):
        yield arc(x, y, 8, 0, 4, 48)[:-1]

    # Rotate one squared arm around the D-pad hub.
    arm = arc(74, 110, 2, 2, 3) + arc(82, 110, 2, 3, 4) + [(84, 120)]
    pad = []
    for _ in range(4):
        pad.extend(arm)
        arm = [(78-(y-126), 126+(x-78)) for x, y in arm]
    yield pad
    yield arc(78, 126, 6, 0, 4, 40)[:-1]


def core_option_paths(name):
    if name == "core-options.png":
        yield from rocket_paths()
        yield from gear(120, 138.5, 21, 8, 1)
    elif name == "core-disk-options.png":
        for r in (64, 24, 18.5, 8):
            yield arc(128, 128, r, 0, 4, max(48, 2*int(r)))[:-1]
    elif name == "core-infos.png":
        yield from notification_paths("menu_info.png")
    elif name == "core-cheat-options.png":
        half = (curve((128, 52), (106, 63), (64, 114), (64, 141))
                + curve((64, 141), (64, 173), (96, 173), (128, 140.5)))
        yield half + mirrored(half)
        yield [(128, 140.5), (153.6, 204), (102.4, 204)]
    elif name == "core-shader-options.png":
        # Join the eyelid and iris in one contour under even-odd fill.
        half = (curve((128, 88), (95, 88), (72, 101), (53.6, 123.2))
                + arc(60, 128, 8, 2.41, 0.41, 24)
                + curve((66.4, 132.8), (76, 121), (90, 111), (104, 106.83))
                + arc(128, 128, 32, 2.46, 1, 36))
        yield half + mirrored(half)
        yield arc(128, 128, 16, 0.16, 3.23, 64) + arc(128, 128, 6, 3, 0.46, 32)


def network_paths(name):
    if name == "menu_room.png":
        yield from globe_paths()
    elif name == "wifi.png":
        yield from system_settings_paths("menu_network.png")
    elif name == "menu_room_lan.png":
        # Separate the roof from the walls with a uniform inset.
        yield (arc(56, 128, 8, 0.54, 2.54, 24)
               + [(128, 53.5), (152, 74.83), (152, 64), (180, 64), (180, 99.72)]
               + arc(200, 128, 8, -0.54, 1.46, 24) + [(128, 74.9)])
        wall = [(128, 80), (64, 136.89), (64, 204), (112, 204), (112, 164)]
        yield wall + mirrored(wall)
    elif name == "menu_room_relay.png":
        yield box(56, 40, 144, 176, 14)
        yield box(72, 56, 112, 144)
        for y in (80, 120, 160):
            yield box(80, y-16, 96, 32, 6)
            yield box(88, y-4, 52, 8)
            yield arc(160, y, 4, 0, 4, 32)[:-1]
    elif name == "signal-transfer.png":
        # Retain the status bar's optical scale and rotate the download
        # arrow about the canvas centre to form the upload arrow.
        arrow = [(111, 160), (93, 140), (107, 140), (107, 116),
                 (115, 116), (115, 140), (129, 140)]
        for scale in (1.95, -1.95):
            yield [(128+(x-128)*scale, 128+(y-128)*scale) for x, y in arrow]


def content_paths(name):
    if name in ("add-favorite.png", "favorites-content.png"):
        # The content star stands alone without the navigation tile.
        from math import cos, sin, pi
        yield [(128+r*sin(i*pi/5), 128-r*cos(i*pi/5))
               for i in range(10) for r in [36 if i%2 else 80]]
    elif name == "achievement-list.png":
        yield from trophy_paths()
    elif name == "default-content.png":
        for path in rocket_paths():
            yield [(128+(x-128)*0.8125, 128+(y-128)*0.8125) for x, y in path]
    else:
        # Keep the lens and handle joined when inset into the folder.
        if name == "explore.png":
            yield media_tab()
            yield from browser_paths("folder.png")
        lens = arc(138, 118, 49, 1.665, 5.335, 112) + [(79, 194), (61, 178)]
        for path in (lens, arc(138, 118, 33, 0, 4, 88)[:-1]):
            if name == "explore.png":
                path = [(131.5+(x-138)*0.43, 147+(y-118)*0.43) for x, y in path]
            yield path


def apply_paths(name):
    if name == "setting.png":
        yield from gear(108.5, 107.5, 51.5, 20, 1)
    elif name == "subsetting.png":
        yield from gear(128, 128, 58, 23, 1)
    elif name == "menu_apply_cog.png":
        yield from gear(128, 128, 70, 0, 1)
    else:
        arrow = (arc(128, 128, 68, 3, 4.5, 36)
                 + [(188, 188), (134, 206), (152, 152)]
                 + arc(128, 128, 51, 0.5, -1, 36))
        yield arrow
        yield [(256-x, 256-y) for x, y in arrow]

    if name == "setting.png":
        yield from gear(164.5, 168, 32, 15, 0.94)
    elif name != "subsetting.png":
        # Cut a single check through the gear or fill the gap between arrows.
        tick = (arc(98, 137, 4, 1.5, 3.2) + [(113.5, 138)]
                + arc(157.5, 103, 4, 2.5, 4.46, 20)
                + arc(114, 154, 4, 0.46, 1.5))
        if name == "menu_apply_toggle.png":
            tick = [(128+(x-128)*0.88, 128+(y-128)*0.88) for x, y in tick]
        yield tick


def overlay_paths(name):
    if name == "menu_override.png":
        # Trace the open switch and all three terminals in one pass.
        yield ([(60, 88), (95, 88), (141.8, 56.7), (146.2, 63.3),
                (97.5, 96), (68, 96)]
               + arc(64, 188, 16, -0.839, -0.161, 16)
               + arc(128, 188, 16, 2.161, 3.839, 32)
               + arc(192, 188, 16, 2.161, 2.839, 16)
               + [(188, 96), (144, 96), (144, 88), (196, 88)]
               + arc(192, 188, 16, -0.839, 1.839, 48)
               + arc(128, 188, 16, 0.161, 1.839, 32)
               + arc(64, 188, 16, 0.161, 2.839, 48))
    else:
        half = (arc(60, 68, 8, 3, 2) + arc(60, 156, 8, 2, 1)
                + [(120, 164), (120, 172)] + arc(98, 178, 6, 3, 1, 24))
        yield half + mirrored(half)
        edge = [(80, 68)] + [(68 if i%2 else 80, 72+i*8) for i in range(11)] + [(80, 156)]
        yield edge + mirrored(edge)
        yield [(96+dx, 136+dy) for dx, dy in (
            (-4,-12), (4,-12), (4,-4), (12,-4), (12,4), (4,4),
            (4,12), (-4,12), (-4,4), (-12,4), (-12,-4), (-4,-4))]
        for x in (116, 132):
            yield box(x, 144, 8, 4)
        for x, y in ((160, 128), (152, 136), (168, 136), (160, 144)):
            yield arc(x, y, 4, 0, 4, 32)[:-1]


def reticle_paths():
    from math import asin, pi

    # Cut the four windows from a continuous rim. The outer and inner
    # arcs meet the same straight 8-unit spokes at different angles.
    outer = asin(4/56)*2/pi
    middle = asin(4/48)*2/pi
    inner = asin(4/32)*2/pi
    rim = []
    for t, (x, y) in enumerate(((192, 128), (128, 192), (64, 128), (128, 64))):
        rim.extend(arc(x, y, 4, t-1, t+1, 16))
        rim.extend(arc(128, 128, 56, t+outer, t+1-outer, 32))
        yield (arc(128, 128, 48, t+middle, t+1-middle, 32)
               + arc(128, 128, 32, t+1-inner, t+inner, 24))
    yield rim
    for radius in (24, 8):
        yield arc(128, 128, radius, 0, 4, 72)[:-1]


def ai_tile_paths():
    yield media_tab()
    # Follow the antenna, ears and face as one cutout.
    side = (arc(128, 54, 13, 3, 1.305, 32) + [(122, 86)]
            + arc(92, 114, 28, 3, 2, 24) + [(64, 116)]
            + arc(54, 124, 8, 3, 2) + arc(54, 152, 8, 2, 1)
            + [(64, 160)] + arc(92, 162, 28, 2, 1, 24))
    yield side + mirrored(side)
    for x in (103, 153):
        yield arc(x, 132, 15, 0, 4, 64)[:-1]
    yield box(102, 162, 52, 11, 5.5)


def sparkles():
    for x, y, r in ((96.5, 106, 44), (179, 90.5, 15.5), (156, 165.5, 28)):
        d = r*0.28
        yield [(x, y-r), (x+d, y-d), (x+r, y), (x+d, y+d),
               (x, y+r), (x-d, y+d), (x-r, y), (x-d, y-d)]


def vita_handheld():
    side = (arc(64, 124, 44, 3, 2, 36)
            + curve((20, 124), (20, 157), (33, 176), (68, 176)))
    yield side + mirrored(side)
    yield box(64, 88, 128, 76)
    # Rotate a single tapered directional key around the pivot.
    key = [(38, 101), (46, 101), (46, 107), (42, 111), (38, 107)]
    for _ in range(4):
        yield key
        key = [(42-(y-112), 112+(x-42)) for x, y in key]
    for x, y in ((216, 104), (208, 112), (224, 112), (216, 120)):
        yield arc(x, y, 4, 0, 4, 32)[:-1]
    yield arc(202, 98, 2, 0, 4, 24)[:-1]
    for x in (46, 210):
        yield arc(x, 138, 6, 0, 4, 40)[:-1]
    for x, r in ((44, 8), (204, 4), (216, 4)):
        yield [(u, 152+(v-152)/2) for u, v in arc(x, 152, r, 0, 4, 40)[:-1]]
    vent = (curve((40, 164), (47, 164), (54, 166), (56, 172))
            + curve((56, 172), (49, 171), (43, 169), (40, 164)))
    yield vent
    yield mirrored(vent)


def vita_card():
    side = (curve((128, 20), (90, 20), (52, 28), (52, 36))
            + [(52, 52), (56, 52), (56, 76), (52, 76)])
    yield side + [(52, 212), (72, 236), (204, 236)] + mirrored(side)
    # Recessed label with an even four-unit border.
    for d in (0, 4):
        top = curve((72+d, 52+d), (72+d, 36+d), (184-d, 36+d), (184-d, 52+d))
        yield top + [(184-d, 204-d), (72+d, 204-d)]
    yield [(114, 208), (128, 220), (142, 208), (142, 212), (128, 224), (114, 212)]


def vita_package():
    # The edge rails are separated from the label by open channels.
    yield (arc(54, 36, 16, 2, 3) + arc(202, 36, 16, 3, 4)
           + [(218, 52)] + arc(213, 58, 6, 3, 2)
           + arc(195, 224, 12, 0, 1) + arc(59, 226, 10, 1, 2)
           + arc(43, 58, 6, 0, -1) + [(38, 52)])
    yield box(66, 29, 124, 9, 4.5)
    yield box(38, 57, 6, 90)
    yield [(38, 169), (44, 169), (44, 223), (38, 214)]
    yield [(213, 57), (218, 57)] + arc(213, 231, 5, 0, 1)
    yield [(66, 198), (98, 198), (82, 217)]


def face_symbols():
    return [[(116, 102), (128, 126), (104, 126)],
                   arc(140, 114, 12, 0, 4, 56)[:-1],
                   [(140, 129), (152, 141), (140, 153), (128, 141)],
                   rounded_cross(116, 141, 12, 3, True)]


def psp_handheld():
    side = (curve((40, 72), (24, 72), (23, 75), (17, 82))
            + curve((17, 82), (0, 103), (0, 153), (17, 174))
            + curve((17, 174), (23, 181), (24, 184), (40, 184)))
    yield side + mirrored(side)
    yield box(56, 80, 144, 88, 4)
    key = arc(27, 107, 3, 2, 3) + arc(33, 107, 3, 3, 4) + [(36, 111), (31, 116), (29, 116), (24, 111)]
    for _ in range(4):
        yield key
        key = [(30-(y-120), 120+(x-30)) for x, y in key]
    for x, y in ((226, 110), (214, 122), (238, 122), (226, 134)):
        yield arc(x, y, 6, 0, 4, 36)[:-1]
    for r in (10, 6):
        yield arc(34, 158, r, 0, 4, 48)[:-1]
    for x in (72, 88):
        yield box(x, 176, 8, 4, 2)
    for x in (182, 198):
        yield arc(x, 174, 6, 0.216, 1.784, 24)


def psp_umd(name):
    yield (arc(128, 122, 96, 2, 4, 96)
           + arc(212, 190, 12, 0, 0.59)
           + curve((219.2, 199.6), (166, 240), (90, 240), (36.8, 199.6), 48)
           + arc(44, 190, 12, 1.41, 2))
    for r in (88, 80, 32, 24):
        yield arc(128, 122, r, 0, 4, max(80, 2*r))[:-1]
    if "(UMD Music)" in name:
        yield [(128+(x-118)*0.23, 122+(y-128)*0.19) for x, y in music_note()]
    elif "(UMD Video)" in name:
        yield box(116, 104, 24, 36)
        for y, h in ((104, 4), (112, 8), (124, 8), (136, 4)):
            yield box(120, y, 16, h)


def psp_memory_stick():
    # Keep the bevel stripe separate from the body at the clipped corner.
    side = [(52, 24), (56, 24), (56, 32), (52, 32),
            (52, 40), (56, 40), (56, 48), (52, 48)]
    yield (arc(56, 16, 4, 2, 3)
           + curve((152, 12), (160, 17), (176, 17), (184, 12))
           + arc(200, 16, 4, 3, 4) + list(reversed(mirrored(side)))
           + [(204, 208), (196, 208), (196, 213), (175, 236), (52, 236)]
           + list(reversed(side)))
    yield [(52, 240), (177, 240), (200, 214), (200, 212), (204, 212),
           (204, 218), (180, 244), (55, 244)]


def psp_lock(opened):
    if opened:
        yield (arc(128, 168, 19, 2, 4, 40) + arc(128, 168, 13, 4, 2, 40)
               + [(115, 182), (152, 182), (152, 212), (104, 212), (104, 182), (109, 182)])
    else:
        yield arc(128, 172, 24, 2, 4, 48) + [(152, 174), (158, 174), (158, 212),
                                            (98, 212), (98, 174), (104, 174)]
        yield arc(128, 172, 14, 2, 4, 36) + [(142, 174), (114, 174)]


def psp_paths(name):
    content = name.endswith("-content.png")
    if content:
        if "(UMD " in name or "Portable-content" in name:
            yield from psp_umd(name)
            return
        yield from psp_memory_stick()
    else:
        yield from psp_handheld()
        if "(UMD " in name:
            yield box(96, 88, 64, 68)
            for y, h in ((88, 8), (100, 20), (124, 20), (148, 8)):
                yield box(108, y, 40, h, 3)
            for x in (100, 152):
                for y in range(92, 156, 8):
                    yield box(x, y, 4, 4)
            return
        if "Portable.png" in name:
            return

    if "(DLC)" in name:
        arrow = (arc(120, 72, 8, 2, 3) + arc(136, 72, 8, 3, 4)
                 + [(144, 120), (168, 120), (128, 168), (88, 120), (112, 120)])
        for path in (arrow, box(88, 176, 80, 8, 4), rounded_cross(160, 152, 8, 4, False)):
            yield path if content else [(x/2+64, y/2+64) for x, y in path]
    elif "(PSX2PSP)" in name:
        for path in ps_one_badge():
            yield path if content else [(x/2+64, y/2+58) for x, y in path]
    else:
        locked = "(Encrypted)" in name or "(Decrypted)" in name
        scale = (1.66 if locked else 2) if content else 1
        cx = 104 if locked and not content else 128
        cy = 84 if locked and content else 126
        for path in face_symbols():
            yield [(cx+(x-128)*scale, cy+(y-127.5)*scale) for x, y in path]
        if locked:
            for path in psp_lock("(Decrypted)" in name):
                yield path if content else [(166+(x-128)*0.58, 126+(y-180)*0.58) for x, y in path]


def vita_paths(name):
    content = name.endswith("-content.png")
    plain = name in ("Sony - PlayStation Vita.png", "Sony - PlayStation Vita-content.png")
    if content:
        if plain:
            yield from vita_card()
            return
        yield from vita_package()
    else:
        yield from vita_handheld()
        if plain:
            return

    # Leave a little more space around the smaller update badge.
    if "(DLC)" in name or "(Updates)" in name:
        badge = [arc(121, 76, 7, 2, 3) + arc(135, 76, 7, 3, 4)
                 + [(142, 117), (162, 117), (128, 158), (94, 117), (114, 117)],
                 box(93, 164, 70, 12, 6), rounded_cross(166, 142, 10, 4, False)]
        scale = 1 if content else 0.5
        if "(Updates)" in name:
            scale *= 0.9
        for path in badge:
            yield [(128+(x-128)*scale, 127+(y-127)*scale) for x, y in path]
    else:
        # Keep the four face symbols aligned at both display sizes.
        for path in face_symbols():
            if content:
                path = [(128+(x-128)*2, 121+(y-127.5)*2) for x, y in path]
            yield path


def playstation_shell(model):
    # Follow the left grip from the shoulder to the centre, then
    # reflect the profile to keep both halves of the pad aligned.
    if model == 1:
        side = ([(84, 76), (78, 73), (71, 56)]
                + curve((71, 56), (60, 51), (51, 51), (39, 56))
                + [(32, 73)] + curve((32, 73), (19, 80), (12, 93), (12, 108))
                + [(15, 179)] + curve((15, 179), (16, 207), (51, 215), (64, 186))
                + [(83, 150)] + curve((83, 150), (85, 146), (88, 144), (96, 144)))
    elif model in (2, 3):
        side = (curve((89, 86), (83, 86), (85, 73), (74, 65.5))
                + curve((74, 65.5), (68, 63.5), (61, 63.5), (56, 66))
                + [(43, 88)] + curve((43, 88), (33, 95), (29, 105), (29, 118))
                + [(20, 169)] + curve((20, 169), (19, 188), (42, 200), (56, 186))
                + [(78, 158)] + curve((78, 158), (88, 174), (111, 170), (116, 152)))
    elif model == 4:
        side = (arc(96, 102, 4, 1, 2) + [(92, 70), (79, 70), (74, 64)]
                + curve((74, 64), (60, 60), (49, 61), (42, 76))
                + curve((42, 76), (32, 96), (23, 137), (20, 166))
                + curve((20, 166), (24, 187), (35, 198), (51, 193))
                + curve((51, 193), (65, 190), (68, 167), (76, 150))
                + [(80, 146)] + curve((80, 146), (88, 156), (104, 157), (112, 146)))
        yield [(96, 70), (160, 70)] + arc(156, 98, 4, 0, 1) + arc(100, 98, 4, 1, 2)
    else:
        # Separate the touchpad and grip panels with open seams.
        panel = (curve((128, 60), (91, 60), (85, 60), (87, 68))
                 + [(93, 98)] + curve((93, 98), (95, 106), (99, 108), (108, 108)))
        yield panel + mirrored(panel)
        grip = (curve((75, 59), (64, 55), (52, 59), (47, 64))
                + [(47, 68), (42, 70)]
                + curve((42, 70), (18, 115), (15, 175), (27, 194), 36)
                + curve((27, 194), (33, 204), (45, 196), (48, 183))
                + curve((48, 183), (62, 126), (68, 127), (82, 112))
                + curve((82, 112), (91, 102), (91, 101), (88, 87))
                + [(83, 64), (75, 62)])
        yield grip
        yield mirrored(grip)
        side = (curve((105, 112), (97, 112), (93, 110), (92, 106))
                + curve((92, 106), (79, 128), (70, 111), (50, 189), 32)
                + [(43, 199)] + curve((43, 199), (55, 198), (56, 197), (59, 186))
                + curve((59, 186), (73, 135), (78, 152), (94, 152)))
    yield side + mirrored(side)


def playstation_controls(model):
    # D-pad centre, face button centre, button pitch and cap radius.
    return (
        (52, 108, 204, 108, 18, 10), (62, 114, 192, 116, 16, 8),
        (62, 114, 192, 116, 16, 8), (62, 100, 196, 102, 16, 8),
        (60, 97, 196, 99, 15, 7.5))[model-1]


def playstation_stick(model):
    return (96, 148) if model <= 3 else ((96, 134) if model == 4 else (98, 129))


def playstation_dpad(model):
    dx, dy = playstation_controls(model)[:2]
    scale = 1 if model == 1 else (0.7 if model == 5 else 0.75)
    key = (arc(-6, -22, 2, 2, 3) + arc(6, -22, 2, 3, 4)
           + [(8, -12), (2, -4), (-2, -4), (-8, -12)])
    for _ in range(4):
        yield [(dx+x*scale, dy+y*scale) for x, y in key]
        key = [(-y, x) for x, y in key]


def playstation_pad(model):
    yield from playstation_shell(model)
    yield from playstation_dpad(model)
    _, _, bx, by, pitch, radius = playstation_controls(model)
    for x, y in ((0, -pitch), (pitch, 0), (0, pitch), (-pitch, 0)):
        yield arc(bx+x, by+y, radius, 0, 4, 48)[:-1]
    if model > 1:
        x, y = playstation_stick(model)
        for cx in (x, 256-x):
            yield arc(cx, y, 12, 0, 4, 56)[:-1]
    if model == 1:
        yield box(104, 124, 16, 8)
        yield [(136, 124), (152, 128), (136, 132)]
    elif model <= 3:
        yield box(104, 112, 12, 8, 1)
        yield [(140, 112), (152, 116), (140, 120)]
        yield box(124, 132, 8, 4) if model == 2 else arc(128, 138, 6, 0, 4, 32)[:-1]
    elif model == 4:
        for x in (80, 168):
            yield box(x, 74, 8, 12, 4)
        yield arc(130, 132, 6, 0, 4, 32)[:-1]
    else:
        button = [(76+x+0.24*y, 76+y) for x, y in box(-3, -5.5, 6, 11, 3)]
        yield button
        yield mirrored(button)
        yield box(121.5, 139.5, 13, 5, 2.5)


def ps_one_badge():
    # Split the panel seams where they meet the round disc lid.
    for x in (100, 152):
        for y in (76, 170):
            yield box(x, y, 4, 10)
    yield box(60, 76, 136, 104)
    yield arc(128, 128, 48, 0, 4, 112)[:-1]
    for x in (78, 178):
        yield arc(x, 156, 10, 0, 4, 40)[:-1]
    yield arc(72, 136, 6, 0, 4, 32)[:-1]


def ps_drive():
    # Recessed label and connector strip with five mounting holes.
    yield box(48, 28, 160, 216, 4)
    for x, w in ((48, 12), (64, 128), (196, 12)):
        yield box(x, 12, w, 12, 1)
    yield ([(52, 44), (68, 28), (148, 28), (176, 44), (188, 44),
            (204, 64), (204, 124)] + arc(200, 144, 8, 2.33, 1.33)
           + [(204, 156), (204, 224), (188, 240), (68, 240), (52, 228), (52, 156)]
           + arc(56, 148, 6, 1, -0.22) + [(52, 116)])
    yield (arc(68, 44, 4, 2, 3) + [(144, 40), (188, 68)]
           + arc(184, 224, 4, 0, 1) + arc(72, 224, 4, 1, 2)
           + [(68, 208), (64, 200)])
    for x, y in ((200, 36), (56, 148), (200, 144), (56, 236), (200, 236)):
        yield arc(x, y, 4, 0, 4, 32)[:-1]


def ps_developer_badge():
    bracket = [(82, 98), (108, 86), (108, 92), (90, 101),
               (108, 109), (108, 115), (82, 103)]
    yield bracket
    yield mirrored(bracket)
    yield (arc(128, 100, 13, -0.5, 1, 28) + [(119, 130), (111, 126)]
           + arc(128, 100, 13, 1.5, 3, 28)
           + [(124, 98), (128, 103), (134, 101)])


def ps_playlist_paths(name):
    content = name.endswith("-content.png")
    ps4 = "PlayStation 4" in name
    if content:
        yield from ps_drive()
    else:
        yield from playstation_pad(4 if ps4 else 3)

    def place(paths, cx, cy, scale, origin=128):
        for path in paths:
            yield [(cx+(x-128)*scale, cy+(y-origin)*scale) for x, y in path]

    if "(PS one Classics)" in name:
        yield from place(ps_one_badge(), 126, 141, 0.62) if content else place(ps_one_badge(), 128, 38, 0.5)
        return

    update = "(Updates)" in name
    unlocked = "(Decrypted)" in name
    dlc = "(DLC)" in name
    developer = "Development Kit" in name
    if update or dlc or "(Downloadable)" in name:
        arrow = (arc(116, 76, 8, 2, 3) + arc(132, 76, 8, 3, 4)
                 + [(140, 124), (164, 124), (124, 172), (84, 124), (108, 124)])
        badge = [arrow, box(84, 180, 80, 8, 4), rounded_cross(156, 156, 8, 4, False)]
        if content:
            yield from place(badge, 128, 180 if update else 134,
                             0.58 if update else (1 if dlc else 0.72))
        elif dlc:
            yield from place(badge, 130, 100, 0.19)
        else:
            yield from place(badge, 156 if update else 128, 46 if update else 43,
                             0.37 if update else 0.51)
        if not update:
            return

    if unlocked:
        if content:
            yield from place(psp_lock(True), 128, 168, 1 if developer else 0.88, 180)
        else:
            yield from place(psp_lock(True), 153, 41, 0.61, 180)
    if developer and content:
        yield from ps_developer_badge()
    elif update or unlocked:
        if content:
            yield from place(face_symbols(), 128, 98, 1.3, 127.5)
        else:
            yield from place(face_symbols(), 102, 43 if update else 39, 0.85, 127.5)
    elif content:
        yield from place(face_symbols(), 128, 140 if ps4 else 134, 1.6, 127.5)
    else:
        yield from place(face_symbols(), 128, 35 if ps4 else 41, 1 if ps4 else 1.2, 127.5)


def pocketstation_paths(content, mascot):
    # The sideways content view has a larger bezel and no keypad.
    if content:
        side = (curve((93, 48), (52, 62), (26, 99), (26, 142), 36)
                + [(26, 186), (41, 186)] + arc(46, 201, 5, 2, 1.14)
                + curve((45, 206), (71, 212), (98, 214), (128, 214)))
        tab = curve((128, 42), (116, 42), (108, 44), (99.5, 46))
        rim = (curve((128, 67), (116, 67), (103, 66), (100, 64))
               + curve((100, 64), (97, 62), (95, 55), (93, 48)))
        bezel = (curve((128, 80), (108, 80), (78, 82), (69, 86))
                 + curve((69, 86), (55, 92), (54.5, 104), (54.5, 143))
                 + curve((54.5, 143), (54.5, 199), (55, 202), (128, 202)))
        yield rim + side + mirrored(rim + side)
        tab += curve((99.5, 46), (101, 52), (102, 57), (104, 59)) + [(128, 62)]
        yield tab + mirrored(tab)
        yield bezel + mirrored(bezel)
        yield box(76, 93, 104, 99, 4)
        if mascot:
            # Preserve the original LCD pixel grid on the alternate playlist.
            for x, y, w, h in ((0,7,1,6), (17,7,1,6), (1,13,16,1),
                               (2,8,2,2), (14,8,2,2), (6,3,5,1),
                               (5,10,1,1), (6,11,2,1), (8,10,1,1),
                               (9,11,2,1), (11,10,1,1)):
                yield box(92+4*x, 115+4*y, 4*w, 4*h)
            for x, y, w, h in ((1,6,5,1), (2,3,1,2), (3,2,1,1),
                               (4,1,1,1), (5,0,1,1), (6,1,1,2)):
                block = box(92+4*x, 115+4*y, 4*w, 4*h)
                yield block
                yield mirrored(block)
        return

    tab = curve((128, 16), (119, 16), (112, 17), (108, 19)) + [(111, 28), (128, 30)]
    yield tab + mirrored(tab)
    top = (curve((128, 34), (107, 34), (107, 33), (104, 20))
           + curve((104, 20), (75, 30), (56, 55), (56, 89), 32)
           + [(56, 117), (67, 117), (67, 128)]
           + curve((67, 128), (67, 134), (111, 137), (128, 137)))
    yield top + mirrored(top)
    bezel = (curve((128, 43), (80, 43), (76, 46), (76, 86))
             + curve((76, 86), (76, 129), (76, 129), (128, 129)))
    yield bezel + mirrored(bezel)
    yield box(92, 52, 72, 69, 3)
    lower = (curve((128, 141), (101, 141), (86, 138), (68, 135))
             + arc(68, 129, 6, 1, 2) + [(62, 121), (56, 121)]
             + arc(128, 161, 72, 2, 1, 48))
    yield lower + mirrored(lower)
    for x, y, r in ((81, 169, 7), (107, 155, 7), (104, 188, 7),
                    (130, 174, 7), (176, 168, 10)):
        yield arc(x, y, r, 0, 4, 48)[:-1]
    foot = (curve((56, 185), (63, 206), (79, 222), (101, 231))
            + [(65, 224)] + arc(68, 212, 12, 1.16, 2))
    yield foot
    yield mirrored(foot)
    base = (curve((128, 237), (101, 237), (77, 232), (62, 226))
            + curve((62, 230), (77, 236), (101, 241), (128, 241)))
    yield base + mirrored(base)


def mobile_paths(content):
    if content:
        yield (arc(80, 57, 16, 2, 3) + arc(160, 57, 16, 3, 4)
               + [(176, 102), (192, 119), (192, 134), (183, 134),
                  (183, 149), (192, 157)]
               + curve((192, 192), (152, 184), (104, 184), (64, 192)))
        yield (curve((64, 200), (104, 192), (152, 192), (192, 200))
               + arc(183, 206, 9, 0, 1) + arc(73, 206, 9, 1, 2))
    else:
        side = (arc(30, 41, 11, 3, 2.2)
                + curve((19.54, 37.6), (9, 69), (9, 105), (19.54, 136.4))
                + arc(30, 133, 11, 1.8, 1))
        yield side + mirrored(side)
        yield box(47, 41, 172, 92)
        yield curve((22, 75), (29, 76), (29, 98), (22, 99))
        for y in (48, 72, 90, 109):
            skew = (87-y)*0.12
            yield [(x-abs(skew)+(v-y)*skew/40, v) for x, v in box(231, y, 4, 15, 1)]
        grip = (arc(30, 132, 18, 1, 1.7)
                + curve((14, 140), (10, 168), (11, 193), (20, 219))
                + arc(30, 215, 11, 1.76, 1))
        yield grip + mirrored(grip)
        key = arc(36, 173, 3, 2, 3) + [(42, 170), (48, 176.5), (42, 183)] + arc(36, 180, 3, 1, 2)
        for _ in range(4):
            yield key
            key = [(53.5-(y-176.5), 176.5+(x-53.5)) for x, y in key]
        for x, y in ((202, 163), (189, 177), (216, 177), (202, 191)):
            yield arc(x, y, 7, 0, 4, 40)[:-1]
        for x in (57, 181, 211):
            yield box(x, 210, 13, 7, 3.5)
        yield box(81, 177, 94, 34, 17)
        mark = (curve((108, 181), (117, 189), (117, 199), (108, 207))
                + curve((111, 208), (121, 199), (121, 189), (111, 180)))
        yield mark
        yield mirrored(mark)
    for path in face_symbols():
        cx, cy, scale = (120, 115, 1.5) if content else (133, 87, 1.2)
        yield [(cx+(x-128)*scale, cy+(y-127.5)*scale) for x, y in path]


def electronic_book_paths(content):
    if content:
        yield box(50, 28, 20, 200)
        yield ([(75, 28), (144, 28), (144, 112), (162, 95), (180, 112), (180, 28)]
               + arc(196, 38, 10, 3, 4) + arc(196, 218, 10, 0, 1) + [(75, 228)])
        return
    yield box(32, 12, 168, 232)
    yield box(51, 25, 133, 166)
    yield box(54, 177, 127, 5)
    for x in (61, 170):
        for r in (15, 7):
            yield arc(x, 222, r, 0, 4, 56)[:-1]
    for x, y in ((43, 210), (81, 233), (189, 210)):
        yield arc(x, y, 4, 0, 4, 32)[:-1]
    yield (curve((205, 12), (208, 15), (216, 16), (224, 16))
           + curve((224, 240), (216, 240), (208, 241), (205, 244)))
    yield arc(211, 135, 7, -1, 1, 24)
    yield arc(218, 156, 7, 1, 3, 24)


def sega_pad(saturn):
    if saturn:
        side = (curve((128, 68), (112, 68), (87, 56), (68, 56))
                + curve((68, 56), (40, 56), (12, 132), (12, 164), 36)
                + curve((12, 164), (12, 188), (29, 200), (48, 200))
                + curve((48, 200), (62, 200), (102, 160), (128, 160)))
        yield side + mirrored(side)
        yield [(x, 146+(y-146)/4) for x, y in arc(128, 146, 8, 0, 4, 40)[:-1]]
        buttons = ((156, 116, 8), (176, 104, 8), (196, 92, 8),
                   (164, 144, 12), (188, 124, 12), (216, 112, 12))
    else:
        # The right grip has a steeper inner slope than the left.
        yield (curve((128, 48), (73, 48), (4, 76), (4, 132), 40)
               + curve((4, 132), (4, 185), (33, 208), (52, 208), 32)
               + curve((52, 208), (74, 208), (72, 179), (92, 171))
               + curve((92, 171), (112, 162), (144, 161), (166, 172))
               + curve((166, 172), (182, 180), (176, 208), (196, 208))
               + curve((196, 208), (214, 208), (252, 186), (252, 132), 32)
               + curve((252, 132), (252, 76), (183, 48), (128, 48), 40))
        yield arc(172, 101, 4, 0.705, 2.705) + arc(188, 93, 4, 2.705, 4.705)
        buttons = ((168, 140, 12), (196, 128, 12), (224, 116, 12))
    for x, y, r in buttons:
        yield arc(x, y, r, 0, 4, 48)[:-1]

    # Rotate a flat-ended arm with rounded corners around the D-pad hub.
    cy, w = (128, 6) if saturn else (132, 8)
    arm = (arc(4-w, -16, 4, 2, 3) + arc(w-4, -16, 4, 3, 4) + [(w, -w)])
    pad = []
    for _ in range(4):
        pad.extend((60+x, cy+y) for x, y in arm)
        arm = [(-y, x) for x, y in arm]
    yield pad


def sega_early_pad(master):
    if master:
        # Split the housing along its inset panel lines.
        yield arc(16, 84, 4, 2, 3) + [(24, 80), (24, 176)] + arc(16, 172, 4, 1, 2)
        yield ([(28, 80), (116, 80)] + arc(120, 108, 4, 2, 1)
               + [(244, 112), (244, 164)] + arc(120, 168, 4, 3, 2)
               + [(116, 176), (28, 176)])
        yield [(120, 80)] + arc(240, 84, 4, 3, 4) + [(244, 108), (120, 108)]
        yield [(120, 168), (244, 168)] + arc(240, 172, 4, 0, 1) + [(120, 176)]
        yield box(196, 116, 32, 4)
        for x in (176, 212):
            yield box(x-16, 124, 32, 32)
            yield arc(x, 140, 12, 0, 4, 48)[:-1]
        cx, cy = 74, 130
        for r in (34, 10):
            yield arc(cx, cy, r, 0, 4, 80)[:-1]
    else:
        yield box(12, 80, 232, 96, 16)
        yield box(152, 92, 68, 12, 4)
        for x in (152, 196):
            yield box(x, 120, 24, 36, 12)
        cx, cy = 68, 128
        for r in (32, 8):
            yield arc(cx, cy, r, 0, 4, 80)[:-1]
    key = box(-2, -26, 4, 12) if master else box(-4, -28, 8, 16, 4)
    for _ in range(4):
        yield [(cx+x, cy+y) for x, y in key]
        key = [(-y, x) for x, y in key]
    if master:
        for x in (-1, 1):
            for y in (-1, 1):
                yield [(cx+x*u, cy+y*v) for u, v in ((18, 18), (14, 10), (10, 14))]


def sega_cartridge(system):
    if system == "Mega Drive - Genesis":
        side = (arc(28, 64, 4, 2, 3) + [(56, 60)] + arc(64, 172, 8, 2, 1))
        yield [(24, 200)] + side + mirrored(side) + [(232, 200)]
        yield [(64, 60), (192, 60)] + arc(188, 168, 4, 0, 1) + arc(68, 168, 4, 1, 2)
    elif system == "32X":
        side = (arc(32, 68, 8, 2, 3) + [(46, 60)]
                + arc(52, 67, 8, 2.54, 1.94)
                + curve((52, 152), (54, 171), (82, 172), (128, 172)))
        edge = (arc(28, 192, 4, 1, 2) + [(24, 188)]
                + arc(43, 175, 9, 0.88, -0.1) + arc(28, 76, 8, -0.1, -1))
        yield edge + side + mirrored(edge + side)
        rail = [(24, 76), (28, 76), (44, 176), (24, 180)]
        yield rail
        yield mirrored(rail)
        label = ([(58, 60), (52, 66)]
                 + curve((60, 150), (61, 164), (88, 164), (128, 164)))
        yield label + mirrored(label)
        for x in range(76, 177, 20):
            yield box(x, 180, 4, 12, 2)
    elif system == "SG-1000":
        side = [(60, 28)] + arc(56, 32, 4, 3, 2)
        for y in range(40, 104, 8):
            side += [(52, y), (48, y), (48, y+4), (52, y+4)]
        side += arc(56, 224, 4, 2, 1)
        yield side + mirrored(side) + [(196, 32), (60, 32)]
        yield box(60, 36, 136, 108, 4)
        yield box(68, 44, 120, 92, 4)
    else:
        side = arc(26, 62, 2, 3, 2)
        for y in (100, 108):
            side += [(24, y), (28, y), (28, y+4), (24, y+4)]
        side += arc(26, 194, 2, 2, 1)
        yield side + mirrored(side)
        yield box(28, 64, 200, 28, 4)
        yield box(36, 72, 184, 12, 4)


def sega_console_paths(system, content):
    if content:
        if system in ("Saturn", "Sega Saturn", "Mega-CD - Sega CD", "Sega Mega CD + Sega CD"):
            return browser_paths("disc.png")
        return sega_cartridge(system)
    if system in ("Master System - Mark III", "SG-1000"):
        return sega_early_pad(system == "Master System - Mark III")
    return sega_pad(system in ("Saturn", "Sega Saturn"))


def dreamcast_pad():
    # Build the grips and circular face together, cutting the fine seams
    # only between controls so the buttons stay solid under even-odd fill.
    grip = (curve((51, 45), (34, 49), (22, 50), (20, 54))
            + curve((20, 54), (-10, 95), (28, 244), (49, 244), 56)
            + curve((49, 244), (54, 244), (54, 231), (62, 212)))
    yield (grip + curve((62, 212), (83, 200), (166, 200), (187, 212))
           + [(249-x, y) for x, y in reversed(grip)]
           + curve((198, 45), (162, -5), (87, -5), (51, 45), 56))
    for a, b in ((-0.39, -0.13), (0.023, 0.165), (0.32, 0.91),
                 (1.07, 1.55), (1.72, 1.925), (2.25, 2.395)):
        yield arc(124.5, 95, 88, a, b, 36) + arc(124.5, 95, 85.5, b, a, 36)
    seam = curve((60, 215), (63, 193), (72, 181), (80, 171))
    for line in (seam, [(249-x, y) for x, y in seam]):
        yield line + [(x+2, y) for x, y in reversed(line)]
    yield ([(82, 18)] + arc(122, 96, 40, 2, 1, 32)
           + arc(130, 96, 40, 1, 0, 32) + [(170, 19), (167.5, 19)]
           + arc(130, 96, 37.5, 0, 1, 32) + arc(122, 96, 37.5, 1, 2, 32)
           + [(84.5, 18)])
    yield (curve((95, 60), (95, 49), (157, 49), (157, 60))
           + curve((157, 108), (157, 121), (95, 121), (95, 108)))
    yield box(100, 61, 52, 47, 2)
    for r in (22, 15.5):
        yield arc(35.5, 83, r, 0, 4, 72)[:-1]
    for x, y in ((203, 89), (183, 108), (222, 108), (202, 127)):
        yield arc(x, y, 10.3, 0, 4, 48)[:-1]
    arm = arc(-5, -17.5, 2, 2, 3) + arc(5, -17.5, 2, 3, 4) + [(7, -7)]
    pad = []
    for _ in range(4):
        pad.extend((52.5+x, 140.5+y) for x, y in arm)
        arm = [(-y, x) for x, y in arm]
    yield pad
    yield [(126, 169), (140, 192), (112, 192)]
    yield [(126, 175), (134, 189), (118, 189)]


def dreamcast_paths(content, source):
    if content:
        for r in (94, 35, 27.5, 11.5):
            yield arc(128, 128, r, 0, 4, max(64, int(2*r)))[:-1]
        yield (arc(128, 128, 38, 1.745, 0.255, 56)
               + arc(128, 128, 91, 0.749, 1.251, 36))
    else:
        for path in dreamcast_pad():
            yield [(128+(x-124.5)*0.81, 49+y*0.81) for x, y in path] if source else path
    if source:
        bracket = [(90, 25), (116, 13), (116, 18), (96, 27), (116, 35),
                   (116, 40), (90, 29)]
        for path in (bracket, mirrored(bracket), [(133, 7), (139, 7), (125, 46), (119, 46)]):
            yield [(128+(x-128)*0.8, 190+(y-27)*0.76) for x, y in path] if content else path


def vmu_wordmark():
    # Two parallel strokes per letter within the cartridge label.
    yield [(99,128),(82,128),(77,133),(77,145),(82,150),(88,150),(88,154),(77,154),
           (77,158),(92,158),(92,146),(81,146),(81,132),(99,132)]
    yield [(99,135),(84,135),(84,143),(95,143),(95,161),(77,161),(77,165),
           (94,165),(99,160),(99,144),(94,139),(88,139),(88,138),(99,138)]
    for x in (101,125):
        yield [(x+22,128),(x+5,128),(x,133),(x,160),(x+5,165),(x+22,165),
               (x+22,161),(x+4,161),(x+4,132),(x+22,132)]
    for y in (135,148):
        yield [(108,y),(123,y),(123,y+4),(112,y+4),(112,y+6),(123,y+6),
               (123,y+10),(108,y+10)]
    yield [(132,135),(147,135),(147,139),(136,139),(136,154),(140,154),
           (140,149),(138,149),(138,143),(145,143),(145,158),(132,158)]
    yield [(148,165),(158,131),(161,128),(167,128),(170,131),(181,165),
           (163,165),(163,161),(175,161),(166,132),(162,132),(152,165)]
    yield [(154,165),(164,135),(172,158),(163,158),(163,154),(167,154),(164,146),(158,165)]
    for r in (4.5, 2.5):
        yield arc(174, 126, r, 0, 4, 32)[:-1]


def vmu_paths(content, branded):
    if content:
        side = (curve((62.5, 41), (77, 35), (91, 31), (106, 29))
                + arc(128, 29, 22, 2, 1))
        bottom = curve((128, 228), (103, 228), (81, 222), (62.5, 216))
        yield bottom + side + mirrored(bottom + side)
        yield curve((111.5, 29), (119, 27), (137, 27), (144.5, 29)) + arc(128, 29, 16.5, 0, 2)
        rail = [(32, 43), (56.5, 43), (56.5, 214), (32, 203)]
        yield rail
        yield mirrored(rail)
        yield box(68, 92, 121, 102, 5)
        if branded:
            yield from vmu_wordmark()
        return
    yield (curve((85, 31), (111, 21), (145, 21), (171, 31))
           + curve((171, 50), (145, 39), (111, 39), (85, 50)))
    # Both outer buttons intersect the case edge. Follow their exposed
    # arcs in the case outline to avoid filling the gaps between rails.
    yield (curve((85, 56), (111, 44), (145, 44), (171, 56))
           + arc(167, 188, 9, -0.707, -3.293, 48)
           + curve((171, 225), (145, 236), (111, 236), (85, 225))
           + arc(99, 184, 17.5, 1.59, -1.59, 64))
    for y, start, end in ((42, 2, 4), (47, 0, 2)):
        yield arc(128, y, 14, start, end, 32) + arc(128, y, 10, end, start, 32)
    rail = [(66, 57), (80, 57), (80, 223), (66, 216)]
    for part in (rail, [(66, 51), (68, 32), (80, 32), (80, 51)]):
        yield part
        yield mirrored(part)
    yield box(90, 86, 76, 64, 3)
    for x, y, r in ((133, 172, 5), (152, 172, 5), (142, 192, 9)):
        yield arc(x, y, r, 0, 4, 48)[:-1]
    yield rounded_cross(99, 184, 9, 4, False)


def game_gear_paths(content):
    if content:
        side = (arc(56, 56, 20, 3, 2) + [(36, 112), (40, 112)]
                + arc(44, 216, 4, 2, 1))
        yield side + mirrored(side)
        for y in (56, 64):
            yield box(108, y, 84, 4)
        for x, y, w, h, r in ((52, 76, 148, 108, 20), (60, 84, 132, 92, 16)):
            yield (arc(x+r, y+r, r, 2, 3) + arc(x+w-r, y+r, r, 3, 4)
                   + arc(x+w-4, y+h-4, 4, 0, 1) + arc(x+4, y+h-4, 4, 1, 2))
        return
    half = (curve((128, 68), (95, 68), (44, 72), (23, 75))
            + curve((23, 75), (13, 76), (10, 138), (14, 167))
            + curve((14, 167), (16, 181), (72, 188), (128, 188)))
    yield half + mirrored(half)
    trim = ([(41, 73)] + curve((65, 137), (72, 155), (79, 160), (108, 160))
            + [(128, 160), (128, 157)]
            + curve((108, 157), (79, 157), (74, 152), (68, 136)) + [(44, 73)])
    yield trim
    # Break the trim around the upper button.
    yield mirrored([(51, 99)] + trim[1:-1] + [(54, 99)])
    yield [(212, 73), (215, 73), (210.5, 85), (207.5, 85)]
    yield box(84, 80, 88, 64, 2)
    yield rounded_cross(36, 116, 8, 4, False)
    for x, y in ((206, 122), (222, 110), (204, 91)):
        yield arc(x, y, 6, 0, 4, 40)[:-1]


def naomi_connector(second, inset=False):
    # The same connector appears recessed in the board and on its own.
    if second:
        yield [(12, 70), (179, 70), (179, 128), (12, 128)]
        yield [(149, 93), (154, 93), (154, 90), (159, 90), (159, 93),
               (164, 93), (164, 118), (149, 118)]
        yield ([(12, 146), (179, 146)] + arc(159, 165, 20, 0, 1, 24) + [(12, 185)])
        yield box(210, 97, 34, 89)
        yield ([(185, 70), (244, 70), (244, 90), (203, 90), (203, 185),
                (176, 185)] + arc(159, 165, 26, 0.55, 0) + [(185, 140), (12, 140),
                                                            (12, 134), (185, 134)])
        for x in (22, 233):
            for y in (81, 175):
                yield arc(x, y, 4, 0, 4, 32)[:-1]
    else:
        if not inset:
            yield (curve((97, 69), (114, 59), (142, 59), (160, 69))
               + arc(230, 77, 8, 3, 4) + arc(230, 177, 8, 0, 1)
               + curve((178, 185), (159, 185), (146, 195), (128, 195))
               + curve((128, 195), (110, 195), (97, 185), (78, 185))
               + arc(26, 177, 8, 1, 2) + [(18, 147), (40, 128), (18, 109)]
               + arc(26, 77, 8, 2, 3))
            yield [(12, 109), (34, 128), (12, 147)]
        yield box(55, 111, 144, 33)
        for x in (35, 219):
            for y in (87, 169):
                yield arc(x, y, 4, 0, 4, 32)[:-1]
        for x in (64, 93.5, 123, 152.5, 182):
            for y in (92, 156):
                yield box(x, y, 8, 8)


def naomi_paths(second, content):
    if content:
        yield from naomi_connector(second)
        return
    yield (arc(26, 46, 6, 2, 3) + [(204, 40)] + arc(124, 136, 80, 0, 1, 48)
           + arc(26, 210, 6, 1, 2))
    yield ([(213, 40)] + arc(230, 46, 6, 3, 4) + arc(230, 210, 6, 0, 1)
           + arc(130, 136, 83, 0.825, 0, 44))
    for y, w, h in ((162, 44, 11), (180, 85, 4), (188, 96, 4), (196, 96, 4), (204, 85, 4)):
        yield box(31, y, w, h)
    # The board socket frames the connector with a curved cutout.
    socket = (arc(35, 55, 5, 2, 3) + curve((89, 50), (103, 42), (121, 42), (135, 50))
              + arc(189, 55, 5, 3, 4) + arc(189, 131, 5, 0, 1)
              + curve((148, 136), (133, 136), (127, 144), (112, 144))
              + curve((112, 144), (97, 144), (87, 136), (76, 136))
              + arc(35, 131, 5, 1, 2))
    if not second:
        socket += [(30, 104), (25, 108), (25, 80), (30, 84)]
    yield socket
    if second:
        for path in naomi_connector(True):
            yield [(112+(x-128)*0.66, 93+(y-128)*0.66) for x, y in path]
    else:
        yield ([(35, 55), (89, 55)] + curve((89, 55), (103, 47), (121, 47), (135, 55))
               + [(189, 55), (189, 131), (136, 131)]
               + curve((136, 131), (121, 141), (103, 141), (88, 131))
               + [(35, 131), (35, 99), (41, 94), (35, 89)])
        for path in naomi_connector(False, inset=True):
            yield [(112+(x-128)*0.75, 94+(y-128)*0.75) for x, y in path]


def alls_paths(content):
    if not content:
        yield curve((87.5, 23), (103, 2), (153, 2), (168.5, 23)) + [(168.5, 63), (87.5, 63)]
        yield ([(87, 74), (92, 69), (164, 69), (169, 74), (169, 128)]
               + arc(178, 151, 5, -0.37, 1) + arc(78, 151, 5, 1, 2.37) + [(87, 128)])
        panel = [(80, 75), (84, 74), (84, 128)] + arc(72, 142, 3, 0.37, 2.1)
        yield panel
        yield mirrored(panel)
        yield ([(93, 88), (163, 88), (163, 128), (108, 128)]
               + curve((108, 128), (107, 145), (101, 145), (100, 128)) + [(93, 128)])
        yield [(104+x, 125.5+y*0.6) for x, y in arc(0, 0, 4, 0, 4, 32)[:-1]]
        for x in (130, 140, 150):
            yield box(x, 133, 7, 8, 2)
        yield box(87.5, 160, 81, 86)
        yield [(146, 164), (149, 164), (149, 201), (166, 201),
               (166, 204), (149, 204), (149, 241), (146, 241)]
        return

    # Outer frame, connector fingers and recessed drive label.
    frame = (arc(55, 21, 9, 3, 2) + arc(55, 235, 9, 2, 1))
    inner = (arc(55, 21, 5, 3, 2) + arc(55, 235, 5, 2, 1))
    yield frame + mirrored(frame) + [(184, 12), (184, 16)] + mirrored(inner)[::-1] + inner[::-1] + [(72, 16), (72, 12)]
    yield box(76, 12, 104, 13)
    for x in range(80, 177, 4):
        yield box(x, 15, 2, 7)
    edge = arc(61, 27, 6, 3, 2)
    for y in (41, 56, 208, 223):
        edge += [(55, y-2), (58, y), (55, y+2)]
    edge += arc(61, 229, 6, 2, 1)
    yield edge + mirrored(edge)
    for x in (64, 192):
        for y in (49, 216):
            yield arc(x, y, 4, 0, 4, 32)[:-1]
    yield box(75, 61, 106, 149, 6)
    yield box(81, 67, 94, 137, 3)


def beena_paths(content):
    if content:
        yield (arc(45, 37, 6, 2, 3) + arc(187, 61, 30, 3, 4)
               + arc(216.5, 88, 16.5, 3, 1, 32) + arc(207, 215, 10, 0, 1)
               + arc(49, 215, 10, 1, 2))
        yield box(48, 40, 140, 176, 4)
        yield box(56, 48, 124, 160, 4)
        for y in (57, 179):
            yield box(48, y, 8, 19)
        return
    handle = (curve((128, 41), (88, 41), (53, 52), (43, 65))
              + curve((43, 65), (51, 61), (65, 59), (75, 58))
              + curve((75, 58), (82, 51), (106, 49), (128, 49)))
    yield handle + mirrored(handle)
    half = (curve((128, 61), (51, 61), (33, 68), (28, 91))
            + curve((28, 91), (22, 125), (18, 148), (21, 192))
            + curve((21, 192), (22, 203), (29, 210), (37, 215))
            + [(46, 215), (48, 210)] + arc(53, 200, 11, 1.3, 3, 24))
    yield half + mirrored(half)
    yield box(47, 193, 162, 13, 6.5)
    yield curve((114, 71), (120, 69), (136, 69), (142, 71)) + arc(128, 70, 14, 0, 2)
    brow = (curve((58, 76), (108, 68), (103, 88), (128, 91))
            + curve((128, 95), (107, 95), (110, 74), (58, 76)))
    vent = (curve((51, 76), (40, 80), (32, 83), (34, 102))
            + curve((34, 102), (48, 98), (52, 94), (51, 76)))
    for path in (brow, vent, arc(44, 85, 2, 0, 4, 24)[:-1], arc(44, 185, 2, 0, 4, 24)[:-1]):
        yield path
        yield mirrored(path)


def pico_paths(content):
    if content:
        yield (arc(54, 39, 3, 2, 3) + arc(195, 49, 13, 3, 4)
               + arc(195, 193, 13, 0, 1) + [(168, 206), (168, 230), (92, 230), (92, 206)]
               + arc(64, 193, 13, 1, 2))
        yield box(60, 45, 140, 131, 4)
        yield box(68, 53, 124, 115, 4)
        for y in (62, 104, 146):
            yield box(60, y, 8, 11)
        return
    half = (curve((79, 74), (71, 40), (29, 40), (26, 70))
            + [(22, 163)] + curve((22, 163), (21, 178), (29, 186), (40, 186))
            + arc(46, 190, 6, 2, 1)
            + [(58, 196), (56, 203), (76, 203), (78, 196)])
    yield half + mirrored(half)
    yield [(70, 51), (186, 51), (173, 70.5), (83, 70.5)]
    yield [(75.5, 121), (180.5, 121), (176.5, 74), (79.5, 74)]
    yield [(94, 91), (160, 89), (161, 104), (95, 107)]
    yield [(74, 125), (182, 125)] + curve((183, 150), (165, 161), (91, 161), (73, 150))
    yield box(108, 131, 40, 10)
    yield box(48, 183, 160, 3)
    for x in (46, 210):
        yield [(x+u, 74+v*0.3) for u, v in arc(0, 0, 14, 0, 4, 64)[:-1]]
    for x, y in ((46, 74), (38, 170), (102, 190)):
        dot = arc(x, y, 2, 0, 4, 24)[:-1]
        yield dot
        yield mirrored(dot)


def neo_geo_paths(system, content):
    def circle(x, y, radius):
        return arc(x, y, radius, 0, 4, 64)[:-1]

    if system.endswith(" CD"):
        if content:
            yield from browser_paths("disc.png")
            return
        side = (curve((128, 52), (57, 52), (4, 79), (4, 128))
                + curve((4, 128), (4, 174), (40, 204), (64, 204))[1:]
                + curve((64, 204), (84, 204), (104, 196), (128, 196))[1:])
        yield side + mirrored(side)[1:-1]
        yield circle(68, 120, 24)
        yield circle(68, 120, 16)
        for x, y in ((124, 80), (156, 72)):
            yield circle(x, y, 8)
        for x, y in ((126, 126), (154, 102), (190, 94), (222, 106)):
            yield circle(x, y, 14)
    elif "Pocket" in system:
        if content:
            lip = curve((36, 44), (31, 44), (31, 68), (36, 68))
            yield lip + arc(40, 172, 4, 2, 1) + mirrored(lip + arc(40, 172, 4, 2, 1))
            yield box(36, 176, 184, 36, 4)
            yield box(52, 84, 152, 76, 4)
            yield box(60, 92, 136, 60, 4)
            yield [(112, 184), (144, 184), (128, 200)]
            return
        side = (curve((128, 60), (87, 60), (48, 61), (29, 64))
                + curve((29, 64), (23, 65), (20, 68), (20, 74))[1:]
                + curve((20, 176), (20, 183), (30, 189), (38, 190))
                + curve((38, 190), (68, 193), (96, 196), (128, 196))[1:])
        yield side + mirrored(side)[1:-1]
        screen = arc(84, 80, 4, 3, 2) + curve((80, 164), (80, 166), (105, 167), (128, 167))
        yield screen + mirrored(screen)[1:]
        yield box(32, 84, 16, 8, 4)
        yield circle(60, 88, 4)
        yield circle(50, 118, 18)
        yield circle(50, 118, 10)
        yield circle(218, 78, 6)
        for x, y in ((200, 120), (216, 104)):
            yield circle(x, y, 8)
    elif content:
        # Open vents at both edges of the cartridge and slots between ribs.
        side = arc(76, 118, 4, 1, 2) + [(72, 46), (56, 50), (20, 50)]
        for y in range(170, 210, 8):
            side += [(20, y), (44, y), (44, y+4), (20, y+4)]
        side.append((20, 210))
        yield side + mirrored(side)
        yield [(76, 46), (180, 46)] + arc(176, 114, 4, 0, 1) + arc(80, 114, 4, 1, 2)
        for y in range(170, 210, 8):
            for x in (52, 132):
                yield box(x, y, 72, 4)
    else:
        yield box(20, 60, 216, 136, 4)
        yield circle(84, 108, 28)
        yield circle(84, 108, 12)
        button = arc(114, 70, 2, 3.1, 1.1) + arc(126, 72, 2, 1.1, -0.9)
        yield button
        yield [(268-x, y) for x, y in button]
        for x, y in ((144, 132), (156, 112), (172, 96), (192, 84)):
            yield circle(x, y, 8)


def source_mark_paths(cy, scale):
    bracket = [(88, -2), (114, -14), (114, -8), (94, 0), (114, 8), (114, 14), (88, 2)]
    for shape in (bracket, mirrored(bracket), [(118, 20), (132, -20), (138, -20), (124, 20)]):
        yield [(128+(x-128)*scale, cy+y*scale) for x, y in shape]


def game_boy_paths(system, content):
    def dot(x, y, r):
        return arc(x, y, r, 0, 4, 48)[:-1]

    def pad(x, y):
        points = []
        for _ in range(4):
            points = [(b, -a) for a, b in points]
            points += [(6, -6)] + arc(12, -4, 2, 3, 4) + arc(12, 4, 2, 0, 1)
        return [(x+a, y+b) for a, b in points]

    source = system.startswith("Source Code")
    advance = "Advance" in system
    color = system.endswith("Color")
    reader = system.endswith("(e-Reader)")
    if system.endswith("(Play-Yan)"):
        if content:
            yield from sd_card_paths()
        else:
            # Hinged Advance SP with a foreshortened lower deck.
            side = (arc(75, 37, 10, 3, 2) + arc(75, 127, 10, 2, 1)
                    + [(85, 137), (85, 140)] + curve((79, 140), (72, 140), (67, 144), (65, 152))
                    + [(51, 205)] + arc(61, 226, 10, 2, 1) + [(85, 236), (85, 223)])
            yield side + mirrored(side)
            yield box(88, 226, 80, 10)
            yield box(80, 44, 96, 76, 9)
            yield [(x-(y-174)*0.08, 174+(y-174)*0.9) for x, y in pad(94, 174)]
            for x, y, r in ((146, 175, 9), (169, 168, 9), (116, 202, 6), (140, 202, 6)):
                yield [(a, y+(b-y)*0.67) for a, b in dot(x, y, r)]
        return

    if content:
        if reader:
            yield box(20, 80, 216, 96)
            for x, y, start, end in ((56, 56, 3, 4), (28, 180, 1, 0)):
                edge = arc(228, y+(8 if start == 3 else 12), 8, start, end)
                edge += [(236, 76 if start == 3 else 180)]
                yield edge + mirrored(edge)
                for col in range(22):
                    for row in (4, 12):
                        yield box(x+8*col, y+row, 4, 4)
            return
        if advance:
            side = arc(24, 68, 4, 3, 2) + [(20, 92), (24, 92)] + arc(28, 188, 4, 2, 1)
            yield side + mirrored(side)
            yield box(48, 96, 160, 80, 4)
            yield box(56, 104, 144, 64, 4)
        elif color:
            side = arc(56, 44, 12, 3, 2)
            for y in range(52, 80, 6):
                side += [(44, y-1.6)] + arc(49, y, 1.6, 3, 5) + [(44, y+1.6)]
            yield side + [(44, 224), (212, 224)] + mirrored(side)
            yield box(63, 91, 130, 114, 6)
        else:
            yield (arc(48, 36, 4, 2, 3) + arc(192, 36, 4, 3, 4)
                   + [(196, 40)] + arc(208, 44, 4, 3, 4) + [(212, 128),
                   (208, 128), (208, 224), (48, 224), (48, 128), (44, 128)])
            yield box(64, 44, 128, 32, 16)
            yield box(72, 52, 112, 16, 8)
            yield box(64, 88, 128, 112, 4)
            yield box(72, 96, 112, 96, 4)
            yield [(116, 204), (140, 204), (128, 220)]
    elif advance:
        # The reader sits above the console and shares its upper contour.
        side = (curve((128, 60), (54, 60), (68, 62), (60, 65))
                + curve((26, 69), (16, 70), (13, 79), (16, 84))
                + curve((16, 84), (10, 99), (8, 134), (8, 160))[1:]
                + curve((8, 160), (8, 172), (20, 174), (43, 182))[1:]
                + curve((43, 182), (57, 190), (87, 196), (128, 196))[1:])
        if reader:
            yield arc(108, 20, 12, 3, 2) + [(56, 16), (48, 32), (208, 32), (200, 16)] + arc(148, 20, 12, 4, 3)
            side = [(48, 40), (56, 56), (80, 72), (80, 113)] + [(x, y+52) for x, y in side if x < 80 or y > 100]
            yield side + mirrored(side)[1:]
            yield box(104, 48, 48, 64, 4)
            yield box(112, 56, 32, 24, 4)
            yield box(112, 88, 32, 16)
        else:
            yield side + mirrored(side)[1:-1]
        offset = 52 if reader else 0
        screen = (curve((128, 75), (114, 75), (94, 77), (81, 78))
                  + curve((81, 78), (72, 79), (69, 82), (69, 91))[1:]
                  + curve((65, 160), (64, 170), (69, 176), (78, 178))
                  + curve((78, 178), (95, 181.5), (111.5, 183.25), (128, 183.25))[1:])
        yield [(x, y+offset) for x, y in screen + mirrored(screen)[1:-1]]
        yield pad(38, 118+offset)
        for x, y, r in ((56, 152, 4), (56, 164, 4), (204, 84, 4), (206, 122, 6), (226, 114, 6)):
            yield dot(x, y+offset, r)
    else:
        if color:
            for y, bottom, inset, radius in ((20, 240, 64, 8), (32, 128, 72, 4)):
                side = arc(inset+radius, y+radius, radius, 3, 2)
                side += curve((inset, bottom-14), (inset, bottom-5), (102, bottom), (128, bottom))
                yield side + mirrored(side)[:-1]
            for x in (112, 132):
                yield box(x, 200, 12, 4, 2)
        else:
            yield (arc(72, 28, 8, 2, 3) + arc(184, 28, 8, 3, 4)
                   + arc(156, 200, 36, 0, 1) + arc(72, 228, 8, 1, 2))
            yield (arc(80, 36, 4, 2, 3) + arc(176, 36, 4, 3, 4)
                   + arc(156, 96, 24, 0, 1) + arc(80, 116, 4, 1, 2))
            for x in (106, 130):
                yield arc(x, 201, 1.7, 0.65, 2.65) + arc(x+10, 194, 1.7, 2.65, 4.65)
        yield pad(90, 166)
        yield dot(152, 168, 8)
        yield dot(176, 156, 8)

    if source:
        cy = 136 if content else (128 if advance else 76)
        scale = (1.28 if advance or color else 1.07) if content else (1.14 if advance else 1)
        yield from source_mark_paths(cy, scale)
    elif system.endswith("(Multiboot)"):
        for shape in (box(100, 119, 38, 38), box(106, 125, 26, 26),
                      [(118, 102), (156, 102), (156, 140), (144, 140),
                       (144, 134), (150, 134), (150, 108), (124, 108), (124, 114), (118, 114)]):
            yield [(128+(x-128)*0.91, 136+(y-129)*0.91) for x, y in shape] if content else shape
    elif system.endswith("(Video)"):
        w, h, rail, gap = (16, 24, 5, 5) if content else (32, 34, 12, 8)
        cy = 136 if content else 128
        side = [(128-w+rail, cy-h+gap), (128-w+rail, cy-h), (128-w, cy-h)]
        side += [(x, 2*cy-y) for x, y in reversed(side)]
        yield side + mirrored(side)
        for y in (-1, 1):
            yield box(128-w+rail, cy+2 if y > 0 else cy-h+gap+4, 2*(w-rail), h-gap-6, 0 if content else 4)
        if not content:
            for x in (100, 152):
                for y in range(98, 160, 8):
                    yield box(x, y, 4, 4)


def ds_paths(system, content):
    """Reuse the hardware contours, retaining variant-specific framing."""
    ds = system.endswith(" DS") or "Download Play" in system
    dsi = "DSi" in system
    new = "New Nintendo" in system
    beta = "(BETA)" in system
    download = "Download Play" in system and not beta
    large = system in ("Nintendo - Nintendo 3DS (DLC)", "Nintendo - Nintendo 3DS (Digital)")
    card = "(AR Cards)" in system
    gift = "(Pre Install)" in system
    plain = system.endswith("3DS")
    scale = 1
    cx = 128
    if beta:
        scale, cx = (0.815, 79) if content else (0.875, 84.5)
        for radius in (8, 29, 50, 71):
            wave = arc(249, 128, radius, 1.5, 2.5, 32)
            if radius > 8:
                wave += arc(249, 128, radius-10, 2.5, 1.5, 32)
            else:
                wave.append((249, 128))
            yield wave
    elif download:
        scale = 256/176
    elif large:
        scale = 256/(184 if content else 200)
    elif content and plain:
        scale = 216/184

    def place(path):
        return [(cx+(x-128)*scale, 128+(y-128)*scale) for x, y in path]

    def dot(x, y, r):
        return place(arc(x, y, r, 0, 4, 48)[:-1])

    if content and card:
        yield box(54, 10, 148, 236, 14)
        yield box(66, 29, 124, 199)
        yield [(88, 91), (110, 58), (169, 71), (169, 123), (147, 156), (88, 144)]
        yield box(92, 179, 73, 32, 16)
        yield box(96, 183, 65, 24, 12)
    elif content and gift:
        yield (arc(80, 64, 8, 2, 3) + [(144, 56), (184, 96)]
               + arc(176, 192, 8, 0, 1) + arc(80, 192, 8, 1, 2))
        yield [(136, 64), (176, 104)] + arc(144, 96, 8, 1, 2)
    elif content and download:
        yield (arc(11, 11, 11, 2, 3) + arc(245, 11, 11, 3, 4)
               + arc(245, 245, 11, 0, 1) + [(42, 256), (0, 225)])
        yield box(21, 53, 214, 182, 12)
        yield box(28, 58, 200, 172, 12)
    elif content:
        # 3DS cartridges have a projecting tab. The DS label has a bevel.
        left = 40 if ds or dsi else 36
        shell = arc(left+4, 40, 4, 2, 3)
        if ds or dsi:
            shell += arc(212, 40, 4, 3, 4)
        else:
            shell += arc(216, 40, 4, 3, 4) + arc(216, 68, 4, 0, 1) + [(212, 72)]
        shell += arc(208 if not (ds or dsi) else 212, 216, 4, 0, 1)
        yield place(shell + arc(left+24, 196, 24, 1, 2))
        for inset in (0, 8):
            x = left+16+inset
            right = left+160-inset
            bottom = 204-inset
            bevel = 20 if not inset else 16
            yield place(arc(x+4, 56+inset, 4, 2, 3)
                        + arc(right-4, 56+inset, 4, 3, 4)
                        + arc(right-4, bottom-4, 4, 0, 1)
                        + [(x+bevel, bottom), (x, bottom-bevel)])
    else:
        if ds:
            for y in (40, 136):
                yield place(box(40, y, 176, 82 if y == 40 else 80, 2))
                yield place(box(88, y+12, 80, 60))
            yield place(box(40, 122, 176, 14, 7))
            for y in (198, 206):
                yield dot(182, y, 2)
        else:
            left = 28 if new or dsi else 32
            top = 20 if not large else 28
            yield place(arc(left+12, top+12, 12, 2, 3)
                        + arc(244-left, top+12, 12, 3, 4)
                        + [(256-left, 84), (252-left, 84), (252-left, 92),
                           (256-left, 92), (256-left, 120), (left, 120),
                           (left, 92), (left+4, 92), (left+4, 84), (left, 84)])
            yield place(box(left, 120, 256-2*left, 108 if large else 116, 12))
            width = 104 if dsi else (136 if new or large else 128)
            yield place(box(128-width/2, top+14, width, 78))
            width = 112 if new or large else 104
            yield place(box(128-width/2, 144 if dsi else (138 if large else 140), width, 74 if large else 80))
            camera = 128 if dsi else top+7
            yield dot(128, camera, 4)
            if dsi or new or large:
                yield dot(138, camera, 2)
            if dsi:
                yield dot(60, 216, 4)
                yield dot(196, 208, 4)
                yield dot(196, 220, 4)
            else:
                yield dot(48 if new or large else 56, 156, 12)
                if new or large:
                    yield dot(196, 144, 4)
                    yield dot(196, 200, 4)
                    yield dot(196, 212, 4)
                    yield place(box(120, 216 if large else 224, 16, 8, 4))
                else:
                    for x in (76, 112, 148):
                        yield place(box(x, 224, 32, 8))
                    yield dot(196, 224, 4)
        x, y = (60, 168) if ds or dsi else ((48, 188) if new or large else (56, 192))
        arm = (arc(10, -2, 2, 3, 4) + arc(10, 2, 2, 0, 1)) if ds else [(12, -4), (12, 4)]
        cross = []
        for _ in range(4):
            cross = [(b, -a) for a, b in cross] + [(4, -4)] + arm
        yield place([(x+a, y+b) for a, b in cross])
        x, y = (194, 168) if ds else ((206, 166) if new or large or dsi else (202, 162))
        for dx, dy in ((12, 0), (-12, 0), (0, 12), (0, -12)):
            yield dot(x+dx, y+dy, 6)

    # Badges use the same local coordinates on screens and labels.
    cy = 128 if content else (82 if ds else 76)
    size = 1 if not content else 1.6
    if download:
        size = 0.7 if not content else 0.9
        cy = 144 if content else 78
    elif large:
        size = 1.25 if content else 0.7
    elif "(DLC)" in system:
        size = 1.9 if content else 1.05

    if "Deprecated" not in system and ("Digital" in system or "(DLC)" in system):
        cy -= 5*size

    def badge(path):
        return place([(128+x*size, cy+y*size) for x, y in path])

    if card and not content:
        yield box(108, 44, 40, 64, 4)
        yield [(115, 64), (122, 53), (141, 57), (141, 74), (134, 84), (115, 80)]
        yield box(116, 92, 24, 10, 5)
        yield box(118, 94, 20, 6, 3)
    elif gift:
        cy, size = (150, 1.18) if content else (74, 1)
        for x in (-24, 8):
            yield badge(box(x, -9, 16, 34, 3))
        yield badge(box(-4, -9, 8, 34))
        loop = (curve((0, -18), (-7, -24), (-12, -27), (-17, -23))
                + curve((-17, -23), (-23, -17), (-15, -12), (-10, -13))[1:])
        yield badge(loop + [(-x, y) for x, y in reversed(loop)][:-1])
        for sign in (-1, 1):
            yield badge([(sign*x, y) for x, y in curve((2, -16), (13, -25), (18, -19), (11, -16))])
    elif "Decrypted" in system:
        size = 2 if content else 1
        yield badge(box(-18, -1, 36, 22, 2))
        yield badge(arc(0, -10, 14, 2, 4, 32) + arc(0, -10, 8, 4, 2, 32)
                    + [(-8, -1), (-14, -1)])
    elif system.startswith("Source Code") or "Dev ROMs" in system:
        dev = "Dev ROMs" in system
        size = (1.25 if content else 1) if dev else (1.14 if content else 0.78)
        bracket = [(-40, -2), (-20, -11), (-20, -5), (-34, 0), (-20, 5), (-20, 11), (-40, 2)]
        for sign in (-1, 1):
            yield badge([(sign*x, y) for x, y in bracket])
        if dev:
            yield badge(arc(2, -7, 12, 3.5, 5.15) + [(-7, 19), (-15, 15), (-9, -1)]
                        + arc(2, -7, 12, 1.7, 3) + [(-2, -11), (0, -6), (6, -7)])
        else:
            yield badge([(-10, 20), (4, -20), (10, -20), (-4, 20)])
    elif download or "Digital" in system or "(DLC)" in system:
        deprecated = "Deprecated" in system
        if deprecated:
            size = 1.75 if content else 1
            yield badge([(-6, -30), (6, -30), (6, -10), (14, -10), (0, 6),
                         (-14, -10), (-6, -10)])
            yield badge([(x, y+14) for x, y in rounded_cross(0, 0, 12, 1.8, True)])
        elif download:
            yield badge([(-10, -22), (10, -22), (10, -2), (20, -2),
                         (0, 16), (-20, -2), (-10, -2)])
            yield badge(box(-20, 16, 40, 9, 4.5))
        else:
            yield badge(arc(-4, -21, 4, 2, 3) + arc(4, -21, 4, 3, 4)
                        + [(8, 3), (20, 3), (0, 27), (-20, 3), (-8, 3)])
            yield badge(box(-20, 31, 40, 4, 2))
            yield badge([(22, 15), (22, 11), (26, 11), (26, 15),
                         (30, 15), (30, 19), (26, 19), (26, 23), (22, 23),
                         (22, 19), (18, 19), (18, 15)])


def sd_card_paths():
    yield (arc(57, 31, 8, 2, 3) + [(179, 23), (207, 51), (207, 88),
           (198, 88), (198, 100), (205, 100)] + arc(197, 224, 8, 0, 1)
           + [(149, 232), (147, 228), (108, 228), (106, 232)]
           + arc(57, 224, 8, 1, 2) + [(49, 120), (57, 120), (57, 99),
           (49, 99), (49, 80), (57, 80), (57, 74), (49, 74)])
    yield box(67, 57, 122, 147, 9)
    yield box(75, 65, 106, 131, 4)
    yield box(78, 214, 100, 6, 3)


def wii_remote_paths(solo, solid):
    # Draw controls in the Remote's local frame before tilting the shell.
    def tilt(path):
        cx, cy = (164, 128) if solo else (183, 122)
        return [(cx+0.933*x-0.36*y, cy+0.36*x+0.933*y) for x, y in path]

    yield tilt(box(-28, -117, 56, 234, 8))
    for x, y, radius in ((-15, -106, 5.7), (0, -44, 10), (-16, -5, 5.7),
                         (0, -5, 5.7), (16, -5, 5.7), (0, 55, 7.4), (0, 75, 7.4)):
        yield tilt(arc(x, y, radius, 0, 4, 36)[:-1])
        if not solid and y != -44:
            yield tilt(arc(x, y, radius-2.2, 0, 4, 32)[:-1])
    for inset in ((0,) if solid else (0, 2)):
        cross = []
        w = 6-inset
        for _ in range(4):
            cross = [(b, -a) for a, b in cross] + [(w, -w)]
            cross += arc(13-inset, 2-w, 2, 3, 4) + arc(13-inset, w-2, 2, 0, 1)
        yield tilt([(x, y-80) for x, y in cross])
    if not solid:
        for x in (-5, 0, 5):
            for y in range(13, 39, 5):
                yield tilt(arc(x, y, 1.15, 0, 4, 12)[:-1])
        for x in range(-17, 14, 10):
            yield tilt(box(x, 91, 4, 4))
    if solo:
        return

    yield tilt(box(-10, 117, 20, 17, 4))
    # Nunchuk, with a seam between the two halves of the grip.
    yield (curve((22, 160), (33, 108), (51, 72), (80, 55))
           + [(76, 46), (89, 41), (93, 48)]
           + curve((93, 48), (114, 43), (124, 36), (126, 45))[1:]
           + curve((126, 45), (43, 76), (36, 124), (22, 160))[1:-1])
    yield arc(83, 46, 11, 2, 3.8, 24)
    yield (curve((22, 171), (34, 101), (83, 65), (127, 48))
           + curve((127, 48), (132, 59), (130, 77), (126, 90))[1:]
           + curve((126, 90), (99, 90), (95, 94), (88, 112))[1:]
           + curve((88, 112), (69, 158), (56, 169), (36, 167))[1:]
           + [(32, 175)])
    yield box(132, 55, 5, 9, 2)
    yield box(132, 71, 6, 14, 2)
    # Outline the cable loops as holes so crossings stay filled.
    yield (curve((24, 171.8), (21, 184), (21, 193), (21, 202))
           + curve((21, 202), (-9, 236), (13, 265), (40, 234))[1:]
           + curve((40, 234), (55, 247), (76, 248), (97, 235))[1:]
           + curve((97, 235), (110, 251), (120, 254), (134, 247))[1:]
           + curve((126, 242), (122, 248), (112, 246), (101, 232))
           + curve((101, 232), (140, 191), (64, 164), (26, 197))[1:]
           + curve((26, 197), (26, 186), (28, 180), (29, 173.8))[1:])
    yield (curve((22, 209), (1, 237), (15, 255), (36, 230))
           + curve((36, 230), (30, 225), (25, 217), (22, 209))[1:-1])
    yield (curve((44, 230), (69, 205), (76, 205), (94, 231))
           + curve((94, 231), (76, 241), (57, 242), (44, 230))[1:-1])
    yield (curve((26, 204), (58, 173), (132, 190), (98, 228))
           + curve((98, 228), (76, 196), (66, 202), (40, 227))[1:]
           + curve((40, 227), (33, 221), (28, 214), (26, 204))[1:-1])


def wii_paths(system, content):
    gamepad = "Wii U" in system
    digital = "(Digital)" in system
    dev = "(Dev)" in system
    seal = "(Lotcheck)" in system
    plus = "(CDN)" in system or "(Deprecated)" in system
    if content:
        if not digital:
            yield from browser_paths("disc.png")
            return
        yield from sd_card_paths()
    elif gamepad:
        yield box(20, 72, 216, 112, 16)
        yield box(68, 92, 120, 72)
        for x, y, r in ((38, 98, 10), (218, 98, 10), (128, 80, 4), (128, 174, 6),
                        (174, 174, 2), (186, 174, 2), (198, 146, 2), (198, 154, 2),
                        (200, 124, 4), (208, 116, 4), (216, 124, 4), (208, 132, 4)):
            yield arc(x, y, r, 0, 4, 40)[:-1]
        yield [(44, 112), (52, 112), (52, 120), (60, 120), (60, 128), (52, 128),
               (52, 136), (44, 136), (44, 128), (36, 128), (36, 120), (44, 120)]
    else:
        yield from wii_remote_paths(plus, digital and not plus)
        if not plus:
            return
    if not digital:
        return

    if content:
        cx, cy, scale = (128, 102, 0.83) if dev or seal else (128, 130, 1.25 if plus else 1)
    elif gamepad:
        cx, cy, scale = (91, 126, 0.75) if dev or seal else (128, 127, 0.77)
    else:
        cx, cy, scale = 54, 100, 1.5

    def arrow(path):
        return [(cx+x*scale, cy+y*scale) for x, y in path]

    if plus:
        yield arrow(arc(-4, -26, 4, 2, 3) + arc(4, -26, 4, 3, 4)
                    + [(8, -2), (20, -2), (0, 22), (-20, -2), (-8, -2)])
        yield arrow(box(-20, 26, 40, 4, 2))
        yield arrow([(14, 10), (18, 10), (18, 14), (22, 14), (22, 18), (18, 18),
                     (18, 22), (14, 22), (14, 18), (10, 18), (10, 14), (14, 14)])
    else:
        yield arrow([(-14, -34), (14, -34), (14, -6), (28, -6), (0, 22),
                     (-28, -6), (-14, -6)])
        yield arrow(box(-28, 22, 56, 13, 6.5))
    if seal:
        from math import cos, sin, pi
        cx, cy = (128, 162) if content else (154, 128)
        yield [(cx+r*sin(i*pi/15), cy-0.8*r*cos(i*pi/15))
               for i in range(30) for r in [28 if i%2 == 0 else 22]]
        for r in (18, 15, 13):
            yield [(x, cy+0.68*(y-cy)) for x, y in arc(cx, cy, r, 0, 4, 64)[:-1]]
    elif dev:
        cx, cy, scale = (128, 162, 1) if content else (150, 128, 0.8)
        bracket = [(-40, -2), (-20, -11), (-20, -5), (-34, 0), (-20, 5), (-20, 11), (-40, 2)]
        for sign in (-1, 1):
            yield arrow([(sign*x, y) for x, y in bracket])
        yield arrow(arc(2, -7, 12, 3.5, 5.15) + [(-7, 19), (-15, 15), (-9, -1)]
                    + arc(2, -7, 12, 1.7, 3) + [(-2, -11), (0, -6), (6, -7)])


def n64_media_paths(system):
    if system.endswith("64DD"):
        # Disk shell, shutter and recessed label.
        yield (arc(32, 28, 8, 2, 3) + [(44, 20), (44, 228), (212, 228),
               (212, 24), (220, 24), (224, 20)] + arc(224, 28, 8, 3, 4)
               + arc(224, 228, 8, 0, 1) + arc(32, 228, 8, 1, 2))
        yield ([(56, 20), (96, 20)] + arc(128, 60, 32, 2, 0, 48)
               + [(160, 24), (200, 24), (200, 224), (160, 224)]
               + arc(128, 204, 32, 4, 2, 48) + [(96, 224), (56, 224)])
        yield [(108, 20), (148, 20)] + arc(128, 56, 20, 0, 2, 40)
        yield [(116, 44), (128, 36), (140, 44)]
        yield arc(128, 208, 20, 2, 4, 40) + [(148, 228), (108, 228)]
        for inset in (0, 4):
            side = ([(128, 96+inset)] + arc(76, 111, 12-inset, 3, 2)
                    + arc(76, 156, 12-inset, 2, 1))
            yield side + mirrored(side)[:-1]
    elif "SmartMedia" in system:
        from math import sin, pi
        yield (arc(39, 19, 7, 2, 3) + [(197, 12), (224, 39)]
               + arc(217, 237, 7, 0, 1) + [(198, 244)] + arc(195, 186, 3, 0, -1)
               + arc(61, 186, 3, 3, 2) + [(58, 244)] + arc(39, 237, 7, 1, 2))
        yield arc(75, 199, 10, 2, 3) + arc(181, 199, 10, 3, 4) + [(191, 244), (65, 244)]
        yield box(59, 141, 77, 25, 2)
        yield arc(174, 154, 23, 0, 4, 64)[:-1]
        yield box(56, 37, 144, 88, 14)

        # The two combs follow the same wave as the centre trace.
        def wave(x):
            return 80+10*sin((x-128)*pi/70)

        trace = [(x, wave(x)-2.5) for x in range(62, 195, 2)]
        yield trace + [(x, y+5) for x, y in reversed(trace)]
        for sign in (-1, 1):
            edge = 81+sign*38
            comb = [(x, wave(x)+sign*11) for x in range(67, 190, 2)]
            for x in range(189, 66, -13):
                comb += [(x, edge), (x-5, edge)]
                if x > 72:
                    comb += [(u, wave(u)+sign*16) for u in range(x-5, x-14, -1)]
            yield comb
    else:
        side = curve((24, 82), (36, 76), (51, 71), (64, 68)) + [(64, 196), (24, 196)]
        yield side
        yield mirrored(side)
        for x, top, y, bottom, r in ((72, 60, 66, 196, 0), (80, 72, 81, 184, 8),
                                     (88, 80, 89, 176, 4)):
            side = curve((128, top), (x+5, top), (x, y-4), (x, y))
            side += arc(x+r, bottom-r, r, 2, 1) if r else [(x, bottom)]
            yield side + mirrored(side)[:-1]


def gamecube_media_paths(system):
    if "NPDP" in system:
        side = (arc(85, 12, 2, 3, 2) + arc(85, 20, 2, 2, 1)
                + arc(102, 35.5, 13.5, 3, 5, 28) + arc(66, 53, 4, 3, 2))
        for i in range(18):
            y = 68+i*8.45
            side += [(62, y-1.5)] + arc(79, y, 1.5, 3, 5, 8) + [(62, y+1.5)]
        side += arc(66, 242, 4, 2, 1)
        yield side + mirrored(side)
        for inset in (0, 4):
            yield box(89+inset, 75+inset, 33-2*inset, 33-2*inset)
        for inset in (0, 6):
            yield box(89+inset, 114+inset, 79-2*inset, 106-2*inset)
    else:
        radius = 124 if system.startswith("Non-Redump") else (96 if system.startswith("Source Code") else 64)
        for path in browser_paths("disc.png"):
            yield [(128+(x-128)*radius/96, 128+(y-128)*radius/96) for x, y in path]
        if radius == 64:
            yield arc(128, 128, 60, 0.15, 1.85, 72) + arc(128, 128, 27, 1.65, 0.35, 40)


def nintendo_controller_paths(system, content):
    cube = "GameCube" in system
    scale = 1
    if content:
        yield from (gamecube_media_paths(system) if cube else n64_media_paths(system))
    else:
        if cube:
            side = (curve((128, 44), (107, 44), (91, 47), (76, 52))
                    + curve((76, 52), (68, 51), (62, 52), (56, 56))[1:]
                    + curve((56, 56), (32, 61), (21, 78), (24, 105))[1:]
                    + curve((24, 105), (19, 145), (15, 204), (32, 211))[1:]
                    + curve((32, 211), (42, 215), (50, 206), (52, 195))[1:]
                    + curve((52, 195), (55, 174), (61, 147), (64, 142))[1:]
                    + curve((64, 142), (69, 149), (71, 168), (92, 168))[1:]
                    + curve((92, 168), (112, 168), (132, 141), (111, 120))[1:]
                    + [(108, 116)] + curve((108, 116), (114, 114), (121, 112), (128, 112))[1:])
            yield side + mirrored(side)[1:-1]
            yield arc(64, 92, 16, 0, 4, 8)[:-1]
            yield [(84, 136), (92, 136), (92, 128), (100, 128), (100, 136), (108, 136),
                   (108, 144), (100, 144), (100, 152), (92, 152), (92, 144), (84, 144)]
            button = (curve((177, 73), (181, 65), (193, 62), (198, 65))
                      + curve((198, 65), (202, 68), (200, 74), (195, 75))[1:]
                      + curve((195, 75), (185, 75), (185, 81), (180, 80))[1:]
                      + curve((180, 80), (176, 79), (175, 76), (177, 73))[1:-1])
            yield button
            yield [(288-y, x-104) for x, y in button]
            dots = [(64, 92, 12), (128, 98, 6), (168, 140, 16), (168, 140, 8),
                    (176, 108, 8), (196, 92, 12)]
        else:
            if system.endswith("64DD"):
                scale = 15/14
            side = (curve((128, 16), (104, 16), (90, 20), (84, 24))
                    + [(80, 32)] + curve((80, 32), (63, 34), (49, 38), (37, 44))[1:]
                    + [(38, 47)] + curve((38, 47), (25, 56), (20, 64), (19, 78))[1:]
                    + curve((19, 78), (8, 105), (7, 186), (34, 187))[1:]
                    + curve((34, 187), (48, 190), (58, 148), (62, 131))[1:]
                    + [(80, 135)] + curve((80, 135), (101, 138), (96, 240), (128, 240))[1:])
            cross = []
            for _ in range(4):
                cross = [(b, -a) for a, b in cross] + [(6, -6)] + arc(14, -2, 4, 3, 4) + arc(14, 2, 4, 0, 1)
            for path in (side + mirrored(side)[1:-1], arc(128, 136, 16, 0, 4, 8)[:-1],
                         [(58+x, 82+y) for x, y in cross]):
                yield [(128+(x-128)*scale, 128+(y-128)*scale) for x, y in path]
            dots = [(128, 88, 8), (128, 136, 8), (174, 90, 10), (190, 106, 10),
                    (194, 74, 6), (206, 62, 6), (218, 74, 6), (206, 86, 6)]
        for x, y, r in dots:
            yield arc(128+(x-128)*scale, 128+(y-128)*scale, r*scale, 0, 4, 48)[:-1]

    if system.startswith("Source Code"):
        y, size = (66, 1) if content else (211, 1.28)
        yield from source_mark_paths(y, size)


def family_basic_paths(system):
    if system.endswith("(Cartridge)"):
        side = arc(20, 17, 8, 3, 2) + [(12, 221), (30, 221), (30, 248)]
        yield side + mirrored(side)
        yield box(65, 48, 44, 20)
        yield box(72, 53, 19, 10)
        yield box(29, 77, 198, 95, 7)
        yield box(36, 84, 184, 81, 7)
    elif system.endswith("(Tapes)"):
        side = (arc(28, 68, 8, 3, 2) + arc(28, 188, 8, 2, 1)
                + [(52, 196)] + arc(64, 176, 8, 2.12, 3))
        yield side + mirrored(side)
        side = [(56, 196)] + arc(64, 176, 4, 2.12, 3)
        yield side + mirrored(side)
        for x in (26, 230):
            for y in (66, 190):
                yield arc(x, y, 2, 0, 4, 16)[:-1]
        if system == "BBC Micro (Tapes)":
            for inset in (0, 4):
                side = ([(48+inset, 72+inset), (32+inset, 88+inset)]
                        + arc(40, 144, 8-inset, 2, 1))
                yield side + mirrored(side)
            yield box(64, 96, 128, 40, 20)
            yield box(68, 100, 120, 32, 16)
        else:
            yield box(32, 72, 192, 80, 8)
            yield box(36, 76, 184, 72, 4)
            yield box(64, 96, 128, 40)
            yield box(68, 100, 120, 32)
        yield box(104, 104, 48, 24, 4)
        for x in (84, 172):
            yield arc(x, 116, 12, 0, 4, 48)[:-1]
        for x, y in ((76, 188), (96, 184), (128, 180), (160, 184), (180, 188)):
            yield arc(x, y, 4, 0, 4, 24)[:-1]
    else:
        # Vent slots bridge the rim and the recessed keyboard.
        yield box(8, 65, 240, 126, 4)
        yield box(15, 72, 226, 94, 4)
        yield box(79, 172, 98, 10)
        for start in (49, 167):
            for i in range(10):
                yield box(start+4*i, 65, 2, 7)
        for row, (x, count, width) in enumerate(((31, 6, 21), (37, 11, 9),
                (31, 10, 9), (34, 11, 9), (51, 8, 9))):
            for col in range(count):
                yield box(x+(width+3.5)*col, 87+12*row, width, 8.5, 0.8)
        for x, y in ((153, 111), (27, 135), (150, 135), (195, 117),
                     (183, 129), (208, 129), (195, 141)):
            yield box(x, y, 21, 8.5, 0.8)
        for x in (190, 202, 214):
            yield box(x, 105, 9, 8.5, 0.8)
        yield box(52, 147, 9, 9)
        yield box(64, 147, 70, 9)


def famicom_media_paths(system):
    if system.endswith("Disk System"):
        side = (arc(48, 28, 4, 3, 2) + arc(48, 220, 4, 2, 1))
        yield ([(112, 24), (108, 28), (68, 28), (64, 24)] + side
               + mirrored(side) + [(192, 24), (188, 28), (148, 28), (144, 24)])
        yield box(120, 32, 16, 60)
        for r in (20, 16, 8):
            yield arc(128, 116, r, 0, 4, 56)[:-1]
        yield box(68, 148, 120, 52, 4)
        yield box(76, 156, 104, 36, 4)
    elif system.endswith("Network System"):
        yield box(59, 28, 138, 201, 7)
        for inset in (0, 4):
            side = (curve((128, 36+inset), (123, 36+inset), (120, 37+inset), (116, 39+inset))
                    + arc(96+inset, 53, 4-inset*0.8, 2.25, 1))
            yield side + mirrored(side)[:-1]
        yield (curve((70, 205), (145, 205), (155, 208), (174, 195))
               + [(176, 198), (168, 204), (180, 200), (181, 203), (177, 206),
                  (186, 204), (186, 207), (173, 211), (172, 208), (176, 205),
                  (164, 211), (163, 208), (166, 205)]
               + curve((166, 205), (155, 210), (147, 209), (70, 209))[1:])
    elif system.endswith("Family Computer"):
        side = arc(48, 76, 4, 3, 2) + arc(48, 168, 4, 2, 1) + [(56, 172)] + arc(60, 180, 4, 2, 1)
        yield side + mirrored(side)
        yield box(56, 86, 144, 70, 6)
        yield box(64, 94, 128, 54, 4)
    elif system.endswith("Satellaview"):
        side = arc(42, 38, 2, 3, 2)
        for y in range(48, 73, 8):
            side += [(40, y-2)] + arc(42, y, 2, 3, 5, 8) + [(40, y+2)]
        side += arc(42, 218, 2, 2, 1) + arc(68, 216, 4, 1, 0) + arc(76, 216, 4, 2, 1)
        side += [(84, 220)] + arc(90, 178, 6, 2, 3)
        yield side + mirrored(side)
        yield box(88, 176, 80, 44, 2)
        yield box(56, 96, 144, 60, 6)
        yield box(64, 104, 128, 44, 4)
        for x in (52, 204):
            for y in (84, 208):
                yield arc(x, y, 4, 0, 4, 24)[:-1]
        # Cut the two sides of the upper label out of the shell.
        side = [(84, 36)] + curve((84, 69), (99, 75), (112, 79), (128, 79))
        yield side + mirrored(side)[1:]
        side = [(88, 36)] + curve((88, 66), (102, 72), (114, 75), (128, 75))
        yield side + mirrored(side)[1:]
    elif system.endswith("Sufami Turbo"):
        for x in (46, 136):
            yield arc(x+4, 43, 4, 2, 3) + arc(x+70, 43, 4, 3, 4) + [(x+74, 99), (x, 99)]
            yield box(x+7, 50, 60, 44, 3)
            yield box(x+10, 54, 54, 36, 3)
        side = ([(128, 80), (123, 80), (123, 102), (46, 102)]
                + curve((46, 102), (46, 108), (90, 113), (128, 113))[1:])
        yield side + mirrored(side)[1:-1]
        side = ([(43, 76)] + curve((43, 103), (43, 111), (90, 116), (128, 116)))
        side = ([(29, 156)] + curve((29, 156), (29, 146), (13, 135), (17, 124))[1:]
                + [(31, 76)] + side)
        yield side + mirrored(side)[1:]
        yield box(80, 126, 96, 24, 5)
        yield box(46, 159, 164, 58, 2)
        yield box(75, 174, 31, 11, 3)
        yield box(111, 174, 37, 11)
        yield box(153, 174, 31, 11, 3)
    elif "Super Nintendo" in system:
        side = arc(27, 59, 3, 3, 2)
        for y in range(72, 97, 8):
            side += [(24, y-2)] + arc(26, y, 2, 3, 5, 8) + [(24, y+2)]
        side += arc(27, 197, 3, 2, 1) + arc(56, 196, 4, 1, 0) + arc(64, 196, 4, 2, 1)
        yield ([(64, 56)] + arc(64, 60, 4, 3, 2) + arc(56, 60, 4, 0, -1)
               + side + mirrored(side) + arc(200, 60, 4, 3, 2) + arc(192, 60, 4, 0, -1))
        yield box(44, 64, 168, 60, 6)
        yield box(52, 72, 152, 44, 4)
        yield box(72, 144, 112, 8, 3)
        for x in (40, 216):
            yield arc(x, 188, 4, 0, 4, 24)[:-1]
    else:
        side = ([(60, 32), (60, 36), (52, 36), (52, 32)] + arc(48, 36, 4, 3, 2)
                + arc(48, 184, 4, 2, 1) + [(56, 188)] + arc(60, 220, 4, 2, 1))
        yield side + mirrored(side)
        yield box(112, 40, 76, 120, 8)
        yield box(120, 48, 60, 104, 4)
        yield [(116, 172), (140, 172), (128, 192)]


def nes_paths(system, content):
    source = system.startswith("Source Code")
    snes = "Super Nintendo" in system or system.endswith(("Satellaview", "Sufami Turbo"))
    family = "Family Computer" in system
    if content:
        for path in famicom_media_paths(system):
            if source and not snes:
                path = [(128+(x-128)*0.8, 224+(y-224)*0.8) for x, y in path]
            yield path
    elif snes:
        side = ([(94, 72)] + arc(90, 72, 4, 4, 3) + [(56, 68), (30, 81), (29, 86)]
                + curve((29, 86), (13, 97), (4, 113), (4, 132))[1:]
                + curve((4, 132), (4, 179), (57, 204), (95, 176))[1:])
        yield side + mirrored(side)
        cross = []
        for _ in range(4):
            cross = [(b, -a) for a, b in cross] + [(8, -8)] + arc(16, -4, 4, 3, 4) + arc(16, 4, 4, 0, 1)
        yield [(52+x, 132+y) for x, y in cross]
        for x in (110, 134):
            yield arc(x, 144, 4, 0.625, 2.625) + arc(x+12, 136, 4, 2.625, 4.625)
        for x, y in ((174, 130), (198, 110), (198, 150), (222, 130)):
            yield arc(x, y, 10, 0, 4, 40)[:-1]
    else:
        if family:
            yield (arc(20, 84, 8, 3, 2) + [(12, 88), (16, 92), (16, 116), (12, 120)]
                   + arc(20, 172, 8, 2, 1) + arc(236, 172, 8, 1, 0) + arc(236, 84, 8, 0, -1))
            yield (arc(24, 88, 4, 2, 3) + arc(100, 88, 4, 3, 4) + arc(108, 120, 4, 2, 1)
                   + arc(232, 128, 4, 3, 4) + arc(232, 168, 4, 0, 1) + arc(24, 168, 4, 1, 2))
            yield box(88, 140, 60, 24, 12)
        else:
            yield box(12, 76, 232, 104, 4)
            side = (arc(100, 84, 4, 1, 2) + arc(24, 88, 4, 3, 2)
                    + arc(24, 168, 4, 2, 1) + [(96, 172)] + arc(100, 164, 4, 2, 3))
            yield (side + arc(152, 164, 4, 3, 4) + [(156, 172)] + arc(232, 168, 4, 1, 0)
                   + arc(232, 88, 4, 0, -1) + arc(152, 84, 4, 0, 1))
            for y, h in ((92, 16), (112, 16), (132, 24)):
                yield box(96, y, 60, h, 4)
        for x in (176, 208):
            if family:
                yield arc(x, 152, 12, 0, 4, 40)[:-1]
            else:
                yield box(x-12, 132, 24, 24, 4)
            yield arc(x, 152 if family else 144, 8, 0, 4, 32)[:-1]
        for x in (96, 124) if family else (104, 128):
            yield box(x, 148 if family else 140, 16 if family else 20, 8, 4 if family else 2)
        for inset in (0, 4):
            cross = []
            for _ in range(4):
                cross = [(b, -a) for a, b in cross] + [(10-inset, inset-10)]
                cross += (arc(18, -6, 4, 3, 4) + arc(18, 6, 4, 0, 1)
                          if not inset else [(18, -6), (18, 6)])
            yield [(50+x, (142 if family else 136)+y) for x, y in cross]
    if source:
        cy = 94 if content and snes else (34 if content else 38)
        scale = 0.85 if content and snes else 1.28
        yield from source_mark_paths(cy, scale)


def folded_page_paths(x, y, w, h):
    yield (arc(x+8, y+8, 8, 2, 3) + [(x+w-40, y), (x+w, y+40)]
           + arc(x+w-8, y+h-8, 8, 0, 1) + arc(x+8, y+h-8, 8, 1, 2))
    yield [(x+w-48, y+8), (x+w-8, y+48)] + arc(x+w-40, y+40, 8, 1, 2)


def triforce_paths(content):
    if content:
        side = ([(52, 76), (52, 88), (47, 88)] + arc(41, 91, 6, 0, 2, 24)
                + [(35, 88), (31, 88), (31, 76), (21, 76), (12, 85), (12, 171),
                   (21, 180), (47, 180), (47, 168), (52, 168)]
                + arc(58, 165, 6, 2, 4, 24) + [(64, 168), (68, 168), (68, 180)])
        yield side + mirrored(side)
        for x in (41, 215):
            yield arc(x, 91, 3.5, 0, 4, 24)[:-1]
        for x in (58, 198):
            yield arc(x, 165, 3.5, 0, 4, 24)[:-1]
        for x in (16, 237):
            yield box(x, 120, 3, 17)
        yield box(24, 102, 208, 54, 5)
        yield box(28, 106, 200, 46, 1)
        yield box(120, 173, 16, 4)
    else:
        yield box(84, 20, 88, 16)
        side = [(84, 40), (92, 68), (92, 107), (84, 123)] + arc(88, 136, 4, 2, 1)
        yield side + mirrored(side)
        yield box(100, 48, 56, 48)
        for x in (98, 135):
            yield arc(x, 107, 3.5, 2, 4) + arc(x, 116, 1.6, 0, 2)
            for y in (113, 118):
                for i in range(3):
                    yield box(x+5+7*i-(y-113)*0.4, y-1.5, 5, 3, 1.5)
        yield box(88, 144, 80, 96)
        yield box(112, 152, 32, 32, 7)
        yield box(116, 156, 24, 24, 3)
        for x in (120, 132):
            for y in (160, 172):
                yield box(x, y, 4, 4)


def amiibo_paths(content):
    if content:
        for r in (90, 87, 76):
            yield arc(128, 128, r, 0, 4, 120)[:-1]
    scale = 0.535 if content else 1

    def place(path):
        return [(128+(x-128)*scale, 128+(y-128)*scale) for x, y in path]

    for angle in (-0.32, 0, 0.32):
        ray = arc(128, 128, 108, angle-0.08, angle+0.08)
        ray += arc(128, 128, 76, angle+0.08, angle-0.08)
        yield place(ray)
        yield place(mirrored(ray))
    yield place(curve((147, 171), (147, 130), (150, 109), (126, 109))
                + curve((126, 109), (98, 109), (100, 157), (139, 146))[1:]
                + [(139, 169)] + curve((139, 169), (116, 184), (78, 162), (78, 128))[1:]
                + curve((78, 128), (78, 68), (175, 68), (175, 128))[1:] + [(175, 171)])


def virtual_boy_paths(content):
    if content:
        side = arc(48, 52, 12, 3, 2) + arc(40, 188, 4, 2, 1) + arc(40, 196, 4, 3, 2) + arc(48, 204, 12, 2, 1)
        yield side + mirrored(side)
        yield box(64, 56, 128, 112, 5)
        yield box(72, 64, 112, 96, 4)
        yield [(120, 172), (136, 172), (128, 188)]
        return
    side = ([(128, 76)] + arc(126, 68, 8, 1, 2)
            + curve((118, 68), (108, 68), (91, 49), (65, 48))[1:]
            + curve((65, 48), (41, 47), (28, 73), (40, 92))[1:]
            + curve((40, 92), (51, 112), (24, 119), (24, 168))[1:]
            + curve((24, 168), (24, 200), (32, 208), (44, 208))[1:]
            + curve((44, 208), (63, 208), (55, 190), (65, 132))[1:]
            + curve((65, 132), (67, 120), (71, 116), (82, 116))[1:]
            + [(92, 116)] + arc(96, 144, 4, 2, 1))
    yield side + mirrored(side)[1:]
    for x in (64, 192):
        pad = []
        for _ in range(4):
            pad = [(b, -a) for a, b in pad] + [(4, -4)] + arc(10, -2, 2, 3, 4) + arc(10, 2, 2, 0, 1)
        yield [(x+a, 72+b) for a, b in pad]
    for x, y in ((86, 82), (102, 90), (154, 90), (170, 82)):
        yield arc(x, y, 6, 0, 4, 32)[:-1]


def pokemon_mini_paths(content):
    if content:
        side = (curve((128, 49), (100, 49), (71, 52), (55, 53))
                + curve((55, 53), (44, 53), (44, 61), (44, 72))[1:]
                + [(44, 102), (48, 102), (48, 180)]
                + curve((48, 180), (48, 193), (85, 207), (128, 207))[1:])
        yield side + mirrored(side)[1:-1]

        for x, y, bottom in ((64, 107, 178), (72, 116, 168)):
            side = [(x, y)] + curve((x, bottom-18), (x, bottom-10), (94, bottom), (128, bottom))
            yield side + mirrored(side)[1:]
        yield curve((73, 95), (92, 77), (164, 77), (183, 95))
        yield [(115, 189), (141, 189), (128, 202)]
        return
    yield (curve((45, 59), (49, 12), (66, 14), (128, 14))
           + curve((128, 14), (191, 14), (203, 11), (211, 76))[1:]
           + curve((211, 76), (216, 112), (218, 183), (215, 222))[1:]
           + curve((215, 222), (214, 237), (200, 246), (186, 241))[1:]
           + curve((186, 241), (136, 223), (155, 227), (98, 224))[1:]
           + curve((98, 224), (46, 222), (40, 211), (38, 187))[1:]
           + curve((38, 187), (36, 149), (40, 102), (45, 59))[1:-1])
    yield curve((206, 35), (219, 35), (222, 69), (219, 83)) + [(217, 83)]
    yield [(126+68*x, 94+52*y) for x, y in arc(0, 0, 1, 0, 4, 80)[:-1]]
    half = curve((126, 63), (103, 63), (87, 64), (84, 67))
    half += curve((84, 67), (79, 71), (79, 117), (84, 122))[1:]
    half += curve((84, 122), (87, 125), (103, 126), (126, 126))[1:]
    yield half + [(252-x, y) for x, y in reversed(half)][1:-1]
    for x, y, r in ((82, 178, 28), (82, 178, 6), (127, 174, 6), (127, 201, 4),
                    (188, 163, 12), (158, 188, 12)):
        yield arc(x, y, r, 0, 4, 48)[:-1]
    pad = []
    for _ in range(4):
        pad = [(b, -a) for a, b in pad] + [(9, -9), (23, -9), (24, 0), (23, 9)]
    yield [(82+x, 178+y) for x, y in pad]
    arrow = [(11, -5), (21, 0), (11, 5)]
    for _ in range(4):
        yield [(82+x, 178+y) for x, y in arrow]
        arrow = [(-y, x) for x, y in arrow]


def game_watch_paths(content):
    if not content:
        yield box(12, 56, 232, 144, 4)
        yield box(68, 76, 120, 96, 4)
        for x in (44, 212):
            yield arc(x, 164, 8, 0, 4, 40)[:-1]
        for x in (132, 152, 172):
            yield box(x, 180, 16, 8, 4)
        return
    side = (curve((130, 31), (46, 31), (31, 46), (31, 130))
            + curve((31, 130), (31, 214), (46, 229), (130, 229))[1:])
    yield side + [(260-x, y) for x, y in reversed(side)][1:-1]
    # The figure divides the dial into separate openings.
    yield outline((75, 77), (124, 26, 226, 64, 204, 148), (201, 153),
                  (196, 159, 181, 149, 179, 147), (177, 139),
                  (184, 141, 197, 149, 200, 139), (201, 124, 181, 117, 171, 132), (135, 130), (132, 128),
                  (146, 129, 173, 125, 145, 118), (145, 107, 157, 105, 166, 114),
                  (168, 111), (201, 117, 192, 83, 171, 92),
                  (161, 67, 132, 61, 119, 77), (105, 93, 109, 112, 122, 123),
                  (118, 127, 97, 111, 93, 104), (95, 92, 83, 80, 75, 77))
    yield outline((54, 125), (56, 113, 58, 105, 61, 97),
                  (70, 107, 79, 115, 87, 110), (112, 129), (106, 142),
                  (95, 134, 87, 135, 76, 142), (71, 126, 67, 122, 54, 125))
    yield outline((61, 163), (77, 168, 76, 139, 94, 146), (104, 151, 94, 163, 113, 168),
                  (130, 170, 112, 196, 110, 205), (89, 198, 71, 183, 61, 163))
    yield outline((127, 168), (136, 158, 135, 150, 136, 138), (173, 139),
                  (179, 146), (183, 149, 192, 151, 199, 161),
                  (180, 139, 168, 160, 169, 191), (149, 205),
                  (151, 192, 139, 188, 127, 190), (131, 182, 129, 172, 127, 168))
    yield outline((162, 201), (185, 191, 193, 176, 200, 163), (205, 190),
                  (215, 196, 211, 199, 191, 200), (196, 211, 179, 214, 183, 201))


def nintendo_other_paths(system, content):
    if system.endswith("Switch"):
        if content:
            yield box(56, 20, 144, 216, 8)
            yield box(104, 28, 48, 4, 2)
            yield box(64, 40, 128, 164, 8)
            yield box(68, 44, 120, 156, 7)
            yield [(116, 216), (140, 216), (128, 228)]
        else:
            side = ([(56, 84), (54, 88), (52, 88), (52, 84)]
                    + arc(40, 104, 20, 3, 2) + arc(40, 152, 20, 2, 1))
            yield side + mirrored(side)
            yield box(56, 88, 144, 72)
            for x, y, r in ((36, 108, 8), (220, 132, 8), (212, 156, 4)):
                yield arc(x, y, r, 0, 4, 36)[:-1]
            for x, y in ((36, 132), (220, 108)):
                for dx, dy in ((-8, 0), (8, 0), (0, -8), (0, 8)):
                    yield arc(x+dx, y+dy, 4, 0, 4, 24)[:-1]
            yield box(40, 148, 8, 8, 1.5)
            yield box(36, 92, 8, 4)
            yield box(208, 92, 4, 6)
    elif system.endswith("Wallpapers"):
        if not content:
            yield box(7, 20, 242, 170, 9)
            yield box(20, 32, 216, 136, 8)
            yield arc(218, 179, 5.5, 0, 4, 28)[:-1]
            yield [(110, 198), (146, 198)] + curve((146, 215), (135, 221), (121, 221), (110, 215))
            side = ([(128, 227)] + curve((128, 227), (118, 227), (109, 224), (102, 220))[1:]
                    + [(102, 212), (92, 212)] + arc(79, 232, 5, 2.5, 1))
            yield side + mirrored(side)[1:]
        yield from folded_page_paths(34, 72 if content else 44, 188, 112)
    elif system.endswith("Compact Flash"):
        if content:
            yield (arc(27, 46, 10, 2, 3) + arc(229, 46, 10, 3, 4)
                   + arc(229, 210, 10, 0, 1) + arc(27, 210, 10, 1, 2)
                   + [(17, 118), (22, 118), (22, 99), (17, 99)])
            side = ([(46, 42), (46, 46)] + arc(36, 52, 6, 3, 2)
                    + [(30, 128), (26, 136)] + arc(32, 208, 6, 2, 1))
            yield side + mirrored(side)
            yield box(38, 52, 180, 152, 14)
            yield [(48, 81), (60, 61), (72, 81)]
        else:
            side = arc(19, 53, 7, 3, 2) + [(12, 190)] + arc(28, 211, 7, 1.8, 1)
            yield side + mirrored(side)
            yield box(36, 64, 184, 104)
            yield [(109, 90), (155, 116), (109, 142)]
            yield box(89, 177, 78, 7, 1.5)
            yield arc(219, 193, 2.5, 0, 4, 16)[:-1]
            for i in range(3):
                slit = [(50+i, 195+6*i), (81+i, 195+6*i), (81+i, 198+6*i), (50+i, 198+6*i)]
                yield slit
                yield mirrored(slit)
    elif content:
        yield from folded_page_paths(72, 56, 112, 144)
    else:
        yield box(8, 76, 240, 104, 52)
        yield box(21, 89, 214, 78, 39)
        yield [(102, 152), (102, 104), (117, 104), (139, 138), (139, 104),
               (154, 104), (154, 152), (139, 152), (117, 118), (117, 152)]


def atari_paths(system, content):
    model = system.split(" - ")[-1]
    source = system.startswith("Source Code")
    if content:
        if model.endswith("Jaguar CD"):
            yield from browser_paths("disc.png")
        elif model in ("800", "ST (Tapes)"):
            yield from family_basic_paths("Atari - ST (Tapes)")
        elif model == "ST":
            yield [(40, 40), (200, 40), (216, 60), (216, 210), (40, 210)]
            yield box(76, 48, 104, 60, 4)
            yield box(84, 56, 88, 44, 3)
            yield box(136, 60, 28, 36, 2)
            yield box(60, 128, 136, 74, 4)
            yield box(68, 136, 120, 58, 2)
            yield box(200, 192, 12, 8)
        elif model == "Pong":
            yield box(20, 20, 216, 216, 72)
            yield box(28, 52, 200, 152, 48)
            for y in range(56, 200, 16):
                yield box(124, y, 4, 12)
            yield box(40, 92, 4, 20)
            yield box(212, 152, 4, 20)
            yield box(92, 108, 4, 4)
        elif model == "VCS":
            yield box(20, 20, 216, 216, 68)
            yield (arc(84, 120, 44, 1, 3, 32) + arc(104, 76, 20, 2, 3)
                   + curve((112, 56), (132, 28), (171, 45), (176, 76))
                   + arc(172, 120, 44, 3, 5, 32)
                   + [(158, 164), (128, 199), (98, 164)])
            yield arc(116, 80, 8, 2, 3) + arc(140, 80, 8, 3, 4) + [
                (148, 136), (176, 136), (128, 192), (80, 136), (108, 136)]
            yield box(80, 204, 96, 8, 4)
        elif model.startswith("XEGS"):
            for x in (38, 206):
                yield box(x, 20, 12, 216)
            yield box(54, 20, 148, 20)
            yield box(96, 76, 64, 80)
            yield box(54, 180, 148, 20)
            yield [(54, 204), (74, 204), (74, 232), (182, 232), (182, 204),
                   (202, 204), (202, 236), (54, 236)]
            for x in range(82, 178, 12):
                yield box(x, 204, 8, 24)
        elif model == "8-bit Family":
            yield box(32, 12, 192, 228)
            yield box(52, 20, 152, 152, 4)
            for x in (40, 212):
                yield box(x, 12, 4, 168)
            for x in range(44, 212, 8):
                yield box(x, 180, 4, 56)
            if source:
                yield from source_mark_paths(96, 1.28)
        elif model == "Lynx":
            yield box(40, 40, 176, 176, 3)
            yield box(44, 76, 168, 112, 4)
            yield box(52, 84, 152, 96, 3)
            for x in range(48, 209, 8):
                yield box(x, 192, 4, 20 if x in (48, 208) else 16, 2)
        elif model == "Jaguar":
            yield (curve((32, 48), (88, 48), (128, 56), (224, 48))
                   + [(224, 72), (216, 72), (216, 80), (220, 80), (220, 208),
                      (36, 208), (36, 80), (40, 80), (40, 72), (32, 72)])
            yield box(44, 88, 168, 80, 4)
            yield box(52, 96, 152, 64, 3)
            for y in (176, 184, 192):
                yield box(44, y, 168, 4)
        elif model == "5200":
            side = [(34, 40), (28, 44)]
            for y in range(51, 217, 11):
                side.extend([(28, y), (32, y), (32, y+5), (28, y+5)])
            side.extend([(28, 220), (34, 224)])
            yield side + mirrored(side)
            yield box(48, 56, 160, 122, 4)
            yield box(56, 64, 144, 106, 3)
        elif model == "2600":
            for i in range(3):
                yield box(48+8*i, 36+16*i, 160-16*i, 184-24*i, 4)
        elif model == "7800":
            yield box(48, 32, 160, 192, 4)
            yield box(60, 44, 136, 168, 3)
            yield box(68, 52, 120, 152, 3)
        else:
            raise ValueError(system)
        return

    if model == "2600" or model.startswith("XEGS"):
        yield box(40, 32, 176, 192, 13)
        yield (arc(128, 136, 68, 2.91, 6.15, 60)
               + curve((62, 120), (68, 98), (64, 94), (53, 79))
               + arc(72, 64, 24, 1.57, 3.62, 36)
               + curve((92, 51), (102, 66), (107, 71), (118, 69)))
        yield arc(72, 64, 16, 0, 4, 48)[:-1]
        for r in (56, 48):
            yield arc(128, 136, r, 0, 4, 72)[:-1]
        yield [(128, 115), (147, 126), (147, 146), (128, 157), (109, 146), (109, 126)]
    elif model == "5200":
        side = [(75, 8), (75, 132), (81, 250)]
        yield side + mirrored(side)
        for x in (65, 184):
            yield box(x, 25, 7, 43, 1)
        for r in (35, 31, 25, 21, 15, 12):
            yield arc(128, 77, r, 0, 4, 56)[:-1]
        yield box(80, 119, 96, 15, 1)
        for y in (17, 144, 168, 192, 216):
            for x in (99, 128, 157):
                w = 25 if y == 17 else 22
                yield box(x-w/2, y, w, 17, 3)
                yield box(x-w/2+3, y+3, w-6, 11, 1)
    elif model == "7800":
        yield arc(20, 72, 4, 3, 2) + arc(20, 184, 4, 2, 1) + [(28, 188), (148, 68)]
        yield [(32, 188), (152, 68)] + arc(236, 72, 4, 3, 4) + arc(236, 184, 4, 0, 1)
        for x, y, r in ((54, 106, 26), (54, 106, 14), (138, 158, 18), (190, 158, 18)):
            yield arc(x, y, r, 0, 4, 48)[:-1]
    elif model.endswith("Jaguar CD") or model == "Jaguar":
        cd = model.endswith("Jaguar CD")
        if cd:
            side = (curve((104, 48), (98, 36), (43, 53), (46, 69))
                    + curve((46, 69), (10, 98), (17, 166), (32, 202)))
        else:
            side = (curve((128, 82), (101, 82), (91, 64), (76, 49))
                    + curve((76, 49), (10, 81), (12, 160), (32, 202)))
            rim = curve((82, 48), (71, 34), (93, 35), (128, 35))
            yield rim + mirrored(rim)
            for i, w in enumerate((42, 32, 21)):
                yield [(128-w, 51+10*i), (128+w, 51+10*i),
                       (121+w, 58+10*i), (135-w, 58+10*i)]
        side += curve((32, 202), (36, 212), (44, 212), (56, 212))
        side += [(81, 212), (84, 208), (120, 208)] + arc(128, 212, 8, 2.33, 3)
        yield side + mirrored(side)
        yield rounded_cross(66, 90, 10, 4, False)
        for x in (92, 120, 148):
            for y in range(140, 191, 16):
                yield box(x, y, 16, 4, 2)
        for x in (102, 114):
            yield [(x, 106), (x+8, 98), (x+11, 101), (x+3, 109)]
        if cd:
            for x, y, r in ((146, 90, 6), (162, 78, 6), (178, 66, 6),
                            (160, 108, 8), (176, 92, 8), (196, 80, 8)):
                yield arc(x, y, r, 0, 4, 32)[:-1]
        else:
            for i in range(3):
                yield [(145+17*i+x-y, 96-17*i+y+x*.52) for x, y in box(0, 0, 19, 14, 3)]
    elif model == "Lynx":
        side = ([(104, 76), (84, 72)]
                + curve((46, 72), (34, 72), (32, 77), (28, 88))
                + curve((28, 88), (22, 102), (20, 116), (20, 128)))
        half = side + [(x, 256-y) for x, y in reversed(side[:-1])]
        yield half + mirrored(half)
        yield box(92, 104, 72, 48)
        yield rounded_cross(43, 130, 12, 5, False)
        for x, y in ((200, 92), (216, 88), (200, 164), (216, 168)):
            yield arc(x, y, 8, 0, 4, 32)[:-1]
        for x in (68, 184):
            for y in (105, 122, 139):
                yield box(x, y, 4, 12, 1)
    elif model == "VCS":
        side = ([(98, 70), (92, 58), (78, 56), (60, 74)]
                + curve((60, 74), (45, 98), (17, 174), (22, 185))
                + curve((22, 185), (40, 226), (62, 172), (88, 166))
                + [(108, 164)])
        yield side + mirrored(side)
        for x, y, r in ((74, 98, 14), (74, 98, 10), (100, 136, 20), (100, 136, 16),
                        (154, 134, 14), (154, 134, 10), (128, 80, 8), (104, 80, 4),
                        (152, 80, 4), (184, 84, 8), (168, 100, 8), (200, 100, 8), (184, 116, 8)):
            yield arc(x, y, r, 0, 4, 40)[:-1]
    elif model == "Pong":
        side = [(92, 68), (35, 68), (24, 100), (20, 164), (28, 172),
                (52, 172), (52, 184), (56, 188)]
        yield [(128, 76), (96, 76)] + side + mirrored(side) + [(160, 76)]
        for x in (58, 198):
            for r in (22, 18, 10):
                yield arc(x, 138, r, 0, 4, 48)[:-1]
        for y in (84, 96, 104, 120, 128):
            yield box(100, y, 56, 8 if y == 84 else 4)
        for x in (100, 136):
            yield box(x, 112, 20, 4)
        yield box(104, 144, 16, 8)
        yield [(92, 172), (96, 168), (160, 168), (164, 172)]
    elif model.startswith("ST"):
        yield box(20, 76, 216, 24)
        for x in range(32, 192, 8):
            yield [(x, 96), (x+20, 76), (x+24, 76), (x+4, 96)]
        yield box(20, 104, 216, 16)
        yield box(20, 124, 216, 52)
        for row in range(4):
            for x in range(24, 228, 12):
                if x == 144 or (x < 144 and row == 3):
                    continue
                if x >= 192 or row < 3 or x < 168:
                    yield box(x, 128+12*row, 8, 8, 1)
        yield box(24, 164, 12, 8)
        yield box(40, 164, 76, 8)
        yield box(120, 164, 16, 8)
    elif model in ("800", "8-bit Family"):
        if model == "800":
            yield box(20, 41, 216, 178, 8)
            yield [(44, 125), (50, 41), (205, 41), (211, 125)]
            for x in range(52, 205, 6):
                dx = (128-x)*.05
                yield [(x, 93), (x+dx, 41), (x+dx+2, 41), (x+2, 93)]
            yield box(52, 97, 150, 24)
            yield box(44, 126, 166, 20, 7)
            yield box(50, 131, 154, 10, 4)
        else:
            yield box(12, 36, 232, 176)
            yield [(13, 140), (40, 120), (44, 120), (48, 136),
                   (208, 136), (212, 120), (216, 120), (243, 140)]
            if source:
                yield from source_mark_paths(70, 1.28)
        for row in range(4):
            y = (154 if model == "800" else 148) + row*12
            for col in range(13):
                yield box(36+12*col+row%2*4, y, 8, 8, 1)
            yield box(204, y, 16, 8, 1)
        yield box(64, y+12, 96, 8, 1)
        yield box(204, y+12, 16, 8, 1)
    else:
        raise ValueError(system)


def xbox_shell():
    side = (curve((88, 54), (55, 55), (47, 66), (31, 117))
            + curve((31, 117), (15, 173), (13, 184), (40, 201))
            + curve((40, 201), (54, 209), (73, 162), (89, 162)))
    return side + mirrored(side)


xbox_buttons = [(72, 92, 12), (156, 128, 12), (112, 92, 4), (144, 92, 4),
                (184, 80, 8), (168, 94, 8), (200, 94, 8), (184, 108, 8)]


def xbox_paths(system, content):
    name = system.lower()
    digital = "digital" in name or "title updates" in name
    dev = "development kit" in name
    source = name.startswith("source code")
    if content:
        if not (digital or dev):
            yield from browser_paths("disc.png")
            if source:
                yield from source_mark_paths(64, .98)
            return
        yield box(48, 12, 160, 232, 5)
        for x in (60, 192):
            yield box(x, 12, 4, 12)
        yield box(48, 24, 160, 4)
        yield [(68, 28), (148, 28), (176, 44), (188, 44), (204, 64),
               (204, 124), (192, 144), (204, 156), (204, 224), (188, 240),
               (64, 240), (52, 228), (52, 156), (64, 148), (52, 116), (52, 44)]
        yield [(64, 44), (144, 44), (188, 68), (188, 228), (68, 228),
               (68, 208), (64, 200)]
        for x, y in ((200, 36), (56, 148), (200, 144), (56, 236), (200, 236)):
            yield arc(x, y, 4, 0, 4, 24)[:-1]
        if dev:
            for path in list(source_mark_paths(134, 1.14))[:2]:
                offset = -8 if path[0][0] < 128 else 8
                yield [(x+offset, y) for x, y in path]
            yield [
                       (127, 110), (121, 123), (130, 128), (137, 115),
                       (141, 122), (139, 131), (129, 138), (118, 156),
                       (108, 151), (117, 134), (113, 125), (116, 116)]
        else:
            yield (arc(120, 84, 8, 2, 3) + arc(136, 84, 8, 3, 4)
                   + [(144, 132), (168, 132), (128, 180), (88, 132), (112, 132)])
            yield rounded_cross(160, 170, 9, 3, False)
            yield box(88, 188, 80, 8, 4)
        return

    modern = "one" in name or "series" in name
    if modern:
        yield xbox_shell()
        buttons = xbox_buttons
        if "series" in name:
            yield box(122, 101, 12, 6, 3)
            yield from split_pad(98, 130, 14, 3)
        else:
            yield rounded_cross(98, 130, 12, 6, False)
    elif "360" in name:
        side = (curve((128, 74), (99, 74), (97, 52), (60, 55))
                + curve((60, 55), (31, 55), (16, 150), (20, 179))
                + curve((20, 179), (22, 204), (36, 210), (55, 194))
                + curve((55, 194), (75, 177), (103, 170), (128, 170)))
        yield side + mirrored(side)
        buttons = [(60, 90, 16), (160, 130, 16), (128, 94, 14), (128, 94, 11),
                   (102, 90, 6), (154, 90, 6), (194, 72, 8), (176, 90, 8),
                   (212, 90, 8), (194, 108, 8)]
        yield from split_pad(92, 130, 22, 6)
    else:
        side = (curve((128, 55), (100, 55), (86, 33), (49, 65))
                + curve((49, 65), (29, 88), (0, 218), (42, 208))
                + curve((42, 208), (59, 205), (68, 183), (76, 167))
                + curve((76, 167), (90, 161), (106, 160), (128, 160)))
        yield side + mirrored(side)
        buttons = [(70, 98, 14), (164, 130, 14), (128, 92, 20), (128, 92, 16),
                   (46, 118, 6), (62, 132, 6), (192, 76, 8), (176, 92, 8),
                   (208, 92, 8), (192, 108, 8), (210, 122, 6), (194, 138, 6)]
        yield from split_pad(96, 132, 16, 4)
    for x, y, r in buttons:
        yield arc(x, y, r, 0, 4, 40)[:-1]
    if source:
        yield from source_mark_paths(34, 1.1)
    if digital:
        yield [(120, 8), (136, 8), (136, 25), (145, 25), (128, 50), (111, 25), (120, 25)]
        yield rounded_cross(158, 37, 9, 4, False)
        if not modern:
            yield box(112, 52, 32, 6, 3)


def split_pad(x, y, radius, gap):
    from math import asin, pi
    inset = 2*asin(gap/radius)/pi
    for i, (dx, dy) in enumerate(((1, 1), (-1, 1), (-1, -1), (1, -1))):
        yield [(x+dx*gap, y+dy*gap)] + arc(x, y, radius, i+inset, i+1-inset)


def computer_media(model):
    if model in ("CD32", "CDTV", "PC-FX") or "Engine CD" in model or model == "Pocket PC":
        yield from browser_paths("disc.png")
    elif model == "64 (Tapes)":
        yield from family_basic_paths("Atari - ST (Tapes)")
    elif model == "Amiga":
        yield from atari_paths("Atari - ST", True)
    elif model == "64 (PP)":
        yield box(32, 12, 192, 232, 4)
        yield box(32, 44, 192, 52)
        yield box(48, 44, 160, 52)
        yield box(52, 52, 152, 36, 4)
        for x in (32, 208):
            for y in range(48, 96, 8):
                yield box(x, y, 16, 4)
    elif model == "VIC-20":
        yield box(20, 72, 216, 112, 3)
        yield box(32, 80, 192, 88, 3)
        yield box(36, 84, 184, 80, 3)
    elif model.startswith("MSX"):
        yield box(24, 64, 208, 132, 5)
        yield box(52, 64, 168, 120, 6)
        yield box(60, 64, 152, 112, 3)
        for y, r in ((76, 4), (160, 8)):
            yield arc(40, y, r, 0, 4, 32)[:-1]
    elif model.startswith("PC Engine"):
        yield box(60, 24, 136, 208, 8)
        yield box(68, 32, 120, 72, 4)
        yield box(76, 40, 104, 56, 3)
        yield box(68, 108, 120, 104)
        yield box(76, 116, 104, 88)
        yield [(108, 228), (108, 220), (128, 216), (148, 220), (148, 228)]
    else:
        large = model in ("C64", "CBM-II", "PC-8000 _ PC-8800 series")
        hd = model == "PC-98"
        x, y = (20, 20) if hd else (20, 25) if large else (36, 40)
        yield box(x, y, 256-2*x, 256-2*y, 4)
        yield box(x+11, y+10, 234-2*x, 48 if large or hd else 40, 4)
        if not hd:
            yield box(x+20, y+19, 216-2*x, 30 if large else 22, 3)
        for r in ((32, 26, 22) if hd else (28, 19) if large else (24, 16)):
            yield arc(128, 128, r, 0, 4, 64)[:-1]
        yield arc(91 if large else 166 if hd else 160, 138, 5, 0, 4, 24)[:-1]
        yield box(120, 168, 16, 80-y, 8)
        yield box(x if large else 252-x, 72 if hd else 80, 4, 8)
        for cx in (106, 150):
            yield arc(cx, 256-y, 4, 2, 4)


def keyboard_rows(x, y, columns, rows, pitch, height):
    for row in range(rows):
        offset = (row % 2)*pitch*.35
        for col in range(columns):
            yield box(x+col*pitch+offset, y+row*height, pitch-3, height-3, 1.4)
    yield box(x+pitch*2, y+rows*height, pitch*(columns-5), height-3, 1.5)


def computer_paths(model):
    if model in ("64", "VIC-20", "C64"):
        yield box(20, 76, 216, 5, 2)
        yield box(20, 84, 216, 4)
        yield box(20, 92, 216, 88, 4)
        yield box(25, 100, 206, 73, 3)
        yield box(29, 104, 198, 65, 2)
        yield from keyboard_rows(32, 108, 14, 4, 12, 12)
        for y in range(108, 156, 12):
            yield box(208, y, 16, 9, 1)
    elif model == "64 (PP)":
        yield box(20, 64, 216, 36)
        yield [(12, 112), (22, 104), (234, 104), (244, 112)]
        yield [(12, 116), (244, 116), (240, 192), (16, 192)]
        yield from keyboard_rows(26, 120, 15, 4, 12, 12)
        for y in range(120, 170, 12):
            yield box(212, y, 16, 9, 2)
    elif model == "64 (Tapes)":
        yield box(12, 36, 232, 180, 11)
        yield box(44, 52, 144, 92, 5)
        yield box(48, 56, 136, 84, 3)
        yield [(52, 76), (68, 76), (76, 68), (156, 68), (164, 76),
               (180, 76), (180, 124), (164, 124), (156, 132),
               (76, 132), (68, 124), (52, 124)]
        yield box(100, 88, 32, 24)
        for x in (88, 144):
            for r in (8, 4):
                yield arc(x, 100, r, 0, 4, 32)[:-1]
        yield box(192, 128, 36, 20)
        yield box(196, 132, 16, 8)
        yield box(216, 132, 8, 8)
        yield box(192, 156, 36, 12)
        for x in (12, 188):
            yield box(x, 192, 56, 5)
    elif model == "128":
        yield [(10, 114), (23, 46), (233, 46), (246, 114), (246, 214), (10, 214)]
        for y in range(58, 84, 5):
            yield box(28, y, 200, 3)
        yield box(188, 95, 40, 7)
        yield box(18, 110, 220, 4)
        for x in range(24, 220, 58):
            yield box(x, 132, 38, 8)
        yield from keyboard_rows(24, 144, 16, 4, 10, 10)
        for x in (194, 207, 220):
            for y in range(144, 184, 10):
                yield box(x, y, 10, 7, 1)
    elif model == "Amiga":
        yield box(20, 66, 216, 13)
        for y in (83, 91):
            yield box(20, y, 212, 4)
        yield box(20, 99, 216, 91, 3)
        yield box(20, 123, 216, 6)
        yield box(192, 114, 36, 9)
        yield from keyboard_rows(24, 132, 10, 4, 12, 11)
        for x in (188, 200, 212, 224):
            for y in range(142, 186, 12):
                yield box(x, y, 9, 9, 1)
        yield rounded_cross(164, 166, 12, 5, False)
    elif model == "CBM-II":
        yield [(20, 98), (39, 48), (217, 48), (236, 98), (229, 106), (27, 106)]
        for x in range(46, 212, 8):
            dx = (128-x)*.04
            yield [(x, 70), (x+dx, 53), (x+dx+3, 53), (x+3, 70)]
        yield [(20, 108), (236, 108), (236, 190)] + curve(
            (236, 190), (236, 214), (20, 214), (20, 190))
        yield from keyboard_rows(30, 118, 15, 5, 10, 10)
        for x in range(190, 230, 10):
            for y in range(118, 178, 10):
                yield box(x, y, 7, 7, 1)
    elif model == "PET":
        for path in ([(59, 38), (197, 38), (213, 125), (43, 125)],
                     [(64, 43), (192, 43), (206, 120), (50, 120)]):
            yield path
        yield box(90, 55, 76, 53, 6)
        yield box(77, 125, 102, 8)
        for y, w, h in ((136, 174, 28), (168, 198, 36)):
            yield [(128-w/2, y), (128+w/2, y), (140+w/2, y+h), (116-w/2, y+h)]
        yield box(45, 143, 166, 16, 3)
        yield box(38, 176, 63, 21, 3)
        for x in range(48, 92, 7):
            yield box(x, 187, 4, 8)
        yield box(112, 180, 71, 15)
        yield box(192, 180, 24, 15)
        yield box(20, 208, 216, 10, 2)
    elif model == "Plus-4":
        yield box(22, 62, 212, 132, 4)
        yield box(46, 94, 100, 4)
        yield [(26, 114), (35, 102), (221, 102), (230, 114)]
        for x in range(42, 150, 28):
            yield box(x, 106, 24, 4)
        yield from keyboard_rows(34, 126, 12, 3, 16, 16)
    elif model.startswith("MSX"):
        second = model == "MSX2"
        yield box(20, 52 if second else 68, 216, 52 if second else 32)
        yield box(36 if second else 156, 92 if second else 84, 184 if second else 60, 8)
        yield box(24, 106, 208, 88 if second else 86)
        yield from keyboard_rows(34, 134, 12, 4, 12, 11)
        for x in range(40, 210, 16):
            yield box(x, 113, 12, 4)
        for x in range(40, 186, 12):
            yield box(x, 121, 9, 7)
        y = 168 if second else 146
        yield box(192, y-14, 28, 28)
        yield rounded_cross(206, y, 15, 2, True)
        if second:
            for x in (192, 204, 216):
                for top in (122, 134):
                    yield box(x, top, 8, 8)
    elif model == "PC-98":
        yield box(20, 68, 216, 120, 4)
        for row, count in enumerate((13, 12, 13, 12, 13, 8)):
            step = 208/count if row != 5 else 18
            for col in range(count):
                yield box(128+(col-count/2)*step, 92+row*16, step-3, 12, 1)
    elif model == "PC-8000 _ PC-8800 series":
        yield [(20, 90), (25, 64), (231, 64), (236, 90)]
        for x in range(54, 206, 7):
            if abs(x-128) > 5:
                yield box(x, 69, 3, 14, 1)
        yield box(20, 94, 216, 98)
        yield box(24, 102, 208, 84, 5)
        yield box(29, 107, 198, 74, 3)
        yield box(164, 114, 44, 8)
        yield box(166, 116, 40, 4)
        yield from keyboard_rows(36, 128, 14, 4, 10, 10)
        for x in (186, 198, 210):
            for y in range(128, 178, 10):
                yield box(x, y, 9, 7, 1)
    elif model in ("PC-8001 - PC-8801", "PC-88"):
        yield box(12, 66, 232, 124, 5)
        yield box(20, 70, 216, 108, 4)
        for y in (74, 78, 82):
            yield box(26, y, 204, 2)
        for x in range(34, 168, 21):
            yield box(x, 96, 17, 8)
        yield from keyboard_rows(34, 112, 13, 4, 11, 11)
        for x in (192, 203, 214):
            for y in range(112, 167, 11):
                yield box(x, y, 8, 8, 1)
    else:
        raise ValueError(model)


def platform_paths(system, content):
    model = system.split(" - ", 1)[1]
    if "xbox" in model.lower():
        yield from xbox_paths(system, content)
    elif content:
        yield from computer_media(model)
    elif model.startswith("PC Engine"):
        yield (arc(21, 99, 9, 3, 2) + arc(21, 171, 9, 2, 1)
               + arc(235, 171, 9, 1, 0) + arc(235, 99, 9, 0, -1)
               + [(160, 80), (158, 76), (98, 76), (96, 80)])
        yield (arc(40, 104, 8, 3, 2) + [(32, 132)]
               + arc(48, 148, 24, 2.54, 4.74, 32)
               + [(60, 172), (232, 172), (232, 104)]
               + arc(224, 104, 8, 4, 3) + arc(128, 104, 40, 0, 2, 32))
        yield rounded_cross(48, 148, 13, 5, False)
        for x in (104, 132):
            yield box(x, 152, 20, 7, 3.5)
        yield box(176, 144, 52, 23, 11)
        for x in (188, 216):
            yield arc(x, 155, 8, 0, 4, 32)[:-1]
    elif model == "PC-FX":
        side = (curve((128, 68), (91, 68), (38, 76), (20, 94))
                + curve((20, 94), (-3, 143), (0, 183), (76, 169))
                + curve((76, 169), (83, 157), (106, 156), (128, 156)))
        yield side + mirrored(side)
        yield rounded_cross(52, 135, 14, 7, False)
        for x, y in ((176, 128), (200, 120), (224, 112), (184, 152), (208, 144), (232, 136)):
            yield arc(x, y, 8, 0, 4, 32)[:-1]
        for x in (108, 132):
            yield box(x, 144, 16, 7, 3)
        for y in (126, 134):
            yield box(120, y, 16, 4, 2)
    elif model == "CD32":
        side = ([(128, 116), (76, 114), (82, 88), (74, 76), (40, 76)]
                + curve((40, 76), (26, 76), (5, 147), (12, 157))
                + curve((12, 157), (20, 170), (96, 180), (128, 180)))
        yield side + mirrored(side)
        for x, y, r in ((44, 118, 18), (198, 111, 8), (220, 105, 8),
                        (204, 134, 9), (227, 128, 7)):
            yield arc(x, y, r, 0, 4, 36)[:-1]
        yield box(144, 148, 32, 7, 3)
    elif model == "CDTV":
        yield box(12, 92, 232, 72, 6)
        yield box(92, 92, 72, 9)
        yield box(104, 92, 48, 4)
        yield box(64, 104, 128, 56, 3)
        yield rounded_cross(38, 136, 10, 4, False)
        for x in (208, 232):
            yield arc(x, 144, 8, 0, 4, 32)[:-1]
        for y in (124, 136, 148):
            for x in range(72, 184, 16):
                yield box(x, y, 8, 4, 1)
    elif model == "Pocket PC":
        side = (curve((128, 4), (102, 4), (80, 10), (50, 16))
                + [(50, 32), (60, 54), (60, 226)]
                + curve((60, 226), (87, 245), (111, 251), (128, 251)))
        yield side + mirrored(side)
        yield box(72, 48, 112, 144)
        for y in (18, 24, 30):
            yield box(112, y, 32, 3, 1.5)
        for x, y in ((157, 22), (96, 209), (160, 209), (83, 223), (173, 223)):
            yield arc(x, y, 6, 0, 4, 32)[:-1]
        yield box(101, 212, 54, 26, 13)
        yield box(105, 216, 46, 18, 9)
        yield rounded_cross(128, 225, 5, 2, False)
    else:
        yield from computer_paths(model)


def outline(start, *segments):
    path = [start]
    for segment in segments:
        if len(segment) == 2:
            path.append(segment)
        else:
            path += curve(path[-1], segment[:2], segment[2:4], segment[4:])[1:]
    return path


def mame_digit(digit):
    """Year lettering on a 19 by 24 grid, before the forward slant."""
    if digit == "0":
        yield box(0, 0, 19, 24, 9.5)
        yield box(5.5, 4, 8, 16, 4)
    elif digit == "1":
        yield [(2, 4), (9, 0), (13, 0), (13, 20), (19, 20),
               (19, 24), (1, 24), (1, 20), (7, 20), (7, 7), (2, 9)]
    elif digit == "2":
        yield outline((0, 3), (6, -2, 19, -1, 19, 7), (19, 12, 14, 15, 8, 20),
                      (19, 20), (19, 24), (0, 24), (0, 20), (10, 11),
                      (18, 4, 9, 2, 3, 7))
    elif digit == "3":
        yield outline((0, 2), (10, -3, 25, 2, 15, 11), (24, 17, 16, 28, 0, 23),
                      (1, 18), (13, 23, 18, 14, 9, 14), (6, 14), (6, 10),
                      (9, 10), (17, 10, 13, 1, 1, 7))
    elif digit == "5":
        yield outline((2, 0), (18, 0), (18, 4.5), (7, 4.5), (6, 9),
                      (25, 6, 23, 30, 0, 23), (1, 18),
                      (14, 24, 19, 10, 1, 14))
    elif digit == "6":
        yield outline((17, 5), (11, 3, 6, 5, 6, 11), (12, 7, 19, 9, 19, 16),
                      (19, 27, 0, 28, 0, 15), (0, 4, 6, -2, 18, 1))
        yield arc(9.5, 16.5, 4, 0, 4, 32)[:-1]
    elif digit == "+":
        yield rounded_cross(9, 12, 7, 2.5, False)
    else:
        raise ValueError(digit)


def mame_paths(system):
    yield [(3, 145), (55, 93), (55, 115), (78, 93), (78, 129),
           (115, 93), (115, 133), (156, 93), (156, 115), (180, 93),
           (180, 128), (214, 93), (254, 93), (241, 106), (221, 106),
           (215, 112), (225, 112), (212, 125), (202, 125), (196, 132),
           (230, 132), (217, 145), (163, 145), (166, 142), (166, 126),
           (146, 146), (146, 125), (126, 145), (101, 145), (101, 128),
           (66, 163), (45, 163), (64, 144), (64, 125), (44, 145),
           (44, 125), (24, 145)]
    if system == "MAME":
        return
    midway = system.endswith(" Midway")
    label = system.split()[1].replace("-Plus", "+")
    start = 96 if midway else 138 if label.endswith("+") else 161
    for i, digit in enumerate(label):
        for path in mame_digit(digit):
            yield [(start+23*i+x+(24-y)*.19, 149+y)
                   for x, y in path]
    if midway:
        # Keep the lightning-shaped M clear of the two ring segments.
        yield [(205, 164), (220, 148), (219, 158), (243, 140),
               (236, 165), (229, 171), (233, 155), (214, 179),
               (215, 162), (209, 169)]
        yield outline((205, 170), (181, 160, 205, 145, 226, 148),
                      (222, 151), (207, 151, 196, 159, 207, 165))
        yield outline((243, 150), (261, 156, 253, 171, 232, 173),
                      (237, 167), (249, 165, 254, 158, 242, 154))


def cp_system_paths(version):
    if version:
        yield box(8, 80, 240, 96, 48)
        yield box(16, 88, 224, 80, 40)
        yield box(160, 96, 56, 8)
        yield box(160, 152, 56, 8)
        for i in range(version):
            yield box(184+16*i-8*(version-1), 104, 8, 48)
    dx = 0 if version else 32
    # Open C and P bowl, shared by cabinet and token.
    yield [(dx+68+1.23*(x-68), y)
           for x, y in arc(68, 119, 23, .22, 3.78, 56)
           + arc(68, 119, 13, 3.74, .26, 40)]
    yield [(104+dx, 96)] + arc(136+dx, 111, 15, 3, 5, 32) + [
        (119+dx, 126), (119+dx, 142), (104+dx, 142)]
    yield [(119+dx, 105)] + arc(132+dx, 111, 6, 3, 5, 24) + [(119+dx, 117)]
    for offset in (40, 77):
        yield [(dx+offset+x, 144+y) for x, y in outline(
            (16, 1), (6, -2, 0, 1, 0, 5), (0, 11, 12, 9, 12, 12),
            (12, 14, 5, 13, 0, 11), (0, 15), (9, 18, 17, 16, 17, 11),
            (17, 5, 5, 7, 5, 4), (5, 3, 13, 4, 16, 5))]
    for glyph in (
            [(57, 0), (63, 0), (67, 6), (71, 0), (77, 0), (70, 10), (70, 16), (64, 16), (64, 10)],
            [(96, 0), (112, 0), (112, 4), (107, 4), (107, 16), (101, 16), (101, 4), (96, 4)],
            [(114, 0), (129, 0), (129, 4), (119, 4), (119, 6), (128, 6), (128, 10),
             (119, 10), (119, 12), (129, 12), (129, 16), (114, 16)],
            [(131, 0), (138, 0), (142, 9), (146, 0), (152, 0), (152, 16), (147, 16),
             (147, 7), (144, 16), (140, 16), (136, 7), (136, 16), (131, 16)]):
        yield [(dx+x, 144+y) for x, y in glyph]


def arcade_paths(system, content):
    cp = system.startswith("Capcom - CP System ")
    if system == "Non Redump - Konami - Python 2":
        if content:
            yield from browser_paths("disc.png")
            return
        yield box(80, 28, 96, 76)
        yield box(93, 39, 70, 54)
        yield [(80, 109), (176, 109), (164, 116), (92, 116)]
        yield [(98, 122), (158, 122), (155, 132), (101, 132)]
        yield box(101, 137, 54, 72)
        yield box(116, 144, 24, 24, 5)
        yield box(119, 147, 18, 18, 3)
        for x in (123, 133):
            for y in (151, 161):
                yield arc(x, y, 1.6, 0, 4, 16)[:-1]
        side = ([(8, 228), (8, 217), (28, 217)]
                + arc(48, 136, 20, 2, 3) + arc(76, 136, 20, 3, 4) + [(96, 217)])
        yield side + mirrored(side)
        for path in (arc(48, 136, 10, 2, 3) + arc(76, 136, 10, 3, 4)
                     + [(86, 217), (38, 217)], box(50, 138, 30, 72),
                     arc(80, 154, 11, 1, 3, 24), arc(80, 154, 8, 1, 3, 24),
                     arc(80, 187, 19, 1, 3, 32), arc(80, 187, 16, 1, 3, 32)):
            yield path
            yield mirrored(path)
    elif system == "SAMMY - Atomiswave":
        if content:
            yield box(20, 32, 216, 192, 5)
            yield [(144, 32), (152, 36), (192, 36), (200, 32)]
            yield box(30, 44, 196, 168, 4)
            yield box(36, 50, 184, 156, 3)
            yield [(144, 224), (154, 220), (190, 220), (200, 224)]
            yield box(154, 220, 36, 10)
        else:
            yield [(19, 216), (58, 38), (79, 128), (59, 216)]
            yield [(64, 36), (104, 36), (138, 185), (98, 185)]
            yield [(123, 96), (134, 54), (154, 142), (144, 178)]
            yield [(140, 54), (178, 54), (205, 168), (166, 168)]
            yield [(191, 84), (194, 72), (235, 72), (211, 166)]
    elif content:
        for r in (96, 88, 80):
            yield arc(128, 128, r, 0, 4, 128)[:-1]
        if cp:
            yield from cp_system_paths(0)
        else:
            yield [(80, 96), (104, 96), (104, 148), (116, 148),
                   (116, 160), (80, 160), (80, 148), (92, 148), (92, 108), (80, 108)]
            yield box(124, 96, 56, 64, 21)
            yield box(136, 108, 32, 40, 11)
    elif cp:
        yield from cp_system_paths(len(system.split()[-1]))
    elif system.startswith("MAME"):
        yield from mame_paths(system)
    elif system == "FBNeo - Arcade Games":
        yield [(7, 30)] + arc(201, 78, 48, 3, 4, 28) + [(249, 106), (170, 106), (7, 55)]
        yield [(87, 85), (152, 105), (152, 168), (173, 168), (173, 224),
               (59, 224), (59, 195), (87, 181)]
        yield box(160, 113, 89, 48)
    elif system == "Arcade Controller":
        yield (arc(38, 70, 18, 2, 3) + arc(218, 70, 18, 3, 4)
               + arc(218, 186, 18, 0, 1) + arc(56, 186, 18, 1, 1.56)
               + arc(38, 164, 18, 1.56, 2))
        for x, y, r in ((68, 153, 24), (68, 153, 16), (128, 76, 14),
                        (128, 135, 14), (128, 170, 14), (162, 124, 14),
                        (162, 160, 14), (196, 120, 14), (196, 155, 14)):
            yield arc(x, y, r, 0, 4, 48)[:-1]
        yield [(124, 68), (132, 68), (132, 71), (130, 71), (130, 81), (132, 81),
               (132, 84), (124, 84), (124, 81), (126, 81), (126, 71), (124, 71)]


def mac_beta(y):
    yield [(x, y+dy) for x, dy in outline(
        (109, 76), (109, 15), (109, -5, 147, -5, 147, 15),
        (147, 22, 143, 25, 138, 28), (154, 34, 149, 62, 118, 54),
        (118, 76))]
    yield [(x, y+dy) for x, dy in outline(
        (118, 38), (118, 16), (118, 2, 139, 5, 139, 16),
        (139, 21, 135, 24, 129, 25), (129, 31),
        (148, 35, 136, 56, 121, 47), (118, 43))]


def classic_media(model):
    if model in ("Archimedes", "Risc PC", "Macintosh", "Macintosh (BETA)"):
        yield (arc(25, 25, 5, 2, 3) + arc(231, 25, 5, 3, 4)
               + arc(231, 231, 5, 0, 1) + [(40, 236), (20, 212)])
        yield arc(50, 122, 10, 2, 1) + arc(206, 122, 10, 1, 0) + [(216, 20), (40, 20)]
        yield arc(50, 122, 6, 2, 1) + arc(206, 122, 6, 1, 0) + [(212, 20), (44, 20)]
        yield box(220, 40, 12, 8, 1)
        yield [(72, 236)] + arc(82, 170, 10, 2, 3) + arc(178, 170, 10, 3, 4) + [(188, 236)]
        yield [(76, 236)] + arc(82, 170, 6, 2, 3) + arc(178, 170, 6, 3, 4) + [(184, 236)]
        yield box(84, 172, 36, 56, 1)
        yield box(88, 176, 28, 48, 1)
        if model.endswith("(BETA)"):
            yield from mac_beta(36)
    elif model in ("IIGS", "IIe", "Macintosh II"):
        yield from computer_media("C64" if model == "Macintosh II" else "128")
    elif model == "GX4000":
        yield box(20, 20, 216, 216, 4)
        yield [(40, 20)] + arc(50, 140, 10, 2, 1) + arc(206, 140, 10, 1, 0) + [(216, 20)]
        yield [(44, 20)] + arc(50, 140, 6, 2, 1) + arc(206, 140, 6, 1, 0) + [(212, 20)]
        for x in (52, 168):
            yield [(x, 200), (x+40, 200), (x+20, 216)]
    elif model == "Bridge Companion":
        yield box(56, 12, 144, 232, 6)
        for x in (56, 195):
            for y in (28, 40):
                yield box(x, y, 5, 5)
        yield box(68, 48, 120, 92, 1)
    elif model in ("Pippin", "Macintosh (Discs) (Non Game)"):
        yield from browser_paths("disc.png")
    elif model == "Flash Media":
        yield box(103, 12, 50, 46)
        for x in (114, 134):
            yield box(x, 31, 8, 8)
        side = (curve((128, 63), (110, 63), (98, 65), (86, 67))
                + curve((86, 224), (86, 250), (114, 244), (128, 244)))
        yield side + mirrored(side)
        for inset in (0, 4):
            side = (arc(106, 88, 12-inset, 3, 2)
                    + curve((94+inset, 200), (94+inset, 214-inset),
                            (114, 216-inset), (128, 216-inset)))
            yield side + mirrored(side)
        yield box(111, 227, 34, 9, 4)
    else:
        yield from family_basic_paths("BBC Micro (Tapes)" if model == "BBC Micro"
                                      else "Atari - ST (Tapes)")


def classic_paths(system, content):
    source = system.startswith("Source Code - ")
    model = system.rsplit(" - ", 1)[-1]
    if source and not content and model == "IIGS":
        yield from source_mark_paths(46, 1.28)
        yield from classic_paths("Apple - IIGS", False)
        return
    if content:
        if source:
            yield from source_mark_paths(52, 1.28)
            for path in classic_media("I" if model == "I" else "IIGS"):
                yield [(128+(x-128)*.84, 155+(y-128)*.84) for x, y in path]
        else:
            yield from classic_media(model)
        return
    if model in ("Archimedes", "Atom", "BBC Micro"):
        if model == "Archimedes":
            yield [(20, 112), (28, 56), (228, 56), (236, 112), (236, 200), (20, 200)]
            yield box(24, 120, 208, 8, 2)
            yield from keyboard_rows(32, 132, 13, 4, 12, 12)
            yield box(192, 132, 32, 8, 1)
            for x in (192, 204, 216):
                for y in range(144, 192, 12):
                    yield box(x, y, 9, 9, 1)
        elif model == "Atom":
            yield [(20, 128), (28, 64), (228, 64), (236, 128), (236, 192), (20, 192)]
            yield [(40, 120), (216, 120), (220, 184), (36, 184)]
            yield from keyboard_rows(44, 124, 13, 4, 12, 12)
        else:
            yield [(20, 112), (25, 36), (231, 36), (236, 112)]
            yield box(20, 116, 216, 104, 3)
            yield box(30, 124, 196, 88, 2)
            yield box(30, 140, 196, 4)
            for x in range(36, 65, 4):
                yield box(x, 127, 2, 10)
            yield box(35, 155, 11, 32)
            yield box(37, 157, 7, 28)
            yield from keyboard_rows(52, 148, 15, 5, 11, 10)
    elif model in ("Risc PC", "Flash Media", "IIGS", "Macintosh II"):
        if model == "Flash Media":
            yield box(83, 39, 18, 22)
            for y in (43, 52):
                yield box(90, y, 4, 4)
            yield box(105, 32, 68, 36, 7)
            yield box(112, 38, 48, 24, 4)
            yield box(115, 41, 42, 18, 2)
            yield box(166, 44, 3, 12, 1.5)
        if model in ("IIGS", "Macintosh II"):
            # The IIGS has a wider keyboard and a shorter case behind it.
            gs = model == "IIGS"
            top = 108 if gs else 98
            yield box(56 if gs else 50, top-20 if gs else top-16,
                      144 if gs else 156, 17 if gs else 13, 3)
            yield box(88 if gs else 76, top-16 if gs else top-14, 20, 8, 1)
            yield arc(92 if gs else 80, top-12 if gs else top-10, 1.5, 0, 4)[:-1]
            yield box(12 if gs else 20, top, 232 if gs else 216, 61 if gs else 67, 3)
            yield from keyboard_rows(18 if gs else 26, top+5, 15, 4,
                                     11 if gs else 10, 11 if gs else 12)
            for x in range(188 if gs else 183, 230, 12):
                for row in range(5):
                    yield box(x, top+5+row*(11 if gs else 12), 9, 8, 1)
        else:
            yield box(8, 83, 240, 90, 4)
            for x in (16, 60, 104, 148):
                for i in range(3):
                    yield box(x+11*i, 97, 8, 8, 1)
            yield box(201, 97, 30, 7, 1)
            yield from keyboard_rows(15, 113, 13, 4, 11, 10)
            for x in (162, 173, 184, 201, 212, 223):
                for y in range(113, 163, 11):
                    if x != 173 and 134 <= y < 157 and x < 200:
                        continue
                    yield box(x, y, 8, 8, 1)
    elif model == "I":
        yield [(20, 72), (152, 72), (152, 88), (196, 88), (196, 72),
               (204, 72), (204, 64), (236, 64), (236, 96), (232, 96),
               (232, 124), (224, 124), (224, 132), (232, 132), (232, 184),
               (224, 184), (224, 188), (20, 188)]
        yield box(156, 72, 36, 12)
        for x in range(28, 184, 12):
            for y in (88, 116, 140, 168):
                if y == 88 and x >= 148:
                    continue
                yield box(x, y, 4, 11)
        yield box(188, 100, 32, 36)
        for y in (104, 120):
            yield box(192, y, 24, 12)
        yield arc(220, 80, 10, 0, 4, 40)[:-1]
        yield arc(220, 80, 7, 0, 4, 32)[:-1]
        for x in (208, 220):
            for y in (140, 168):
                yield box(x, y, 4, 11)
        if source:
            yield from source_mark_paths(40, 1.14)
    elif model in ("II", "II Plus"):
        if model == "II Plus":
            yield (curve((40, 28), (80, 17), (176, 17), (216, 28))
                   + arc(206, 226, 10, 0, 1) + arc(50, 226, 10, 1, 2))
            yield [(60, 54), (68, 40), (84, 40), (92, 54), (84, 68), (68, 68)]
            yield arc(76, 54, 7, 0, 4, 32)[:-1]
            yield box(104, 40, 96, 28, 2)
            for r in (56, 44):
                yield arc(128, 128, r, 0, 4, 80)[:-1]
        else:
            yield [(32, 170), (32, 28), (224, 28), (224, 170), (220, 236), (36, 236)]
            yield box(40, 34, 176, 82, 7)
            yield box(44, 38, 168, 74, 4)
            yield box(104, 136, 48, 16, 2)
            yield box(44, 180, 168, 50, 2)
            yield from keyboard_rows(60, 184, 11, 3, 12, 11)
            if source:
                yield from source_mark_paths(75, 1.28)
    elif model == "IIe":
        yield (arc(74, 30, 10, 2, 3) + arc(170, 30, 10, 3, 4)
               + [(180, 104), (190, 104), (190, 100), (192, 100),
                  (192, 116), (188, 116), (188, 112), (180, 120), (176, 230),
                  (172, 236), (72, 236), (68, 230), (64, 120)])
        for r in (38, 26):
            yield arc(122, 66, r, 0, 4, 64)[:-1]
        yield [(64, 120), (98, 120), (98, 224), (146, 224), (146, 120), (180, 120),
               (180, 124), (150, 124), (150, 228), (94, 228), (94, 124), (64, 124)]
    elif model.startswith("Macintosh"):
        side = [(40, 20), (36, 144), (42, 226), (48, 236)]
        yield side + mirrored(side)
        yield [(96, 20), (98, 24), (158, 24), (160, 20)]
        yield [(60, 144), (196, 144), (192, 188), (128, 192), (64, 188)]
        yield [(128, 212), (172, 212), (172, 208), (200, 208), (200, 216), (128, 216)]
        if model.endswith("(BETA)"):
            yield from mac_beta(46)
    elif model == "Pippin":
        side = (curve((128, 52), (86, 54), (4, 108), (18, 184))
                + curve((18, 184), (27, 245), (55, 190), (85, 168))
                + curve((85, 168), (96, 157), (110, 156), (128, 156)))
        yield side + mirrored(side)
        for x, y, r in ((70, 118, 26), (128, 104, 24), (128, 104, 20),
                        (128, 104, 12), (186, 94, 6), (170, 106, 6),
                        (194, 114, 6), (178, 126, 6)):
            yield arc(x, y, r, 0, 4, 48)[:-1]
    elif model == "Bridge Companion":
        yield [(16, 66), (240, 66), (244, 140), (236, 190), (94, 190),
               (74, 150), (16, 150), (12, 140)]
        yield box(28, 76, 28, 4)
        for x in (128, 160, 176, 192, 208):
            for y in (80, 92):
                yield box(x, y, 12, 7, 3.5)
        for x in (160, 208):
            yield box(x, 112, 12, 7, 3.5)
        yield box(128, 115, 4, 4, 2)
    elif model == "CPC":
        yield box(20, 96, 216, 64)
        yield from keyboard_rows(28, 112, 10, 3, 12, 11)
        yield rounded_cross(164, 116, 8, 4, False)
        yield box(184, 112, 44, 28)
        yield box(188, 116, 36, 12)
        for x in (192, 216):
            yield box(x, 120, 4, 4)
        yield box(188, 132, 36, 4)
        for x in range(148, 228, 12):
            yield box(x, 148, 8, 8)
    elif model == "GX4000":
        yield (arc(28, 92, 8, 2, 3) + [(68, 84), (68, 118), (116, 132),
               (164, 118), (164, 84)] + arc(228, 92, 8, 3, 4)
               + arc(216, 156, 20, 0, 1) + arc(40, 156, 20, 1, 2))
        yield [(72, 80), (160, 80), (160, 114), (116, 128), (72, 114)]
        yield from split_pad(56, 141, 23, 6)
        for x in (172, 204):
            yield arc(x, 148, 12, 0, 4, 40)[:-1]
    elif model == "ZX 81":
        yield box(23, 28, 212, 202, 3)
        yield box(35, 40, 90, 13, 1)
        yield box(35, 137, 186, 85, 2)
        for row, x in enumerate((58, 68, 73, 68)):
            for col in range(7):
                yield box(x+19*col, 143+row*19, 16, 14, 3)
    elif model == "ZX Spectrum +3":
        yield box(8, 69, 240, 28, 4)
        yield box(8, 103, 240, 94, 5)
        for y in range(116, 175, 14):
            yield box(8, y, 24, 4)
        for row in range(4):
            for col in range(9):
                if row == 3 and col in (2, 3, 4):
                    continue
                yield box(40+17*col, 116+19*row, 15, 14, 3)
        yield box(74, 173, 49, 14, 3)
        yield box(200, 116, 42, 40, 2)
        yield box(200, 178, 42, 9, 1)
    elif model == "ZX Spectrum":
        yield box(27, 62, 203, 30, 5)
        yield box(36, 71, 55, 11, 1)
        yield [(28, 101), (229, 101), (229, 132), (160, 201), (28, 201)]
        yield [(190, 201), (229, 162), (229, 201)]
        for row, x in enumerate((48, 58, 65, 50)):
            for col in range(7):
                left = x+21*col
                top = 109+22*row
                # Clip the last keys to the diagonal opening.
                if left+top < 358:
                    key = box(left, top, 18, 17, 4)
                    yield [(min(u, 358-v), v) for u, v in key]
    elif model == "Oric":
        yield box(8, 51, 240, 150, 5)
        yield box(194, 57, 38, 10, 2)
        for y in (81, 87):
            yield box(12, y, 232, 3)
        yield box(12, 94, 232, 91)
        for row, cols in enumerate((13, 14, 15, 12, 9)):
            for col in range(cols):
                if row == 4 and 2 <= col <= 6:
                    continue
                yield box(128-7*cols+14*col, 106+16*row, 10, 5, 1)
        yield box(93, 170, 66, 5)
    else:
        raise ValueError(model)


def pc_badge(system):
    """Draw the screen mark about (128, 100), also used on file labels."""
    if system.endswith("(Adult)"):
        for dx in (-32, 0, 32):
            yield [(x+dx, y) for x, y in (
                (114, 85), (122, 85), (128, 95), (135, 85), (142, 85),
                (132, 100), (143, 115), (135, 115), (128, 105),
                (121, 115), (113, 115), (124, 100))]
    elif system.endswith("(Flash Media)"):
        for path in classic_media("Flash Media"):
            yield [(128+(x-128)*.38, 100+(y-128)*.38) for x, y in path]
    elif system.startswith("Source Code"):
        yield from source_mark_paths(100, 1)
    elif system.endswith("(Non Game)"):
        yield box(78, 70, 100, 60)
        yield box(84, 76, 88, 48)
        yield box(88, 104, 80, 16)
        for y in (82, 95, 108):
            yield box(94, y, 6, 6)
    elif system.endswith("(Updates and DLC)"):
        yield [(107, 69), (128, 69), (128, 90), (139, 90),
               (117.5, 120), (96, 90), (107, 90)]
        yield box(96, 122, 42, 9, 4.5)
        yield rounded_cross(154, 105, 11, 5, False)
    elif system.endswith("(Groupees)"):
        yield box(94, 66, 68, 68, 8)
        yield (arc(130, 100, 24, 0.41, 3.46, 60)
               + arc(130, 100, 15, 3.46, .52, 48)
               + [(140, 105), (130, 105), (130, 98), (148, 98), (148, 116)])
    elif system.endswith("(JAST USA)"):
        yield arc(128, 100, 36, 0, 4, 80)[:-1]
        yield outline((108, 116), (111, 110), (132, 116, 128, 77, 146, 81),
                      (139, 100), (134, 115, 123, 122, 108, 116))
    elif system.endswith("(Desura)"):
        yield outline((94, 87), (98, 80, 108, 78, 115, 79), (108, 74),
                      (120, 71, 133, 76, 136, 79), (132, 72), (151, 81),
                      (168, 93), (162, 94), (168, 106), (165, 115), (161, 112),
                      (159, 131, 109, 136, 101, 111), (96, 115), (96, 105),
                      (90, 106), (90, 96, 97, 91, 103, 87))
        yield [(105, 73), (108, 54), (116, 69), (111, 68), (112, 74)]
        yield [(144, 73), (158, 59), (155, 83)]
        yield arc(128, 103, 17, 0, 4, 48)[:-1]
        yield outline((128, 93), (142, 102, 130, 115, 122, 105),
                      (127, 104), (124, 96))
    elif system.endswith("(Hentai)"):
        for x in (94, 162):
            yield arc(x, 100, 15, 0, 4, 40)[:-1]
            yield [(x, 92), (x, 104), (x+8, 104)] + arc(x, 100, 9, .3, 3, 28)
        yield outline((114, 115), (107, 76, 149, 76, 142, 115), (128, 112))
        yield outline((119, 106), (119, 86, 137, 86, 137, 106), (128, 104))
    elif "(Discs)" not in system:
        unknown = system.endswith("(Unknown)")
        x = 86 if unknown else 98
        yield [(x, 84), (x+23, 98), (x+23, 104), (x, 118), (x, 111),
               (x+16, 101), (x, 91)]
        if system.endswith("(Misc)"):
            for x in (128, 140, 152):
                yield box(x, 112, 6, 6, 1)
        elif unknown:
            yield outline((114, 88), (129, 78, 145, 90, 131, 101),
                          (128, 103), (128, 107), (121, 107),
                          (119, 99, 130, 98, 128, 93), (127, 90, 122, 91, 117, 94))
            yield arc(124, 114, 4, 0, 4, 24)[:-1]
            yield box(140, 112, 30, 6)
        else:
            yield box(128, 112, 30, 6)


def ibm_paths(system, content):
    if content:
        if "(Flash Media)" in system:
            yield from classic_media("Flash Media")
            return
        if "(Discs)" in system and "(Non Game)" not in system:
            yield from browser_paths("disc.png")
            if system.endswith("(Adult)"):
                for path in pc_badge(system):
                    yield [(x, y-32) for x, y in path]
            return
        yield from folded_page_paths(72, 56, 112, 144)
        if system != "IBM - PC and Compatibles":
            for path in pc_badge(system):
                yield [(128+(x-128)*.84, 150+(y-100)*.84) for x, y in path]
        return

    # Slightly bowed CRT casing, swivel neck and pedestal.
    side = (curve((128, 20), (96, 20), (65, 21), (44, 22))
            + arc(44, 30, 8, 3, 2)
            + curve((36, 30), (33, 75), (33, 137), (36, 184))
            + arc(44, 184, 8, 2, 1)
            + curve((44, 192), (67, 193), (98, 194), (128, 194)))
    yield side + mirrored(side)
    yield box(60, 41, 136, 120, 9)
    yield box(184, 172, 12, 12, 2)
    yield curve((98, 197), (103, 207), (153, 207), (158, 197))
    yield [(51, 215), (71, 197)] + curve(
        (93, 197), (99, 212), (157, 212), (163, 197)) + [(185, 197), (205, 215)]
    yield box(51, 219, 154, 17, 1)
    yield from pc_badge(system)


def pc_family_paths(system, content):
    model = system.split(" - ")[-1]
    if "IBM - " in system:
        yield from ibm_paths(system, content)
    elif content:
        if model == "FM Towns":
            yield from browser_paths("disc.png")
        elif model in ("MZ-2200", "MZ-700", "Pasopia"):
            yield from classic_media("BBC Micro" if model == "Pasopia" else "Atom")
        elif model == "Loopy":
            yield (curve((20, 52), (20, 30), (236, 30), (236, 52))
                   + [(236, 204), (220, 204), (220, 220), (36, 220), (36, 204), (20, 204)])
            for d in (0, 4):
                side = (curve((128, 48+d), (84, 48+d), (36+d, 48+d), (36+d, 58+d))
                        + curve((36+d, 122-d), (36+d, 131-d), (73, 132-d), (128, 132-d)))
                yield side + mirrored(side)
            for x in (60, 168):
                yield box(x, 160, 32, 8, 4)
            for x in (108, 152):
                yield [(x-4, 156), (x+4, 156), (x, 164)]
        elif model == "PV-1000":
            yield box(20, 60, 216, 136)
            yield [(32, 60), (36, 60), (36, 184), (220, 184),
                   (220, 60), (224, 60), (224, 188), (32, 188)]
            for x in (20, 232):
                for y in range(72, 92, 8):
                    yield box(x, y, 4, 4)
        elif model == "Visicom":
            yield box(34, 57, 188, 38, 4)
            yield [(34, 99), (126, 99), (80, 136), (34, 136)]
            yield [(34, 140), (74, 140), (34, 174)]
            yield [(43, 177), (133, 99), (216, 99), (118, 177)]
            yield [(130, 177), (177, 140), (222, 140), (222, 177),
                   (195, 177), (195, 152), (185, 152), (185, 177)]
            yield [(182, 136), (222, 103), (222, 136)]
            yield box(58, 183, 140, 16, 3)
        else:
            yield from computer_media("C64" if model == "VirtualXT" else "128")
    elif model == "Loopy":
        side = (curve((128, 72), (64, 72), (20, 78), (20, 110))
                + curve((20, 110), (18, 152), (34, 195), (80, 177))
                + curve((80, 177), (95, 171), (110, 168), (128, 168)))
        yield side + mirrored(side)
        yield rounded_cross(70, 118, 16, 6, False)
        for x, y in ((158, 146), (174, 126), (190, 110), (214, 102), (167, 107)):
            yield arc(x, y, 10 if x != 167 else 7, 0, 4, 32)[:-1]
    elif model == "PV-1000":
        yield (arc(72, 28, 8, 2, 3) + arc(184, 28, 8, 3, 4)
               + arc(128, 172, 64, 0, 2, 64))
        for x in (64, 184):
            for y in range(40, 140, 8):
                yield box(x, y, 8, 4)
        yield box(76, 52, 104, 24)
        for x in (100, 154):
            yield arc(x, 104, 16, 0, 4, 40)[:-1]
        yield arc(128, 176, 48, 0, 4, 64)[:-1]
        yield box(108, 140, 40, 68, 20)
        yield arc(128, 176, 16, 0, 4, 40)[:-1]
    elif model == "DOS":
        side = (curve((128, 19), (34, 19), (20, 32), (20, 128))
                + curve((20, 128), (20, 224), (34, 237), (128, 237)))
        yield side + mirrored(side)
        # Interlocking DOS letters, with clear gaps through the O.
        yield outline((43, 78), (55, 74, 79, 74, 95, 78), (82, 94), (62, 95),
                      (62, 163), (101, 173, 114, 147, 112, 121),
                      (112, 108, 117, 101, 125, 99), (145, 169, 110, 191, 45, 181),
                      (40, 165, 40, 96, 43, 78))
        yield outline((135, 75), (99, 67, 68, 101, 86, 157),
                      (111, 152, 83, 96, 123, 92))
        yield outline((162, 131), (137, 134, 128, 85, 165, 76),
                      (190, 68, 212, 85, 216, 105), (195, 109),
                      (177, 69, 144, 102, 162, 131))
        yield outline((136, 151), (153, 151), (163, 183, 220, 165, 193, 139),
                      (193, 124), (222, 122, 228, 177, 192, 182),
                      (163, 188, 134, 177, 136, 151))
        yield outline((166, 105), (183, 99), (195, 116, 188, 143, 180, 157),
                      (169, 156), (160, 150), (173, 137, 169, 113, 166, 103))
        yield outline((116, 182), (123, 178, 128, 172, 131, 165),
                      (134, 173, 139, 179, 144, 182), (136, 185, 125, 185, 116, 182))
    elif model == "VirtualXT":
        yield box(50, 29, 156, 114, 7)
        yield box(67, 43, 122, 87, 5)
        yield box(77, 53, 87, 68, 3)
        yield box(173, 53, 8, 8)
        for y in (95, 108):
            yield arc(177, y, 3, 0, 4, 20)[:-1]
        for x in (74, 164):
            yield box(x, 147, 18, 7, 2)
        yield box(20, 158, 216, 70, 8)
        for x in range(34, 104, 7):
            yield box(x, 194, 4, 24, 2)
        yield box(115, 171, 106, 44, 4)
        for x in (122, 174):
            yield box(x, 189, 40, 6, 2)
            yield box(x+13, 184, 14, 5, 1)
            yield box(x+13, 195, 14, 6, 1)
    elif model == "MZ-2200":
        yield [(9, 10), (247, 10), (247, 124), (242, 144), (247, 160),
               (247, 246), (9, 246), (9, 160), (14, 144), (9, 124)]
        yield [(16, 10), (20, 10), (20, 136), (236, 136), (236, 10),
               (240, 10), (240, 140), (16, 140)]
        for x in range(32, 224, 22):
            for y in range(22, 65, 6):
                yield box(x, y, 13, 3, 1)
        yield box(20, 99, 216, 3)
        yield box(138, 116, 92, 20)
        for y in (121, 127, 133):
            yield box(143, y, 82, 2)
        yield box(17, 158, 222, 76, 4)
        yield from keyboard_rows(24, 167, 15, 4, 10, 12)
        for x in range(188, 232, 11):
            for y in range(177, 221, 11):
                yield box(x, y, 8, 8)
    elif model == "MZ-700":
        yield box(8, 36, 240, 173)
        yield box(17, 40, 220, 83)
        yield box(17, 81, 220, 3)
        yield box(17, 103, 220, 3)
        for x in (70, 161):
            yield box(x, 40, 3, 41)
        yield box(82, 51, 68, 20)
        yield box(86, 54, 60, 3)
        yield box(175, 51, 38, 20)
        for x in (182, 206):
            yield arc(x, 61, 3, 0, 4, 20)[:-1]
        yield box(144, 87, 12, 12)
        yield box(147, 90, 6, 6)
        yield box(161, 85, 49, 18)
        for x in range(164, 208, 9):
            yield box(x, 89, 6, 10, 1)
        yield from keyboard_rows(20, 134, 15, 5, 11, 11)
        yield rounded_cross(218, 172, 11, 4, False)
    elif model == "Visicom":
        yield box(16, 64, 224, 16, 4)
        yield box(92, 67, 72, 10, 1)
        yield box(16, 83, 224, 30, 4)
        yield box(78, 87, 100, 21, 2)
        yield box(16, 117, 224, 75, 4)
        yield box(22, 126, 212, 50)
        for x in (24, 197):
            for row in range(4):
                for col in range(3 if row < 3 else 1):
                    yield box(x+12*col, 129+row*11, 10, 9, 1)
        yield box(61, 133, 134, 3)
        for x in (141, 157, 173):
            yield box(x, 168, 13, 4, 2)
    elif model == "Pasopia":
        yield box(8, 53, 240, 38, 2)
        yield box(14, 58, 18, 26, 2)
        for y in (64, 76):
            yield box(20, y, 6, 5, 2)
        for x in range(39, 161, 8):
            yield box(x, 53, 2, 38)
        yield box(170, 62, 70, 19, 3)
        yield box(8, 97, 240, 106)
        yield box(13, 101, 230, 94, 4)
        yield box(16, 104, 224, 88, 2)
        yield from keyboard_rows(23, 110, 10, 4, 16, 16)
        for x in (200, 213, 226):
            for y in range(110, 190, 16):
                yield box(x, y, 10, 10, 2)
    elif model in ("FM Towns", "FM-7", "FMR50", "X1", "X68000"):
        if model == "FM-7":
            yield box(12, 48, 232, 159, 2)
            for y in range(53, 78, 5):
                yield box(16, y, 178, 2)
                yield box(230, y, 10, 2)
            yield box(196, 53, 32, 27)
            yield box(200, 55, 24, 18)
            yield box(206, 65, 12, 5)
            top = 115
        elif model == "FM Towns":
            yield box(8, 56, 240, 144, 6)
            yield box(15, 63, 226, 130, 8)
            yield box(18, 66, 220, 124, 6)
            top = 84
        elif model == "FMR50":
            yield box(8, 64, 240, 124, 5)
            yield box(13, 70, 230, 108, 5)
            yield box(16, 73, 224, 102, 3)
            yield box(47, 76, 187, 12, 1)
            yield box(49, 78, 183, 8)
            top = 92
        else:
            top = 94
            yield box(20, 84, 216, 89, 4)
        pitch = 14 if model in ("FM Towns", "FM-7") else 11
        left = 24 if model != "FM Towns" else 26
        for col in range(13):
            if col < 5 or model not in ("X1", "X68000"):
                yield box(left+col*13, top, 10, 7, 1)
        yield from keyboard_rows(left, top+pitch, 13, 4, 13, pitch)
        for x in (197, 208, 219):
            for row in range(6):
                if model == "FM Towns" and row == 3:
                    continue
                yield box(x, top+row*pitch, 8, pitch-4, 1)
        if model == "X68000":
            for x in range(94, 187, 12):
                yield box(x, 96, 8, 5, 1)
    else:
        raise ValueError(model)


def portable_buttons(*buttons):
    for x, y, r in buttons:
        yield arc(x, y, r, 0, 4, 40 if r >= 7 else 24)[:-1]


def portable_download(cx, cy, scale):
    for path in ([(-23, -32), (5, -32), (5, 4), (17, 4),
                  (-9, 36), (-35, 4), (-23, 4)],
                 box(-35, 42, 52, 5, 2.5), rounded_cross(20, 28, 9, 4, False)):
        yield [(cx+x*scale, cy+y*scale) for x, y in path]


def android_mark(system, content):
    if system.endswith("(Misc)"):
        if content:
            yield [(128, 117), (155, 130), (128, 144), (101, 130)]
            side = [(98, 134), (126, 148), (126, 183), (98, 169)]
            yield side
            yield mirrored(side)
        else:
            yield ([(94, 95)] + arc(128, 104, 35, 2.17, 2.62)
                   + [(104, 64), (108, 62)] + arc(128, 104, 35, 2.72, 3.28)
                   + [(148, 62), (152, 64)] + arc(128, 104, 35, 3.38, 3.83))
            yield from portable_buttons((113, 84, 3.5), (143, 84, 3.5))
        return
    cy = 150 if content else 101
    if system.endswith("(Amazon Appstore)"):
        a = outline((110, -15), (110, -32, 144, -36, 144, -16),
                    (144, 5), (148, 10), (141, 16), (136, 11),
                    (108, 31, 94, -9, 133, -10), (133, -16),
                    (133, -23, 122, -23, 121, -15))
        counter = outline((133, -3), (133, 13, 118, 10, 120, 3), (121, -1, 126, -3, 133, -3))
        smile = outline((98, 16), (114, 28, 139, 29, 152, 18),
                        (147, 17), (159, 12, 161, 17, 154, 26),
                        (155, 20), (141, 37, 112, 33, 98, 16))
        for path in (a, counter, smile):
            yield [(x, y+cy) for x, y in path]
    else:
        yield box(98, cy-30, 60, 60, 20)
        yield ([(111, cy-8)] + arc(128, cy-8, 10, 2, 4, 24)
               + [(145, cy-8), (143, cy+12), (139, cy+17), (117, cy+17), (113, cy+12)])
        yield arc(128, cy-8, 6, 2, 4)


def mobile_device_paths(system, content):
    digital = "(Digital)" in system
    source = system.startswith("Source Code")
    if system.startswith("Google - Android"):
        if content:
            yield from folded_page_paths(72, 56, 112, 144)
        else:
            yield arc(88, 39, 18, 2, 3) + arc(168, 39, 18, 3, 4) + [(186, 174), (70, 174)]
            yield box(117, 32, 22, 5, 2.5)
            yield box(80, 44, 96, 116, 5)
            yield ([(70, 182), (111, 182), (113, 193), (143, 193), (145, 182), (186, 182)]
                   + arc(168, 217, 18, 0, 1) + arc(88, 217, 18, 1, 2))
            for x in range(86, 171, 21):
                yield from portable_buttons((x, 208, 6))
        yield from android_mark(system, content)
        return
    if content:
        if system == "Mobile - Symbian":
            yield (arc(82, 57, 18, 2, 3) + arc(158, 57, 18, 3, 4)
                   + [(176, 88), (192, 104), (192, 118), (183, 118), (183, 134),
                      (192, 142), (192, 192)] + curve((192, 192), (152, 184), (104, 184), (64, 192)))
            yield (curve((64, 200), (104, 192), (152, 192), (192, 200))
                   + arc(184, 207, 8, 0, 1) + arc(72, 207, 8, 1, 2))
        elif system == "Mobile - Pocket PC":
            yield from browser_paths("disc.png")
        elif system == "Palm Inc - PalmPilot":
            yield from classic_media("Macintosh")
        else:
            yield from folded_page_paths(72, 56, 112, 144)
            if source:
                yield from source_mark_paths(151, .86)
        return

    if "Pocket PC" in system:
        yield from platform_paths("Microsoft - Pocket PC", False)
    elif system == "Mobile - J2ME":
        side = (curve((128, 12), (86, 12), (76, 15), (76, 25))
                + curve((76, 231), (76, 241), (86, 244), (128, 244)))
        yield side + mirrored(side)
        yield box(117, 24, 22, 8, 4)
        yield box(95, 50, 66, 68, 1)
        yield box(88, 132, 22, 24, 4)
        yield box(146, 132, 22, 24, 4)
        yield from portable_buttons((128, 144, 12))
        for x in (88, 116, 144):
            for y in range(166, 216, 16):
                yield box(x, y, 24, 11, 4)
        return
    elif system == "Mobile - Symbian":
        yield (curve((82, 14), (92, 8), (164, 8), (174, 14))
               + curve((174, 176), (163, 183), (93, 183), (82, 176)))
        yield box(92, 32, 72, 94, 4)
        yield box(120, 17, 16, 5, 2)
        yield box(147, 15, 11, 13, 3)
        yield box(92, 138, 72, 34, 6)
        for x in (100, 140):
            yield box(x, 144, 16, 22, 3)
        yield box(119, 144, 18, 22, 3)
        yield box(124, 150, 8, 10, 2)
        yield ([(86, 184), (91, 184), (91, 237), (165, 237), (165, 184), (170, 184)]
               + curve((170, 244), (152, 248), (104, 248), (86, 244)))
        for x in (96, 120, 144):
            for y in range(190, 234, 13):
                yield box(x, y, 16, 6, 1)
        return
    else:
        side = (arc(70, 32, 12, 3, 2)
                + curve((58, 210), (58, 242), (114, 236), (128, 236)))
        yield side + mirrored(side)
        yield box(73, 40, 110, 143, 7)
        for x in (82, 105, 151, 174):
            yield from portable_buttons((x, 205, 8))
        for y in (196, 208):
            yield box(120, y, 16, 7, 3)
    if digital:
        yield from portable_download(128, 109, .83)
    elif source:
        yield from source_mark_paths(108, 1.1)


def portable_media(model):
    if model == "Analogue Pocket":
        yield [(44, 32), (196, 32), (196, 40), (212, 40), (212, 128),
               (208, 128), (208, 224), (48, 224), (48, 128), (44, 128)]
        yield box(64, 44, 128, 32, 16)
        yield box(72, 52, 112, 16, 8)
        yield box(64, 88, 128, 112, 4)
        yield box(72, 96, 112, 96, 3)
        yield [(116, 204), (140, 204), (128, 220)]
    elif model == "Arduboy":
        yield box(36, 82, 184, 92, 1)
        yield [(107, 157), (107, 120), (128, 98), (149, 120),
               (149, 157), (143, 157), (143, 132), (113, 132), (113, 157)]
        yield [(113, 125), (128, 109), (143, 125)]
    elif model == "Tamagotchi P1":
        # The LCD character uses a fixed grid of square cells.
        rows = (".....#####....", "....#.....#...", ".###.#...#.#..", "#...........#.",
                ".###........#.", "#...........#.", ".###........#.", "...#....#.#..#",
                "...#....#.#..#", "...#.....#...#", "....#.......#.", ".....#.###.#..",
                ".....#.#.#.#..", "......#...#...")
        for y, row in enumerate(rows):
            for run in re.finditer("#+", row):
                yield box(16+16*run.start(), 16+16*y, 16*len(run.group()), 16)
    elif model.startswith("WonderSwan"):
        side = (arc(32, 65, 5, 3, 2) + [(27, 154), (31, 158), (31, 169),
                (36, 173), (36, 180)] + arc(36, 190, 8, 2, 1))
        yield side + mirrored(side)
        yield box(72, 73, 112, 8, 4)
        yield box(32, 89, 192, 72, 4)
        yield box(40, 97, 176, 56, 3)
        yield box(40, 168, 176, 4)
        for x in range(44, 216, 8):
            yield box(x, 172, 4, 16)
    elif model == "Pocket Challenge V2":
        yield box(20, 64, 216, 136, 3)
        for y in (71, 79, 87):
            yield box(84, y, 88, 4, 2)
        yield box(44, 96, 168, 68, 4)
        yield box(48, 100, 160, 60, 2)
        for x in range(28, 228, 8):
            yield box(x, 180, 4, 14)
    elif model == "Pocket Challenge W":
        yield box(13, 16, 230, 224, 5)
        yield box(42, 68, 172, 36, 18)
        yield box(42, 112, 172, 100, 4)
        yield box(46, 116, 164, 92, 2)
    elif model == "Gamate":
        yield box(52, 12, 152, 232)
        yield box(60, 36, 136, 128)
        yield arc(128, 32, 16, 2, 4)
        for x in (74, 182):
            yield [(x-6, 16), (x+6, 16), (x+6, 24), (x+11, 24),
                   (x, 32), (x-11, 24), (x-6, 24)]
        for x in range(62, 196, 8):
            for y in (216, 228):
                yield box(x, y, 4, 8, 2)
    elif model == "Game Pocket Computer":
        yield box(24, 16, 208, 40)
        yield box(24, 64, 208, 176)
        yield box(44, 88, 168, 116)
        yield box(48, 92, 160, 108)
    elif model.startswith("GP2X"):
        yield from sd_card_paths()
        if "(Digital)" in model:
            yield from portable_download(130, 120, .97)
    elif model == "GP32":
        yield [(40, 20), (216, 20), (216, 236), (64, 236), (40, 210)]
        yield [(64, 20)] + arc(74, 70, 10, 2, 1) + arc(182, 70, 10, 1, 0) + [(192, 20)]
        yield [(68, 20)] + arc(74, 70, 6, 2, 1) + arc(182, 70, 6, 1, 0) + [(188, 20)]
        yield box(64, 128, 128, 84, 4)
        # Split each contact at the same smooth wave.
        def wave(x):
            u = (x-68)/116
            return 157+18*u*u*(3-2*u)

        for x in range(68, 188, 12):
            edge = [(u, wave(u)) for u in range(x, x+9, 2)]
            yield [(x, 132), (x+8, 132)] + edge[::-1]
            yield [(u, v+8) for u, v in edge] + [(x+8, 208), (x, 208)]
    elif model == "Game Master":
        yield [(20, 22), (236, 22), (236, 205), (220, 205), (220, 214),
               (228, 214), (228, 234), (28, 234), (28, 214), (36, 214), (36, 205), (20, 205)]
        yield box(44, 62, 168, 128, 6)
        yield box(48, 66, 160, 120, 3)
    elif model in ("Mega Duck", "Mega-Duck"):
        yield (curve((44, 32), (57, 28), (199, 28), (212, 32))
               + [(212, 200), (204, 200), (204, 226), (52, 226), (52, 200), (44, 200)])
        yield box(60, 58, 136, 134, 5)
        yield box(68, 66, 120, 118, 2)
        for x in range(58, 200, 8):
            yield box(x, 200, 4, 20, 1)
    elif model.startswith(("N-Gage", "N Gage")):
        yield arc(56, 32, 6, 2, 3) + [(180, 26), (206, 52)] + arc(
            200, 228, 6, 0, 1) + arc(56, 228, 6, 1, 2)
        yield [(80, 53), (87, 32), (94, 53)]
        yield box(63, 59, 130, 163, 8)
        yield box(71, 67, 114, 147, 4)
        if "WIP" in model:
            yield from traffic_cone(128, 140, 1)
    elif model == "Game.com":
        side = curve((128, 22), (78, 22), (34, 26), (20, 30)) + [(20, 220), (28, 238)]
        yield side + mirrored(side)
        yield box(32, 54, 192, 104, 4)
        yield box(36, 58, 184, 96, 2)
        yield [(106, 198), (150, 198), (128, 218)]
    elif model == "Supervision":
        yield [(20, 22), (236, 22), (236, 210), (228, 210), (228, 238),
               (28, 238), (28, 218), (36, 218), (36, 210), (20, 210)]
        yield box(36, 74, 184, 112, 3)
        yield box(40, 78, 176, 104, 2)
    else:
        raise ValueError(model)


def traffic_cone(cx, cy, scale):
    for path in ([(-10, -15), (-5, -36), (5, -36), (10, -15)],
                 outline((-14, -4), (0, -2), (14, -4), (21, 12),
                         (11, 19, -11, 19, -21, 12)),
                 outline((-22, 8), (-25, 16), (-14, 24, 14, 24, 25, 16),
                         (22, 8), (31, 8), (38, 27), (35, 32), (-35, 32), (-38, 27), (-31, 8))):
        yield [(cx+x*scale, cy+y*scale) for x, y in path]


def portable_paths(system, content):
    model = system.split(" - ")[-1]
    if system == "Handheld Electronic Game":
        yield from game_watch_paths(content)
    elif system.startswith(("Mobile - ", "Source Code - Mobile", "Palm Inc", "Google - Android")):
        yield from mobile_device_paths(system, content)
    elif content:
        yield from portable_media(model)
    elif model == "Analogue Pocket":
        yield box(62, 18, 132, 220, 7)
        yield box(67, 23, 122, 113, 2)
        yield rounded_cross(88, 166, 10, 4, False)
        yield from portable_buttons((162, 152, 6), (176, 166, 6), (148, 166, 6), (162, 180, 6))
        for x in (116, 128, 140):
            yield from portable_buttons((x, 215, 3.5))
    elif model == "Arduboy":
        yield box(60, 20, 136, 216, 8)
        yield box(86, 39, 87, 49, 2)
        yield [(86, 91), (173, 91), (154, 99), (105, 99)]
        yield box(116, 102, 27, 4)
        for x in (74, 182):
            for y in (32, 224):
                yield from portable_buttons((x, y, 4.5))
        yield from portable_buttons((153, 164, 10), (176, 153, 10))
        for i in range(4):
            path = [(-10, -27), (-7, -30), (7, -30), (10, -27), (10, -15),
                    (3, -7), (-3, -7), (-10, -15)]
            for _ in range(i):
                path = [(-y, x) for x, y in path]
            yield [(97+x, 154+y) for x, y in path]
    elif model == "Tamagotchi P1":
        side = (arc(128, 34, 14, 3, 2)
                + curve((114, 37), (25, 65), (10, 236), (128, 236)))
        yield side + mirrored(side)
        yield box(79, 84, 98, 92, 12)
        yield from portable_buttons((128, 35, 5))
        for x, y in ((98, 202), (128, 208), (158, 202)):
            yield box(x-7, y-9, 14, 18, 7)
    elif model.startswith("WonderSwan"):
        color = model.endswith("Color")
        if color:
            yield outline((16, 86), (18, 60, 44, 69, 68, 61),
                          (89, 56, 103, 68, 128, 68), (154, 68, 170, 55, 193, 62),
                          (220, 68), (240, 70, 241, 76, 240, 94), (240, 171),
                          (241, 193, 209, 189, 193, 194), (171, 201, 144, 192, 119, 192),
                          (94, 192, 83, 196, 48, 196), (12, 196, 17, 162, 16, 86))
            yield box(84, 96, 100, 64)
            yield from portable_buttons((214, 168, 7), (225, 157, 7))
        else:
            side = (curve((128, 68), (24, 68), (20, 65), (20, 103))
                    + curve((20, 103), (15, 186), (21, 188), (70, 188)))
            yield side + mirrored(side)
            yield box(84, 92, 100, 64)
            yield from split_pad(212, 156, 16, 2.5)
        for y in (96, 159):
            for x, dy in ((33, 0), (59, 0), (46, -13), (46, 13)):
                yield from portable_buttons((x, y+dy, 8))
        for x in ((88, 108, 128) if color else (88, 108)):
            yield box(x, 176 if color else 172, 12, 4, 2)
    elif model.startswith("Pocket Challenge"):
        v2 = model.endswith("V2")
        if v2:
            side = (arc(40, 74, 14, 3, 2)
                    + curve((20, 162), (19, 183), (33, 196), (52, 196)))
            yield side + mirrored(side)
            yield (arc(79, 82, 11, 3, 2) + [(71, 145)]
                   + curve((71, 145), (71, 165), (185, 165), (185, 145))
                   + arc(177, 82, 11, 4, 3))
            yield from portable_buttons((44, 126, 8), (44, 157, 8), (56, 112, 4),
                                        (200, 112, 4), (198, 159, 9), (210, 142, 9), (222, 125, 9))
            yield box(27, 136, 34, 11, 5)
        else:
            side = (arc(28, 76, 12, 3, 2) + arc(40, 168, 28, 2, 1))
            yield side + mirrored(side)
            yield box(36, 68, 184, 56, 18)
            yield from portable_buttons((59, 160, 24), (212, 172, 8))
            yield rounded_cross(59, 160, 17, 2, True)
            yield box(20, 128, 12, 8, 4)
            yield outline((146, 166), (162, 139, 211, 121, 218, 139),
                          (221, 148, 215, 150, 203, 150), (181, 151, 174, 166, 160, 180),
                          (150, 185, 140, 176, 146, 166))
    elif model == "Gamate":
        side = (curve((128, 56), (33, 56), (12, 62), (12, 111))
                + curve((12, 111), (8, 187), (15, 196), (59, 196)) + [(128, 200)])
        yield side + mirrored(side)
        yield box(80, 68, 96, 102, 4)
        yield from portable_buttons((48, 144, 20), (200, 152, 8), (216, 136, 8))
        for x in (194, 214):
            yield [(x, 100), (x+7, 93), (x+10, 96), (x+3, 103)]
    elif model == "Game Pocket Computer":
        yield box(12, 53, 232, 150, 2)
        yield box(20, 55, 216, 97)
        yield box(80, 76, 84, 68)
        yield box(192, 80, 28, 40)
        yield box(228, 64, 8, 68)
        yield from portable_buttons((44, 176, 16))
        for y in (120, 132):
            yield box(36, y, 16, 7)
        for x in (200, 220):
            for y in (136, 160, 180):
                yield box(x, y, 12, 8)
    elif model.startswith("GP"):
        if model == "GP32":
            side = (curve((128, 62), (27, 62), (20, 71), (20, 132))
                    + curve((20, 132), (20, 202), (57, 196), (128, 190)))
            yield side + mirrored(side)
            yield box(76, 82, 104, 80)
            yield rounded_cross(44, 106, 7, 6, False)
            yield from portable_buttons((54, 132, 6), (217, 104, 6), (206, 114, 6), (202, 134, 6))
        else:
            yield box(12, 60, 232, 136, 28)
            for inset in (0, 4):
                yield box(16+inset, 63+inset, 224-2*inset, 116-2*inset, 22-inset)
            yield box(70, 76, 116, 88, 2)
            yield box(70, 183, 116, 8, 4)
            yield from split_pad(42, 106, 18, 2.5)
            yield box(28, 140, 28, 8, 4)
            yield from portable_buttons((214, 94, 6), (202, 106, 6), (226, 106, 6), (214, 118, 6))
            for x in (202, 218):
                yield [(x, 145), (x+8, 137), (x+12, 141), (x+4, 149)]
            if "(Digital)" in model:
                yield from portable_download(130, 116, .55)
    elif model == "Game Master":
        yield outline((38, 72), (218, 72), (225, 77), (236, 158),
                      (237, 174, 223, 184, 209, 184), (47, 184),
                      (30, 184, 18, 171, 20, 156), (30, 80))
        yield box(104, 96, 48, 56)
        yield [(53+.95*x-.31*y, 159+.31*x+.95*y) for x, y in rounded_cross(0, 0, 8, 3, False)]
        yield from portable_buttons((200, 164, 8), (220, 148, 8), (204, 120, 4), (216, 116, 4))
    elif model in ("Mega-Duck", "Mega Duck"):
        side = (curve((128, 12), (58, 12), (54, 15), (54, 36))
                + [(54, 74), (60, 109), (54, 138)]
                + curve((54, 209), (54, 245), (75, 244), (128, 244)))
        yield side + mirrored(side)
        for x in (49, 202):
            yield box(x, 86, 5, 39, 2.5)
        yield outline((70, 42), (72, 32, 80, 32, 128, 32), (176, 32, 184, 32, 186, 42),
                      (188, 130, 185, 133, 128, 133), (71, 133, 68, 130, 70, 42))
        yield rounded_cross(91, 170, 18, 8, False)
        yield from portable_buttons((91, 155, 5), (91, 185, 5), (76, 170, 5), (106, 170, 5),
                                    (145, 161, 10), (174, 157, 10))
        for x in (132, 160):
            yield [(x, 190), (x+23, 186), (x+24, 191), (x+1, 195)]
    elif model.startswith(("N-Gage", "N Gage")):
        second = model.endswith("2.0")
        side = (curve((128, 64 if second else 71), (32, 71), (20, 75), (20, 128))
                + curve((20, 128), (20, 161), (76, 185), (128, 185)))
        yield side + mirrored(side)
        if second:
            yield box(95, 83, 66, 85, 3)
            yield rounded_cross(62, 112, 8, 6, False)
            yield from portable_buttons((78, 134, 5))
        else:
            yield box(90, 77, 76, 85, 23)
            yield from split_pad(54, 105, 14, 2)
        # Curved keypad rows follow the shell, narrowing at the ends.
        for row in range(6):
            for col in range(3):
                if col == 2 and row in (0, 5):
                    continue
                x = 174+col*15-(row-2)**2*.65
                y = 84+14*row
                tilt = (row-2.5)*.11
                key = [(x+u-tilt*v, y+v+tilt*(u+col*8))
                       for u, v in box(0, 0, 11, 10, 2)]
                yield key
                if (row >= 3 and not second) or (row >= 4 and second):
                    yield mirrored(key)
        if "WIP" in model:
            yield from traffic_cone(128, 35, .68)
    elif model == "Game.com":
        yield box(20, 70, 216, 80, 10)
        yield box(76, 84, 100, 64)
        yield box(88, 88, 76, 56)
        yield from portable_buttons((54, 126, 16), (188, 88, 4), (190, 110, 6),
                                    (210, 106, 6), (194, 126, 6), (214, 122, 6))
        yield rounded_cross(54, 126, 11, 4, False)
        yield box(20, 154, 216, 32, 5)
        yield outline((62, 168), (96, 160, 160, 160, 194, 168), (160, 177, 96, 177, 62, 168))
        yield box(116, 165, 24, 6, 3)
    elif model == "Supervision":
        yield box(60, 20, 136, 108, 6)
        yield box(92, 36, 72, 68)
        yield box(80, 128, 96, 16)
        yield (arc(76, 151, 7, 2, 3) + arc(180, 151, 7, 3, 4)
               + arc(147, 196, 40, 0, 1) + arc(109, 196, 40, 1, 2))
        yield rounded_cross(96, 176, 12, 4, False)
        yield from portable_buttons((140, 180, 8), (160, 172, 8))
        for x in (124, 144):
            yield box(x, 153, 14, 4, 2)
    else:
        raise ValueError(system)


def asset_paths(name):
    console = re.fullmatch(r"(?:Non-Redump - )?Sony - PlayStation(?: ([2-5]))?(-content)?[.]png", name)
    sega = re.fullmatch(r"(?:Non-Redump - )?Sega - (Mega Drive - Genesis|32X|Mega-CD - Sega CD|"
                        r"Sega Mega CD [+] Sega CD|Sega Saturn|Saturn|Master System - Mark III|SG-1000)"
                        r"(-content)?[.]png", name)
    system = re.sub(r"(?:-content)?[.]png$", "", name)
    content = name.endswith("-content.png")
    if (system.startswith(("Bandai - WonderSwan", "Benesse - Pocket Challenge",
                           "GamePark - ", "Google - Android", "Mobile - ", "Nokia - "))
            or system in ("Analogue - Analogue Pocket", "Arduboy Inc - Arduboy",
                          "Bandai - Tamagotchi P1", "Bit Corporation - Gamate",
                          "Epoch - Game Pocket Computer", "Handheld Electronic Game",
                          "Hartung - Game Master", "Mega Duck", "Palm Inc - PalmPilot",
                          "Source Code - Mobile - Palm OS", "Tiger - Game.com",
                          "Watara - Supervision", "Welback - Mega-Duck")):
        paths = portable_paths(system, content)
    elif (system.startswith(("Casio - ", "Fujitsu - ", "Sharp - ", "Toshiba - "))
            or "IBM - " in system or system in ("DOS", "VirtualXT")):
        paths = pc_family_paths(system, content)
    elif re.match(r"(?:(?:Source Code|Non[- ]Redump) - )?"
                r"(?:Acorn(?: RISC OS)?|Amstrad|Apple(?:-Bandai)?|BBC|Sinclair|Tangerine Computer Systems) - ", system):
        paths = classic_paths(system, content)
    elif (system.startswith(("MAME", "Capcom - CP System "))
            or system in ("Arcade Controller", "FBNeo - Arcade Games",
                          "Non Redump - Konami - Python 2", "SAMMY - Atomiswave")):
        paths = arcade_paths(system, content)
    elif re.match(r"(?:(?:Non[- ]Redump|Source Code|Unofficial) - )?(?:Microsoft|NEC|Commodore) - ", system):
        paths = platform_paths(re.sub(r"^Non[- ]Redump - ", "", system), content)
    elif system.startswith("Atari - ") or system in ("Non-Redump - Atari - Atari Jaguar CD", "Source Code - Atari - 8-bit Family"):
        paths = atari_paths(system, content)
    elif system == "Nintendo - e-Reader":
        paths = game_boy_paths("Nintendo - Game Boy Advance (e-Reader)", content)
    elif system == "Nintendo - Virtual Boy":
        paths = virtual_boy_paths(content)
    elif system == "Nintendo - Pokemon Mini":
        paths = pokemon_mini_paths(content)
    elif system == "Nintendo - Game & Watch":
        paths = game_watch_paths(content)
    elif system == "Nintendo - amiibo":
        paths = amiibo_paths(content)
    elif system == "Namco, Sega, Nintendo - TriForce (Cartridges)":
        paths = triforce_paths(content)
    elif system in ("Nintendo - Kiosk Video Compact Flash", "Nintendo - Switch",
                    "Nintendo - Wallpapers", "Nintendo - Misc"):
        paths = nintendo_other_paths(system, content)
    elif system in ("Nintendo - Family BASIC", "Nintendo - Family BASIC (Cartridge)",
                  "Nintendo - Family BASIC (Tapes)"):
        paths = family_basic_paths(system)
    elif system in ("Nintendo - Satellaview", "Nintendo - Sufami Turbo",
                    "Nintendo - Family Computer", "Nintendo - Family Computer Disk System",
                    "Nintendo - Family Computer Network System",
                    "Nintendo - Nintendo Entertainment System",
                    "Nintendo - Super Nintendo Entertainment System",
                    "Source Code - Nintendo - Nintendo Entertainment System",
                    "Source Code - Nintendo - Super Nintendo Entertainment System"):
        paths = nes_paths(system, name.endswith("-content.png"))
    elif system in ("Nintendo - GameCube", "Nintendo - Nintendo GameCube (NPDP Carts)",
                  "Non-Redump - Nintendo - Nintendo GameCube", "Source Code - Nintendo - GameCube",
                  "Nintendo - Nintendo 64", "Nintendo - Nintendo 64DD",
                  "Nintendo - Nintendo 64 (Mario no Photopi SmartMedia)"):
        paths = nintendo_controller_paths(system, name.endswith("-content.png"))
    elif re.fullmatch(r"(?:(?:Non-Redump|Unofficial) - )?Nintendo - Wii(?: U)?(?: [(]Digital[)].*)?", system):
        paths = wii_paths(system, name.endswith("-content.png"))
    elif re.fullmatch(r"(?:(?:Source Code|Unofficial) - )?Nintendo - (?:New )?Nintendo "
                    r"(?:3DS|DSi?)(?: .*)?", system):
        paths = ds_paths(system, name.endswith("-content.png"))
    elif re.fullmatch(r"(?:Source Code - )?Nintendo - Game Boy(?: Color| Advance"
                    r"(?: [(](?:Multiboot|Play-Yan|Video|e-Reader)[)])?)?", system):
        paths = game_boy_paths(system, name.endswith("-content.png"))
    elif system in ("SNK - Neo Geo", "SNK - Neo Geo CD",
                  "SNK - Neo Geo Pocket", "SNK - Neo Geo Pocket Color"):
        paths = neo_geo_paths(system, name.endswith("-content.png"))
    elif system in ("SEGA - NAOMI", "SEGA - NAOMI 2"):
        paths = naomi_paths(system.endswith(" 2"), name.endswith("-content.png"))
    elif system == "Non Redump - Sega - ALLS":
        paths = alls_paths(name.endswith("-content.png"))
    elif system == "Sega - Beena":
        paths = beena_paths(name.endswith("-content.png"))
    elif system == "Sega - PICO":
        paths = pico_paths(name.endswith("-content.png"))
    elif system in ("Sega - Dreamcast", "Non-Redump - Sega - Dreamcast", "Source Code - Sega - DreamCast"):
        paths = dreamcast_paths(name.endswith("-content.png"), system.startswith("Source Code"))
    elif system in ("Sega - VMU", "Sega - Dreamcast (Visual Memory Unit)"):
        paths = vmu_paths(name.endswith("-content.png"), system != "Sega - VMU")
    elif system == "Sega - Game Gear":
        paths = game_gear_paths(name.endswith("-content.png"))
    elif sega:
        paths = sega_console_paths(sega.group(1), bool(sega.group(2)))
    elif console:
        paths = (browser_paths("disc.png") if console.group(2)
                 else playstation_pad(int(console.group(1) or 1)))
    elif name.startswith(("Sony - PlayStation (PS one Classics)", "Sony - PlayStation 3 (",
                          "Unofficial - Sony - PlayStation 3 (", "Unofficial - Sony - PlayStation 4 (")):
        paths = ps_playlist_paths(name)
    elif name.startswith(("Sony - PocketStation", "Sony - PlayStation (PocketStation)")):
        paths = pocketstation_paths(name.endswith("-content.png"), "(PocketStation)" in name)
    elif name.startswith("Sony - PlayStation Mobile (PSN)"):
        paths = mobile_paths(name.endswith("-content.png"))
    elif name.startswith("Non Redump - Sony Electronic Book"):
        paths = electronic_book_paths(name.endswith("-content.png"))
    elif "Sony - PlayStation Portable" in name:
        paths = psp_paths(name)
    elif name.startswith("Sony - PlayStation Vita"):
        paths = vita_paths(name)
    elif name == "cursor.png":
        paths = reticle_paths()
    elif name == "dialog-slice.png":
        paths = [box(0, 0, 256, 256, 16)]
    elif name == "ai.png":
        # The robot tile occupies 68% of the normal navigation canvas.
        paths = ([(128+(x-128)*0.68, 128+(y-128)*0.68) for x, y in path]
                 for path in ai_tile_paths())
    elif name in ("Libretro - Pad.png", "core-input-remapping-options.png"):
        paths = remap_controller()
    elif name == "menu_ai.png":
        paths = sparkles()
    elif name in ("add-favorite.png", "favorites-content.png", "achievement-list.png",
                "default-content.png", "explore.png", "explore-content.png"):
        paths = content_paths(name)
    elif name in ("setting.png", "subsetting.png", "menu_apply_cog.png", "menu_apply_toggle.png"):
        paths = apply_paths(name)
    elif name in ("menu_override.png", "menu_overlay.png"):
        paths = overlay_paths(name)
    elif name in ("menu_room.png", "menu_room_lan.png", "menu_room_relay.png",
                "wifi.png", "signal-transfer.png"):
        paths = network_paths(name)
    elif name in ("core-options.png", "core-disk-options.png", "core-infos.png",
                "core-cheat-options.png",
                "core-shader-options.png"):
        paths = core_option_paths(name)
    elif name in ("savestate.png", "loadstate.png", "close.png", "reload.png",
                "undo.png", "screenshot.png", "rename.png", "on.png", "off.png",
                "arrow.png", "bluetooth.png"):
        paths = action_paths(name)
    elif name.startswith("input_"):
        paths = input_paths(name[6:-4])
    elif name in ("menu_drivers.png", "menu_latency.png", "menu_network.png",
                "menu_saving.png", "menu_updater.png", "menu_log.png",
                "menu_osd.png", "menu_ui.png", "menu_playlist.png", "menu_stream.png"):
        paths = system_settings_paths(name)
    elif name in ("menu_audio.png", "menu_mixer.png", "menu_power.png",
                "menu_shutdown.png", "menu_brightness.png", "menu_user.png",
                "menu_privacy.png", "menu_notifications.png",
                "menu_accessibility.png", "menu_help.png"):
        paths = settings_paths(name)
    elif name in ("retroarch.png", "settings.png", "history.png", "favorites.png",
                "add.png", "core.png", "database.png", "netplay.png", "lakka.png",
                "default.png", "menu_quickmenu.png"):
        paths = navigation_paths(name)
    elif name in ("file.png", "folder.png", "menu_browser.png", "zip.png",
                "image.png", "music.png", "movie.png", "menu_video.png",
                "disc.png", "images.png", "musics.png", "movies.png"):
        paths = browser_paths(name)
    elif name == "menu_hourglass.png":
        paths = hourglass_paths()
    elif name == "menu_achievements.png":
        paths = trophy_paths()
    elif name.startswith("menu_volume_"):
        paths = volume_paths(name)
    elif name in ("menu_add.png", "menu_exit.png", "menu_info.png", "menu_check.png"):
        paths = notification_paths(name)
    elif name in ("menu_pause.png", "run.png", "resume.png", "menu_frameskip.png",
                "menu_rewind.png", "menu_record.png", "queue_up.png", "queue_down.png",
                "queue_playing.png", "queue_paused.png", "queue_list.png"):
        paths = playback_paths(name)
    elif name == "clock.png" or name.startswith("battery-"):
        paths = status_paths(name)
    else:
        paths = None
    if paths is not None:
        for path in paths:
            yield [(round(x*16), round(y*16)) for x, y in path]
        return

    if name in ("signal-3.png", "signal-0.png"):
        for band in wifi_settings(name == "signal-0.png"):
            yield [(round(2048+(x-32)*46), round(2048+(y-32)*46))
                   for x, y in band]
        return

    yield from trace(Image.open(files[name]))


def same_crossings(a, b, c):
    """Can the two edges be joined without changing any sampled crossing?"""
    if a[1] > c[1]:
        a, c = c, a
    if not a[1] <= b[1] <= c[1]:
        return False

    def crossing(p, q, y, width):
        dy = q[1] - p[1]
        x = p[0]*dy + (y-p[1])*(q[0]-p[0])
        return (2*x + width*dy) // (2*width*dy)

    # In 1/16-pixel units, gfx_mono_band rounds x to one unit on
    # odd rows. menu_system_outline uses four or eight units at
    # MENU_ART_SIZE 256 or 128. Check both resolutions independently.
    for step, width in ((2, 1), (2, 4), (4, 8)):
        first = a[1] + (step//2 - a[1]) % step
        for y in range(first, c[1], step):
            p, q = (a, b) if y < b[1] else (b, c)
            if crossing(p, q, y, width) != crossing(a, c, y, width):
                return False
    return True


def compact_path(path):
    """Remove redundant vertices on all supported raster grids."""
    # Anchor the closed path at a corner so a straight run cannot
    # straddle the join. Even-odd fill is independent of winding.
    path = list(path)
    if not path:
        return []
    # Trace the left edge first to reduce scanline insertion work.
    area = sum(path[i-1][0]*y - x*path[i-1][1] for i, (x, y) in enumerate(path))
    if area > 0:
        path.reverse()
    top = min(range(len(path)), key=lambda i: (path[i][1], path[i][0]))
    points = []
    for x, y in path[top:] + path[:top+1]:
        if points and points[-1] == (x, y):
            continue
        while len(points) >= 2 and same_crossings(points[-2], points[-1], (x, y)):
            points.pop()
        points.append((x, y))
    # The rasterisers already close the last edge.
    if len(points) > 1 and points[-1] == points[0]:
        points.pop()
    return points


def add_asset(name):
    contours = tuple((x, y, i == 0) for path in asset_paths(name)
                     for i, (x, y) in enumerate(compact_path(path)))
    assert contours and len(contours) < 65536, name
    assert all(0 <= x <= 4096 and 0 <= y <= 4096 for x, y, _ in contours), name
    if contours not in unique:
        unique[contours] = (name, len(paths), len(contours))
        paths.extend(contours)
    index.append((name, *unique[contours][1:]))


if not pads_only:
    for name in names:
        add_asset(name)
    # Internal family keys sort after all asset filenames.
    for family, shapes in sorted(core_symbols()):
        name = "~core-" + family
        start = len(paths)
        paths.extend((round(x*64), round(y*64), i == 0)
                     for shape in shapes for i, (x, y) in enumerate(shape))
        index.append((name, start, len(paths)-start))
    # Append standalone tabs after paired assets and core symbols.
    drawings = list(unique.values()) + index[len(names):]
    standalone = ("Arcade Controller", "Atari - XEGS controller", "Microsoft - Xbox Series",
                  "Nintendo - Family BASIC", "Nintendo - Family BASIC (Cartridge)",
                  "Nintendo - Family BASIC (Tapes)")
    for name in [tab + ".png" for tab in standalone] + extras:
        start = len(paths)
        add_asset(name)
        if len(paths) != start:
            drawings.append(index[-1])

    # Reuse existing media silhouettes for tabs without a companion file.
    entries = {name: (start, count) for name, start, count in index}
    for name, source_name in {
        "Arcade Controller-content": "MAME-content",
        "Atari - XEGS controller-content": "Atari - XEGS-content",
        "Microsoft - XBOX 360 (Digital)": "Microsoft - Xbox 360 (Digital)",
        "Microsoft - XBOX 360 (Digital)-content": "Microsoft - Xbox 360 (Digital)-content",
        "Microsoft - Xbox Series-content": "Non Redump - Microsoft - Xbox Series X-content",
        "Nintendo - Family BASIC-content": "Nintendo - Family BASIC (Cartridge)",
        "Nintendo - Family BASIC (Cartridge)-content": "Nintendo - Family BASIC (Cartridge)",
        "Nintendo - Family BASIC (Tapes)-content": "Nintendo - Family BASIC (Tapes)",
    }.items():
        index.append((name + ".png", *entries[source_name + ".png"]))
    index.sort()
    assert len(index) == len({name for name, _, _ in index})


def write_index(out, prefix, index):
    # Keep concatenated literals below the C89 minimum translation limit.
    blocks = [[]]
    rows = []
    used = 0
    for name, start, count in index:
        size = len(name.encode("ascii")) + 1
        if size > 508 or count > 65535:
            raise ValueError(name)
        if used + size > 508:
            blocks.append([])
            used = 0
        offset = (len(blocks) - 1) * 512 + used
        if offset > 65535:
            raise ValueError("Monochrome names exceed 16-bit offsets")
        blocks[-1].append(name)
        rows.append((start, count, offset))
        used += size

    print("static const char %s_names[][512] = {" % prefix, file=out)
    for block in blocks:
        for i, name in enumerate(block):
            ending = r'\0"' if i + 1 < len(block) else '",'
            print('   "' + name + ending, file=out)
    print("""};

static const struct
{
   uint32_t start;
   uint16_t count;
   uint16_t name_offset;
} PREFIX_icons[] = {""".replace("PREFIX", prefix), file=out)
    for row in rows:
        print("   { %d, %d, %d }," % row, file=out)
    print("""};

static INLINE const char *PREFIX_name(size_t i)
{
   unsigned offset = PREFIX_icons[i].name_offset;
   return PREFIX_names[offset / 512] + offset % 512;
}""".replace("PREFIX", prefix), file=out)

    if prefix == "xmb_mono":
        # Group PNG indices by basename length. Bit 15 marks a matching
        # content icon so playlists never select an unpaired menu glyph.
        names = {name for name, _, _ in index}
        png = [(name[:-4], i) for i, (name, _, _) in enumerate(index)
               if name.endswith(".png")]
        if len(index) >= 32768:
            raise ValueError("Too many Monochrome icons")
        # The remaining entries are the sorted internal family symbols.
        if any(not name.startswith("~core-") for name, _, _ in index[len(png):]):
            raise ValueError("Expected PNGs followed by core symbols")
        buckets = [[] for _ in range(4 * (max(len(base) for base, _ in png) + 1))]
        # Use spare index bits for a quick rejection before reading names.
        # Release those bits as the table grows, keeping bit 15 for pairing.
        tag_mask = 0x7800 & ~((1 << (len(png) - 1).bit_length()) - 1)
        print("\n#define XMB_MONO_PNG_TAG_MASK 0x%04xu" % tag_mask, file=out)
        for base, i in png:
            if not base or base.startswith("~"):
                raise ValueError("Invalid Monochrome PNG basename: " + base)
            length = len(base)
            bucket = 4 * length + ((ord(base[length // 2]) ^ ord(base[0]) ^ ord(base[-1])) & 3)
            paired = base + "-content.png" in names
            tag = ((ord(base[0]) ^ ord(base[-1])) << 11) & tag_mask
            buckets[bucket].append(i | tag | (0x8000 if paired else 0))
        offsets, ids = [0], []
        for bucket in buckets:
            ids.extend(bucket)
            offsets.append(len(ids))
        for label, values in (("png_offsets", offsets), ("png_ids", ids)):
            print("\nstatic const uint16_t xmb_mono_%s[] = {" % label, file=out)
            for i in range(0, len(values), 12):
                print("   " + ", ".join(map(str, values[i:i+12])) + ",", file=out)
            print("};", file=out)


def split_contours(points, start, count):
    cuts = [i for i in range(start, start + count) if points[i][2]]
    assert cuts and cuts[0] == start
    cuts.append(start + count)
    return [tuple(points[i:j]) for i, j in zip(cuts, cuts[1:])]


def pair_drawings(drawings, fixed):
    """Place common contours at the boundary between two drawings."""
    # The rasterisers use even-odd fill. Whole contours may be reordered,
    # but retain their direction and multiplicity, including repeated holes.
    contours = {}
    uses = {}
    savings = Counter()
    for _, start, count in drawings:
        if start in fixed:
            continue
        parts = split_contours(paths, start, count)
        contours[start] = parts
        for part, copies in Counter(parts).items():
            matches = uses.setdefault(part, [])
            for other, n in matches:
                savings[other, start] += len(part) * min(n, copies)
            matches.append((start, copies))

    # Prefer the largest savings. Pair each drawing at most once so
    # every icon still occupies one contiguous range in the C table.
    paired = {}
    used = set()
    for (a, b), size in savings.most_common():
        if a in used or b in used:
            continue
        common = Counter(contours[a]) & Counter(contours[b])
        paired[a] = (b, common, size)
        used.update((a, b))
    return contours, paired


def ordered_points(parts):
    # Sort by horizontal centre to feed the scanline insertion sort.
    def centre(part):
        return min(x for x, _, _ in part) + max(x for x, _, _ in part)

    for part in sorted(parts, key=centre):
        yield from part


def shared_ranges(drawings):
    """Point smaller icons at complete runs of contours in larger drawings."""
    # Longest first so every shared range points to a retained drawing.
    # Match both contour boundaries to preserve implicit closing edges.
    starts = {}
    owners = {}
    for _, start, count in sorted(drawings, key=lambda row: -row[2]):
        for owner, offset, available in starts.get(paths[start], ()):
            pos = owner + offset
            if (count <= available
                    and (count == available or paths[pos + count][2])
                    and paths[pos:pos+count] == paths[start:start+count]):
                owners[start] = owner, offset
                break
        else:
            for offset in range(count):
                point = paths[start + offset]
                if point[2]:
                    starts.setdefault(point, []).append((start, offset, count - offset))

    # Keep drawings with aliases in their original contour order.
    retained = [row for row in drawings if row[1] not in owners]
    fixed = {owner for owner, _ in owners.values()}
    contours, paired = pair_drawings(retained, fixed)
    names = {start: name for name, start, _ in retained}
    offsets = {}
    kept = []
    size = 0
    for name, start, count in retained:
        if start in offsets:
            continue
        offsets[start] = size
        if start in paired:
            other, common, shared = paired[start]
            offsets[other] = size + count - shared
            left = Counter(contours[start]) - common
            right = Counter(contours[other]) - common
            points = list(ordered_points(left.elements()))
            points.extend(ordered_points(common.elements()))
            points.extend(ordered_points(right.elements()))
            name += " / " + names[other]
        elif start in contours:
            points = list(ordered_points(contours[start]))
        else:
            points = paths[start:start+count]
        kept.append((name, points))
        size += len(points)
    for start, (owner, offset) in owners.items():
        offsets[start] = offsets[owner] + offset
    # Verify the packed ranges, including aliases, before emitting C.
    packed = [point for _, points in kept for point in points]
    for name, start, count in index:
        original = split_contours(paths, start, count)
        stored = split_contours(packed, offsets[start], count)
        assert Counter(original) == Counter(stored), name
    return kept, [(name, offsets[start], count) for name, start, count in index]


def compact_edge(dx, dy):
    """Return a single word, or None for a two-word displacement."""
    if -128 <= dx < 128 and -64 <= dy < 64:
        return (dx + 128) | ((dy + 64) << 8)
    # Words above 0x9000 and below the 0xc000 contour marker
    # encode horizontal and vertical displacements.
    if dy == 0 and -3584 < dx < 3584:
        return 0x9e00 + dx
    if dx == 0 and -2560 <= dy < 2560:
        return 0xb600 + dy
    return None


def close_long_edge(contour):
    """Leave a two-word edge to the rasterizer's implicit close."""
    x, y, _ = contour[-1]
    for i, (u, v, _) in enumerate(contour):
        if compact_edge(u - x, v - y) is None:
            return contour[i:] + contour[:i]
        x, y = u, v
    return contour


def write_edges(words, pos, edges, runs):
    """Borrow repeated fragments from earlier literal spans only."""
    # Index pairs of complete edges, keeping two-word deltas indivisible.
    # Publish spans only once their end is known, so a fragment can
    # never contain another fragment or cross a contour boundary.
    def publish(begin, end, offset):
        for j in range(begin, end - 1):
            key = edges[j:j + 2]
            runs.setdefault(key, []).append((offset, edges, j, end))
            offset += len(edges[j])

    i = begin = 0
    offset = pos + len(words)
    while i < len(edges):
        here = pos + len(words)
        best = 2  # A reference itself costs two words.
        for source, other, j, end in runs.get(edges[i:i + 2], ()):
            if here - source >= 1 << 18:
                continue
            size = k = 0
            while j + k < end and i + k < len(edges):
                edge = edges[i + k]
                if edge != other[j + k] or size + len(edge) > 514:
                    break
                size += len(edge)
                k += 1
            if size > best:
                best, distance, advance = size, here - source, k
        if best == 2:
            words.extend(edges[i])
            i += 1
            continue
        publish(begin, i, offset)
        words.extend((0x8800 | ((best - 3) << 2) | (distance >> 16),
                      distance & 0xffff))
        i += advance
        begin, offset = i, here + 2
    publish(begin, i, offset)


def encode_contours(drawings, rows):
    """Keep offsets in words and counts in vertices for shared ranges."""
    offsets, encoded, shapes, runs = {}, [], {}, {}
    pos = vertex = 0
    for name, points in drawings:
        words = []
        for contour in split_contours(points, 0, len(points)):
            contour = close_long_edge(contour)
            start = offsets[vertex] = pos + len(words)
            x, y, _ = contour[0]
            tail = []
            for u, v, _ in contour[1:]:
                edge = compact_edge(u - x, v - y)
                if edge is None:
                    # Subtract packed 13:13 coordinates so even long
                    # edges can be shared across translated contours.
                    delta = 0x84000000 + ((v - y) << 13) + u - x
                    assert 0x8000 <= delta >> 16 < 0x8800
                    tail.append((delta >> 16, delta & 0xffff))
                else:
                    tail.append((edge,))
                x, y = u, v
            # All edges after the start are relative. Only reference
            # original contours, never translated copies.
            x, y, _ = contour[0]
            if len(tail) > 1 or (tail and len(tail[0]) > 1):
                key = tuple(tail)
                owner = shapes.get(key)
                if owner is not None and start - owner < (1 << 19):
                    distance = start - owner
                    # The 13-bit y coordinate leaves three bits for distance.
                    assert y < (1 << 13)
                    words.extend((0xe000 | x, y | ((distance >> 16) << 13),
                                  distance & 0xffff))
                    vertex += len(contour)
                    continue
                shapes[key] = start
            words.extend((0xc000 | x, y))
            write_edges(words, pos, tuple(tail), runs)
            vertex += len(contour)
        encoded.append((name, words))
        pos += len(words)
    return encoded, [(name, offsets[start], count) for name, start, count in rows]


def write_table(filename, prefix, drawings):
    drawings, rows = shared_ranges(drawings)
    encoded, rows = encode_contours(drawings, rows)
    with filename.open("w", encoding="utf-8", newline="\n") as out:
        print("""/* Generated by tools/xmb_monochrome.py. Contours adapted from
 * https://github.com/libretro/retroarch-assets/tree/master/xmb/monochrome
 * by RetroArch assets contributors. CC BY 4.0
 * https://creativecommons.org/licenses/by/4.0/ */
static const uint16_t PREFIX_points[] = {""".replace("PREFIX", prefix), file=out)
        for name, words in encoded:
            print("   /* %s */" % name, file=out)
            for i in range(0, len(words), 8):
                print("   " + ", ".join("0x%04x" % v for v in words[i:i+8]) + ",", file=out)
        print("};\n", file=out)
        write_index(out, prefix, rows)
    print(len(index), "icons,", sum(len(points) for _, points in drawings), "vertices")

def live_controllers():
    # Keep controls separate so moving a stick never exposes a baked-in cap.
    for model in (4, 5):
        dx, dy, bx, by, pitch, _ = playstation_controls(model)
        x, y = playstation_stick(model)
        # Openings let the four independent direction colours show through.
        shell = [*playstation_shell(model), *playstation_dpad(model)]
        yield "PS%d" % model, shell, (
            dx, dy, bx, by, pitch, pitch, x, y, 256-x, y, 81 if model == 4 else 73, 73)
    left, right, select, _, north, west, east, south = xbox_buttons
    yield "Xbox", [xbox_shell()], (
        98, 130, north[0], west[1], east[0]-north[0], south[1]-west[1],
        *left[:2], *right[:2], *select[:2])

    # The Switch system icon depicts a handheld. Its Pro controller
    # has a broad bridge, short shoulders and separately curved grips.
    side = (curve((128, 62), (88, 62), (73, 48), (52, 62))
            + curve((52, 62), (32, 71), (14, 161), (20, 185))
            + curve((20, 185), (24, 204), (48, 205), (58, 187))
            + curve((58, 187), (76, 153), (78, 159), (128, 159)))
    yield "Pro", [side + mirrored(side)], (96, 130, 188, 96, 17, 17, 67, 94, 158, 130, 107, 81)


def write_live_controllers():
    drawings, controls = [], []
    for name, shell, anchors in live_controllers():
        points = [(x, y, i == 0) for path in shell
                  for i, (x, y) in enumerate(compact_path(
                      (round(x*16), round(y*16)) for x, y in path))]
        drawings.append((name, points))
        controls.append(anchors)
    encoded, _ = encode_contours(drawings, [])
    with (root / "menu_pad.inc").open("w", encoding="utf-8", newline="\n") as out:
        print("""/* Generated by tools/xmb_monochrome.py --pads. Contours adapted from
 * https://github.com/libretro/retroarch-assets/tree/master/xmb/monochrome
 * by RetroArch assets contributors. CC BY 4.0
 * https://creativecommons.org/licenses/by/4.0/ */
static const uint16_t menu_pad_points[] = {""", file=out)
        rows = []
        offset = 0
        for (name, words), (_, points), anchors in zip(encoded, drawings, controls):
            print("   /* %s */" % name, file=out)
            for i in range(0, len(words), 8):
                print("   " + ", ".join("0x%04x" % v for v in words[i:i+8]) + ",", file=out)
            rows.append("   { " + ", ".join(map(str, (offset, len(points), *anchors))) + " },")
            offset += len(words)
        print("};\nenum menu_pad_model {", file=out)
        for name, _ in drawings:
            print("   MENU_PAD_%s," % name.upper(), file=out)
        print("};\nstatic const struct menu_pad_layout menu_pad_layouts[] = {", file=out)
        print(*rows, sep="\n", file=out)
        print("};", file=out)


write_live_controllers()
if pads_only:
    sys.exit(0)

write_table(root / "xmb_monochrome.inc", "xmb_mono", drawings)

# Widgets can be built without the XMB driver. Keep their table small.
paths, index, unique = [], [], {}
for name in sorted(("menu_pause", "menu_frameskip", "menu_rewind", "resume",
                    "menu_hourglass", "menu_check", "menu_add", "menu_exit",
                    "menu_info", "menu_achievements", "menu_volume_med",
                    "menu_volume_max", "menu_volume_min", "menu_volume_mute",
                    "queue_up", "queue_down", "queue_playing", "queue_paused",
                    "queue_list")):
    add_asset(name + ".png")
write_table(root.parents[1] / "gfx/widget_monochrome.inc", "widget_mono",
            list(unique.values()))
