#!/usr/bin/env python3
"""Regenerate Neo-Retropad flat contours from common-overlays d57cf07.

Usage: python tools/overlay_v2_contours.py path/to/common-overlays > input/overlay_v2_contours.inc

Developer tool only. Reference toolchain: OpenCV 5.1.0, NumPy 2.5.5.
"""
import argparse
from pathlib import Path

import cv2
import numpy as np


def outlines(mask, width, height):
    contours, _ = cv2.findContours(
        mask.astype("uint8"), cv2.RETR_LIST, cv2.CHAIN_APPROX_SIMPLE
    )
    for contour in contours:
        if abs(cv2.contourArea(contour)) < 12:
            continue
        vertices = cv2.approxPolyDP(contour, 2, True)[:, 0, :]
        if len(vertices) < 3:
            continue
        if len(vertices) > 255:
            raise ValueError("contour exceeds byte vertex count")
        points = np.rint((vertices + 0.5) * 255 / [4 * width, 4 * height])
        polygon = [len(vertices)] + points.astype(int).clip(0, 255).ravel().tolist()
        for start in range(0, len(polygon), 15):
            yield "   " + ", ".join(map(str, polygon[start:start + 15])) + ","
    yield "   0,"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("common_overlays", type=Path)
    args = parser.parse_args()
    images = args.common_overlays / "gamepads/neo-retropad/img/default"
    names = []
    for path in sorted(images.glob("*.png")):
        if path.stem in ("test_64x64", "analog_bg", "analog_stick", "menu_hamburger_inverted"):
            continue
        image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
        height, width = image.shape[:2]
        alpha = image[:, :, 3].astype("f")
        luma = image[:, :, 0].astype("f") * alpha
        # Interpolate premultiplied samples so the hidden matte stays invisible.
        alpha = cv2.resize(alpha, None, fx=4, fy=4)
        luma = cv2.resize(luma, None, fx=4, fy=4) / np.maximum(alpha, 1)
        silhouette = (alpha > 122) & (luma > 18)
        print(f"static const unsigned char {path.stem}[] = {{")
        for mask in (silhouette, silhouette & (luma > 116)):
            print("\n".join(outlines(mask, width, height)))
        print("};\n")
        names.append((path.stem, path.stem, width, height, "false"))
        if path.stem == "menu_hamburger":
            names.append(("menu_hamburger_inverted", path.stem, width, height, "true"))
    if not names:
        raise ValueError(f"No controls found in {images}")
    print("static const struct overlay_contour_art controls[] = {")
    for name, stem, width, height, inverted in names:
        print(f'   {{"{name}", {stem}, {width}, {height}, {inverted}}},')
    print("};")


if __name__ == "__main__":
    main()
