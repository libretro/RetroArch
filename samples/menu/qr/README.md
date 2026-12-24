# QR menu session

Build with HAVE_MENU=1 and HAVE_RQR=1. The session runs inside the
existing menu. Use Command instead of Ctrl on Apple keyboards.

| Shortcut | Action |
| --- | --- |
| Ctrl+Shift+K | Toggle QR mode. Closing the menu also ends the session. |
| Ctrl+V | Encode clipboard text or scan a clipboard image. Text takes priority. |
| Ctrl+C | Copy the current payload as UTF-8 text. |
| Ctrl+Shift+C | Copy a rendered QR image on image-capable platforms. |
| Ctrl+Shift+V | Scan an open camera preview for up to ten seconds. |

On Windows with the native OLE drop target, drag the displayed square
to a bitmap-aware application to copy its image. Hold Shift when pressing
the left button to drag Unicode text instead. Escape cancels the drag.
Only valid UTF-8 without embedded NUL can be dragged as text. The drag
uses a single native transfer block for the selected format. It leaves
the clipboard alone and creates no temporary file. The Windows shell
must provide SHCreateDataObject.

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
The display and camera paths use fixed storage. Queued drops retain the
existing ownership transfer. Clipboard conversions and compressed image
decoding may allocate. Windows can borrow plain top-down 32-bit BI_RGB
DIBs and draws directly into the outgoing clipboard block.

## Focused Windows test

Run from the repository root in an MSVC developer prompt with assertions
enabled. This test substitutes clipboard, time, display and notification
callbacks. It exercises the real codec, camera sampling and shortcut
state without touching desktop data. It also reads native OLE transfer
objects after replacing the displayed symbol.

    cl /DHAVE_RQR /DHAVE_MENU /I. /Ilibretro-common/include /Ideps samples\menu\qr\test.c libretro-common\formats\qr\rqr.c libretro-common\formats\qr\rqr_scan.c libretro-common\encodings\encoding_utf.c libretro-common\compat\compat_strl.c ole32.lib user32.lib
    test.exe
