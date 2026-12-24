# Packed QR codes

Enable with HAVE_RQR=1 in Makefile.common builds. No menu entry is
installed. Call rqr_encode once per payload change, then pass the grid
to gfx_display_draw_qr during display drawing with physical dimensions.
The caller can immediately reuse the encoder scratch grid. For other
targets, rqr_draw emits synchronous opaque rectangles in pixel units.

rqr_decode takes a sampled, upright Model 2 symbol without quiet zone.
It borrows the module bits and uses the result buffer for raw codewords
before writing the payload. Use length, since zero bytes are valid.
This is a payload decoder, not a symbol detector or authenticity check.
ECI does not trigger character set conversion.

From libretro-common, run the focused test with assertions enabled:

    cc -std=c99 -Iinclude formats/qr/rqr.c test/formats/test_rqr.c -o test_rqr
    ./test_rqr

## Sources

* https://github.com/nayuki/QR-Code-generator at
  9a217d443937f60cc56c1458c39a211d7f2d3af5 (MIT). C encoder with
  const segment input to borrow byte payloads.
* https://github.com/dlbeer/quirc at
  92ebeb5430247769c13c7836e6855fd75b75c850 (ISC). Decoder and version
  tables only. Private decoder uses borrowed bitmap and output pointers,
  clears only the raw bit storage, rejects unsupported modes and omits
  mirrored grid conversion. The private headers are not a quirc ABI.

Upstream C sources are included as .inc files in one translation unit.
