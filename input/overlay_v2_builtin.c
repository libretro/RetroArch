/* Layout and bindings derived from libretro/common-overlays,
 * gamepads/neo-retropad/neo-retropad.cfg (d57cf07), CC BY 4.0.
 * https://github.com/libretro/common-overlays/tree/d57cf07/gamepads/neo-retropad
 * https://creativecommons.org/licenses/by/4.0/
 * Image filenames are replaced by editable procedural references. */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <compat/msvc.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include "../core_info.h"
#include "overlay_v2_builtin.h"

#include "overlay_v2_builtin.inc"

config_file_t *overlay_v2_builtin_config(void)
{
   size_t i, used = sizeof(builtin_header) - 1;
   size_t cap = OVERLAY_V2_BUILTIN_CAPACITY;
   char *buf = (char*)malloc(cap);
   if (!buf)
      return NULL;
   memcpy(buf, builtin_header, used);
   for (i = 0; i < sizeof(builtin_rows) / sizeof(builtin_rows[0]); i++)
   {
      unsigned page = builtin_rows[i].page;
      unsigned desc = builtin_rows[i].desc;
      const char *suffix = builtin_suffixes[builtin_rows[i].suffix];
      const char *value = builtin_values[builtin_rows[i].value];
      int len;
      if (desc == 255)
         len = snprintf(buf + used, cap - used, "overlay%u%s = %s\n",
               page, suffix, value);
      else
         len = snprintf(buf + used, cap - used, "overlay%u_desc%u%s = %s\n",
               page, desc, suffix, value);
      if (len < 0 || (size_t)len >= cap - used)
      {
         free(buf);
         return NULL;
      }
      used += (size_t)len;
   }
   return config_file_new_take_string(buf, used, NULL);
}

const struct overlay_builtin_pad *overlay_builtin_find(const char *path)
{
   unsigned i;
   for (i = 0; path && i < sizeof(overlay_builtin_pads) / sizeof(*overlay_builtin_pads); i++)
      if (!strcmp(path, overlay_builtin_pads[i].path))
         return &overlay_builtin_pads[i];
   return NULL;
}

/* Centres and half extents in thousandths of the short screen edge.
 * Anchor left and right clusters independently so rotation keeps buttons round. */
struct pad_control
{
   const char *bind, *shape;
   int x, y, w, h;
};

static const struct pad_control pad_dpad[] = {
   { "dpad_area", NULL, 209, 0, 174, 174 },
   { "left", "dpad_left", 113, 0, 78, 56 },
   { "right", "dpad_right", 305, 0, 78, 56 },
   { "up", "dpad_up", 209, -96, 56, 78 },
   { "down", "dpad_down", 209, 96, 56, 78 }
};

static const struct pad_control pad_center[] = {
   { "select", "button_select", -95, 0, 50, 36 },
   { "start", "button_start", 95, 0, 50, 36 },
   { "menu_toggle", "menu_hamburger", 0, 0, 39, 39 }
};

static const struct pad_control pad_start[] = {
   { "start", "button_start", 62, 0, 50, 36 },
   { "menu_toggle", "menu_hamburger", -62, 0, 39, 39 }
};

static const struct pad_control pad_options[] = {
   { "l", "button_1", -118, 0, 52, 52 },
   { "r", "button_2", 118, 0, 52, 52 },
   { "menu_toggle", "menu_hamburger", 0, 0, 39, 39 }
};

static const struct pad_control pad_two[] = {
   { "b", "button_b", 307, 41, 88, 88 },
   { "a", "button_a", 118, -41, 88, 88 }
};
static const struct pad_control pad_four[] = {
   { "y", "button_y", 357, 0, 72, 72 },
   { "x", "button_x", 232, -125, 72, 72 },
   { "b", "button_b", 232, 125, 72, 72 },
   { "a", "button_a", 107, 0, 72, 72 },
   { "l", "button_l1", -209, -280, 94, 58 },
   { "r", "button_r1", 232, -280, 94, 58 }
};
static const struct pad_control pad_six[] = {
   { "y", "button_y", 423, -60, 74, 74 },
   { "x", "button_x", 260, -99, 74, 74 },
   { "l", "button_l1", 97, -99, 74, 74 },
   { "b", "button_b", 423, 105, 74, 74 },
   { "a", "button_a", 260, 66, 74, 74 },
   { "r", "button_r1", 97, 66, 74, 74 }
};

/* RetroPad Y/B/A and L/X/R map to A/B/C and X/Y/Z respectively. */
static const struct pad_control pad_genesis[] = {
   { "y", "button_a", 424, 127, 76, 76 },
   { "b", "button_b", 261, 76, 76, 76 },
   { "a", "button_c", 98, 56, 76, 76 },
   { "l", "button_x", 424, -37, 57, 57 },
   { "x", "button_y", 261, -88, 57, 57 },
   { "r", "button_z", 98, -108, 57, 57 }
};

static const struct pad_control pad_snes[] = {
   { "y", "button_y/208b50ff/ffffffff/4", 366, 0, 76, 76 },
   { "x", "button_x/2964bbff/ffffffff/4", 235, -131, 76, 76 },
   { "b", "button_b/e8bd32ff/282828ff/4", 235, 131, 76, 76 },
   { "a", "button_a/c63240ff/ffffffff/4", 104, 0, 76, 76 },
   { "l", "button_l1", -209, -312, 120, 55 },
   { "r", "button_r1", 235, -312, 120, 55 }
};

static const struct pad_control pad_gameboy[] = {
   { "b", "button_b/911044ff/ffffffff/4", 327, 63, 94, 94 },
   { "a", "button_a/911044ff/ffffffff/4", 126, -63, 94, 94 }
};

static const struct pad_control pad_gba[] = {
   { "b", "button_b/514d76ff/ffffffff/4", 324, 48, 94, 94 },
   { "a", "button_a/514d76ff/ffffffff/4", 122, -48, 94, 94 },
   { "l", "button_l/bbbbd5ff/302c50ff/4", -185, -300, 137, 65 },
   { "r", "button_r/bbbbd5ff/302c50ff/4", 185, -300, 137, 65 }
};

static const struct pad_control pad_nes[] = {
   { "b", "button_b/c51c31ff/ffffffff/4", 336, 0, 98, 98 },
   { "a", "button_a/c51c31ff/ffffffff/4", 122, 0, 98, 98 }
};

static const struct pad_control pad_sms[] = {
   { "b", "button_1", 332, 0, 96, 96 },
   { "a", "button_2", 120, 0, 96, 96 }
};

static const struct pad_control pad_pce[] = {
   { "b", "button_ii/6a2347ff/ffffffff/4", 332, 0, 96, 96 },
   { "a", "button_i/6a2347ff/ffffffff/4", 120, 0, 96, 96 }
};

/* The left A and right B keys bind to RetroPad B and A respectively. */
static const struct pad_control pad_ngp[] = {
   { "b", "button_a/25364aff/f5ede1ff/4", 322, 46, 92, 92 },
   { "a", "button_b/25364aff/f5ede1ff/4", 120, -46, 92, 92 }
};

static const struct pad_control pad_lynx[] = {
   { "b", "button_b/25252aff/ffb444ff/4", 325, 39, 90, 90 },
   { "a", "button_a/25252aff/ffb444ff/4", 120, -39, 90, 90 }
};

static const struct pad_control pad_2600_center[] = {
   { "select", "label_SELECT", -170, 0, 100, 43 },
   { "start", "label_RESET", 170, 0, 100, 43 },
   { "menu_toggle", "menu_hamburger", 0, 0, 39, 39 },
   { "l3", "label_TV_UP", -250, -760, 103, 43 },
   { "r3", "label_TV_DOWN", -250, -664, 103, 43 },
   { "l", "label_LEFT_UP", -11, -760, 115, 43 },
   { "r", "label_LEFT_DOWN", -11, -664, 115, 43 },
   { "l2", "label_RIGHT_UP", 250, -760, 128, 43 },
   { "r2", "label_RIGHT_DOWN", 250, -664, 128, 43 }
};

static const struct pad_control pad_2600[] = {
   { "b", "label_FIRE/bf321cff/ffffffff/4", 174, -123, 142, 82 },
   { "y", "label_BOOST", 350, 50, 105, 54 },
   { "a", "label_TRIG", 118, 50, 92, 54 }
};

static const struct pad_control pad_7800_center[] = {
   { "select", "label_SELECT", -235, 0, 105, 48 },
   { "start", "label_PAUSE", 0, 0, 100, 48 },
   { "x", "label_RESET", 226, 0, 100, 48 },
   { "menu_toggle", "menu_hamburger", 0, -755, 49, 49 }
};

static const struct pad_control pad_7800[] = {
   { "b", "button_1/a62032ff/ffffffff/4", 338, 0, 97, 97 },
   { "a", "button_2/a62032ff/ffffffff/4", 120, 0, 97, 97 }
};

static const struct pad_control pad_menu[] = {
   { "menu_toggle", "menu_hamburger", 0, 0, 39, 39 }
};

static const struct pad_control pad_vectrex[] = {
   { "a", "button_i", 509, 119, 72, 72 },
   { "b", "button_ii", 388, 13, 72, 72 },
   { "x", "button_iii", 240, -38, 72, 72 },
   { "y", "button_iv", 88, -38, 72, 72 }
};

/* Secondary pads use the same left/right/up/down order as pad_dpad.
 * The area owns input, and the four visible keys reflect its bindings. */
static const struct pad_control pad_ws_x[] = {
   { "dpad_area", NULL, 209, 0, 174, 174 },
   { "left", "label_X4", 103, 0, 65, 50 },
   { "right", "label_X2", 315, 0, 65, 50 },
   { "up", "label_X1", 209, -106, 65, 50 },
   { "down", "label_X3", 209, 106, 65, 50 }
};

static const struct pad_control pad_ws[] = {
   { "dpad_area", NULL, -209, -387, 174, 174 },
   { "l", "label_Y4", -103, -387, 65, 50 },
   { "r", "label_Y2", -315, -387, 65, 50 },
   { "r2", "label_Y1", -209, -493, 65, 50 },
   { "l2", "label_Y3", -209, -281, 65, 50 },
   { "b", "button_b", 295, 64, 87, 87 },
   { "a", "button_a", 130, -64, 87, 87 }
};

static const struct pad_control pad_vb[] = {
   { "dpad_area", NULL, 209, -155, 174, 174 },
   { "r2", "dpad_left/281818ff/ff6464ff/4", 305, -155, 78, 56 },
   { "r3", "dpad_right/281818ff/ff6464ff/4", 113, -155, 78, 56 },
   { "l2", "dpad_up/281818ff/ff6464ff/4", 209, -251, 56, 78 },
   { "l3", "dpad_down/281818ff/ff6464ff/4", 209, -59, 56, 78 },
   { "b", "button_b/aa1724ff/ffffffff/4", 371, 110, 75, 75 },
   { "a", "button_a/aa1724ff/ffffffff/4", 199, 110, 75, 75 },
   { "l", "button_l", -209, -474, 122, 59 },
   { "r", "button_r", 209, -474, 122, 59 }
};

static const struct pad_control pad_mini_center[] = {
   { "start", "label_POWER", -169, 0, 100, 47 },
   { "l", "label_SHAKE", 169, 0, 100, 47 },
   { "menu_toggle", "menu_hamburger", 0, 0, 39, 39 }
};

static const struct pad_control pad_mini[] = {
   { "b", "button_b/14695cff/ffffffff/4", 312, 52, 89, 89 },
   { "a", "button_a/14695cff/ffffffff/4", 120, -40, 89, 89 },
   { "r", "button_c/14695cff/ffffffff/4", 120, -264, 75, 75 }
};

static const struct pad_control pad_neogeo[] = {
   { "b", "button_a/c62b35ff/ffffffff/4", 508, 116, 72, 72 },
   { "a", "button_b/eabc24ff/252525ff/4", 388, 13, 72, 72 },
   { "y", "button_c/238454ff/ffffffff/4", 240, -38, 72, 72 },
   { "x", "button_d/2766bdff/ffffffff/4", 88, -38, 72, 72 }
};

static const struct pad_control pad_pcfx[] = {
   { "y", "button_iii", 400, 137, 71, 71 },
   { "b", "button_ii", 254, 63, 71, 71 },
   { "a", "button_i", 100, 21, 71, 71 },
   { "x", "button_iv", 452, -16, 71, 71 },
   { "l", "button_v", 306, -90, 71, 71 },
   { "r", "button_vi", 152, -132, 71, 71 }
};

static const struct pad_control pad_3do[] = {
   { "y", "button_a/292929ff/ffd063ff/4", 443, 83, 83, 83 },
   { "b", "button_b/292929ff/ffd063ff/4", 283, -3, 83, 83 },
   { "a", "button_c/292929ff/ffd063ff/4", 108, -52, 83, 83 },
   { "l", "button_l", -209, -305, 127, 60 },
   { "r", "button_r", 209, -305, 127, 60 }
};

static const struct pad_control pad_gp32[] = {
   { "b", "button_b/e1e6ebff/273648ff/4", 305, 66, 94, 94 },
   { "a", "button_a/e1e6ebff/273648ff/4", 118, -64, 94, 94 },
   { "l", "button_l/33465aff/ffffffff/4", -209, -302, 130, 61 },
   { "r", "button_r/33465aff/ffffffff/4", 209, -302, 130, 61 }
};

/* Named_Overlays bindings from libretro/common-overlays. Keep the
 * Jaguar keypad visible alongside the three action buttons. */
static const struct pad_control pad_jaguar[] = {
   { "y", "button_c", 395, 96, 72, 72 },
   { "b", "button_b", 250, 33, 72, 72 },
   { "a", "button_a", 100, -12, 72, 72 },
   { "retrok_num1", "label_1", 380, -524, 62, 46 },
   { "retrok_num2", "label_2", 240, -524, 62, 46 },
   { "retrok_num3", "label_3", 100, -524, 62, 46 },
   { "retrok_num4", "label_4", 380, -418, 62, 46 },
   { "retrok_num5", "label_5", 240, -418, 62, 46 },
   { "retrok_num6", "label_6", 100, -418, 62, 46 },
   { "retrok_num7", "label_7", 380, -312, 62, 46 },
   { "retrok_num8", "label_8", 240, -312, 62, 46 },
   { "retrok_num9", "label_9", 100, -312, 62, 46 },
   { "retrok_minus", "label_SUB", 380, -206, 62, 46 },
   { "retrok_num0", "label_0", 240, -206, 62, 46 },
   { "retrok_equals", "label_EQ", 100, -206, 62, 46 }
};

static const struct pad_control pad_loopy[] = {
   { "b", "button_a", 502, 110, 72, 72 },
   { "a", "button_b", 378, 10, 72, 72 },
   { "y", "button_c", 232, -46, 72, 72 },
   { "x", "button_d", 80, -46, 72, 72 }
};

static const struct pad_control pad_hartung[] = {
   { "b", "button_a", 312, 52, 94, 94 },
   { "a", "button_b", 118, -24, 94, 94 }
};

static const struct pad_control pad_cave[] = {
   { "b", "button_z", 320, 52, 94, 94 },
   { "a", "button_x", 120, -24, 94, 94 },
   { "x", "label_W", -150, -438, 85, 60 },
   { "y", "label_Y", -150, -296, 85, 60 },
   { "l", "label_A", 150, -438, 85, 60 },
   { "r", "label_S", 150, -296, 85, 60 }
};

/* Keep the keyboard and fast-forward keys clear of both stick clicks. */
static const struct pad_control pad_computer[] = {
   { "select", "button_select", -110, 0, 50, 36 },
   { "start", "button_start", 110, 0, 50, 36 },
   { "menu_toggle", "menu_hamburger", 0, 0, 39, 39 },
   { "osk_toggle", "label_KB", 0, -146, 70, 50 },
   { "hold_fast_forward", "label_FF", 0, -266, 70, 50 }
};

static const struct pad_control pad_wii[] = {
   { "a", "button_a", 212, -40, 100, 100 },
   { "b", "button_b", -209, -260, 82, 82 },
   { "x", "button_1", 302, 142, 64, 64 },
   { "y", "button_2", 140, 142, 64, 64 },
   { "r2", "label_SHAKE", 210, -348, 116, 52 },
   { "r3", "label_HOME", 210, -220, 100, 48 },
   { "l", "button_l", -315, -414, 72, 52 },
   { "l2", "button_l2", -118, -414, 72, 52 },
   { "l3", "button_l3", -353, 266, 54, 46 },
   { "r", "button_r", 363, 278, 54, 46 }
};

#define PAD_DUAL_EXTRAS \
   { "l", "button_l1", -280, -300, 75, 58 }, \
   { "r", "button_r1", 280, -300, 75, 58 }, \
   { "l2", "button_l2", -102, -300, 75, 58 }, \
   { "r2", "button_r2", 102, -300, 75, 58 }, \
   { "l3", "button_l3", -353, 266, 54, 46 }, \
   { "r3", "button_r3", 353, 266, 54, 46 }

static const struct pad_control pad_ps[] = {
   { "y", "button_square/282828ff/ff9bd1ff/4", 357, 0, 72, 72 },
   { "x", "button_triangle/282828ff/64e6bbff/4", 232, -125, 72, 72 },
   { "b", "button_cross/282828ff/83b9ffff/4", 232, 125, 72, 72 },
   { "a", "button_circle/282828ff/ff7676ff/4", 107, 0, 72, 72 },
   PAD_DUAL_EXTRAS
};

static const struct pad_control pad_dual[] = {
   { "y", "button_y", 357, 0, 72, 72 },
   { "x", "button_x", 232, -125, 72, 72 },
   { "b", "button_b", 232, 125, 72, 72 },
   { "a", "button_a", 107, 0, 72, 72 },
   PAD_DUAL_EXTRAS
};

#undef PAD_DUAL_EXTRAS

/* N64 C directions use the RetroPad R2 modifier. */
static const struct pad_control pad_n64[] = {
   { "b", "button_a/285ccaff/ffffffff/4", 204, 202, 86, 86 },
   { "y", "button_b/278446ff/ffffffff/4", 375, 84, 76, 76 },
   { "r2|a", "button_c_right/f6ce39ff/302810ff/4", 84, -56, 57, 57 },
   { "r2|b", "button_c_down/f6ce39ff/302810ff/4", 182, 42, 57, 57 },
   { "r2|x", "button_c_up/f6ce39ff/302810ff/4", 182, -154, 57, 57 },
   { "r2|y", "button_c_left/f6ce39ff/302810ff/4", 280, -56, 57, 57 },
   { "l", "button_l", -173, -310, 127, 60 },
   { "r", "button_r", 173, -310, 127, 60 },
   { "l2", "button_z", -405, -267, 74, 74 }
};

static const struct pad_control pad_dc[] = {
   { "y", "button_x/397abaff/ffffffff/4", 357, 0, 72, 72 },
   { "x", "button_y/e8bd32ff/282828ff/4", 232, -125, 72, 72 },
   { "b", "button_a/208b50ff/ffffffff/4", 232, 125, 72, 72 },
   { "a", "button_b/c63240ff/ffffffff/4", 107, 0, 72, 72 },
   { "l2", "button_l", -209, -300, 127, 60 },
   { "r2", "button_r", 232, -300, 127, 60 }
};

static const struct pad_control pad_saturn[] = {
   { "b", "button_a", 424, 127, 76, 76 },
   { "a", "button_b", 261, 76, 76, 76 },
   { "r", "button_c", 98, 56, 76, 76 },
   { "y", "button_x", 424, -37, 57, 57 },
   { "x", "button_y", 261, -88, 57, 57 },
   { "l", "button_z", 98, -108, 57, 57 },
   { "l2", "button_l", -209, -300, 127, 60 },
   { "r2", "button_r", 232, -300, 127, 60 }
};

static const struct pad_control pad_psp[] = {
   { "y", "button_square", 357, 0, 72, 72 },
   { "x", "button_triangle", 232, -125, 72, 72 },
   { "b", "button_cross", 232, 125, 72, 72 },
   { "a", "button_circle", 107, 0, 72, 72 },
   { "l", "button_l", -209, -300, 127, 60 },
   { "r", "button_r", 232, -300, 127, 60 }
};

static const struct pad_control pad_gc[] = {
   { "a", "button_a/208653ff/ffffffff/4", 223, 0, 100, 100 },
   { "b", "button_b/c63240ff/ffffffff/4", 374, 99, 64, 64 },
   { "x", "button_x/aaaab6ff/292936ff/4", 67, -42, 48, 96 },
   { "y", "button_y/aaaab6ff/292936ff/4", 270, -157, 96, 48 },
   { "l3", "button_l3", -282, -331, 73, 58 },
   { "r3", "button_r3", 282, -331, 73, 58 },
   { "l2", "button_l", -102, -331, 80, 58 },
   { "r2", "button_r", 102, -331, 80, 58 },
   { "r", "button_z/52468fff/ffffffff/4", 442, -302, 65, 65 }
};

#define PAD_HANDHELD_BUTTONS \
   { "y", "button_y", 357, 0, 72, 72 }, \
   { "x", "button_x", 232, -125, 72, 72 }, \
   { "b", "button_b", 232, 125, 72, 72 }, \
   { "a", "button_a", 107, 0, 72, 72 }

static const struct pad_control pad_ds[] = {
   PAD_HANDHELD_BUTTONS,
   { "l", "button_l", -209, -300, 127, 60 },
   { "r", "button_r", 232, -300, 127, 60 },
   { "r2|r3", "button_screens", -100, -500, 60, 60 }
};

static const struct pad_control pad_3ds[] = {
   PAD_HANDHELD_BUTTONS,
   { "l", "button_l", -122, -310, 93, 56 },
   { "r", "button_r", 122, -310, 93, 56 },
   { "l2", "button_l2", -316, -310, 72, 56 },
   { "r2", "button_r2", 316, -310, 72, 56 }
};
#undef PAD_HANDHELD_BUTTONS

/* Each stick has a fixed decorative ring and a movable input thumb. */
static const struct pad_control pad_sticks[] = {
   { "analog_left", "ring", -167, 352, 125, 125 },
   { "analog_left", "thumb", -167, 352, 72, 72 },
   { "analog_right", "ring", 167, 352, 125, 125 },
   { "analog_right", "thumb", 167, 352, 72, 72 }
};

/* One centred bank in both orientations. The large thumb key sits
 * between Right and B. Reuse the two cap textures across all keys. */
#define DIRECTION_CAP "circle/b42632ff/f05a55ff/4"
#define ACTION_CAP    "circle/202026ff/565660ff/4"
static const struct pad_control pad_leverless[] = {
   { "left",  DIRECTION_CAP, -414, -65, 62, 62 },
   { "down",  DIRECTION_CAP, -272, -65, 62, 62 },
   { "right", DIRECTION_CAP, -138,   0, 62, 62 },
   { "up",    DIRECTION_CAP,  -76, 254, 78, 78 },
   { "y",     ACTION_CAP,       0, -60, 62, 62 },
   { "x",     ACTION_CAP,     132,-116, 62, 62 },
   { "r",     ACTION_CAP,     274,-116, 62, 62 },
   { "l",     ACTION_CAP,     414, -96, 62, 62 },
   { "b",     ACTION_CAP,      -8,  82, 62, 62 },
   { "a",     ACTION_CAP,     132,  26, 62, 62 },
   { "r2",    ACTION_CAP,     274,  26, 62, 62 },
   { "l2",    ACTION_CAP,     414,  46, 62, 62 },
   { "l3",    ACTION_CAP,    -244, 218, 66, 66 },
   { "r3",    ACTION_CAP,      98, 222, 66, 66 }
};

/* Six action keys leave room for larger targets on a narrow phone. */
static const struct pad_control pad_leverless_compact[] = {
   { "left",  DIRECTION_CAP, -402, -68, 74, 74 },
   { "down",  DIRECTION_CAP, -240, -68, 74, 74 },
   { "right", DIRECTION_CAP,  -82,   0, 74, 74 },
   { "up",    DIRECTION_CAP,   -6, 248, 90, 90 },
   { "y",     ACTION_CAP,      80, -86, 74, 74 },
   { "x",     ACTION_CAP,     240,-138, 74, 74 },
   { "r",     ACTION_CAP,     402,-122, 74, 74 },
   { "b",     ACTION_CAP,      80,  76, 74, 74 },
   { "a",     ACTION_CAP,     240,  24, 74, 74 },
   { "l",     ACTION_CAP,     402,  40, 74, 74 }
};
#undef DIRECTION_CAP
#undef ACTION_CAP

/* Each dial/rail precedes its moving control, as in the canvas. */
static const struct pad_control pad_panel[] = {
   { "nul",          "dial-135-12",               -205, -146, 115, 115 },
   { "analog_left",  "knob/23252aff/ffffffff/3/s6", -205, -146, 92, 92 },
   { "nul",          "dial-135-12",                205, -146, 115, 115 },
   { "analog_right", "knob/23252aff/ffffffff/3/s6", 205, -146, 92, 92 },
   { "nul",       "rounded-rect/26deffff/26deffff/0", -405, 40, 10, 205 },
   { "analog_l2", "fader-v/202734ff/26deffff/4/s5",   -405, 40, 68, 205 },
   { "nul",       "rounded-rect/ffae38ff/ffae38ff/0",  405, 40, 10, 205 },
   { "analog_r2", "fader-v/202734ff/ffae38ff/4/s5",    405, 40, 68, 205 },
   { "l",  "round_L1/242832ff/ffffffff/4/s5",  -216,  56, 64, 64 },
   { "y",  "button_y/1458c8ff/ffffffff/4/s1",   -72,  56, 64, 64 },
   { "x",  "button_x/b92737ff/ffffffff/4/s1",    72,  56, 64, 64 },
   { "r",  "round_R1/242832ff/ffffffff/4/s5",   216,  56, 64, 64 },
   { "l3", "round_L3/242832ff/ffffffff/4/s5",  -216, 204, 64, 64 },
   { "b",  "button_b/127755ff/ffffffff/4/s1",   -72, 204, 64, 64 },
   { "a",  "button_a/c07912ff/ffffffff/4/s1",    72, 204, 64, 64 },
   { "r3", "round_R3/242832ff/ffffffff/4/s5",   216, 204, 64, 64 }
};

/* Keep the lower corners clear for two thumbs. The rim and spokes
 * turn around the stationary hub. */
static const struct pad_control pad_racing[] = {
   { "a", "button_a", 110, -395, 76, 76 },
   { "b", "button_b", 295, -395, 76, 76 },
   { "analog_left", "wheel", -230, 14, 194, 194 },
   { "analog_left", "thumb", -230, 14, 65, 65 },
   { "analog_l2", "label_BRAKE/492826ff/ff927bff/4", 355, 14, 106, 148 },
   { "analog_r2", "label_GAS/143b32ff/64f1bcff/4", 122, 14, 106, 148 },
   /* Manual, Motorcycle and Rally add two paddles above the pedals. */
   { "l", "label_GEAR_DOWN/202e41ff/abcfffff/4", 355, -245, 106, 56 },
   { "r", "label_GEAR_UP/202e41ff/abcfffff/4", 122, -245, 106, 56 },
   /* Rally only. Leave room for full pedal travel and Start in portrait. */
   { "x", "label_HANDBRAKE/473117ff/ffca78ff/4", 173, 286, 157, 62 }
};

/* Titles that expect digital steering and face buttons for the pedals.
 * Keep the two largest targets along the lower edge of the right bank. */
static const struct pad_control pad_racing_digital[] = {
   { "b", "label_BRAKE/492826ff/ff927bff/4", 355, 14, 106, 148 },
   { "a", "label_GAS/143b32ff/64f1bcff/4", 122, 14, 106, 148 },
   { "l", "label_GEAR_DOWN/202e41ff/abcfffff/4", 355, -220, 106, 60 },
   { "r", "label_GEAR_UP/202e41ff/abcfffff/4", 122, -220, 106, 60 },
   { "x", "label_HANDBRAKE/473117ff/ffca78ff/4", 355, -370, 106, 60 },
   { "y", "label_BOOST/332749ff/d1afffff/4", 122, -370, 106, 60 }
};

static const struct pad_control pad_cdi_center[] = {
   { "hold_fast_forward", "label_FF", -94, 0, 68, 46 },
   { "menu_toggle", "menu_hamburger", 94, 0, 46, 46 }
};

static const struct pad_control pad_cdi[] = {
   { "x", "button_x/34314fff/d9ceffff/4", 386, 0, 76, 76 },
   { "retrok_tab", "label_TAB/20394aff/9de8ffff/4", 244, -148, 80, 60 },
   { "a", "button_a/123d40ff/86fff0ff/4", 244, 148, 76, 76 },
   { "b", "button_b/492826ff/ffad95ff/4", 102, 0, 76, 76 }
};

/* The phone has a bank of discrete keys, including a clickable L2
 * between Left and Right. Keep every row on the same grid. */
static const struct pad_control pad_phone_center[] = {
   { "select", "label_SELECT/253749ff/abdfffff/4", -284, -280, 132, 62 },
   { "menu_toggle", "label_MENU/253749ff/abdfffff/4", 0, -280, 132, 62 },
   { "start", "label_START/253749ff/abdfffff/4", 284, -280, 132, 62 }
};

static const struct pad_control pad_phone[] = {
   { "x", "label_X/34314fff/d9ceffff/4", -284, -140, 132, 62 },
   { "up", "label_UP/123d40ff/86fff0ff/4", 0, -140, 132, 62 },
   { "a", "label_A/34314fff/d9ceffff/4", 284, -140, 132, 62 },
   { "left", "label_LEFT/123d40ff/86fff0ff/4", -284, 0, 132, 62 },
   { "l2", "label_L2/253749ff/abdfffff/4", 0, 0, 132, 62 },
   { "right", "label_RIGHT/123d40ff/86fff0ff/4", 284, 0, 132, 62 },
   { "y", "label_Y/34314fff/d9ceffff/4", -284, 140, 132, 62 },
   { "down", "label_DOWN/123d40ff/86fff0ff/4", 0, 140, 132, 62 },
   { "b", "label_B/34314fff/d9ceffff/4", 284, 140, 132, 62 },
   { "l", "label_L/253749ff/abdfffff/4", -284, 280, 132, 62 },
   { "r2", "label_R2/253749ff/abdfffff/4", 0, 280, 132, 62 },
   { "r", "label_R/253749ff/abdfffff/4", 284, 280, 132, 62 }
};

/* Palm leaves the upper screen free for the stylus. Its central R
 * button is independent of the four directions around it. */
static const struct pad_control pad_palm[] = {
   { "overlay_next", "hotkey_hide", -270, 376, 57, 57 },
   { "menu_toggle", "menu_hamburger", -420, 376, 57, 57 },
   { "start", "label_START/253749ff/abdfffff/4", 344, 376, 105, 57 },
   { "up", "dpad_up", 0, 376, 59, 68 },
   { "left", "dpad_left", -144, 232, 68, 59 },
   { "r", "button_c/123d40ff/86fff0ff/4", 0, 232, 65, 65 },
   { "right", "dpad_right", 144, 232, 68, 59 },
   { "down", "dpad_down", 0, 88, 59, 68 },
   { "y", "button_y", -420, 88, 70, 70 },
   { "x", "button_x", -270, 88, 70, 70 },
   { "b", "button_b", 270, 88, 70, 70 },
   { "a", "button_a", 420, 88, 70, 70 }
};

static const struct pad_control pad_scummvm[] = {
   { "overlay_next", "hotkey_show", 78, 78, 57, 57 },
   { "menu_toggle", "menu_hamburger", 218, 78, 57, 57 },
   { "start", "label_START/253749ff/abdfffff/4", 414, 78, 110, 57 },
   { "select", "label_SELECT/253749ff/abdfffff/4", 660, 78, 110, 57 }
};

static const struct pad_control pad_reveal[] = {
   { "overlay_next", "hotkey_show", 0, 0, 57, 57 }
};

/* One-handed controls use offsets from the middle of the bank and
 * distances from the bottom. Keep save/load apart from the play area. */
static const struct pad_control pad_hand_bar[] = {
   { "save_state", "label_SAVE/20394aff/abdfffff/4", -340, 905, 62, 49 },
   { "l2", "button_l2", -204, 905, 62, 49 },
   { "l", "button_l1", -68, 905, 62, 49 },
   { "r", "button_r1", 68, 905, 62, 49 },
   { "r2", "button_r2", 204, 905, 62, 49 },
   { "load_state", "label_LOAD/492826ff/ffad95ff/4", 340, 905, 62, 49 },
   { "select", "label_SELECT", -340, 75, 62, 49 },
   { "toggle_fast_forward", "hotkey_fast_forward", -204, 75, 54, 54 },
   { "overlay_next", "label_NEXT/123d40ff/86fff0ff/4", -68, 75, 62, 49 },
   { "menu_toggle", "menu_hamburger", 68, 75, 54, 54 },
   { "toggle_slowmotion", "label_SLOW", 204, 75, 62, 49 },
   { "start", "label_START", 340, 75, 62, 49 }
};

static const struct pad_control pad_hand[] = {
   { "a", "button_a/123d40ff/86fff0ff/4", 247, 575, 85, 85 },
   { "b", "button_b/492826ff/ffad95ff/4", 0, 380, 63, 63 },
   { "x", "button_x/34314fff/d9ceffff/4", 0, 770, 63, 63 },
   { "y", "button_y/20394aff/abdfffff/4", -247, 575, 85, 85 }
};

static const struct pad_control pad_hand_double[] = {
   { "a|left", "label_LEFT_A/123d40ff/86fff0ff/4", -210, 649, 62, 62 },
   { "b|left", "label_LEFT_B/492826ff/ffad95ff/4", -350, 649, 62, 62 },
   { "x|left", "label_LEFT_X/34314fff/d9ceffff/4", -350, 501, 62, 62 },
   { "y|left", "label_LEFT_Y/20394aff/abdfffff/4", -210, 501, 62, 62 },
   { "a|right", "label_RIGHT_A/123d40ff/86fff0ff/4", 210, 649, 62, 62 },
   { "b|right", "label_RIGHT_B/492826ff/ffad95ff/4", 350, 649, 62, 62 },
   { "x|right", "label_RIGHT_X/34314fff/d9ceffff/4", 350, 501, 62, 62 },
   { "y|right", "label_RIGHT_Y/20394aff/abdfffff/4", 210, 501, 62, 62 }
};

static const char *const pad_hand_pages[] = {
   "landscape-dpad", "portrait-dpad", "landscape-analog", "portrait-analog",
   "landscape-double", "portrait-double", "landscape-analog-double", "portrait-analog-double"
};

#define BUILTIN_PAD_N(id, name, file, center, face, count, sticks) \
   { "builtin:" id, name, file "-custom.cfg", center, sizeof(center) / sizeof(*center), \
     face, count, sticks }
#define BUILTIN_PAD(id, name, file, center, face, sticks) \
   BUILTIN_PAD_N(id, name, file, center, face, sizeof(face) / sizeof(*face), sticks)
const struct overlay_builtin_pad overlay_builtin_pads[] = {
   { OVERLAY_V2_BUILTIN_PATH, "Neo-Retropad", "Neo-Retropad-custom.cfg", NULL, 0, NULL, 0, 0 },
   BUILTIN_PAD("classic-2", "Classic 2-Button", "Classic-2", pad_center, pad_two, 0),
   BUILTIN_PAD("classic-4", "Classic 4-Button", "Classic-4", pad_center, pad_four, 0),
   BUILTIN_PAD("arcade-6", "Arcade 6-Button", "Arcade-6", pad_center, pad_six, 0),
   BUILTIN_PAD("genesis", "Genesis / Mega Drive", "Genesis", pad_center, pad_genesis, 0),
   BUILTIN_PAD("snes", "SNES / Super Famicom", "SNES", pad_center, pad_snes, 0),
   BUILTIN_PAD("game-boy", "Game Boy / Color", "Game-Boy", pad_center, pad_gameboy, 0),
   BUILTIN_PAD("playstation", "PlayStation", "PlayStation", pad_center, pad_ps, 2),
   BUILTIN_PAD("dual-analog", "Dual Analog", "Dual-Analog", pad_center, pad_dual, 2),
   BUILTIN_PAD("gba", "Game Boy Advance", "Game-Boy-Advance", pad_center, pad_gba, 0),
   BUILTIN_PAD("nes", "NES / Famicom", "NES", pad_center, pad_nes, 0),
   BUILTIN_PAD("sms", "Master System / Game Gear", "Master-System", pad_start, pad_sms, 0),
   BUILTIN_PAD("pce", "PC Engine / TurboGrafx-16", "PC-Engine", pad_center, pad_pce, 0),
   BUILTIN_PAD("ngp", "Neo Geo Pocket / Color", "Neo-Geo-Pocket", pad_start, pad_ngp, 0),
   BUILTIN_PAD("lynx", "Atari Lynx", "Atari-Lynx", pad_options, pad_lynx, 0),
   BUILTIN_PAD("n64", "Nintendo 64", "Nintendo-64", pad_start, pad_n64, 1),
   BUILTIN_PAD("dreamcast", "Dreamcast", "Dreamcast", pad_center, pad_dc, 1),
   BUILTIN_PAD("saturn", "Saturn", "Saturn", pad_start, pad_saturn, 0),
   BUILTIN_PAD("psp", "PSP", "PSP", pad_center, pad_psp, 1),
   BUILTIN_PAD("gamecube", "GameCube", "GameCube", pad_start, pad_gc, 2),
   BUILTIN_PAD("ds", "Nintendo DS / DSi", "Nintendo-DS", pad_center, pad_ds, 0),
   BUILTIN_PAD("3ds", "Nintendo 3DS", "Nintendo-3DS", pad_center, pad_3ds, 2),
   BUILTIN_PAD("2600", "Atari 2600", "Atari-2600", pad_2600_center, pad_2600, 0),
   BUILTIN_PAD("7800", "Atari 7800", "Atari-7800", pad_7800_center, pad_7800, 0),
   BUILTIN_PAD("vectrex", "Vectrex", "Vectrex", pad_menu, pad_vectrex, 0),
   BUILTIN_PAD("wswan", "WonderSwan / Color", "WonderSwan", pad_start, pad_ws, 0),
   BUILTIN_PAD("virtual-boy", "Virtual Boy", "Virtual-Boy", pad_center, pad_vb, 0),
   BUILTIN_PAD("pokemini", "Pokemon Mini", "Pokemon-Mini", pad_mini_center, pad_mini, 0),
   BUILTIN_PAD("neogeo", "Neo Geo / CD", "Neo-Geo", pad_center, pad_neogeo, 0),
   BUILTIN_PAD("pcfx", "PC-FX", "PC-FX", pad_center, pad_pcfx, 0),
   BUILTIN_PAD("3do", "3DO", "3DO", pad_center, pad_3do, 0),
   BUILTIN_PAD("gp32", "GamePark GP32", "GP32", pad_center, pad_gp32, 0),
   BUILTIN_PAD_N("arcade-racing", "Arcade Racing", "Arcade-Racing",
         pad_center, pad_racing, sizeof(pad_racing) / sizeof(*pad_racing) - 3, 0),
   BUILTIN_PAD_N("arcade-racing-manual", "Arcade Racing - Manual", "Arcade-Racing-Manual",
         pad_center, pad_racing, sizeof(pad_racing) / sizeof(*pad_racing) - 1, 0),
   BUILTIN_PAD("arcade-racing-rally", "Arcade Racing - Rally", "Arcade-Racing-Rally",
         pad_center, pad_racing, 0),
   BUILTIN_PAD_N("arcade-racing-bike", "Arcade Racing - Motorcycle", "Arcade-Racing-Motorcycle",
         pad_center, pad_racing, sizeof(pad_racing) / sizeof(*pad_racing) - 1, 0),
   BUILTIN_PAD_N("leverless", "Leverless Arcade Controls", "Leverless-Arcade-Controls",
         pad_center, pad_leverless, 12, 0),
   BUILTIN_PAD("leverless-extended", "Leverless Extended", "Leverless-Extended",
         pad_center, pad_leverless, 0),
   BUILTIN_PAD("leverless-pro", "Leverless Pro", "Leverless-Pro",
         pad_center, pad_leverless, 0),
   BUILTIN_PAD("leverless-compact", "Leverless Compact", "Leverless-Compact",
         pad_center, pad_leverless_compact, 0),
   BUILTIN_PAD_N("leverless-split", "Leverless Split", "Leverless-Split",
         pad_center, pad_leverless, 12, 0),
   BUILTIN_PAD("arcade-racing-digital", "Arcade Racing - Digital", "Arcade-Racing-Digital",
         pad_center, pad_racing_digital, 0),
   BUILTIN_PAD("gba-left", "Game Boy Advance - Left-Handed", "Game-Boy-Advance-Left",
         pad_center, pad_gba, 0),
   BUILTIN_PAD("snes-left", "SNES - Left-Handed", "SNES-Left",
         pad_center, pad_snes, 0),
   BUILTIN_PAD_N("leverless-arcade-color", "Leverless Arcade - Color", "Leverless-Arcade-Color",
         pad_center, pad_leverless, 12, 0),
   BUILTIN_PAD("control-panel", "Control Panel", "Control-Panel",
         pad_center, pad_panel, 0),
   BUILTIN_PAD("computer", "Computer / Keyboard", "Computer", pad_computer, pad_dual, 2),
   BUILTIN_PAD("jaguar", "Atari Jaguar", "Atari-Jaguar", pad_center, pad_jaguar, 0),
   BUILTIN_PAD("loopy", "Casio Loopy", "Casio-Loopy", pad_center, pad_loopy, 0),
   BUILTIN_PAD("cave-story", "Cave Story", "Cave-Story", pad_center, pad_cave, 0),
   BUILTIN_PAD("game-master", "Hartung Game Master", "Game-Master", pad_center, pad_hartung, 0),
   BUILTIN_PAD("sg1000", "SG-1000", "SG-1000", pad_menu, pad_sms, 1),
   BUILTIN_PAD("vircon32", "Vircon32", "Vircon32", pad_start, pad_snes, 0),
   BUILTIN_PAD("wii", "Wii", "Wii", pad_center, pad_wii, 2),
   BUILTIN_PAD("cdi", "Philips CD-i", "Philips-CD-i", pad_cdi_center, pad_cdi, 0),
   BUILTIN_PAD("flip-phone", "Flip Phone", "Flip-Phone", pad_phone_center, pad_phone, 0),
   BUILTIN_PAD("palm", "Palm", "Palm", pad_reveal, pad_palm, 0),
   BUILTIN_PAD("scummvm-mouse", "ScummVM - Mouse Mode", "ScummVM-Mouse",
         pad_reveal, pad_scummvm, 0),
   BUILTIN_PAD("one-handed-right", "One-Handed - Right", "One-Handed-Right",
         pad_hand_bar, pad_hand, 2),
   BUILTIN_PAD("one-handed-left", "One-Handed - Left", "One-Handed-Left",
         pad_hand_bar, pad_hand, 2)
};
#undef BUILTIN_PAD
#undef BUILTIN_PAD_N

/* Only use extensions to disambiguate systems advertised by the core.
 * A generic .bin, .zip or .chd alone cannot identify a controller. */
struct pad_system
{
   const char *database;
   const char *path;
   const char *extensions;
};

static const struct pad_system pad_systems[] = {
   { "Nintendo - Nintendo Entertainment System", "builtin:nes", "nes|unf|unif" },
   { "Nintendo - Family Computer Disk System", "builtin:nes", "fds" },
   { "Nintendo - Game Boy", "builtin:game-boy", "gb" },
   { "Nintendo - Game Boy Color", "builtin:game-boy", "gbc" },
   { "Nintendo - Game Boy Advance", "builtin:gba", "gba" },
   { "Nintendo - Super Nintendo Entertainment System", "builtin:snes", "sfc|smc" },
   { "Nintendo - Satellaview", "builtin:snes", "bs" },
   { "Nintendo - Sufami Turbo", "builtin:snes", "st" },
   { "Sega - Game Gear", "builtin:sms", "gg" },
   { "Sega - Master System - Mark III", "builtin:sms", "sms" },
   { "Sega - Mega Drive - Genesis", "builtin:genesis", "md|gen|smd" },
   { "Sega - Mega-CD - Sega CD", "builtin:genesis", "" },
   { "Sega - 32X", "builtin:genesis", "32x" },
   { "Sony - PlayStation", "builtin:playstation", "" },
   { "NEC - PC Engine - TurboGrafx 16", "builtin:pce", "pce" },
   { "NEC - PC Engine CD - TurboGrafx-CD", "builtin:pce", "" },
   { "NEC - PC Engine SuperGrafx", "builtin:pce", "sgx" },
   { "SNK - Neo Geo Pocket", "builtin:ngp", "ngp" },
   { "SNK - Neo Geo Pocket Color", "builtin:ngp", "ngc|ngpc" },
   { "Atari - Lynx", "builtin:lynx", "lnx" },
   { "FBNeo - Arcade Games", "builtin:arcade-6", "" },
   { "HBMAME", "builtin:arcade-6", "" },
   { "MAME", "builtin:arcade-6", "" },
   { "MAME 2000", "builtin:arcade-6", "" },
   { "MAME 2003", "builtin:arcade-6", "" },
   { "MAME 2003-Plus", "builtin:arcade-6", "" },
   { "MAME 2003 (Midway)", "builtin:arcade-6", "" },
   { "MAME 2010", "builtin:arcade-6", "" },
   { "MAME 2015", "builtin:arcade-6", "" },
   { "MAME 2016", "builtin:arcade-6", "" },
   { "Nintendo - Nintendo 64", "builtin:n64", "n64|z64|v64" },
   { "Nintendo - Nintendo 64DD", "builtin:n64", "ndd" },
   { "Sega - Dreamcast", "builtin:dreamcast", "gdi|cdi" },
   { "Sega - Saturn", "builtin:saturn", "" },
   { "Sony - PlayStation Portable", "builtin:psp", "cso" },
   { "Sony - PlayStation Portable (PSN)", "builtin:psp", "" },
   { "Nintendo - GameCube", "builtin:gamecube", "gcm" },
   { "Nintendo - Nintendo DS", "builtin:ds", "nds" },
   { "Nintendo - Nintendo DS (Download Play)", "builtin:ds", "" },
   { "Nintendo - Nintendo DSi", "builtin:ds", "dsi" },
   { "Nintendo - Nintendo DSi Decrypted", "builtin:ds", "" },
   { "Nintendo - Nintendo DSi (Digital)", "builtin:ds", "" },
   { "Nintendo - Nintendo 3DS", "builtin:3ds", "3ds|cci|cxi" },
   { "Atari - 2600", "builtin:2600", "a26" },
   { "Atari - 7800", "builtin:7800", "a78" },
   { "GCE - Vectrex", "builtin:vectrex", "vec" },
   { "Bandai - WonderSwan", "builtin:wswan", "ws" },
   { "Bandai - WonderSwan Color", "builtin:wswan", "wsc" },
   { "Nintendo - Virtual Boy", "builtin:virtual-boy", "vb|vboy" },
   { "Nintendo - Pokemon Mini", "builtin:pokemini", "min" },
   { "SNK - Neo Geo", "builtin:neogeo", "" },
   { "SNK - Neo Geo CD", "builtin:neogeo", "" },
   { "NEC - PC-FX", "builtin:pcfx", "" },
   { "The 3DO Company - 3DO", "builtin:3do", "" },
   { "Atari - 8-bit", "builtin:computer", "" },
   { "Commodore - 64", "builtin:computer", "" },
   { "Commodore - Amiga", "builtin:computer", "" },
   { "Commodore - PET", "builtin:computer", "" },
   { "Commodore - Plus-4", "builtin:computer", "" },
   { "Commodore - VIC-20", "builtin:computer", "" },
   { "DOS", "builtin:computer", "" },
   { "Enterprise - 128", "builtin:computer", "" },
   { "Infocom - Z-Machine", "builtin:computer", "" },
   { "Microsoft - MSX", "builtin:computer", "" },
   { "Microsoft - MSX2", "builtin:computer", "" },
   { "NEC - PC-8001", "builtin:computer", "" },
   { "NEC - PC-98", "builtin:computer", "" },
   { "Atari - Jaguar", "builtin:jaguar", "jag" },
   { "Casio - Loopy", "builtin:loopy", "" },
   { "Cave Story", "builtin:cave-story", "" },
   { "Hartung - Game Master", "builtin:game-master", "" },
   { "Sega - SG-1000", "builtin:sg1000", "sg" },
   { "Vircon32", "builtin:vircon32", "v32" },
   { "Philips - CD-i", "builtin:cdi", "" },
   { "Nintendo - Wii", "builtin:wii", "wbfs" },
   { "Nintendo - Wii (Digital)", "builtin:wii", "wbfs" },
   { "Sony - PlayStation 2", "builtin:playstation", "" },
   { "Sony - PlayStation 3", "builtin:playstation", "" },
   { "Sony - PlayStation 3 (PSN)", "builtin:playstation", "" },
   { "Nintendo - Wii U", "builtin:dual-analog", "" },
   { "retropad", "builtin:neo-retropad", "" },
   { "GamePark - GP32", "builtin:gp32", "gxb|fxe" }
};

static const struct pad_system *pad_system_find(const char *name, size_t len)
{
   unsigned i;
   for (i = 0; i < sizeof(pad_systems) / sizeof(*pad_systems); i++)
      if (strlen(pad_systems[i].database) == len &&
            !memcmp(name, pad_systems[i].database, len))
         return &pad_systems[i];
   return NULL;
}

const char *overlay_builtin_preferred(const char *preset, const char *playlist_db,
      const char *core_dbs, const char *extension)
{
   const char *name, *common = NULL;
   size_t len;
   bool ambiguous = false;
   if (!overlay_builtin_find(preset))
      return NULL;
   if (strcmp(preset, OVERLAY_V2_BUILTIN_PATH))
      return preset;

   if (playlist_db && *playlist_db)
   {
      const struct pad_system *system;
      len = strlen(playlist_db);
      if (len >= 4 && string_is_equal_case_insensitive(playlist_db + len - 4, ".lpl"))
         len -= 4;
      system = pad_system_find(playlist_db, len);
      if (system)
         return system->path;
   }

   /* Single-system cores often list multiple related databases. */
   while ((name = core_info_next_token(&core_dbs, &len)))
   {
      const struct pad_system *system = pad_system_find(name, len);
      if (!system)
         ambiguous = true;
      else
      {
         if (extension && *extension)
         {
            const char *extensions = system->extensions;
            const char *ext;
            size_t n;
            while ((ext = core_info_next_token(&extensions, &n)))
               if (strlen(extension) == n && string_starts_with_case_insensitive(ext, extension))
                  return system->path;
         }
         if (common && strcmp(common, system->path))
            ambiguous = true;
         common = system->path;
      }
   }
   return common && !ambiguous ? common : preset;
}

const char *overlay_builtin_stand_in(const char *path, bool osk)
{
   static const struct {
      const char *suffix;
      const char *preset;
   } legacy[] = {
      { "keyboards/US-101/US-101.cfg", OVERLAY_V2_OSK_PATH },
      { "gamepads/neo-retropad/neo-retropad.cfg", OVERLAY_V2_BUILTIN_PATH },
      { "gamepads/cdi_anim_portrait/cdi.cfg", "builtin:cdi" },
      { "gamepads/flip_phone/flip_phone.cfg", "builtin:flip-phone" },
      { "gamepads/flat/palm.cfg", "builtin:palm" },
      { "gamepads/scummvm/scummvm_mousemode.cfg", "builtin:scummvm-mouse" },
      { "gamepads/flat/one-handed-v2.cfg", "builtin:one-handed-right" },
      { "gamepads/flat/one-handed-v2-left.cfg", "builtin:one-handed-left" }
   };
   size_t len = strlen(path), j;
   size_t end = osk ? 1 : sizeof(legacy) / sizeof(*legacy);
   for (j = osk ? 0 : 1; j < end; j++)
   {
      size_t i, n = strlen(legacy[j].suffix);
      if (len < n || (len > n && !strchr("/\\#", path[len - n - 1])))
         continue;
      for (i = 0; i < n; i++)
      {
         char c = path[len - n + i];
         if ((c == '\\' ? '/' : c) != legacy[j].suffix[i])
            break;
      }
      if (i == n)
         return legacy[j].preset;
   }
   return NULL;
}

const char *overlay_builtin_resolve(const char *path, bool osk)
{
   char expanded[PATH_MAX_LENGTH];
   const char *member;
   const char *stand_in = overlay_builtin_stand_in(path, osk);
   if (!stand_in)
      return path;

   /* For an archive member, test the container, not the virtual path. */
   fill_pathname_expand_special(expanded, path, sizeof(expanded));
   if ((member = path_get_archive_delim(expanded)))
      expanded[member - expanded] = '\0';
   /* A share may take its time to say: its loader finds out */
   if (path_is_share(expanded) || path_is_valid(expanded))
      return path;
   return stand_in;
}

const struct overlay_builtin_keyboard overlay_builtin_keyboards[] = {
   { OVERLAY_V2_OSK_PATH, "QWERTY", 1.0f, 0 },
   { "builtin:keyboard-compact", "QWERTY Compact", 0.8f, 0 },
   { "builtin:keyboard-split", "QWERTY Split", 1.0f, 2 },
   { OVERLAY_V2_OSK_ONE_HANDED, "QWERTY One-Handed", 1.0f, 0 }
};

const struct overlay_builtin_keyboard *overlay_builtin_keyboard_find(const char *path)
{
   unsigned i;
   if (path)
      for (i = 0; i < sizeof(overlay_builtin_keyboards) / sizeof(*overlay_builtin_keyboards); i++)
         if (!strcmp(path, overlay_builtin_keyboards[i].path))
            return &overlay_builtin_keyboards[i];
   return NULL;
}

/* Six rows. Keep keys tall on narrow phones and cap their width on
 * wide displays. The split layout adds two empty columns at centre. */
void overlay_builtin_keyboard_size(const struct overlay_builtin_keyboard *keyboard,
      float aspect, float *width, float *height)
{
   float columns = 10.0f + keyboard->gap;
   /* On portrait phones preserve at least 44 pixels of row height at
    * 360 pixels across. On tablets ease towards square caps. */
   float ratio = aspect < 0.55f ? 1.25f : aspect < 1.0f
         ? 1.25f - (aspect - 0.55f) * 0.5f : 1.025f;
   float h = 0.99f * aspect * 6.0f * ratio / columns;
   float w;
   if (aspect <= 0.0f)
   {
      *width = *height = 1.0f;
      return;
   }
   if (h > 0.70f)
      h = 0.70f;
   w = h * 1.16f * columns / (6.0f * aspect);
   *width  = (w < 0.99f ? w : 0.99f) * keyboard->scale;
   *height = h * keyboard->scale;
}

static config_file_t *overlay_builtin_keyboard_config(
      const struct overlay_builtin_keyboard *keyboard)
{
   static const struct
   {
      const char *bind;
      const char *legend;
      unsigned span;
   } rows[12][10] = {
      {
         { "retrok_num1", "shift/1", 1 },
         { "retrok_num2", "shift/2", 1 },
         { "retrok_num3", "shift/3", 1 },
         { "retrok_num4", "shift/4", 1 },
         { "retrok_num5", "shift/5", 1 },
         { "retrok_num6", "shift/6", 1 },
         { "retrok_num7", "shift/7", 1 },
         { "retrok_num8", "shift/8", 1 },
         { "retrok_num9", "shift/9", 1 },
         { "retrok_num0", "shift/0", 1 }
      },
      {
         { "retrok_q", "Q", 1 },
         { "retrok_w", "W", 1 },
         { "retrok_e", "E", 1 },
         { "retrok_r", "R", 1 },
         { "retrok_t", "T", 1 },
         { "retrok_y", "Y", 1 },
         { "retrok_u", "U", 1 },
         { "retrok_i", "I", 1 },
         { "retrok_o", "O", 1 },
         { "retrok_p", "P", 1 }
      },
      {
         { "retrok_a", "A", 1 },
         { "retrok_s", "S", 1 },
         { "retrok_d", "D", 1 },
         { "retrok_f", "F", 1 },
         { "retrok_g", "G", 1 },
         { "retrok_h", "H", 1 },
         { "retrok_j", "J", 1 },
         { "retrok_k", "K", 1 },
         { "retrok_l", "L", 1 },
         { "retrok_backspace", "BS", 1 }
      },
      {
         { "retrok_shift", "SH", 1 },
         { "retrok_z", "Z", 1 },
         { "retrok_x", "X", 1 },
         { "retrok_c", "C", 1 },
         { "retrok_v", "V", 1 },
         { "retrok_b", "B", 1 },
         { "retrok_n", "N", 1 },
         { "retrok_m", "M", 1 },
         { "retrok_comma", "COM", 1 },
         { "retrok_period", "DOT", 1 }
      },
      {
         { "retrok_escape", "ESC", 1 },
         { "retrok_tab", "TAB", 1 },
         { "retrok_capslock", "CAP", 1 },
         { "retrok_quote", "QUO", 1 },
         { "retrok_slash", "SL", 1 },
         { "retrok_del", "DEL", 1 },
         { "retrok_up", "UP", 1 },
         { "retrok_enter", "RET", 2 },
         { "retrok_alt", "ALT", 1 }
      },
      {
         { "overlay_next", "FN", 1 },
         { "retrok_ctrl", "CTRL", 1 },
         { "retrok_space", "SPACE", 3 },
         { "retrok_left", "LEFT", 1 },
         { "retrok_down", "DOWN", 1 },
         { "retrok_right", "RIGHT", 1 },
         { "osk_toggle", "HIDE", 2 }
      },
      {
         { "retrok_f1", "F1", 1 },
         { "retrok_f2", "F2", 1 },
         { "retrok_f3", "F3", 1 },
         { "retrok_f4", "F4", 1 },
         { "retrok_f5", "F5", 1 },
         { "retrok_f6", "F6", 1 },
         { "retrok_f7", "F7", 1 },
         { "retrok_f8", "F8", 1 },
         { "retrok_f9", "F9", 1 },
         { "retrok_f10", "F10", 1 }
      },
      {
         { "retrok_f11", "F11", 1 },
         { "retrok_f12", "F12", 1 },
         { "retrok_backquote", "TIL", 1 },
         { "retrok_minus", "SUB", 1 },
         { "retrok_equals", "EQ", 1 },
         { "retrok_leftbracket", "LB", 1 },
         { "retrok_rightbracket", "RB", 1 },
         { "retrok_backslash", "BSL", 1 },
         { "retrok_semicolon", "SEM", 1 },
         { "retrok_backspace", "BS", 1 }
      },
      {
         { "retrok_insert", "INS", 1 },
         { "retrok_home", "HOME", 1 },
         { "retrok_pageup", "PGUP", 1 },
         { "retrok_alt", "ALT", 1 },
         { "retrok_numlock", "NUM", 1 },
         { "retrok_keypad7", "7", 1 },
         { "retrok_keypad8", "8", 1 },
         { "retrok_keypad9", "9", 1 },
         { "retrok_divide", "KDIV", 1 },
         { "retrok_multiply", "KMUL", 1 }
      },
      {
         { "retrok_print_screen", "PRT", 1 },
         { "retrok_end", "END", 1 },
         { "retrok_pagedown", "PGDN", 1 },
         { "retrok_scroll_lock", "SCR", 1 },
         { "retrok_pause", "PAUSE", 1 },
         { "retrok_keypad4", "4", 1 },
         { "retrok_keypad5", "pad/5", 1 },
         { "retrok_keypad6", "6", 1 },
         { "retrok_subtract", "KSUB", 1 },
         { "retrok_add", "KADD", 1 }
      },
      {
         { "retrok_rshift", "RSHFT", 1 },
         { "retrok_rctrl", "RCTL", 1 },
         { "retrok_up", "UP", 1 },
         { "retrok_ralt", "RALT", 1 },
         { "retrok_enter", "RET", 1 },
         { "retrok_keypad1", "1", 1 },
         { "retrok_keypad2", "2", 1 },
         { "retrok_keypad3", "3", 1 },
         { "retrok_kp_enter", "RET", 2 }
      },
      {
         { "overlay_next", "ABC", 1 },
         { "retrok_left", "LEFT", 1 },
         { "retrok_down", "DOWN", 1 },
         { "retrok_right", "RIGHT", 1 },
         { "retrok_space", "SPACE", 1 },
         { "retrok_keypad0", "0", 2 },
         { "retrok_kp_period", "DOT", 1 },
         { "osk_toggle", "HIDE", 2 }
      }
   };
   unsigned columns = 10 + keyboard->gap;
   unsigned page;
   config_file_t *conf = config_file_new_alloc();
   if (!conf)
      return NULL;
   config_set_uint(conf, "overlay_format_version", 2);
   config_set_uint(conf, "overlays", 2);
   for (page = 0; page < 2; page++)
   {
      unsigned row, count = 0;
      char key[64], value[128];
      config_set_string(conf, page ? "overlay1_normalized" : "overlay0_normalized", "true");
      config_set_string(conf, page ? "overlay1_full_screen" : "overlay0_full_screen", "true");
      config_set_float(conf, page ? "overlay1_alpha_mod" : "overlay0_alpha_mod", 1.5f);
      for (row = 0; row < 6; row++)
      {
         unsigned i, col = 0, r = page * 6 + row;
         for (i = 0; i < 10 && rows[r][i].bind; i++, count++)
         {
            unsigned span = rows[r][i].span;
            const char *bind = rows[r][i].bind;
            if (col == 5)
               col += keyboard->gap;
            /* The rounded caps have their own inset. Hit regions tile the
             * row to within rounding error without sharing a boundary. */
            snprintf(key, sizeof(key), "overlay%u_desc%u", page, count);
            snprintf(value, sizeof(value), "%s,%.8f,%.8f,rect,%.8f,0.08333332",
                  bind, (col + span * 0.5) / columns, (row + 0.5) / 6,
                  (span - 0.000001) / (2 * columns));
            config_set_string(conf, key, value);
            /* Keep the original key through small slips across a seam.
             * Limit wide keys to the same horizontal tolerance per side. */
            snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod", page, count);
            config_set_float(conf, key, 1.0f + 0.24f / span);
            snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod_exclusive", page, count);
            config_set_string(conf, key, "true");
            snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", page, count);
            snprintf(value, sizeof(value), "@shape/keyboard/%u/%s", span, rows[r][i].legend);
            config_set_string(conf, key, value);
            col += span;
         }
      }
      config_set_uint(conf, page ? "overlay1_descs" : "overlay0_descs", count);
   }
   return conf;
}

static void overlay_builtin_page(config_file_t *conf, unsigned page,
      const char *const *names, float width, float height, unsigned count)
{
   char key[64];
   snprintf(key, sizeof(key), "overlay%u_name", page);
   config_set_string(conf, key, names[page]);
   snprintf(key, sizeof(key), "overlay%u_rotation_target", page);
   config_set_string(conf, key, names[page ^ 1]);
   snprintf(key, sizeof(key), "overlay%u_aspect_ratio", page);
   config_set_float(conf, key, width / height);
   snprintf(key, sizeof(key), "overlay%u_normalized", page);
   config_set_string(conf, key, "true");
   snprintf(key, sizeof(key), "overlay%u_full_screen", page);
   config_set_string(conf, key, "true");
   snprintf(key, sizeof(key), "overlay%u_descs", page);
   config_set_uint(conf, key, count);
}

/* Bit zero selects orientation and bit one toggles the controls.
 * Rotation never reveals a hidden toolbar or hides a visible one. */
static config_file_t *overlay_builtin_pointer_config(const struct overlay_builtin_pad *pad)
{
   static const char *const names[] = {
      "landscape-main", "portrait-main", "landscape-alt", "portrait-alt"
   };
   bool palm = pad->face == pad_palm;
   unsigned page;
   config_file_t *conf = config_file_new_alloc();
   if (!conf)
      return NULL;
   config_set_uint(conf, "overlay_format_version", 2);
   config_set_uint(conf, "overlays", 4);
   for (page = 0; page < 4; page++)
   {
      bool portrait = (page & 1) != 0;
      bool shown = (page < 2) == palm;
      unsigned i, count = shown ? pad->face_count : pad->center_count;
      float width = portrait ? 1000 : 1778;
      float height = portrait ? 1778 : 1000;
      char key[64], value[128];
      overlay_builtin_page(conf, page, names, width, height, count);
      for (i = 0; i < count; i++)
      {
         const struct pad_control *c = (shown ? pad->face : pad->center) + i;
         /* The top toolbar retracts upwards, the Palm controls downwards. */
         const char *shape = !shown && !palm ? "hotkey_hide" : c->shape;
         float x = palm ? width * 0.5f + c->x : width - (shown ? c->x : pad->face[0].x);
         float y = palm ? height - (shown ? c->y : 88) : (shown ? c->y : pad->face[0].y);
         snprintf(key, sizeof(key), "overlay%u_desc%u", page, i);
         snprintf(value, sizeof(value), "%s,%.6f,%.6f,%s,%.6f,%.6f",
               c->bind, x / width, y / height,
               !strncmp(c->shape, "label_", 6) ? "rect" : "radial",
               c->w / width, c->h / height);
         config_set_string(conf, key, value);
         snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", page, i);
         snprintf(value, sizeof(value), "@shape/%s", shape);
         config_set_string(conf, key, value);
         if (!strcmp(c->bind, "overlay_next"))
         {
            snprintf(key, sizeof(key), "overlay%u_desc%u_next_target", page, i);
            config_set_string(conf, key, names[page ^ 2]);
         }
      }
   }
   return conf;
}

config_file_t *overlay_builtin_load(const char *path)
{
   const struct overlay_builtin_keyboard *keyboard = overlay_builtin_keyboard_find(path);
   const struct overlay_builtin_pad *pad = overlay_builtin_find(path);
   bool bike = pad && !strcmp(pad->path, "builtin:arcade-racing-bike");
   bool leverless = pad && (pad->face == pad_leverless || pad->face == pad_leverless_compact);
   bool hand_left = pad && !strcmp(pad->path, "builtin:one-handed-left");
   bool hand = pad && pad->face == pad_hand;
   unsigned pages = hand ? sizeof(pad_hand_pages) / sizeof(*pad_hand_pages) : 2;
   bool phone = pad && pad->face == pad_phone;
   bool panel = pad && pad->face == pad_panel;
   bool paddles = leverless && !strcmp(pad->path, "builtin:leverless-pro");
   bool colored = leverless && !strcmp(pad->path, "builtin:leverless-arcade-color");
   bool split = leverless && !strcmp(pad->path, "builtin:leverless-split");
   bool left_handed = pad && (!strcmp(pad->path, "builtin:gba-left") ||
         !strcmp(pad->path, "builtin:snes-left"));
   const unsigned directions = (leverless || panel || phone) ? 0 : sizeof(pad_dpad) / sizeof(*pad_dpad);
   const struct pad_control *primary;
   unsigned common, stick_start;
   unsigned page, count;
   config_file_t *conf;
   if (keyboard)
      return overlay_builtin_keyboard_config(keyboard);
   if (!pad)
      return NULL;
   if (pad == overlay_builtin_pads)
      return overlay_v2_builtin_config();
   if (pad->center == pad_reveal)
      return overlay_builtin_pointer_config(pad);
   primary = pad->face == pad_ws ? pad_ws_x : pad_dpad;
   common = directions + pad->center_count;
   if (!(conf = config_file_new_alloc()))
      return NULL;
   config_set_uint(conf, "overlay_format_version", 2);
   config_set_uint(conf, "overlays", pages);
   for (page = 0; page < pages; page++)
   {
      static const char *const standard[] = { "landscape-gamepad", "portrait-gamepad" };
      const char *const *names = hand ? pad_hand_pages : standard;
      bool portrait = (page & 1) != 0;
      bool analog = (page & 2) != 0;
      bool doubled = (page & 4) != 0;
      unsigned i;
      char key[64], value[128];
      float width = portrait ? 1000 : 1778;
      float height = portrait ? 1778 : 1000;
      float bank_scale = !portrait ? 1.3f : split ? 0.95f : 1.0f;
      stick_start = common + (doubled ? sizeof(pad_hand_double) / sizeof(*pad_hand_double) : pad->face_count);
      count = stick_start + 2 * pad->sticks;
      overlay_builtin_page(conf, page, names, width, height, count);
      for (i = 0; i < count; i++)
      {
         const struct pad_control *c = i < directions ? primary + i :
               i < common ? pad->center + (i - directions) :
               i < stick_start ? (doubled ? pad_hand_double : pad->face) + (i - common) :
               pad_sticks + (i - stick_start);
         const char *bind = c->bind;
         const char *art = c->shape;
         bool secondary = (pad->face == pad_ws || pad->face == pad_vb)
               && i >= common && i < common + directions;
         float size = phone || ((leverless || panel) && i >= common) ? bank_scale : 1.0f;
         float x = c->x * size, y = height - (pad->sticks ? 510 : 370) + c->y * size;
         float half_w = c->w;
         if (paddles && i >= common + 12)
            half_w = 84;
         if (pad->face == pad_racing && i < directions)
            y -= 395;
         if (hand)
         {
            float anchor = hand_left ? 435 : width - 435;
            if (i < directions)
            {
               size = analog ? 0.60f : 0.74f;
               x = (c->x - pad_dpad[0].x) * size - (analog ? 175 : 0);
               y = height - (analog ? 250 : 575) + c->y * size;
            }
            else if (i >= stick_start)
            {
               bool main_stick = analog && i < stick_start + 2;
               size = main_stick ? 1.02f : 0.84f;
               x = main_stick ? 0 : i < stick_start + 2 ? -175 : 175;
               y = height - (main_stick ? 575 : 250);
            }
            else
            {
               y = height - c->y;
               if (analog && doubled && i >= common)
               {
                  /* Same positions as the direction chords, plain actions. */
                  const struct pad_control *button = pad_hand + (i - common) % 4;
                  bind = button->bind;
                  art = button->shape;
               }
            }
            x += anchor;
         }
         else if (phone)
         {
            x += width / 2;
            y = height - (page ? 400 : 500) + c->y * size;
         }
         else if (leverless || panel)
         {
            x += width / 2;
            y = height - (page ? 400 : 500) + (i < common ? (page ? -295 : -385) : c->y * size);
            if (split && i >= common)
            {
               float offset = page ? 26 : 225;
               x += i < common + 4 ? -offset : offset;
               y += page ? 55 : 20;
            }
         }
         /* Negative face-cluster offsets anchor controls to the left edge. */
         else if (i >= common)
            x = x < 0 ? -x : width - x;
         else if (i >= directions)
         {
            x += width / 2;
            y = height - 94 + c->y;
         }
         /* Translate whole clusters without reversing their legends,
          * relative positions, shoulder buttons or direction bindings. */
         if (left_handed)
         {
            if (i < directions)
               x += width - 2 * pad_dpad[0].x;
            else if (i >= common && i < stick_start - 2)
               x -= width - (pad->face == pad_gba ? 450 : 470);
         }
         snprintf(key, sizeof(key), "overlay%u_desc%u", page, i);
         snprintf(value, sizeof(value), "%s,%.6f,%.6f,%s,%.6f,%.6f",
               bind, x / width, y / height,
               i < directions || secondary || (panel && i >= common + 4 && i < common + 8) ||
               (pad->face == pad_racing && i >= common + 2) || c->w >= 2 * c->h || (art && !strncmp(art, "label_", 6))
                  ? "rect" : "radial",
               half_w * size / width, c->h * size / height);
         config_set_string(conf, key, value);
         if (hand && !strcmp(bind, "overlay_next"))
         {
            snprintf(key, sizeof(key), "overlay%u_desc%u_next_target", page, i);
            config_set_string(conf, key, names[(page + 2) % pages]);
         }
         if (art)
         {
            const char *shape = art;
            if (colored && i >= common)
            {
               static const char *const caps[] = {
                  "circle/075bd4ff/073e98ff/4/s1", "circle/d51921ff/9c1018ff/4/s1",
                  "circle/ffbc0cff/d28607ff/4/s1", "circle/075bd4ff/073e98ff/4/s1"
               };
               shape = i < common + 4 ? "circle/f4f1eaff/b8b6b0ff/4/s2" :
                     caps[(i - common) % 4];
               snprintf(key, sizeof(key), "overlay%u_desc%u_press_depth", page, i);
               config_set_uint(conf, key, 8);
            }
            else if (paddles && i >= common + 12)
               shape = i == common + 12 ? "paddle-right/34343cff/9292a0ff/4"
                  : "paddle-left/34343cff/9292a0ff/4";
            else if (bike && c == pad_racing + 2)
               shape = "handlebar/282828ff/abcfffff/4";
            else if (bike && c == pad_racing + 5)
               shape = "label_THROTTLE/143b32ff/64f1bcff/4";
            snprintf(key, sizeof(key), "overlay%u_desc%u_overlay", page, i);
            if (i == stick_start + 3)
            {
               if (pad->face == pad_gc)
                  shape = "button_c/f6ce39ff/302810ff/4";
               else if (pad->face == pad_3ds)
                  shape = "button_c/aaaaaaff/282828ff/4";
            }
            snprintf(value, sizeof(value), "@shape/%s", shape);
            config_set_string(conf, key, value);
         }
         if (panel && i >= common)
         {
            unsigned part = i - common;
            if (part >= 8)
            {
               snprintf(key, sizeof(key), "overlay%u_desc%u_press_depth", page, i);
               config_set_uint(conf, key, 8);
               continue;
            }
            snprintf(key, sizeof(key), "overlay%u_desc%u_group", page, i);
            config_set_string(conf, key, pad_panel[part | 1].bind);
            if (!(part & 1))
               continue;
            snprintf(key, sizeof(key), "overlay%u_desc%u_axis", page, i);
            config_set_string(conf, key, part < 4 ? "horizontal" : "vertical_invert");
            snprintf(key, sizeof(key), "overlay%u_desc%u_movable", page, i);
            config_set_string(conf, key, "true");
            snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod", page, i);
            config_set_float(conf, key, 4.0f);
            snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod_exclusive", page, i);
            config_set_string(conf, key, "true");
            snprintf(key, sizeof(key), "overlay%u_desc%u_detents", page, i);
            config_set_uint(conf, key, part < 4 ? 12 : 10);
            if (part < 4)
            {
               snprintf(key, sizeof(key), "overlay%u_desc%u_rotation_range", page, i);
               config_set_uint(conf, key, 135);
            }
            else
            {
               snprintf(key, sizeof(key), "overlay%u_desc%u_fader", page, i);
               config_set_string(conf, key, "true");
               snprintf(key, sizeof(key), "overlay%u_desc%u_track_light", page, i);
               config_set_string(conf, key, "true");
               snprintf(key, sizeof(key), "overlay%u_desc%u_visual_scale_y", page, i);
               config_set_float(conf, key, 0.18f);
               if (part == 7)
               {
                  snprintf(key, sizeof(key), "overlay%u_desc%u_hold_position", page, i);
                  config_set_string(conf, key, "true");
               }
            }
            continue;
         }
         if (!strncmp(c->bind, "analog_", 7))
         {
            bool thumb = !strcmp(c->shape, "thumb");
            snprintf(key, sizeof(key), "overlay%u_desc%u_group", page, i);
            config_set_string(conf, key, c->bind);
            if (pad->face == pad_racing)
            {
               bool steering = !strcmp(c->bind, "analog_left");
               snprintf(key, sizeof(key), "overlay%u_desc%u_axis", page, i);
               config_set_string(conf, key, steering ? "horizontal" : "vertical_invert");
               if (thumb)
               {
                  snprintf(key, sizeof(key), "overlay%u_desc%u_reach_x", page, i);
                  config_set_float(conf, key, 0.0f);
                  continue;
               }
               snprintf(key, sizeof(key), "overlay%u_desc%u_movable", page, i);
               config_set_string(conf, key, "true");
               snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod", page, i);
               config_set_float(conf, key, 12.0f);
               snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod_exclusive", page, i);
               config_set_string(conf, key, "true");
               if (steering)
               {
                  /* Shorter thumb travel for motorcycle steering. */
                  snprintf(key, sizeof(key), "overlay%u_desc%u_saturate_pct", page, i);
                  config_set_float(conf, key, (bike ? 105.0f : 130.0f) / c->w);
                  snprintf(key, sizeof(key), "overlay%u_desc%u_rotation_range", page, i);
                  config_set_uint(conf, key, bike ? 35 : 125);
               }
               continue;
            }
            if (thumb)
            {
               snprintf(key, sizeof(key), "overlay%u_desc%u_movable", page, i);
               config_set_string(conf, key, "true");
               snprintf(key, sizeof(key), "overlay%u_desc%u_reach_x", page, i);
               config_set_float(conf, key, 1.75f);
               snprintf(key, sizeof(key), "overlay%u_desc%u_reach_y", page, i);
               config_set_float(conf, key, 1.75f);
               snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod", page, i);
               config_set_float(conf, key, 4.0f);
               snprintf(key, sizeof(key), "overlay%u_desc%u_range_mod_exclusive", page, i);
               config_set_string(conf, key, "true");
            }
            else
            {
               snprintf(key, sizeof(key), "overlay%u_desc%u_reach_x", page, i);
               config_set_uint(conf, key, 0);
            }
            snprintf(key, sizeof(key), "overlay%u_desc%u_saturate_pct", page, i);
            config_set_float(conf, key, thumb ? 1.75f : 1000000.0f);
         }
         if (i < directions || secondary)
         {
            unsigned part = secondary ? i - common : i;
            snprintf(key, sizeof(key), "overlay%u_desc%u_group", page, i);
            config_set_string(conf, key, secondary ? "dpad2" : "dpad");
            if (secondary && !part)
            {
               unsigned k;
               for (k = 1; k < directions; k++)
               {
                  snprintf(key, sizeof(key), "overlay%u_desc%u_%s", page, i, pad_dpad[k].bind);
                  config_set_string(conf, key, pad->face[k].bind);
               }
            }
            if (part)
            {
               snprintf(key, sizeof(key), "overlay%u_desc%u_reach_x", page, i);
               config_set_uint(conf, key, 0);
            }
         }
      }
   }
   return conf;
}
