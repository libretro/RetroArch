#!/usr/bin/env python3
"""Generate the built-in Neo-Retropad vector tables. Run from the repo root:
python tools/overlay_v2_contours.py > input/overlay_v2_contours.inc
"""

import math


def ellipse(cx, cy, rx, ry):
    return [
        (cx + rx * math.cos(i * math.tau / 96), cy + ry * math.sin(i * math.tau / 96))
        for i in range(96)
    ]


def rounded_box(x0, y0, x1, y1, r):
    points = []
    for i, (x, y) in enumerate(
        ((x1 - r, y1 - r), (x0 + r, y1 - r), (x0 + r, y0 + r), (x1 - r, y0 + r))
    ):
        for j in range(9):
            a = (i + j / 8) * math.pi / 2
            points.append((x + r * math.cos(a), y + r * math.sin(a)))
    return points


def glyph_loop(points):
    """Expand quadratic segments in a unit-em outline."""
    out = []
    for p in points:
        if len(p) == 2:
            out.append(p)
        else:
            x, y = out[-1]
            for i in range(1, 13):
                t = i / 12
                out.append(
                    (
                        (1 - t) ** 2 * x + 2 * t * (1 - t) * p[0] + t * t * p[2],
                        (1 - t) ** 2 * y + 2 * t * (1 - t) * p[1] + t * t * p[3],
                    )
                )
    return out


def button_geometry(name, width, height):
    glyphs = {
        "A": [
            [
                (0, 1),
                (0.41, 0),
                (0.59, 0),
                (1, 1),
                (0.81, 1),
                (0.70, 0.71),
                (0.30, 0.71),
                (0.19, 1),
            ],
            [(0.36, 0.56), (0.5, 0.18), (0.64, 0.56)],
        ],
        "B": [
            [
                (0.08, 0),
                (0.54, 0),
                (0.94, 0, 0.94, 0.25),
                (0.94, 0.41, 0.76, 0.47),
                (1, 0.51, 1, 0.72),
                (1, 1, 0.55, 1),
                (0.08, 1),
            ],
            [
                (0.26, 0.15),
                (0.53, 0.15),
                (0.75, 0.15, 0.75, 0.27),
                (0.75, 0.42, 0.53, 0.42),
                (0.26, 0.42),
            ],
            [
                (0.26, 0.57),
                (0.54, 0.57),
                (0.81, 0.57, 0.81, 0.72),
                (0.81, 0.85, 0.53, 0.85),
                (0.26, 0.85),
            ],
        ],
        "X": [
            [
                (0, 0),
                (0.21, 0),
                (0.5, 0.36),
                (0.79, 0),
                (1, 0),
                (0.60, 0.49),
                (1, 1),
                (0.79, 1),
                (0.50, 0.62),
                (0.21, 1),
                (0, 1),
                (0.40, 0.49),
            ]
        ],
        "Y": [
            [
                (0, 0),
                (0.20, 0),
                (0.5, 0.44),
                (0.8, 0),
                (1, 0),
                (0.59, 0.59),
                (0.59, 1),
                (0.41, 1),
                (0.41, 0.59),
            ]
        ],
        "L": [[(0.08, 0), (0.28, 0), (0.28, 0.85), (0.98, 0.85), (0.98, 1), (0.08, 1)]],
        "R": [
            [
                (0.07, 0),
                (0.52, 0),
                (0.98, 0, 0.98, 0.30),
                (0.98, 0.51, 0.69, 0.58),
                (1, 1),
                (0.77, 1),
                (0.46, 0.61),
                (0.27, 0.61),
                (0.27, 1),
                (0.07, 1),
            ],
            [
                (0.27, 0.15),
                (0.52, 0.15),
                (0.78, 0.15, 0.78, 0.30),
                (0.78, 0.46, 0.51, 0.46),
                (0.27, 0.46),
            ],
        ],
        "1": [
            [
                (0.19, 0.22),
                (0.54, 0),
                (0.73, 0),
                (0.73, 1),
                (0.52, 1),
                (0.52, 0.20),
                (0.29, 0.34),
            ]
        ],
        "2": [
            [
                (0.05, 0.13),
                (0.23, -0.01, 0.52, 0),
                (0.96, 0, 0.96, 0.28),
                (0.96, 0.44, 0.73, 0.60),
                (0.33, 0.85),
                (0.98, 0.85),
                (0.98, 1),
                (0.05, 1),
                (0.05, 0.85),
                (0.58, 0.50),
                (0.77, 0.37, 0.77, 0.28),
                (0.77, 0.15, 0.53, 0.15),
                (0.32, 0.14, 0.15, 0.26),
            ]
        ],
        "3": [
            [
                (0.07, 0.08),
                (0.30, -0.01, 0.55, 0),
                (0.95, 0, 0.95, 0.26),
                (0.95, 0.42, 0.73, 0.48),
                (0.99, 0.52, 0.99, 0.73),
                (0.99, 1, 0.50, 1),
                (0.21, 1, 0.05, 0.92),
                (0.12, 0.77),
                (0.30, 0.86, 0.51, 0.85),
                (0.79, 0.85, 0.79, 0.72),
                (0.79, 0.56, 0.52, 0.56),
                (0.33, 0.56),
                (0.33, 0.41),
                (0.51, 0.41),
                (0.75, 0.41, 0.75, 0.27),
                (0.75, 0.15, 0.53, 0.15),
                (0.30, 0.14, 0.14, 0.22),
            ]
        ],
    }
    if name.startswith("dpad_"):

        def orient(loop):
            if name == "dpad_down":
                return [(x, 1 - y) for x, y in loop]
            if name == "dpad_left":
                return [(y, x) for x, y in loop]
            if name == "dpad_right":
                return [(1 - y, x) for x, y in loop]
            return loop

        loops = [
            [
                (0.094, 0.026),
                (0.906, 0.026),
                (0.906, 0.640),
                (0.5, 0.970),
                (0.094, 0.640),
            ],
            [
                (0.139, 0.063),
                (0.861, 0.063),
                (0.861, 0.622),
                (0.5, 0.917),
                (0.139, 0.622),
            ],
            [(0.3125, 0.393), (0.6875, 0.393), (0.5, 0.241)],
            [(0.422, 0.359), (0.578, 0.359), (0.5, 0.296)],
        ]
        # Blend the diagonal into the straight side on both edges of the
        # stripe. Keep the two triangular direction marks angular.
        for index in (0, 1):
            plate = loops[index]
            joined = []
            for i, (x, y) in enumerate(plate):
                if i not in (2, 4):
                    joined.append((x, y))
                    continue
                prev, after = plate[i - 1], plate[(i + 1) % len(plate)]
                start = (x + 0.10 * (prev[0] - x), y + 0.10 * (prev[1] - y))
                end = (x + 0.10 * (after[0] - x), y + 0.10 * (after[1] - y))
                for j in range(9):
                    t = j / 8
                    joined.append(
                        tuple(
                            (1 - t) ** 2 * a + 2 * t * (1 - t) * b + t * t * c
                            for a, b, c in zip(start, (x, y), end)
                        )
                    )
            loops[index] = joined
        paths = list(map(orient, loops))
        return [paths[0]], paths
    if not name.startswith("button_"):
        return None
    label = name[7:].upper()
    if label == "START":
        paths = [
            [(0.06, 0.04), (0.95, 0.5), (0.06, 0.96)],
            [(0.12, 0.14), (0.82, 0.5), (0.12, 0.86)],
        ]
    elif label in ("A", "B", "X", "Y"):
        paths = [ellipse(0.5, 0.5, r, r) for r in (0.473, 0.412)]
    else:
        paths = [rounded_box(s, s, 1 - s, 1 - s, 0.024) for s in (0.035, 0.103)]
    outer = paths[0]
    if label not in ("START", "SELECT"):
        for i, char in enumerate(label):
            single = len(label) == 1
            x0 = 0.31 if single else 0.165 + 0.36 * i
            sx = 0.38 if single else 0.31
            for loop in glyphs[char]:
                paths.append(
                    [(x0 + sx * x, 0.255 + 0.49 * y) for x, y in glyph_loop(loop)]
                )
    return [outer], paths


def utility_geometry(name, width, height):
    if name not in ("hold", "turbo", "osk", "loadstate", "savestate", "menu_hamburger"):
        return None
    if name == "osk":
        plate = rounded_box(0.04, 0.16, 0.96, 0.84, 0.05)
        keys = []
        for row in range(3):
            for col in range(7):
                x, y = 0.115 + col * 0.115, 0.265 + row * 0.132
                keys.append(rounded_box(x, y, x + 0.065, y + 0.085, 0.012))
        for x, w in ((0.115, 0.09), (0.255, 0.49), (0.795, 0.09)):
            keys.append(rounded_box(x, 0.67, x + w, 0.75, 0.012))
        return [plate], [plate, rounded_box(0.085, 0.215, 0.915, 0.785, 0.028)] + keys
    if name in ("loadstate", "savestate"):
        # Inset the arrow to leave a visible rim against dark content.
        arrow = [
            (0.74, 0.115),
            (0.945, 0.492),
            (0.82, 0.492),
            (0.82, 0.90),
            (0.66, 0.90),
            (0.66, 0.492),
            (0.535, 0.492),
        ]
        if name == "savestate":
            arrow = [(x, 1 - y) for x, y in arrow]
        # Compose the two touching shapes as one perimeter to keep the arrow
        # opaque over the disk. Its cutout in the ink layer defines its edge.
        if name == "loadstate":
            perimeter = [
                (0.04, 0.07),
                (0.70, 0.07),
                (0.725, 0.10),
                (0.74, 0.08),
                (0.98, 0.51),
                (0.84, 0.51),
                (0.84, 0.93),
                (0.04, 0.93),
            ]
        else:
            perimeter = [
                (0.04, 0.07),
                (0.84, 0.07),
                (0.84, 0.49),
                (0.98, 0.49),
                (0.74, 0.92),
                (0.73, 0.93),
                (0.04, 0.93),
            ]
        slot = rounded_box(0.11, 0.12, 0.58, 0.29, 0.025)
        hub = ellipse(0.41, 0.55, 0.09, 0.10)
        notch = rounded_box(0.37, 0.74, 0.45, 0.87, 0.035)
        return [perimeter], [perimeter, arrow, slot, hub, notch]
    outer = ellipse(0.5, 0.5, 0.455, 0.455)
    inner = ellipse(0.5, 0.5, 0.36, 0.36)
    marks = []
    if name == "menu_hamburger":
        for y in (0.345, 0.465, 0.585):
            marks.append(rounded_box(0.275, y, 0.725, y + 0.07, 0.025))
    else:
        if name == "hold":
            marks.append(
                [(0.37, 0.245), (0.63, 0.245), (0.63, 0.49), (0.50, 0.64), (0.37, 0.49)]
            )
        else:
            marks.append(
                [
                    (0.355, 0.235),
                    (0.645, 0.235),
                    (0.565, 0.345),
                    (0.64, 0.345),
                    (0.565, 0.46),
                    (0.64, 0.46),
                    (0.5, 0.64),
                    (0.36, 0.46),
                    (0.435, 0.46),
                    (0.36, 0.345),
                    (0.435, 0.345),
                ]
            )
        marks.append([(0.29, 0.745), (0.40, 0.67), (0.60, 0.67), (0.71, 0.745)])
    return [outer], [outer, inner] + marks


def hotkey_geometry(name, width, height):
    if not name.startswith("hotkey_"):
        return None
    outer = ellipse(0.5, 0.5, 0.439, 0.439)
    ink = [outer, ellipse(0.5, 0.5, 0.365, 0.365)]
    if name == "hotkey_menu":
        # Angular landmarks in the original 21.167-unit badge viewBox.
        half = [
            (3.78, 7.05),
            (4.55, 3.98),
            (5.38, 3.98),
            (4.96, 5.65),
            (6.36, 5.65),
            (6.78, 3.98),
            (8.78, 3.97),
            (7.88, 2.86),
            (8.70, 2.86),
            (9.68, 3.98),
        ]
        foot = [
            (12.19, 8.16),
            (13.54, 9.84),
            (14.81, 9.84),
            (13.35, 8.16),
            (15.43, 8.16),
            (15.15, 7.05),
        ]
        mirror = lambda pts: [(21.166667 - x, y) for x, y in reversed(pts)]
        body = half + mirror(half) + list(reversed(foot)) + list(reversed(mirror(foot)))
        eye = [(7.58, 4.81), (8.98, 4.81), (8.98, 6.21), (7.58, 6.21)]
        for loop in (body, eye, mirror(eye)):
            ink.append([(x / 21.166667, (y + 4.233333) / 21.166667) for x, y in loop])
    elif name == "hotkey_analog":
        ink.append(ellipse(0.5, 0.5, 0.195, 0.195))
    elif name == "hotkey_digital":
        ink.append(
            [
                (0.45, 0.30),
                (0.55, 0.30),
                (0.55, 0.45),
                (0.70, 0.45),
                (0.70, 0.55),
                (0.55, 0.55),
                (0.55, 0.70),
                (0.45, 0.70),
                (0.45, 0.55),
                (0.30, 0.55),
                (0.30, 0.45),
                (0.45, 0.45),
            ]
        )
    elif name == "hotkey_fast_forward":
        for left in (0.265, 0.505):
            ink.append([(left, 0.34), (left + 0.215, 0.5), (left, 0.66)])
    elif name in ("hotkey_hide", "hotkey_show"):
        # Offset the two chevron segments and round the three exposed caps.
        angle = math.atan2(2, 3)
        r = 0.048
        points = []
        for cx, cy, start, end in (
            (0.307, 0.613, angle, angle + math.pi),
            (0.5, 0.324, math.pi + angle, 2 * math.pi - angle),
            (0.693, 0.613, -angle, math.pi - angle),
        ):
            for i in range(17):
                a = start + (end - start) * i / 16
                points.append((cx + r * math.cos(a), cy + r * math.sin(a)))
        points.append((0.5, 0.324 + r / math.sin(angle)))
        ink.append([(x, 1 - y) for x, y in points] if name == "hotkey_hide" else points)
    else:
        return None
    return [outer], ink


def main():
    groups = [
        (128, 128, "button_a button_b button_x button_y"),
        (112, 96, "button_l1 button_l2 button_l3 button_r1 button_r2 button_r3"),
        (112, 80, "button_start button_select"),
        (128, 158, "dpad_up dpad_down"),
        (158, 128, "dpad_left dpad_right"),
        (
            80,
            80,
            "hotkey_analog hotkey_digital hotkey_fast_forward hotkey_hide hotkey_menu hotkey_show",
        ),
        (70, 71, "hold"),
        (70, 69, "turbo"),
        (67, 67, "osk"),
        (88, 75, "loadstate savestate"),
        (71, 68, "menu_hamburger"),
    ]
    points, offsets, controls = [], {}, []
    for width, height, names in groups:
        for name in names.split():
            layers = (
                button_geometry(name, width, height)
                or hotkey_geometry(name, width, height)
                or utility_geometry(name, width, height)
            )
            recipe = []
            for layer in layers:
                for loop in layer:
                    coords = tuple(round(v * 4095) for p in loop for v in p)
                    assert all(0 <= v <= 4095 for v in coords)
                    if coords not in offsets:
                        offsets[coords] = len(points)
                        assert len(loop) < 256
                        points.append(len(loop))
                        for x, y in zip(coords[::2], coords[1::2]):
                            points.extend((x >> 4, ((x & 15) << 4) | (y >> 8), y & 255))
                    recipe.append(offsets[coords])
                recipe.append(65535)
            print(
                f"static const uint16_t {name}[] = {{"
                + ", ".join(map(str, recipe))
                + "};"
            )
            controls.append((name, name, width, height, "false"))
            if name == "menu_hamburger":
                controls.append((name + "_inverted", name, width, height, "true"))
    assert len(points) < 65535
    print("static const uint8_t contour_points[] = {")
    for start in range(0, len(points), 16):
        print("   " + ", ".join(map(str, points[start : start + 16])) + ",")
    print("};\nstatic const struct overlay_contour_art controls[] = {")
    for name, recipe, w, h, inverted in controls:
        print(f'   {{"{name}", {recipe}, {w}, {h}, {inverted}}},')
    print("};")


if __name__ == "__main__":
    main()
