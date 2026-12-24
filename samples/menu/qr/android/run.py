#!/usr/bin/env python3
"""Build a standalone Android QR test and run it on one selected adb device."""
import argparse
from pathlib import Path
import subprocess
import tempfile
import uuid

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
JAVA = ROOT / "pkg/android/phoenix-common/src/com/retroarch/browser"
TARGETS = {
    "armeabi-v7a": "armv7a-linux-androideabi16",
    "arm64-v8a": "aarch64-linux-android21",
    "x86": "i686-linux-android16",
    "x86_64": "x86_64-linux-android21",
}


def run(*cmd, timeout=90):
    return subprocess.run(cmd, check=True, stdout=subprocess.PIPE,
                          text=True, timeout=timeout).stdout.strip()


def build(args, tmp, target):
    # Compile the actual methods without the rest of the activity or frontend.
    src = (ROOT / "frontend/drivers/platform_unix.c").read_text(encoding="utf-8")
    with (tmp / "qr_android.inc").open("w") as out:
        for anchor in ("static bool android_visit_bitmap(", "#define ANDROID_QR_MAX_BYTES"):
            start = src.index(anchor)
            out.write(src[start:src.index("\n}", start) + 2] + "\n")
    lib = tmp / "libqr.so"
    common = ROOT / "libretro-common"
    clang = args.ndk / "toolchains/llvm/prebuilt/linux-x86_64/bin" / (target + "-clang")
    run(clang, "-shared", "-fPIC", "-O2", "-ffunction-sections", "-fdata-sections",
        "-fvisibility=hidden", "-Wl,--gc-sections,--no-undefined", "-DANDROID",
        "-DHAVE_MENU", "-DHAVE_RQR", "-I", ROOT, "-I", ROOT / "deps",
        "-I", common / "include", "-I", tmp, HERE / "device.c",
        common / "formats/qr/rqr.c", common / "formats/qr/rqr_scan.c",
        common / "encodings/encoding_utf.c", common / "encodings/encoding_crc32.c",
        common / "encodings/encoding_deflate.c", "-ljnigraphics", "-o", lib)

    activity = (JAVA / "retroactivity/RetroActivityCommon.java").read_text(encoding="utf-8")
    start = activity.index("   private android.graphics.Bitmap spareQrBitmap;")
    end = activity.index("   public int[] copyQrBitmap(", start)
    template = (HERE / "QrDeviceTest.java.in").read_text(encoding="utf-8")
    test = tmp / "QrDeviceTest.java"
    test.write_text(template.replace("   // QR_ACTIVITY_METHODS", activity[start:end]),
                    encoding="utf-8")
    classes = tmp / "classes"
    classes.mkdir()
    run("javac", "--release", "8", "-Xlint:-options", "-encoding", "UTF-8",
        "-classpath", args.android_jar, "-d", classes,
        JAVA / "provider/QrImageProvider.java", test)
    jar = tmp / "test.jar"
    run("jar", "cf", jar, "-C", classes, ".")
    dex = tmp / "device.jar"
    run(args.d8, "--no-desugaring", "--min-api", "16", "--lib", args.android_jar, "--output", dex, jar)
    return lib, dex


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ndk", required=True, type=Path)
    parser.add_argument("--android-jar", required=True, type=Path)
    parser.add_argument("--d8", default="d8")
    parser.add_argument("--adb", default="adb")
    parser.add_argument("--serial", required=True)
    args = parser.parse_args()
    adb = (args.adb, "-s", args.serial)
    abi = run(*adb, "shell", "getprop", "ro.product.cpu.abi")
    sdk = int(run(*adb, "shell", "getprop", "ro.build.version.sdk"))
    if abi not in TARGETS or sdk < 16:
        parser.error(f"unsupported target {abi} API {sdk}")

    windows_adb = args.adb.endswith(".exe")
    with tempfile.TemporaryDirectory(dir=Path.cwd() if windows_adb else None) as directory:
        lib, dex = build(args, Path(directory), TARGETS[abi])
        remote = "/data/local/tmp/ra-qr-" + uuid.uuid4().hex
        # Older adb shells do not propagate remote exit codes.
        if run(*adb, "shell", f"mkdir {remote} && echo READY") != "READY":
            raise RuntimeError("could not create device test directory")
        try:
            for path in (lib, dex):
                local = run("wslpath", "-w", path) if windows_adb else path
                run(*adb, "push", local, remote + "/" + path.name)
            setup = ""
            if sdk < 21:
                setup = f"mkdir {remote}/dalvik-cache && ANDROID_DATA={remote} "
            result = run(*adb, "shell",
                         f"cd {remote} && chmod 444 device.jar && chmod 555 libqr.so && "
                         f"{setup}CLASSPATH={remote}/device.jar /system/bin/app_process "
                         f"/system/bin QrDeviceTest {remote}/libqr.so")
            print(result)
            if "ANDROID_QR_PASS" not in result.splitlines():
                raise RuntimeError("device test failed")
        finally:
            if run(*adb, "shell", f"rm -r {remote} && test ! -e {remote} && echo CLEAN") != "CLEAN":
                raise RuntimeError(f"check device test directory {remote}")


if __name__ == "__main__":
    main()
