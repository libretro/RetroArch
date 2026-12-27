# Procedural input overlays

Open **Settings → User Interface → On-Screen Overlay → Edit Overlay** to open the visual layout directly. Press **Back** to return to **On-Screen Overlay**. Choose **Overlay Parameters** just below **Edit Overlay** for detailed settings. If you open **Edit Control Layout** from the parameter list, Back returns to that list. Neo-Retropad is built into the frontend and includes its digital, analog, portrait, landscape and hidden pages. A saved preset is an ordinary overlay configuration file. Use **Restore Built-in Default** to select the shipped preset again. Saved copies remain available in the overlay preset browser.

In the layout canvas, select a control and drag it to move it. Drag the corner grip to resize its artwork around the center. This keeps the thumb of an analog stick centered on its travel area. Open the **…** menu by tapping the toolbar, pressing RetroPad **X** (Search), right-clicking or holding a finger still for half a second. On a control, choose **Copy** or **Remove Button** for the selection. Hold or right-click empty space and choose **Paste** or **Add Button** to place a control there. The toolbar and gamepad use the center of the layout for placement. Right-click opens the menu beside the pointer. Touch and gamepad open it at the bottom in portrait or under **…** in landscape. Tap a row or use Up/Down and OK. Tap outside or press Back to dismiss it.

Choose **… → Save Overlay Copy** to keep your changes in a new .cfg file without leaving the canvas. RetroArch switches to the copy after saving. The original stays unchanged.

After you make an edit, the menu offers **Undo Edit** and **Discard All Edits**. To start over without leaving the canvas, open **… → Discard All Edits** and confirm **Discard All Edits**. This restores all pages to their last saved or loaded state and clears Undo and Redo. Choose **Cancel** to keep your changes.

**Add Button** opens **Shape** immediately. For an existing procedural button,
right-click it, hold it for half a second, or select it and press RetroPad
**X** (Search). Choose **Shape** just below **Copy**. Tap the shape name
or press OK to open the gallery. Tap a tile or use the D-pad and OK.
Back cancels without editing. Left and Right on the shape row still cycle
through shapes. Adjust width and height independently with Left and Right
or tap either half of the corresponding row. To change the outline on a
generic shape, use **Edit Button → Appearance → Stroke Width**. The panel opens opposite the button. Changes affect
the artwork and preserve the binding and touch area. The cyan outline
shows the artwork and the yellow outline shows the touch bounds.
For active buttons, adjust **Touch Area Width** and **Touch Area Height**
independently or choose **Match Touch Area to Button** to center the touch
area and match both dimensions in one undoable step. This keeps the
existing radial or rectangular input shape. Press Back to close.

To move several controls together, drag a rectangle from empty canvas space with a finger or the left mouse button. Release, then drag any highlighted control to move the selection, or press **Delete** to remove all highlighted entries. To duplicate the highlighted controls, press **Ctrl+C**, move the pointer to the destination and press **Ctrl+V**. The copies keep their spacing and are selected together. Use the gamepad D-pad or keyboard arrows to nudge the highlighted controls together. One **Undo Edit** reverses the entire move, deletion or paste. Open **…** again and choose **Redo Edit** in the same spot to reapply it before making another edit. In the parameter list, press Left or Right to adjust a value. With a mouse or touch, use the left half of the screen on that row to step backward and the right half to step forward. Use the property list to select a page or control, adjust position and size, change a binding, or add and remove buttons. To edit touch areas, display routing or animation, edit the saved .cfg or enable **Settings → User Interface → Show Advanced Settings**. For ordinary buttons, **… → Test Press** (Start) shows the binding and previews any press animation without sending game input. Toggle it again to preview release. Use **Save Copy** to keep a separately named preset.

## File format

Set `overlay_format_version = 2` at the top of the file. The existing overlay page, descriptor, action, hitbox, page-switching and image fields are available. An image field can also refer to built-in vector artwork. A preset can mix both sources. A decorative element uses the existing `nul` binding. The ordinary v1 loader remains available for existing presets.

This complete example makes one A button that shrinks when held and returns to its resting size on release.

```ini
overlay_format_version = 2
overlays = 1
overlay0_name = "Landscape"
overlay0_full_screen = true
overlay0_normalized = true
overlay0_descs = 1
overlay0_desc0 = "a,0.82,0.65,radial,0.05,0.089"
overlay0_desc0_overlay = "@shape/button_a"
overlay0_desc0_anim_trigger = "press"
overlay0_desc0_anim_ms = 150
overlay0_desc0_anim_scale = 0.88
overlay0_desc0_anim_opacity = 0.80
```

With normalized coordinates, the descriptor fields are action, center X, center Y, hitbox shape, horizontal half-extent and vertical half-extent. The origin is at the top left. The two half-extents in the example give a nearly circular button on a 16:9 screen.

### Appearance

Open **Edit Button > Snapping** to enable **Snap to Controls** or **Snap to Grid**. Drag a single button near a matching center or edge to see an alignment guide. Between two buttons in the same row or column, Snap to Controls also finds the point with equal gaps on each side.

Open **Edit Button > Styles > Save Style** to store the current appearance in one of three slots. Each slot uses a small `RetroArch-Style-N.rastyle` file in the overlay directory, or beside the configuration file if the directory is unset. Choose **Apply Style** in the same menu on any overlay. Only populated slots appear. Highlight a slot to preview it on every selected button, then confirm or cancel. Use **Arrange Selection > Styles** to apply a slot to several buttons.

For temporary reuse choose **Copy Style** and then **Paste Style** in the Styles menu. This copies fill and stroke colors (including alpha), gradient, supported stroke widths and corner radius between rounded rectangles. The targets keep their shapes, positions, bindings and animations. The style stays available across pages until replaced or RetroArch exits. Copy Style leaves the regular button clipboard alone. With the canvas focused, use **Ctrl+Shift+C** on one button and **Ctrl+Shift+V** on the destination selection. On macOS use Command instead of Ctrl.

Select several buttons and open **Arrange Selection → Appearance** to change shape, fill color, stroke color, opacity, stroke width, corner radius, gradient, intensity, color effect or effect speed together. Corner radius requires rounded rectangles throughout the selection. Opacity sets both fill and stroke alpha while preserving each button’s RGB colors. Fill and stroke support swatches and custom colors. Open **Shape** to pick a tile or use Left and Right to cycle. Changing shape preserves each button’s dimensions, colors and binding. A double dash means the values differ. Each adjustment steps from the active button and applies that value to the selection. Undo restores the previous values together. Only options supported by every selected control are shown.

Choose **Edit Button → Appearance** and open **Fill Color** or **Stroke Color** with OK or a tap. Select a swatch or use Back to cancel. The checkerboard means transparent. Choose **Custom...** to edit red, green, blue and alpha. Tap **RGB / HSV** or move up from the first slider and press OK to switch between RGB and hue, saturation and value. Hue wraps at 360 degrees. Saturation and value use percentages. Alpha stays on the 0–255 scale in both modes. Drag the sliders or use Up and Down to select a channel and Left and Right to adjust it. The preview shows the color on dark and light backgrounds. Choose **Apply** to commit one edit or **Cancel** to return to the swatches. Left and Right on the color row still cycle through presets.

Browse Shape, Button Style, Fill, Stroke or Gradient to preview changes on every selected button. Confirm to apply to the selection or cancel to keep the previous appearance.

**Button Style** changes the surface while keeping the shape, legend, binding and hitbox. Open the Shape panel or Appearance and choose Button Style. Pick a thumbnail, or use Left and Right on the row to cycle. Use Fill for the face and Stroke for its border. Saved styles include the finish. Glass and Illuminated simulate reflections and light within the original silhouette. With Press Depth enabled, Arcade Convex and Arcade Concave keep the housing stationary on circular buttons and button legends. The inner cap shrinks and slides slightly down as you press. The travel preview and video drivers with overlay tint support also darken the cap in proportion to travel. The rim and touch area stay fixed.

Under **Appearance**, adjust **Gloss** and **Illumination** in 10% steps. Gloss at 50% keeps the original highlights. Lower values soften reflections on shaded buttons, while higher values add a glint and a rim highlight. Illumination starts at 0% and brightens the face and inner rim without changing opacity. Both settings travel with saved styles.

Flat needs no suffix. Insert `/sN` after the width or corner radius and before any gradient. Values 1 through 8 select Arcade Convex, Arcade Concave, Gamepad, Rubber, Mechanical, Metallic, Glass and Illuminated. For example, `@shape/circle/075bd4ff/073e98ff/4/s1` draws a glossy blue arcade button. Append both percentages to the style code to override the defaults. For example, `/s1.70.30` selects Arcade Convex with 70% gloss and 30% illumination. Use `/s0.50.30` to light a flat button.

**Gradient** blends Fill toward Stroke without changing transparency. Choose Edge, Radial or one of six linear directions and adjust **Intensity** in ten percentage point steps. The original `/gradient` suffix still means full-strength Edge. For other settings append `/gradient/mode/percent` after the width or corner radius. Modes 0 through 8 are Off, Edge, Radial, Down, Up, Right, Left, Down Right and Down Left. For example, `@shape/circle/161c32ff/ff7182ff/3/gradient/3/70` blends downward at 70%.

**Color Effect** is available when press depth and other animations are inactive. **Pulse** fades the whole button to 45% of its opacity and back. **Rainbow** cycles a tint over the existing colors every six seconds. Use a white or light gray stroke for vivid colors. Gameplay tinting is supported on OpenGL 2/3, Vulkan, Direct3D 10/11/12 and Metal. Other drivers retain the original colors.

Generic shapes include `capsule`, `circle`, `ring`, `square`, `rounded-rect`, `paddle-left`, `paddle-right`, `diamond`, `hexagon`, `octagon`, `thumb`, `knob`, `fader-h` and `fader-v`. The built-in preset also uses named artwork such as `button_a` and `dpad_up`.

A styled reference takes the form `@shape/kind/fill/stroke/width`. Fill and stroke each use eight hexadecimal digits in red, green, blue, alpha order. For generic shapes the width is an integer percentage of the shorter side. Named artwork retains its authored outlines and symbols. For example, `@shape/rounded-rect/282828ff/c0c0c0ff/4` draws a dark rounded rectangle with a silver border. For rounded rectangles, append an optional corner radius from 0 (square corners) to 100 (fully rounded), e.g. @shape/rounded-rect/282828ff/c0c0c0ff/4/60. Omitting it preserves the original 27% rounding. The canvas exposes Corner Radius in Shape and Appearance.

| Descriptor suffix | Meaning |
| --- | --- |
| `_visual_scale_x`, `_visual_scale_y` | Positive multipliers for the artwork's width and height. Both default to 1. Input bounds and analog travel keep their authored size. |
| `_center_x`, `_center_y` | Optional normalized position overrides. The editor uses these when moving elements. |
| `_layout_scale_x`, `_layout_scale_y` | Scale a component of a grouped layout, including its input geometry. The editor uses these when resizing a D-pad as a unit. |
| `_group` | Elements with the same nonempty group on a page move together in the editor. Each retains its own binding and appearance. |

### Motion

| Descriptor suffix | Meaning |
| --- | --- |
| `_anim_trigger` | `press` animates toward the endpoint while held and reverses on release. `loop` repeatedly travels to the endpoint and back. `pulse` fades over 900 ms by default each way at fixed size. `rainbow` cycles the RGB tint independently of opacity. Omission or `off` leaves the element static. |
| `_effect_speed` | Pulse and Rainbow speed in percent (25 to 200). At 100% a full Pulse cycle takes 1.8 seconds and Rainbow takes 6 seconds. Missing or invalid values default to 100%. |
| `_anim_ms` | Duration of one leg in milliseconds, from 1 to 60000. The runtime default is 120 ms. |
| `_anim_scale` | Target visual scale relative to the resting size, greater than 0 and at most 16. The default is 1. |
| `_anim_opacity` | Target opacity multiplier from 0 to 1. The default is 1. |

Motion belongs to each descriptor. Two buttons can share a texture and animate independently. The frontend updates draw geometry and opacity using elapsed time. The texture and input hitbox stay in place in memory. The overlay animation preference also controls procedural motion.

### Button feel

Select a control on the canvas and open **Edit Button → Button Feel**.
Use **Press Depth** alone for an immediate digital press with a simulated
depression. A depth of 10 shrinks the cap (or the entire artwork for single-layer controls) to 90% of its resting size
over 40 ms. The hitbox stays the same. A nonzero depth takes precedence
over the animation settings above. Turning depth off restores them.

To activate a digital button at half travel, use **Slide Up to Press**.
The bottom of the hitbox is 0% and the top is 100%. Touching above the
activation point presses immediately. Sliding below 40% releases a button
set to 50%. Lifting always releases it. Travel follows the adjusted touch area and measures finger position. With keypress vibration enabled on supported devices, crossing the threshold gives tactile feedback even if another finger lifts in the same poll. Releasing the button is silent.

~~~ini
overlay0_desc0_press_depth = 10
overlay0_desc0_travel_threshold = 50
~~~

On an `analog_l2` or `analog_r2` pedal the same threshold sets **Haptic Tick**.
The core still receives the full analog range. A tick requires keypress
vibration to be enabled and supported by the device. Move back at least
ten percentage points below the threshold or lift before triggering again.

For a two-stage trigger, set **Haptic Tick** to 50% and **Digital Press**
to 90%. The halfway tick gives tactile feedback. At 90% the pedal also
presses the matching digital L2 or R2 button, releasing it below 80%.
Analog pressure stays continuous. The optional `_digital_threshold`
accepts 20–100 percent and defaults to off. The blue marker in the
preview shows the digital threshold.

Drag across **Test Travel** to preview a partial press. The marker shows
the threshold. Release to reset. With a gamepad, use Left and Right for
five-percent steps and Confirm to switch between full and released.
Movable pedals follow their configured axis during the preview.
Testing leaves the preset and game inputs unchanged.

### Testing a control on the canvas

Select one control and press RetroPad **Start**, or open **...** and choose
the test for that control. Right-click or hold a finger on the control for
half a second to open the same menu.

- **Test Press** shows the assigned input and any press animation. Repeat
  the action to release it.
- **Test Stick** lets you drag the thumb or use the D-pad.
- **Test Toggle** starts in the on position. Tap the test row or press OK
  to flip the switch.
- **Test Travel** lets you scrub the row or use Left and Right for pedals
  and faders.

Press Start again to end a shortcut test. These previews leave the preset
unchanged and send no input to the game. To check a core's response,
save the preset and resume the game.

### D-pads

Choose **Add Control** then **D-Pad**. The Shape gallery opens with a
classic cross selected. Choose a split cross, raised disc, fighting pad,
rounded square, segmented disc, soft cross or glossy cross. All eight use
a single `dpad_area` with the same directional input and diagonals.
For a preset with four separate direction graphics, add the new control
in an empty area first to avoid overlapping bindings.

### Twin Sticks

**Add Control** then **Twin Sticks** inserts both analog grips and their
sockets together. Each grip moves independently. The red triggers above
the sticks send L2/R2 and the inner buttons send L/R. The center button
sends A. Start a drag on the red inset of a grip to hold L2 (left
analog output) or R2 (right analog output) while steering. Release to
stop firing. Start at the center to steer alone. **Test Stick** displays
TRG during an inset drag. These five separate button targets stay put during movement so another finger
can press them. Remap them for your core. Undo immediately after insertion
removes the whole set.

### Analog sticks

Choose **Add Control** then **Arcade Stick** for a red ball on a fixed
socket. On drivers with overlay rotation, the shaft pivots between
the socket and the ball or twin-stick grip. Drag the ball to send left stick X/Y input. Select the ball and
use **Appearance** to change Fill, Gloss or Illumination independently
of the socket. Illumination starts at zero.

Choose **Add Control** then **Twin Sticks** for two independent grips.
Start a drag on the red inset to hold L2 or R2 while steering. Lift to
release. A white dot on the inset lights while the button is held.
Starting elsewhere on the grip gives movement only, even if
you slide over the inset. Select each grip and open **Edit Button** then
**Analog Settings** to change **Grip Button** (`_grip_button`). Choose the
trigger (0, default), shoulder (1, L or R), or Off (2). The binding follows
the selected analog output. **Test Stick** shows the held button beside
the axis values. On a touchscreen, open **Test Stick** on either grip and
drag both at once. The editor pairs the nearest other grip and shows the
two plots in left-to-right order. Lift either finger to release just that
grip. The separate buttons above the grips keep their bindings.

Select a movable thumb and open **Shape** to switch between concentric
rings, a dome, a cup, a dotted grip, a grooved rim, a notched cup or a
ball. The binding and travel settings stay with the control.


Choose **Add Control** and select **Left Analog Stick** or **Right Analog Stick**.
Each stick groups a stationary ring with a movable thumb. Touch anywhere
inside the ring and drag in any direction. The thumb returns to center on
release. Both axes use the existing overlay analog recenter setting.

Select the thumb and open **Edit Button** then **Analog Settings** to switch
between left and right stick output without rebuilding the control.
The same panel offers nine per-stick settings in v2 presets.

- **Deadzone** (`_stick_deadzone`, 0 to 50%, default 0) ignores small movements
  around the center and rescales the remaining range.
- **Sensitivity** (`_stick_sensitivity`, 25 to 200%, default 100) changes how
  far you have to drag for full output.
- **Thumb Travel** (`_stick_travel`, 25 to 100%, default 100) adjusts how far
  the artwork moves without changing game input.
- **Floating Stick** (`_stick_floating`, default false) centers the stick at
  touchdown inside its pickup area. The grouped ring immediately before the
  thumb follows it until release. When off, gameplay uses the global
  recenter setting.

- **Stick Gate** (`_stick_gate`) limits both movement and analog output.
  Square (0, default) saturates each axis independently. Circle (1)
  preserves heading within a unit radius. Octagon (2) clips the corners.
  4-Way (3) selects the dominant axis, with horizontal winning ties.
  8-Way (4) snaps to the nearest cardinal or diagonal direction.
  Both directional gates still respond to partial deflection.
- **Spring Stiffness** (`_stick_spring`, 0 to 100%) controls how quickly the
  cap returns on release. Zero (default) returns instantly. Higher values
  make the spring faster. Game input always returns to neutral immediately.
- **Spring Damping** (`_stick_damping`, default 65%) controls bounce.
  Lower values allow more overshoot. At 100% the cap settles without
  crossing the center. A new touch interrupts the return immediately.
- **Reactive Light** (`_stick_reactive`, off by default) dims the cap or
  ball to half brightness at rest and restores its full color at the gate.
  This requires overlay tint support.
- **Gate Haptics** (`_stick_haptics`, off by default) pulses as you drag
  to the rim of a square, circle or octagon. With 4-Way or 8-Way, it pulses
  when you engage or change direction. Holding still and releasing are silent.
  This requires a vibration-capable input driver and keypress vibration enabled.

Choose **Test Stick** and drag the thumb to see X and Y percentages.
The white cross shows your input and the teal square shows the output.
The dotted amber circle marks the deadzone. The D-pad lets you step
through positions. Press Info to release a stepped position and preview
the return. OK or Back ends the test.
Touch uses the same recenter zone and elliptical pickup area as gameplay.

You can also move the physical controller assigned to Port 1. Each preview
uses its assigned left or right stick, including both at once for Twin Sticks.
The physical stick must be enabled for menu navigation. Its readings include
the controller deadzone and sensitivity before the preview applies the
overlay settings. Press the matching shoulder or trigger to test a grip
button. A touch drag takes priority on that grip until you lift your finger.

### Switches and selectors

In **Add Control**, choose **Toggle Switch** for a sliding indicator or
**Latching Button** for a push button. Tap once to hold RetroPad A and
again to release it. Change the binding to another digital RetroPad button
in the editor. The preset field is `_toggle = switch` or `_toggle = button`.
Hotkeys cannot latch.

Choose **Edit Button > Test Toggle** to preview a switch or latching button.
Tap the row or press OK to toggle. Left selects off and Right selects on.
Closing the menu clears the preview without changing the preset.

**Rotary Selector** drives left stick X. Drag horizontally to choose one of
five positions. Lift your finger to keep the value, then drag again from
the same stop. Adjust **Snap Steps** and **Hold Position** under **Analog
Settings**. Leaving the overlay page clears switches and held analog values.

### Knobs and faders

Try the built-in **Control Panel** preset in portrait or landscape. The
two knobs drive left and right stick X. The cyan L2 fader springs back
when released. The amber R2 fader holds its last value. Drag it to the
bottom to release R2. The eight buttons operate L, Y, X, R, L3, B, A and R3.

Open the canvas menu and choose **Add Control**. **Rotary Knob** turns
up to 135 degrees in either direction with a horizontal drag (left stick X).
**Horizontal Fader** controls L2, increasing to the right. **Vertical Fader**
controls R2, increasing upwards. The rail and cap move together in the editor
and undo together. **Add LED** is also in this menu.

Select the knob or the fader cap and open **Edit Button → Analog Settings**.
Use Left/Right or tap either side of a row. **Output** switches between
left and right stick X on a knob, or L2 and R2 on a fader. **Rotation Limit**
adjusts the knob's angle on each side in five-degree steps from 5 to 360.
It changes the visual sweep without changing stick sensitivity.

**Snap Steps** divides the full travel into 2 to 24 equal intervals in
increments of two. Four steps give five positions including both endpoints
and the midpoint. With keypress vibration enabled on a supported device,
moving to a different stop produces a tactile click. Several crossings
in one input poll share one click. Off keeps movement continuous. New knobs include a
stationary scale that follows the rotation limit and step count. With
snapping off, the scale shows twelve intervals. A sweep beyond one full
turn can put several stops at the same angle.

On a grouped fader, **Track Width** adjusts the rail from 25% to 400%
without changing the cap or input range. **Track Light** brightens the
rail as the trigger value increases on drivers with overlay tint support.
Use **Button Feel → Test Travel** to preview it. In a manifest, set
`_track_light = true` on a fader that immediately follows a decorative
`nul` rail in the same group. Select the rail itself to edit
its colors. In a manifest, `_detents = 4` enables four intervals and
`@shape/dial-135-4` draws a matching scale on a separate stationary layer.

**Hold Position** defaults to off. Turn it on to keep the fader's last value
when you lift your finger. Drag back to the minimum to release the trigger.
The held value also drives Digital Press if enabled. **Button Feel → Test
Travel** previews this behavior without sending game input. Saving stores
the option (`_hold_position = true`), not the live trigger value.

The last row of **Shape** offers the same knob and fader caps as artwork.
The stripe crosses the direction of travel. Shape changes preserve the binding.
Apply the knob to the Arcade Racing wheel to keep its steering behavior.
Drivers without rotation support show a short sideways movement.

In this landscape example drag horizontally to turn the knob (left stick X).
The two spring-return faders control L2 and R2. Each rail is decorative.
Scaling the cap keeps the touch area as long as the rail. Set `_fader` to
true for full visual travel on a movable trigger. Ordinary pedals retain
quarter travel.

```ini
overlay_format_version = 2
overlays = 1
overlay0_name = "Landscape"
overlay0_full_screen = true
overlay0_normalized = true
overlay0_descs = 5
overlay0_desc0 = "nul,0.50,0.75,rect,0.14,0.008"
overlay0_desc0_overlay = "@shape/rounded-rect"
overlay0_desc1 = "nul,0.85,0.62,rect,0.005,0.24"
overlay0_desc1_overlay = "@shape/rounded-rect"
overlay0_desc2 = "analog_left,0.16,0.70,radial,0.10,0.178"
overlay0_desc2_overlay = "@shape/knob/23252aff/ffffffff/3/s6"
overlay0_desc2_axis = "horizontal"
overlay0_desc2_rotation_range = 135
overlay0_desc2_movable = true
overlay0_desc3 = "analog_l2,0.50,0.75,rect,0.14,0.085"
overlay0_desc3_overlay = "@shape/fader-h/23252aff/ffffffff/3/s5"
overlay0_desc3_axis = "horizontal"
overlay0_desc3_visual_scale_x = 0.18
overlay0_desc3_movable = true
overlay0_desc3_fader = true
overlay0_desc4 = "analog_r2,0.85,0.62,rect,0.05,0.24"
overlay0_desc4_overlay = "@shape/fader-v/23252aff/ffffffff/3/s5"
overlay0_desc4_axis = "vertical_invert"
overlay0_desc4_visual_scale_y = 0.18
overlay0_desc4_movable = true
overlay0_desc4_fader = true
```

Depth accepts 0–30 percent. Slide Up to Press and Haptic Tick accept
20–90 percent. Omit a setting or set it to zero to disable that effect.
Turning off overlay animations leaves input thresholds active.

### Leverless Arcade Controls

Use separate Left, Down and Right buttons with a larger Up button below
for thumb jumps. Hold two directions together for diagonals. The action
rows are Y, X, R1, L1 above B, A, R2, L2. Each button can be moved,
resized and rebound independently. The red direction buttons and black
action buttons form one bank. Select, Menu and Start sit above it.

**Leverless Extended** adds round L3 and R3 buttons on either side of Up.
**Leverless Pro** uses wider, curved paddles for those same two inputs.
**Leverless Compact** uses larger buttons for narrow screens. Its six
actions are Y, X, R above B, A, L. The original layout remains available
as **Leverless Arcade Controls**. **Leverless Split** separates the two banks on wide screens and keeps Up under the left hand. **Leverless Arcade - Color** uses white concave directions and blue, red and yellow convex action buttons with 8% press depth. All six include portrait and landscape pages.

### Arcade Racing

The four analog racing presets use horizontal left-stick steering, L2 for braking
and R2 for acceleration. **Arcade Racing - Manual** adds two gear buttons
above the pedals. They send RetroPad L for downshift and R for upshift.
**Arcade Racing - Rally** keeps both gear buttons and adds a handbrake
below the pedals on RetroPad X. Change these bindings to match the game. The original
**Arcade Racing** keeps the space above the pedals clear.

**Arcade Racing - Motorcycle** uses the Manual bindings. Drag horizontally
to steer. The handlebars turn up to 35 degrees each way and reach full
steering input with about 19% less thumb travel. Slide up on THROTTLE
to accelerate and on BRAKE to slow down.

**Arcade Racing - Digital** uses D-pad steering, B to brake, A for gas, L and R to shift down and up, X for the handbrake and Y for boost.

### Left-handed layouts

**Game Boy Advance - Left-Handed** and **SNES - Left-Handed** put the face buttons on the left and D-pad on the right. Button order within each cluster and the physical sides of L and R stay unchanged. Choose these variants manually.

### Displays

Set `overlay0_display = "secondary"` to request secondary-display presentation for page 0. The setting is per page. Output placement and direct touchscreen input depend on the platform and video driver. Use `primary` to keep that page on the primary display or `auto` to follow the frontend preference. Omitting the key also selects automatic routing.

## Remote RetroPad

With no content running, open **Main Menu → Start Remote RetroPad** on both devices.

1. On the receiver, choose **Connect a Remote Controller** and enable a player. This opens its UDP port immediately. Use a trusted network because anyone who can reach the port can send input. Disable the player here to close its port.
2. On the controller, choose **Find Nearby Receivers**. After a second, choose the player and address that match the receiving device. If a player is locked to another sender, it will not appear.
3. For QR setup, select the receiver address on the same network as the controller to show its QR code. On the controller, choose **Scan Receiver QR Code**, check the address and submit it. A QR code carries only an address and port.
4. For manual setup, choose **Enter Receiver Address**. Enter an IPv4 address such as `192.168.1.20` for the default port 55400 or include the port shown for that player, for example `192.168.1.20:55401`. If the camera is unavailable, the address prompt opens instead.
5. Use Menu Toggle or the quit hotkey to return. You can also hold one finger or the mouse button on empty overlay space for 1.5 seconds, then release. Dragging or adding a second finger cancels the gesture. Losing focus also ends the session. The last three destinations appear at the top for one-step reconnect. **Forget Recent Addresses** clears them.

**Receiver names.** Under **Connect a Remote Controller**, set **Receiver Name (Shared on LAN)** to a short label such as Living Room PC. Leave it empty to share no name. Use up to 27 ASCII letters, digits, spaces, dots, underscores or hyphens. Nearby receivers and recent connections show the label alongside the address. Names are provided by peers and do not authenticate them.

**Auto-connect.** After a connection, return to setup and select **Auto-connect to** for the most recent address. Opening Remote RetroPad now checks that exact address and player port for up to one second. A matching acknowledgement starts the controller. Navigating away or choosing another action cancels the check. Older receivers without status support still work through manual reconnect. Selecting another receiver manually keeps the saved target unchanged. Turn auto-connect off before selecting a new target. **Forget Recent Addresses** also clears saved labels and auto-connect. Use this on trusted networks with stable addresses.

**Quick controls.** With graphics widgets and overlays enabled, tap or click the three dots at the top of the controller. The line underneath is amber while unconfirmed, green when acknowledged and red after a timeout. The toolbar collapses after four seconds without interaction.

- Use **<** and **>** to cycle through built-in pads immediately. This saves a fixed selection. **Auto** resumes receiver matching.
- **Edit** disconnects and opens the active layout in the overlay editor. **Disconnect** returns to setup.
- On a gamepad, hold both stick buttons (L3 and R3) for 0.6 seconds. Their initial presses still reach the game. Use left and right on the D-pad and the usual menu confirm and cancel buttons. Gameplay input pauses during navigation and resumes after release.

**Connection feedback.** The controller starts sending immediately. A matching reply confirms that the receiver reports the chosen player port as enabled. This does not confirm delivery of individual button presses. The controller checks once per second. After 3.5 seconds without a reply, it reports the interruption and keeps sending. When replies resume it resends all controls, including releases.

**Network requirements.** Discovery uses one IPv4 broadcast per search. Discovery and status use UDP 55399 separately from the input ports. A network that blocks broadcasts may still allow direct entry. Older receivers or devices where the status port is unavailable can still receive input and remain unconfirmed. Keep the player ports separate from 55399 to use discovery.

**Controller Layout** defaults to **Auto**. The receiver suggests a built-in pad based on its core databases and content extension. Only the preset identifier travels back, with no game name or file path. The controller starts with Neo-Retropad and switches when buttons and axes are released. Older receivers and unknown systems use Neo-Retropad. Select a specific pad or the current gameplay layout to keep it fixed. Gameplay overlays can stay disabled.

**Vibrate on Key Press** appears on input drivers that support touch feedback. This is the same setting as in Settings > Input > Haptic Feedback/Vibration. Changing it also affects gameplay. Feedback happens locally without waiting for the receiver.

**Edit Overlay** opens the remote selection (Neo-Retropad in Auto). Saving a shared gameplay preset from here makes a copy. Keep a Menu Toggle button on touch-only layouts.

The frontend needs networking and Network Gamepad support. QR actions require QR support (`HAVE_RQR`), and listing local addresses requires interface information (`HAVE_IFINFO`). The standalone `retropad_libretro` core remains available for input diagnostics and `.ratst` files.
