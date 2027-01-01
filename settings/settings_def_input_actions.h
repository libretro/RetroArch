/* Single-source definitions: input action group.
 * Grammar identical to settings_def_video_sync.h plus S_FLOAT and
 * the _NS no-sublabel variants; the descriptor argument span
 * matches SDESC_<kind>_ROW; row order is menu display order;
 * h2json.py parses these rows for the Crowdin source upload. */

S_ACTION(INPUT_HOTKEY_BINDS,
      "input_hotkey_binds",
      "Hotkeys",
      "Change settings and assignments for hotkeys, such as toggling the menu during gameplay.")
S_ACTION(INPUT_RETROPAD_BINDS,
      "input_retropad_binds",
      "RetroPad Binds",
      "Change how the virtual RetroPad is mapped to a physical input device. If an input device is recognized and autoconfigured correctly, users probably do not need to use this menu.\nNote: for core-specific input changes, use the Quick Menu's 'Controls' submenu instead.")
S_ACTION(INPUT_PORT_CONTROLLERS,
      "input_port_controllers",
      "Controllers",
      "Add a controller to this player, or choose which player each of its controllers plays as.")
S_ACTION(INPUT_PORT_ANALOG,
      "input_port_analog",
      "Analog Settings",
      "Adjust sticks, triggers and analog-to-digital input.")
S_ACTION(INPUT_PORT_OPTIONS,
      "input_port_options",
      "Controller Settings",
      "Configure device reservation, stick aiming and touchpad behavior.")
S_ACTION(INPUT_PORT_PERIPHERALS,
      "input_port_peripherals",
      "Keyboard and Mouse",
      "Choose the keyboard and mouse for this port.")
S_ACTION(INPUT_CONTROLLERS,
      "input_controllers",
      "Controllers",
      "Choose which player each connected controller plays as.")
S_ACTION(INPUT_HEADSET_CONTROLS,
      "input_headset_controls",
      "Headset Controls",
      "Layout, laser pointer and touch settings for the headset's controllers.")
S_ACTION(INPUT_TURBO_FIRE_SETTINGS,
      "input_turbo_fire_settings",
      "Turbo Fire",
      "Change turbo fire settings.")
S_ACTION(INPUT_PORT_SETUP_SETTINGS,
      "input_port_setup_settings",
      "Port Setup and Binding",
      "Set the number of ports, automatic assignment, disconnect behavior and binding times.")
S_ACTION(INPUT_MAPPING_SETTINGS,
      "input_mapping_settings",
      "D-Pad and Remapping",
      "Configure D-pad rotation, opposite directions (SOCD), remaps and button labels.")
S_ACTION(INPUT_PERIPHERAL_SETTINGS,
      "input_peripheral_settings",
      "Keyboard, Mouse and Touch",
      "Configure keyboard, mouse, touchscreen and stylus input.")
S_ACTION(INPUT_BEHAVIOR_SETTINGS,
      "input_behavior_settings",
      "Input Behavior and Drivers",
      "Choose input drivers, polling, background input and confirmation prompts.")
