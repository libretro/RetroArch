"""Run with python3 test_gamepad_profiles.py and a JDK, no Android SDK needed."""

from pathlib import Path
import subprocess
import tempfile
import unittest
import zipfile

import build_apk


class GamepadProfilesTest(unittest.TestCase):
    def test_android_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            packer = Path(build_apk.HERE) / "PackGamepadProfiles.java"
            self.addCleanup(setattr, build_apk, "HERE", build_apk.HERE)
            build_apk.HERE = tmp
            with zipfile.ZipFile(root / "empty.apk", "w") as apk:
                build_apk.add_gamepad_profiles(apk, tmp)
                self.assertEqual(apk.namelist(), [])
            source = root / "assets/autoconfig/android"
            source.mkdir(parents=True)
            (root / packer.name).write_bytes(packer.read_bytes())
            profile = ('input_driver = "android"\ninput_device = "Pad"\n'
                       'input_device_alt1 = "USB Pad"\ninput_vendor_id_alt1 = "123"\n'
                       'input_product_id_alt1 = "456"\ninput_a_btn = "96"\n')
            (source / "pad.cfg").write_text(profile)
            (source / "wrong.cfg").write_text(profile.replace("android", "udev"))
            (source / "unknown.cfg").write_text('input_device = "Pad"\n')
            (source.parent / "other.cfg").write_text(profile)
            loose = root / "loose"
            subprocess.run(["java", str(packer), str(source), str(loose), "loose"], check=True)
            self.assertEqual(list(loose.rglob("*.cfg")), [loose / "android/pad.cfg"])
            with zipfile.ZipFile(root / "test.apk", "w") as apk:
                build_apk.add_gamepad_profiles(apk, tmp)
                self.assertEqual(apk.namelist(), ["retroarch-gamepads.bin"])
                data = apk.read("retroarch-gamepads.bin")
                self.assertEqual(data[:9], b"RAP1\0\0\0\1\2")
                self.assertIn(b"USB Pad\0\x7b\1\xc8", data)
                self.assertTrue(data.endswith(b"pad.cfg\0" + profile.encode()))


if __name__ == "__main__":
    unittest.main()
