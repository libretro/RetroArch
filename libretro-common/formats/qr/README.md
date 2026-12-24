# Packed QR codes

Enable with HAVE_RQR=1 in Makefile.common builds. The codec has no file,
image, camera, graphics or allocator dependencies. All calls are synchronous.
Use disjoint buffers and discard the output on failure.

* rqr_encode borrows binary input and a scratch grid. It writes byte-mode
  codewords directly into error-correction blocks, chooses the smallest
  fitting version and scores all eight masks. Reuse scratch immediately.
* Cache the packed grid until the payload or correction level changes.
  Call gfx_display_draw_qr with physical dimensions, or supply rqr_draw
  with a rectangle callback. No intermediate image is required.
* rqr_decode expects an upright sampled Model 2 symbol without a quiet
  zone. It scatters codewords into the tail of the result, corrects blocks
  in place and unpacks into the front, skipping parity. Use length for
  binary payloads. Numeric, alphanumeric, byte and Kanji segments are
  supported. ECI is consumed without transcoding. Treat recovered bytes
  as untrusted input.
* rqr_scan borrows a top-down Y8, RGB24, BGR24, RGBA32 or BGRA32 frame
  for the duration of the call. Use the camera luma plane directly when
  available. Set pitch in bytes and size to the accessible extent from
  pixels. Padding after the last row is optional. Width and height must
  be 21 to 65535. Alpha is ignored.
  The scanner looks for one dark-on-light symbol, with a global threshold
  and three finder centers defining an affine map. It samples modules
  directly into the decoder without staging a raster or grid. Provide a
  quiet zone and several pixels per module for best results. Strong
  perspective, uneven lighting and mirrored input are outside its scope.
  For optional menu shortcuts and preview integration see
  [the menu sample](../../../samples/menu/qr/README.md).

From libretro-common with assertions enabled:

    cc -std=c89 -pedantic-errors -Iinclude formats/qr/rqr.c formats/qr/rqr_scan.c test/formats/test_rqr.c -o test_rqr
    ./test_rqr

Or from an MSVC developer prompt:

    cl /TC /W4 /WX /Iinclude formats\qr\rqr.c formats\qr\rqr_scan.c test\formats\test_rqr.c
    rqr.exe

## Lineage

The shared implementation replaces the previously bundled codecs. It is
based on their QR algorithms and uses the standard block parameters
reformatted from the Nayuki tables. See LICENSE for retained notices.

* https://github.com/nayuki/QR-Code-generator at
  9a217d443937f60cc56c1458c39a211d7f2d3af5 (MIT)
* https://github.com/dlbeer/quirc at
  92ebeb5430247769c13c7836e6855fd75b75c850 (ISC)
