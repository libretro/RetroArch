#ifndef INPUT_OVERLAY_BUTTON_MARKS_H
#define INPUT_OVERLAY_BUTTON_MARKS_H

#include <libretro.h>
#include "overlay_button_style.h"

/* In style picker order. Auto resolves to a concrete column before lookup. */
static const struct
{
   unsigned id;
   const char *binding;
   const char *ref[OVERLAY_BUTTONS_AUTO];
} overlay_button_marks[] = {
   { RETRO_DEVICE_ID_JOYPAD_Y, "y",
      {"@shape/button_y", "@shape/button_x", "@shape/button_square", "@shape/button_y"} },
   { RETRO_DEVICE_ID_JOYPAD_X, "x",
      {"@shape/button_x", "@shape/button_y", "@shape/button_triangle", "@shape/button_x"} },
   { RETRO_DEVICE_ID_JOYPAD_B, "b",
      {"@shape/button_b", "@shape/button_a", "@shape/button_cross", "@shape/button_b"} },
   { RETRO_DEVICE_ID_JOYPAD_A, "a",
      {"@shape/button_a", "@shape/button_b", "@shape/button_circle", "@shape/button_a"} },
   { RETRO_DEVICE_ID_JOYPAD_L, "l",
      {"@shape/button_l", "@shape/label_PAD_LB", "@shape/button_l1", "@shape/button_l"} },
   { RETRO_DEVICE_ID_JOYPAD_R, "r",
      {"@shape/button_r", "@shape/label_PAD_RB", "@shape/button_r1", "@shape/button_r"} },
   { RETRO_DEVICE_ID_JOYPAD_L2, "l2",
      {"@shape/button_l2", "@shape/label_LT", "@shape/button_l2", "@shape/label_ZL"} },
   { RETRO_DEVICE_ID_JOYPAD_R2, "r2",
      {"@shape/button_r2", "@shape/label_RT", "@shape/button_r2", "@shape/label_ZR"} },
   { RETRO_DEVICE_ID_JOYPAD_SELECT, "select",
      {"@shape/button_select", "@shape/label_VIEW", "@shape/button_select", "@shape/label_SUB"} },
   { RETRO_DEVICE_ID_JOYPAD_START, "start",
      {"@shape/button_start", "@shape/label_MENU", "@shape/button_start", "@shape/label_ADD"} },
};

#endif
