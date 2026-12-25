# Importing overlay artwork

Open the overlay editor's layout canvas. Drop local images onto the canvas or
paste a clipboard image at the pointer. Without a canvas pointer, paste uses
the centre. The canvas fits large artwork inside the page and keeps its aspect
ratio. Drag the selection to move it or use its resize handle.

* A single drop on the selected control replaces its artwork and retains its
  binding and input region. Paste always inserts a separate decoration.
* Dropping several files adds a selection you can move together. Each image
  remains independently editable.
* Choose a binding in the editor to make a decoration interactive. The default
  `nul` binding leaves the image decorative.

## Editing and arranging controls

Double-click or double-tap a button to edit it. You can also choose
**Edit Button...** from the context menu. Select **Input Binding** and
pick an action. **More Bindings** cycles through the available actions.
The current binding has a > marker. Changing the binding leaves the
artwork alone.

For supported procedural shapes, **Appearance...** lets you change the
shape, fill, stroke and opacity in place. Tap the left or right half of
a row to decrease or increase its value, or use Left and Right on a pad.

Choose **Snap to Controls** for centre and edge guides during a single
drag, or **Snap to Grid** for five-percent steps. Snapping starts off
and can be disabled again from the same menu.

Drag a box around multiple controls, then choose **Arrange Selection...**.
Align centres in a row or column, or space three or more centres evenly
between the outermost ones. Existing groups move together. **Larger** and
**Smaller** scale artwork, touch areas and spacing together. **Group**
joins the selection and **Ungroup** separates its members. **Bring to
Front** and **Send to Back** preserve the relative order of selected
controls. **Lock Position** blocks moving and resizing while leaving
button editing available. Use **Unlock Position** to move again.

## Adding a procedural LED

Choose **Add LED** from the canvas menu. A green circle appears at the
pointer or at the centre when opened from the toolbar or gamepad. Move and
resize it like a button. It has no input binding. The editor assigns the
first free LED number on this page, from 1 to 32.

Select the indicator in **Overlay Parameters** to change its number, color
or opacity. LED 1 follows core LED index 0. Save the preset and use the
**overlay** LED driver to see activity from cores that report LED states.
The editor shows the indicator even when it is off during gameplay.

## Keyboard shortcuts

Use Command on macOS and Ctrl elsewhere. Image tools apply to a single
selection. Rotation and shape fitting also work on saved PNG artwork.

| Shortcut | Action |
| --- | --- |
| Ctrl+V | Paste an image, a copied image file or copied controls |
| Ctrl+R | Rotate imported pixels clockwise by a quarter turn |
| Ctrl+B | Stretch an unbound import to the page and move it behind the controls |
| Ctrl+T | Preview a procedural version of the selected image |
| Ctrl+Z | Undo the last edit |
| Ctrl+Y | Redo that edit |

Select one imported image and choose **Convert to Procedural** below Copy
in the canvas menu. Open it with a right-click, a long press or the toolbar
ellipsis. Ctrl+T opens the same preview. Compare Original and Procedural
side by side in landscape or top to bottom in portrait. Tap **Apply** to
replace the image in one undoable edit, or **Cancel** to keep it. With a
controller, use Left and Right to choose, OK to confirm, or Back to cancel.
Right-click also cancels. Cancelling leaves undo and redo history intact.

Conversion compares a 32 × 32 coverage grid with the built-in renderer.
Supported silhouettes include circles, rings, squares, rounded rectangles,
stars cut out of circles, archive boxes, back arrows, plus signs and
information badges. Keyboard caps are checked separately for their face
and rim colours. For other single-colour icons, the editor traces the
silhouette on a grid up to 256 × 256, including holes and detached parts.
Flat icons can use up to four distinct RGB colours, each with its own
opacity. The editor checks the silhouette and each accent separately
against the original before applying the conversion. Each accent
replaces the underlying colour so translucent details stay translucent.
When extra shades occur along antialiased edges, the editor checks that
they blend nearby flat colours and splits their coverage between those
colours. It leaves broad gradients, complex outlines and poor matches
unchanged. Use Undo and Redo to compare the result on the canvas.
Save writes referenced raster artwork as relative PNG
files beside the preset. Procedural shapes are stored directly in the preset.

Image tools require PNG support. File drops require a frontend with menu drop
support. A drop accepts up to 32 files. Each image can contain up to 16 Mi
pixels, with 32 Mi pixels available for distinct staged images in a session.

## Managing pages

Choose **Pages...** in the canvas menu. The current page is marked with
`>`. Select a page to edit it or choose **More Pages** to cycle through
groups of five. Browsing the list leaves the active page unchanged.

Select one button and choose **Pages...** → **Link Button to Page...**.
Choose a destination to replace the button's action with a page switch.
The canvas stays on the source page. Undo restores the previous action.
Use **Go to Linked Page** to inspect the destination, or open the picker
again to change it. **Remove Page Link** leaves a standalone switch
unbound and keeps other actions on a combined button. Save the preset
to keep the changes.

To send a button or a box selection to another page, choose **Pages...**
then **Transfer Selection...**. Choose **Copy to Page...** to keep the
originals or **Move to Page...** to remove them from the source. Pick a
destination. The transferred controls open selected, ready to drag together.
Positions and sizes are relative to the page, so check the result when
switching orientation. Named links keep their destinations. The clipboard
is unchanged. Undo reverses the whole transfer and returns to the source.

Choose **New Page...** and select **New Landscape Page** or **New Portrait Page**.
The initial choice follows the screen orientation. The new page opens blank.
Add a button or paste a selection, then link a button back to the original
page so you can return during play. On the original page, link a button to
the new page. Save the preset to keep both links.

**New Page...** also offers two ways to reuse a layout.

- **Duplicate Rotation Pair** appears when the active page and its opposite
  orientation switch back to each other on rotation. It copies both pages
  and connects the copies. Links to other pages still point to their
  original destinations. Link a button on an existing page to the new pair
  to reach it during play.
- **Fit Controls to Portrait** or **Fit Controls to Landscape** creates a
  single page with uniformly scaled controls. Portrait places the layout
  at the bottom. Landscape centres it horizontally. The new page uses the
  full canvas and leaves out the source background, page rectangle and
  viewport. Check the positions and set up navigation before saving.
  Use **Pair for Rotation...** to connect it to the original.

Undo removes the entire new layout, including both pages of a copied pair.

### Pairing pages for rotation

Open **Pages... → Pair for Rotation...** on either layout. Pick a page
with the opposite orientation. The current partner has a > marker.
The two pages now point to each other. Save the preset and enable overlay
auto-rotation to use the pair during play. Switching manually still runs
each button's original action.

Pairing replaces any previous explicit pair on either side. **Restore
Default Rotation** removes the override and returns to the first button
that targets the opposite orientation. Undo and Redo cover both pages.
The picker uses the lowercase landscape and portrait markers in the
page names and appears when an opposite orientation is available.

Version 2 presets store the other page's name in overlayN_rotation_target.
Single-page copies and QR exports leave out the pairing. **Duplicate
Rotation Pair** reconnects both copies.

### Renaming and removing pages

**Rename Page** opens the keyboard with the current name. Enter a unique
name. The editor keeps the existing orientation marker, so typing
`Arcade` on a landscape page gives you `landscape-Arcade`. The full name
must fit in 63 UTF-8 bytes. Buttons pointing to this page update together
with the name. Undo reverses both changes in one step.

**Duplicate Page** opens a separately editable copy of the active page.
It keeps custom manifest fields and shares existing artwork files.
**Remove Page** asks for confirmation with Cancel selected. The last page
and pages targeted by other pages are protected. Undo and Redo apply to
the entire operation. Save the overlay to keep the changes.

## Sharing a procedural page

Open **QR Code...** on the canvas and choose **Share Page via QR**.
On the other device choose **Import from QR**, scan or paste the code,
review the page name and controls, then choose **Add New Page**. The
editor opens the new page. Save the overlay to keep it. Undo removes the
page and returns to the previous one.

A page includes the control positions, invisible touch areas, procedural
artwork, groups, LED assignments, aspect ratio and display settings.
A duplicate page name gets a unique name. Links back to the shared page
follow the new name. Other linked pages must already exist by name.

Each page must fit in one QR code (2,953 bytes, up to 64 controls).
Pages with a background image, a custom page rectangle or a viewport
override cannot be shared as a page. Share a selection instead.

## Sharing procedural controls

With HAVE_RQR enabled, select one or more controls and open **QR Code...**
in the canvas menu. Choose **Share Selection via QR** to display the code
or **Copy QR Image** from that screen to put it on the clipboard.

On the receiving device, choose **Import from QR**. Paste or drop the QR
image, or choose **Scan Camera** for a ten-second scan with camera access
enabled. Review up to five bindings per page. **Next page** cycles through
larger selections. **Insert Controls** adds every page as one group.
**Close** cancels the import without making changes. The controls keep
their relative positions and a single Undo removes the entire import.

When pasting or importing controls near an edge, the editor shifts the
selection just enough to keep the artwork on the page. If the selection
is wider or taller than the page, the editor keeps the control centres on
the page along that axis and preserves the original size and spacing.

The review lists each LED by number. If a button also displays an LED,
both appear together, for example `pause_toggle + LED 1`. Imports retain
the original LED numbers, even when the page already uses those numbers.
Use Overlay Parameters to reassign an indicator after insertion.

Page switches show their destination, for example `overlay_next -> landscape-analog`.
The receiving overlay must already contain the named page. If a page is
missing, the editor names it and leaves the import screen open for another
scan. The QR code carries the button and its destination name only.

A selection must fit in one QR code (up to 2,953 bytes and 32 controls).
Include at least one visible procedural shape. Raster images and external
files cannot be transferred this way.
