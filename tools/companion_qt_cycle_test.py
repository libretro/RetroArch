#!/usr/bin/env python3
"""Exercise the Qt window cycle with an X11 video window.

Run on Linux under an X11 session with a window manager, xdotool,
xprop, xmessage, pkg-config and the Qt development packages used by the binary:
    python3 tools/companion_qt_cycle_test.py [path/to/retroarch]
The binary must be built with Qt, X11, OpenGL and GLSL enabled.
Set RETROARCH_QT_CYCLE_TEST_WINDOWED=1 to test windowed video.
"""

import ctypes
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


def opacity(window):
    text = command("xprop", "-id", window, "_NET_WM_WINDOW_OPACITY")
    values = re.findall(r"=\s*(\d+)", text)
    return int(values[0]) / 0xffffffff if values else 1.0


def press():
    subprocess.check_call(["xdotool", "key", "F6"])


def close_window(window):
    class ClientMessage(ctypes.Structure):
        _fields_ = [
            ("type", ctypes.c_int), ("serial", ctypes.c_ulong),
            ("send_event", ctypes.c_int), ("display", ctypes.c_void_p),
            ("window", ctypes.c_ulong), ("message_type", ctypes.c_ulong),
            ("format", ctypes.c_int), ("data", ctypes.c_long * 5),
        ]

    class Event(ctypes.Union):
        _fields_ = [("client", ClientMessage), ("pad", ctypes.c_long * 24)]

    x11 = ctypes.CDLL("libX11.so.6")
    x11.XOpenDisplay.argtypes = [ctypes.c_char_p]
    x11.XOpenDisplay.restype = ctypes.c_void_p
    x11.XInternAtom.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int]
    x11.XInternAtom.restype = ctypes.c_ulong
    x11.XSendEvent.argtypes = [ctypes.c_void_p, ctypes.c_ulong, ctypes.c_int,
                              ctypes.c_long, ctypes.POINTER(Event)]
    x11.XCloseDisplay.argtypes = [ctypes.c_void_p]
    display = x11.XOpenDisplay(None)
    if not display:
        raise RuntimeError("Cannot open X11 display")
    try:
        event = Event()
        event.client.type = 33
        event.client.display = display
        event.client.window = int(window)
        event.client.message_type = x11.XInternAtom(display, b"WM_PROTOCOLS", 0)
        event.client.format = 32
        event.client.data[0] = x11.XInternAtom(display, b"WM_DELETE_WINDOW", 0)
        if not x11.XSendEvent(display, int(window), 0, 0, ctypes.byref(event)):
            raise RuntimeError("Cannot send window close")
    finally:
        x11.XCloseDisplay(display)


def main():
    windowed = os.environ.get("RETROARCH_QT_CYCLE_TEST_WINDOWED") == "1"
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
            'video_fullscreen = "' + ("false" if windowed else "true") + '"\n'
            'video_windowed_fullscreen = "true"\n'
            'audio_driver = "null"\n'
            'input_driver = "x"\n'
            'config_save_on_exit = "true"\n'
            'desktop_menu_enable = "true"\n'
            'ui_companion_enable = "true"\n'
            'ui_companion_start_on_boot = "false"\n'
            'ui_companion_toggle = "true"\n'
            'desktop_menu_show_welcome_screen = "false"\n'
            'desktop_menu_toggle_cycle = "true"\n'
            'desktop_menu_quick_menu_opacity = "0.65"\n'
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
                wait_for("video mode", lambda: fullscreen(video) != windowed)
                wait_for("video focus", lambda: focused("RetroArch Info Page Core 1"))
                press()
                main_window = wait_for("desktop window", lambda: find_window("^RetroArch$"))
                wait_for("desktop focus", lambda: focused("RetroArch"))
                wait_for("desktop above video", lambda: above(main_window, video))
                if fullscreen(video) == windowed:
                    raise AssertionError("Video mode changed opening the desktop")

                press()
                options = wait_for("Core Options", lambda: find_window("^Core Options$"))
                wait_for("Core Options focus", lambda: focused("Core Options"))
                wait_for("configured Core Options opacity", lambda: abs(opacity(options) - 0.65) < 0.01)
                subprocess.check_call(["xdotool", "key", "F7"])
                wait_for("slider opacity", lambda: abs(opacity(options) - 0.35) < 0.01)
                subprocess.check_call(["xdotool", "key", "F8"])
                wait_for("spinbox opacity", lambda: abs(opacity(options) - 0.8) < 0.01)
                subprocess.check_call(["xdotool", "key", "F9"])
                wait_for("reset context menus", lambda: "settings reset " in events.read_text())
                if "settings reset ok" not in events.read_text():
                    raise AssertionError("Settings context-menu reset failed")
                wait_for("default opacity", lambda: abs(opacity(options) - 1.0) < 0.01)
                subprocess.check_call(["xdotool", "key", "F8"])
                wait_for("restored opacity", lambda: abs(opacity(options) - 0.8) < 0.01)
                if abs(opacity(main_window) - 1.0) > 0.01:
                    raise AssertionError("Opacity changed the desktop main window")
                if events.read_text().splitlines().count("opacity control ok") != 3:
                    raise AssertionError("Opacity slider or input box did not synchronize")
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
                    wait_for(title + " opacity", lambda: abs(opacity(dialog) - 0.8) < 0.01)
                    wait_for(title + " stacking", lambda: above(video, main_window) and above(dialog, video))
                    wait_for(previous + " closed", lambda: hidden(previous))
                    if fullscreen(video) == windowed:
                        raise AssertionError("Video mode changed during the cycle")
                    previous = title

                press()
                wait_for("desktop focus", lambda: focused("RetroArch"))
                wait_for("desktop above video", lambda: above(main_window, video))
                wait_for("Shaders closed", lambda: hidden("Shaders"))
                press()
                options = wait_for("Core Options again", lambda: find_window("^Core Options$"))
                wait_for("cycle repeats", lambda: focused("Core Options"))
                wait_for("repeated Core Options stacking", lambda: above(video, main_window) and above(options, video))
                if fullscreen(video) == windowed:
                    raise AssertionError("Video mode changed during the cycle")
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

                for title in ("Core Options", "Controls", "Shaders"):
                    for close in ("Escape", "alt+F4"):
                        if title != "Core Options" or close != "Escape":
                            press()
                            wait_for("desktop focus after reset", lambda: focused("RetroArch"))
                            for target in ("Core Options", "Controls", "Shaders"):
                                press()
                                wait_for(target + " focus", lambda: focused(target))
                                if target == title:
                                    break
                        dialog = find_window("^" + title + "$")
                        subprocess.check_call(["xdotool", "windowraise", main_window])
                        subprocess.check_call(["xdotool", "windowraise", dialog])
                        wait_for("desktop raised", lambda: above(main_window, video))
                        subprocess.check_call(["xdotool", "key", close])
                        wait_for(title + " closed", lambda: hidden(title))
                        wait_for("video focus after close", lambda: focused("RetroArch Info Page Core 1"))
                        wait_for("desktop behind video after close", lambda: above(video, main_window))
                        time.sleep(0.5)
                        if (not focused("RetroArch Info Page Core 1")
                                or not above(video, main_window)
                                or fullscreen(video) == windowed):
                            raise AssertionError("Closing " + title + " did not return focus to video")

                press()
                wait_for("desktop focus", lambda: focused("RetroArch"))
                subprocess.check_call(["xdotool", "key", "alt+v", "Home", "Down", "Return"])
                wait_for("manually opened Core Options", lambda: focused("Core Options"))
                subprocess.check_call(["xdotool", "key", "Escape"])
                wait_for("video focus after manual options", lambda: focused("RetroArch Info Page Core 1"))
                time.sleep(0.5)

                press()
                wait_for("desktop focus", lambda: focused("RetroArch"))
                press()
                options = wait_for("Core Options", lambda: find_window("^Core Options$"))
                wait_for("Core Options focus", lambda: focused("Core Options"))
                subprocess.check_call(["xdotool", "windowactivate", "--sync", main_window])
                close_window(options)
                wait_for("background Core Options closed", lambda: hidden("Core Options"))
                time.sleep(0.5)
                if not focused("RetroArch"):
                    raise AssertionError("Closing a background dialog stole focus")

                subprocess.check_call(["xdotool", "key", "alt+v", "Home", "Down", "Return"])
                options = wait_for("manually opened options", lambda: find_window("^Core Options$"))
                wait_for("manual options focus", lambda: focused("Core Options"))
                external = subprocess.Popen(
                    ["xmessage", "-title", "QtCycleExternal", "External window"],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                )
                try:
                    other = wait_for("external window", lambda: find_window("^QtCycleExternal$"))
                    subprocess.check_call(["xdotool", "windowactivate", "--sync", other])
                    close_window(options)
                    wait_for("background options closed", lambda: hidden("Core Options"))
                    time.sleep(0.5)
                    if not focused("QtCycleExternal"):
                        raise AssertionError("Closing a background dialog stole external focus")
                finally:
                    external.terminate()
                    external.wait(timeout=10)

                subprocess.check_call(["xdotool", "windowactivate", "--sync", main_window])
                subprocess.check_call(["xdotool", "key", "F9"])
                wait_for("second reset", lambda:
                         events.read_text().count("settings reset ok") == 2)
                subprocess.check_call(["xdotool", "windowactivate", "--sync", video])
                subprocess.check_call(["xdotool", "key", "alt+F4"])
                if process.wait(timeout=20) != 0:
                    raise AssertionError("RetroArch failed to exit normally")
                saved = config.read_text()
                for line in ('menu_scroll_quick = "true"',):
                    if line not in saved:
                        raise AssertionError("Reset not saved: " + line)
                for name, value in (("audio_volume", 0.0),
                                    ("desktop_menu_quick_menu_opacity", 1.0)):
                    match = re.search(r'^' + name + r' = "([^"]+)"', saved, re.M)
                    if match and abs(float(match.group(1)) - value) > 0.001:
                        raise AssertionError("Reset not saved: " + name)
            except Exception:
                output.flush()
                print(log.read_text()[-6000:], file=sys.stderr)
                print(events.read_text(), file=sys.stderr)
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
