#ifndef INPUT_AUTOCONFIG_LAYOUT_H
#define INPUT_AUTOCONFIG_LAYOUT_H

/* Button and axis order established by the driver or HID report decoder.
 * These values are internal to a connection, never saved to a profile. */
enum input_autoconfig_layout
{
   INPUT_LAYOUT_NONE = 0,
   INPUT_LAYOUT_LINUXRAW_XPAD,
   INPUT_LAYOUT_UDEV_XPAD,
   INPUT_LAYOUT_DINPUT_XPAD,
   INPUT_LAYOUT_HID_8BITDO,
   INPUT_LAYOUT_HID_RETROPAD,
   INPUT_LAYOUT_HID_PS3,
   INPUT_LAYOUT_HID_PS4,
   INPUT_LAYOUT_HID_PS5,
   INPUT_LAYOUT_HID_HORI_MINI,
   INPUT_LAYOUT_HID_SWITCH
};

#endif
