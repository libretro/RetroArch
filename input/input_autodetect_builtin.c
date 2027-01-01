/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Ali Bouhlel
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#ifdef HAVE_CONFIG_H
#include "../config.h"
#endif

#include <retro_environment.h>

#include "../tasks/tasks_internal.h"
#include "input_driver.h"

#ifdef __QNX__
#include <screen/screen.h>
#endif

#ifdef WIIU
#include <wiiu/pad_strings.h>
#endif

#ifdef HAVE_OPENXR
#include "common/input_openxr.h"
#endif

#define DECL_BTN(btn, bind) "input_" #btn "_btn = " #bind "\n"
#define DECL_BTN_EX(btn, bind, name) "input_" #btn "_btn = " #bind "\ninput_" #btn "_btn_label = \"" name "\"\n"
#define DECL_AXIS(axis, bind) "input_" #axis "_axis = " #bind "\n"
#define DECL_AXIS_EX(axis, bind, name) "input_" #axis "_axis = " #bind "\ninput_" #axis "_axis_label = \"" name "\"\n"
#define DECL_MENU(btn) "input_menu_toggle_btn = " #btn "\n"
#define DECL_MENU_EX(btn, name) "input_menu_toggle_btn = " #btn "\ninput_menu_toggle_btn_label = \"" name "\"\n"
#define BUILTIN_PROFILE(text, name, vid, pid) {text, name, sizeof(text), vid, pid, INPUT_LAYOUT_NONE}
#define DECL_AUTOCONF_LAYOUT(layout, binds) \
   {binds, NULL, sizeof(binds), 0, 0, layout}
#define DECL_AUTOCONF_DEVICE(device, driver, binds) \
   BUILTIN_PROFILE("input_device = \"" device "\"\ninput_driver = \"" driver "\"\n" binds, device, 0, 0)
#define DECL_AUTOCONF_PID(pid, vid, driver, binds) \
   BUILTIN_PROFILE("input_product_id = " #pid "\ninput_vendor_id = " #vid "\ninput_driver = \"" driver "\"\n" binds, NULL, vid, pid)

/* Numbered south, east, west, north. RetroPad follows position
 * regardless of the letters printed on the controller. */
#define POSITIONAL_FACE_BINDS \
DECL_BTN(a, 1) \
DECL_BTN(b, 0) \
DECL_BTN(x, 3) \
DECL_BTN(y, 2)

/* DirectInput exposes both triggers as opposite halves of Z. */
#define DINPUT_XPAD_BINDS \
POSITIONAL_FACE_BINDS \
DECL_BTN(l, 4) \
DECL_BTN(r, 5) \
DECL_BTN(select, 6) \
DECL_BTN(start, 7) \
DECL_BTN(l3, 8) \
DECL_BTN(r3, 9) \
DECL_BTN(up, h0up) \
DECL_BTN(down, h0down) \
DECL_BTN(left, h0left) \
DECL_BTN(right, h0right) \
DECL_AXIS(l_x_plus, +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus, +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(l2, +2) \
DECL_AXIS(r2, -2) \
DECL_AXIS(r_x_plus, +3) \
DECL_AXIS(r_x_minus, -3) \
DECL_AXIS(r_y_plus, +4) \
DECL_AXIS(r_y_minus, -4)

#define LINUX_XPAD_BINDS \
POSITIONAL_FACE_BINDS \
DECL_BTN(l, 4) \
DECL_BTN(r, 5) \
DECL_BTN(select, 6) \
DECL_BTN(start, 7) \
DECL_MENU(8) \
DECL_BTN(l3, 9) \
DECL_BTN(r3, 10) \
DECL_AXIS(l_x_plus, +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus, +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(l2, +2) \
DECL_AXIS(r_x_plus, +3) \
DECL_AXIS(r_x_minus, -3) \
DECL_AXIS(r_y_plus, +4) \
DECL_AXIS(r_y_minus, -4) \
DECL_AXIS(r2, +5)

#define SDL2_DEFAULT_BINDS \
POSITIONAL_FACE_BINDS \
DECL_BTN(start, 6) \
DECL_BTN(select, 4) \
DECL_BTN(up, 11) \
DECL_BTN(down, 12) \
DECL_BTN(left, 13) \
DECL_BTN(right, 14) \
DECL_BTN(l, 9) \
DECL_BTN(r, 10) \
DECL_AXIS(l2, +4) \
DECL_AXIS(r2, +5) \
DECL_BTN(l3, 7) \
DECL_BTN(r3, 8) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)

#ifdef WEBOS
/* Switch Pro on webOS — working physical remap. */
#define SWITCH_PRO_SDL2_BINDS \
DECL_BTN(a, 0) \
DECL_BTN(b, 1) \
DECL_BTN(x, 2) \
DECL_BTN(y, 3) \
DECL_BTN(select, 9) \
DECL_BTN(start, 10) \
DECL_BTN(up, h0up) \
DECL_BTN(down, h0down) \
DECL_BTN(left, h0left) \
DECL_BTN(right, h0right) \
DECL_BTN(l, 5) \
DECL_BTN(r, 6) \
DECL_BTN(l2, 7) \
DECL_BTN(r2, 8) \
DECL_BTN(l3, 12) \
DECL_BTN(r3, 13) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3) \
DECL_MENU(11)
#endif

#define SDL3_DEFAULT_BINDS \
DECL_BTN_EX(a,           1, "Right Face Button")   /* SDL_GAMEPAD_BUTTON_EAST           */ \
DECL_BTN_EX(b,           0, "Bottom Face Button")  /* SDL_GAMEPAD_BUTTON_SOUTH          */ \
DECL_BTN_EX(x,           3, "Top Face Button")     /* SDL_GAMEPAD_BUTTON_NORTH          */ \
DECL_BTN_EX(y,           2, "Left Face Button")    /* SDL_GAMEPAD_BUTTON_WEST           */ \
DECL_BTN_EX(select,      4, "Back")                /* SDL_GAMEPAD_BUTTON_BACK           */ \
DECL_BTN_EX(start,       6, "Start")               /* SDL_GAMEPAD_BUTTON_START          */ \
DECL_BTN_EX(up,         11, "D-Pad Up")            /* SDL_GAMEPAD_BUTTON_DPAD_UP        */ \
DECL_BTN_EX(down,       12, "D-Pad Down")          /* SDL_GAMEPAD_BUTTON_DPAD_DOWN      */ \
DECL_BTN_EX(left,       13, "D-Pad Left")          /* SDL_GAMEPAD_BUTTON_DPAD_LEFT      */ \
DECL_BTN_EX(right,      14, "D-Pad Right")         /* SDL_GAMEPAD_BUTTON_DPAD_RIGHT     */ \
DECL_BTN_EX(l,           9, "Left Shoulder")       /* SDL_GAMEPAD_BUTTON_LEFT_SHOULDER  */ \
DECL_BTN_EX(r,          10, "Right Shoulder")      /* SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER */ \
DECL_AXIS_EX(l2,        +4, "Left Trigger")        /* SDL_GAMEPAD_AXIS_LEFT_TRIGGER     */ \
DECL_AXIS_EX(r2,        +5, "Right Trigger")       /* SDL_GAMEPAD_AXIS_RIGHT_TRIGGER    */ \
DECL_BTN_EX(l3,          7, "Left Stick")          /* SDL_GAMEPAD_BUTTON_LEFT_STICK     */ \
DECL_BTN_EX(r3,          8, "Right Stick")         /* SDL_GAMEPAD_BUTTON_RIGHT_STICK    */ \
DECL_AXIS_EX(l_x_plus,  +0, "Left Thumbstick X+")  /* SDL_GAMEPAD_AXIS_LEFTX            */ \
DECL_AXIS_EX(l_x_minus, -0, "Left Thumbstick X-")  /* SDL_GAMEPAD_AXIS_LEFTX            */ \
DECL_AXIS_EX(l_y_plus,  +1, "Left Thumbstick Y+")  /* SDL_GAMEPAD_AXIS_LEFTY            */ \
DECL_AXIS_EX(l_y_minus, -1, "Left Thumbstick Y-")  /* SDL_GAMEPAD_AXIS_LEFTY            */ \
DECL_AXIS_EX(r_x_plus,  +2, "Right Thumbstick X+") /* SDL_GAMEPAD_AXIS_RIGHTX           */ \
DECL_AXIS_EX(r_x_minus, -2, "Right Thumbstick X-") /* SDL_GAMEPAD_AXIS_RIGHTX           */ \
DECL_AXIS_EX(r_y_plus,  +3, "Right Thumbstick Y+") /* SDL_GAMEPAD_AXIS_RIGHTY           */ \
DECL_AXIS_EX(r_y_minus, -3, "Right Thumbstick Y-") /* SDL_GAMEPAD_AXIS_RIGHTY           */ \
DECL_MENU_EX(5, "Guide")                           /* SDL_GAMEPAD_BUTTON_GUIDE          */

/* The HID DualShock 3 decoder uses the same pressure order as SDL3.
 * A PS3 controller under SDL's own driver for it (SDL_JOYSTICK_HIDAPI_PS3)
 * reports how hard ten of its buttons are pressed, on axes after the
 * gamepad's six, in the order SDL lists the buttons: the four face
 * buttons, the shoulders, the D-Pad. Each is bound beside its button:
 * the button says pressed, the axis says how hard. Without that
 * driver the pad has six axes and these read nothing. */
#define PS3_PRESSURE_BINDS \
DECL_AXIS(b,     +6)  /* Cross    */ \
DECL_AXIS(a,     +7)  /* Circle   */ \
DECL_AXIS(y,     +8)  /* Square   */ \
DECL_AXIS(x,     +9)  /* Triangle */ \
DECL_AXIS(l,     +10) /* L1       */ \
DECL_AXIS(r,     +11) /* R1       */ \
DECL_AXIS(up,    +12) \
DECL_AXIS(down,  +13) \
DECL_AXIS(left,  +14) \
DECL_AXIS(right, +15)

#define SDL3_PS3_BINDS SDL3_DEFAULT_BINDS PS3_PRESSURE_BINDS

#if defined(DINGUX) && defined(HAVE_SDL_DINGUX)
#define DINGUX_SDL_DEFAULT_BINDS \
DECL_BTN_EX(a,           8, "A") \
DECL_BTN_EX(b,           0, "B") \
DECL_BTN_EX(x,           9, "X") \
DECL_BTN_EX(y,           1, "Y") \
DECL_BTN_EX(start,       3, "Start") \
DECL_BTN_EX(select,      2, "Select") \
DECL_BTN_EX(up,          4, "D-Pad Up") \
DECL_BTN_EX(down,        5, "D-Pad Down") \
DECL_BTN_EX(left,        6, "D-Pad Left") \
DECL_BTN_EX(right,       7, "D-Pad Right") \
DECL_BTN_EX(l,          10, "L") \
DECL_BTN_EX(r,          11, "R") \
DECL_BTN_EX(l2,         12, "L2") \
DECL_BTN_EX(r2,         13, "R2") \
DECL_BTN_EX(l3,         14, "L3") \
DECL_BTN_EX(r3,         15, "R3") \
DECL_AXIS_EX(l_x_plus,  +0, "L-Stick right") \
DECL_AXIS_EX(l_x_minus, -0, "L-Stick left") \
DECL_AXIS_EX(l_y_plus,  +1, "L-Stick down") \
DECL_AXIS_EX(l_y_minus, -1, "L-Stick up") \
DECL_AXIS_EX(r_x_plus,  +2, "R-Stick right") \
DECL_AXIS_EX(r_x_minus, -2, "R-Stick left") \
DECL_AXIS_EX(r_y_plus,  +3, "R-Stick down") \
DECL_AXIS_EX(r_y_minus, -3, "R-Stick up")
#endif

#if defined(ANDROID)
#define ANDROID_DEFAULT_BINDS \
DECL_BTN(a, 97) \
DECL_BTN(b, 96) \
DECL_BTN(x, 100) \
DECL_BTN(y, 99) \
DECL_BTN(start, 108) \
DECL_BTN(select, 109) \
DECL_BTN(up, h0up) \
DECL_BTN(down, h0down) \
DECL_BTN(left, h0left) \
DECL_BTN(right, h0right) \
DECL_BTN(l, 102) \
DECL_BTN(r, 103) \
DECL_BTN(l2, 104) \
DECL_BTN(r2, 105) \
DECL_BTN(l3, 106) \
DECL_BTN(r3, 107) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)

#define XPERIA_PLAY_DEFAULT_BINDS \
DECL_BTN_EX(a, 4, "Circle") \
DECL_BTN_EX(b, 23, "Cross") \
DECL_BTN_EX(x, 100, "Triangle") \
DECL_BTN_EX(y, 99, "Square") \
DECL_BTN_EX(start, 108, "Start") \
DECL_BTN_EX(select, 109, "Select") \
DECL_BTN_EX(up, 19, "D-Pad Up") \
DECL_BTN_EX(down, 20, "D-Pad Down") \
DECL_BTN_EX(left, 21, "D-Pad Left") \
DECL_BTN_EX(right, 22, "D-Pad Right") \
DECL_BTN_EX(l, 102, "L") \
DECL_BTN_EX(r, 103, "R") \
DECL_BTN_EX(menu_toggle, 82, "Menu") \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  -1) \
DECL_AXIS(l_y_minus, +1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  -3) \
DECL_AXIS(r_y_minus, +3)
#endif

#ifdef __QNX__
#define QNX_DUALSHOCK_BINDS \
DECL_BTN(a, 3) \
DECL_BTN(b, 2 ) \
DECL_BTN(x, 4 ) \
DECL_BTN(y, 1 ) \
DECL_BTN(start, 10) \
DECL_BTN(select, 9 ) \
DECL_MENU(13) \
DECL_BTN(up, 16 ) \
DECL_BTN(down, 17) \
DECL_BTN(left, 18 ) \
DECL_BTN(right, 19 ) \
DECL_BTN(l, 5 ) \
DECL_BTN(r, 6 ) \
DECL_BTN(l2, 7 ) \
DECL_BTN(r2, 8 ) \
DECL_BTN(l3, 11 ) \
DECL_BTN(r3, 12 ) \
DECL_BTN(enable_hotkey, 0) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)
#endif

#define PSPINPUT_DEFAULT_BINDS \
DECL_BTN_EX(a, 8, "Circle") \
DECL_BTN_EX(b, 0, "Cross") \
DECL_BTN_EX(x, 9, "Triangle") \
DECL_BTN_EX(y, 1, "Square") \
DECL_BTN_EX(start, 3, "Start") \
DECL_BTN_EX(select, 2, "Select") \
DECL_BTN_EX(up, 4, "D-Pad up") \
DECL_BTN_EX(down, 5, "D-Pad down") \
DECL_BTN_EX(left, 6, "D-Pad left") \
DECL_BTN_EX(right, 7, "D-Pad right") \
DECL_BTN_EX(l, 10, "L1") \
DECL_BTN_EX(r, 11, "R1") \
DECL_BTN_EX(l2, 12, "L2") \
DECL_BTN_EX(r2, 13, "R2") \
DECL_BTN_EX(l3, 14, "L3") \
DECL_BTN_EX(r3, 15, "R3") \
DECL_AXIS_EX(l_x_plus,  +0, "L-Stick right") \
DECL_AXIS_EX(l_x_minus, -0, "L-Stick left") \
DECL_AXIS_EX(l_y_plus,  +1, "L-Stick down") \
DECL_AXIS_EX(l_y_minus, -1, "L-Stick up") \
DECL_AXIS_EX(r_x_plus,  +2, "R-Stick right") \
DECL_AXIS_EX(r_x_minus, -2, "R-Stick left") \
DECL_AXIS_EX(r_y_plus,  +3, "R-Stick down") \
DECL_AXIS_EX(r_y_minus, -3, "R-Stick up")

#define PS2INPUT_DEFAULT_BINDS \
DECL_BTN_EX(a, 8, "Circle") \
DECL_BTN_EX(b, 0, "Cross") \
DECL_BTN_EX(x, 9, "Triangle") \
DECL_BTN_EX(y, 1, "Square") \
DECL_BTN_EX(start, 3, "Start") \
DECL_BTN_EX(select, 2, "Select") \
DECL_BTN_EX(up, 4, "D-Pad up") \
DECL_BTN_EX(down, 5, "D-Pad down") \
DECL_BTN_EX(left, 6, "D-Pad left") \
DECL_BTN_EX(right, 7, "D-Pad right") \
DECL_BTN_EX(l, 10, "L1") \
DECL_BTN_EX(r, 11, "R1") \
DECL_BTN_EX(l2, 12, "L2") \
DECL_BTN_EX(r2, 13, "R2") \
DECL_BTN_EX(l3, 14, "L3") \
DECL_BTN_EX(r3, 15, "R3") \
DECL_AXIS_EX(l_x_plus,  +0, "L-Stick right") \
DECL_AXIS_EX(l_x_minus, -0, "L-Stick left") \
DECL_AXIS_EX(l_y_plus,  +1, "L-Stick down") \
DECL_AXIS_EX(l_y_minus, -1, "L-Stick up") \
DECL_AXIS_EX(r_x_plus,  +2, "R-Stick right") \
DECL_AXIS_EX(r_x_minus, -2, "R-Stick left") \
DECL_AXIS_EX(r_y_plus,  +3, "R-Stick down") \
DECL_AXIS_EX(r_y_minus, -3, "R-Stick up")

#define CTRINPUT_DEFAULT_BINDS \
DECL_BTN_EX(a,           8, "A") \
DECL_BTN_EX(b,           0, "B") \
DECL_BTN_EX(x,           9, "X") \
DECL_BTN_EX(y,           1, "Y") \
DECL_BTN_EX(start,       3, "Start") \
DECL_BTN_EX(select,      2, "Select") \
DECL_BTN_EX(up,          4, "D-Pad Up") \
DECL_BTN_EX(down,        5, "D-Pad Down") \
DECL_BTN_EX(left,        6, "D-Pad Left") \
DECL_BTN_EX(right,       7, "D-Pad Right") \
DECL_BTN_EX(l,          10, "L") \
DECL_BTN_EX(r,          11, "R") \
DECL_BTN_EX(l2,         12, "ZL") \
DECL_BTN_EX(r2,         13, "ZR") \
DECL_AXIS_EX(l_x_plus,  +0, "Circle Pad Right") \
DECL_AXIS_EX(l_x_minus, -0, "Circle Pad Left") \
DECL_AXIS_EX(l_y_plus,  +1, "Circle Pad Down") \
DECL_AXIS_EX(l_y_minus, -1, "Circle Pad Up") \
DECL_AXIS_EX(r_x_plus,  +2, "C Stick Right") \
DECL_AXIS_EX(r_x_minus, -2, "C Stick Left") \
DECL_AXIS_EX(r_y_plus,  +3, "C Stick Down") \
DECL_AXIS_EX(r_y_minus, -3, "C Stick Up")

#ifdef WIIU

#define WIIUINPUT_GAMECUBE_DEFAULT_BINDS \
DECL_BTN_EX(a,      8, "A") \
DECL_BTN_EX(b,      0, "B") \
DECL_BTN_EX(x,      9, "X") \
DECL_BTN_EX(y,      1, "Y") \
DECL_BTN_EX(left,   6, "D-Pad Left") \
DECL_BTN_EX(right,  7, "D-Pad Right") \
DECL_BTN_EX(down,   5, "D-Pad Down") \
DECL_BTN_EX(up,     4, "D-Pad Up") \
DECL_BTN_EX(start,  3, "Start/Pause") \
DECL_BTN_EX(select, 2, "Z") \
DECL_BTN_EX(r,      10, "R Trigger") \
DECL_BTN_EX(l,      11, "L Trigger") \
DECL_AXIS_EX(l_x_plus,  +0, "Analog right") \
DECL_AXIS_EX(l_x_minus, -0, "Analog left") \
DECL_AXIS_EX(l_y_plus,  +1, "Analog up") \
DECL_AXIS_EX(l_y_minus, -1, "Analog down") \
DECL_AXIS_EX(r_x_plus,  +2, "C-stick right") \
DECL_AXIS_EX(r_x_minus, -2, "C-stick left") \
DECL_AXIS_EX(r_y_plus,  +3, "C-stick up") \
DECL_AXIS_EX(r_y_minus, -3, "C-stick down")

#define WIIUINPUT_WAVEBIRD_DEFAULT_BINDS \
DECL_BTN_EX(a,      8, "A") \
DECL_BTN_EX(b,      0, "B") \
DECL_BTN_EX(x,      9, "X") \
DECL_BTN_EX(y,      1, "Y") \
DECL_BTN_EX(left,   6, "D-Pad Left") \
DECL_BTN_EX(right,  7, "D-Pad Right") \
DECL_BTN_EX(down,   5, "D-Pad Down") \
DECL_BTN_EX(up,     4, "D-Pad Up") \
DECL_BTN_EX(start,  3, "Start/Pause") \
DECL_BTN_EX(select, 2, "Z") \
DECL_BTN_EX(r,      10, "R Trigger") \
DECL_BTN_EX(l,      11, "L Trigger") \
DECL_AXIS_EX(l_x_plus,  +0, "Analog right") \
DECL_AXIS_EX(l_x_minus, -0, "Analog left") \
DECL_AXIS_EX(l_y_plus,  +1, "Analog up") \
DECL_AXIS_EX(l_y_minus, -1, "Analog down") \
DECL_AXIS_EX(r_x_plus,  +2, "C-stick right") \
DECL_AXIS_EX(r_x_minus, -2, "C-stick left") \
DECL_AXIS_EX(r_y_plus,  +3, "C-stick up") \
DECL_AXIS_EX(r_y_minus, -3, "C-stick down")

#define WIIUINPUT_DS3_DEFAULT_BINDS \
DECL_BTN_EX(menu_toggle, 16, "Playstation") \
DECL_BTN_EX(select, 2, "Select") \
DECL_BTN_EX(start,  3, "Start") \
DECL_BTN_EX(a, 8, "Circle") \
DECL_BTN_EX(y, 1, "Triangle") \
DECL_BTN_EX(b, 0, "Cross") \
DECL_BTN_EX(x, 9, "Square") \
DECL_BTN_EX(r, 11, "R1") \
DECL_BTN_EX(l, 10, "L1") \
DECL_BTN_EX(r2, 13, "R2") \
DECL_BTN_EX(l2, 12, "L2") \
DECL_BTN_EX(up, 4, "D-Pad Up") \
DECL_BTN_EX(down, 5, "D-Pad Down") \
DECL_BTN_EX(left, 6, "D-Pad left") \
DECL_BTN_EX(right, 7, "D-Pad Right") \
DECL_BTN_EX(r3, 15, "R3") \
DECL_BTN_EX(l3, 14, "L3") \
DECL_AXIS_EX(l_x_plus,  +0, "L Analog right") \
DECL_AXIS_EX(l_x_minus, -0, "L Analog left") \
DECL_AXIS_EX(l_y_plus,  +1, "L Analog up") \
DECL_AXIS_EX(l_y_minus, -1, "L Analog down") \
DECL_AXIS_EX(r_x_plus,  +2, "R Analog right") \
DECL_AXIS_EX(r_x_minus, -2, "R Analog left") \
DECL_AXIS_EX(r_y_plus,  +3, "R Analog up") \
DECL_AXIS_EX(r_y_minus, -3, "R Analog down")

#define WIIUINPUT_GAMEPAD_DEFAULT_BINDS \
DECL_BTN_EX(menu_toggle,  1, "Home") \
DECL_BTN_EX(select,       2, "-") \
DECL_BTN_EX(start,        3, "+") \
DECL_BTN_EX(r,            4, "R") \
DECL_BTN_EX(l,            5, "L") \
DECL_BTN_EX(r2,           6, "ZR") \
DECL_BTN_EX(l2,           7, "ZL") \
DECL_BTN_EX(down,         8, "D-Pad Down") \
DECL_BTN_EX(up,           9, "D-Pad Up") \
DECL_BTN_EX(right,       10, "D-Pad Right") \
DECL_BTN_EX(left,        11, "D-Pad Left") \
DECL_BTN_EX(y,           12, "Y") \
DECL_BTN_EX(x,           13, "X") \
DECL_BTN_EX(b,           14, "B") \
DECL_BTN_EX(a,           15, "A") \
DECL_BTN_EX(r3,          17, "Right Thumb") \
DECL_BTN_EX(l3,          18, "Left Thumb") \
DECL_AXIS_EX(l_x_plus,   +0, "L-Stick right") \
DECL_AXIS_EX(l_x_minus,  -0, "L-Stick left") \
DECL_AXIS_EX(l_y_minus,  +1, "L-Stick up") \
DECL_AXIS_EX(l_y_plus,   -1, "L-Stick down") \
DECL_AXIS_EX(r_x_plus,   +2, "R-Stick right") \
DECL_AXIS_EX(r_x_minus,  -2, "R-Stick left") \
DECL_AXIS_EX(r_y_minus,  +3, "R-Stick up") \
DECL_AXIS_EX(r_y_plus,   -3, "R-Stick down")

#define WIIUINPUT_PRO_CONTROLLER_DEFAULT_BINDS \
DECL_BTN_EX(up,           0, "D-Pad Up") \
DECL_BTN_EX(left,         1, "D-Pad Left") \
DECL_BTN_EX(r2,           2, "ZR") \
DECL_BTN_EX(x,            3, "X") \
DECL_BTN_EX(a,            4, "A") \
DECL_BTN_EX(y,            5, "Y") \
DECL_BTN_EX(b,            6, "B") \
DECL_BTN_EX(l2,           7, "ZL") \
DECL_BTN_EX(r,            9, "R") \
DECL_BTN_EX(start,       10, "+") \
DECL_BTN_EX(menu_toggle, 11, "Home") \
DECL_BTN_EX(select,      12, "-") \
DECL_BTN_EX(l,           13, "L") \
DECL_BTN_EX(down,        14, "D-Pad Down") \
DECL_BTN_EX(right,       15, "D-Pad Right") \
DECL_BTN_EX(r3,          16, "Right Thumb") \
DECL_BTN_EX(l3,          17, "Left Thumb") \
DECL_AXIS_EX(l_x_plus,   +0, "L-Stick right") \
DECL_AXIS_EX(l_x_minus,  -0, "L-Stick left") \
DECL_AXIS_EX(l_y_minus,  +1, "L-Stick up") \
DECL_AXIS_EX(l_y_plus,   -1, "L-Stick down") \
DECL_AXIS_EX(r_x_plus,   +2, "R-Stick right") \
DECL_AXIS_EX(r_x_minus,  -2, "R-Stick left") \
DECL_AXIS_EX(r_y_minus,  +3, "R-Stick up") \
DECL_AXIS_EX(r_y_plus,   -3, "R-Stick down")

#define WIIUINPUT_CLASSIC_CONTROLLER_DEFAULT_BINDS \
DECL_BTN_EX(up,           0, "D-Pad Up") \
DECL_BTN_EX(left,         1, "D-Pad Left") \
DECL_BTN_EX(r2,           2, "ZR") \
DECL_BTN_EX(x,            3, "X") \
DECL_BTN_EX(a,            4, "A") \
DECL_BTN_EX(y,            5, "Y") \
DECL_BTN_EX(b,            6, "B") \
DECL_BTN_EX(l2,           7, "ZL") \
DECL_BTN_EX(r,            9, "R") \
DECL_BTN_EX(start,       10, "+") \
DECL_BTN_EX(menu_toggle, 11, "Home") \
DECL_BTN_EX(select,      12, "-") \
DECL_BTN_EX(l,           13, "L") \
DECL_BTN_EX(down,        14, "D-Pad Down") \
DECL_BTN_EX(right,       15, "D-Pad Right") \
DECL_AXIS_EX(l_x_plus,   +0, "L-Stick right") \
DECL_AXIS_EX(l_x_minus,  -0, "L-Stick left") \
DECL_AXIS_EX(l_y_minus,  +1, "L-Stick up") \
DECL_AXIS_EX(l_y_plus,   -1, "L-Stick down") \
DECL_AXIS_EX(r_x_plus,   +2, "R-Stick right") \
DECL_AXIS_EX(r_x_minus,  -2, "R-Stick left") \
DECL_AXIS_EX(r_y_minus,  +3, "R-Stick up") \
DECL_AXIS_EX(r_y_plus,   -3, "R-Stick down")

#define WIIUINPUT_WIIMOTE_DEFAULT_BINDS \
DECL_BTN_EX(down,         0, "D-Pad Left") \
DECL_BTN_EX(up,           1, "D-Pad Right") \
DECL_BTN_EX(right,        2, "D-Pad Down") \
DECL_BTN_EX(left,         3, "D-Pad Up") \
DECL_BTN_EX(start,        4, "+") \
DECL_BTN_EX(a,            8, "2") \
DECL_BTN_EX(b,            9, "1") \
DECL_BTN_EX(x,           10, "B") \
DECL_BTN_EX(y,           11, "A") \
DECL_BTN_EX(select,      12, "-") \
DECL_BTN_EX(l,           13, "Z") \
DECL_BTN_EX(r,           14, "C") \
DECL_BTN_EX(menu_toggle, 15, "Home")

#define WIIUINPUT_NUNCHUK_DEFAULT_BINDS \
DECL_BTN_EX(left,         0, "D-Pad Left") \
DECL_BTN_EX(right,        1, "D-Pad Right") \
DECL_BTN_EX(down,         2, "D-Pad Down") \
DECL_BTN_EX(up,           3, "D-Pad Up") \
DECL_BTN_EX(start,        4, "+") \
DECL_BTN_EX(y,            8, "2") \
DECL_BTN_EX(x,            9, "1") \
DECL_BTN_EX(b,           10, "B") \
DECL_BTN_EX(a,           11, "A") \
DECL_BTN_EX(select,      12, "-") \
DECL_BTN_EX(l,           13, "Z") \
DECL_BTN_EX(r,           14, "C") \
DECL_BTN_EX(menu_toggle, 15, "Home") \
DECL_AXIS_EX(l_x_plus,   +0, "Stick Right") \
DECL_AXIS_EX(l_x_minus,  -0, "Stick Left") \
DECL_AXIS_EX(l_y_minus,  +1, "Stick Up") \
DECL_AXIS_EX(l_y_plus,   -1, "Stick Down") \

#endif

#define GXINPUT_GAMECUBE_DEFAULT_BINDS \
DECL_BTN(a, 0) \
DECL_BTN(b, 1) \
DECL_BTN(x, 2) \
DECL_BTN(y, 3) \
DECL_BTN(start, 4) \
DECL_BTN(select, 6) \
DECL_BTN(up, 9) \
DECL_BTN(down, 10) \
DECL_BTN(left, 11) \
DECL_BTN(right, 12) \
DECL_BTN(l, 7) \
DECL_BTN(r, 8) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)

#define GXINPUT_WIIMOTE_DEFAULT_BINDS \
DECL_BTN_EX(a, 31, "2") \
DECL_BTN_EX(b, 30, "1") \
DECL_BTN_EX(x, 29, "B") \
DECL_BTN_EX(y, 28, "A") \
DECL_BTN_EX(start, 32, "+") \
DECL_BTN_EX(select, 33, "-") \
DECL_BTN_EX(menu_toggle, 34, "Home") \
DECL_BTN_EX(up, 35, "D-Pad Up") \
DECL_BTN_EX(down, 36, "D-Pad Down") \
DECL_BTN_EX(left, 37, "D-Pad Left") \
DECL_BTN_EX(right, 38, "D-Pad right")

#define GXINPUT_NUNCHUK_DEFAULT_BINDS \
DECL_BTN_EX(a, 28, "A") \
DECL_BTN_EX(b, 29, "B") \
DECL_BTN_EX(x, 30, "1") \
DECL_BTN_EX(y, 31, "2") \
DECL_BTN_EX(start, 32, "+") \
DECL_BTN_EX(select, 33, "-") \
DECL_BTN_EX(menu_toggle, 34, "Home") \
DECL_BTN_EX(up, 35, "D-Pad Up" ) \
DECL_BTN_EX(down, 36, "D-Pad Down") \
DECL_BTN_EX(left, 37, "D-Pad Left") \
DECL_BTN_EX(right, 38, "D-Pad right") \
DECL_BTN_EX(l, 39, "Z") \
DECL_BTN_EX(r, 40, "C") \
DECL_AXIS_EX(l_x_plus,  +0, "Stick Right") \
DECL_AXIS_EX(l_x_minus, -0, "Stick Left") \
DECL_AXIS_EX(l_y_plus,  +1, "Stick Down") \
DECL_AXIS_EX(l_y_minus, -1, "Stick Up")

#define GXINPUT_CLASSIC_DEFAULT_BINDS \
DECL_BTN_EX(a, 13, "A") \
DECL_BTN_EX(b, 14, "B") \
DECL_BTN_EX(x, 15, "X") \
DECL_BTN_EX(y, 16, "Y") \
DECL_BTN_EX(start, 17, "+") \
DECL_BTN_EX(select, 18, "-") \
DECL_BTN_EX(menu_toggle, 19, "Home") \
DECL_BTN_EX(up, 24, "D-Pad Up") \
DECL_BTN_EX(down, 25, "D-Pad Down") \
DECL_BTN_EX(left, 26, "D-Pad left") \
DECL_BTN_EX(right, 27, "D-Pad right") \
DECL_BTN_EX(l, 20, "L") \
DECL_BTN_EX(r, 21, "R") \
DECL_BTN_EX(l2, 22, "ZL") \
DECL_BTN_EX(r2, 23, "ZR") \
DECL_AXIS_EX(l_x_plus,   +0, "L-Stick Right") \
DECL_AXIS_EX(l_x_minus,  -0, "L-Stick Left") \
DECL_AXIS_EX(l_y_plus,  +1, "L-Stick Down") \
DECL_AXIS_EX(l_y_minus,   -1, "L-Stick Up") \
DECL_AXIS_EX(r_x_plus,   +2, "R-Stick Right") \
DECL_AXIS_EX(r_x_minus,  -2, "R-Stick Left") \
DECL_AXIS_EX(r_y_plus,  +3, "R-Stick Down") \
DECL_AXIS_EX(r_y_minus,   -3, "R-Stick Up")

/* Frets as on the guitars with face buttons in their colours. */
#define GXINPUT_GUITAR_DEFAULT_BINDS \
DECL_BTN_EX(b, 13, "Green") \
DECL_BTN_EX(a, 14, "Red") \
DECL_BTN_EX(x, 15, "Yellow") \
DECL_BTN_EX(y, 16, "Blue") \
DECL_BTN_EX(l, 22, "Orange") \
DECL_BTN_EX(start, 17, "+") \
DECL_BTN_EX(select, 18, "-") \
DECL_BTN_EX(menu_toggle, 34, "Home") \
DECL_BTN_EX(up, 24, "Strum Up") \
DECL_BTN_EX(down, 25, "Strum Down") \
DECL_AXIS_EX(l_x_plus,  +0, "Stick Right") \
DECL_AXIS_EX(l_x_minus, -0, "Stick Left") \
DECL_AXIS_EX(l_y_plus,  +1, "Stick Down") \
DECL_AXIS_EX(l_y_minus, -1, "Stick Up") \
DECL_AXIS_EX(r_x_plus,  +2, "Whammy Bar")

#define PS3INPUT_DEFAULT_BINDS \
DECL_BTN(a, 8) \
DECL_BTN(b, 0) \
DECL_BTN(x, 9) \
DECL_BTN(y, 1) \
DECL_BTN(start, 3) \
DECL_BTN(select, 2) \
DECL_BTN(up, 4) \
DECL_BTN(down, 5) \
DECL_BTN(left, 6) \
DECL_BTN(right, 7) \
DECL_BTN(l, 10) \
DECL_BTN(r, 11) \
DECL_BTN(l3, 14) \
DECL_BTN(r3, 15) \
DECL_BTN(l2, 12) \
DECL_BTN(r2, 13) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)

#ifndef _XBOX
#define XINPUT_DEFAULT_BINDS \
POSITIONAL_FACE_BINDS \
DECL_BTN(start, 6) \
DECL_BTN(select, 7) \
DECL_BTN(up, h0up) \
DECL_BTN(down, h0down) \
DECL_BTN(left, h0left) \
DECL_BTN(right, h0right) \
DECL_BTN(l, 4) \
DECL_BTN(r, 5) \
DECL_BTN(l3, 8) \
DECL_BTN(r3, 9) \
DECL_MENU(10) \
DECL_AXIS(l2, +4) \
DECL_AXIS(r2, +5) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  -1) \
DECL_AXIS(l_y_minus, +1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  -3) \
DECL_AXIS(r_y_minus, +3)
#else
#define XINPUT_DEFAULT_BINDS \
DECL_BTN(a, 8) \
DECL_BTN(b, 0) \
DECL_BTN(x, 9) \
DECL_BTN(y, 1) \
DECL_BTN(start, 3) \
DECL_BTN(select, 2) \
DECL_BTN(up, h0up) \
DECL_BTN(down, h0down) \
DECL_BTN(left, h0left) \
DECL_BTN(right, h0right) \
DECL_BTN(l, 10) \
DECL_BTN(r, 11) \
DECL_BTN(l3, 14) \
DECL_BTN(r3, 15) \
DECL_BTN(l2, 12) \
DECL_BTN(r2, 13) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  -1) \
DECL_AXIS(l_y_minus, +1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  -3) \
DECL_AXIS(r_y_minus, +3)
#endif

#define SWITCH_DEFAULT_BINDS \
DECL_BTN_EX(a, 0, "A") \
DECL_BTN_EX(b, 1, "B") \
DECL_BTN_EX(x, 2, "X") \
DECL_BTN_EX(y, 3, "Y") \
DECL_BTN_EX(start, 10, "Plus") \
DECL_BTN_EX(select, 11, "Minus") \
DECL_BTN_EX(up, 13, "D-Pad up") \
DECL_BTN_EX(down, 15, "D-Pad down") \
DECL_BTN_EX(left, 12, "D-Pad left") \
DECL_BTN_EX(right, 14, "D-Pad right") \
DECL_BTN_EX(l, 6, "L") \
DECL_BTN_EX(r, 7, "R") \
DECL_BTN_EX(l2, 8, "ZL") \
DECL_BTN_EX(r2, 9, "ZR") \
DECL_BTN_EX(l3, 4, "L3") \
DECL_BTN_EX(r3, 5, "R3") \
DECL_AXIS_EX(l_x_plus,  +0, "L-Stick right") \
DECL_AXIS_EX(l_x_minus, -0, "L-Stick left") \
DECL_AXIS_EX(l_y_plus,  +1, "L-Stick down") \
DECL_AXIS_EX(l_y_minus, -1, "L-Stick up") \
DECL_AXIS_EX(r_x_plus,  +2, "R-Stick right") \
DECL_AXIS_EX(r_x_minus, -2, "R-Stick left") \
DECL_AXIS_EX(r_y_plus,  +3, "R-Stick down") \
DECL_AXIS_EX(r_y_minus, -3, "R-Stick up")

#define EMSCRIPTEN_DEFAULT_BINDS \
POSITIONAL_FACE_BINDS \
DECL_BTN(start, 9) \
DECL_BTN(select, 8) \
DECL_BTN(up, 12) \
DECL_BTN(down, 13) \
DECL_BTN(left, 14) \
DECL_BTN(right, 15) \
DECL_BTN(l, 4) \
DECL_BTN(r, 5) \
DECL_BTN(l2, 6) \
DECL_BTN(r2, 7) \
DECL_BTN(l3, 10) \
DECL_BTN(r3, 11) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)

#ifdef HAVE_OPENXR
/* The headset's controllers (input_openxr.c): the RetroPad's ids as
 * buttons, the menu button as 16 with Menu Toggle on it, the sticks as
 * axes 0 to 3 with Y down, L2 and R2 as axes 4 and 5. */
#define OPENXR_DEFAULT_BINDS \
DECL_BTN(b, 0) \
DECL_BTN(y, 1) \
DECL_BTN(select, 2) \
DECL_BTN(start, 3) \
DECL_BTN(up, 4) \
DECL_BTN(down, 5) \
DECL_BTN(left, 6) \
DECL_BTN(right, 7) \
DECL_BTN(a, 8) \
DECL_BTN(x, 9) \
DECL_BTN(l, 10) \
DECL_BTN(r, 11) \
DECL_BTN(l2, 12) \
DECL_BTN(r2, 13) \
DECL_BTN(l3, 14) \
DECL_BTN(r3, 15) \
DECL_MENU_EX(16, "Menu") \
DECL_AXIS(l2, +4) \
DECL_AXIS(r2, +5) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)
#endif

#define MFI_DEFAULT_BINDS \
DECL_BTN(a, 8) \
DECL_BTN(b, 0) \
DECL_BTN(x, 9) \
DECL_BTN(y, 1) \
DECL_BTN(up, 4) \
DECL_BTN(down, 5) \
DECL_BTN(left, 6) \
DECL_BTN(right, 7) \
DECL_BTN(l, 10) \
DECL_BTN(r, 11) \
DECL_BTN(start, 3) \
DECL_BTN(select, 2) \
DECL_BTN(l3, 14) \
DECL_BTN(r3, 15) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  -1) \
DECL_AXIS(l_y_minus, +1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  -3) \
DECL_AXIS(r_y_minus, +3) \
DECL_AXIS(l2, +4) \
DECL_AXIS(r2, +5)

#ifdef HAVE_HID
/* The hid joypad driver's 8BitDo pads, numbered as their reports number
 * them (input/connect/connect_8bitdo.c), for the ones with no profile
 * of their own */
#define HID_8BITDO_BINDS \
DECL_BTN(a, 0) \
DECL_BTN(b, 1) \
DECL_BTN(x, 3) \
DECL_BTN(y, 4) \
DECL_BTN(l, 6) \
DECL_BTN(r, 7) \
DECL_BTN(l2, 8) \
DECL_BTN(r2, 9) \
DECL_BTN(select, 10) \
DECL_BTN(start, 11) \
DECL_BTN(l3, 13) \
DECL_BTN(r3, 14) \
DECL_BTN(up, h0up) \
DECL_BTN(down, h0down) \
DECL_BTN(left, h0left) \
DECL_BTN(right, h0right) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +4) \
DECL_AXIS(r_x_minus, -4) \
DECL_AXIS(r_y_plus,  +5) \
DECL_AXIS(r_y_minus, -5)

/* The hid joypad driver's pads that give the RetroPad's own buttons -
 * the DualSense's handler, for the pads that pass for one, and the
 * GameCube adapters' in their PC mode */
/* An Xbox pad on Windows' HID driver, as winusb reads it: A, B, X, Y,
 * LB, RB, View, Menu, LS, RS; the triggers on 4 and 5 */
#define HID_XBOX_BINDS \
POSITIONAL_FACE_BINDS \
DECL_BTN(l, 4) \
DECL_BTN(r, 5) \
DECL_BTN(select, 6) \
DECL_BTN(start, 7) \
DECL_BTN(l3, 8) \
DECL_BTN(r3, 9) \
DECL_BTN(up, h0up) \
DECL_BTN(down, h0down) \
DECL_BTN(left, h0left) \
DECL_BTN(right, h0right) \
DECL_AXIS(l2, +4) \
DECL_AXIS(r2, +5) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)

#define HID_RETROPAD_BINDS \
DECL_BTN(b, 0) \
DECL_BTN(y, 1) \
DECL_BTN(select, 2) \
DECL_BTN(start, 3) \
DECL_BTN(up, 4) \
DECL_BTN(down, 5) \
DECL_BTN(left, 6) \
DECL_BTN(right, 7) \
DECL_BTN(a, 8) \
DECL_BTN(x, 9) \
DECL_BTN(l, 10) \
DECL_BTN(r, 11) \
DECL_BTN(l2, 12) \
DECL_BTN(r2, 13) \
DECL_BTN(l3, 14) \
DECL_BTN(r3, 15) \
DECL_AXIS(l_x_plus,  +0) \
DECL_AXIS(l_x_minus, -0) \
DECL_AXIS(l_y_plus,  +1) \
DECL_AXIS(l_y_minus, -1) \
DECL_AXIS(r_x_plus,  +2) \
DECL_AXIS(r_x_minus, -2) \
DECL_AXIS(r_y_plus,  +3) \
DECL_AXIS(r_y_minus, -3)

/* An original Xbox pad (input/connect/connect_xid.c): the RetroPad's
 * buttons, and each face button's and trigger's pressure as an axis */
#define HID_XID_BINDS \
HID_RETROPAD_BINDS \
DECL_AXIS(b,  +4)  /* A     */ \
DECL_AXIS(a,  +5)  /* B     */ \
DECL_AXIS(y,  +6)  /* X     */ \
DECL_AXIS(x,  +7)  /* Y     */ \
DECL_AXIS(r,  +8)  /* Black */ \
DECL_AXIS(l,  +9)  /* White */ \
DECL_AXIS(l2, +10) \
DECL_AXIS(r2, +11)

/* the DualSense's handler gives its PS button as 16 */
#define HID_DUALSENSE_BINDS \
HID_RETROPAD_BINDS \
DECL_MENU_EX(16, "PS")
#endif

const struct input_builtin_autoconf input_builtin_autoconfs[] =
{
#if defined(__linux__) && !defined(ANDROID)
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_LINUXRAW_XPAD, LINUX_XPAD_BINDS
         DECL_AXIS(left, -6) DECL_AXIS(right, +6)
         DECL_AXIS(up, -7) DECL_AXIS(down, +7)),
#ifdef HAVE_UDEV
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_UDEV_XPAD, LINUX_XPAD_BINDS
         DECL_BTN(left, h0left) DECL_BTN(right, h0right)
         DECL_BTN(up, h0up) DECL_BTN(down, h0down)),
#endif
#endif
#ifdef HAVE_DINPUT
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_DINPUT_XPAD, DINPUT_XPAD_BINDS),
#endif
#ifdef HAVE_HID
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_HID_8BITDO, HID_8BITDO_BINDS
         DECL_AXIS(l2, +2) DECL_AXIS(r2, +3) DECL_MENU_EX(12, "Home")),
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_HID_RETROPAD, HID_RETROPAD_BINDS),
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_HID_PS3, HID_RETROPAD_BINDS
         DECL_AXIS(l2, +4) DECL_AXIS(r2, +5) PS3_PRESSURE_BINDS DECL_MENU_EX(16, "PS")),
   /* The DS4 handler sets the menu bit directly. */
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_HID_PS4, HID_RETROPAD_BINDS
         DECL_AXIS(l2, +4) DECL_AXIS(r2, +5)),
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_HID_PS5, HID_DUALSENSE_BINDS
         DECL_AXIS(l2, +4) DECL_AXIS(r2, +5)),
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_HID_HORI_MINI, HID_DUALSENSE_BINDS),
   DECL_AUTOCONF_LAYOUT(INPUT_LAYOUT_HID_SWITCH, HID_RETROPAD_BINDS
         DECL_MENU_EX(16, "Home")),
   DECL_AUTOCONF_DEVICE("8BitDo Pro 2", "hid", HID_8BITDO_BINDS),
   DECL_AUTOCONF_DEVICE("8BitDo Pro 3", "hid", HID_8BITDO_BINDS),
   DECL_AUTOCONF_DEVICE("8BitDo Ultimate 2 Wireless", "hid", HID_8BITDO_BINDS),
   DECL_AUTOCONF_DEVICE("8BitDo Ultimate 2C Wireless", "hid", HID_8BITDO_BINDS),
   DECL_AUTOCONF_DEVICE("8BitDo Ultimate 3", "hid", HID_8BITDO_BINDS),
   DECL_AUTOCONF_DEVICE("DualSense Wireless Controller", "hid", HID_DUALSENSE_BINDS),
   DECL_AUTOCONF_DEVICE("DualSense Edge Wireless Controller", "hid", HID_DUALSENSE_BINDS),
#ifdef _WIN32
   DECL_AUTOCONF_DEVICE("Original Xbox Controller", "hid", HID_XID_BINDS),
   DECL_AUTOCONF_DEVICE("Controller (Xbox One For Windows)", "hid", HID_XBOX_BINDS),
   DECL_AUTOCONF_DEVICE("Controller (Xbox 360 For Windows)", "hid", HID_XBOX_BINDS),
   DECL_AUTOCONF_DEVICE("Controller (XBOX 360 For Windows)", "hid", HID_XBOX_BINDS),
#endif
   DECL_AUTOCONF_PID(0x1843, 0x0079, "hid", HID_RETROPAD_BINDS),
   DECL_AUTOCONF_PID(0x1844, 0x0079, "hid", HID_RETROPAD_BINDS),
   DECL_AUTOCONF_PID(0x1846, 0x0079, "hid", HID_RETROPAD_BINDS),
#endif
#if defined(_WIN32) && defined(_XBOX)
   DECL_AUTOCONF_DEVICE("XInput Controller (User 1)", "xdk", XINPUT_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("XInput Controller (User 2)", "xdk", XINPUT_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("XInput Controller (User 3)", "xdk", XINPUT_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("XInput Controller (User 4)", "xdk", XINPUT_DEFAULT_BINDS),
#elif defined(_WIN32)
#if !defined(__STDC_C89__) && !defined(__STDC_C89_AMENDMENT_1__)
   DECL_AUTOCONF_DEVICE("XInput Controller", "xinput", XINPUT_DEFAULT_BINDS),
#endif
#endif
#ifdef HAVE_SDL2
   DECL_AUTOCONF_DEVICE("Standard Gamepad", "sdl2", SDL2_DEFAULT_BINDS),
#ifdef WEBOS
   DECL_AUTOCONF_PID(0x2009, 0x057e, "sdl2", SWITCH_PRO_SDL2_BINDS),
   DECL_AUTOCONF_PID(0x200e, 0x057e, "sdl2", SWITCH_PRO_SDL2_BINDS),
   DECL_AUTOCONF_DEVICE("Nintendo Switch Pro Controller", "sdl2", SWITCH_PRO_SDL2_BINDS),
#endif
#endif
#ifdef HAVE_SDL3
   DECL_AUTOCONF_DEVICE("Gamepad", "sdl3", SDL3_DEFAULT_BINDS),
   /* named by tasks/task_autodetect.c for a PS3 controller, and not a
    * name a controller gives itself */
   DECL_AUTOCONF_DEVICE("SDL3 PS3 Gamepad", "sdl3", SDL3_PS3_BINDS),
#endif
#if defined(DINGUX) && defined(HAVE_SDL_DINGUX)
   DECL_AUTOCONF_DEVICE("Dingux Gamepad", "sdl_dingux", DINGUX_SDL_DEFAULT_BINDS),
#endif
#if defined(ANDROID)
   DECL_AUTOCONF_DEVICE("Android Gamepad", "android", ANDROID_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("XPERIA Play", "android", XPERIA_PLAY_DEFAULT_BINDS),
#endif
#ifdef __QNX__
   DECL_AUTOCONF_DEVICE("DS4 Controller", "qnx", QNX_DUALSHOCK_BINDS),
#endif
#if defined(ORBIS)
   DECL_AUTOCONF_DEVICE("PS4 Controller", "ps4", PS3INPUT_DEFAULT_BINDS),
#endif
#if defined(VITA) || defined(SN_TARGET_PSP2)
   DECL_AUTOCONF_DEVICE("Vita Controller", "vita", PSPINPUT_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("DS3 Controller", "vita", PSPINPUT_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("DS4 Controller", "vita", PSPINPUT_DEFAULT_BINDS),
#elif defined(PSP)
   DECL_AUTOCONF_DEVICE("PSP Controller", "psp", PSPINPUT_DEFAULT_BINDS),
#endif
#if defined(PS2)
   DECL_AUTOCONF_DEVICE("PS2 Controller", "ps2", PS2INPUT_DEFAULT_BINDS),
#endif
#ifdef _3DS
   DECL_AUTOCONF_DEVICE("3DS Controller", "ctr", CTRINPUT_DEFAULT_BINDS),
#endif
#ifdef GEKKO
   DECL_AUTOCONF_DEVICE("GameCube Controller", "gx", GXINPUT_GAMECUBE_DEFAULT_BINDS),
#ifdef HW_RVL
   DECL_AUTOCONF_DEVICE("Wiimote Controller", "gx", GXINPUT_WIIMOTE_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("Nunchuk Controller", "gx", GXINPUT_NUNCHUK_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("Classic Controller", "gx", GXINPUT_CLASSIC_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("Guitar Hero Guitar", "gx", GXINPUT_GUITAR_DEFAULT_BINDS),
#endif
#endif
#ifdef WIIU
   DECL_AUTOCONF_DEVICE(PAD_NAME_WIIU_GAMEPAD, "wiiu", WIIUINPUT_GAMEPAD_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE(PAD_NAME_WIIU_PRO, "wiiu", WIIUINPUT_PRO_CONTROLLER_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE(PAD_NAME_WIIMOTE, "wiiu", WIIUINPUT_WIIMOTE_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE(PAD_NAME_NUNCHUK, "wiiu", WIIUINPUT_NUNCHUK_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE(PAD_NAME_CLASSIC, "wiiu", WIIUINPUT_CLASSIC_CONTROLLER_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE(PAD_NAME_HID, "wiiu", WIIUINPUT_GAMEPAD_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("GameCube controller", "wiiu", WIIUINPUT_GAMECUBE_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("WaveBird controller", "wiiu", WIIUINPUT_WAVEBIRD_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE("PLAYSTATION(R)3 Controller", "wiiu", WIIUINPUT_DS3_DEFAULT_BINDS),
#endif
#ifdef __PS3__
   DECL_AUTOCONF_DEVICE("SixAxis Controller", "ps3", PS3INPUT_DEFAULT_BINDS),
#endif
#if defined(__SWITCH__) || defined(SWITCH)
   DECL_AUTOCONF_DEVICE("Switch Controller", "switch", SWITCH_DEFAULT_BINDS),
#endif
#ifdef __EMSCRIPTEN__
   DECL_AUTOCONF_PID(1, 1, "rwebpad", EMSCRIPTEN_DEFAULT_BINDS),
#endif
#if HAVE_MFI
   DECL_AUTOCONF_DEVICE("mFi Controller", "mfi", MFI_DEFAULT_BINDS),
#endif
#ifdef HAVE_OPENXR
   DECL_AUTOCONF_DEVICE(INPUT_OPENXR_JOYPAD_COMBINED, INPUT_OPENXR_JOYPAD, OPENXR_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE(INPUT_OPENXR_JOYPAD_LEFT, INPUT_OPENXR_JOYPAD, OPENXR_DEFAULT_BINDS),
   DECL_AUTOCONF_DEVICE(INPUT_OPENXR_JOYPAD_RIGHT, INPUT_OPENXR_JOYPAD, OPENXR_DEFAULT_BINDS),
#endif
   {NULL, NULL, 0, 0, 0, INPUT_LAYOUT_NONE}
};
