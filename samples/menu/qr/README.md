# QR menu session

Build with HAVE_MENU=1 and HAVE_RQR=1. The session runs inside the
existing menu. Use Command instead of Ctrl on Apple keyboards.

| Shortcut | Action |
| --- | --- |
| Ctrl+Shift+K | Toggle QR mode. Closing the menu also ends the session. |
| Ctrl+V | Encode clipboard text or scan a clipboard image. Text takes priority except on Android, which tries the image before URI coercion. |
| Ctrl+C | Copy the current payload as UTF-8 text. |
| Ctrl+Shift+C | Copy a rendered QR image on image-capable platforms. |
| Ctrl+Shift+V | Scan an open camera preview for up to ten seconds. |

## Profiles and invitations

Choose **Share via QR** at the bottom of one of these Quick Menu lists.
Press OK to copy the image on supported platforms. Tap or press Back to
close the code. On the other device, open the corresponding list and
choose **Paste QR** or **Scan QR with Camera**.

| List | What the code transfers |
| --- | --- |
| Core Options → Manage Core Options | All option choices, including defaults and hidden options. Both cores must report the same name, keys, choices, defaults and order. |
| Controls → Port N Controls | One RetroPad button and analog remap table. Choose the destination port on import. Physical controller bindings, keyboard mappings and hotkeys stay local. |
| Shaders → Shader Parameters | Parameter values for an already loaded shader chain. Load matching passes and parameters first. No shader files, paths or executable code are imported. |

The confirmation shows the change count and up to four examples. Cancel
is selected initially. Normal save settings still apply. **Undo Last QR
Import** is available for the latest import in the same menu session,
on the destination list, while the result is unchanged. A profile and its
undo snapshot must each fit in one symbol (2,953 bytes maximum).

In **Netplay**, a publicly listed host can share an invitation. Refresh
the Internet room list on the recipient, then paste or scan the code to
highlight a unique visible match. Check the listing before joining.
The code identifies a listing by host nickname, core, game name and game
CRC. It carries no connection address or password and does not authenticate
the host. Identical listings cannot be distinguished.

In **System Information**, **Share System Summary via QR** produces plain
text readable by a phone. It includes RetroArch and core versions, driver
settings, configured refresh rate, VSync, audio sync and audio latency.
It omits logs, content paths, usernames and credentials.

On Windows with the native OLE drop target, drag the displayed square
to a bitmap-aware application to copy its image. Hold Shift when pressing
the left button to drag Unicode text instead. Escape cancels the drag.
Only valid UTF-8 without embedded NUL can be dragged as text. The drag
uses a single native transfer block for the selected format. It leaves
the clipboard alone and creates no temporary file. The Windows shell
must provide SHCreateDataObject.

On macOS, drag the square for PNG or hold Shift at mouse-down for text.
The window selects the available drag API at runtime. Incoming QR image
drops retain immutable data until the menu finishes reading it.

On X11, drag the square to an Xdnd target for image/png. Hold Shift
when pressing the left button for UTF-8 text. Escape cancels. Only
XdndSelection is used. The source keeps one bounded transfer buffer
until completion or timeout. PNG export paints directly into one-bit
scanlines in that buffer. Text is copied once because X11 can request
it after the menu has replaced the symbol.

On Wayland, press inside the QR square and move at least five buffer
pixels. A normal drag offers image/png. Hold Shift at the initial press
to offer UTF-8 text. The compositor negotiates a copy with the target.
Alt-drag keeps its window-move behavior. A pointer locked to the
window cannot start a QR drag.

X11 and Wayland share a single outgoing drag buffer. Wayland keeps the buffer
until the source finishes and its last pipe drains. It supports four
simultaneous reads of that payload. A pipe with no progress for five
seconds is closed. No sender thread or temporary file is needed.

To scan, first select Settings > Camera > Preview and wait for a live
picture. The scanner borrows at most five preview frames per second.
It does not start a camera, take over a core, or request permissions.
Only planar luma and raw XRGB previews are supported.

With QR mode on, drop text, a single local image file, or supported
encoded image data into the menu. Available formats depend on the
platform drop handler and built-in image decoders. Native text entry
and key binding capture take priority. Decoded URLs are inert. The
session never navigates, imports settings or automatically copies data.

The displayed symbol uses byte mode and low error correction (up to
2953 bytes). Re-encoding preserves the payload bytes and
can change the mask, segment structure and ECI. Copying text rejects NUL and invalid UTF-8.
The display and camera paths use fixed storage. The scanner can borrow
the packed one-bit rows of RetroArch QR PNGs directly on macOS, Windows,
X11 and Wayland. Enable HAVE_RPNG for PNG clipboard support on Windows
and Linux. Other image layouts still use the normal decoder. Windows
also borrows plain top-down 32-bit BI_RGB DIBs and draws directly into
the outgoing clipboard block. X11 and Wayland keep the final PNG for
deferred clipboard requests. They alternate between two text slots so
an outstanding clipboard selection survives changes to the QR session.
X11 lends ASCII directly and converts Latin-1 requests in bounded chunks.

For incoming QR drops, X11 and Wayland pass the received text or encoded
image buffer to the menu queue. The queue releases it on completion,
replacement or cancellation. If all three slots are occupied, the normal
copying path remains available. X11 incremental transfers still assemble
the chunks into one contiguous buffer before handing it to the queue.

On Android, pass HAVE_RQR=1 to ndk-build and use the matching Java
activity. Paste accepts a single content URI. A reusable 64 KiB direct
buffer handles known-length QR PNGs. Other images and unknown lengths
use the bitmap decoder. The scanner borrows locked RGBA rows with
their original stride and releases them before recycling the bitmap.
Other formats and failed locks fall back to a pixel array. Android 4.4+
can reuse one mutable ARGB bitmap of matching dimensions up to 4 MiB.
A rejected reuse retries with a fresh decode. Android 4.1–4.3 keep the
ordinary decode path. Text paste converts UTF-16 into session storage.

Ctrl+Shift+C publishes a read-only PNG URI from the in-memory provider.
The latest successful QR image copy remains available while the process
lives, independently of drag expiry. Pasting it back into RetroArch
scans a view of those bytes. Test this by copying a QR, changing the
displayed symbol, pasting and checking the original text with Ctrl+C.

On Android 7.0 and later the QR menu accepts one plain-text item or
one image content URI dragged into the activity. The source must allow
read access. The menu holds the temporary grant while the item is queued
and releases it when consumed, replaced or discarded. Images use the
same direct buffer and bitmap fallback as paste. No storage permission
or intermediate file is needed.

On Android 7.0 and later, drag the displayed square into another app
for a PNG, or hold Shift when starting the drag for UTF-8 text. The PNG
is shared through a read-only content URI. Open it within one minute
of starting the drag and before the next image drag. Readers that
already opened the pipe can finish after the URI expires. To check
outgoing transfers in split screen, drop into an image editor and
scan the resulting image, then Shift-drag into a text editor and
compare the two payloads.

To check incoming drops in split screen, enable QR mode, drag a short
Unicode string from another app and use Ctrl+C to check the payload.
Repeat with a RetroArch QR PNG, then with a re-encoded image. A multiple
selection or a file URI alone should be rejected. Close QR mode and
verify the app no longer accepts the drag.

## Focused Windows test

Run from the repository root in an MSVC developer prompt with assertions
enabled. This test substitutes clipboard, time, display and notification
callbacks. It exercises the real codec, camera sampling and shortcut
state without touching desktop data. It also reads native OLE transfer
objects after replacing the displayed symbol.

    cl /DHAVE_RQR /DHAVE_MENU /DHAVE_RPNG /I. /Ilibretro-common/include /Ideps samples\menu\qr\test.c libretro-common\formats\qr\rqr.c libretro-common\formats\qr\rqr_scan.c libretro-common\encodings\encoding_utf.c libretro-common\compat\compat_strl.c libretro-common\encodings\encoding_crc32.c libretro-common\encodings\encoding_deflate.c ole32.lib user32.lib shell32.lib
    test.exe

## X11 transfer test

Use a private Xvfb server. The test drives the server pointer through
XTest and changes selections on that server. Run from the repository
root with Bash, Xlib, XTest, libpng, Xvfb and xauth installed.

    gcc -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
        -DHAVE_MENU -DHAVE_X11 -DHAVE_RQR -DHAVE_RPNG -I. -Ideps -Ilibretro-common/include \
        samples/menu/qr/x11.c frontend/drivers/clipboard_desktop.c libretro-common/formats/qr/rqr{,_scan}.c \
        libretro-common/encodings/encoding_{crc32,deflate}.c \
        -lXtst -lX11 -lpng -o qr-x11
    xvfb-run -a env RQR_PRIVATE_XVFB=1 ./qr-x11

The receiving connection checks both formats, decodes PNG with libpng
and verifies the QR payload. The test also covers cancellation, receiver
loss, timeout, selection ownership and a version 40 binary payload.
Clipboard checks cover repeated text and image replacement, ASCII loans,
multi-chunk Latin-1 conversion and refusal of lossy text conversion.

## Wayland transfer test

Run this from the repository root on Linux after configuring RetroArch
with Wayland support to generate its protocol headers. Use Bash, GCC
and libwayland-client. A private socket pair supplies the proxies, so
the test needs no desktop session.

    gcc -O2 -ffunction-sections -fdata-sections -Wl,--gc-sections \
        -DHAVE_MENU -DHAVE_WAYLAND -DHAVE_RQR -DHAVE_THREADS -DHAVE_RPNG -I. -Ideps -Ilibretro-common/include \
        samples/menu/qr/wayland.c libretro-common/formats/qr/rqr{,_scan}.c \
        libretro-common/encodings/encoding_{crc32,deflate}.c \
        libretro-common/rthreads/rthreads.c -pthread -lwayland-client -o qr-wayland
    ./qr-wayland

The test covers partial writes, early finish, competing requests, closed
pipes, timeouts, MIME selection and reusing the transfer buffer. It
also checks short clipboard writes, a broken pipe and two concurrent
writes during selection replacement. The slow reader verifies every
byte and the test checks that the final reader releases the payload
exactly once before the selection slot is reused.

## Live Wayland round trip

On Linux, generate the Wayland protocol headers as above. Install Weston
with its X11 backend and kiosk shell, Xvfb, xauth, xwininfo and xdotool.
Run from the repository root with Bash.

    bash samples/menu/qr/weston.sh

The script runs Weston inside a private X server with its own Wayland
socket. It moves the pointer from the source surface to a receiving
subsurface, then requests clipboard data. The client exercises the
RetroArch source callbacks and supplies the Shift state for text drag.
It scans both received PNGs and compares both UTF-8 transfers with the
original message. The receiver is a test client within the same process.

## Physical Android round trip

On Linux x86-64, use Python 3, a JDK with the Java 8 release target,
Android SDK build tools with D8, an Android platform jar and adb. Use
NDK r22 for the API 16 ARMv7 and x86 targets. The 64-bit targets use
API 21. Select one connected test device explicitly.

    python3 samples/menu/qr/android/run.py --serial SERIAL \
        --ndk "$ANDROID_NDK_HOME" --android-jar "$ANDROID_HOME/platforms/android-31/android.jar" \
        --d8 "$ANDROID_HOME/build-tools/35.0.0/d8"

For Windows platform tools under WSL, pass --adb adb.exe and run from
a Windows-mounted working directory. The runner builds in a temporary
directory, pushes a read-only dex jar and native library into a unique
device directory under /data/local/tmp, launches app_process, then
removes the directory. It does not install an application.

The harness compiles the activity's decode and recycle methods and the
native bitmap and UTF-16 visitors from the checkout. It substitutes an
in-memory content resolver, scans the packed PNG and decoded bitmap,
checks bitmap reuse and low-memory cleanup, and reads the provider pipe
across a replacement. Success prints ANDROID_QR_PASS. The test leaves
the system clipboard alone. It does not exercise Android UI events,
manifest registration or cross-application URI grants.

## Codec allocation check

Run the round-trip suite with GNU ld or LLD. Any allocation or free
through these entry points aborts the test.

    cc -std=c89 -pedantic-errors -DRQR_TEST_NO_HEAP -Ilibretro-common/include \
        libretro-common/test/formats/test_rqr.c libretro-common/formats/qr/rqr.c \
        libretro-common/formats/qr/rqr_scan.c -Wl,--wrap=malloc,--wrap=calloc \
        -Wl,--wrap=realloc,--wrap=free -o qr-no-heap
    ./qr-no-heap
