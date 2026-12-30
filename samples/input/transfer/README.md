# Core transfer sample

Build from the RetroArch root on Linux and run with a small local file.

```sh
cc -shared -fPIC -Ilibretro-common/include samples/input/transfer/transfer_core.c -o transfer_libretro.so
./retroarch -L ./transfer_libretro.so test.bin
```

With the menu closed, paste text or drop a file. The screen turns green.
Copy returns the text or first path and turns the screen red. Ctrl-drag
with the left mouse button into a text editor to export the selection.
Drop a PNG and Ctrl-drag into an image editor to export the encoded PNG.
The sample never opens paths. It keeps at most 4096 bytes for clipboard
copy and retains its previous clipboard selection on image input.

## Core API

Register the desired actions with `RETRO_ENVIRONMENT_SET_TRANSFER_CALLBACK`.
Use the return value to detect support. Only the main core receives events.
Read borrowed data inside the callback and keep COPY output valid until
the next call into the core. File paths in one event are consecutive
NUL-terminated strings within the event's byte count.

After registration, use `RETRO_ENVIRONMENT_SET_TRANSFER_MIME` to opt into
one private binary clipboard type. The sample uses
`application/x-libretro-sample`. On X11, check a binary round trip by
copying this selection, pressing Ctrl+V then Ctrl+C in the core, and
reading the result with xclip.

```sh
printf 'a\000b' | xclip -selection clipboard -t application/x-libretro-sample
# Paste and copy in the running sample before reading the result.
xclip -selection clipboard -t application/x-libretro-sample -o | od -An -tx1
# Expected bytes are 61 00 62
```

Use lowercase letters, digits, dot, plus, underscore and hyphen after
`application/x-`. Changing the type discards pending events. The native
X11 and Wayland selections use the MIME name directly. Wayland tracks
the first private type on an incoming offer. Win32 uses the registered
name `Libretro Transfer v1 ` followed by the MIME name, with a 32-bit
little-endian payload length before the bytes to exclude HGLOBAL padding.

Publish a nonempty UTF-8 string including its terminator or PNG bytes with
`RETRO_ENVIRONMENT_SET_DRAG_SOURCE` when the selection changes. The
frontend copies it once. Pass NULL to clear it. A published offer enables
the gesture across the game window. Publication does not guarantee a
destination will accept the drag.

RetroArch limits each binary clipboard payload and drag snapshot to
16 MiB. Both features require menu support and lock-free pointer atomics.
Desktop drag sources share the QR drag implementation (HAVE_RQR) on
X11, Wayland and Win32. Windows resolves SHCreateDataObject at runtime.
Binary clipboard support on X11 and Wayland uses the PNG selection
transport (HAVE_RPNG), with threads required on Wayland.
