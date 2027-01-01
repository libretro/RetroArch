# Native DVD playback

The menu's built-in media viewer supports DVDs in XMB and Ozone when MPEG
video, threads and the audio mixer are enabled. These are enabled by default
in normal desktop builds; `--enable-webmplayer` is not required for this viewer.
With no core selected, **Load Disc** opens a physical DVD here. Opening
`VIDEO_TS.IFO` also uses the viewer. Game ISOs retain their existing
content-loading path.

The D-pad and menu confirm navigate the disc's menus. Start switches focus
between the disc and the toolbar. Open **DVD** to reach the disc menu or
select a chapter, audio track or subtitle from the current title. **CC**
opens subtitles directly, including Off. Previous and next skip chapters.
Info cycles audio while the disc has focus. Disc restrictions can limit
the available choices.

Use Up and Down to highlight a choice, Left and Right to turn pages, and
confirm to apply. An asterisk marks the current choice. Click or tap a
row to select it, either side of the paged heading to turn pages, or
outside the list to dismiss it. Pause and shaders use the same controls
as other viewer movies.
The display ratio follows DVD metadata, including anamorphic video. Elapsed
and total time describe the current program chain, using cell/NAV metadata
and PAL/NTSC frame fractions. Nonlinear multi-PGC titles do not have a single
precomputed duration. Title playback supports the timeline and +/- seconds
controls when the disc permits time searches. Seeking finds the preceding
DVD navigation unit by its cell-relative timestamp, including variable-rate
titles; resolution is one VOBU (typically about half a second). Seeking while
paused replaces the still frame and keeps playback paused. Disc menus and
interleaved-angle titles do not expose time seeking.

The separate built-in media *core* adapter can be built with
`--enable-webmplayer`, MPEG video support and threads enabled.
The player uses libretro-common's DVD source, program-stream parser,
MPEG-2 decoder, AC-3/LPCM decoders and colour conversion. It does not link
an external DVD engine or use FFmpeg for playback.

The reusable playback worker and libretro callback adapter live in
`libretro-common/media/dvd_media.c`. Frontends and cores can use the same
player through `libretro-common/include/media/dvd_media.h`; there is no
RetroArch settings or global-state dependency. MPEG, AC-3/LPCM and thread
support are required when linking this optional player.

Open `VIDEO_TS.IFO` to follow the disc's first-play and menu commands.
On menu drivers without the DVD viewer, **Load Disc** can use this adapter
if built. A selected game core keeps its existing disc path. An ISO can be opened explicitly using the
builtin media core (`-L webm`); game ISOs are not automatically classified
as movies. Standalone VOB files also play.

Controls: Start pauses/resumes; B activates the selected DVD button;
the D-pad moves between menu buttons; Select opens the title menu; Y
opens the root menu; X resumes the title; A skips a still. L/R select
the previous/next chapter, and L2/R2 select the previous/next title.
L3 cycles supported audio tracks; R3 toggles user subtitles while retaining
forced subtitles. Pointer and mouse selection are supported. Disc
user-operation restrictions apply. DVD save states are unavailable.

The DVD VM follows first-play, menu and title commands. Native SPU
rendering supplies subtitles and menu highlights, including still menus.
AC-3 and LPCM tracks are selected from IFO/PGC metadata. 48/96-kHz PCM
is delivered at its native rate for the frontend's existing resampler.

Disc reads, decoding, downmixing and RGB conversion run on a worker.
Bounded SPSC video/audio slots lend final output to frontend callbacks.
Partial audio acceptance retains the unread samples. Silent video and a
video tail after audio EOF follow the frontend cadence; timestamps and
cell generations bound presentation. Unload cancels and retires a worker
asynchronously, including when its output queue is full.

The native CSS implementation authenticates supported optical drives,
verifies disc keys and obtains title keys. When a drive refuses a title
key, bounded known-plaintext recovery is attempted. An independently
established key can be reused for another VOB domain after a 16-byte
known-plaintext check or strict native MPEG validation confirms a complete
I-frame with encrypted coded bytes and no decode errors. Keys cover each VMGM menu, VTS menu or concatenated
VTS title domain, with physical file extents mapped separately. Unverifiable
domains remain errors. Drive region settings are never changed. Authentication transport is provided
on Windows and Linux; other platforms can attempt recovery from readable
sectors. Encrypted images may also supply title keys through the source
API. Keys are not saved to disk.

ISO sources require an ISO-9660 bridge; UDF-only filesystems are unsupported.
MPEG/DTS-only audio selections and interleaved ILVU angle playback remain
unsupported; interleaved cells are rejected before reading their payload.
The native player is separate from the emulated Sony DVD Player in
parallel-ps2, which requires compatible console firmware and its own
authentication material.

From `libretro-common/samples/formats/dvd`:

```sh
make check SANITIZER=address,undefined
make SANITIZER=address,undefined -f Makefile \
  -f ../../../../cores/libretro-media/dvd_test.mk dvdworker-test
sh ../../../../cores/libretro-media/dvd_fixtures.sh ./dvdworker_test
python3 ../../../../cores/libretro-media/dvd_content_test.py
```

The fixture script uses FFmpeg only to generate test media. It covers
AC-3 movies, video-only titles longer than the video ring, video outlasting
audio, and 96-kHz LPCM. The worker harness also checks backpressure,
backward-PTS epochs, audio-rate changes, AV republication, cancellation and
failed replacement setup. Native Windows optical probing can additionally
be built with `DVD_TEST_CDROM=1` and run as
`dvdworker_test.exe cdrom://G:/drive.iso --probe`.


To exercise menus through the real worker and frontend callbacks, generate
an original disc fixture with developer tools (`ffmpeg`, `dvdauthor`,
`spumux` and `genisoimage`), then run:

```sh
python3 cores/libretro-media/dvd_menu_fixture.py /tmp/native-dvd-menu
cd libretro-common/samples/formats/dvd
make SANITIZER=address,undefined -f Makefile \
  -f ../../../../cores/libretro-media/dvd_navigation_test.mk dvdnavigation-test
./dvdnavigation_test /tmp/native-dvd-menu/dvd-menu.iso \
  /tmp/native-dvd-menu/dvd/VIDEO_TS
```

This test checks menu highlights, stills, chapter selection, tones,
menu-call/resume, stale input, partial audio acceptance and asynchronous
retirement. The authoring tools are not runtime dependencies.
