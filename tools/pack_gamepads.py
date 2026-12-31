#!/usr/bin/env python3
"""Stage per-driver databases for native builds into a fresh autoconfig tree.

Example: python3 tools/pack_gamepads.py media/autoconfig staging/autoconfig dinput xinput winraw
Keep the source checkout separate. SDL3 uses its own gamecontrollerdb.cfg.
"""
import argparse
from pathlib import Path
import re
import shutil
import struct
import sys

KEY = re.compile(r'^(input_(?:vendor_id|product_id|device|driver)(?:_alt[1-9])?)\s*=\s*')
VALUE = re.compile(r'(?:"([^"]*)"|([^#\s]+))\s*(?:#.*)?')


def record(path, driver):
    keys = {}
    lines = []
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        clean = line.strip()
        if clean.startswith(("#include", "#reference")) or "\0" in line:
            raise ValueError("unsupported directive or NUL")
        if not clean or clean.startswith("#"):
            continue
        lines.append(line + "\n")
        key = KEY.match(clean)
        if key:
            match = VALUE.fullmatch(clean[key.end():])
            if not match:
                raise ValueError("invalid " + key.group(1))
            keys.setdefault(key.group(1), match.group(1) if match.group(1) is not None else match.group(2))
    # IOHIDManager is a backend of the hid joypad driver. Its connect
    # callback reports "hid", including for older 8BitDo Pro 2 profiles.
    declared = keys.get("input_driver")
    if declared != driver and (driver, declared) != ("hid", "iohidmanager"):
        raise ValueError("driver mismatch")
    ids = []
    for i in range(10):
        suffix = "_alt%d" % i if i else ""
        name = keys.get("input_device" + suffix, "")
        # RAP1 uses Java writeUTF. Non-BMP names require surrogate pairs.
        if any(ord(c) > 65535 for c in name):
            raise ValueError("non-BMP device name")
        name = name.encode("utf-8")
        vid, pid = (int(keys.get(k + suffix) or "0", 0) & 65535
                    for k in ("input_vendor_id", "input_product_id"))
        if name or (vid and pid):
            ids.append(struct.pack(">H", len(name)) + name + struct.pack(">HH", vid, pid))
    body = (path.name + "\0" + "".join(lines)).encode("utf-8")
    if len(body) > 1048576:
        raise ValueError("oversized profile")
    return bytes([len(ids)]) + b"".join(ids) + struct.pack(">I", len(body)) + body


def stage(source, dest, driver):
    if driver == "sdl3":
        # SDL consumes this single mapping database directly.
        name = "gamecontrollerdb.cfg"
        out = dest / driver
        out.mkdir(parents=True, exist_ok=False)
        shutil.copyfile(source / driver / name, out / name)
        return
    if not re.fullmatch(r"[a-z0-9_]+", driver) or driver == "android":
        raise ValueError("expected native profile directory: " + driver)
    # The first equal-affinity candidate wins. Use Windows-style
    # case-insensitive ordering with a deterministic case tie-breaker.
    profiles = sorted((source / driver).glob("*.cfg"),
                      key=lambda p: (p.name.upper(), p.name))
    if not profiles:
        raise ValueError("no profiles for " + driver)
    out = dest / driver
    out.mkdir(parents=True, exist_ok=False)
    records = []
    for path in profiles:
        try:
            records.append(record(path, driver))
        except (ValueError, struct.error) as error:
            # Preserve ambiguous profiles where the original driver found them.
            print("Keeping %s loose (%s)" % (path, error), file=sys.stderr)
            shutil.copyfile(path, out / path.name)
    if records:
        data = struct.pack(">4sI", b"RAP1", len(records)) + b"".join(records)
        if len(data) > 16777216 or len(records) > 65535:
            raise ValueError("oversized database for " + driver)
        (out / "gamepads.bin").write_bytes(data)
    print("%s: %d packed, %d loose" % (driver, len(records), len(profiles) - len(records)))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("dest", type=Path)
    parser.add_argument("drivers", nargs="+")
    args = parser.parse_args()
    for driver in args.drivers:
        try:
            stage(args.source, args.dest, driver)
        except (ValueError, OSError) as error:
            parser.error(str(error))
    if (args.source / "COPYING").is_file():
        shutil.copyfile(args.source / "COPYING", args.dest / "COPYING")
