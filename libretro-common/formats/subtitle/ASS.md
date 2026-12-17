# Native SSA and ASS rendering

Open a UTF-8 sidecar with `rsubtitle_ass_begin` or use timed Matroska packets
with `rsubtitle_ass_begin_cues` and optionally `rsubtitle_ass_take_header`.
After `rsubtitle_srt_iterate` returns 1, call `rsubtitle_ass_render` with
the playback time in microseconds and the size of the drawing surface.
The renderer measures each active event before painting it. The target
supplies a fallback glyph callback and a clipped rectangle callback.
Both use straight ARGB colors and top-left pixel coordinates.

The parser keeps script text in the input allocation. It produces separate
fallback text only for events with escapes or markup. Vector-only events
have empty fallback text. Keep the track alive while drawing. Threads
can take a reference with `rsubtitle_ass_retain` and release it with
`rsubtitle_srt_free`. A track caches one canvas and RTT scratch space.

## Supported features

- Script coordinates use PlayResX and PlayResY. Alignment uses the named
  style, legacy `\a` or `\an`. `\pos` selects an anchor. `\move` can take
  start and end times in milliseconds.
- Primary and secondary colors, size, face, bold, italic, underline and
  strikeout come from styles and inline overrides. Use `\fn`, `\fs`, `\c`,
  `\1c`, `\2c`, `\b`, `\i`, `\u`, `\s` and `\r`. A reset returns to the
  event style. The fallback font driver determines which effects it can
  draw. RGUI's fallback uses fixed-size glyphs.
- A sidecar can include up to 32 encoded fonts under `[Fonts]`. Match the
  face to the attachment filename stem, ignoring case, spaces and an
  underscore suffix. For example, `\fnTest Face` selects `TestFace_0.ttf`.
  If the filename does not match, RTT checks the font's Unicode family,
  typographic family, full name and PostScript name. There is no system
  font search.
- Matroska SSA and ASS tracks also load TTF and OTF attachments. The
  worker inspects up to 256 attachment entries and accepts up to 32 fonts
  totaling 16 MiB. It reads each font directly into track storage in
  chunks of at most 64 KiB. RTT borrows those bytes for rendering.
- `\k` changes syllable color. `\K` and `\kf` sweep across embedded glyphs
  and advance by character on the fallback driver. `\ko` uses the basic
  syllable timing without outline suppression. `\fad` fades the cue.
  `\t` interpolates size and color with optional timing and acceleration.
- `\p1` through `\p16` draw filled paths. `m`, `l` and `b` provide moves,
  lines and cubic curves. `\p0` returns to text. Each contour closes
  independently. Splines, clipping masks and 3D transforms are unsupported.

Drawing is bounded to eight simultaneous events, 64 lines per event,
4096 layout steps per pass, 63 independently timed sweep segments,
512 points per contour, 256 by 256 pixels per embedded glyph and 32768
rectangle submissions per frame. Use explicit `\N` line breaks. Automatic
typesetting, complex script shaping and collision avoidance are limited.

Run `make check` in the subtitle_srt sample directory for deterministic
time, color, position, path coverage and embedded font tests.
