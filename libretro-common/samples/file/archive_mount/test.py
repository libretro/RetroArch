"""Run python test.py [--threads] with a native GCC-compatible CC on PATH."""
from contextlib import ExitStack
import os
import struct
import zlib
import sys
from pathlib import Path
import subprocess
import tempfile
import zipfile
import warnings

windows = os.name == "nt" or sys.platform in ("msys", "cygwin")
here = Path(__file__).resolve().parent
root = here.parents[2]
sources = """
file/archive_mount file/file_path file/file_path_io file/retro_dirent
streams/file_stream vfs/vfs_implementation
formats/data_transfer streams/data_transfer_file memmap/memmap
formats/zip/rzip_archive encodings/encoding_crc32 encodings/encoding_deflate
encodings/encoding_utf compat/compat_strl compat/compat_posix_string
compat/fopen_utf8 string/stdstring string/rstrtod features/features_cpu time/rtime
""".split()

with tempfile.TemporaryDirectory() as work, ExitStack() as cleanup:
    cleanup.callback(os.chdir, Path.cwd())
    os.chdir(work)
    Path("assets").mkdir()
    for version in ("old", "new"):
        with zipfile.ZipFile(version + ".zip", "w") as archive:
            archive.writestr(zipfile.ZipInfo("menu/icon"), bytes(range(256)) * 300)
            archive.writestr("menu/profile", version, zipfile.ZIP_DEFLATED)
            archive.writestr("menu/" + version, version)
            archive.writestr(zipfile.ZipInfo("menu/font"), bytes(range(256)) * 300)
    # Exercise an ordered update with a deletion, an insertion, and a
    # pair of runs longer than 64 KiB that swap positions.
    for name, entries in (("assets/ordered.zip", "abcdefghij"),
                          ("reordered.zip", "aghij2cdef")):
        with zipfile.ZipFile(name, "w") as archive:
            # Move explicit directory records independently of the files.
            for directory in (("menu/", "other/") if entries == "abcdefghij"
                              else ("other/", "menu/")):
                archive.writestr(zipfile.ZipInfo(directory), b"")
            for entry in entries:
                archive.writestr(zipfile.ZipInfo("menu/" + entry),
                                 entry.encode() * (3 if entry == "2" else 40000))
    # Change one byte without moving any local records. The remaining
    # directory entries should be copied from the original archive.
    for name, value in (("assets/icons.zip", b"a"), ("updated.zip", b"b")):
        with zipfile.ZipFile(name, "w") as archive:
            for i in range(512):
                payload = value if i == 7 else b"a"
                archive.writestr(zipfile.ZipInfo(f"icons/{i:03}"), payload + bytes(8191))
    # A large enough batch to use parallel verification when enabled.
    with zipfile.ZipFile("batch.zip", "w", zipfile.ZIP_DEFLATED) as archive:
        for i in range(32):
            archive.writestr(f"batch/{i}", os.urandom(16384))
        archive.writestr("batch/large", bytes(512 * 1024))
        archive.writestr("batch/empty", b"")
        archive.writestr("batch/short", b"short")
    with zipfile.ZipFile("batch.zip") as archive:
        for i in (0, 31, "large"):
            info = archive.getinfo(f"batch/{i}")
            damaged = bytearray(Path("batch.zip").read_bytes())
            damaged[info.header_offset + 30 + len(info.filename) + info.compress_size // 2] ^= 1
            Path(f"damaged-{i}.zip").write_bytes(damaged)
    # Cut a real ZIP across its local headers, names, stored and deflated
    # payloads and central directory. The base has no "menu/new" entry.
    base = Path("old.zip").read_bytes()
    # Copy a late span first, then an earlier span and an overlapping
    # one. Neither the skipped bytes nor the base tail enter the target.
    with zipfile.ZipFile("old.zip") as archive:
        offsets = [archive.getinfo("menu/" + n).header_offset + 39
                   for n in ("font", "icon")]
    offsets.append(offsets[0] + 256)
    payload = b"".join(base[off:off + 70000] for off in offsets)
    with zipfile.ZipFile("copies.zip", "w") as archive:
        archive.writestr("copies", payload)
    copies = Path("copies.zip").read_bytes()
    start = copies.index(payload)
    patch = bytearray(struct.pack("=4I", 0x315A4152, zlib.crc32(base),
                                  zlib.crc32(copies), len(copies)))
    for i, off in enumerate(offsets):
        patch.extend(struct.pack("=3I", start if not i else 0, off, 70000))
        if not i:
            patch.extend(copies[:start])
    tail = copies[start + len(payload):]
    patch.extend(struct.pack("=3I", len(tail), 0, 0))
    patch.extend(tail)
    for name, flip in (("copies", None), ("gap", offsets[1] + 72000),
                       ("tail", offsets[0] + 72000)):
        original = bytearray(base)
        if flip is not None:
            original[flip] ^= 1
        Path(f"assets/{name}.zip").write_bytes(original)
        Path(f"assets/{name}.zip.delta").write_bytes(patch)
    with zipfile.ZipFile("split-target.zip", "w") as archive:
        with zipfile.ZipFile("new.zip") as source:
            for info in source.infolist():
                archive.writestr(info, source.read(info))
        payload = os.urandom(100000)
        archive.writestr("menu/large", payload, zipfile.ZIP_DEFLATED)
        Path("large.bin").write_bytes(payload)
    target = Path("split-target.zip").read_bytes()
    Path("assets/split.zip").write_bytes(base)
    delta = bytearray(struct.pack("=4I", 0x315A4152, zlib.crc32(base),
                                  zlib.crc32(target), len(target)))
    pos = 0
    while pos < len(target):
        literal = min(7, len(target) - pos)
        start = pos + literal
        count = 0
        while (count < 11 and start + count < min(len(base), len(target))
               and base[start + count] == target[start + count]):
            count += 1
        delta.extend(struct.pack("=3I", literal, start if count else 0, count))
        delta.extend(target[pos:start])
        pos = start + count
    Path("assets/split.zip.delta").write_bytes(delta)
    Path("short.delta").write_bytes(delta[:-1])
    invalid = delta.copy()
    struct.pack_into("=I", invalid, 20, 0xffffffff)
    Path("offset.delta").write_bytes(invalid)
    # A shared prefix must still leave the base checksum enforced.
    prefix = struct.pack("=10I", 0x315A4152, zlib.crc32(base) ^ 1,
                         zlib.crc32(target), len(target),
                         0, 0, 2, len(target) - 2, 0, 0)
    Path("base-crc.delta").write_bytes(prefix + target[2:])
    delta[8] ^= 1
    Path("broken.delta").write_bytes(delta)
    with zipfile.ZipFile("assets/tree.zip", "w") as archive:
        for folder in ("icons0", "icons", ".hidden"):
            for i in range(32):
                archive.writestr(f"menu/{folder}/nested/{i}", "data")
        archive.writestr("menu/icons.png", "data")
        archive.writestr("menu/only/file", "data")
        archive.writestr("next/file", "data")
        for i in range(3):
            archive.writestr(f"same/base.{i}", b"x" * (i + 1))
        archive.writestr("mixed/icon", "shadowed")
        archive.writestr("mixed/cover", "case")
        archive.writestr("mixed/virtual", "zip")
        archive.writestr("mixed/be", "collision")
    with zipfile.ZipFile("assets/replace.zip", "w") as archive:
        archive.writestr("pinned", b"before")
    # Duplicate files must be refused both in order and after sorting.
    with warnings.catch_warnings():
        warnings.filterwarnings("ignore", message="Duplicate name:")
        for names in ("aab", "bab"):
            with zipfile.ZipFile(names + ".zip", "w") as archive:
                for name in names:
                    archive.writestr(name, "duplicate")
    for case, name in (("bad", "../outside"), ("absolute", "/file"),
                       ("empty", "menu//file"), ("dot", "menu/./file"),
                       ("parent", "menu/../file"), ("colon", "menu/a:b"),
                       ("backslash", "menu\\file")):
        with zipfile.ZipFile(case + ".zip", "w") as archive:
            # Bypass ZipInfo's separator normalization on Windows.
            entry = zipfile.ZipInfo()
            entry.filename = name
            archive.writestr(entry, "bad")
    with zipfile.ZipFile("assets/cache.zip", "w", zipfile.ZIP_DEFLATED) as archive:
        for name in "abcd":
            archive.writestr(name, name.encode() * (6 * 1024 * 1024))
        for name in "gef":
            archive.writestr(name, name.encode())
    with zipfile.ZipFile("assets/corrupt.zip", "w") as archive:
        archive.writestr("stored", b"original")
    corrupt = Path("assets/corrupt.zip")
    corrupt.write_bytes(corrupt.read_bytes().replace(b"original", b"modified"))
    exe = Path(work) / ("test.exe" if windows else "test")
    flags = ["-lwinmm"] if windows else ["-DHAVE_MMAP", "-lm"]
    if "--threads" in sys.argv:
        sources.extend(["rthreads/rthreads", "rthreads/retro_eventcount"])
        flags.extend(["-DHAVE_THREADS", "-pthread"])
    subprocess.run([os.environ.get("CC", "gcc"), "-O2", "-std=gnu99",
                    "-DHAVE_ZIP_ASSETS", "-I", root / "include",
                    here / "test.c", *(root / (s + ".c") for s in sources),
                    "-o", exe, *flags], check=True)
    subprocess.run([exe], check=True)
    assert Path("assets/batch.zip").read_bytes() == Path("batch.zip").read_bytes()
    assert Path("assets/bundle.zip").read_bytes() == Path("old.zip").read_bytes()
    assert Path("assets/bundle.zip.delta").stat().st_size < 1024
    assert not Path("assets/menu/icon").exists()
