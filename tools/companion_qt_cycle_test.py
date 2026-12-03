#!/usr/bin/env python3
"""Exercise the Qt window cycle with a fullscreen X11 video window.

Run on Linux under an X11 session with a window manager, xdotool,
xprop, pkg-config and the Qt development packages used by the binary:
    python3 tools/companion_qt_cycle_test.py [path/to/retroarch]
The binary must be built with Qt, X11, OpenGL and GLSL enabled.
"""

import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile
import time


ROOT = Path(__file__).resolve().parent.parent
RA = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "retroarch").resolve()


def command(*args):
    return subprocess.check_output(args, text=True, stderr=subprocess.DEVNULL).strip()


def wait_for(description, check):
    deadline = time.monotonic() + 15
    while time.monotonic() < deadline:
        try:
            result = check()
            if result:
                return result
        except (subprocess.CalledProcessError, ValueError):
            pass
        time.sleep(0.1)
    raise AssertionError("Timed out waiting for " + description)


def find_window(title):
    return command("xdotool", "search", "--onlyvisible", "--name", title).splitlines()[0]


def hidden(title):
    return subprocess.call(
        ["xdotool", "search", "--onlyvisible", "--name", "^" + title + "$"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    ) != 0


def focused(title):
    return command("xdotool", "getwindowfocus", "getwindowname") == title


def stacking():
    text = command("xprop", "-root", "_NET_CLIENT_LIST_STACKING")
    return [int(value, 16) for value in re.findall(r"0x[0-9a-fA-F]+", text)]


def above(upper, lower):
    order = stacking()
    return order.index(int(upper)) > order.index(int(lower))


def fullscreen(window):
    return "_NET_WM_STATE_FULLSCREEN" in command(
        "xprop", "-id", window, "_NET_WM_STATE"
    )


def press():
    subprocess.check_call(["xdotool", "key", "F6"])


def main():
    with tempfile.TemporaryDirectory(prefix="companion-qt-cycle-") as tmp:
        path = Path(tmp)
        core = path / "info_core.so"
        config = path / "retroarch.cfg"
        log = path / "retroarch.log"
        events = path / "events.log"
        observer = path / "observer.so"
        subprocess.check_call([
            os.environ.get("CC", "cc"), "-shared", "-fPIC",
            "-I" + str(ROOT / "libretro-common/include"),
            str(ROOT / "samples/menu/core_info_page/info_core.c"),
            "-o", str(core),
        ])
        libraries = command("ldd", str(RA))
        qt = "Qt6Widgets" if "libQt6Widgets" in libraries else "Qt5Widgets"
        flags = shlex.split(command("pkg-config", "--cflags", "--libs", qt))
        subprocess.check_call([
            os.environ.get("CXX", "c++"), "-shared", "-fPIC",
            str(ROOT / "ui/companion/test/qt_cycle_events.cpp"),
            "-o", str(observer), *flags, "-ldl",
        ])
        config.write_text(
            'video_driver = "gl"\n'
            'video_fullscreen = "true"\n'
            'video_windowed_fullscreen = "true"\n'
            'audio_driver = "null"\n'
            'input_driver = "x"\n'
            'config_save_on_exit = "false"\n'
            'desktop_menu_enable = "true"\n'
            'ui_companion_enable = "true"\n'
            'ui_companion_start_on_boot = "false"\n'
            'ui_companion_toggle = "true"\n'
            'desktop_menu_show_welcome_screen = "false"\n'
            'desktop_menu_toggle_cycle = "true"\n'
            'input_desktop_menu_toggle = "f6"\n'
        )
        env = os.environ.copy()
        env["HOME"] = tmp
        env["XDG_CONFIG_HOME"] = str(path / "config")
        env["QT_QPA_PLATFORM"] = "xcb"
        env["RETROARCH_QT_CYCLE_TEST_EVENTS"] = str(events)
        env["LD_PRELOAD"] = str(observer) + (
            ":" + env["LD_PRELOAD"] if env.get("LD_PRELOAD") else ""
        )
        with log.open("w") as output:
            process = subprocess.Popen(
                [str(RA), "-v", "-c", str(config), "-L", str(core)],
                cwd=ROOT, env=env, stdout=output, stderr=subprocess.STDOUT,
            )
            try:
                video = wait_for("video window", lambda: find_window("^RetroArch Info Page Core"))
                wait_for("fullscreen video", lambda: fullscreen(video))
                wait_for("video focus", lambda: focused("RetroArch Info Page Core 1"))
                press()
                main_window = wait_for("desktop window", lambda: find_window("^RetroArch$"))
                wait_for("desktop focus", lambda: focused("RetroArch"))
                wait_for("desktop above video", lambda: above(main_window, video))
                if not fullscreen(video):
                    raise AssertionError("Video left fullscreen opening the desktop")

                press()
                options = wait_for("Core Options", lambda: find_window("^Core Options$"))
                wait_for("Core Options focus", lambda: focused("Core Options"))
                wait_for("Core Options stacking", lambda: above(video, main_window) and above(options, video))

                previous = "Core Options"
                for title in ("Controls", "Shaders"):
                    # A window manager may raise the main window when the
                    # active dialog closes. Reproduce that stacking change.
                    subprocess.check_call(["xdotool", "windowraise", main_window])
                    wait_for("main window raised", lambda: above(main_window, video))
                    press()
                    dialog = wait_for(title, lambda: find_window("^" + title + "$"))
                    wait_for(title + " focus", lambda: focused(title))
                    wait_for(title + " stacking", lambda: above(video, main_window) and above(dialog, video))
                    wait_for(previous + " closed", lambda: hidden(previous))
                    if not fullscreen(video):
                        raise AssertionError("Video left fullscreen during the cycle")
                    previous = title

                press()
                wait_for("desktop focus", lambda: focused("RetroArch"))
                wait_for("desktop above video", lambda: above(main_window, video))
                wait_for("Shaders closed", lambda: hidden("Shaders"))
                press()
                options = wait_for("Core Options again", lambda: find_window("^Core Options$"))
                wait_for("cycle repeats", lambda: focused("Core Options"))
                wait_for("repeated Core Options stacking", lambda: above(video, main_window) and above(options, video))
                if not fullscreen(video):
                    raise AssertionError("Video left fullscreen during the cycle")
                trace = events.read_text().splitlines()
                for shown, hidden_event in (
                    ("show controlsDialog", "hide coreOptionsDialog"),
                    ("show shaderParamsDialog", "hide controlsDialog"),
                ):
                    if (shown not in trace or hidden_event not in trace
                            or trace.index(shown) > trace.index(hidden_event)):
                        raise AssertionError("Dialog handoff exposed the main window: " + repr(trace))
                for old, new in (
                    ("activate coreOptionsDialog", "activate controlsDialog"),
                    ("activate controlsDialog", "activate shaderParamsDialog"),
                ):
                    if (old not in trace or new not in trace
                            or trace.index(old) >= trace.index(new)
                            or "activate main" in trace[trace.index(old):trace.index(new)]):
                        raise AssertionError("Main window activated during dialog handoff: " + repr(trace))

                for close in ("Escape", "Alt+F4"):
                    # A window manager may raise the desktop independently
                    # of the active dialog; keep the dialog on top.
                    subprocess.check_call(["xdotool", "windowraise", main_window])
                    subprocess.check_call(["xdotool", "windowraise", options])
                    wait_for("desktop raised", lambda: above(main_window, video))
                    if close == "Escape":
                        subprocess.check_call(["xdotool", "key", "Escape"])
                    else:
                        subprocess.check_call(["xdotool", "key", "alt+F4"])
                    wait_for("Core Options closed", lambda: hidden("Core Options"))
                    wait_for("desktop behind video after close", lambda: above(video, main_window))
                    time.sleep(0.5)
                    if not above(video, main_window) or not fullscreen(video):
                        raise AssertionError("Closing Core Options exposed the desktop or left fullscreen")
                    if close == "Escape":
                        subprocess.check_call(["xdotool", "windowactivate", "--sync", main_window])
                        press()
                        wait_for("desktop focus after reset", lambda: focused("RetroArch"))
                        time.sleep(0.3)
                        if not hidden("Core Options"):
                            raise AssertionError("Manual close did not reset the cycle")
                        press()
                        options = wait_for("Core Options after reset", lambda: find_window("^Core Options$"))
                        wait_for("Core Options focus after reset", lambda: focused("Core Options"))
            except Exception:
                output.flush()
                print(log.read_text()[-6000:], file=sys.stderr)
                raise
            finally:
                process.terminate()
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    print("companion_qt_cycle_test: OK")


if __name__ == "__main__":
    main()
