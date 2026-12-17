# overlay-editor

A libretro core for previewing RetroArch overlay configuration files. Load a
`.cfg` file as content; PNG paths are resolved relative to that file. Press
left or right on the RetroPad to cycle through the layouts in configuration
order. The frontend displays the current layout name. Move the mouse to move
the on-screen crosshair, and hold the left mouse button while dragging a button
or hitbox to move its center. Mouse motion is relative; enable mouse capture in the
frontend if needed. On a touchscreen, touch and drag a button or hitbox directly.
Only one touch is supported; adding another finger cancels the touch drag until
all fingers are lifted. A drag remains controlled by the device that started
it, and if mouse and touch begin simultaneously, the mouse takes priority.
While a button is held, its CFG binding is shown in the center of the screen
(in uppercase; long bindings wrap and may be truncated). Click or tap the
**Save** button below the center, then release on it, to save edits from all
layouts. A message reports success or failure.
Some configurations
start with a deliberately hidden layout; cycle through the layouts to find
the visible controls.

The viewer draws the base overlay and descriptor images, including transparency,
on a black background at each layout's declared aspect ratio. It supports
normalized and background-image pixel coordinates, per-descriptor normalization,
overlay rectangles, and config includes. Image-less descriptors are shown as
50% transparent green rectangles or ellipses, drawn above the images. Where
they overlap, nontransparent images take selection priority over indicators;
within each group the topmost item is selected. These indicators depict
the configured base ranges, not reach or other input modifiers. Button movements
are kept in memory per layout until saved. Each save first creates a numbered
backup in the same directory, such as `backup-example.cfg.1`, then replaces the
loaded CFG. Existing backups are never overwritten. Modified descriptors are
written as overrides at the top of the file, preserving comments and includes;
included files are not changed. If the loaded CFG has changed externally,
saving fails rather than overwriting the external changes. Unsaved movements
are lost when content is unloaded. RetroArch's input handling, pressed-state effects,
overlay scaling/opacity settings, and resizing are not implemented. Frontend
overlays should be disabled while previewing to avoid drawing another overlay
on top.

The CFG directory must be writable. On POSIX systems, saving a symlinked CFG is
not supported; open the target file directly instead.

Both Makefile and CMake builds require zlib development headers and library.
Run `make` to build the core and `make test` to run the integration tests.
The Makefile builds `overlay-editor_libretro.so` on Linux.

The build uses RetroArch's in-tree `libretro-common/` directory.
RetroArch's configure-based build includes the core by default on Linux,
Windows, and macOS when overlay, PNG, and thread support are enabled. Use
`--disable-overlay_editor` to omit it or `--enable-overlay_editor` to require
it. Android builds can omit it with `HAVE_OVERLAY_EDITOR=0`; it is not built
for Meta Quest, where overlay support is disabled.

In RetroArch, choose **Load Core > Start Overlay Editor** and select a local
overlay CFG file. The built-in core loads and saves through RetroArch's threaded task queue.
It requires threaded tasks to be enabled at runtime; editing pauses while a
save is in progress. The standalone core retains synchronous file I/O.
