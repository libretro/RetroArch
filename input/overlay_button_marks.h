#ifndef INPUT_OVERLAY_BUTTON_MARKS_H
#define INPUT_OVERLAY_BUTTON_MARKS_H

#include <libretro.h>
#include <string.h>
#include <retro_miscellaneous.h>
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

/* Return the unchanged paint suffix, or NULL for custom artwork. */
static const char *overlay_button_paint(const char *ref)
{
   static const char *const standard[] = {
      "button_a", "button_b", "button_x", "button_y", "button_circle",
      "button_cross", "button_triangle", "button_square", "button_l",
      "button_r", "button_l1", "button_r1", "button_l2", "button_r2",
      "button_select", "button_start", "round_L1", "round_R1", "round_L2",
      "round_R2", "label_START", "label_SELECT", "label_L2", "label_R2"
   };
   unsigned i;
   size_t n;
   if (!ref || strncmp(ref, "@shape/", 7))
      return NULL;
   ref += 7;
   n = strcspn(ref, "/");
   for (i = 0; i < ARRAY_SIZE(standard); i++)
      if (strlen(standard[i]) == n && !strncmp(standard[i], ref, n))
         break;
   if (i == ARRAY_SIZE(standard))
      return NULL;
   return ref + n;
}

#endif
