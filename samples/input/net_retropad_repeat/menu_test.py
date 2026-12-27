#!/usr/bin/env python3
"""Exercise Remote RetroPad through the real menu. Pass a RetroArch executable
built with RGUI, networking, network commands, network gamepad and overlays.
Only the loopback command interface is opened. No receiver is enabled.
"""
import re
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def run(exe, directory, config, port, first):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as client:
        client.settimeout(2)

        def command(text):
            client.sendto((text + "\n").encode(), ("127.0.0.1", port))

        def menu(action):
            command("MENU " + action)
            return client.recv(65535).decode()

        def choose(page, title):
            row = re.search(r"^(\d+)\t" + re.escape(title), page, re.M)
            assert row, (title, page)
            return menu("a " + row[1])

        proc = subprocess.Popen([exe, "--menu", "--config", str(config)],
                                cwd=directory)
        try:
            for _ in range(10):
                assert proc.poll() is None
                time.sleep(0.2)
                try:
                    page = menu("show")
                    break
                except (socket.timeout, ConnectionResetError):
                    continue
            else:
                raise RuntimeError("no MENU command reply")
            if "MESSAGE " in page:
                page = menu("b")
            page = choose(page, "Start Remote RetroPad")
            # The null input driver cannot provide touch feedback.
            assert "Vibrate on Key Press" not in page, page
            if first:
                assert "Controller Layout (Auto)" in page, page
                page = choose(page, "Controller Layout")
                page = choose(page, "SNES / Super Famicom")
                page = choose(page, "Edit Overlay")
                assert "Preset source  builtin:snes" in page, page
                page = menu("b")
                page = choose(page, "Enter Receiver Address")
                assert "KEYBOARD " in page, page
                menu("type 127.0.0.1:59177")
                command("MENU_TOGGLE")
                time.sleep(0.1)
                page = menu("show")
            assert "Controller Layout (SNES / Super Famicom)" in page, page
            assert "Reconnect to 127.0.0.1:59177" in page, page
            if first:
                page = choose(page, "Connect a Remote Controller")
                page = choose(page, "Receiver Name")
                menu("type Living Room PC")
                page = menu("show")
                assert "Living Room PC" in page, page
                page = menu("b")
                page = choose(page, "Auto-connect to 127.0.0.1:59177")
            assert "Turn Off Auto-connect to 127.0.0.1:59177" in page, page
            if not first:
                page = choose(page, "Controller Layout")
                page = choose(page, "Auto")
                assert "Controller Layout (Auto)" in page, page
                page = choose(page, "Forget Recent Addresses")
                assert "Reconnect to" not in page and "Auto-connect" not in page, page
            command("QUIT")
            assert proc.wait(timeout=10) == 0
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait()
        settings = config.read_text(encoding="utf-8-sig")
        assert 'input_overlay = "builtin:neo-retropad"' in settings
        assert 'remote_pad_name = "Living Room PC"' in settings
        assert ('remote_pad_auto = "127.0.0.1:59177"' in settings) == first
        assert ('remote_pad_overlay = "builtin:snes"' in settings) == first


def main():
    exe = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        config = Path(tmp) / "remote.cfg"
        config.write_text(f"""menu_driver = "rgui"
video_driver = "null"
audio_driver = "null"
input_driver = "null"
input_joypad_driver = "null"
user_language = "0"
menu_show_start_screen = "false"
confirm_quit = "false"
config_save_on_exit = "true"
network_cmd_enable = "true"
network_cmd_bind_address = "127.0.0.1"
network_cmd_port = "{port}"
input_overlay_enable = "false"
input_overlay = "builtin:neo-retropad"
""", encoding="utf-8")
        run(exe, tmp, config, port, True)
        run(exe, tmp, config, port, False)
    print("PASS remote RetroPad menu")


if __name__ == "__main__":
    main()
