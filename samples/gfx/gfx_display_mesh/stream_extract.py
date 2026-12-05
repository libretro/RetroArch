#!/usr/bin/env python3
"""Compile the shipping mapped-stream helpers against bounded GPU mocks."""
from pathlib import Path
root = Path(__file__).resolve().parents[3]
parts = []
for driver, signature in (("gl2", "static int gl2_mesh_stream_fill("),
                          ("gl3", "static int gl3_mesh_stream_fill("),
                          ("d3d12", "static int d3d12_mesh_stream_fill(")):
    source = (root / "gfx/drivers" / (driver + ".c")).read_text(encoding="utf-8")
    start = source.index(signature)
    end = source.index("\n}", start) + 2
    parts.append(source[start:end])
Path(__file__).with_name("mesh_stream_sim.h").write_text("\n".join(parts) + "\n", encoding="utf-8")
