# Packaging native gamepad profiles

The native autoconfiguration task reads a gamepads.bin file from the active
driver's subdirectory. A matching loose .cfg in the configured base directory
or driver directory takes precedence. Built-in mappings remain available
when the database is absent, malformed or has no matching controller.

For a configured desktop build with media/autoconfig populated, run
`make pack-gamepads` to stage the compiled joypad backends under the object
directory. Set GAMEPAD_SOURCE and GAMEPAD_DEST to override the paths.
GAMEPAD_DRIVERS accepts a space-separated list of driver names.

Release scripts can call the same Python 3 tool directly. For example,
use one of the following commands with a fresh staging directory.

```sh
python3 tools/pack_gamepads.py media/autoconfig windows/autoconfig dinput xinput winraw
python3 tools/pack_gamepads.py media/autoconfig linux/autoconfig udev linuxraw sdl2
```

Ship the resulting autoconfig tree in place of the selected driver
directories in the release. Include any loose files the packer preserves
and the collection's license notice. The tool refuses to replace existing
driver directories. Leave user files alone on upgrades. Existing loose
profiles, including profiles from the Online Updater, retain priority.

Apple's asset builder stages HID and MFi when controller profiles are
requested. Android Phoenix uses its own APK resource. SDL3 continues to
use its separate gamecontrollerdb.cfg.

The native reader loads one driver database per connection after a loose
profile miss. It checks names and VID/PID pairs, then parses only matching
records with the regular configuration parser. The regular matcher scores
alternate identities and physical locations. Exact ties use the first
record in case-insensitive filename order, which can differ from a local
filesystem's directory order. There is no database lookup during polling.
