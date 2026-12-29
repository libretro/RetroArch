#!/usr/bin/env python3
"""Compile the shipping CoreAudio ring/writer with deterministic OS stubs."""
import argparse
import pathlib
import re
import subprocess
import tempfile
import contextlib

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parents[2]


def function(source, name):
    match = re.search(r"^static [^\n]*\b" + name + r"\(", source, re.M)
    if not match:
        raise ValueError("Function not found: " + name)
    start = source.index("{", match.start())
    # All selected definitions close at column zero.
    end = source.index("\n}", start) + 2
    return source[match.start():end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--source", type=pathlib.Path,
                        default=ROOT / "audio/drivers/coreaudio.c")
    parser.add_argument("--build-dir", type=pathlib.Path)
    args = parser.parse_args()
    source = args.source.read_text()
    names = ("coreaudio_latency_frames", "rb_advance", "rb_write_avail", "rb_write", "rb_read", "coreaudio_signal",
             "coreaudio_wait", "coreaudio_audio_write_cb", "coreaudio_run",
             "coreaudio_unit_stalled", "coreaudio_write",
             "coreaudio_wait_writable", "coreaudio_frames_consumed_fallback",
             "coreaudio_write_begin",
             "coreaudio_write_end")
    fixture = (HERE / "coreaudio_write_test.c").read_text()
    fixture = fixture.replace("/* DRIVER_FUNCTIONS */", "\n\n".join(function(source, n) for n in names))
    if args.build_dir:
        args.build_dir.mkdir(parents=True, exist_ok=True)
    build = (contextlib.nullcontext(args.build_dir) if args.build_dir else
             tempfile.TemporaryDirectory(prefix="coreaudio-wait-"))
    with build as tmp:
        test = pathlib.Path(tmp) / "test.c"
        exe = pathlib.Path(tmp) / "test.exe"
        test.write_text(fixture)
        subprocess.run([args.cc, "-std=gnu89", "-Wall", "-Wextra", "-Werror",
                        "-I" + str(ROOT / "libretro-common/include"),
                        str(test), "-o", str(exe)], check=True)
        result = subprocess.run([str(exe)])
        if result.returncode:
            return result.returncode
        subprocess.run([str(exe), "null-output"], check=True)

        capture = (HERE / "coreaudio_capture_test.c").read_text()
        test = pathlib.Path(tmp) / "capture.c"
        exe = pathlib.Path(tmp) / "capture.exe"
        capture_names = ("coreaudio_mic_set_format", "coreaudio_mic_whole_bytes", "coreaudio_mic_input_cb", "coreaudio_mic_read_size",
                         "coreaudio_mic_retire", "coreaudio_mic_wait_readable", "coreaudio_mic_read",
                         "coreaudio_mic_borrow", "coreaudio_mic_release", "coreaudio_mic_discard",
                         "coreaudio_mic_alive")
        test.write_text(capture.replace("/* DRIVER_FUNCTIONS */", "\n\n".join(
            function(source, name) for name in capture_names)))
        common = ROOT / "libretro-common"
        subprocess.run([args.cc, "-std=gnu99", "-Wall", "-Wextra", "-Werror",
                        "-I" + str(common / "include"), str(test),
                        str(common / "queues/retro_spsc.c"), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)

        digital = (HERE / "coreaudio_ac3_test.c").read_text()
        end = source.index("} coreaudio_digital_t;") + len("} coreaudio_digital_t;")
        start = source.rindex("typedef struct", 0, end)
        exe = pathlib.Path(tmp) / "digital.exe"
        test = pathlib.Path(tmp) / "digital.c"
        digital_start = source.index("static bool ca_digital_get(")
        digital_end = source.index("\n#endif", digital_start)
        test.write_text(digital.replace("/* DIGITAL_FUNCTIONS */", source[digital_start:digital_end])
                        .replace("/* DIGITAL_TYPE */", source[start:end])
                        .replace("/* PCM_MATCHES */", "\n\n".join(function(source, name) for name in
                                 ("coreaudio_rate_valid", "coreaudio_pcm_matches")))
                        .replace("/* RB_ADVANCE */", function(source, "rb_advance"))
                        .replace("/* DIGITAL_WRITER */", "\n\n".join(
                            function(source, name) for name in ("rb_write_avail", "rb_write",
                            "coreaudio_write", "coreaudio_write_begin", "coreaudio_write_end"))))
        subprocess.run([args.cc, "-std=gnu99", "-Wall", "-Wextra", "-Werror",
                        "-I" + str(HERE), "-I" + str(common / "include"), str(test),
                        str(ROOT / "audio/audio_upmix.c"), str(common / "formats/iec61937/iec61937.c"),
                        str(common / "formats/ac3/rac3_encode.c"),
                        str(common / "formats/ac3/rac3_frame.c"), "-lm", "-o", str(exe)], check=True)
        return subprocess.run([str(exe)]).returncode


if __name__ == "__main__":
    raise SystemExit(main())
