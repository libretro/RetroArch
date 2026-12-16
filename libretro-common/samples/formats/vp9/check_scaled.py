#!/usr/bin/env python3
"""Compare resized inter pictures to libvpx, retaining every decoder output."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from itertools import product

binary = Path(sys.argv[1]).resolve()
fixture = Path(sys.argv[2]).resolve()
workers = [int(value) for value in os.environ.get("PIXEL_WORKERS", "1,4").split(",")]
with tempfile.TemporaryDirectory(prefix="rvp9-scaled-") as directory:
    directory = Path(directory)
    for depth, sampling in product((8, 10, 12), (420, 422, 444, 440)):
        stream = directory / (str(depth) + "-" + str(sampling) + ".ivf")
        reference = stream.with_suffix(".ref")
        subprocess.run([str(fixture), str(stream), str(reference), str(depth), str(sampling)], check=True)
        expected = reference.read_bytes()
        assert expected
        for count in workers:
            actual = stream.with_suffix("." + str(count) + ".raw")
            subprocess.run([str(binary), str(stream), str(actual), str(count)], check=True)
            assert actual.read_bytes() == expected, (depth, sampling, count)
            print("PASS: byte-exact scaled VP9 references", depth, sampling, "workers", count)
