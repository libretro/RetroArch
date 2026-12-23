"""Controller outlines in the caller's own design coordinates."""

import math


def ellipse(cx, cy, rx, ry, steps=96):
    return [
        (cx + rx * math.cos(i * math.tau / steps), cy + ry * math.sin(i * math.tau / steps))
        for i in range(steps)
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


def rotate_pad(path, turns, side):
    """Turn a control clockwise around the centre of its square canvas."""
    for _ in range(turns):
        path = [(side - y, x) for x, y in path]
    return path
