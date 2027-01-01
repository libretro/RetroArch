/* The Linux xpad layout. Verify the codes in driver index order, not
 * just the button count: other pads swap X/Y, insert C/Z or use Z/RZ
 * for the right stick. Linux joystick presents the hat as two axes. */
#ifndef RARCH_LINUX_GAMEPAD_H
#define RARCH_LINUX_GAMEPAD_H

#include <linux/input.h>

static const unsigned short linux_xpad_buttons[] = {
   BTN_A, BTN_B, BTN_X, BTN_Y, BTN_TL, BTN_TR, BTN_SELECT, BTN_START,
   BTN_MODE, BTN_THUMBL, BTN_THUMBR
};
static const unsigned char linux_xpad_axes[] = {
   ABS_X, ABS_Y, ABS_Z, ABS_RX, ABS_RY, ABS_RZ, ABS_HAT0X, ABS_HAT0Y
};

#endif
