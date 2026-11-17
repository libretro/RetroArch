/*!
 * libretro.h is a simple API that allows for the creation of games and emulators.
 *
 * @file libretro.h
 * @version 1
 * @author libretro
 * @copyright Copyright (C) 2010-2024 The RetroArch team
 *
 * @paragraph LICENSE
 * The following license statement only applies to this libretro API header (libretro.h).
 *
 * Copyright (C) 2010-2024 The RetroArch team
 *
 * Permission is hereby granted, free of charge,
 * to any person obtaining a copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation the rights to
 * use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software,
 * and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
 * WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#ifndef LIBRETRO_H__
#define LIBRETRO_H__

#include <stdint.h>
#include <stddef.h>
#include <limits.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef __cplusplus
#if defined(_MSC_VER) && _MSC_VER < 1800 && !defined(SN_TARGET_PS3)
/* Hack applied for MSVC when compiling in C89 mode
 * as it isn't C99-compliant. */
#define bool unsigned char
#define true 1
#define false 0
#else
#include <stdbool.h>
#endif
#endif

#ifndef RETRO_CALLCONV
#  if defined(__GNUC__) && defined(__i386__) && !defined(__x86_64__)
#    define RETRO_CALLCONV __attribute__((cdecl))
#  elif defined(_MSC_VER) && defined(_M_X86) && !defined(_M_X64)
#    define RETRO_CALLCONV __cdecl
#  else
#    define RETRO_CALLCONV /* all other platforms only have one calling convention each */
#  endif
#endif

#ifndef RETRO_API
#  if defined(_WIN32) || defined(__CYGWIN__) || defined(__MINGW32__)
#    ifdef RETRO_IMPORT_SYMBOLS
#      ifdef __GNUC__
#        define RETRO_API RETRO_CALLCONV __attribute__((__dllimport__))
#      else
#        define RETRO_API RETRO_CALLCONV __declspec(dllimport)
#      endif
#    else
#      ifdef __GNUC__
#        define RETRO_API RETRO_CALLCONV __attribute__((__dllexport__))
#      else
#        define RETRO_API RETRO_CALLCONV __declspec(dllexport)
#      endif
#    endif
#  else
#      if defined(__GNUC__) && __GNUC__ >= 4
#        define RETRO_API RETRO_CALLCONV __attribute__((__visibility__("default")))
#      elif defined(__GNUC__) && __GNUC__ == 2 && __GNUC_MINOR__ < 8 && defined(__i386__)
         /* GCC 2.7 cannot parse a leading attribute before the return
          * type. The default i386 calling convention is already cdecl. */
#        define RETRO_API
#      else
#        define RETRO_API RETRO_CALLCONV
#      endif
#  endif
#endif

/**
 * The major version of the libretro API and ABI.
 * Cores may support multiple versions,
 * or they may reject cores with unsupported versions.
 * It is only incremented for incompatible API/ABI changes;
 * this generally implies a function was removed or changed,
 * or that a \c struct had fields removed or changed.
 * @note A design goal of libretro is to avoid having to increase this value at all costs.
 * This is why there are APIs that are "extended" or "V2".
 */
#define RETRO_API_VERSION         1

/**
 * @defgroup RETRO_DEVICE Input Devices
 * @brief Libretro's fundamental device abstractions.
 *
 * Libretro's input system consists of abstractions over standard device types,
 * such as a joypad (with or without analog), mouse, keyboard, light gun, or an abstract pointer.
 * Instead of managing input devices themselves,
 * cores need only to map their own concept of a controller to libretro's abstractions.
 * This makes it possible for frontends to map the abstract types to a real input device
 * without having to worry about the correct use of arbitrary (real) controller layouts.
 * @{
 */

#define RETRO_DEVICE_TYPE_SHIFT         8
#define RETRO_DEVICE_MASK               ((1 << RETRO_DEVICE_TYPE_SHIFT) - 1)

/**
 * Defines an ID for a subclass of a known device type.
 *
 * To define a subclass ID, use this macro like so:
 * @code{c}
 * #define RETRO_DEVICE_SUPER_SCOPE RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 1)
 * #define RETRO_DEVICE_JUSTIFIER RETRO_DEVICE_SUBCLASS(RETRO_DEVICE_LIGHTGUN, 2)
 * @endcode
 *
 * Correct use of this macro allows a frontend to select a suitable physical device
 * to map to the emulated device.
 *
 * @note Cores must use the base ID when polling for input,
 * and frontends must only accept the base ID for this purpose.
 * Polling for input using subclass IDs is reserved for future definition.
 *
 * @param base One of the \ref RETRO_DEVICE "base device types".
 * @param id A unique ID, with respect to \c base.
 * Must be a non-negative integer.
 * @return A unique subclass ID.
 * @see retro_controller_description
 * @see retro_set_controller_port_device
 */
#define RETRO_DEVICE_SUBCLASS(base, id) (((id + 1) << RETRO_DEVICE_TYPE_SHIFT) | base)

/**
 * @defgroup RETRO_DEVICE Input Device Classes
 * @{
 */

/**
 * Indicates no input.
 *
 * When provided as the \c device argument to \c retro_input_state_t,
 * all other arguments are ignored and zero is returned.
 *
 * @see retro_input_state_t
 */
#define RETRO_DEVICE_NONE         0

/**
 * An abstraction around a game controller, known as a "RetroPad".
 *
 * The RetroPad is modelled after a SNES controller,
 * but with additional L2/R2/L3/R3 buttons
 * (similar to a PlayStation controller).
 *
 * When provided as the \c device argument to \c retro_input_state_t,
 * the \c id argument denotes the button (including D-Pad directions) to query.
 * The result of said query will be 1 if the button is down, 0 if not.
 *
 * There is one exception; if \c RETRO_DEVICE_ID_JOYPAD_MASK is queried
 * (and the frontend supports this query),
 * the result will be a bitmask of all pressed buttons.
 *
 * @see retro_input_state_t
 * @see RETRO_DEVICE_ANALOG
 * @see RETRO_DEVICE_ID_JOYPAD
 * @see RETRO_DEVICE_ID_JOYPAD_MASK
 * @see RETRO_ENVIRONMENT_GET_INPUT_BITMASKS
 */
#define RETRO_DEVICE_JOYPAD       1

/**
 * An abstraction around a mouse, similar to the SNES Mouse but with more buttons.
 *
 * When provided as the \c device argument to \c retro_input_state_t,
 * the \c id argument denotes the button or axis to query.
 * For buttons, the result of said query
 * will be 1 if the button is down or 0 if not.
 * For mouse wheel axes, the result
 * will be 1 if the wheel was rotated in that direction and 0 if not.
 * For the mouse pointer axis, the result will be thee mouse's movement
 * relative to the last poll.
 * The core is responsible for tracking the mouse's position,
 * and the frontend is responsible for preventing interference
 * by the real hardware pointer (if applicable).
 *
 * @note This should only be used for cores that emulate mouse input,
 * such as for home computers
 * or consoles with mouse attachments.
 * Cores that emulate light guns should use \c RETRO_DEVICE_LIGHTGUN,
 * and cores that emulate touch screens should use \c RETRO_DEVICE_POINTER.
 *
 * @see RETRO_DEVICE_POINTER
 * @see RETRO_DEVICE_LIGHTGUN
 */
#define RETRO_DEVICE_MOUSE        2

/**
 * An abstraction around a keyboard.
 *
 * When provided as the \c device argument to \c retro_input_state_t,
 * the \c id argument denotes the key to poll.
 *
 * @note This should only be used for cores that emulate keyboard input,
 * such as for home computers
 * or consoles with keyboard attachments.
 * Cores that emulate gamepads should use \c RETRO_DEVICE_JOYPAD or \c RETRO_DEVICE_ANALOG,
 * and leave keyboard compatibility to the frontend.
 *
 * @see RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK
 * @see retro_key
 */
#define RETRO_DEVICE_KEYBOARD     3

/**
 * An abstraction around a light gun, similar to the PlayStation's Guncon.
 *
 * When provided as the \c device argument to \c retro_input_state_t,
 * the \c id argument denotes one of several possible inputs.
 *
 * The gun's coordinates are reported in screen space (similar to the pointer)
 * in the range of [-0x8000, 0x7fff].
 * Zero is the center of the game's screen
 * and -0x8000 represents out-of-bounds.
 * The trigger and various auxiliary buttons are also reported.
 *
 * @note A forced off-screen shot can be requested for auto-reloading
 * function in some games.
 *
 * @see RETRO_DEVICE_POINTER
 */
#define RETRO_DEVICE_LIGHTGUN     4

/**
 * An extension of the RetroPad that supports analog input.
 *
 * The analog RetroPad provides two virtual analog sticks (similar to DualShock controllers)
 * and allows any button to be treated as analog (similar to Xbox shoulder triggers).
 *
 * When provided as the \c device argument to \c retro_input_state_t,
 * the \c id argument denotes an analog axis or an analog button.
 *
 * Analog axes are reported in the range of [-0x8000, 0x7fff],
 * with the X axis being positive towards the right
 * and the Y axis being positive towards the bottom.
 *
 * Analog buttons are reported in the range of [0, 0x7fff],
 * where 0 is unpressed and 0x7fff is fully pressed.
 *
 * @note Cores should only use this type if they need analog input.
 * Otherwise, \c RETRO_DEVICE_JOYPAD should be used.
 * @see RETRO_DEVICE_JOYPAD
 */
#define RETRO_DEVICE_ANALOG       5

/**
 * Input Device: Pointer.
 *
 * Abstracts the concept of a pointing mechanism, e.g. touch.
 * This allows libretro to query in absolute coordinates where on the
 * screen a mouse (or something similar) is being placed.
 * For a touch centric device, coordinates reported are the coordinates
 * of the press.
 *
 * Coordinates in X and Y are reported as:
 * [-0x7fff, 0x7fff]: -0x7fff corresponds to the far left/top of the screen,
 * and 0x7fff corresponds to the far right/bottom of the screen.
 * The "screen" is here defined as area that is passed to the frontend and
 * later displayed on the monitor. If the pointer is outside this screen,
 * such as in the black surrounding areas when actual display is larger,
 * edge position is reported. An explicit edge detection is also provided,
 * that will return 1 if the pointer is near the screen edge or actually outside it.
 *
 * The frontend is free to scale/resize this screen as it sees fit, however,
 * (X, Y) = (-0x7fff, -0x7fff) will correspond to the top-left pixel of the
 * game image, etc.
 *
 * To check if the pointer coordinates are valid (e.g. a touch display
 * actually being touched), \c RETRO_DEVICE_ID_POINTER_PRESSED returns 1 or 0.
 *
 * If using a mouse on a desktop, \c RETRO_DEVICE_ID_POINTER_PRESSED will
 * usually correspond to the left mouse button, but this is a frontend decision.
 * \c RETRO_DEVICE_ID_POINTER_PRESSED will only return 1 if the pointer is
 * inside the game screen.
 *
 * For multi-touch, the index variable can be used to successively query
 * more presses.
 * If index = 0 returns true for \c _PRESSED, coordinates can be extracted
 * with \c _X, \c _Y for index = 0. One can then query \c _PRESSED, \c _X, \c _Y with
 * index = 1, and so on.
 * Eventually \c _PRESSED will return false for an index. No further presses
 * are registered at this point.
 *
 * @see RETRO_DEVICE_MOUSE
 * @see RETRO_DEVICE_ID_POINTER_X
 * @see RETRO_DEVICE_ID_POINTER_Y
 * @see RETRO_DEVICE_ID_POINTER_PRESSED
 */
#define RETRO_DEVICE_POINTER      6

/**
 * A controller's touchpad, such as the DualShock 4's or the DualSense's.
 *
 * It is not the screen: \c RETRO_DEVICE_POINTER is, and a core can read
 * both at once - a handheld's front touchscreen through the pointer and
 * its rear touchpad through this, for example.
 *
 * Read per port, with the pointer's IDs:
 * \c RETRO_DEVICE_ID_POINTER_X and \c RETRO_DEVICE_ID_POINTER_Y give a
 * finger's place, -0x7fff to 0x7fff across the touchpad's surface;
 * \c RETRO_DEVICE_ID_POINTER_PRESSED whether that finger is on it; and
 * \c RETRO_DEVICE_ID_POINTER_COUNT how many fingers are.
 *
 * The index is the touchpad times 16 plus the finger: 0 is the first
 * finger on the port's first touchpad, 1 the second, and 16 the first
 * finger on a second touchpad. As with the pointer, fingers are counted
 * among those on the surface: index 0 is the first one down.
 *
 * A port whose controller has no touchpad answers 0 to every query.
 * The frontend sets <tt>(1 << RETRO_DEVICE_TOUCHPAD)</tt> in
 * \c RETRO_ENVIRONMENT_GET_INPUT_DEVICE_CAPABILITIES where it can read
 * controllers' touchpads at all.
 *
 * @see RETRO_DEVICE_POINTER
 */
#define RETRO_DEVICE_TOUCHPAD     7

/** @} */

/** @defgroup RETRO_DEVICE_ID_JOYPAD RetroPad Input
 * @brief Digital buttons for the RetroPad.
 *
 * Button placement is comparable to that of a SNES controller,
 * combined with the shoulder buttons of a PlayStation controller.
 * These values can also be used for the \c id field of \c RETRO_DEVICE_INDEX_ANALOG_BUTTON
 * to represent analog buttons (usually shoulder triggers).
 * @{
 */

/** The equivalent of the SNES controller's south face button. */
#define RETRO_DEVICE_ID_JOYPAD_B        0

/** The equivalent of the SNES controller's west face button. */
#define RETRO_DEVICE_ID_JOYPAD_Y        1

/** The equivalent of the SNES controller's left-center button. */
#define RETRO_DEVICE_ID_JOYPAD_SELECT   2

/** The equivalent of the SNES controller's right-center button. */
#define RETRO_DEVICE_ID_JOYPAD_START    3

/** Up on the RetroPad's D-pad. */
#define RETRO_DEVICE_ID_JOYPAD_UP       4

/** Down on the RetroPad's D-pad. */
#define RETRO_DEVICE_ID_JOYPAD_DOWN     5

/** Left on the RetroPad's D-pad. */
#define RETRO_DEVICE_ID_JOYPAD_LEFT     6

/** Right on the RetroPad's D-pad. */
#define RETRO_DEVICE_ID_JOYPAD_RIGHT    7

/** The equivalent of the SNES controller's east face button. */
#define RETRO_DEVICE_ID_JOYPAD_A        8

/** The equivalent of the SNES controller's north face button. */
#define RETRO_DEVICE_ID_JOYPAD_X        9

/** The equivalent of the SNES controller's left shoulder button. */
#define RETRO_DEVICE_ID_JOYPAD_L       10

/** The equivalent of the SNES controller's right shoulder button. */
#define RETRO_DEVICE_ID_JOYPAD_R       11

/** The equivalent of the PlayStation's rear left shoulder button. */
#define RETRO_DEVICE_ID_JOYPAD_L2      12

/** The equivalent of the PlayStation's rear right shoulder button. */
#define RETRO_DEVICE_ID_JOYPAD_R2      13

/**
 * The equivalent of the PlayStation's left analog stick button,
 * although the actual button need not be in this position.
 */
#define RETRO_DEVICE_ID_JOYPAD_L3      14

/**
 * The equivalent of the PlayStation's right analog stick button,
 * although the actual button need not be in this position.
 */
#define RETRO_DEVICE_ID_JOYPAD_R3      15

/**
 * Represents a bitmask that describes the state of all \c RETRO_DEVICE_ID_JOYPAD button constants,
 * rather than the state of a single button.
 *
 * @see RETRO_ENVIRONMENT_GET_INPUT_BITMASKS
 * @see RETRO_DEVICE_JOYPAD
 */
#define RETRO_DEVICE_ID_JOYPAD_MASK    256

/** @} */

/** @defgroup RETRO_DEVICE_ID_ANALOG Analog RetroPad Input
 * @{
 */

/* Index / Id values for ANALOG device. */
#define RETRO_DEVICE_INDEX_ANALOG_LEFT       0
#define RETRO_DEVICE_INDEX_ANALOG_RIGHT      1
#define RETRO_DEVICE_INDEX_ANALOG_BUTTON     2
#define RETRO_DEVICE_ID_ANALOG_X             0
#define RETRO_DEVICE_ID_ANALOG_Y             1

/** @} */

/* Id values for MOUSE. */
#define RETRO_DEVICE_ID_MOUSE_X                0
#define RETRO_DEVICE_ID_MOUSE_Y                1
#define RETRO_DEVICE_ID_MOUSE_LEFT             2
#define RETRO_DEVICE_ID_MOUSE_RIGHT            3
#define RETRO_DEVICE_ID_MOUSE_WHEELUP          4
#define RETRO_DEVICE_ID_MOUSE_WHEELDOWN        5
#define RETRO_DEVICE_ID_MOUSE_MIDDLE           6
#define RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP    7
#define RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN  8
#define RETRO_DEVICE_ID_MOUSE_BUTTON_4         9
#define RETRO_DEVICE_ID_MOUSE_BUTTON_5         10

/* Id values for LIGHTGUN. */
#define RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X        13 /*Absolute Position*/
#define RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y        14 /*Absolute Position*/
/** Indicates if lightgun points off the screen or near the edge */
#define RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN    15 /*Status Check*/
#define RETRO_DEVICE_ID_LIGHTGUN_TRIGGER          2
#define RETRO_DEVICE_ID_LIGHTGUN_RELOAD          16 /*Forced off-screen shot*/
#define RETRO_DEVICE_ID_LIGHTGUN_AUX_A            3
#define RETRO_DEVICE_ID_LIGHTGUN_AUX_B            4
#define RETRO_DEVICE_ID_LIGHTGUN_START            6
#define RETRO_DEVICE_ID_LIGHTGUN_SELECT           7
#define RETRO_DEVICE_ID_LIGHTGUN_AUX_C            8
#define RETRO_DEVICE_ID_LIGHTGUN_DPAD_UP          9
#define RETRO_DEVICE_ID_LIGHTGUN_DPAD_DOWN       10
#define RETRO_DEVICE_ID_LIGHTGUN_DPAD_LEFT       11
#define RETRO_DEVICE_ID_LIGHTGUN_DPAD_RIGHT      12
/* deprecated */
#define RETRO_DEVICE_ID_LIGHTGUN_X                0 /*Relative Position*/
#define RETRO_DEVICE_ID_LIGHTGUN_Y                1 /*Relative Position*/
#define RETRO_DEVICE_ID_LIGHTGUN_CURSOR           3 /*Use Aux:A instead*/
#define RETRO_DEVICE_ID_LIGHTGUN_TURBO            4 /*Use Aux:B instead*/
#define RETRO_DEVICE_ID_LIGHTGUN_PAUSE            5 /*Use Start instead*/

/* Id values for POINTER. */
#define RETRO_DEVICE_ID_POINTER_X             0
#define RETRO_DEVICE_ID_POINTER_Y             1
#define RETRO_DEVICE_ID_POINTER_PRESSED       2
#define RETRO_DEVICE_ID_POINTER_COUNT         3
/** Indicates if pointer is off the screen or near the edge */
#define RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN 15
/** @} */

/* Returned from retro_get_region(). */
#define RETRO_REGION_NTSC  0
#define RETRO_REGION_PAL   1

/**
 * Identifiers for supported languages.
 * @see RETRO_ENVIRONMENT_GET_LANGUAGE
 */
enum retro_language
{
   RETRO_LANGUAGE_ENGLISH             = 0,
   RETRO_LANGUAGE_JAPANESE            = 1,
   RETRO_LANGUAGE_FRENCH              = 2,
   RETRO_LANGUAGE_SPANISH             = 3,
   RETRO_LANGUAGE_GERMAN              = 4,
   RETRO_LANGUAGE_ITALIAN             = 5,
   RETRO_LANGUAGE_DUTCH               = 6,
   RETRO_LANGUAGE_PORTUGUESE_BRAZIL   = 7,
   RETRO_LANGUAGE_PORTUGUESE_PORTUGAL = 8,
   RETRO_LANGUAGE_RUSSIAN             = 9,
   RETRO_LANGUAGE_KOREAN              = 10,
   RETRO_LANGUAGE_CHINESE_TRADITIONAL = 11,
   RETRO_LANGUAGE_CHINESE_SIMPLIFIED  = 12,
   RETRO_LANGUAGE_ESPERANTO           = 13,
   RETRO_LANGUAGE_POLISH              = 14,
   RETRO_LANGUAGE_VIETNAMESE          = 15,
   RETRO_LANGUAGE_ARABIC              = 16,
   RETRO_LANGUAGE_GREEK               = 17,
   RETRO_LANGUAGE_TURKISH             = 18,
   RETRO_LANGUAGE_SLOVAK              = 19,
   RETRO_LANGUAGE_PERSIAN             = 20,
   RETRO_LANGUAGE_HEBREW              = 21,
   RETRO_LANGUAGE_ASTURIAN            = 22,
   RETRO_LANGUAGE_FINNISH             = 23,
   RETRO_LANGUAGE_INDONESIAN          = 24,
   RETRO_LANGUAGE_SWEDISH             = 25,
   RETRO_LANGUAGE_UKRAINIAN           = 26,
   RETRO_LANGUAGE_CZECH               = 27,
   RETRO_LANGUAGE_CATALAN_VALENCIA    = 28,
   RETRO_LANGUAGE_CATALAN             = 29,
   RETRO_LANGUAGE_BRITISH_ENGLISH     = 30,
   RETRO_LANGUAGE_HUNGARIAN           = 31,
   RETRO_LANGUAGE_BELARUSIAN          = 32,
   RETRO_LANGUAGE_GALICIAN            = 33,
   RETRO_LANGUAGE_NORWEGIAN           = 34,
   RETRO_LANGUAGE_IRISH               = 35,
   RETRO_LANGUAGE_THAI                = 36,
   RETRO_LANGUAGE_LAST,

   /** Defined to ensure that <tt>sizeof(retro_language) == sizeof(int)</tt>. Do not use. */
   RETRO_LANGUAGE_DUMMY          = INT_MAX
};

/** @defgroup RETRO_MEMORY Memory Types
 * @{
 */

/* Passed to retro_get_memory_data/size().
 * If the memory type doesn't apply to the
 * implementation NULL/0 can be returned.
 */
#define RETRO_MEMORY_MASK        0xff

/* Regular save RAM. This RAM is usually found on a game cartridge,
 * backed up by a battery.
 * If save game data is too complex for a single memory buffer,
 * the SAVE_DIRECTORY (preferably) or SYSTEM_DIRECTORY environment
 * callback can be used. */
#define RETRO_MEMORY_SAVE_RAM    0

/* Some games have a built-in clock to keep track of time.
 * This memory is usually just a couple of bytes to keep track of time.
 */
#define RETRO_MEMORY_RTC         1

/* System ram lets a frontend peek into a game systems main RAM. */
#define RETRO_MEMORY_SYSTEM_RAM  2

/* Video ram lets a frontend peek into a game systems video RAM (VRAM). */
#define RETRO_MEMORY_VIDEO_RAM   3

/* ROM lets a frontend peek into a game systems ROM. */
#define RETRO_MEMORY_ROM   4

/** @} */

/* Keysyms used for ID in input state callback when polling RETRO_KEYBOARD. */
enum retro_key
{
   RETROK_UNKNOWN        = 0,
   RETROK_FIRST          = 0,
   RETROK_BACKSPACE      = 8,
   RETROK_TAB            = 9,
   RETROK_CLEAR          = 12,
   RETROK_RETURN         = 13,
   RETROK_PAUSE          = 19,
   RETROK_ESCAPE         = 27,
   RETROK_SPACE          = 32,
   RETROK_EXCLAIM        = 33,
   RETROK_QUOTEDBL       = 34,
   RETROK_HASH           = 35,
   RETROK_DOLLAR         = 36,
   RETROK_AMPERSAND      = 38,
   RETROK_QUOTE          = 39,
   RETROK_LEFTPAREN      = 40,
   RETROK_RIGHTPAREN     = 41,
   RETROK_ASTERISK       = 42,
   RETROK_PLUS           = 43,
   RETROK_COMMA          = 44,
   RETROK_MINUS          = 45,
   RETROK_PERIOD         = 46,
   RETROK_SLASH          = 47,
   RETROK_0              = 48,
   RETROK_1              = 49,
   RETROK_2              = 50,
   RETROK_3              = 51,
   RETROK_4              = 52,
   RETROK_5              = 53,
   RETROK_6              = 54,
   RETROK_7              = 55,
   RETROK_8              = 56,
   RETROK_9              = 57,
   RETROK_COLON          = 58,
   RETROK_SEMICOLON      = 59,
   RETROK_LESS           = 60,
   RETROK_EQUALS         = 61,
   RETROK_GREATER        = 62,
   RETROK_QUESTION       = 63,
   RETROK_AT             = 64,
   RETROK_LEFTBRACKET    = 91,
   RETROK_BACKSLASH      = 92,
   RETROK_RIGHTBRACKET   = 93,
   RETROK_CARET          = 94,
   RETROK_UNDERSCORE     = 95,
   RETROK_BACKQUOTE      = 96,
   RETROK_a              = 97,
   RETROK_b              = 98,
   RETROK_c              = 99,
   RETROK_d              = 100,
   RETROK_e              = 101,
   RETROK_f              = 102,
   RETROK_g              = 103,
   RETROK_h              = 104,
   RETROK_i              = 105,
   RETROK_j              = 106,
   RETROK_k              = 107,
   RETROK_l              = 108,
   RETROK_m              = 109,
   RETROK_n              = 110,
   RETROK_o              = 111,
   RETROK_p              = 112,
   RETROK_q              = 113,
   RETROK_r              = 114,
   RETROK_s              = 115,
   RETROK_t              = 116,
   RETROK_u              = 117,
   RETROK_v              = 118,
   RETROK_w              = 119,
   RETROK_x              = 120,
   RETROK_y              = 121,
   RETROK_z              = 122,
   RETROK_LEFTBRACE      = 123,
   RETROK_BAR            = 124,
   RETROK_RIGHTBRACE     = 125,
   RETROK_TILDE          = 126,
   RETROK_DELETE         = 127,

   RETROK_KP0            = 256,
   RETROK_KP1            = 257,
   RETROK_KP2            = 258,
   RETROK_KP3            = 259,
   RETROK_KP4            = 260,
   RETROK_KP5            = 261,
   RETROK_KP6            = 262,
   RETROK_KP7            = 263,
   RETROK_KP8            = 264,
   RETROK_KP9            = 265,
   RETROK_KP_PERIOD      = 266,
   RETROK_KP_DIVIDE      = 267,
   RETROK_KP_MULTIPLY    = 268,
   RETROK_KP_MINUS       = 269,
   RETROK_KP_PLUS        = 270,
   RETROK_KP_ENTER       = 271,
   RETROK_KP_EQUALS      = 272,

   RETROK_UP             = 273,
   RETROK_DOWN           = 274,
   RETROK_RIGHT          = 275,
   RETROK_LEFT           = 276,
   RETROK_INSERT         = 277,
   RETROK_HOME           = 278,
   RETROK_END            = 279,
   RETROK_PAGEUP         = 280,
   RETROK_PAGEDOWN       = 281,

   RETROK_F1             = 282,
   RETROK_F2             = 283,
   RETROK_F3             = 284,
   RETROK_F4             = 285,
   RETROK_F5             = 286,
   RETROK_F6             = 287,
   RETROK_F7             = 288,
   RETROK_F8             = 289,
   RETROK_F9             = 290,
   RETROK_F10            = 291,
   RETROK_F11            = 292,
   RETROK_F12            = 293,
   RETROK_F13            = 294,
   RETROK_F14            = 295,
   RETROK_F15            = 296,

   RETROK_NUMLOCK        = 300,
   RETROK_CAPSLOCK       = 301,
   RETROK_SCROLLOCK      = 302,
   RETROK_RSHIFT         = 303,
   RETROK_LSHIFT         = 304,
   RETROK_RCTRL          = 305,
   RETROK_LCTRL          = 306,
   RETROK_RALT           = 307,
   RETROK_LALT           = 308,
   RETROK_RMETA          = 309,
   RETROK_LMETA          = 310,
   RETROK_LSUPER         = 311,
   RETROK_RSUPER         = 312,
   RETROK_MODE           = 313,
   RETROK_COMPOSE        = 314,

   RETROK_HELP           = 315,
   RETROK_PRINT          = 316,
   RETROK_SYSREQ         = 317,
   RETROK_BREAK          = 318,
   RETROK_MENU           = 319,
   RETROK_POWER          = 320,
   RETROK_EURO           = 321,
   RETROK_UNDO           = 322,
   RETROK_OEM_102        = 323,

   RETROK_BROWSER_BACK      = 324,
   RETROK_BROWSER_FORWARD   = 325,
   RETROK_BROWSER_REFRESH   = 326,
   RETROK_BROWSER_STOP      = 327,
   RETROK_BROWSER_SEARCH    = 328,
   RETROK_BROWSER_FAVORITES = 329,
   RETROK_BROWSER_HOME      = 330,
   RETROK_VOLUME_MUTE       = 331,
   RETROK_VOLUME_DOWN       = 332,
   RETROK_VOLUME_UP         = 333,
   RETROK_MEDIA_NEXT        = 334,
   RETROK_MEDIA_PREV        = 335,
   RETROK_MEDIA_STOP        = 336,
   RETROK_MEDIA_PLAY_PAUSE  = 337,
   RETROK_LAUNCH_MAIL       = 338,
   RETROK_LAUNCH_MEDIA      = 339,
   RETROK_LAUNCH_APP1       = 340,
   RETROK_LAUNCH_APP2       = 341,

   RETROK_LAST,

   RETROK_DUMMY          = INT_MAX /* Ensure sizeof(enum) == sizeof(int) */
};

enum retro_mod
{
   RETROKMOD_NONE       = 0x0000,

   RETROKMOD_SHIFT      = 0x01,
   RETROKMOD_CTRL       = 0x02,
   RETROKMOD_ALT        = 0x04,
   RETROKMOD_META       = 0x08,

   RETROKMOD_NUMLOCK    = 0x10,
   RETROKMOD_CAPSLOCK   = 0x20,
   RETROKMOD_SCROLLOCK  = 0x40,

   RETROKMOD_DUMMY = INT_MAX /* Ensure sizeof(enum) == sizeof(int) */
};

/**
 * @defgroup RETRO_ENVIRONMENT Environment Callbacks
 * @{
 */

/**
 * This bit used to indicate that the associated environment call is experimental,
 * and may be changed or removed in the future, but this has since changed.
 * Frontends should NOT mask out this bit before handling the environment call,
 * as some callbacks need it to distinguish themselves from others.
 */
#define RETRO_ENVIRONMENT_EXPERIMENTAL 0x10000

/** Frontend-internal environment callbacks should include this bit. */
#define RETRO_ENVIRONMENT_PRIVATE 0x20000

/* Environment commands. */
/**
 * Requests the frontend to set the screen rotation.
 *
 * @param[in] data <tt>const unsigned*</tt>.
 * Valid values are 0, 1, 2, and 3.
 * These numbers respectively set the screen rotation to 0, 90, 180, and 270 degrees counter-clockwise.
 * @returns \c true if the screen rotation was set successfully.
 */
#define RETRO_ENVIRONMENT_SET_ROTATION  1

/**
 * Queries whether the core should use overscan or not.
 *
 * @param[out] data <tt>bool*</tt>.
 * Set to \c true if the core should use overscan,
 * \c false if it should be cropped away.
 * @returns \c true if the environment call is available.
 * Does \em not indicate whether overscan should be used.
 * @deprecated As of 2019 this callback is considered deprecated in favor of
 * using core options to manage overscan in a more nuanced, core-specific way.
 */
#define RETRO_ENVIRONMENT_GET_OVERSCAN  2

/**
 * Queries whether the frontend supports frame duping,
 * in the form of passing \c NULL to the video frame callback.
 *
 * @param[out] data <tt>bool*</tt>.
 * Set to \c true if the frontend supports frame duping.
 * @returns \c true if the environment call is available.
 * @see retro_video_refresh_t
 */
#define RETRO_ENVIRONMENT_GET_CAN_DUPE  3

/*
 * Environ 4, 5 are no longer supported (GET_VARIABLE / SET_VARIABLES),
 * and reserved to avoid possible ABI clash.
 */

/**
 * @brief Displays a user-facing message for a short time.
 *
 * Use this callback to convey important status messages,
 * such as errors or the result of long-running operations.
 * For trivial messages or logging, use \c RETRO_ENVIRONMENT_GET_LOG_INTERFACE or \c stderr.
 *
 * \code{.c}
 * void set_message_example(void)
 * {
 *    struct retro_message msg;
 *    msg.frames = 60 * 5; // 5 seconds
 *    msg.msg = "Hello world!";
 *
 *    environ_cb(RETRO_ENVIRONMENT_SET_MESSAGE, &msg);
 * }
 * \endcode
 *
 * @deprecated Prefer using \c RETRO_ENVIRONMENT_SET_MESSAGE_EXT for new code,
 * as it offers more features.
 * Only use this environment call for compatibility with older cores or frontends.
 *
 * @param[in] data <tt>const struct retro_message*</tt>.
 * Details about the message to show to the user.
 * Behavior is undefined if <tt>NULL</tt>.
 * @returns \c true if the environment call is available.
 * @see retro_message
 * @see RETRO_ENVIRONMENT_GET_LOG_INTERFACE
 * @see RETRO_ENVIRONMENT_SET_MESSAGE_EXT
 * @see RETRO_ENVIRONMENT_SET_MESSAGE
 * @see RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION
 * @note The frontend must make its own copy of the message and the underlying string.
 */
#define RETRO_ENVIRONMENT_SET_MESSAGE   6

/**
 * Requests the frontend to shutdown the core.
 * Should only be used if the core can exit on its own,
 * such as from a menu item in a game
 * or an emulated power-off in an emulator.
 *
 * @param data Ignored.
 * @returns \c true if the environment call is available.
 */
#define RETRO_ENVIRONMENT_SHUTDOWN      7

/**
 * Gives a hint to the frontend of how demanding this core is on the system.
 * For example, reporting a level of 2 means that
 * this implementation should run decently on frontends
 * of level 2 and above.
 *
 * It can be used by the frontend to potentially warn
 * about too demanding implementations.
 *
 * The levels are "floating".
 *
 * This function can be called on a per-game basis,
 * as a core may have different demands for different games or settings.
 * If called, it should be called in <tt>retro_load_game()</tt>.
 * @param[in] data <tt>const unsigned*</tt>.
*/
#define RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL 8

/**
 * Returns the path to the frontend's system directory,
 * which can be used to store system-specific configuration
 * such as BIOS files or cached data.
 *
 * @param[out] data <tt>const char**</tt>.
 * Pointer to the \c char* in which the system directory will be saved.
 * The string is managed by the frontend and must not be modified or freed by the core.
 * May be \c NULL if no system directory is defined,
 * in which case the core should find an alternative directory.
 * @return \c true if the environment call is available,
 * even if the value returned in \c data is <tt>NULL</tt>.
 * @note Historically, some cores would use this folder for save data such as memory cards or SRAM.
 * This is now discouraged in favor of \c RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY.
 * @see RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY
 */
#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY 9

/**
 * Sets the internal pixel format used by the frontend for rendering.
 * The default pixel format is \c RETRO_PIXEL_FORMAT_0RGB1555 for compatibility reasons,
 * although it's considered deprecated and shouldn't be used by new code.
 *
 * @param[in] data <tt>const enum retro_pixel_format *</tt>.
 * Pointer to the pixel format to use.
 * @returns \c true if the pixel format was set successfully,
 * \c false if it's not supported or this callback is unavailable.
 * @note This function should be called inside \c retro_load_game()
 * or <tt>retro_get_system_av_info()</tt>.
 * @see retro_pixel_format
 */
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT 10

/**
 * Sets an array of input descriptors for the frontend
 * to present to the user for configuring the core's controls.
 *
 * This function can be called at any time,
 * preferably early in the core's life cycle.
 * Ideally, no later than \c retro_load_game().
 *
 * @param[in] data <tt>const struct retro_input_descriptor *</tt>.
 * An array of input descriptors terminated by one whose
 * \c retro_input_descriptor::description field is set to \c NULL.
 * Behavior is undefined if \c NULL.
 * @return \c true if the environment call is recognized.
 * @see retro_input_descriptor
 */
#define RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS 11

/**
 * Sets a callback function used to notify the core about keyboard events.
 * This should only be used for cores that specifically need keyboard input,
 * such as for home computer emulators or games with text entry.
 *
 * @param[in] data <tt>const struct retro_keyboard_callback *</tt>.
 * Pointer to the callback function.
 * Behavior is undefined if <tt>NULL</tt>.
 * @return \c true if the environment call is recognized.
 * @see retro_keyboard_callback
 * @see retro_key
 */
#define RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK 12

/**
 * Sets an interface that the frontend can use to insert and remove disks
 * from the emulated console's disk drive.
 * Can be used for optical disks, floppy disks, or any other game storage medium
 * that can be swapped at runtime.
 *
 * This is intended for multi-disk games that expect the player
 * to manually swap disks at certain points in the game.
 *
 * @deprecated Prefer using \c RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE
 * over this environment call, as it supports additional features.
 * Only use this callback to maintain compatibility
 * with older cores or frontends.
 *
 * @param[in] data <tt>const struct retro_disk_control_callback *</tt>.
 * Pointer to the callback functions to use.
 * May be \c NULL, in which case the existing disk callback is deregistered.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL.
 * @see retro_disk_control_callback
 * @see RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE
 */
#define RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE 13

/**
 * Requests that a frontend enable a particular hardware rendering API.
 *
 * If successful, the frontend will create a context (and other related resources)
 * that the core can use for rendering.
 * The framebuffer will be at least as large as
 * the maximum dimensions provided in <tt>retro_get_system_av_info</tt>.
 *
 * @param[in, out] data <tt>struct retro_hw_render_callback *</tt>.
 * Pointer to the hardware render callback struct.
 * Used to define callbacks for the hardware-rendering life cycle,
 * as well as to request a particular rendering API.
 * @return \c true if the environment call is recognized
 * and the requested rendering API is supported.
 * \c false if \c data is \c NULL
 * or the frontend can't provide the requested rendering API.
 * @see retro_hw_render_callback
 * @see retro_video_refresh_t
 * @see RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER
 * @note Should be called in <tt>retro_load_game()</tt>.
 * @note If HW rendering is used, pass only \c RETRO_HW_FRAME_BUFFER_VALID or
 * \c NULL to <tt>retro_video_refresh_t</tt>.
 */
#define RETRO_ENVIRONMENT_SET_HW_RENDER 14

/**
 * Retrieves a core option's value from the frontend.
 * \c retro_variable::key should be set to an option key
 * that was previously set in \c RETRO_ENVIRONMENT_SET_VARIABLES
 * (or a similar environment call).
 *
 * @param[in,out] data <tt>struct retro_variable *</tt>.
 * Pointer to a single \c retro_variable struct.
 * See the documentation for \c retro_variable for details
 * on which fields are set by the frontend or core.
 * May be \c NULL.
 * @returns \c true if the environment call is available,
 * even if \c data is \c NULL or the key it specifies is not found.
 * @note Passing \c NULL in to \c data can be useful to
 * test for support of this environment call without looking up any variables.
 * @see retro_variable
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 * @see RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE
 */
#define RETRO_ENVIRONMENT_GET_VARIABLE 15

/**
 * Notifies the frontend of the core's available options.
 *
 * The core may check these options later using \c RETRO_ENVIRONMENT_GET_VARIABLE.
 * The frontend may also present these options to the user
 * in its own configuration UI.
 *
 * This should be called the first time as early as possible,
 * ideally in \c retro_set_environment.
 * The core may later call this function again
 * to communicate updated options to the frontend,
 * but the number of core options must not change.
 *
 * Here's an example that sets two options.
 *
 * @code
 * void set_variables_example(void)
 * {
 *    struct retro_variable options[] = {
 *        { "foo_speedhack", "Speed hack; false|true" }, // false by default
 *        { "foo_displayscale", "Display scale factor; 1|2|3|4" }, // 1 by default
 *        { NULL, NULL },
 *    };
 *
 *    environ_cb(RETRO_ENVIRONMENT_SET_VARIABLES, &options);
 * }
 * @endcode
 *
 * The possible values will generally be displayed and stored as-is by the frontend.
 *
 * @deprecated Prefer using \c RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2 for new code,
 * as it offers more features such as categories and translation.
 * Only use this environment call to maintain compatibility
 * with older frontends or cores.
 * @note Keep the available options (and their possible values) as low as possible;
 * it should be feasible to cycle through them without a keyboard.
 * @param[in] data <tt>const struct retro_variable *</tt>.
 * Pointer to an array of \c retro_variable structs that define available core options,
 * terminated by a <tt>{ NULL, NULL }</tt> element.
 * The frontend must maintain its own copy of this array.
 *
 * @returns \c true if the environment call is available,
 * even if \c data is <tt>NULL</tt>.
 * @see retro_variable
 * @see RETRO_ENVIRONMENT_GET_VARIABLE
 * @see RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 */
#define RETRO_ENVIRONMENT_SET_VARIABLES 16

/**
 * Queries whether at least one core option was updated by the frontend
 * since the last call to \ref RETRO_ENVIRONMENT_GET_VARIABLE.
 * This typically means that the user opened the core options menu and made some changes.
 *
 * Cores usually call this each frame before the core's main emulation logic.
 * Specific options can then be queried with \ref RETRO_ENVIRONMENT_GET_VARIABLE.
 *
 * @param[out] data <tt>bool *</tt>.
 * Set to \c true if at least one core option was updated
 * since the last call to \ref RETRO_ENVIRONMENT_GET_VARIABLE.
 * Behavior is undefined if this pointer is \c NULL.
 * @returns \c true if the environment call is available.
 * @see RETRO_ENVIRONMENT_GET_VARIABLE
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 */
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE 17

/**
 * Notifies the frontend that this core can run without loading any content,
 * such as when emulating a console that has built-in software.
 * When a core is loaded without content,
 * \c retro_load_game receives an argument of <tt>NULL</tt>.
 * This should be called within \c retro_set_environment() only.
 *
 * @param[in] data <tt>const bool *</tt>.
 * Pointer to a single \c bool that indicates whether this frontend can run without content.
 * Can point to a value of \c false but this isn't necessary,
 * as contentless support is opt-in.
 * The behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if the environment call is available.
 * @see retro_load_game
 */
#define RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME 18

/**
 * Retrieves the absolute path from which this core was loaded.
 * Useful when loading assets from paths relative to the core,
 * as is sometimes the case when using <tt>RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME</tt>.
 *
 * @param[out] data <tt>const char **</tt>.
 * Pointer to a string in which the core's path will be saved.
 * The string is managed by the frontend and must not be modified or freed by the core.
 * May be \c NULL if the core is statically linked to the frontend
 * or if the core's path otherwise cannot be determined.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if the environment call is available.
 */
#define RETRO_ENVIRONMENT_GET_LIBRETRO_PATH 19

/* Environment call 20 was an obsolete version of SET_AUDIO_CALLBACK.
 * It was not used by any known core at the time, and was removed from the API.
 * The number 20 is reserved to prevent ABI clashes.
 */

/**
 * Sets a callback that notifies the core of how much time has passed
 * since the last iteration of <tt>retro_run</tt>.
 * If the frontend is not running the core in real time
 * (e.g. it's frame-stepping or running in slow motion),
 * then the reference value will be provided to the callback instead.
 *
 * @param[in] data <tt>const struct retro_frame_time_callback *</tt>.
 * Pointer to a single \c retro_frame_time_callback struct.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if the environment call is available.
 * @note Frontends may disable this environment call in certain situations.
 * It will return \c false in those cases.
 * @see retro_frame_time_callback
 */
#define RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK 21

/**
 * Registers a set of functions that the frontend can use
 * to tell the core it's ready for audio output.
 *
 * It is intended for games that feature asynchronous audio.
 * It should not be used for emulators unless their audio is asynchronous.
 *
 *
 * The callback only notifies about writability; the libretro core still
 * has to call the normal audio callbacks
 * to write audio. The audio callbacks must be called from within the
 * notification callback.
 * The amount of audio data to write is up to the core.
 * Generally, the audio callback will be called continuously in a loop.
 *
 * A frontend may disable this callback in certain situations.
 * The core must be able to render audio with the "normal" interface.
 *
 * @param[in] data <tt>const struct retro_audio_callback *</tt>.
 * Pointer to a set of functions that the frontend will call to notify the core
 * when it's ready to receive audio data.
 * May be \c NULL, in which case the frontend will return
 * whether this environment callback is available.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL.
 * @warning The provided callbacks can be invoked from any thread,
 * so their implementations \em must be thread-safe.
 * @note If a core uses this callback,
 * it should also use <tt>RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK</tt>.
 * @see retro_audio_callback
 * @see retro_audio_sample_t
 * @see retro_audio_sample_batch_t
 * @see RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK
 */
#define RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK 22

/**
 * Gets an interface that a core can use to access a controller's rumble motors.
 *
 * The interface supports two independently-controlled motors,
 * one strong and one weak.
 *
 * Should be called from either \c retro_init() or \c retro_load_game(),
 * but not from \c retro_set_environment().
 *
 * @param[out] data <tt>struct retro_rumble_interface *</tt>.
 * Pointer to the interface struct.
 * Behavior is undefined if \c NULL.
 * @returns \c true if the environment call is available,
 * even if the current device doesn't support vibration.
 * @see retro_rumble_interface
 * @defgroup GET_RUMBLE_INTERFACE Rumble Interface
 */
#define RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE 23

/**
 * Returns the frontend's supported input device types.
 *
 * The supported device types are returned as a bitmask,
 * with each value of \ref RETRO_DEVICE corresponding to a bit.
 *
 * Should only be called in \c retro_run().
 *
 * @code
 * #define REQUIRED_DEVICES ((1 << RETRO_DEVICE_JOYPAD) | (1 << RETRO_DEVICE_ANALOG))
 * void get_input_device_capabilities_example(void)
 * {
 *    uint64_t capabilities;
 *    environ_cb(RETRO_ENVIRONMENT_GET_INPUT_DEVICE_CAPABILITIES, &capabilities);
 *    if ((capabilities & REQUIRED_DEVICES) == REQUIRED_DEVICES)
 *      printf("Joypad and analog device types are supported");
 * }
 * @endcode
 *
 * @param[out] data <tt>uint64_t *</tt>.
 * Pointer to a bitmask of supported input device types.
 * If the frontend supports a particular \c RETRO_DEVICE_* type,
 * then the bit <tt>(1 << RETRO_DEVICE_*)</tt> will be set.
 *
 * Each bit represents a \c RETRO_DEVICE constant,
 * e.g. bit 1 represents \c RETRO_DEVICE_JOYPAD,
 * bit 2 represents \c RETRO_DEVICE_MOUSE, and so on.
 *
 * Bits that do not correspond to known device types will be set to zero
 * and are reserved for future use.
 *
 * Behavior is undefined if \c NULL.
 * @returns \c true if the environment call is available.
 * @note If the frontend supports multiple input drivers,
 * availability of this environment call (and the reported capabilities)
 * may depend on the active driver.
 * @see RETRO_DEVICE
 */
#define RETRO_ENVIRONMENT_GET_INPUT_DEVICE_CAPABILITIES 24

/**
 * Returns an interface that the core can use to access and configure available sensors,
 * such as an accelerometer or gyroscope.
 *
 * @param[out] data <tt>struct retro_sensor_interface *</tt>.
 * Pointer to the sensor interface that the frontend will populate.
 * Behavior is undefined if is \c NULL.
 * @returns \c true if the environment call is available,
 * even if the device doesn't have any supported sensors.
 * @see retro_sensor_interface
 * @see retro_sensor_action
 * @see RETRO_SENSOR
 * @addtogroup RETRO_SENSOR
 */
#define RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE (25 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Gets an interface to the device's video camera.
 *
 * The frontend delivers new video frames via a user-defined callback
 * that runs in the same thread as \c retro_run().
 * Should be called in \c retro_load_game().
 *
 * @param[in,out] data <tt>struct retro_camera_callback *</tt>.
 * Pointer to the camera driver interface.
 * Some fields in the struct must be filled in by the core,
 * others are provided by the frontend.
 * Behavior is undefined if \c NULL.
 * @returns \c true if this environment call is available,
 * even if an actual camera isn't.
 * @note This API only supports one video camera at a time.
 * If the device provides multiple cameras (e.g. inner/outer cameras on a phone),
 * the frontend will choose one to use.
 * @see retro_camera_callback
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 */
#define RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE (26 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Gets an interface that the core can use for cross-platform logging.
 * Certain platforms don't have a console or <tt>stderr</tt>,
 * or they have their own preferred logging methods.
 * The frontend itself may also display log output.
 *
 * @attention This should not be used for information that the player must immediately see,
 * such as major errors or warnings.
 * In most cases, this is best for information that will help you (the developer)
 * identify problems when debugging or providing support.
 * Unless a core or frontend is intended for advanced users,
 * the player might not check (or even know about) their logs.
 *
 * @param[out] data <tt>struct retro_log_callback *</tt>.
 * Pointer to the callback where the function pointer will be saved.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if the environment call is available.
 * @see retro_log_callback
 * @note Cores can fall back to \c stderr if this interface is not available.
 */
#define RETRO_ENVIRONMENT_GET_LOG_INTERFACE 27

/**
 * Returns an interface that the core can use for profiling code
 * and to access performance-related information.
 *
 * This callback supports performance counters, a high-resolution timer,
 * and listing available CPU features (mostly SIMD instructions).
 *
 * @param[out] data <tt>struct retro_perf_callback *</tt>.
 * Pointer to the callback interface.
 * Behavior is undefined if \c NULL.
 * @returns \c true if the environment call is available.
 * @see retro_perf_callback
 */
#define RETRO_ENVIRONMENT_GET_PERF_INTERFACE 28

/**
 * Returns an interface that the core can use to retrieve the device's location,
 * including its current latitude and longitude.
 *
 * @param[out] data <tt>struct retro_location_callback *</tt>.
 * Pointer to the callback interface.
 * Behavior is undefined if \c NULL.
 * @return \c true if the environment call is available,
 * even if there's no location information available.
 * @see retro_location_callback
 */
#define RETRO_ENVIRONMENT_GET_LOCATION_INTERFACE 29

/**
 * @deprecated An obsolete alias to \c RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY kept for compatibility.
 * @see RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY
 **/
#define RETRO_ENVIRONMENT_GET_CONTENT_DIRECTORY 30

/**
 * Returns the frontend's "core assets" directory,
 * which can be used to store assets that the core needs
 * such as art assets or level data.
 *
 * @param[out] data <tt>const char **</tt>.
 * Pointer to a string in which the core assets directory will be saved.
 * This string is managed by the frontend and must not be modified or freed by the core.
 * May be \c NULL if no core assets directory is defined,
 * in which case the core should find an alternative directory.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if the environment call is available,
 * even if the value returned in \c data is <tt>NULL</tt>.
 */
#define RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY 30

/**
 * Returns the frontend's save data directory, if available.
 * This directory should be used to store game-specific save data,
 * including memory card images.
 *
 * Although libretro provides an interface for cores to expose SRAM to the frontend,
 * not all cores can support it correctly.
 * In this case, cores should use this environment callback
 * to save their game data to disk manually.
 *
 * Cores that use this environment callback
 * should flush their save data to disk periodically and when unloading.
 *
 * @param[out] data <tt>const char **</tt>.
 * Pointer to the string in which the save data directory will be saved.
 * This string is managed by the frontend and must not be modified or freed by the core.
 * May return \c NULL if no save data directory is defined.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if the environment call is available,
 * even if the value returned in \c data is <tt>NULL</tt>.
 * @note Early libretro cores used \c RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY for save data.
 * This is still supported for backwards compatibility,
 * but new cores should use this environment call instead.
 * \c RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY should be used for game-agnostic data
 * such as BIOS files or core-specific configuration.
 * @note The returned directory may or may not be the same
 * as the one used for \c retro_get_memory_data.
 *
 * @see retro_get_memory_data
 * @see RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY
 */
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY 31

/**
 * Sets new video and audio parameters for the core.
 * This can only be called from within <tt>retro_run</tt>.
 *
 * This environment call may entail a full reinitialization of the frontend's audio/video drivers,
 * hence it should \em only be used if the core needs to make drastic changes
 * to audio/video parameters.
 *
 * This environment call should \em not be used when:
 * <ul>
 * <li>Changing the emulated system's internal resolution,
 * within the limits defined by the existing values of \c max_width and \c max_height.
 * Use \c RETRO_ENVIRONMENT_SET_GEOMETRY instead,
 * and adjust \c retro_get_system_av_info to account for
 * supported scale factors and screen layouts
 * when computing \c max_width and \c max_height.
 * Only use this environment call if \c max_width or \c max_height needs to increase.
 * <li>Adjusting the screen's aspect ratio,
 * e.g. when changing the layout of the screen(s).
 * Use \c RETRO_ENVIRONMENT_SET_GEOMETRY or \c RETRO_ENVIRONMENT_SET_ROTATION instead.
 * </ul>
 *
 * The frontend will reinitialize its audio and video drivers within this callback;
 * after that happens, audio and video callbacks will target the newly-initialized driver,
 * even within the same \c retro_run call.
 *
 * This callback makes it possible to support configurable resolutions
 * while avoiding the need to compute the "worst case" values of \c max_width and \c max_height.
 *
 * @param[in] data <tt>const struct retro_system_av_info *</tt>.
 * Pointer to the new video and audio parameters that the frontend should adopt.
 * @returns \c true if the environment call is available
 * and the new av_info struct was accepted.
 * \c false if the environment call is unavailable or \c data is <tt>NULL</tt>.
 * @see retro_system_av_info
 * @see RETRO_ENVIRONMENT_SET_GEOMETRY
 */
#define RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO 32

/**
 * Provides an interface that a frontend can use
 * to get function pointers from the core.
 *
 * This allows cores to define their own extensions to the libretro API,
 * or to expose implementations of a frontend's libretro extensions.
 *
 * @param[in] data <tt>const struct retro_get_proc_address_interface *</tt>.
 * Pointer to the interface that the frontend can use to get function pointers from the core.
 * The frontend must maintain its own copy of this interface.
 * @returns \c true if the environment call is available
 * and the returned interface was accepted.
 * @note The provided interface may be called at any time,
 * even before this environment call returns.
 * @note Extensions should be prefixed with the name of the frontend or core that defines them.
 * For example, a frontend named "foo" that defines a debugging extension
 * should expect the core to define functions prefixed with "foo_debug_".
 * @warning If a core wants to use this environment call,
 * it \em must do so from within \c retro_set_environment().
 * @see retro_get_proc_address_interface
 */
#define RETRO_ENVIRONMENT_SET_PROC_ADDRESS_CALLBACK 33

/**
 * Registers a core's ability to handle "subsystems",
 * which are secondary platforms that augment a core's primary emulated hardware.
 *
 * A core doesn't need to emulate a secondary platform
 * in order to use it as a subsystem;
 * as long as it can load a secondary file for some practical use,
 * then this environment call is most likely suitable.
 *
 * Possible use cases of a subsystem include:
 *
 * \li Installing software onto an emulated console's internal storage,
 * such as the Nintendo DSi.
 * \li Emulating accessories that are used to support another console's games,
 * such as the Super Game Boy or the N64 Transfer Pak.
 * \li Inserting a secondary ROM into a console
 * that features multiple cartridge ports,
 * such as the Nintendo DS's Slot-2.
 * \li Loading a save data file created and used by another core.
 *
 * Cores should \em not use subsystems for:
 *
 * \li Emulators that support multiple "primary" platforms,
 * such as a Game Boy/Game Boy Advance core
 * or a Sega Genesis/Sega CD/32X core.
 * Use \c retro_system_content_info_override, \c retro_system_info,
 * and/or runtime detection instead.
 * \li Selecting different memory card images.
 * Use dynamically-populated core options instead.
 * \li Different variants of a single console,
 * such the Game Boy vs. the Game Boy Color.
 * Use core options or runtime detection instead.
 * \li Games that span multiple disks.
 * Use \c RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE
 * and m3u-formatted playlists instead.
 * \li Console system files (BIOS, firmware, etc.).
 * Use \c RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY
 * and a common naming convention instead.
 *
 * When the frontend loads a game via a subsystem,
 * it must call \c retro_load_game_special() instead of \c retro_load_game().
 *
 * @param[in] data <tt>const struct retro_subsystem_info *</tt>.
 * Pointer to an array of subsystem descriptors,
 * terminated by a zeroed-out \c retro_subsystem_info struct.
 * The frontend should maintain its own copy
 * of this array and the strings within it.
 * Behavior is undefined if \c NULL.
 * @returns \c true if this environment call is available.
 * @note This environment call \em must be called from within \c retro_set_environment(),
 * as frontends may need the registered information before loading a game.
 * @see retro_subsystem_info
 * @see retro_load_game_special
 */
#define RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO 34

/**
 * Declares one or more types of controllers supported by this core.
 * The frontend may then allow the player to select one of these controllers in its menu.
 *
 * Many consoles had controllers that came in different versions,
 * were extensible with peripherals,
 * or could be held in multiple ways;
 * this environment call can be used to represent these differences
 * and adjust the core's behavior to match.
 *
 * Possible use cases include:
 *
 * \li Supporting different classes of a single controller that supported their own sets of games.
 *     For example, the SNES had two different lightguns (the Super Scope and the Justifier)
 *     whose games were incompatible with each other.
 * \li Representing a platform's alternative controllers.
 *     For example, several platforms had music/rhythm games that included controllers
 *     shaped like musical instruments.
 * \li Representing variants of a standard controller with additional inputs.
 *     For example, numerous consoles in the 90's introduced 6-button controllers for fighting games,
 *     steering wheels for racing games,
 *     or analog sticks for 3D platformers.
 * \li Representing add-ons for consoles or standard controllers.
 *     For example, the 3DS had a Circle Pad Pro attachment that added a second analog stick.
 * \li Selecting different configurations for a single controller.
 *     For example, the Wii Remote could be held sideways like a traditional game pad
 *     or in one hand like a wand.
 * \li Providing multiple ways to simulate the experience of using a particular controller.
 *     For example, the Game Boy Advance featured several games
 *     with motion or light sensors in their cartridges;
 *     a core could provide controller configurations
 *     that allow emulating the sensors with either analog axes
 *     or with their host device's sensors.
 *
 * Should be called in retro_load_game.
 * The frontend must maintain its own copy of the provided array,
 * including all strings and subobjects.
 * A core may exclude certain controllers for known incompatible games.
 *
 * When the frontend changes the active device for a particular port,
 * it must call \c retro_set_controller_port_device() with that port's index
 * and one of the IDs defined in its retro_controller_info::types field.
 *
 * Input ports are generally associated with different players
 * (and the frontend's UI may reflect this with "Player 1" labels),
 * but this is not required.
 * Some games use multiple controllers for a single player,
 * or some cores may use port indexes to represent an emulated console's
 * alternative input peripherals.
 *
 * @param[in] data <tt>const struct retro_controller_info *</tt>.
 * Pointer to an array of controller types defined by this core,
 * terminated by a zeroed-out \c retro_controller_info.
 * Each element of this array represents a controller port on the emulated device.
 * Behavior is undefined if \c NULL.
 * @returns \c true if this environment call is available.
 * @see retro_controller_info
 * @see retro_set_controller_port_device
 * @see RETRO_DEVICE_SUBCLASS
 */
#define RETRO_ENVIRONMENT_SET_CONTROLLER_INFO 35

/**
 * Notifies the frontend of the address spaces used by the core's emulated hardware,
 * and of the memory maps within these spaces.
 * This can be used by the frontend to provide cheats, achievements, or debugging capabilities.
 * Should only be used by emulators, as it makes little sense for game engines.
 *
 * @note Cores should also expose these address spaces
 * through retro_get_memory_data and \c retro_get_memory_size if applicable;
 * this environment call is not intended to replace those two functions,
 * as the emulated hardware may feature memory regions outside of its own address space
 * that are nevertheless useful for the frontend.
 *
 * @param[in] data <tt>const struct retro_memory_map *</tt>.
 * Pointer to a single memory-map listing.
 * The frontend must maintain its own copy of this object and its contents,
 * including strings and nested objects.
 * Behavior is undefined if \c NULL.
 * @returns \c true if this environment call is available.
 * @see retro_memory_map
 * @see retro_get_memory_data
 * @see retro_memory_descriptor
 */
#define RETRO_ENVIRONMENT_SET_MEMORY_MAPS (36 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Resizes the viewport without reinitializing the video driver.
 *
 * Similar to \c RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO,
 * but any changes that would require video reinitialization will not be performed.
 * Can only be called from within \c retro_run().
 *
 * This environment call allows a core to revise the size of the viewport at will,
 * which can be useful for emulated platforms that support dynamic resolution changes
 * or for cores that support multiple screen layouts.
 *
 * A frontend must guarantee that this environment call completes in
 * constant time.
 *
 * @param[in] data <tt>const struct retro_game_geometry *</tt>.
 * Pointer to the new video parameters that the frontend should adopt.
 * \c retro_game_geometry::max_width and \c retro_game_geometry::max_height
 * will be ignored.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @return \c true if the environment call is available.
 * @see RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO
 */
#define RETRO_ENVIRONMENT_SET_GEOMETRY 37

/**
 * Returns the name of the user, if possible.
 * This callback is suitable for cores that offer personalization,
 * such as online facilities or user profiles on the emulated system.
 * @param[out] data <tt>const char **</tt>.
 * Pointer to the user name string.
 * May be \c NULL, in which case the core should use a default name.
 * The returned pointer is owned by the frontend and must not be modified or freed by the core.
 * Behavior is undefined if \c NULL.
 * @returns \c true if the environment call is available,
 * even if the frontend couldn't provide a name.
 */
#define RETRO_ENVIRONMENT_GET_USERNAME 38

/**
 * Returns the frontend's configured language.
 * It can be used to localize the core's UI,
 * or to customize the emulated firmware if applicable.
 *
 * @param[out] data <tt>retro_language *</tt>.
 * Pointer to the language identifier.
 * Behavior is undefined if \c NULL.
 * @returns \c true if the environment call is available.
 * @note The returned language may not be the same as the operating system's language.
 * Cores should fall back to the operating system's language (or to English)
 * if the environment call is unavailable or the returned language is unsupported.
 * @see retro_language
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL
 */
#define RETRO_ENVIRONMENT_GET_LANGUAGE 39

/**
 * Returns a frontend-managed framebuffer
 * that the core may render directly into
 *
 * This environment call is provided as an optimization
 * for cores that use software rendering
 * (i.e. that don't use \refitem RETRO_ENVIRONMENT_SET_HW_RENDER "a graphics hardware API");
 * specifically, the intended use case is to allow a core
 * to render directly into frontend-managed video memory,
 * avoiding the bandwidth use that copying a whole framebuffer from core to video memory entails.
 *
 * Must be called every frame if used,
 * as this may return a different framebuffer each frame
 * (e.g. for swap chains).
 * However, a core may render to a different buffer even if this call succeeds.
 *
 * @param[in,out] data <tt>struct retro_framebuffer *</tt>.
 * Pointer to a frontend's frame buffer and accompanying data.
 * Some fields are set by the core, others are set by the frontend.
 * Only guaranteed to be valid for the duration of the current \c retro_run call,
 * and must not be used afterwards.
 * Behavior is undefined if \c NULL.
 * @return \c true if the environment call was recognized
 * and the framebuffer was successfully returned.
 * @see retro_framebuffer
 */
#define RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER (40 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns an interface for accessing the data of specific rendering APIs.
 * Not all hardware rendering APIs support or need this.
 *
 * The details of these interfaces are specific to each rendering API.
 *
 * @note \c retro_hw_render_callback::context_reset must be called by the frontend
 * before this environment call can be used.
 * Additionally, the contents of the returned interface are invalidated
 * after \c retro_hw_render_callback::context_destroyed has been called.
 * @param[out] data <tt>const struct retro_hw_render_interface **</tt>.
 * The render interface for the currently-enabled hardware rendering API, if any.
 * The frontend will store a pointer to the interface at the address provided here.
 * The returned interface is owned by the frontend and must not be modified or freed by the core.
 * Behavior is undefined if \c NULL.
 * @return \c true if this environment call is available,
 * the active graphics API has a libretro rendering interface,
 * and the frontend is able to return said interface.
 * \c false otherwise.
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 * @see retro_hw_render_interface
 * @note Since not every libretro-supported hardware rendering API
 * has a \c retro_hw_render_interface implementation,
 * a result of \c false is not necessarily an error.
 */
#define RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE (41 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Explicitly notifies the frontend of whether this core supports achievements.
 * The core must expose its emulated address space via
 * \c retro_get_memory_data or \c RETRO_ENVIRONMENT_GET_MEMORY_MAPS.
 * Must be called before the first call to <tt>retro_run</tt>.
 *
 * If \ref retro_get_memory_data returns a valid address
 * but this environment call is not used,
 * the frontend (at its discretion) may or may not opt in the core to its achievements support.
 * whether this core is opted in to the frontend's achievement support
 * is left to the frontend's discretion.
 * @param[in] data <tt>const bool *</tt>.
 * Pointer to a single \c bool that indicates whether this core supports achievements.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if the environment call is available.
 * @see RETRO_ENVIRONMENT_SET_MEMORY_MAPS
 * @see retro_get_memory_data
 */
#define RETRO_ENVIRONMENT_SET_SUPPORT_ACHIEVEMENTS (42 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Defines an interface that the frontend can use
 * to ask the core for the parameters it needs for a hardware rendering context.
 * The exact semantics depend on \ref RETRO_ENVIRONMENT_SET_HW_RENDER "the active rendering API".
 * Will be used some time after \c RETRO_ENVIRONMENT_SET_HW_RENDER is called,
 * but before \c retro_hw_render_callback::context_reset is called.
 *
 * @param[in] data <tt>const struct retro_hw_render_context_negotiation_interface *</tt>.
 * Pointer to the context negotiation interface.
 * Will be populated by the frontend.
 * Behavior is undefined if \c NULL.
 * @return \c true if this environment call is supported,
 * even if the current graphics API doesn't use
 * a context negotiation interface (in which case the argument is ignored).
 * @see retro_hw_render_context_negotiation_interface
 * @see RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 */
#define RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE (43 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Notifies the frontend of any quirks associated with serialization.
 *
 * Should be set in either \c retro_init or \c retro_load_game, but not both.
 * @param[in, out] data <tt>uint64_t *</tt>.
 * Pointer to the core's serialization quirks.
 * The frontend will set the flags of the quirks it supports
 * and clear the flags of those it doesn't.
 * Behavior is undefined if \c NULL.
 * @return \c true if this environment call is supported.
 * @see retro_serialize
 * @see retro_unserialize
 * @see RETRO_SERIALIZATION_QUIRK
 */
#define RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS 44

/**
 * The frontend will try to use a "shared" context when setting up a hardware context.
 * Mostly applicable to OpenGL.
 *
 * In order for this to have any effect,
 * the core must call \c RETRO_ENVIRONMENT_SET_HW_RENDER at some point
 * if it hasn't already.
 *
 * @param data Ignored.
 * @returns \c true if the environment call is available
 * and the frontend supports shared hardware contexts.
 */
#define RETRO_ENVIRONMENT_SET_HW_SHARED_CONTEXT (44 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns an interface that the core can use to access the file system.
 * Should be called as early as possible.
 *
 * @param[in,out] data <tt>struct retro_vfs_interface_info *</tt>.
 * Information about the desired VFS interface,
 * as well as the interface itself.
 * Behavior is undefined if \c NULL.
 * @return \c true if this environment call is available
 * and the frontend can provide a VFS interface of the requested version or newer.
 * @see retro_vfs_interface_info
 * @see file_path
 * @see retro_dirent
 * @see file_stream
 */
#define RETRO_ENVIRONMENT_GET_VFS_INTERFACE (45 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns a list of frontend-authorized filesystem locations.
 *
 * Paths returned by this call must be directly usable with the VFS interface,
 * for example saf://... on Android.
 *
 * @param[out] data <tt>struct retro_vfs_authorized_locations *</tt>.
 * The frontend owns the returned pointers. The core must copy strings
 * if it needs to retain them.
 * If \c data is \c NULL, the frontend should only return whether this
 * environment callback is available.
 *
 * @return \c true if this environment call is available,
 * \c false otherwise.
 * @see RETRO_ENVIRONMENT_GET_VFS_INTERFACE
 */
#define RETRO_ENVIRONMENT_GET_VFS_AUTHORIZED_LOCATIONS (93 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns an interface that the core can use
 * to set the state of any accessible device LEDs.
 *
 * @param[out] data <tt>struct retro_led_interface *</tt>.
 * Pointer to the LED interface that the frontend will populate.
 * May be \c NULL, in which case the frontend will only return
 * whether this environment callback is available.
 * @returns \c true if the environment call is available,
 * even if \c data is \c NULL
 * or no LEDs are accessible.
 * @see retro_led_interface
 */
#define RETRO_ENVIRONMENT_GET_LED_INTERFACE (46 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns hints about certain steps that the core may skip for this frame.
 *
 * A frontend may not need a core to generate audio or video in certain situations;
 * this environment call sets a bitmask that indicates
 * which steps the core may skip for this frame.
 *
 * This can be used to increase performance for some frontend features.
 *
 * @note Emulation accuracy should not be compromised;
 * for example, if a core emulates a platform that supports display capture
 * (i.e. looking at its own VRAM), then it should perform its rendering as normal
 * unless it can prove that the emulated game is not using display capture.
 *
 * @param[out] data <tt>retro_av_enable_flags *</tt>.
 * Pointer to the bitmask of steps that the frontend will skip.
 * Other bits are set to zero and are reserved for future use.
 * If \c NULL, the frontend will only return whether this environment callback is available.
 * @returns \c true if the environment call is available,
 * regardless of the value output to \c data.
 * If \c false, the core should assume that the frontend will not skip any steps.
 * @see retro_av_enable_flags
 */
#define RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE (47 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Gets an interface that the core can use for raw MIDI I/O.
 *
 * @param[out] data <tt>struct retro_midi_interface *</tt>.
 * Pointer to the MIDI interface.
 * May be \c NULL.
 * @return \c true if the environment call is available,
 * even if \c data is \c NULL.
 * @see retro_midi_interface
 */
#define RETRO_ENVIRONMENT_GET_MIDI_INTERFACE (48 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Asks the frontend if it's currently in fast-forward mode.
 * @param[out] data <tt>bool *</tt>.
 * Set to \c true if the frontend is currently fast-forwarding its main loop.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @returns \c true if this environment call is available,
 * regardless of the value returned in \c data.
 *
 * @see RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE
 */
#define RETRO_ENVIRONMENT_GET_FASTFORWARDING (49 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns the refresh rate the frontend is targeting, in Hz.
 * The intended use case is for the core to use the result to select an ideal refresh rate.
 *
 * @param[out] data <tt>float *</tt>.
 * Pointer to the \c float in which the frontend will store its target refresh rate.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @return \c true if this environment call is available,
 * regardless of the value returned in \c data.
*/
#define RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE (50 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns whether the frontend can return the state of all buttons at once as a bitmask,
 * rather than requiring a series of individual calls to \c retro_input_state_t.
 *
 * If this callback returns \c true,
 * you can get the state of all buttons by passing \c RETRO_DEVICE_ID_JOYPAD_MASK
 * as the \c id parameter to \c retro_input_state_t.
 * Bit #N represents the RETRO_DEVICE_ID_JOYPAD constant of value N,
 * e.g. <tt>(1 << RETRO_DEVICE_ID_JOYPAD_A)</tt> represents the A button.
 *
 * @param data Ignored.
 * @returns \c true if the frontend can report the complete digital joypad state as a bitmask.
 * @see retro_input_state_t
 * @see RETRO_DEVICE_JOYPAD
 * @see RETRO_DEVICE_ID_JOYPAD_MASK
 */
#define RETRO_ENVIRONMENT_GET_INPUT_BITMASKS (51 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns the version of the core options API supported by the frontend.
 *
 * Over the years, libretro has used several interfaces
 * for allowing cores to define customizable options.
 * \ref SET_CORE_OPTIONS_V2 "Version 2 of the interface"
 * is currently preferred due to its extra features,
 * but cores and frontends should strive to support
 * versions \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS "1"
 * and \ref RETRO_ENVIRONMENT_SET_VARIABLES "0" as well.
 * This environment call provides the information that cores need for that purpose.
 *
 * If this environment call returns \c false,
 * then the core should assume version 0 of the core options API.
 *
 * @param[out] data <tt>unsigned *</tt>.
 * Pointer to the integer that will store the frontend's
 * supported core options API version.
 * Behavior is undefined if \c NULL.
 * @returns \c true if the environment call is available,
 * \c false otherwise.
 * @see RETRO_ENVIRONMENT_SET_VARIABLES
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 */
#define RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION 52

/**
 * @copybrief RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 *
 * @deprecated This environment call has been superseded
 * by RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2,
 * which supports categorizing options into groups.
 * This environment call should only be used to maintain compatibility
 * with older cores and frontends.
 *
 * This environment call is intended to replace \c RETRO_ENVIRONMENT_SET_VARIABLES,
 * and should only be called if \c RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION
 * returns an API version of at least 1.
 *
 * This should be called the first time as early as possible,
 * ideally in \c retro_set_environment (but \c retro_load_game is acceptable).
 * It may then be called again later to update
 * the core's options and their associated values,
 * as long as the number of options doesn't change
 * from the number given in the first call.
 *
 * The core can retrieve option values at any time with \c RETRO_ENVIRONMENT_GET_VARIABLE.
 * If a saved value for a core option doesn't match the option definition's values,
 * the frontend may treat it as incorrect and revert to the default.
 *
 * Core options and their values are usually defined in a large static array,
 * but they may be generated at runtime based on the loaded game or system state.
 * Here are some use cases for that:
 *
 * @li Selecting a particular file from one of the
 *     \ref RETRO_ENVIRONMENT_GET_ASSET_DIRECTORY "frontend's"
 *     \ref RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY "content"
 *     \ref RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY "directories",
 *     such as a memory card image or figurine data file.
 * @li Excluding options that are not relevant to the current game,
 *     for cores that define a large number of possible options.
 * @li Choosing a default value at runtime for a specific game,
 *     such as a BIOS file whose region matches that of the loaded content.
 *
 * @note A guiding principle of libretro's API design is that
 * all common interactions (gameplay, menu navigation, etc.)
 * should be possible without a keyboard.
 * This implies that cores should keep the number of options and values
 * as low as possible.
 *
 * Example entry:
 * @code
 * {
 *     "foo_option",
 *     "Speed hack coprocessor X",
 *     "Provides increased performance at the expense of reduced accuracy",
 *     {
 *         { "false",    NULL },
 *         { "true",     NULL },
 *         { "unstable", "Turbo (Unstable)" },
 *         { NULL, NULL },
 *     },
 *     "false"
 * }
 * @endcode
 *
 * @param[in] data <tt>const struct retro_core_option_definition *</tt>.
 * Pointer to one or more core option definitions,
 * terminated by a \ref retro_core_option_definition whose values are all zero.
 * May be \c NULL, in which case the frontend will remove all existing core options.
 * The frontend must maintain its own copy of this object,
 * including all strings and subobjects.
 * @return \c true if this environment call is available.
 *
 * @see retro_core_option_definition
 * @see RETRO_ENVIRONMENT_GET_VARIABLE
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL
 */
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS 53

/**
 * A variant of \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS
 * that supports internationalization.
 *
 * @deprecated This environment call has been superseded
 * by \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL,
 * which supports categorizing options into groups
 * (plus translating the groups themselves).
 * Only use this environment call to maintain compatibility
 * with older cores and frontends.
 *
 * This should be called instead of \c RETRO_ENVIRONMENT_SET_CORE_OPTIONS
 * if the core provides translations for its options.
 * General use is largely the same,
 * but see \ref retro_core_options_intl for some important details.
 *
 * @param[in] data <tt>const struct retro_core_options_intl *</tt>.
 * Pointer to a core's option values and their translations.
 * @see retro_core_options_intl
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS
 */
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL 54

/**
 * Notifies the frontend that it should show or hide the named core option.
 *
 * Some core options aren't relevant in all scenarios,
 * such as a submenu for hardware rendering flags
 * when the software renderer is configured.
 * This environment call asks the frontend to stop (or start)
 * showing the named core option to the player.
 * This is only a hint, not a requirement;
 * the frontend may ignore this environment call.
 * By default, all core options are visible.
 *
 * @note This environment call must \em only affect a core option's visibility,
 * not its functionality or availability.
 * \ref RETRO_ENVIRONMENT_GET_VARIABLE "Getting an invisible core option"
 * must behave normally.
 *
 * @param[in] data <tt>const struct retro_core_option_display *</tt>.
 * Pointer to a descriptor for the option that the frontend should show or hide.
 * May be \c NULL, in which case the frontend will only return
 * whether this environment callback is available.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL
 * or the specified option doesn't exist.
 * @see retro_core_option_display
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK
 */
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY 55

/**
 * Returns the frontend's preferred hardware rendering API.
 * Cores should use this information to decide which API to use with \c RETRO_ENVIRONMENT_SET_HW_RENDER.
 * @param[out] data <tt>retro_hw_context_type *</tt>.
 * Pointer to the hardware context type.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * This value will be set even if the environment call returns <tt>false</tt>,
 * unless the frontend doesn't implement it.
 * @returns \c true if the environment call is available
 * and the frontend is able to use a hardware rendering API besides the one returned.
 * If \c false is returned and the core cannot use the preferred rendering API,
 * then it should exit or fall back to software rendering.
 * @note The returned value does not indicate which API is currently in use.
 * For example, the frontend may return \c RETRO_HW_CONTEXT_OPENGL
 * while a Direct3D context from a previous session is active;
 * this would signal that the frontend's current preference is for OpenGL,
 * possibly because the user changed their frontend's video driver while a game is running.
 * @see retro_hw_context_type
 * @see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 */
#define RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER 56

/**
 * Returns the minimum version of the disk control interface supported by the frontend.
 *
 * If this environment call returns \c false or \c data is 0 or greater,
 * then cores may use disk control callbacks
 * with \c RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE.
 * If the reported version is 1 or greater,
 * then cores should use \c RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE instead.
 *
 * @param[out] data <tt>unsigned *</tt>.
 * Pointer to the unsigned integer that the frontend's supported disk control interface version will be stored in.
 * Behavior is undefined if \c NULL.
 * @return \c true if this environment call is available.
 * @see RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE
 */
#define RETRO_ENVIRONMENT_GET_DISK_CONTROL_INTERFACE_VERSION 57

/**
 * @copybrief RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE
 *
 * This is intended for multi-disk games that expect the player
 * to manually swap disks at certain points in the game.
 * This version of the disk control interface provides
 * more information about disk images.
 * Should be called in \c retro_init.
 *
 * @param[in] data <tt>const struct retro_disk_control_ext_callback *</tt>.
 * Pointer to the callback functions to use.
 * May be \c NULL, in which case the existing disk callback is deregistered.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL.
 * @see retro_disk_control_ext_callback
 */
#define RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE 58

/**
 * Returns the version of the message interface supported by the frontend.
 *
 * A version of 0 indicates that the frontend
 * only supports the legacy \c RETRO_ENVIRONMENT_SET_MESSAGE interface.
 * A version of 1 indicates that the frontend
 * supports \c RETRO_ENVIRONMENT_SET_MESSAGE_EXT as well.
 * If this environment call returns \c false,
 * the core should behave as if it had returned 0.
 *
 * @param[out] data <tt>unsigned *</tt>.
 * Pointer to the result returned by the frontend.
 * Behavior is undefined if \c NULL.
 * @return \c true if this environment call is available.
 * @see RETRO_ENVIRONMENT_SET_MESSAGE_EXT
 * @see RETRO_ENVIRONMENT_SET_MESSAGE
 */
#define RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION 59

/**
 * Displays a user-facing message for a short time.
 *
 * Use this callback to convey important status messages,
 * such as errors or the result of long-running operations.
 * For trivial messages or logging, use \c RETRO_ENVIRONMENT_GET_LOG_INTERFACE or \c stderr.
 *
 * This environment call supersedes \c RETRO_ENVIRONMENT_SET_MESSAGE,
 * as it provides many more ways to customize
 * how a message is presented to the player.
 * However, a frontend that supports this environment call
 * must still support \c RETRO_ENVIRONMENT_SET_MESSAGE.
 *
 * @param[in] data <tt>const struct retro_message_ext *</tt>.
 * Pointer to the message to display to the player.
 * Behavior is undefined if \c NULL.
 * @returns \c true if this environment call is available.
 * @see retro_message_ext
 * @see RETRO_ENVIRONMENT_GET_MESSAGE_INTERFACE_VERSION
 */
#define RETRO_ENVIRONMENT_SET_MESSAGE_EXT 60

/**
 * Returns the number of active input devices currently provided by the frontend.
 *
 * This may change between frames,
 * but will remain constant for the duration of each frame.
 *
 * If this callback returns \c true,
 * a core need not poll any input device
 * with an index greater than or equal to the returned value.
 *
 * If callback returns \c false,
 * the number of active input devices is unknown.
 * In this case, all input devices should be considered active.
 *
 * @param[out] data <tt>unsigned *</tt>.
 * Pointer to the result returned by the frontend.
 * Behavior is undefined if \c NULL.
 * @return \c true if this environment call is available.
 */
#define RETRO_ENVIRONMENT_GET_INPUT_MAX_USERS 61

/**
 * Registers a callback that the frontend can use to notify the core
 * of the audio output buffer's occupancy.
 * Can be used by a core to attempt frame-skipping to avoid buffer under-runs
 * (i.e. "crackling" sounds).
 *
 * @param[in] data <tt>const struct retro_audio_buffer_status_callback *</tt>.
 * Pointer to the the buffer status callback,
 * or \c NULL to unregister any existing callback.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL.
 *
 * @see retro_audio_buffer_status_callback
 */
#define RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK 62

/**
 * Requests a minimum frontend audio latency in milliseconds.
 *
 * This is a hint; the frontend may assign a different audio latency
 * to accommodate hardware limits,
 * although it should try to honor requests up to 512ms.
 *
 * This callback has no effect if the requested latency
 * is less than the frontend's current audio latency.
 * If value is zero or \c data is \c NULL,
 * the frontend should set its default audio latency.
 *
 * May be used by a core to increase audio latency and
 * reduce the risk of buffer under-runs (crackling)
 * when performing 'intensive' operations.
 *
 * A core using RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK
 * to implement audio-buffer-based frame skipping can get good results
 * by setting the audio latency to a high (typically 6x or 8x)
 * integer multiple of the expected frame time.
 *
 * This can only be called from within \c retro_run().
 *
 * @warning This environment call may require the frontend to reinitialize its audio system.
 * This environment call should be used sparingly.
 * If the driver is reinitialized,
 * \ref retro_audio_callback_t "all audio callbacks" will be updated
 * to target the newly-initialized driver.
 *
 * @param[in] data <tt>const unsigned *</tt>.
 * Minimum audio latency, in milliseconds.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL.
 *
 * @see RETRO_ENVIRONMENT_SET_AUDIO_BUFFER_STATUS_CALLBACK
 */
#define RETRO_ENVIRONMENT_SET_MINIMUM_AUDIO_LATENCY 63

/**
 * Allows the core to tell the frontend when it should enable fast-forwarding,
 * rather than relying solely on the frontend and user interaction.
 *
 * Possible use cases include:
 *
 * \li Temporarily disabling a core's fastforward support
 *     while investigating a related bug.
 * \li Disabling fastforward during netplay sessions,
 *     or when using an emulated console's network features.
 * \li Automatically speeding up the game when in a loading screen
 *     that cannot be shortened with high-level emulation.
 *
 * @param[in] data <tt>const struct retro_fastforwarding_override *</tt>.
 * Pointer to the parameters that decide when and how
 * the frontend is allowed to enable fast-forward mode.
 * May be \c NULL, in which case the frontend will return \c true
 * without updating the fastforward state,
 * which can be used to detect support for this environment call.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL.
 *
 * @see retro_fastforwarding_override
 * @see RETRO_ENVIRONMENT_GET_FASTFORWARDING
 */
#define RETRO_ENVIRONMENT_SET_FASTFORWARDING_OVERRIDE 64

#define RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE 65
                                           /* const struct retro_system_content_info_override * --
                                            * Allows an implementation to override 'global' content
                                            * info parameters reported by retro_get_system_info().
                                            * Overrides also affect subsystem content info parameters
                                            * set via RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO.
                                            * This function must be called inside retro_set_environment().
                                            * If callback returns false, content info overrides
                                            * are unsupported by the frontend, and will be ignored.
                                            * If callback returns true, extended game info may be
                                            * retrieved by calling RETRO_ENVIRONMENT_GET_GAME_INFO_EXT
                                            * in retro_load_game() or retro_load_game_special().
                                            *
                                            * 'data' points to an array of retro_system_content_info_override
                                            * structs terminated by a { NULL, false, false } element.
                                            * If 'data' is NULL, no changes will be made to the frontend;
                                            * a core may therefore pass NULL in order to test whether
                                            * the RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE and
                                            * RETRO_ENVIRONMENT_GET_GAME_INFO_EXT callbacks are supported
                                            * by the frontend.
                                            *
                                            * For struct member descriptions, see the definition of
                                            * struct retro_system_content_info_override.
                                            *
                                            * Example:
                                            *
                                            * - struct retro_system_info:
                                            * {
                                            *    "My Core",                      // library_name
                                            *    "v1.0",                         // library_version
                                            *    "m3u|md|cue|iso|chd|sms|gg|sg", // valid_extensions
                                            *    true,                           // need_fullpath
                                            *    false                           // block_extract
                                            * }
                                            *
                                            * - Array of struct retro_system_content_info_override:
                                            * {
                                            *    {
                                            *       "md|sms|gg", // extensions
                                            *       false,       // need_fullpath
                                            *       true         // persistent_data
                                            *    },
                                            *    {
                                            *       "sg",        // extensions
                                            *       false,       // need_fullpath
                                            *       false        // persistent_data
                                            *    },
                                            *    { NULL, false, false }
                                            * }
                                            *
                                            * Result:
                                            * - Files of type m3u, cue, iso, chd will not be
                                            *   loaded by the frontend. Frontend will pass a
                                            *   valid path to the core, and core will handle
                                            *   loading internally
                                            * - Files of type md, sms, gg will be loaded by
                                            *   the frontend. A valid memory buffer will be
                                            *   passed to the core. This memory buffer will
                                            *   remain valid until retro_deinit() returns
                                            * - Files of type sg will be loaded by the frontend.
                                            *   A valid memory buffer will be passed to the core.
                                            *   This memory buffer will remain valid until
                                            *   retro_load_game() (or retro_load_game_special())
                                            *   returns
                                            *
                                            * NOTE: If an extension is listed multiple times in
                                            * an array of retro_system_content_info_override
                                            * structs, only the first instance will be registered
                                            */

#define RETRO_ENVIRONMENT_GET_GAME_INFO_EXT 66
                                           /* const struct retro_game_info_ext ** --
                                            * Allows an implementation to fetch extended game
                                            * information, providing additional content path
                                            * and memory buffer status details.
                                            * This function may only be called inside
                                            * retro_load_game() or retro_load_game_special().
                                            * If callback returns false, extended game information
                                            * is unsupported by the frontend. In this case, only
                                            * regular retro_game_info will be available.
                                            * RETRO_ENVIRONMENT_GET_GAME_INFO_EXT is guaranteed
                                            * to return true if RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE
                                            * returns true.
                                            *
                                            * 'data' points to an array of retro_game_info_ext structs.
                                            *
                                            * For struct member descriptions, see the definition of
                                            * struct retro_game_info_ext.
                                            *
                                            * - If function is called inside retro_load_game(),
                                            *   the retro_game_info_ext array is guaranteed to
                                            *   have a size of 1 - i.e. the returned pointer may
                                            *   be used to access directly the members of the
                                            *   first retro_game_info_ext struct, for example:
                                            *
                                            *      struct retro_game_info_ext *game_info_ext;
                                            *      if (environ_cb(RETRO_ENVIRONMENT_GET_GAME_INFO_EXT, &game_info_ext))
                                            *         printf("Content Directory: %s\n", game_info_ext->dir);
                                            *
                                            * - If the function is called inside retro_load_game_special(),
                                            *   the retro_game_info_ext array is guaranteed to have a
                                            *   size equal to the num_info argument passed to
                                            *   retro_load_game_special()
                                            */

/**
 * Defines a set of core options that can be shown and configured by the frontend,
 * so that the player may customize their gameplay experience to their liking.
 *
 * @note This environment call is intended to replace
 * \c RETRO_ENVIRONMENT_SET_VARIABLES and \c RETRO_ENVIRONMENT_SET_CORE_OPTIONS,
 * and should only be called if \c RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION
 * returns an API version of at least 2.
 *
 * This should be called the first time as early as possible,
 * ideally in \c retro_set_environment (but \c retro_load_game is acceptable).
 * It may then be called again later to update
 * the core's options and their associated values,
 * as long as the number of options doesn't change
 * from the number given in the first call.
 *
 * The core can retrieve option values at any time with \c RETRO_ENVIRONMENT_GET_VARIABLE.
 * If a saved value for a core option doesn't match the option definition's values,
 * the frontend may treat it as incorrect and revert to the default.
 *
 * Core options and their values are usually defined in a large static array,
 * but they may be generated at runtime based on the loaded game or system state.
 * Here are some use cases for that:
 *
 * @li Selecting a particular file from one of the
 *     \ref RETRO_ENVIRONMENT_GET_ASSET_DIRECTORY "frontend's"
 *     \ref RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY "content"
 *     \ref RETRO_ENVIRONMENT_GET_CORE_ASSETS_DIRECTORY "directories",
 *     such as a memory card image or figurine data file.
 * @li Excluding options that are not relevant to the current game,
 *     for cores that define a large number of possible options.
 * @li Choosing a default value at runtime for a specific game,
 *     such as a BIOS file whose region matches that of the loaded content.
 *
 * @note A guiding principle of libretro's API design is that
 * all common interactions (gameplay, menu navigation, etc.)
 * should be possible without a keyboard.
 * This implies that cores should keep the number of options and values
 * as low as possible.
 *
 * @param[in] data <tt>const struct retro_core_options_v2 *</tt>.
 * Pointer to a core's options and their associated categories.
 * May be \c NULL, in which case the frontend will remove all existing core options.
 * The frontend must maintain its own copy of this object,
 * including all strings and subobjects.
 * @return \c true if this environment call is available
 * and the frontend supports categories.
 * Note that this environment call is guaranteed to successfully register
 * the provided core options,
 * so the return value does not indicate success or failure.
 *
 * @see retro_core_options_v2
 * @see retro_core_option_v2_category
 * @see retro_core_option_v2_definition
 * @see RETRO_ENVIRONMENT_GET_VARIABLE
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL
 */
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2 67

/**
 * A variant of \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 * that supports internationalization.
 *
 * This should be called instead of \c RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 * if the core provides translations for its options.
 * General use is largely the same,
 * but see \ref retro_core_options_v2_intl for some important details.
 *
 * @param[in] data <tt>const struct retro_core_options_v2_intl *</tt>.
 * Pointer to a core's option values and categories,
 * plus a translation for each option and category.
 * @see retro_core_options_v2_intl
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 */
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL 68

/**
 * Registers a callback that the frontend can use
 * to notify the core that at least one core option
 * should be made hidden or visible.
 * Allows a frontend to signal that a core must update
 * the visibility of any dynamically hidden core options,
 * and enables the frontend to detect visibility changes.
 * Used by the frontend to update the menu display status
 * of core options without requiring a call of retro_run().
 * Must be called in retro_set_environment().
 *
 * @param[in] data <tt>const struct retro_core_options_update_display_callback *</tt>.
 * The callback that the frontend should use.
 * May be \c NULL, in which case the frontend will unset any existing callback.
 * Can be used to query visibility support.
 * @return \c true if this environment call is available,
 * even if \c data is \c NULL.
 * @see retro_core_options_update_display_callback
 */
#define RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK 69

/**
 * Forcibly sets a core option's value.
 *
 * After changing a core option value with this callback,
 * it will be reflected in the frontend
 * and \ref RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE will return \c true.
 * \ref retro_variable::key must match
 * a \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2 "previously-set core option",
 * and \ref retro_variable::value must match one of its defined values.
 *
 * Possible use cases include:
 *
 * @li Allowing the player to set certain core options
 *     without entering the frontend's option menu,
 *     using an in-core hotkey.
 * @li Adjusting invalid combinations of settings.
 * @li Migrating settings from older releases of a core.
 *
 * @param[in] data <tt>const struct retro_variable *</tt>.
 * Pointer to a single option that the core is changing.
 * May be \c NULL, in which case the frontend will return \c true
 * to indicate that this environment call is available.
 * @return \c true if this environment call is available
 * and the option named by \c key was successfully
 * set to the given \c value.
 * \c false if the \c key or \c value fields are \c NULL, empty,
 * or don't match a previously set option.
 *
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 * @see RETRO_ENVIRONMENT_GET_VARIABLE
 * @see RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE
 */
#define RETRO_ENVIRONMENT_SET_VARIABLE 70

#define RETRO_ENVIRONMENT_GET_THROTTLE_STATE (71 | RETRO_ENVIRONMENT_EXPERIMENTAL)
                                           /* struct retro_throttle_state * --
                                            * Allows an implementation to get details on the actual rate
                                            * the frontend is attempting to call retro_run().
                                            */

/**
 * Returns information about how the frontend will use savestates.
 *
 * @param[out] data <tt>retro_savestate_context *</tt>.
 * Pointer to the current savestate context.
 * May be \c NULL, in which case the environment call
 * will return \c true to indicate its availability.
 * @returns \c true if the environment call is available,
 * even if \c data is \c NULL.
 * @see retro_savestate_context
 */
#define RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT (72 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Registers same-instance savestate lifetime callbacks.
 * Called from retro_set_environment or retro_init, on the core thread.
 *
 * @param[in] data <tt>const struct retro_savestate_lifetime *</tt>.
 * The frontend copies the callbacks and keeps them until core deinitialization.
 * @returns true if the frontend accepts the registration.
 * @see retro_savestate_lifetime
 * @see RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED
 */
#define RETRO_ENVIRONMENT_SET_SAVESTATE_LIFETIME (105 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Queries what the frontend will do with the state the current
 * retro_run() produces. Independent of lifetime registration.
 *
 * @param[out] data <tt>enum retro_execution_phase *</tt>,
 * or \c NULL to probe support.
 * @returns true if the query is supported. A frontend that never runs a
 * frame twice reports RETRO_EXECUTION_PHASE_RETAINED.
 * @see retro_execution_phase
 */
#define RETRO_ENVIRONMENT_GET_EXECUTION_PHASE (106 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Before calling \c SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, will query which interface is supported.
 *
 * Frontend looks at \c retro_hw_render_interface_type and returns the maximum supported
 * context negotiation interface version. If the \c retro_hw_render_interface_type is not
 * supported or recognized by the frontend, a version of 0 must be returned in
 * \c retro_hw_render_interface's \c interface_version and \c true is returned by frontend.
 *
 * If this environment call returns true with a \c interface_version greater than 0,
 * a core can always use a negotiation interface version larger than what the frontend returns,
 * but only earlier versions of the interface will be used by the frontend.
 *
 * A frontend must not reject a negotiation interface version that is larger than what the
 * frontend supports. Instead, the frontend will use the older entry points that it recognizes.
 * If this is incompatible with a particular core's requirements, it can error out early.
 *
 * @note Regarding backwards compatibility, this environment call was introduced after Vulkan v1
 * context negotiation. If this environment call is not supported by frontend, i.e. the environment
 * call returns \c false , only Vulkan v1 context negotiation is supported (if Vulkan HW rendering
 * is supported at all). If a core uses Vulkan negotiation interface with version > 1, negotiation
 * may fail unexpectedly. All future updates to the context negotiation interface implies that
 * frontend must support this environment call to query support.
 *
 * @param[out] data <tt>struct retro_hw_render_context_negotiation_interface *</tt>.
 * @return \c true if the environment call is available.
 * @see SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE
 * @see retro_hw_render_interface_type
 * @see retro_hw_render_context_negotiation_interface
 */
#define RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT (73 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Asks the frontend whether JIT compilation can be used.
 * Primarily used by iOS and tvOS.
 * @param[out] data <tt>bool *</tt>.
 * Set to \c true if the frontend has verified that JIT compilation is possible.
 * @return \c true if the environment call is available.
 */
#define RETRO_ENVIRONMENT_GET_JIT_CAPABLE 74

/**
 * Returns an interface that the core can use to receive microphone input.
 *
 * @param[out] data <tt>retro_microphone_interface *</tt>.
 * Pointer to the microphone interface.
 * @return \true if microphone support is available,
 * even if no microphones are plugged in.
 * \c false if microphone support is disabled unavailable,
 * or if \c data is \c NULL.
 * @see retro_microphone_interface
 */
#define RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE (75 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/* Environment 76 was an obsolete version of RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE.
* It was not used by any known core at the time, and was removed from the API. */

/**
 * Returns the device's current power state as reported by the frontend.
 *
 * This is useful for emulating the battery level in handheld consoles,
 * or for reducing power consumption when on battery power.
 *
 * @note This environment call describes the power state for the entire device,
 * not for individual peripherals like controllers.
 *
 * @param[out] data <struct retro_device_power *>.
 * Indicates whether the frontend can provide this information, even if the parameter
 * is \c NULL. If the frontend does not support this functionality, then the provided
 * argument will remain unchanged.
 * @return \c true if the environment call is available.
 * @see retro_device_power
 */
#define RETRO_ENVIRONMENT_GET_DEVICE_POWER (77 | RETRO_ENVIRONMENT_EXPERIMENTAL)

#define RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE 78
                                           /* const struct retro_netpacket_callback * --
                                            * When set, a core gains control over network packets sent and
                                            * received during a multiplayer session. This can be used to
                                            * emulate multiplayer games that were originally played on two
                                            * or more separate consoles or computers connected together.
                                            *
                                            * The frontend will take care of connecting players together,
                                            * and the core only needs to send the actual data as needed for
                                            * the emulation, while handshake and connection management happen
                                            * in the background.
                                            *
                                            * When two or more players are connected and this interface has
                                            * been set, time manipulation features (such as pausing, slow motion,
                                            * fast forward, rewinding, save state loading, etc.) are disabled to
                                            * avoid interrupting communication.
                                            *
                                            * Should be set in either retro_init or retro_load_game, but not both.
                                            *
                                            * When not set, a frontend may use state serialization-based
                                            * multiplayer, where a deterministic core supporting multiple
                                            * input devices does not need to take any action on its own.
                                            */

/**
 * Returns the device's current power state as reported by the frontend.
 * This is useful for emulating the battery level in handheld consoles,
 * or for reducing power consumption when on battery power.
 *
 * The return value indicates whether the frontend can provide this information,
 * even if the parameter is \c NULL.
 *
 * If the frontend does not support this functionality,
 * then the provided argument will remain unchanged.
 * @param[out] data <tt>retro_device_power *</tt>.
 * Pointer to the information that the frontend returns about its power state.
 * May be \c NULL.
 * @return \c true if the environment call is available,
 * even if \c data is \c NULL.
 * @see retro_device_power
 * @note This environment call describes the power state for the entire device,
 * not for individual peripherals like controllers.
*/
#define RETRO_ENVIRONMENT_GET_DEVICE_POWER (77 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns the "playlist" directory of the frontend.
 *
 * This directory can be used to store core generated playlists, in case
 * this internal functionality is available (e.g. internal core game detection
 * engine).
 *
 * @param[out] data <tt>const char **</tt>.
 * May be \c NULL. If so, no such directory is defined, and it's up to the
 * implementation to find a suitable directory.
 * @return \c true if the environment call is available.
 */
#define RETRO_ENVIRONMENT_GET_PLAYLIST_DIRECTORY 79

/**
 * Returns the "file browser" start directory of the frontend.
 *
 * This directory can serve as a start directory for the core in case it
 * provides an internal way of loading content.
 *
 * @param[out] data <tt>const char **</tt>.
 * May be \c NULL. If so, no such directory is defined, and it's up to the
 * implementation to find a suitable directory.
 * @return \c true if the environment call is available.
 */
#define RETRO_ENVIRONMENT_GET_FILE_BROWSER_START_DIRECTORY 80

/**
 * Returns the audio sample rate the frontend is targeting, in Hz.
 * The intended use case is for the core to use the result to select an ideal sample rate.
 *
 * @param[out] data <tt>unsigned *</tt>.
 * Pointer to the \c unsigned integer in which the frontend will store its target sample rate.
 * Behavior is undefined if \c data is <tt>NULL</tt>.
 * @return \c true if this environment call is available,
 * regardless of the value returned in \c data.
*/
#define RETRO_ENVIRONMENT_GET_TARGET_SAMPLE_RATE (81 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Returns the local player's netplay client index when using frontend-managed
 * multiplayer/rollback netplay.
 *
 * @param[out] data <tt>unsigned *</tt>.
 * Pointer to an unsigned integer where the frontend stores the local client index.
 * 0 indicates host. Values > 0 indicate connected clients.
 * @return \\c true if the environment call is available and value was written,
 * \\c false otherwise.
*/
#define RETRO_ENVIRONMENT_GET_NETPLAY_CLIENT_INDEX (82 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Allocates a region of executable memory, optionally dual-mapped.
 *
 * The frontend allocates memory suitable for JIT code generation and returns
 * it to the core.  The returned mode tells the core how to use the memory:
 *
 *  - \c RETRO_EXEC_MEM_MODE_UNRESTRICTED: The platform has no restrictions
 *    on executable memory.  The core should self-allocate.  Do not call
 *    this environment with a non-zero size in this mode.
 *  - \c RETRO_EXEC_MEM_MODE_RWX: Single mapping, read-write-execute.
 *    \c rx and \c rw point to the same region.
 *  - \c RETRO_EXEC_MEM_MODE_WX_TOGGLE: Single mapping, write XOR execute.
 *    \c rx and \c rw point to the same region; the core must toggle
 *    protections itself (e.g. mprotect) before writing or executing.
 *  - \c RETRO_EXEC_MEM_MODE_DUAL_MAP: Separate read-execute and read-write
 *    mappings of the same physical pages.  The core writes through \c rw
 *    and executes from \c rx.
 *
 * Returned memory is page-aligned.  The frontend tracks all allocations
 * and frees any outstanding ones when the core is unloaded.
 *
 * The core sets \c version and \c size before calling.  The frontend fills
 * in \c mode, \c rx, and \c rw on success.
 *
 * If \c size is 0, this is a probe: the frontend returns \c true and sets
 * \c mode to indicate what kind of memory it would provide, but does not
 * allocate.  \c rx and \c rw will be NULL.  Cores can use this to decide
 * whether to take a JIT code path before committing to an allocation.
 *
 * @param[in,out] data <tt>struct retro_exec_mem_alloc *</tt>.
 * @return \c true if the allocation succeeded, \c false otherwise.
 *         If the frontend does not support this call, returns \c false
 *         and the core should fall back to managing its own executable memory.
 * @see retro_exec_mem_alloc
 * @see RETRO_ENVIRONMENT_EXEC_MEM_FREE
 */
#define RETRO_ENVIRONMENT_EXEC_MEM_ALLOC 83

/**
 * Frees a region of executable memory previously allocated with
 * \c RETRO_ENVIRONMENT_EXEC_MEM_ALLOC.
 *
 * This is optional; the frontend will free all outstanding allocations
 * when the core is unloaded.  Cores that never need to release memory
 * mid-session need not call this.
 *
 * @param[in] data <tt>struct retro_exec_mem_free *</tt>.
 * @return \c true if the memory was freed, \c false otherwise.
 * @see retro_exec_mem_free
 * @see RETRO_ENVIRONMENT_EXEC_MEM_ALLOC
 */
#define RETRO_ENVIRONMENT_EXEC_MEM_FREE  84

/**
 * Queries whether the frontend can accept audio samples in 32-bit
 * native-endian IEEE-754 float format, and, if so, obtains a float
 * sample-batch callback the core may use in place of the standard
 * int16 \c retro_audio_sample_batch_t callback.
 *
 * Rationale: frontend resamplers and DSP chains operate on float, and
 * most modern audio drivers expose a native float output path. A core
 * whose audio is float-native (e.g. one with a float software mixer or
 * a float decoder) currently has to squash its output down to int16 at
 * the libretro boundary, only for the frontend to immediately widen it
 * back to float. Negotiating float output here removes that redundant
 * int16<->float round-trip on both sides of the boundary.
 *
 * On success the frontend sets \c batch in the supplied
 * \c retro_audio_sample_float_callback. The core may call that function
 * from within \c retro_run() (or from the audio callback registered via
 * \c RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK), passing interleaved stereo
 * frames of float samples normalized to the range [-1.0, 1.0]. The
 * return value has the same meaning as \c retro_audio_sample_batch_t.
 *
 * Contract:
 *  - The core must commit to a single output format for the lifetime of
 *    a loaded game; it must not mix int16 and float batch calls. Perform
 *    negotiation once, during \c retro_load_game() (after any
 *    \c RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK call).
 *  - If this returns \c false the core must keep using the int16
 *    \c retro_audio_sample_batch_t / \c retro_audio_sample_t callbacks.
 *  - The \c batch function pointer is owned by the frontend and remains
 *    valid until \c retro_unload_game().
 *  - Frontends that do not recognize this call return \c false, so older
 *    frontends transparently keep the int16 path.
 *
 * @param[out] data <tt>struct retro_audio_sample_float_callback *</tt>.
 * @return \c true if float audio output is supported, \c false otherwise.
 * @see retro_audio_sample_batch_float_t
 * @see retro_audio_sample_float_callback
 */
#define RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT (85 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Queries how much system memory the frontend has available.
 *
 * A core may use this to size large internal allocations (a memory pool,
 * heap or asset cache) to the running machine instead of to a fixed
 * compile-time default. The reported values are advisory snapshots: \c free
 * in particular may include reclaimable cache and can change immediately
 * after the call, so a core should take a fraction of it and clamp the
 * result -- it must never assume it can allocate the whole amount.
 *
 * Frontends that do not implement this return \c false, in which case the
 * core is expected to fall back to its own defaults.
 *
 * @param[out] data <tt>struct retro_memory_status *</tt>.
 * @return \c true if the frontend filled in the structure, \c false otherwise.
 * @see retro_memory_status
 */
#define RETRO_ENVIRONMENT_GET_MEMORY_STATUS (86 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Legacy compatibility shim to RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS.
 * Cores should avoid using this, as it is not as well-supported.
 *
 * @see RETRO_SERIALIZATION_QUIRK
 */
#define RETRO_ENVIRONMENT_SET_SERIALIZATION_QUIRKS_2 87

/**
 * Queries the frontend's HDR presentation contract.
 * Call from the emulation thread, as with video format negotiation.
 * data points to struct retro_hdr_metadata. The caller zeroes it and sets
 * version = 1 and size = sizeof(struct retro_hdr_metadata) before calling.
 * Unknown versions and undersized buffers return false without modification.
 * Larger buffers are accepted; bytes beyond the version-1 layout are untouched.
 * Re-query after presentation or settings changes. This replaces experimental
 * commands 88-92; those numbers must not be reused.
 */
#define RETRO_ENVIRONMENT_GET_HDR_METADATA (101 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Queries presentation state and optional display capabilities together.
 * data points to struct retro_display_metadata, with version = 1 and size set
 * by the caller as above. The frontend fills the nested HDR header itself.
 * Unknown geometry/capabilities are zero. No raw EDID or display identity is
 * exposed. The HDR block describes presentation, not panel capability.
 */
#define RETRO_ENVIRONMENT_GET_DISPLAY_METADATA (102 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/* Native core-input formats, independent of output mode or display bit depth. */
#define RETRO_HDR_SOURCE_FORMAT_HDR10_2101010 (1u << 0)
/* RETRO_PIXEL_FORMAT_SCRGB_RGBA16F core input.
 * Do not advertise solely because an FP16 output framebuffer exists. */
#define RETRO_HDR_SOURCE_FORMAT_SCRGB_RGBA16F (1u << 1)

struct retro_hdr_metadata
{
   unsigned version;
   unsigned size;
   /* 0 = SDR or no active output, 1 = PQ Rec.2020, 2 = linear Rec.709. */
   unsigned output_mode;
   /* RETRO_HDR_SOURCE_FORMAT_* mask; zero means none known.
    * Before video init this reports configured capability; SET_PIXEL_FORMAT
    * must still accept the requested format. Ignore unknown bits. */
   uint32_t source_formats;
   float paper_white_nits;
   /* Effective frontend target, including a display-peak override. */
   float max_nits;
   float min_nits;
   /* SDR expansion: 0 accurate, 1 expanded, 2 P3, 3 unrotated. */
   unsigned expand_gamut;
   /* Content light levels, zero when unknown; never inferred from peak. */
   float max_cll;
   float max_fall;
   /* H.273 codes; zero when unspecified. Linear transfer is 8, PQ is 16. */
   unsigned color_primaries;
   unsigned transfer_function;
   /* For accepted HDR10_2101010 input: no creative curve, paper-white scale
    * or SDR gamut expansion. PQ-to-linear/gamut conversion remains required
    * for scRGB. Does not override a shader preset's existing contract. */
   bool passthrough;
   /* 0 = full-spectrum rational; other operators are not implemented. */
   unsigned tonemap_operator;
   uint32_t reserved[8];
};

struct retro_display_geometry
{
   unsigned native_width;
   unsigned native_height;
   unsigned width_mm;
   unsigned height_mm;
   unsigned refresh_min_mHz;
   unsigned refresh_max_mHz;
};

struct retro_display_color_caps
{
   float peak_nits;
   float min_nits;
   float max_frame_avg_nits;
   /* CIE xy / 10000: Rx,Ry,Gx,Gy,Bx,By,Wx,Wy. All zero = unknown. */
   uint16_t primaries_xy[8];
   /* Bit 0 SDR, bit 1 PQ, bit 2 HLG. Zero = unknown. */
   unsigned supported_eotf_mask;
   unsigned edid_gamma_x100;
   /* 0 unknown, 1 user, 2 EDID/CTA, 3 platform API. */
   unsigned capability_source;
};

struct retro_display_metadata
{
   unsigned version;
   unsigned size;
   struct retro_display_geometry geo;
   struct retro_hdr_metadata hdr;
   struct retro_display_color_caps caps;
};

/**
 * Negotiates multi-channel audio output.
 *
 * The classic batch callbacks carry interleaved stereo. A core whose
 * source has more channels - a console with discrete surround, a
 * media player, an arcade board with a distinct rear pair - has had
 * to fold them to two at the libretro boundary. This call hands the
 * core a pair of batch entry points that take a frame of any of the
 * layouts below, so the channels reach the frontend as they are;
 * what happens to them then is the frontend's: sent discretely to a
 * device that has those speakers, folded to stereo for one that does
 * not, folded and re-expanded as the user's settings say.
 *
 * On success the frontend fills the supplied
 * \c retro_audio_sample_multi_callback: \c batch_int16 always, and
 * \c batch_float when it also answers \c true to
 * \c RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT (a core wanting
 * float should query that first; a NULL \c batch_float means int16
 * only). Either function takes interleaved frames of \c channels
 * samples, in the ascending-bit order of \c layout - front left,
 * front right, front centre, LFE, back left, back right, ...
 * - which is the order the WAVEFORMATEXTENSIBLE channel mask, ALSA,
 * SDL and the WAV format use. \c channels must equal the number of
 * bits set in \c layout. The return value has the meaning of
 * \c retro_audio_sample_batch_t.
 *
 * Contract:
 *  - Negotiate once, during \c retro_load_game(). The layout may
 *    change from call to call (a game switching from stereo to 5.1),
 *    but the core commits to one sample format for the loaded game,
 *    as with the float call, and does not mix these entry points
 *    with the classic ones.
 *  - A layout with a bit the frontend does not know, or more than
 *    eight channels, is refused: the call returns 0 frames. Cores
 *    should use the \c RETRO_AUDIO_LAYOUT_ constants.
 *  - The function pointers are owned by the frontend and remain
 *    valid until \c retro_unload_game().
 *  - Frontends that do not recognise this call return \c false; the
 *    core keeps folding to stereo and using the classic callbacks.
 *
 * @param[out] data <tt>struct retro_audio_sample_multi_callback *</tt>.
 * @return \c true if multi-channel output is supported, \c false otherwise.
 * @see retro_audio_sample_multi_callback
 * @see RETRO_AUDIO_SPEAKER_FRONT_LEFT
 */
#define RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_MULTI (94 | RETRO_ENVIRONMENT_EXPERIMENTAL)

enum retro_vr_reference_space {
   RETRO_VR_REFERENCE_SPACE_LOCAL = 0,  /* seated: origin = head at session start/recenter */
   RETRO_VR_REFERENCE_SPACE_STAGE = 1,  /* standing: origin = floor */
   RETRO_VR_REFERENCE_SPACE_DUMMY = INT_MAX
};

/**
 * Describes how the frame the core passes to \c retro_video_refresh_t
 * divides into views: the screens of a multi-screen system and the eyes
 * of a stereo image.
 *
 * The core keeps drawing every view into its one frame, packed however it
 * likes, and this call says where each view is. A frontend that presents
 * views lays them out, shades and composes them itself. Any other frontend
 * shows the packed frame as it is, so the core needs no second code path.
 *
 * Rules. The frontend refuses a map that breaks one, except those marked
 * "Left out": a screen that breaks only those is left out and the rest of
 * the map is accepted.
 *  - Call from \c retro_load_game() or \c retro_run(). The map applies from
 *    the next \c retro_video_refresh_t call and the frontend copies it.
 *    Cores should send it every \c retro_run(): an unchanged map costs a
 *    comparison, and resending covers state loads and run-ahead. A map
 *    sent from \c retro_load_game() is checked against the status at that
 *    time, which may read 0 there, so the core sends it again from
 *    \c retro_run().
 *  - \c RETRO_ENVIRONMENT_SET_ROTATION applies at once. A core that
 *    changes rotation while a map is in effect calls it and sends the
 *    matching map in the same \c retro_run(), before the frame it
 *    describes. Where the frontend draws on a thread of its own, one frame
 *    already queued may be drawn at the new rotation with the old
 *    rectangles; only a core that changes rotation while it uses UPRIGHT
 *    screens or rectangles that depend on rotation meets this.
 *  - Everything the map points at (views, screens, names, image structs,
 *    and pixels that are not a lent buffer) is read during the call and
 *    may be freed or changed once it returns. A name may change between
 *    maps, and a frontend may shorten a long one.
 *  - Rectangles are pixels in the frame of each refresh call (for a
 *    hardware frame, the \c width and \c height passed to the refresh
 *    call), measured from the top-left of the image as displayed. A GL core
 *    rendering bottom-up still measures \c y from the top. Width and height
 *    are non-zero. Rectangles may overlap. A frame that some rectangle does
 *    not fit inside is shown as the packed frame; the map applies again to
 *    the next frame they all fit.
 *  - A refresh call with NULL data repeats the last frame, and its views
 *    keep the rectangles that frame was shown with. Everything else in a
 *    newer map applies from that call: names, \c show, \c state, flags
 *    and images. A core that changes rectangles sends a frame with data.
 *    A screen with views not drawn in the last frame is drawn black until
 *    the next frame with data.
 *  - \c num_views is 1 to \c RETRO_VIDEO_VIEWS_MAX, or 0 to clear the map,
 *    in which case \c views may be NULL.
 *    Screens number from 0 with no gaps; screen 0 is the primary. Each
 *    screen has one \c RETRO_VIDEO_VIEW_EYE_NONE view, or one
 *    \c RETRO_VIDEO_VIEW_EYE_LEFT and one \c RETRO_VIDEO_VIEW_EYE_RIGHT view
 *    of equal width and height.
 *  - \c aspect_ratio is the view's display aspect ratio in the frame's
 *    orientation, before \c RETRO_ENVIRONMENT_SET_ROTATION: for a view the
 *    rotation turns, the aspect of its pixels as drawn, which the frontend
 *    inverts for an odd rotation. At or below zero means \c width /
 *    \c height. Above zero it must be from 0.01 to 100, or the map is
 *    invalid. An image's \c aspect_ratio reads the same way; an image
 *    screen that is not a LAYER is never turned, so its aspect is as
 *    displayed.
 *  - \c retro_game_geometry keeps describing the whole packed frame.
 *    \c RETRO_ENVIRONMENT_SET_ROTATION rotates each view on its own,
 *    except on a \c RETRO_VIDEO_SCREEN_FLAG_UPRIGHT screen.
 *  - Touch and light gun coordinates stay in packed-frame terms. A touch
 *    on any copy of a screen is reported inside that screen's
 *    \c RETRO_VIDEO_VIEW_EYE_NONE or \c RETRO_VIDEO_VIEW_EYE_LEFT view, at
 *    the same fraction of its width and height as the touch is across the
 *    screen as displayed. Rotation is not undone: x follows the display's
 *    horizontal axis, as it does for a frame without views, so a core that
 *    sets a rotation turns the point itself on a screen the rotation turns.
 *  - Without \c RETRO_VIDEO_VIEWS_FLAG_SCREENS, or with \c num_screens 0,
 *    the map has no screen information: \c screens may be NULL and the
 *    rules above apply unchanged.
 *  - With \c num_screens from 1 to \c RETRO_VIDEO_SCREENS_MAX, it is the
 *    screen count and \c screens[n] describes screen n. Every view's
 *    \c screen is below it. The rule above on each screen's views holds
 *    only for screens with views: an ABSENT screen may have none.
 *  - A screen number names the same display for as long as content is
 *    loaded, and the same display each time the core runs wherever it
 *    can (a VMU in port A is screen 1 whether or not one is plugged in),
 *    because a frontend remembers the user's choices by screen number. A
 *    core never renumbers screens to move them; it uses \c order,
 *    \c swap_with and \c RETRO_VIDEO_SCREEN_STATE_ABSENT. \c num_screens
 *    may change between maps; a display that can return stays in the
 *    count as ABSENT.
 *  - A screen with an \c image has no views and is
 *    \c RETRO_VIDEO_VIEW_EYE_NONE and \c RETRO_VIDEO_SCREEN_FLAG_NO_INPUT
 *    in effect (its pixels are not in the frame input is measured in).
 *    Left out: an image screen while \c RETRO_VIDEO_VIEWS_STATUS_IMAGES
 *    is not set.
 *  - A screen without an image that is ACTIVE or BLANK has views, by the
 *    rule above. A BLANK screen's rectangle gives its size; its pixels are
 *    not read. An ABSENT screen may have no views and no image.
 *  - \c show and \c state hold one of their \c RETRO_VIDEO_SCREEN_SHOW_
 *    and \c RETRO_VIDEO_SCREEN_STATE_ values. Any other value makes the
 *    map invalid, as an unknown eye does.
 *  - \c state is the core's and the user cannot override it; \c show is
 *    a default the user can. An ABSENT screen is not drawn whatever the
 *    user chose, and a HIDDEN screen stays hidden while ACTIVE.
 *  - A frontend ignores bits of \c retro_video_views::flags and of
 *    \c retro_video_screen::flags that it does not know.
 *  - \c base is below \c num_screens. With \c RETRO_VIDEO_SCREEN_SHOW_OVER,
 *    \c base is not the screen itself and names a screen whose own show is
 *    not OVER.
 *  - \c anchor is 0 to 8. \c size is finite and not negative, and at most
 *    1 with \c RETRO_VIDEO_SCREEN_SHOW_OVER; it is ignored when \c base is
 *    the screen itself. \c opacity is from 0 to 1.
 *  - \c RETRO_VIDEO_SCREEN_FLAG_PRIVATE needs a non-zero \c owners.
 *  - \c swap_with is 0, or from 1 to \c num_screens and not the screen
 *    itself. A screen belongs to at most one pair; one side declaring the
 *    pair is enough, and two sides that disagree make the map invalid.
 *  - \c order is 0 on every screen or non-zero on every screen, counting
 *    only screens whose \c show is not LAYER. Equal values are placed in
 *    screen-number order.
 *  - \c RETRO_ENVIRONMENT_SET_ROTATION does not turn a screen with
 *    \c RETRO_VIDEO_SCREEN_FLAG_UPRIGHT, nor an image screen that is not
 *    a LAYER. \c anchor and \c size are measured on the display, after
 *    rotation.
 *  - Left out: a screen with \c RETRO_VIDEO_SCREEN_FLAG_UPRIGHT that the
 *    frontend cannot draw upright, while the core's rotation (set with
 *    \c RETRO_ENVIRONMENT_SET_ROTATION, not the user's setting) is not 0.
 *    The screen is left out on every frame the core is turned; its bit
 *    follows the rotation set when the map arrives, so a core calls
 *    \c RETRO_ENVIRONMENT_SET_ROTATION first. An image screen that is not
 *    a LAYER is never turned and is not affected.
 *  - An image's \c width and \c height are non-zero and \c pitch is at
 *    least \c width times the pixel size. When \c data is a lent buffer,
 *    it is the one lent for that screen, \c width, \c height and
 *    \c format equal those passed to
 *    \c RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER and \c pitch is the one
 *    it returned; \c data points nowhere else into a buffer of the
 *    frontend's. Left out: a \c format the frontend does not take (it
 *    takes \c RETRO_PIXEL_FORMAT_XRGB8888 and
 *    \c RETRO_PIXEL_FORMAT_RGB565; formats are an open list, as blends
 *    are), an image larger than it supports, and pixels it cannot take
 *    for want of memory.
 *  - The frontend keeps a screen's last image until an accepted map that
 *    does not leave the screen out has no image for it (a map with
 *    \c num_views 0 has none), or content unloads. Nothing else drops
 *    it: not BLANK, not ABSENT with the image still set, not a refused
 *    map, not a map that leaves the screen out, not a restart of the
 *    video driver.
 *  - NULL \c data needs the image the frontend holds. Left out: NULL
 *    \c data for a screen whose image it does not hold, or with a
 *    \c serial other than the last one it took. With an unchanged
 *    \c serial, \c data is not read. A change of size or format comes
 *    with a new \c serial.
 *  - \c serial is the core's own counter, not emulated state: it is not
 *    saved in a savestate. After a state load the core changes it if the
 *    pixels differ from the ones it last sent. Changing it on every load
 *    is correct too, at an upload per frame under run-ahead and rewind.
 *  - \c show may be \c RETRO_VIDEO_SCREEN_SHOW_LAYER. A LAYER's \c base
 *    is not the screen itself and names a screen whose own show is SHOWN
 *    or HIDDEN: the stack's root. The root and every LAYER whose \c base
 *    it is form one stack. There are no stacks within stacks.
 *  - A stack starts as opaque black. The root is drawn first, as
 *    \c RETRO_VIDEO_SCREEN_BLEND_NONE, then each drawn layer in \c z
 *    order, equal values in screen-number order.
 *  - Left out: a LAYER whose \c blend the frontend does not draw,
 *    including a value it does not know. \c blend and an image's
 *    \c format are the screen fields where an unknown value does not
 *    refuse the map, which keeps their lists open.
 *  - On a LAYER, \c x, \c y, \c width and \c height are finite and from
 *    -64 to 64. \c width and \c height are both 0 (the rectangle is
 *    \c base's extent, and \c x and \c y are ignored) or both above 0,
 *    except on a LAYER with an image, where one may be 0 and the other
 *    above 0.
 *  - That zero side is derived from the image's aspect (its
 *    \c aspect_ratio above 0, else the image's \c width / \c height)
 *    and the root's aspect, both in the rectangle's frame, so the image
 *    keeps its shape whatever the root's aspect. The coordinate on that
 *    axis, \c x for a derived width and \c y for a derived height, is
 *    then the rectangle's centre, not its edge. A derived side is held
 *    at 64.
 *  - On a LAYER, \c swap_with and \c group are 0, and \c opacity 0 is
 *    full. \c size, \c anchor, \c order, EMPHASIS, GROUP_VERTICAL and
 *    INTEGER are ignored; UPRIGHT is honoured. LAYER_OFF is ignored on a
 *    screen that is not a LAYER.
 *  - A core sends LAYER screens only while some
 *    \c RETRO_VIDEO_VIEWS_STATUS_BLEND_ flag is set. A frontend that knows
 *    LAYER accepts them at any time and leaves out those it does not draw.
 *  - A layer the core cannot draw (no art file for this game, a lamp it
 *    does not emulate) keeps its screen number as an ABSENT LAYER with no
 *    image and a zero rectangle. An ABSENT layer keeps its place in the
 *    stack's bounds, and a zero rectangle is the root's own extent, so
 *    the placeholder adds nothing to them.
 *  - \c RETRO_VIDEO_SCREEN_FORMAT_ARGB8888 is taken only on a LAYER's
 *    image, and only while the status flag of that layer's own \c blend
 *    is set; under ADD and MULTIPLY the alpha weights the colour. Left
 *    out: a screen with it elsewhere, as an image screen is while
 *    \c RETRO_VIDEO_VIEWS_STATUS_IMAGES is not set.
 *  - A stack turns as one, except its UPRIGHT layers.
 *    \c RETRO_ENVIRONMENT_SET_ROTATION turns the root and every layer
 *    without UPRIGHT together, about the stack, image layers included;
 *    their rectangles are in the root's frame before rotation. It does
 *    not turn a layer with UPRIGHT, whose rectangle is in the root's
 *    displayed frame, after rotation. Each layer has its own flags.
 *  - Under an UPRIGHT root, or an image root, nothing in the stack turns.
 *    The root's frame is then also its displayed frame, so UPRIGHT on its
 *    layers changes nothing.
 *  - The user's rotation setting turns the whole stack, UPRIGHT layers
 *    included.
 *  - Art at another orientation (a quarter turn off both frames, or
 *    mirrored) has no flag; the core turns it into one of the two frames
 *    itself.
 *  - \c x, \c y, \c width, \c height, \c blend, \c z and UPRIGHT may
 *    change between maps. A rectangle change moves the stack's bounds and
 *    re-flows its place; it is not for animation. A core that changes
 *    rotation sends its UPRIGHT layers' rectangles again, for the new
 *    displayed frame, in the same \c retro_run(), by the
 *    \c RETRO_ENVIRONMENT_SET_ROTATION rule above. A stack without
 *    UPRIGHT layers does not depend on rotation.
 *  - A screen that is left out is not drawn and, if it is a LAYER, is not
 *    in its stack's bounds; its number and the user's settings for it
 *    stay. Nothing is taken from it: not its pixels, not its \c serial,
 *    not a lent buffer handed in on it, whose lend stays open. An image
 *    the frontend holds for it is kept, so NULL \c data with the held
 *    \c serial draws it again once the screen is no longer left out.
 *    When \c screens_left_out is not NULL, the frontend sets that
 *    unsigned, on accepting the map, to the screens it left out, bit n
 *    for screen n; a refused map leaves it as it was. It names only
 *    screens this map's rules left out at the call: not the user's
 *    choices, not \c state, not an output that cannot draw a screen, not
 *    a status or rotation change after the call. A screen drawn OVER a
 *    left-out screen, and the layers of a left-out root, are not drawn
 *    either and have no bit of their own.
 *  - The frontend clears the map when content unloads.
 *
 * @param[in] data <tt>const struct retro_video_views *</tt>.
 * @return \c true if the map was accepted. A screen the frontend cannot
 * take is left out, not refused, and \c screens_left_out names it.
 * \c false for an invalid map, which leaves the previous map in effect,
 * or from a frontend that does not know this call. Either way the core
 * keeps sending the packed frame.
 * @see retro_video_views
 * @see RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS
 */
#define RETRO_ENVIRONMENT_SET_VIDEO_VIEWS (95 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Asks whether the frontend presents views, and whether it shows both eyes.
 *
 * The answer can change at any time (the user's stereo mode, HDR output,
 * the video driver), so a core asks every \c retro_run(), before it draws.
 * It is reliable from the first \c retro_run(): during
 * \c retro_load_game() it may read 0 where views are presented later, and
 * \c RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER may return false there, so
 * a core asks for its lends from \c retro_run() and sends its map there
 * again.
 *  - With \c RETRO_VIDEO_VIEWS_STATUS_PRESENTS, the core may pack its frame
 *    for views and send the map with \c RETRO_ENVIRONMENT_SET_VIDEO_VIEWS
 *    before the \c retro_video_refresh_t call of the frame it describes.
 *  - Without it, a core with layouts of its own uses them, and clears any
 *    map it sent by sending one with \c num_views 0.
 *  - With \c RETRO_VIDEO_VIEWS_STATUS_STEREO, a core with stereo content
 *    sends left/right pairs. A screen with no 3D content may still be one
 *    \c RETRO_VIDEO_VIEW_EYE_NONE view, which appears the same in both eyes.
 *  - Without it, the core sends one \c RETRO_VIDEO_VIEW_EYE_NONE view per
 *    screen and can skip rendering the second eye. A left/right pair sent
 *    anyway is shown as its left eye where views are presented, and within
 *    the packed frame elsewhere.
 *  - With \c RETRO_VIDEO_VIEWS_STATUS_SCREENS, the frontend honours each
 *    screen's name, show, state, \c RETRO_VIDEO_SCREEN_FLAG_NO_INPUT and
 *    \c RETRO_VIDEO_SCREEN_FLAG_UPRIGHT (a screen it cannot draw upright
 *    is left out while the core's rotation is not 0); the other fields of
 *    \c retro_video_screen are hints. A core that relies on HIDDEN or
 *    OVER sends its side screens only while this flag is set, and keeps
 *    its own overlay otherwise. A core that only adds names may send them
 *    always.
 *  - With \c RETRO_VIDEO_VIEWS_STATUS_IMAGES, the frontend draws image
 *    screens and lends buffers for them. Without it, image screens are
 *    left out of a map, not refused.
 *  - Neither SCREENS nor IMAGES depends on the core's rotation.
 *  - With a \c RETRO_VIDEO_VIEWS_STATUS_BLEND_ flag, the frontend draws
 *    LAYER screens with that blend. A core sends LAYER screens only while
 *    one is set.
 *
 * @param[out] data <tt>unsigned *</tt>. Set to a combination of the
 * \c RETRO_VIDEO_VIEWS_STATUS_ flags.
 * @return \c true if the call is recognised. A frontend that does not know
 * it returns \c false, which means no flags.
 * @see RETRO_ENVIRONMENT_SET_VIDEO_VIEWS
 */
#define RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS (96 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/* Flags of RETRO_ENVIRONMENT_GET_VIDEO_VIEWS_STATUS. PRESENTS: the frontend
 * would lay out a valid map sent now, whether or not one is set. STEREO:
 * both eyes are shown; only set together with PRESENTS. */
#define RETRO_VIDEO_VIEWS_STATUS_PRESENTS (1 << 0)
#define RETRO_VIDEO_VIEWS_STATUS_STEREO   (1 << 1)
/** A headset session is running and head tracking is available:
 * RETRO_ENVIRONMENT_GET_VR_FRAME_STATE and GET_VR_HEAD_POSE answer, and a
 * map with RETRO_VIDEO_VIEWS_FLAG_TRACKED becomes the head-tracked view.
 * Only set together with PRESENTS and STEREO. A core learns about a
 * headset from this bit only: SET_VIDEO_VIEWS returning true means the
 * map was accepted, headset or not. */
#define RETRO_VIDEO_VIEWS_STATUS_HMD      (1 << 2)
/* The frontend honours retro_video_views::screens: names, show, state,
 * RETRO_VIDEO_SCREEN_FLAG_NO_INPUT and RETRO_VIDEO_SCREEN_FLAG_UPRIGHT
 * (a screen it cannot draw upright is left out while the core's
 * rotation is not 0). Only set together with PRESENTS. */
#define RETRO_VIDEO_VIEWS_STATUS_SCREENS  (1 << 3)
/* The frontend draws image screens and lends buffers for them. Only set
 * together with SCREENS. An image screen is SDR sRGB whatever the frame's
 * pixel format: beside an HDR10_2101010 or SCRGB_RGBA16F frame the
 * frontend shows it at its SDR white (GET_HDR_METADATA's
 * paper_white_nits), or does not set this flag. */
#define RETRO_VIDEO_VIEWS_STATUS_IMAGES   (1 << 4)
/* The frontend draws LAYER screens with this blend in its main window.
 * Only set together with SCREENS. A layer whose blend has no flag set
 * is left out. A core sends LAYER screens only while one is set. */
#define RETRO_VIDEO_VIEWS_STATUS_BLEND_ALPHA    (1 << 5)
#define RETRO_VIDEO_VIEWS_STATUS_BLEND_ADD      (1 << 6)
#define RETRO_VIDEO_VIEWS_STATUS_BLEND_MULTIPLY (1 << 7)
#define RETRO_VIDEO_VIEWS_STATUS_BLEND_NONE     (1 << 8)

/* The eye a view shows; see RETRO_ENVIRONMENT_SET_VIDEO_VIEWS. */
#define RETRO_VIDEO_VIEW_EYE_NONE  0
#define RETRO_VIDEO_VIEW_EYE_LEFT  1
#define RETRO_VIDEO_VIEW_EYE_RIGHT 2

/* The most views one map may hold. */
#define RETRO_VIDEO_VIEWS_MAX      8
/* The most screens one map may describe. */
#define RETRO_VIDEO_SCREENS_MAX    8
/** The map's one LEFT and one RIGHT view were drawn from this frame's
 * RETRO_ENVIRONMENT_GET_VR_FRAME_STATE eye poses and fields of view.
 * While RETRO_VIDEO_VIEWS_STATUS_HMD is set, the frontend shows those two
 * as the headset's head-tracked view and every other view as a screen.
 * Without HMD the flag changes nothing. While HMD is set, a map with the
 * flag and any views must hold exactly one LEFT and one RIGHT view, or it
 * is refused; an empty map clears the views whatever its flags. */
#define RETRO_VIDEO_VIEWS_FLAG_TRACKED (1 << 0)
/* screens, num_screens and screens_left_out are filled in. Without this
 * flag the frontend reads nothing past recommended_view_height. */
#define RETRO_VIDEO_VIEWS_FLAG_SCREENS (1 << 1)

/**
 * One view of the frame.
 * @see RETRO_ENVIRONMENT_SET_VIDEO_VIEWS
 */
struct retro_video_view
{
   /** The view's rectangle in the frame, from the top-left as displayed. */
   unsigned x;
   unsigned y;
   unsigned width;
   unsigned height;
   /** Screen number, from 0. */
   unsigned screen;
   /** One of the \c RETRO_VIDEO_VIEW_EYE_ values. */
   unsigned eye;
   /** Display aspect ratio; at or below zero means \c width / \c height. */
   float aspect_ratio;
};

/* retro_video_screen::show, a default the user's choice overrides. HIDDEN:
 * drawn nowhere. OVER: drawn over screen base, at anchor, only where and
 * while base is drawn; an output that cannot draw one screen over another
 * treats it as HIDDEN. LAYER: drawn in screen base's stack, at x, y, width
 * and height in base's extent, with blend, in z order. */
#define RETRO_VIDEO_SCREEN_SHOW_SHOWN  0
#define RETRO_VIDEO_SCREEN_SHOW_HIDDEN 1
#define RETRO_VIDEO_SCREEN_SHOW_OVER   2
#define RETRO_VIDEO_SCREEN_SHOW_LAYER  3

/* retro_video_screen::state, live. BLANK keeps the screen's place and draws
 * it black; ABSENT takes it out of the layout. */
#define RETRO_VIDEO_SCREEN_STATE_ACTIVE 0
#define RETRO_VIDEO_SCREEN_STATE_BLANK  1
#define RETRO_VIDEO_SCREEN_STATE_ABSENT 2

/* retro_video_screen::anchor: where an OVER screen sits on screen base. */
#define RETRO_VIDEO_SCREEN_ANCHOR_DEFAULT      0
#define RETRO_VIDEO_SCREEN_ANCHOR_TOP_LEFT     1
#define RETRO_VIDEO_SCREEN_ANCHOR_TOP          2
#define RETRO_VIDEO_SCREEN_ANCHOR_TOP_RIGHT    3
#define RETRO_VIDEO_SCREEN_ANCHOR_LEFT         4
#define RETRO_VIDEO_SCREEN_ANCHOR_RIGHT        5
#define RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_LEFT  6
#define RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM       7
#define RETRO_VIDEO_SCREEN_ANCHOR_BOTTOM_RIGHT 8

/* retro_video_screen::flags. NO_INPUT: pointer, touch and light gun input
 * pass through it; for a screen drawn over or beside the one that takes
 * the input. EMPHASIS: the lowest-numbered emphasised screen gets a
 * layout's large slot under Auto. PRIVATE: in netplay, shown only where an
 * owner plays locally. SHARP, INTEGER: nearest filtering and integer scale
 * by default. GROUP_VERTICAL: on a group's lowest-numbered screen, the
 * group stacks top to bottom. UPRIGHT: RETRO_ENVIRONMENT_SET_ROTATION does
 * not turn the screen; a frontend that cannot draw it upright leaves it
 * out while the core's rotation is not 0. LAYER_OFF: on a LAYER, off until
 * the user turns it on; ignored on other screens. NO_SHADER: drawn without
 * the frontend's shader for the game until the user picks one for the
 * screen. */
#define RETRO_VIDEO_SCREEN_FLAG_NO_INPUT       (1 << 0)
#define RETRO_VIDEO_SCREEN_FLAG_EMPHASIS       (1 << 1)
#define RETRO_VIDEO_SCREEN_FLAG_PRIVATE        (1 << 2)
#define RETRO_VIDEO_SCREEN_FLAG_SHARP          (1 << 3)
#define RETRO_VIDEO_SCREEN_FLAG_INTEGER        (1 << 4)
#define RETRO_VIDEO_SCREEN_FLAG_GROUP_VERTICAL (1 << 5)
#define RETRO_VIDEO_SCREEN_FLAG_UPRIGHT        (1 << 6)
#define RETRO_VIDEO_SCREEN_FLAG_LAYER_OFF      (1 << 7)
#define RETRO_VIDEO_SCREEN_FLAG_NO_SHADER      (1 << 8)

/* retro_video_screen::blend, read on a LAYER screen. An open list: a
 * frontend leaves out a layer whose blend it does not draw and says
 * which it draws with the RETRO_VIDEO_VIEWS_STATUS_BLEND_ flags.
 * Each channel is a stored 8-bit value read as 0 to 1 (v / 255), not
 * linear light. s is the layer's colour after the frontend's shading, d
 * the stack's colour under it. a is the pixel's alpha times the layer's
 * opacity (1 when opacity is 0); the pixel's alpha is 1 for a layer from
 * the frame and for XRGB8888 and RGB565 images.
 *   ALPHA:    d' = s * a + d * (1 - a)
 *   ADD:      d' = min(1, d + s * a)
 *   MULTIPLY: d' = d * (1 - a + s * a)
 *   NONE:     d' = s; alpha and opacity are not read. */
#define RETRO_VIDEO_SCREEN_BLEND_ALPHA    0
#define RETRO_VIDEO_SCREEN_BLEND_ADD      1
#define RETRO_VIDEO_SCREEN_BLEND_MULTIPLY 2
#define RETRO_VIDEO_SCREEN_BLEND_NONE     3

/* For image screens only: 32 bits per pixel in native byte order,
 * alpha in the top 8 bits and red, green, blue below, as in
 * RETRO_PIXEL_FORMAT_XRGB8888. Straight alpha, not premultiplied.
 * Outside enum retro_pixel_format's values. */
#define RETRO_VIDEO_SCREEN_FORMAT_ARGB8888 0x100

/**
 * The pixels of a screen that is not in the frame, as the player sees
 * the screen: the first row is its top. RGB565 is in native byte order,
 * as for retro_video_refresh_t.
 * @see RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER
 */
struct retro_video_screen_image
{
   const void *data;      /* NULL allowed when serial is unchanged */
   unsigned width;
   unsigned height;
   size_t pitch;          /* bytes per row */
   unsigned format;       /* RETRO_PIXEL_FORMAT_XRGB8888 or _RGB565;
                             RETRO_VIDEO_SCREEN_FORMAT_ARGB8888 on a LAYER */
   float aspect_ratio;    /* as retro_video_view::aspect_ratio */
   unsigned serial;       /* changes exactly when the pixels change */
};

/**
 * One screen of a map. A field left zero keeps the frontend's usual
 * behaviour.
 * @see RETRO_VIDEO_VIEWS_FLAG_SCREENS
 */
struct retro_video_screen
{
   const char *name;      /* UTF-8; NULL: the frontend names it */
   unsigned flags;        /* RETRO_VIDEO_SCREEN_FLAG_ */
   unsigned state;        /* RETRO_VIDEO_SCREEN_STATE_, live */
   unsigned show;         /* RETRO_VIDEO_SCREEN_SHOW_, a default */
   unsigned base;         /* screen it is sized against; OVER: drawn over;
                             LAYER: the stack's root */
   float size;            /* share of base's shown height; 0 = default */
   unsigned anchor;       /* SHOW_OVER: RETRO_VIDEO_SCREEN_ANCHOR_ */
   float opacity;         /* SHOW_OVER: 0 = the frontend's default;
                             LAYER: 0 = full */
   unsigned order;        /* layout position, 1 and up; 0 on every screen =
                             screen number */
   unsigned owners;       /* bit n: on input port n (a VMU: its
                             controller's port); 0 = none */
   unsigned swap_with;    /* screen + 1; 0 = none */
   unsigned group;        /* panorama group, 1 and up; 0 = none */
   const struct retro_video_screen_image *image; /* NULL: from views */
   unsigned blend;        /* LAYER: RETRO_VIDEO_SCREEN_BLEND_ */
   unsigned z;            /* LAYER: order in base's stack, lowest first */
   float x;               /* LAYER: rectangle in base's extent, where */
   float y;               /*   base spans 0 to 1 both ways; width and */
   float width;           /*   height 0: base's extent; one of them 0 */
   float height;          /*   on an image: from the image's aspect */
};

/**
 * The argument of \c RETRO_ENVIRONMENT_SET_VIDEO_VIEWS.
 */
struct retro_video_views
{
   const struct retro_video_view *views;
   unsigned num_views;

   /** RETRO_VIDEO_VIEWS_FLAG_ values. */
   unsigned flags;

   /**
    * The space a TRACKED map's poses are in: LOCAL (seated) or STAGE
    * (standing, LOCAL where the runtime has none).
    */
   enum retro_vr_reference_space reference_space;

   /**
    * Output, while RETRO_VIDEO_VIEWS_STATUS_HMD is set: the recommended
    * size of one eye's render target; 0 otherwise.
    * The frontend does not change the core's geometry for it: a core
    * that draws at this size reports its new frame size with
    * RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO.
    */
   unsigned recommended_view_width;
   unsigned recommended_view_height;

   /** Read only with RETRO_VIDEO_VIEWS_FLAG_SCREENS. */
   unsigned num_screens;
   const struct retro_video_screen *screens;
   unsigned *screens_left_out; /* NULL, or set when the map is accepted:
                                  bit n: screen n was left out */
};

/**
 * Lends a buffer for an image screen's pixels, which the core then hands
 * to the frontend without a copy.
 *
 *  - The buffer has the asked size and format and undefined contents, so
 *    the core writes every pixel. \c RETRO_VIDEO_SCREEN_FORMAT_ARGB8888
 *    is lent while any \c RETRO_VIDEO_VIEWS_STATUS_BLEND_ flag is set,
 *    since this call does not know the screen's blend.
 *  - \c screen is below \c RETRO_VIDEO_SCREENS_MAX and need not be in a
 *    map yet. The buffer is handed in on that screen only.
 *  - The lend stays open until a \c RETRO_ENVIRONMENT_SET_VIDEO_VIEWS
 *    call takes the buffer on that screen (it returns true, the image's
 *    \c data points at the buffer with a new \c serial, and the screen is
 *    not left out), until a second call for the same screen takes it
 *    back, or until content unloads. After that the core must not touch
 *    it.
 *  - Nothing else ends the lend: not the return of the \c retro_run() or
 *    \c retro_load_game() call it was lent in, not a refused map or a map
 *    that leaves the screen out, not a restart or switch of the video
 *    driver, not the status losing \c RETRO_VIDEO_VIEWS_STATUS_IMAGES.
 *  - The core may write the buffer from a thread of its own. It still
 *    makes this call and \c RETRO_ENVIRONMENT_SET_VIDEO_VIEWS from
 *    \c retro_load_game() or \c retro_run(), and finishes writing before
 *    it hands the buffer in, asks again for that screen, or returns from
 *    \c retro_unload_game().
 *  - At most one lend is open per screen, for each instance of the core.
 *    A frontend lends only memory it keeps valid that long.
 *  - The frontend never waits for a buffer: when none is free it returns
 *    false. All buffers are freed when content unloads.
 *
 * @param[in,out] data <tt>struct retro_video_screen_buffer *</tt>.
 * @return \c true with \c data and \c pitch set. \c false when the
 * frontend cannot lend one now (during \c retro_load_game() it may not),
 * or does not know this call; the core then passes its own pixels, which
 * the frontend copies.
 * @see retro_video_screen_image
 */
#define RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER (108 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * The argument of \c RETRO_ENVIRONMENT_GET_VIDEO_SCREEN_BUFFER.
 */
struct retro_video_screen_buffer
{
   unsigned screen;                /* in */
   unsigned width;                 /* in */
   unsigned height;                /* in */
   unsigned format;                /* in, as retro_video_screen_image's */
   void *data;                     /* out */
   size_t pitch;                   /* out */
};

/* RETRO_VR_FRAME_RECENTERED: the user or the runtime recentered, the
 * runtime moved STAGE, or a new headset session started, as after a
 * video driver restart. LOCAL poses then have a new origin; STAGE poses
 * keep the room's through a recenter. A core that was paused hears of it
 * at its next frame. A core keeping a reference pose takes it again. */
#define RETRO_VR_FRAME_RECENTERED     (1u << 0)
#define RETRO_VR_FRAME_TARGET_RESIZED (1u << 1)  /* eye size changed: call SET_VIDEO_VIEWS again */

/**
 * Retrieves the per-eye state plus per-frame event flags
 * (RETRO_VR_FRAME_RECENTERED / RETRO_VR_FRAME_TARGET_RESIZED) for the
 * current retro_run() call.
 *
 * The frontend samples both eye states once per frame, immediately before
 * retro_run(), and returns that same sample for the duration of that
 * retro_run() call.
 *
 * The position and orientation in each eye state are the eye-to-tracking
 * transforms used for that frame. The FOV values are the same values the
 * frontend must use when submitting the compositor layer for the
 * corresponding frame.
 *
 * @param[out] data <tt>struct retro_vr_frame_state *</tt>.
 * @return false if no VR session exists or no valid sample is available.
 */
#define RETRO_ENVIRONMENT_GET_VR_FRAME_STATE (97 | RETRO_ENVIRONMENT_EXPERIMENTAL)


/**
 * Identifies which eye a \ref retro_vr_eye_state describes, and the index
 * of that eye within the two-element array passed to
 * RETRO_ENVIRONMENT_GET_VR_FRAME_STATE.
 */
enum retro_vr_eye
{
   RETRO_VR_EYE_LEFT  = 0,
   RETRO_VR_EYE_RIGHT = 1,

   /** @private Defined to ensure <tt>sizeof(retro_vr_eye) == sizeof(int)</tt>. Do not use. */
   RETRO_VR_EYE_DUMMY = INT_MAX
};

/**
 * One eye's head-tracked pose and asymmetric field of view for the current
 * frame, in the frontend's tracking space (meters, right-handed, Y up).
 *
 * position and orientation describe the eye-to-tracking-space transform,
 * not its inverse.
 *
 * The quaternion is stored in (x, y, z, w) order. This is intentionally
 * different from APIs such as GLM where glm::quat is constructed as
 * (w, x, y, z).
 *
 * @see RETRO_ENVIRONMENT_GET_VR_FRAME_STATE
 */
struct retro_vr_eye_state
{
   /**
    * Eye position in tracking space, in meters.
    */
   float position[3];

   /**
    * Eye orientation in tracking space, as a quaternion (x, y, z, w).
    *
    * This is the orientation of the eye relative to tracking space, not
    * the inverse/view orientation.
    */
   float orientation[4];

   /**
    * Tangent of the positive half-angle from the eye's forward axis to
    * each frustum edge, in the order:
    *
    *   [0] left
    *   [1] right
    *   [2] up
    *   [3] down
    *
    * All four values are positive magnitudes. They describe the distance
    * of each frustum edge from the forward axis in tangent space; they are
    * not signed OpenXR angles.
    *
    * The four values are independent because HMD eye frustums are normally
    * asymmetric.
    *
    * For example, if the left and right tangent values are l and r, and
    * the up and down tangent values are u and d, the projection frustum
    * spans:
    *
    *   left   = -l
    *   right  =  r
    *   bottom = -d
    *   top    =  u
    *
    * A frontend converting from APIs that represent the corresponding
    * angles as signed values must use their magnitudes.
    */
   float fov_tan[4];
};

struct retro_vr_frame_state {
   struct retro_vr_eye_state eyes[2];
   uint32_t flags;
};

/**
 * Retrieves the current head-tracked pose.
 *
 * The frontend samples the HMD once per frame, immediately before
 * retro_run(), and returns the same sample for the duration of that
 * retro_run() call.
 */
#define RETRO_ENVIRONMENT_GET_VR_HEAD_POSE (98 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/* Frontend H.264 decoding to CPU-readable 8-bit YUV 4:2:0 planes.
 * Versions 1 to 4 are supported. Initialize the version before querying.
 * Version 1 writes only the original prefix through close. Calls for each decoder
 * are serialized by the core; close all decoders before context teardown.
 * Unsupported frontends return false. Input is one Annex-B access unit.
 * Planes remain valid until decode, drain or close. */
#define RETRO_ENVIRONMENT_GET_VIDEO_DECODE_INTERFACE (99 | RETRO_ENVIRONMENT_EXPERIMENTAL)
#define RETRO_VIDEO_DECODE_INTERFACE_VERSION 4
#define RETRO_VIDEO_DECODE_DEFER_PLANES (1u << 0)

struct retro_video_decode_frame
{
   const uint8_t *planes[3];
   unsigned strides[3];
   unsigned width, height;
   bool hardware;
};

enum retro_video_decode_gpu_api
{
   RETRO_VIDEO_DECODE_GPU_VULKAN = 1,
   RETRO_VIDEO_DECODE_GPU_D3D11 = 2
};

/* Version 3 GPU output. Vulkan uses same-device VkImage/views and timeline
 * semaphores; D3D11 uses shared NT handles. Wait on wait_value before GPU
 * reads, preserve layout, and signal done_value after the final GPU read.
 * An unused lease is returned with abandon. Close/context destruction
 * requires all leases to have completed; handles must never be cached
 * beyond their lease. Chroma views are R8/R8G8 (8-bit 4:2:0).
 * The copy is independent of subsequent decode/drain output. */
struct retro_video_decode_gpu_frame
{
   uint64_t image, plane_views[2];
   uint64_t wait, wait_value, done, done_value;
   void (*abandon)(void *owner, uint64_t done, uint64_t done_value);
   void *owner;
   unsigned width, height, layout, yuv, pixfmt, array_slice, crop_x, crop_y;
   unsigned api;
};

struct retro_video_decode_interface
{
   unsigned interface_version;
   void *(*open)(void);
   /* 1: frame ready; 0: consumed, delayed output; -1: failure. */
   int (*decode)(void *decoder, const uint8_t *data, size_t size,
         struct retro_video_decode_frame *frame);
   /* 1: frame ready; 0: no more frames; -1: failure. */
   int (*drain)(void *decoder, struct retro_video_decode_frame *frame);
   void (*close)(void *decoder);
   /* Version 2: flags=0 preserves eager CPU planes. DEFER_PLANES returns
    * width/height/hardware with null planes; get_frame materializes them.
    * Output expires on the next decode/drain/close. No GPU handle is leased.
    * 2: hardware busy; retry decode_ex with the same live input pointer
    * and size, or retry drain_ex later. Do not consume another access unit.
    * Unsupported flag bits fail without consuming input. */
   int (*decode_ex)(void *decoder, const uint8_t *data, size_t size,
         struct retro_video_decode_frame *frame, unsigned flags);
   int (*drain_ex)(void *decoder, struct retro_video_decode_frame *frame,
         unsigned flags);
   /* 1: CPU planes ready; -1: no current output or readback failure.
    * Repeated calls reuse the same CPU copy. */
   int (*get_frame)(void *decoder, struct retro_video_decode_frame *frame);
   /* Version 3: export the current deferred output once. 1 leased,
    * 2 busy (retry later), -1 unavailable/error. CPU get_frame remains
    * valid until decode/drain. Failed calls acquire no lease. */
   int (*get_gpu_frame)(void *decoder, struct retro_video_decode_gpu_frame *frame);
   /* Version 4: set_tag gives the picture the next decode/decode_ex opens
    * a value, which get_tag returns once decode or drain hands that
    * picture out: output is in display order, not the input's. */
   void (*set_tag)(void *decoder, uint64_t tag);
   uint64_t (*get_tag)(void *decoder);
};



#define RETRO_VR_HEAD_POSE_POSITION_VALID    (1u << 0)
#define RETRO_VR_HEAD_POSE_ORIENTATION_VALID (1u << 1)
#define RETRO_VR_HEAD_POSE_VELOCITY_VALID    (1u << 2)

/**
 * Head pose and motion in the frontend's tracking space (meters,
 * seconds, right-handed, Y up).
 *
 * position and orientation describe the head-to-tracking-space transform,
 * not its inverse. The orientation quaternion rotates vectors from head
 * space into tracking space.
 *
 * linear_velocity is the velocity of the head-space origin, expressed in
 * tracking-space coordinates. angular_velocity is the head's angular
 * velocity, expressed in tracking-space coordinates. Velocity fields are
 * valid only when RETRO_VR_HEAD_POSE_VELOCITY_VALID is set.
 */
struct retro_vr_head_pose
{
   /** Head position in tracking space, in meters. */
   float position[3];

   /** Head orientation in tracking space, quaternion (x, y, z, w). */
   float orientation[4];

   /** Linear velocity in meters/second. */
   float linear_velocity[3];

   /** Angular velocity in radians/second. */
   float angular_velocity[3];

   /* orientation/position are valid */
   uint32_t flags;
};

/**
 * Retrieves where the user's hands are: each motion controller's poses
 * and each hand's joints.
 *
 * A core reads a pose, a joint or a field only when its flag says so.
 *
 * The three poses are:
 *  - grip: /input/grip/pose, at the palm's
 *    centre when the hand closes on the controller. -Z runs through the
 *    tube the closed fingers make, from the little finger toward the
 *    thumb; +X is normal to the flat palm, away from it on the left
 *    hand and into it on the right.
 *  - aim: /input/aim/pose, the pointing ray, -Z forward from the
 *    controller's tip: where a laser or a shot starts.
 *  - palm: the palm's centre at its surface, -Z the way
 *    a straightened index finger points, +X as for grip: where a hand
 *    model goes.
 *
 * A runtime that drives a controller profile from a bare tracked hand
 * reports that hand as active, with grip and aim taken from the hand.
 * The poses and joints are those the frontend sampled for this run,
 * before retro_run(); call it from retro_run().
 *
 * @param[out] data <tt>struct retro_vr_controller_poses *</tt>.
 * @return false if no VR session exists or no valid sample is available,
 * and from a frontend that does not know the call. true with neither
 * hand RETRO_VR_HAND_ACTIVE: a session that sees no hands.
 * @see retro_vr_controller_poses
 */
#define RETRO_ENVIRONMENT_GET_VR_CONTROLLER_POSES (100 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/** Which hand a \ref retro_vr_hand_state describes, and its index in
 * \ref retro_vr_controller_poses::hands. */
enum retro_vr_hand
{
   RETRO_VR_HAND_LEFT  = 0,
   RETRO_VR_HAND_RIGHT = 1,
   RETRO_VR_HAND_COUNT = 2,

   /** @private Defined to ensure <tt>sizeof(retro_vr_hand) == sizeof(int)</tt>. Do not use. */
   RETRO_VR_HAND_DUMMY = INT_MAX
};

/* Flags of retro_vr_pose: OpenXR's XrSpaceLocationFlags and
 * XrSpaceVelocityFlags. VALID: the value may be used. TRACKED: it is
 * measured now rather than estimated, as a controller out of the
 * headset's cameras' view keeps an estimated position for a while. */
#define RETRO_VR_POSE_ORIENTATION_VALID      (1u << 0)
#define RETRO_VR_POSE_POSITION_VALID         (1u << 1)
#define RETRO_VR_POSE_ORIENTATION_TRACKED    (1u << 2)
#define RETRO_VR_POSE_POSITION_TRACKED       (1u << 3)
#define RETRO_VR_POSE_LINEAR_VELOCITY_VALID  (1u << 4)
#define RETRO_VR_POSE_ANGULAR_VELOCITY_VALID (1u << 5)

/**
 * A pose and its motion in the tracking space.
 *
 * position and orientation are the pose-to-tracking-space transform.
 * linear_velocity is the origin's velocity in meters per second;
 * angular_velocity the rotation axis scaled by radians per second.
 * Both are in tracking-space coordinates.
 */
struct retro_vr_pose
{
   float position[3];
   float orientation[4];
   float linear_velocity[3];
   float angular_velocity[3];
   /** RETRO_VR_POSE_ flags; 0 when nothing is known. */
   uint32_t flags;
};

/**
 * A hand's joints, in XR_EXT_hand_tracking's XrHandJointEXT order.
 * Each joint's -Z points along its bone toward the fingertip, +Y out of
 * the back of the hand. The palm joint is at the centre of the middle
 * finger's metacarpal; the wrist joint at the wrist.
 *
 * The set is XR_EXT_hand_tracking's default one and is fixed: a larger
 * joint set comes through a call of its own.
 */
enum retro_vr_hand_joint
{
   RETRO_VR_HAND_JOINT_PALM = 0,
   RETRO_VR_HAND_JOINT_WRIST,
   RETRO_VR_HAND_JOINT_THUMB_METACARPAL,
   RETRO_VR_HAND_JOINT_THUMB_PROXIMAL,
   RETRO_VR_HAND_JOINT_THUMB_DISTAL,
   RETRO_VR_HAND_JOINT_THUMB_TIP,
   RETRO_VR_HAND_JOINT_INDEX_METACARPAL,
   RETRO_VR_HAND_JOINT_INDEX_PROXIMAL,
   RETRO_VR_HAND_JOINT_INDEX_INTERMEDIATE,
   RETRO_VR_HAND_JOINT_INDEX_DISTAL,
   RETRO_VR_HAND_JOINT_INDEX_TIP,
   RETRO_VR_HAND_JOINT_MIDDLE_METACARPAL,
   RETRO_VR_HAND_JOINT_MIDDLE_PROXIMAL,
   RETRO_VR_HAND_JOINT_MIDDLE_INTERMEDIATE,
   RETRO_VR_HAND_JOINT_MIDDLE_DISTAL,
   RETRO_VR_HAND_JOINT_MIDDLE_TIP,
   RETRO_VR_HAND_JOINT_RING_METACARPAL,
   RETRO_VR_HAND_JOINT_RING_PROXIMAL,
   RETRO_VR_HAND_JOINT_RING_INTERMEDIATE,
   RETRO_VR_HAND_JOINT_RING_DISTAL,
   RETRO_VR_HAND_JOINT_RING_TIP,
   RETRO_VR_HAND_JOINT_LITTLE_METACARPAL,
   RETRO_VR_HAND_JOINT_LITTLE_PROXIMAL,
   RETRO_VR_HAND_JOINT_LITTLE_INTERMEDIATE,
   RETRO_VR_HAND_JOINT_LITTLE_DISTAL,
   RETRO_VR_HAND_JOINT_LITTLE_TIP,
   RETRO_VR_HAND_JOINT_COUNT,

   /** @private Defined to ensure <tt>sizeof(retro_vr_hand_joint) == sizeof(int)</tt>. Do not use. */
   RETRO_VR_HAND_JOINT_DUMMY = INT_MAX
};

/** One joint: its pose, and the distance from it to the skin in meters
 * (0 when unknown). */
struct retro_vr_hand_joint_state
{
   struct retro_vr_pose pose;
   float radius;
};

/* Flags of retro_vr_hand_state. */
/** Something is in the hand: a controller or a tracked hand. Without
 * it the rest of the hand's state is cleared. */
#define RETRO_VR_HAND_ACTIVE            (1u << 0)
/** The joints are filled: the frontend tracks this hand's joints now. */
#define RETRO_VR_HAND_JOINTS            (1u << 1)
/** The joints are seen by the headset, the hand bare. */
#define RETRO_VR_HAND_JOINTS_OPTICAL    (1u << 2)
/** The joints are estimated from a held controller's grip and touch
 * sensors. With neither JOINTS_ source bit, the source is unknown. */
#define RETRO_VR_HAND_JOINTS_CONTROLLER (1u << 3)

/** One hand. */
struct retro_vr_hand_state
{
   /** The OpenXR interaction profile path the hand is used through,
    * such as "/interaction_profiles/oculus/touch_controller"; NULL when
    * none is known. The string is the frontend's, valid until the next
    * RETRO_ENVIRONMENT_GET_VR_CONTROLLER_POSES call or until
    * retro_run() returns, whichever comes first. */
   const char *interaction_profile;

   /** RETRO_VR_HAND_ flags. */
   uint32_t flags;

   struct retro_vr_pose grip;
   struct retro_vr_pose aim;
   struct retro_vr_pose palm;

   /** Valid while RETRO_VR_HAND_JOINTS is set, each joint by its own
    * pose flags. */
   struct retro_vr_hand_joint_state joints[RETRO_VR_HAND_JOINT_COUNT];
};

/** The argument of RETRO_ENVIRONMENT_GET_VR_CONTROLLER_POSES. */
struct retro_vr_controller_poses
{
   /** Indexed by enum retro_vr_hand. */
   struct retro_vr_hand_state hands[RETRO_VR_HAND_COUNT];
};

/**
 * const struct retro_hw_render_upscaler_interface ** --
 * The frontend's temporal upscaler, for a hardware-rendered core: how the
 * core learns that an upscaler (NVIDIA DLSS Super Resolution; the same
 * contract serves FSR and XeSS) is taking its frames and what render size
 * it wants, and how it hands over the depth, motion vectors and jitter
 * the upscaler needs beside the color image it already presents.
 *
 * Call it first in retro_load_game, beside SET_HW_RENDER: there it
 * returns false and tells the frontend to make the context for the
 * upscaler, which loads its libraries and adds what they need to the
 * context; a frontend does neither for a core that has not asked. Then
 * call after the hardware context is reset (context_reset), once; the
 * interface is valid until context_destroy. Returns false when the
 * frontend has no upscaler for this context type or video driver; the
 * core then renders as it always has. A core that never calls this is
 * unaffected: the frontend shows its frames as they are.
 *
 * View rectangles (RETRO_ENVIRONMENT_SET_VIDEO_VIEWS) stay in the
 * coordinates of the frame the core hands over, at its render size; the
 * frontend scales them to the upscaler's output. Image screens do not go
 * through the upscaler.
 *
 * @see retro_hw_render_upscaler_interface
 */
#define RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE (103 | RETRO_ENVIRONMENT_EXPERIMENTAL)

#define RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION 1

/**
 * An image of the hardware context's API, named the way the color image
 * is in the context's own render interface:
 * - Vulkan: image is the VkImage, view a VkImageView over it (one mip,
 *   one layer), format the VkFormat, state the VkImageLayout the image is
 *   in when the frontend reads it (VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
 *   or VK_IMAGE_LAYOUT_GENERAL); created with VK_IMAGE_USAGE_SAMPLED_BIT.
 * - Direct3D 12: image is the ID3D12Resource *, view 0, format the
 *   DXGI_FORMAT, state the D3D12_RESOURCE_STATES it is in.
 * image 0 is no image.
 */
struct retro_hw_upscaler_image
{
   uint64_t image;
   uint64_t view;
   unsigned format;
   unsigned state;
   unsigned width;
   unsigned height;
};

/* Flags of retro_hw_upscaler_inputs. */
/** The motion vectors include this frame's jitter; the upscaler takes it
 * back out with jitter_x/y. Without it they are the unjittered motion. */
#define RETRO_HW_UPSCALER_MV_JITTERED     (1 << 0)
/** Depth runs 1 at the near plane to 0 at the far plane. */
#define RETRO_HW_UPSCALER_DEPTH_INVERTED  (1 << 1)
/** The color image is linear light, unbounded (scRGB, a float format),
 * not display-encoded SDR. */
#define RETRO_HW_UPSCALER_HDR             (1 << 2)
/** Nothing of the previous frames applies to this one (a cut, a reset,
 * a state load): the upscaler starts its history over. */
#define RETRO_HW_UPSCALER_RESET           (1 << 3)
/** The motion vectors are at the output size rather than the render
 * size. */
#define RETRO_HW_UPSCALER_MV_OUTPUT_RES   (1 << 4)

/**
 * What a frame brings beside its color image. Pixel coordinates have
 * (0,0) at the top left and +y down, in texels of the render size (the
 * color image's), for motion vectors and jitter alike.
 */
struct retro_hw_upscaler_inputs
{
   /** RETRO_HW_UPSCALER_* bits. */
   unsigned flags;
   /** Two-channel float (RG16F or RG32F): for every pixel, the way from
    * where the surface seen there is to where it was the frame before
    * (previous position less current), in pixels, after mv_scale: a
    * surface that moved right by 2 has -2 in x. This is what DLSS, FSR
    * and XeSS take; the frontend passes it on as it is. Required. */
   struct retro_hw_upscaler_image motion_vectors;
   /** Depth: any one-channel or depth(-stencil) format. Required. */
   struct retro_hw_upscaler_image depth;
   /** Optional: a 1x1 single float of the frame's exposure; none makes
    * the upscaler measure it. */
   struct retro_hw_upscaler_image exposure;
   /** Optional: a one-channel mask, 1 where the color is translucent or
    * has no depth or motion of its own (particles, overlays). */
   struct retro_hw_upscaler_image transparency_mask;
   /** The sub-pixel offset the projection was shifted by this frame, in
    * render pixels, each in [-0.5, 0.5]; a Halton (2,3) sequence works
    * well. (0,0) when the frame was not jittered. */
   float jitter_x;
   float jitter_y;
   /** Multiplied into the motion vectors as stored; 1 when they are in
    * pixels already. 0 reads as 1. Negative flips an axis. */
   float mv_scale_x;
   float mv_scale_y;
   /** Exposure applied to the color before it was stored, and a scale
    * on the exposure used. 0 reads as 1. */
   float pre_exposure;
   float exposure_scale;
   /** This frame's duration in milliseconds, 0 when unknown. */
   float frame_time_ms;
};

/**
 * What the upscaler wants, read before rendering a frame.
 */
struct retro_hw_upscaler_request
{
   /** The size the upscaler produces: the content's size on screen. */
   unsigned output_width;
   unsigned output_height;
   /** The size it wants to be fed, the best for its mode: render and hand
    * over frames of this size. A frame of another size within the range
    * below is taken and scaled from what it is; outside it, shown without
    * upscaling. */
   unsigned render_width;
   unsigned render_height;
   unsigned min_render_width;
   unsigned min_render_height;
   unsigned max_render_width;
   unsigned max_render_height;
   /** Reserved, 0. */
   unsigned flags;
   /** The texture LOD bias the core should render with so textures keep
    * their detail at the output size: log2(render / output) - 1. */
   float mip_bias;
};

/**
 * @see RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE
 */
struct retro_hw_render_upscaler_interface
{
   /** RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION. */
   unsigned interface_version;

   /** Opaque, passed to every function here. */
   void *handle;

   /**
    * Whether an upscaler will take the next frame, and what it wants:
    * true with @request filled, or false with it untouched when none is
    * active, in which case the core renders as it always has. Read it
    * every frame before rendering; the answer changes when the user turns
    * the upscaler on or off, resizes the window or picks another mode.
    * While it answers true the core renders at render_width x
    * render_height with sub-pixel jitter and without temporal or
    * post-process anti-aliasing of its own, which would fight the
    * upscaler's.
    */
   bool (*get_request)(void *handle, struct retro_hw_upscaler_request *request);

   /**
    * This frame's depth, motion vectors and jitter, called before the
    * color image is handed over (set_image, set_texture) and
    * retro_video_refresh_t is called. @inputs must stay valid until
    * retro_video_refresh_t returns; its images for as long as the color
    * image of the same frame, under the same sync index rules, and they
    * are complete when it is: the semaphores or fence that cover the
    * color image cover them. A frame without a call, or with NULL, has
    * no inputs and is shown without upscaling.
    */
   void (*set_inputs)(void *handle, const struct retro_hw_upscaler_inputs *inputs);
};

/**
 * Gets an interface with which an OpenGL or OpenGL ES hardware core makes
 * contexts for threads of its own: each is in the share group of the
 * core's context (RETRO_ENVIRONMENT_SET_HW_RENDER), of the same API,
 * version and profile, so textures, buffers, shaders, programs and syncs
 * made on one are seen on the others; framebuffers and vertex arrays are
 * not shared, as in OpenGL. A core renders on another thread this way -
 * into a texture of its own, with a fence the core's context waits on
 * before using it in retro_run - and compiles shaders on threads of its
 * own, with nothing of the window system in the core.
 *
 * Call it from context_reset or later; the interface is valid until
 * context_destroy, before which the core destroys every context it
 * made. Returns false when the frontend cannot make such contexts for
 * the video driver it runs; a core then keeps its OpenGL work on the
 * thread that calls retro_run, as it always could.
 *
 * @param[out] data <tt>const struct retro_hw_shared_context_interface **</tt>.
 * @see retro_hw_shared_context_interface
 */
#define RETRO_ENVIRONMENT_GET_HW_SHARED_CONTEXT_INTERFACE (104 | RETRO_ENVIRONMENT_EXPERIMENTAL)

#define RETRO_HW_SHARED_CONTEXT_INTERFACE_VERSION 1

/** A context made with retro_hw_shared_context_interface; opaque. */
struct retro_hw_shared_context;

struct retro_hw_shared_context_interface
{
   /** RETRO_HW_SHARED_CONTEXT_INTERFACE_VERSION. */
   unsigned interface_version;

   /**
    * A new context, current on no thread; NULL when one cannot be made.
    * Call it on the thread that calls retro_run, in context_reset or
    * retro_run. Each costs the driver a context: make them up front,
    * one for each thread, not one per piece of work.
    */
   struct retro_hw_shared_context *(RETRO_CALLCONV *create)(void);

   /**
    * Makes @ctx current on the calling thread (@current true), or no
    * context of these at all (false), and returns whether it could. A
    * context is current on one thread at a time. It has no framebuffer
    * of the window's: framebuffer 0 is not to be drawn to or read, and
    * it draws into framebuffers of its own. Functions are looked up with
    * the hardware render callback's get_proc_address, with this context
    * current or the core's.
    */
   bool (RETRO_CALLCONV *make_current)(struct retro_hw_shared_context *ctx,
         bool current);

   /**
    * Destroys @ctx, which is current on no thread. Call it on the thread
    * that calls retro_run, in retro_run or context_destroy.
    */
   void (RETRO_CALLCONV *destroy)(struct retro_hw_shared_context *ctx);
};

/**
 * Gets an interface for reading calendar time and the time zone.
 *
 * Unlike the monotonic timers of \c RETRO_ENVIRONMENT_GET_PERF_INTERFACE,
 * this clock follows the calendar. It need not match the host's: a frontend
 * may offset it or hold it fixed.
 *
 * A core that emulates a clock reads the start time once, advances it by
 * emulated time and keeps the result in its savestates. If the game sets the
 * clock, the core stores the difference from this clock in its own save data;
 * the frontend's clock cannot be set.
 *
 * May be called from \c retro_init onwards. The function pointers stay valid
 * until \c retro_deinit, may be called from any thread from the start of
 * \c retro_load_game until \c retro_unload_game, and never block.
 *
 * @param[in,out] data <tt>struct retro_calendar_time_interface *</tt>.
 * The core sets \c interface_version to the highest version it supports.
 * The frontend sets it to the version it provides, which is never higher,
 * and fills only the fields of that version.
 * @return \c true if the frontend provided the interface.
 * @see retro_calendar_time_interface
 */
#define RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE (107 | RETRO_ENVIRONMENT_EXPERIMENTAL)

#define RETRO_CALENDAR_TIME_INTERFACE_VERSION 1

/**
 * A point in calendar time.
 */
struct retro_calendar_time
{
   /** UTC seconds since 1970-01-01 00:00:00, without leap seconds. */
   int64_t sec;

   /**
    * Nanoseconds past \c sec, 0 to 999999999. Precision depends on the
    * host; a host that has whole seconds only sets 0.
    */
   int32_t nsec;

   /**
    * Seconds east of UTC for the emulated local clock, DST included.
    * Local time is \c sec + \c utc_offset read as UTC.
    * Does not change while content is loaded.
    */
   int32_t utc_offset;
};

/**
 * Gets the time at which the content was loaded.
 *
 * The value does not change while the content stays loaded. The core advances
 * it by emulated time, keeps it running across \c retro_reset as a battery
 * clock would, and keeps the result in its savestates, so netplay peers and
 * input replays, which start from a savestate, see the same clock. After
 * loading a savestate the core uses the clock stored in that state and does
 * not read this again.
 *
 * @param[out] time Filled on success.
 * @return \c false if no calendar time is available.
 */
typedef bool (RETRO_CALLCONV *retro_calendar_get_start_time_t)(
      struct retro_calendar_time *time);

/**
 * Gets the current time on the same clock as \c get_start_time.
 *
 * Fails while the frontend holds the clock fixed, such as during netplay or
 * while recording or playing an input replay.
 * The core then advances the start time by emulated time. If this fails at
 * load, the core does not add the time that passed between sessions.
 *
 * Read it at load, at reset, when writing save data, or between frames to
 * correct drift from pausing and fast-forward. Reading it on every access to
 * an emulated clock register breaks run-ahead.
 *
 * Run-ahead, preemptive frames and rewind re-run frames from a savestate
 * without holding this clock, so a re-run frame can read a later time than
 * the original; emulation must not depend on differences within a frame.
 *
 * @param[out] time Filled on success.
 * @return \c false if the clock is held fixed or no calendar time is
 * available.
 */
typedef bool (RETRO_CALLCONV *retro_calendar_get_current_time_t)(
      struct retro_calendar_time *time);

/**
 * The time zone of the clock.
 */
struct retro_calendar_zone
{
   /**
    * Seconds east of UTC in standard time, DST excluded. DST is in effect
    * at a given time when that time's \c utc_offset differs from this.
    */
   int32_t standard_offset;

   /**
    * IANA time zone name such as "Europe/London", NUL-terminated.
    * Empty if the frontend does not know it.
    */
   char name[64];
};

/**
 * Gets the time zone of the clock.
 *
 * Like the start time, it does not change while the content stays loaded.
 * Cores that emulate
 * a time zone setting use it and keep what they use in their savestates;
 * cores that only need local time use \c utc_offset.
 *
 * @param[out] zone Filled on success.
 * @return \c false if the zone is unknown; \c true with an empty \c name
 * when only \c standard_offset is known.
 */
typedef bool (RETRO_CALLCONV *retro_calendar_get_zone_t)(
      struct retro_calendar_zone *zone);

/**
 * @see RETRO_ENVIRONMENT_GET_CALENDAR_TIME_INTERFACE
 */
struct retro_calendar_time_interface
{
   /**
    * Set by the core to the highest version it supports, and by the
    * frontend to the version it provides. Zero is invalid.
    */
   unsigned interface_version;

   /** @copydoc retro_calendar_get_start_time_t */
   retro_calendar_get_start_time_t get_start_time;

   /** @copydoc retro_calendar_get_current_time_t */
   retro_calendar_get_current_time_t get_current_time;

   /** @copydoc retro_calendar_get_zone_t */
   retro_calendar_get_zone_t get_zone;
};

/**
 * Gets an interface to an NFC tag reader.
 *
 * The frontend puts a tag on the reader and takes it off: a tag file the
 * user picked, or a tag on a physical reader. The core sees the tag's
 * memory and never where it came from. What the bytes mean (NDEF, a
 * figure's encrypted save, a toy's sectors and keys) is the core's concern.
 *
 * May be called from \c retro_init onwards. The function pointers stay
 * valid until \c retro_deinit, are called within \c retro_run on the thread
 * that calls it, and never block.
 *
 * The reader is empty during netplay and while an input replay is recorded
 * or played back: a tag is not part of the input both sides share.
 *
 * @param[in,out] data <tt>struct retro_nfc_interface *</tt>.
 * The core sets \c interface_version to the highest version it supports.
 * The frontend sets it to the version it provides, which is never higher,
 * and fills only the fields of that version.
 * @return \c true if the frontend provided the interface.
 * @see retro_nfc_interface
 */
#define RETRO_ENVIRONMENT_GET_NFC_INTERFACE (111 | RETRO_ENVIRONMENT_EXPERIMENTAL)

#define RETRO_NFC_INTERFACE_VERSION 2

/**
 * How a tag's memory is laid out. The product (NTAG215, MIFARE Classic 1K
 * and so on) follows from \c retro_nfc_tag::size.
 */
enum retro_nfc_tag_type
{
   RETRO_NFC_TAG_UNKNOWN = 0,

   /** NFC Forum Type 2 (NTAG21x, MIFARE Ultralight): 4-byte pages. */
   RETRO_NFC_TAG_TYPE2,

   /**
    * MIFARE Classic: 16-byte blocks in sector order, sector trailers and
    * their keys included.
    */
   RETRO_NFC_TAG_MIFARE_CLASSIC,

   /** NFC Forum Type 1 (Topaz): 8-byte blocks. */
   RETRO_NFC_TAG_TYPE1,

   RETRO_NFC_TAG_DUMMY = INT_MAX
};

/**
 * The tag on the reader.
 */
struct retro_nfc_tag
{
   /**
    * The tag's memory from its first byte, lent by the frontend: the core
    * reads and changes it in place. Valid until the \c retro_run in which
    * \c get_tag returned it ends.
    */
   uint8_t *data;

   /** Bytes at \c data. */
   uint32_t size;

   /**
    * Never 0, and different each time a tag is put on the reader, the same
    * tag again included. A core takes a change as one tag leaving and
    * another arriving.
    */
   uint32_t serial;

   enum retro_nfc_tag_type type;
};

/**
 * Gets the tag on the reader.
 *
 * @param[out] tag Filled on success.
 * @return \c false if the reader is empty.
 */
typedef bool (RETRO_CALLCONV *retro_nfc_get_tag_t)(struct retro_nfc_tag *tag);

/**
 * Has the frontend store bytes the core changed at \c retro_nfc_tag::data.
 * The frontend stores them later; until then they are only in the lent
 * memory. Bytes the core changes and does not commit may be stored or lost.
 * On a physical tag the bytes that can lock it for good are never stored:
 * the first four pages of a Type 2 tag and the last five of an NTAG21x,
 * the first block of a MIFARE Classic and each sector's trailer, blocks
 * 0 and 13 to 15 of a Type 1 tag.
 *
 * @param serial The tag the core changed.
 * @param offset First changed byte.
 * @param len Number of changed bytes, at least 1.
 * @return \c false, with nothing to be stored, if that tag is no longer on
 * the reader, the range does not lie within it, or it cannot be written.
 */
typedef bool (RETRO_CALLCONV *retro_nfc_commit_t)(uint32_t serial,
      uint32_t offset, uint32_t len);

/** Which of a MIFARE Classic sector's two keys a key is. */
enum retro_nfc_mifare_key_type
{
   RETRO_NFC_MIFARE_KEY_A = 0,
   RETRO_NFC_MIFARE_KEY_B,
   RETRO_NFC_MIFARE_KEY_DUMMY = INT_MAX
};

/** A key that reads and writes one sector of a MIFARE Classic tag. */
struct retro_nfc_mifare_key
{
   uint8_t key[6];

   /** A \c retro_nfc_mifare_key_type. */
   uint8_t type;
};

/**
 * A MIFARE Classic tag on a physical reader that has not been read: its
 * sectors open only to keys, which the core has and the frontend has not.
 */
struct retro_nfc_locked_tag
{
   /** Never 0, and different for each tag that arrives. */
   uint32_t id;

   /** Bytes the tag holds: 320, 1024 or 4096. */
   uint32_t size;

   enum retro_nfc_tag_type type;

   /** Bytes used of \c uid: 4, 7 or 10. */
   uint8_t uid_len;

   uint8_t uid[10];
};

/**
 * Gets the tag on the reader that waits for its keys. While there is one,
 * \c get_tag returns \c false. A tag from a file never waits: its file
 * has what the keys guard.
 *
 * @param[out] tag Filled on success.
 * @return \c false if no tag waits for keys.
 */
typedef bool (RETRO_CALLCONV *retro_nfc_get_locked_tag_t)(
      struct retro_nfc_locked_tag *tag);

/**
 * Gives the frontend the keys of the tag that waits for them. The
 * frontend reads the tag with them later, after which \c get_tag returns
 * it, with each key in its sector's trailer as a dump of the tag has it;
 * it also uses them to store what the core commits. If a key is wrong the
 * tag goes on waiting, and the core may give others.
 *
 * @param id The \c retro_nfc_locked_tag::id of the tag.
 * @param keys One key for each sector, in sector order.
 * @param sectors Number of keys: 5 for 320 bytes, 16 for 1024, 40 for 4096.
 * @return \c false if that tag no longer waits, or \c sectors is not its
 * number of sectors.
 */
typedef bool (RETRO_CALLCONV *retro_nfc_unlock_t)(uint32_t id,
      const struct retro_nfc_mifare_key *keys, unsigned sectors);

/**
 * @see RETRO_ENVIRONMENT_GET_NFC_INTERFACE
 */
struct retro_nfc_interface
{
   /**
    * Set by the core to the highest version it supports, and by the
    * frontend to the version it provides. Zero is invalid.
    */
   unsigned interface_version;

   /** @copydoc retro_nfc_get_tag_t */
   retro_nfc_get_tag_t get_tag;

   /** @copydoc retro_nfc_commit_t */
   retro_nfc_commit_t commit;

   /** Version 2. @copydoc retro_nfc_get_locked_tag_t */
   retro_nfc_get_locked_tag_t get_locked_tag;

   /** Version 2. @copydoc retro_nfc_unlock_t */
   retro_nfc_unlock_t unlock;
};

/**
 * Fills a frontend-provided interface for save items and negotiates which
 * storage kinds, item flags and features the frontend supports.
 *
 * A core that wants to declare its saves calls this first, with
 * \c interface_version set to \c RETRO_SAVE_INTERFACE_VERSION and the mask
 * fields set to what it intends to use. The frontend writes back the version
 * it provides, at most the core's, and clears every mask bit it does not
 * support. A core that needs a later version than it got treats the call as
 * unsupported. The core then registers only items whose storage kind
 * survived, and keeps writing every other save exactly as it does today.
 *
 * A false return means the frontend does not implement this interface, or
 * offers no version the core can use: the core changes nothing. Old cores
 * never call it, so a frontend's \c RETRO_MEMORY_SAVE_RAM and
 * \c RETRO_MEMORY_RTC handling is untouched for them.
 *
 * Should be called from \c retro_load_game, after the core knows its content.
 *
 * @param[in,out] data <tt>struct retro_save_frontend_interface *</tt>.
 * May be \c NULL, which only probes availability.
 * @return \c true if the interface is available (even when \c data is
 * \c NULL), \c false if the frontend offers no version the core can use or
 * the interface is unsupported.
 * @see RETRO_ENVIRONMENT_SET_SAVE_INTERFACE
 * @see retro_save_frontend_interface
 */
#define RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE (113 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Registers the core's complete set of save items.
 *
 * The frontend deep-copies the interface, its items and every string, and
 * matches items to earlier registrations by \c id. The call may be repeated
 * at any time on the core's thread, with a different item count, when a
 * buffer moves or changes size, an item appears or disappears, or an option
 * changes a path or scope. An item missing from the new set is closed: the
 * frontend snapshots a frontend-owned buffer during the call and writes it
 * later, and never touches the old pointers again. It snapshots a blob the
 * same way, through the previous set's \c blob_size and \c blob_save with
 * the item's old index. A refused call registers nothing and closes every
 * item of the previous set the same way: the frontend writes nothing more
 * for them until a later call succeeds, and the legacy memories they
 * retired go back to the frontend's own saving. A call made from inside
 * \c retro_get_memory_size, \c retro_get_memory_data or any callback of
 * this interface but \c loaded, \c legacy_load and \c blob_load returns
 * \c false, registers nothing and leaves the registered set as it is;
 * \c get_issues says why. The core makes it from \c retro_run instead. A
 * core treats any other \c false return as it treats a frontend without
 * this interface. A frontend may leave out an item it cannot keep; get_path
 * then returns 0 for it, and the core saves it as it would without this
 * interface. \c get_issues says why an item was left out.
 * A call from inside \c retro_unload_game changes nothing (see Ordering at
 * unload).
 *
 * Rules every core and frontend must follow:
 *
 * - Ownership. Exactly one side writes each path. The frontend never writes
 *   a path that a \c RETRO_SAVE_STORAGE_CORE_FILE or \c _CORE_FOLDER item
 *   names, except to write back a copy it took of that item immediately
 *   before requesting \c RETRO_SAVE_OP_RELOAD for it; a core never writes a
 *   path the frontend owns. A \c CORE_FOLDER item's files are those in its
 *   folder that its \c include and \c exclude patterns select. Of two items
 *   at one file, one of them frontend-owned, a frontend leaves one out: it
 *   keeps a core-written item, else the frontend-owned one, else the one that
 *   held it at the last call, else the first. It leaves out a frontend-owned
 *   item whose write temp is another item's file, and an item that lists
 *   another's in \c legacy_paths. It also leaves out an item at its own
 *   \c .srm or \c .rtc name, or a \c CORE_FOLDER item holding that file
 *   or its write temp, while the core reports that memory through
 *   \c retro_get_memory_size at the call and no item names it in
 *   \c legacy_memory, as the frontend writes that file too; and an item
 *   at another of the frontend's files of the content, or a \c CORE_FOLDER
 *   item holding one: its savestates and their thumbnails, entry states,
 *   replays, the disk index, and the write temps of these. A write temp is
 *   the file's name plus ".tmp" or ".auto.tmp", or plus ".atm" where the
 *   latter makes a name too long. The core excludes such a file, or names
 *   the memory in \c legacy_memory. A frontend checks that memory again
 *   when it first fills the items after the call that added the item (see
 *   Ordering at load), core-written or not, and leaves such an item out
 *   then: from that point, before the next \c retro_run,
 *   \c get_path returns 0 for it, \c get_issues lists why, and \c loaded is
 *   not called for it. A folder at the root directory itself (\c path "")
 *   names its own files in \c include, as that directory also holds files
 *   the core does not write; a frontend leaves it out otherwise.
 *   Registration retires the frontend's \c .srm / \c .rtc file handling
 *   for every legacy memory an item names in \c legacy_memory;
 *   \c retro_get_memory_data keeps working for its other users.
 * - Pointer lifetime. A segment pointer and size are valid from the call
 *   that registered them until the next \c SET_SAVE_INTERFACE call (a
 *   refused one too, unless it leaves the registered set as it is), the next
 *   \c retro_load_game, or \c retro_deinit, whichever comes first; for an
 *   item without \c RETRO_SAVE_FLAG_UNLOAD_WRITES, until
 *   \c retro_unload_game at the latest. A call from inside
 *   \c retro_unload_game does not end the pointers of an item with
 *   \c RETRO_SAVE_FLAG_UNLOAD_WRITES registered when the unload began,
 *   which stay valid until \c retro_deinit. A core re-registers before it
 *   frees, replaces or clears a buffer, except the buffer of an item without
 *   \c RETRO_SAVE_FLAG_UNLOAD_WRITES, which it may free while unloading.
 * - Threads. Every callback in both directions runs on the core's thread. The
 *   frontend calls the core's callbacks, and reads buffers, only between core
 *   calls and never while one of its own calls into the core is in progress,
 *   except the snapshot it takes during the core's own \c SET_SAVE_INTERFACE
 *   call; so a core may mutate a buffer in place during \c retro_serialize.
 *   During that call it also calls \c retro_get_memory_size and
 *   \c retro_get_memory_data, so they must be safe to call by then, from
 *   inside \c retro_load_game too.
 *   A frontend's worker threads see copies only.
 * - Copies. A frontend takes an item's image only while \c can_snapshot
 *   returns true or is \c NULL, except as below. At a save while it returns
 *   false, the ones at unload and before a state load included, it saves
 *   instead the last image it took while the answer was true, if no image
 *   it took to save while the answer was false is newer, and asks again at
 *   the next save; it may put that image in a recovery file instead when the
 *   item's layout has changed since; before it has taken one, it may keep
 *   the file it filled the item from the same way. Otherwise it takes the
 *   current image. It takes the current image whatever the answer during a
 *   \c SET_SAVE_INTERFACE call that closes the item or moves it to another
 *   file. It may also take it while a backup of the file is still owed or
 *   after a write of the file failed, and, if it saves on a timer, once the
 *   answer has stayed false for a while. Before a write replaces a finished
 *   save with an image taken while the answer was false, it keeps one
 *   backup of the file, first writing a finished image it has not written
 *   yet or putting it in a recovery file. A backup of the file may still
 *   hold a save the game had not finished. When it saves
 *   the last image or keeps the file instead at unload or before a state
 *   load, or at a save made before the platform may end the process, it
 *   also copies the current image of a frontend-owned item, whatever the
 *   answer, into a recovery file unless a file already holds it. A copy of
 *   a core-written item counts only if \c can_snapshot returned true before
 *   and after it and \c get_generation did not change in between.
 * - Ordering at load. The frontend fills frontend-owned buffers after
 *   \c retro_load_game returns and calls \c loaded for each, before the first
 *   \c retro_run. It may delay the fill, and the first \c retro_run, while
 *   it syncs saves; it replaces a core-written item's file only as Ownership
 *   allows, as the core may have read it in \c retro_load_game. It calls
 *   \c loaded again after every reload or restore, except as Save states
 *   says.
 *   An item that a later registration adds, or moves to another file, is
 *   filled and told the same way after that call returns, before the next
 *   frame, and so is one that grows over bytes the frontend kept past its
 *   end; for a call made from inside \c loaded or \c legacy_load, after
 *   that callback returns, never from inside it. A kept item whose
 *   \c RETRO_SAVE_FLAG_RAW_ONLY or \c RETRO_SAVE_FLAG_CORE_ENCODES changes
 *   counts as moved to another file: it is filled from the image taken
 *   during the call, which undoes what the game writes in between, so a core
 *   changes these at the end of \c retro_run. Hidden \c retro_run calls
 *   of run-ahead, preemptive frames or netplay rollback may come before
 *   that fill. A file read from \c legacy_paths goes whole to
 *   \c legacy_load when the core set it and negotiated
 *   \c RETRO_SAVE_FEATURE_LEGACY_LOAD; otherwise it is loaded as the item's
 *   own file would be. A \c false from \c legacy_load or
 *   \c blob_load for a legacy name moves the frontend to the next one; for
 *   the item's own file it leaves the item as it was. \c loaded is called
 *   whether or not a file was read. A core may register again from inside
 *   \c loaded or \c legacy_load; an item that keeps its \c id and file is
 *   not filled again unless it grows over kept bytes. Register items in
 *   \c retro_load_game: the frontend fills them before a state it loads
 *   automatically with the content. An item registered later may be filled
 *   from its file after that state, so its contents come from the file, not
 *   the state.
 * - Ordering at unload. The frontend takes the image of each frontend-owned
 *   item it writes for the last time just before \c retro_unload_game, and
 *   writes it after \c retro_unload_game returns. For an item with
 *   \c RETRO_SAVE_FLAG_UNLOAD_WRITES it takes the image after
 *   \c retro_unload_game returns instead, so writes the core makes while
 *   unloading (an emulated power-off, a final export) reach the file. The
 *   core finishes those writes, its own threads' included, before
 *   \c retro_unload_game returns, so \c can_snapshot returns true for the
 *   item after it; it keeps that item's buffers, blob callbacks and
 *   \c can_snapshot working until \c retro_deinit. A core may free other
 *   items' buffers in \c retro_unload_game. A \c SET_SAVE_INTERFACE call
 *   from inside \c retro_unload_game returns \c true and changes nothing:
 *   the frontend writes the items registered when \c retro_unload_game was
 *   called. A call from \c retro_deinit also returns \c true and changes
 *   nothing.
 * - Save states. These rules apply to the state loads a user asks for
 *   (from a file or from memory, an undone load included) and to the first
 *   state a replay loads: its start state, loaded when it starts playing
 *   or, while it is being recorded, at its first seek back. They never
 *   apply to run-ahead, rewind or netplay rollback loads, to a replay's
 *   later loads (its checkpoints as it plays on, and the states each seek
 *   loads, its start state included), or to a checkpoint a tool rolls back
 *   to. Seeking back while recording discards the play after the point it
 *   returns to, as rewind does. A replay's first load gets only the
 *   saving, copying and warning done before a load and restores nothing,
 *   so the replay plays as recorded. After a user's load
 *   that succeeds, a frontend restores every frontend-owned item whose
 *   scope is \c RETRO_SAVE_SCOPE_SHARED, \c _ACCESSORY, \c _CONSOLE or
 *   \c _OTHER_CONTENT and calls \c loaded, because a state belongs to one
 *   game and a shared container to many; a load that fails restores
 *   nothing, even when its \c retro_unserialize returned true. Per-game,
 *   per-content and unstated items follow the frontend's own setting. It
 *   restores the image it took before the load, as Copies allows. A
 *   \c SET_SAVE_INTERFACE call made during the load (from
 *   \c retro_serialize, \c retro_unserialize, \c blob_load or \c loaded)
 *   gives up the rest of that restore and every \c loaded call still owed
 *   for it, items already restored included; the copy of each file kept
 *   before the load still holds its image. Before the load it saves each
 *   frontend-owned item as Copies says and keeps a copy of its file,
 *   whatever that setting says. With \c RETRO_SAVE_FEATURE_REQUESTS
 *   negotiated, it also copies every core-written item marked
 *   \c RETRO_SAVE_STATE_LOAD_OVERWRITES or \c _LOAD_WRITES_FILE, requesting
 *   \c RETRO_SAVE_OP_FLUSH first when its \c write_timing is not
 *   \c RETRO_SAVE_WRITE_THROUGH; after the load, for each such item
 *   restored by the same scope rule, it writes the copy back if the load
 *   rewrote the file and requests \c RETRO_SAVE_OP_RELOAD; for an item
 *   whose core cannot reload it warns before the load that the item will
 *   be rolled back.
 *   These rules apply per instance: a state acts only on the items of the
 *   instance it is loaded into. A secondary instance gets none of them. A
 *   read-only one gets the restore and \c loaded only, from images the
 *   frontend took before the load as Copies allows: nothing is saved or
 *   copied, and \c request is not called.
 * - Instances. A frontend may run more than one instance of the core in one
 *   process. Each \c RETRO_SAVE_INSTANCE_PRIMARY instance has its own
 *   answers from \c get_path and \c RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY,
 *   and Ownership holds across instances: no path is written by or for two
 *   of them. A frontend runs an instance whose saves it cannot keep apart
 *   from another's (an item in the system directory, for example) as
 *   \c RETRO_SAVE_INSTANCE_READ_ONLY. It sets \c instance before the core
 *   registers and keeps it until \c retro_unload_game, so it decides from
 *   what it knows then: the user's choice, the paths it answers, an
 *   earlier registration of the core. A core persists nothing for any
 *   value but \c RETRO_SAVE_INSTANCE_PRIMARY, one it does not know
 *   included.
 *   A frontend that runs a copy of an instance for run-ahead answers the
 *   copy's \c GET_SAVE_FRONTEND_INTERFACE with
 *   \c instance set to \c RETRO_SAVE_INSTANCE_SECONDARY and answers its
 *   registration as it would that instance's, without acting on it. A
 *   secondary instance persists nothing: it never writes a core-written
 *   item, never runs an unload finalisation that writes, and its buffers are
 *   never filled or written by the frontend.
 *   Its \c legacy_load is never called; its state arrives through
 *   \c retro_unserialize.
 *   Run-ahead, preemptive frames and netplay rollback also run frames
 *   again in the same instance. Before it writes a core-written item, a
 *   core asks \c RETRO_ENVIRONMENT_GET_EXECUTION_PHASE: in
 *   \c RETRO_EXECUTION_PHASE_SPECULATIVE it writes nothing, and in
 *   \c RETRO_EXECUTION_PHASE_REPLAY it does not repeat a write the
 *   frame's retained run made. Nor does a core, in
 *   \c RETRO_EXECUTION_PHASE_SPECULATIVE, make a \c SET_SAVE_INTERFACE call
 *   that leaves out an item the frontend writes or moves it to another file:
 *   the frontend would save what a run that is taken back left in it. The
 *   core keeps the item and its buffer, and makes the call in a later run
 *   that is kept.
 *   A read-only instance loads its saves and keeps none. The frontend acts
 *   on its registration and fills its items as a primary's, calling
 *   \c legacy_load, \c blob_load and \c loaded, and may take their images
 *   (\c blob_save, \c can_snapshot, \c get_generation). It writes none of
 *   the instance's save files (no item file, \c .srm or \c .rtc, copy or
 *   recovery file), takes no image at unload, with
 *   \c RETRO_SAVE_FLAG_UNLOAD_WRITES or without, never calls its
 *   \c request, \c redirect, \c import_begin or \c remove, and, where it
 *   would report a save, says the instance's progress was not saved. The
 *   core never writes a core-written item or anything else it would
 *   persist, not even while unloading or in \c retro_unserialize,
 *   whatever \c SET_SAVE_INTERFACE returns, an item left out included.
 * - Netplay. A frontend may ask the core, through \c redirect, to write a
 *   core-written item at another path for the rest of the session. The core
 *   may refuse. For an item registered during a session the frontend asks
 *   once the core call that registered it has returned, before the next
 *   \c retro_run; a core that registers an item while running does not
 *   write it before then. A redirect ends at \c retro_unload_game and
 *   nothing written there is copied back. For an item it writes itself, a
 *   frontend may use a file of the session's own in place of the one
 *   \c root and \c path name, and looks for \c legacy_paths there too.
 *   \c get_path returns it, and nothing written there is copied back. A
 *   core with a packet interface sets that interface before it registers
 *   its items; items registered earlier may stay in such files.
 * - In content. A \c RETRO_SAVE_STORAGE_IN_CONTENT item is the content file
 *   itself. The frontend may copy it, and writes it only to restore a copy
 *   while the content is closed. Content loaded from inside an archive is
 *   described only.
 * - Cross-core compatibility. Adopting this interface never changes the
 *   bytes, size, layout or name of a file the core already writes, or that
 *   the frontend already writes for it. Memory the core never persisted
 *   before goes into a new item with its own file, except an append under
 *   Layout changes. A core never moves an existing raw file to
 *   \c RETRO_SAVE_STORAGE_FRONTEND_BLOB.
 * - Layout changes. A \c RETRO_SAVE_STORAGE_FRONTEND_BUFFER item's layout
 *   changes only by appending segments or cutting trailing ones: the item
 *   keeps its \c id and path, and its \c format gains or loses a trailing
 *   "+<memory>". The file keeps a cut memory's bytes unless the item carries
 *   \c RETRO_SAVE_FLAG_EXACT_SIZE. While the content stays loaded, appending
 *   a different memory after a cut is another layout: the frontend keeps a
 *   copy of the file first and does not load the cut bytes into the new
 *   memory. Once the content closes, the frontend no longer knows the cut
 *   memory's tag: a different memory appended in a later session loads those
 *   bytes, and its first write replaces them with no copy. To add a different
 *   memory after a cut, a core appends it after the cut memory again
 *   ("+card+rtc"), or uses a new \c id at a path no earlier layout used.
 *   Append only to match the layout the standalone emulator
 *   uses. An item that replaces a legacy memory keeps the appended bytes in
 *   that memory too, as \c retro_get_memory_data and
 *   \c retro_get_memory_size report it, because frontends without this
 *   interface and netplay's save sync read only that memory; they neither
 *   save nor sync memory in an item of its own. Under a core version from
 *   before the adoption, the frontend writes that memory at its old size and
 *   cuts the rest. Any other change is a new \c id at a path no earlier
 *   layout used: a frontend cannot tell a changed layout from a file of the
 *   same size, so a reused path overwrites the user's only copy. A core
 *   changes a blob's encoding in place only while its \c blob_load reads
 *   every encoding it wrote.
 * - Frontend-owned files. A frontend loads a shorter file into the leading
 *   segments and leaves the rest untouched. It loads the leading bytes of a
 *   longer one and writes the bytes past the item back unchanged, unless the
 *   item carries \c RETRO_SAVE_FLAG_EXACT_SIZE. It never moves, renames or
 *   transforms a file for compatibility. It keeps a copy of a file at least
 *   before the first write that drops bytes past an item, replaces a file
 *   the core refused to read, or replaces a file another program changed
 *   since the frontend last read or wrote it. It may keep these copies, and
 *   records of its own, in folders of the save directory that it keeps for
 *   its own files, such as \c backups and \c records: a core puts no item
 *   there, and a frontend leaves out one that does; \c get_issues names the
 *   folder. It writes a file whole, raw unless the user chose to compress
 *   save files and the item lacks \c RETRO_SAVE_FLAG_RAW_ONLY; a
 *   \c RETRO_SAVE_FLAG_CORE_ENCODES blob under core-specific compression is
 *   stored exactly as \c blob_save gave it. It writes only when the bytes
 *   differ from the file, or, with no file, from the image it filled the
 *   item with, so no file appears for an untouched buffer and an in-game
 *   erase still reaches disk. A frontend reads every encoding it may have
 *   written, so a change of the setting never stops a file from loading; a
 *   file keeps its encoding until its bytes next change.
 *
 * @param[in] data <tt>const struct retro_save_interface *</tt>.
 * Behavior is undefined if \c NULL.
 * @return \c true if the set was registered, or the call came from inside
 * \c retro_unload_game (see Ordering at unload). \c false if it was
 * refused: it registers nothing and, unless it came from inside a function
 * that must not make it (see above), closes the previous set as described
 * above.
 * @see RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE
 * @see retro_save_interface
 */
#define RETRO_ENVIRONMENT_SET_SAVE_INTERFACE (112 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/* Speaker positions, as bits of a layout mask; a frame's channels are
 * interleaved in ascending bit order. The bits are those of the
 * WAVEFORMATEXTENSIBLE channel mask. */
#define RETRO_AUDIO_SPEAKER_FRONT_LEFT            0x001
#define RETRO_AUDIO_SPEAKER_FRONT_RIGHT           0x002
#define RETRO_AUDIO_SPEAKER_FRONT_CENTER          0x004
#define RETRO_AUDIO_SPEAKER_LOW_FREQUENCY         0x008
#define RETRO_AUDIO_SPEAKER_BACK_LEFT             0x010
#define RETRO_AUDIO_SPEAKER_BACK_RIGHT            0x020
#define RETRO_AUDIO_SPEAKER_FRONT_LEFT_OF_CENTER  0x040
#define RETRO_AUDIO_SPEAKER_FRONT_RIGHT_OF_CENTER 0x080
#define RETRO_AUDIO_SPEAKER_BACK_CENTER           0x100
#define RETRO_AUDIO_SPEAKER_SIDE_LEFT             0x200
#define RETRO_AUDIO_SPEAKER_SIDE_RIGHT            0x400

/* The layouts a core is expected to use. Others are accepted where the
 * frontend knows every bit. */
#define RETRO_AUDIO_LAYOUT_MONO   (RETRO_AUDIO_SPEAKER_FRONT_CENTER)
#define RETRO_AUDIO_LAYOUT_STEREO (RETRO_AUDIO_SPEAKER_FRONT_LEFT | RETRO_AUDIO_SPEAKER_FRONT_RIGHT)
#define RETRO_AUDIO_LAYOUT_2_1    (RETRO_AUDIO_LAYOUT_STEREO | RETRO_AUDIO_SPEAKER_LOW_FREQUENCY)
#define RETRO_AUDIO_LAYOUT_QUAD   (RETRO_AUDIO_LAYOUT_STEREO | RETRO_AUDIO_SPEAKER_BACK_LEFT | RETRO_AUDIO_SPEAKER_BACK_RIGHT)
#define RETRO_AUDIO_LAYOUT_5_1    (RETRO_AUDIO_LAYOUT_QUAD | RETRO_AUDIO_SPEAKER_FRONT_CENTER | RETRO_AUDIO_SPEAKER_LOW_FREQUENCY)
#define RETRO_AUDIO_LAYOUT_5_1_SIDE (RETRO_AUDIO_LAYOUT_STEREO | RETRO_AUDIO_SPEAKER_FRONT_CENTER | RETRO_AUDIO_SPEAKER_LOW_FREQUENCY \
                                    | RETRO_AUDIO_SPEAKER_SIDE_LEFT | RETRO_AUDIO_SPEAKER_SIDE_RIGHT)
#define RETRO_AUDIO_LAYOUT_7_1    (RETRO_AUDIO_LAYOUT_5_1 | RETRO_AUDIO_SPEAKER_SIDE_LEFT | RETRO_AUDIO_SPEAKER_SIDE_RIGHT)

/**
 * Result of \c RETRO_ENVIRONMENT_GET_MEMORY_STATUS.
 *
 * Sizes are in bytes; a field the frontend cannot determine is left at 0.
 */
struct retro_memory_status
{
   uint64_t free;   /**< Physical memory currently available to allocate. */
   uint64_t total;  /**< Total physical memory installed. */
};

/**
 * Gives a core access to a link bus hosted by the frontend, so that core
 * instances can emulate consoles joined by a cable, an infrared link or a
 * radio.
 *
 * Each core instance emulates one \em console, and the consoles a frontend
 * runs together are a \em session. A \em port is one link socket of one
 * console; a console may have several. A \em bus is a set of ports the
 * frontend has joined: the two ends of a cable, a chain of four consoles,
 * every radio in a session. The other ports on a port's bus are its \em peers.
 * A port the frontend has joined to nothing is <em>cabled to nothing</em>.
 *
 * The frontend arbitrates emulated time and moves payloads without
 * interpreting them. The wire protocol stays in the cores.
 *
 * Each port has a clock of its own, counted in \em ticks at the rate the core
 * gave when it attached the port. In each advance call
 * (\c retro_link_advance_t or \c retro_link_advance_multi_t) the core
 * publishes the port's <em>local tick</em>, which is where the core is now on
 * that clock, and its \em promise, the tick before which the core will send
 * nothing on that port. The call returns the port's \em grant: how far the
 * frontend lets the core run on that clock.
 *
 * Should be called in \c retro_init or \c retro_load_game. The returned
 * function pointers remain valid until \c retro_deinit, whether or not
 * anything attaches. A core whose port list (\c retro_link_port_info) changes
 * makes the call again with the new list. The call may be made again in any
 * entry point; a new list governs later attaches only, and a port attached
 * under the old list stays attached.
 *
 * \c data points to a <tt>struct retro_link_interface</tt> that the core
 * prepares before the call: it sets the whole struct to zero, then sets
 * \c interface_version to #RETRO_LINK_INTERFACE_VERSION, \c ports to its port
 * list or leaves it \c NULL, and \c flags to its core flags or leaves it 0.
 * The call returns \c false if \c data is \c NULL or \c interface_version is
 * 0. When it returns \c true the frontend has set \c interface_version to the
 * lower of the core's version and the highest version the frontend provides,
 * and has set every function pointer that version defines; none of them is
 * \c NULL. The frontend has written to no other member: a member that only a
 * later version defines is as the core left it, and the core must not use it.
 * When the call returns \c false the core uses no member of the struct.
 *
 * Every function of the interface is called on the thread that is running the
 * core's entry points, the \c retro_* functions the frontend calls.
 * \c send_msg, \c recv_msg, \c peek, \c advance and \c advance_multi are called
 * only inside \c retro_run. \c attach, \c detach and \c peers may also be
 * called inside \c retro_load_game, \c retro_reset, \c retro_unserialize and
 * \c retro_unload_game. Ports still attached when \c retro_unload_game returns
 * are detached by the frontend then, so a console that is gone bounds no peer.
 * A core that emulates on a thread of its own hands its link calls over to the
 * thread that is running \c retro_run.
 *
 * A <em>frame edge</em> is the moment between two \c retro_run calls of a
 * console, and the \em span of a \c retro_run is the emulated time it covers.
 * While a core has a port attached, every \c retro_run of that core covers the
 * same fixed span. That span is a whole number of ticks on the clock of every
 * port the core attaches; a core picks clock rates that make it so. Where the
 * emulated hardware's video frames vary in length or restart (a Game Boy
 * turning its LCD off and on), the core ends \c retro_run by emulated time,
 * not on a video frame, and shows the video frame that finished within it, if
 * any. The frontend places the frame edges of every console in a session on
 * one timeline of emulated time. Consoles started together whose spans are
 * equal reach every frame edge together. Consoles of different spans have
 * their edges at different instants, and one may start a \c retro_run while
 * another is inside one. A core needs to know no span but its own.
 *
 * A port's <em>frame-end tick</em> is the tick on its clock at which the span
 * of the current \c retro_run ends. From a core, each \c retro_run holds these
 * advances, in this order:
 * - The frame-start advance. At the start of every \c retro_run a core
 *   advances every port it has attached, passing as \c local_tick the tick the
 *   port stands at. It does so before it emulates anything and before any
 *   other call on those ports. This gives the frontend each port's tick at a
 *   frame edge. A \c retro_run that finishes a frame saved inside an advance
 *   makes that advance instead (see #RETRO_LINK_SAVE_IN_ADVANCE).
 * - The advances it makes as it runs, as often as it needs to keep running
 *   (see \c retro_link_advance_t).
 * - The frame-end publish. Before \c retro_run returns, a core advances every
 *   port it has attached, passing the port's frame-end tick as both
 *   \c local_tick and \c request_tick, even when it finished an instruction
 *   past that tick (see \c retro_link_advance_t). This advance asks for
 *   nothing, and so returns without waiting.
 *
 * In none of these advances does \c request_tick pass the port's promise or
 * the port's frame-end tick; \c retro_link_advance_t says how the frontend
 * grants a request that does.
 *
 * A core with one attached port may make each of these advances with
 * \c advance. A core with several makes each with one \c advance_multi call
 * that lists them all, never with an \c advance call for each port.
 *
 * After the frame-end publish a port stands at its frame-end tick. The
 * frame-start advance of the next \c retro_run therefore passes the same
 * \c local_tick, unless \c retro_unserialize or \c retro_reset came between.
 *
 * Link behaviour is deterministic: the same inputs give the same result on any
 * frontend. Nothing a core does on a link may depend on host time, such as the
 * wall clock or how long a call took to return. A \em message is one payload
 * sent with \c retro_link_send_t, and its \em stamp is the tick on the sending
 * port's clock that it is sent at, which that call may raise. Its <em>landing
 * tick</em> is the instant of its stamp, after any raise, expressed on the
 * receiving port's clock; a message for a held console lands as the rule on
 * holds below says. A core applies a message at its landing tick, never at the
 * moment it receives it. A message that lands inside an instruction the core
 * finishes past a grant or a frame-end tick (see \c retro_link_advance_t) is
 * applied right after that instruction.
 *
 * A core's save state holds everything its link driver needs: registers, a
 * pending transfer, data latched from a peer, messages received and not yet
 * applied, and whatever makes its tick counters agree with that state. On
 * \c retro_unserialize a core does not reset its link driver, and does not
 * detach and re-attach a port that is attached both before and after. Where
 * the loaded state differs in whether a port exists (a radio that was off is
 * now on), the core attaches or detaches that port inside
 * \c retro_unserialize. Handles stay valid across \c retro_unserialize and
 * \c retro_reset.
 *
 * After \c retro_unserialize or \c retro_reset a port's ticks may be any
 * values, except that a frame saved inside an advance resumes at the ticks it
 * was saved at (see #RETRO_LINK_SAVE_IN_ADVANCE); at any other time they never
 * go backwards. The frontend \em re-joins a port whose numbering has changed
 * in this way, or whose console has been held (below): it pairs the port's
 * tick with an instant of the timeline, the one its own console's frame edge
 * stands at or, after a hold, the one at which the hold ends. The tick it
 * pairs is the \c local_tick of the port's next advance, the one that starts
 * the next \c retro_run, or, for a frame saved inside an advance and loaded,
 * the tick that frame started at, which the session state holds. After a
 * change of numbering, messages in flight land at the same instant as before,
 * expressed in the port's new ticks, and promises, stamps and grants from
 * before the change no longer bind the port's numbering. The port keeps the
 * span it showed before the change (see \c retro_link_advance_t).
 *
 * \c retro_reset is the console's reset button: messages the console had sent
 * stay on the bus, and messages for it are delivered to the console after its
 * reset.
 *
 * The frontend, for its part, keeps these rules:
 * - It saves the state of a session only when every console in it is at a
 *   frame edge or, if its core set #RETRO_LINK_SAVE_IN_ADVANCE, inside an
 *   advance. Beside the cores' states it saves the contents of the bus, which
 *   are the messages in flight, each port's published ticks, the span each
 *   port showed (see \c retro_link_advance_t), the reports pending for each
 *   port and the messages each port that sets #RETRO_LINK_PORT_REPLY_ONLY has
 *   not answered, and, for a console inside an advance, that advance and the
 *   start of its frame. It restores them together, matching ports to the
 *   restored bus by console and port number. A \c retro_run that finishes a
 *   frame saved inside an advance gets that frame's input.
 * - It loads the state of a session only when every console in it is at a
 *   frame edge. To get there it may abandon the frames in progress: it
 *   releases the session (below), each core finishes its frame, and the
 *   frontend discards what those frames produced and loads the state before
 *   any other \c retro_run.
 * - A session state holds which ports are cabled and which consoles are held.
 *   A load restores them with the bus, so each core sees the membership its
 *   state was saved with, no change is reported for the load, and pending
 *   reports come back as saved. A frontend that keeps the current cabling
 *   cables it again after the load, a change like any other.
 * - It may join ports at any moment, wherever the consoles stand: a cable
 *   plugged in, a port joining a shared medium, an attach taking effect, a
 *   port let in when a place under \c max_ports frees. Two ports that did not
 *   hear each other before start to at the later of their two consoles' first
 *   frame edges at or after the change. Before that instant nothing passes
 *   between them and neither bounds the other's grant; from it each bounds the
 *   other as any peer does. A console with no place on the timeline (one never
 *   placed, one held, or one at a frame edge that has made no frame-end
 *   publish since it was placed) is placed at the latest of its placed new
 *   peers' first frame edges at or after the change, so it joins every peer
 *   there; with none, at the latest first frame edge of every placed console
 *   (its current edge, for one whose first frame edge is not known yet), and
 *   with none of those, at the start of the session. A place is rounded up to
 *   the next instant that is a whole tick of the clock of every port in the
 *   console's port list, or of every port it has attached if it gave none. A
 *   port attached later whose clock does not see its console's frame edge as
 *   a whole tick places that console again, as the end of a hold does. While
 *   a console on the bus a join would make is inside a frame and has made no
 *   frame-end publish since it was placed, its first frame edge is not known:
 *   the join, or the end of a hold, waits for a later moment, which the
 *   frontend records for replay.
 * - It takes a port off a bus (a cable pulled, a port left out under
 *   \c max_ports) only when that port's console is at a frame edge, at an
 *   instant t, and while no peer's console has passed its first frame edge at
 *   or after t. The port leaves at once. To each other port of the bus it is a
 *   silent member (see \c retro_link_detach_t) from t until that port's
 *   console reaches its first frame edge at or after t. A message sent to it
 *   after the pull which would land at or after t is dropped; the messages sent
 *   before, and those it sent, stay. A held console's port may be taken off
 *   at any moment: each other port sees it go at its own console's first
 *   frame edge at or after both that moment and the edge where the hold
 *   began, and the held console when its hold ends.
 * - Each port sees a change of its bus's membership at its own console's
 *   first frame edge at or after the change. The frontend records each change
 *   for replay with the frame index, for every console concerned, at which it
 *   applies.
 * - It may \em hold a console, which is to leave it standing at a frame edge
 *   for a time while other consoles run; \c idle_ticks of
 *   \c retro_link_port_info says when it may. A console that is not held is
 *   \em running. A hold begins at a frame edge of the held console, with its
 *   buses idle, wherever the other consoles stand. It ends at once: the
 *   console is placed on the timeline and its ports join as above, and the
 *   time it was held is lost to the link. A hold and its end are recorded for
 *   replay as changes of membership are. A message sent to a held console
 *   waits, and one that would land earlier lands at the frame edge where the
 *   hold ends.
 * - It may \em release every port of the session, to shut the session's link
 *   down or to bring every console to a frame edge for a load: each advance
 *   that has not returned, and each advance made afterwards, returns
 *   #RETRO_LINK_UNBOUNDED, with #RETRO_LINK_WAKE_DETACHED if the core asked
 *   for wake flags (the \c wake_flags of \c retro_link_advance_t). Every core
 *   then finishes its frame and returns from \c retro_run before it is
 *   unloaded or a state is loaded. A release ends only with the load of a
 *   session state, and a core keeps nothing of a release outside its state.
 *   A release is not a pulled cable, which is a change of membership (see
 *   \c retro_link_peers_t).
 *
 * This interface is independent of the netpacket interface
 * (#RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE), and a core may offer both. The
 * frontend starts no netpacket session for consoles it runs in one process on
 * a bus.
 *
 * @param[in,out] data <tt>struct retro_link_interface *</tt>. Prepared by the
 * core and completed by the frontend as described above.
 * @return \c true if the frontend hosts a link bus for this core instance.
 * \c false otherwise, which a core must treat as nothing plugged in. The
 * frontend may return \c false to an instance that is on no bus, such as the
 * hidden copy it runs for run-ahead.
 * @see retro_link_interface
 */
#define RETRO_ENVIRONMENT_GET_LINK_INTERFACE (109 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * Gets version 2 of the camera interface: everything
 * #RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE gives, and the camera's status
 * (why it gives no frames, when it does not) and each frame's time and
 * sequence number.
 *
 * A frontend that does not know this call returns \c false; the core can
 * then ask for #RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE as before. The two
 * are alternatives: a core uses one of them.
 *
 * @param[in,out] data <tt>struct retro_camera_callback_v2 *</tt>.
 * The core sets \c interface_version and the fields it owns, as in
 * \c retro_camera_callback; the frontend fills in the rest.
 * Behavior is undefined if \c NULL.
 * @returns \c true if the frontend provides this interface, even if no
 * camera is available or allowed: \c get_status says which.
 * @see retro_camera_callback_v2
 */
#define RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE_V2 (110 | RETRO_ENVIRONMENT_EXPERIMENTAL)

/**
 * The version of the link interface that this header describes. A core sets
 * the \c interface_version member of \c retro_link_interface to it. A later
 * version only appends members to \c retro_link_interface,
 * \c retro_link_port_info and \c retro_link_wait, and the frontend reads and
 * writes only the members of the version it set in \c interface_version.
 */
#define RETRO_LINK_INTERFACE_VERSION 1

/**
 * The most bytes the payload of one message may hold. \c retro_link_send_t
 * returns \c false for a longer payload.
 */
#define RETRO_LINK_MAX_PAYLOAD 4096

/**
 * Returned by \c retro_link_advance_t, and written to \c grant by
 * \c retro_link_advance_multi_t, when nothing bounds this core on the port:
 * the port is not attached, the port is cabled to nothing, or the frontend has
 * released it. The core then runs freely as far as that port is concerned. It
 * is never returned because the port's peers are held or are silent members
 * (see \c retro_link_detach_t).
 */
#define RETRO_LINK_UNBOUNDED ((uint64_t)-1)

/**
 * Value of the \c to argument of \c retro_link_send_t meaning "every other
 * port on this port's bus".
 */
#define RETRO_LINK_BROADCAST 0xFF

/**
 * Reports made through the \c wake_flags argument of \c retro_link_advance_t
 * and the \c wake_flags member of \c retro_link_wait, to a core that asks for
 * them. More than one may be set. The frontend reports only the flags of the
 * version it set in \c interface_version.
 *
 * A flag is a report attached to a return the advance makes anyway: asking for
 * flags changes neither when an advance returns nor what it grants. An advance
 * never returns early for a message. The one return that comes before a
 * request is granted is the release (see
 * #RETRO_ENVIRONMENT_GET_LINK_INTERFACE); #RETRO_LINK_WAKE_DETACHED reports
 * it, and that return comes whether or not the core asked for flags.
 *
 * A report is not lost when a core does not ask for it: it stays pending, and
 * is given on the port's next advance that asks for reports. The last report
 * is the return of the port's previous advance that asked for them. A core
 * that asks on only some advances is thus told, on each that asks, what has
 * happened since the last report. Pending reports are kept across
 * \c retro_reset and holds. A detach or a release discards them: a return that
 * reports #RETRO_LINK_WAKE_DETACHED reports nothing else. For the first advance
 * that asks for reports after a port's attach, the attach counts as the last
 * report: if the port is on a bus by then, its joining is a membership change,
 * reported as #RETRO_LINK_WAKE_TOPOLOGY.
 *
 * A core should refresh \c retro_link_peers_t on #RETRO_LINK_WAKE_TOPOLOGY
 * before asking to advance again. It does not wait for
 * #RETRO_LINK_WAKE_MESSAGE before it receives: a core receives after every
 * advance, whether or not a flag was reported (see \c retro_link_advance_t).
 *
 * #RETRO_LINK_WAKE_NONE is no report. Set by the core in \c retro_link_wait
 * before a call, it also means that the entry asks for no reports.
 */
#define RETRO_LINK_WAKE_NONE     0u
/**
 * Since the last report, a grant has made receivable on this port a message
 * that was not receivable before (see \c retro_link_recv_t). For a core that
 * asks on every advance, that grant is this return's; for one that asks only
 * on some, it may be the grant of an earlier advance that did not ask.
 */
#define RETRO_LINK_WAKE_MESSAGE  (1u << 0)
/**
 * This port's bus membership has changed since the last report. A cable pulled
 * from the port or plugged into it is such a change. A port sees a change only
 * at a frame edge of its own console, when none of its advances is waiting, so
 * a change makes no advance return early: it is reported on the port's next
 * advance that asks for reports.
 */
#define RETRO_LINK_WAKE_TOPOLOGY (1u << 1)
/**
 * The port is not attached, or the frontend has released it. The grant is
 * #RETRO_LINK_UNBOUNDED.
 */
#define RETRO_LINK_WAKE_DETACHED (1u << 2)

/**
 * Flag of \c retro_link_port_info for a port on a shared medium: every port in
 * the session that sets this flag with the same protocol id is on one bus as
 * far as \c max_ports allows, and hears every other there with no cabling
 * step. A port with no peer is cabled to nothing. A radio, or a wired network
 * every console shares, such as an Ethernet hub, sets it. A cable or an
 * infrared port does not, and the user joins those.
 *
 * A radio port sends with #RETRO_LINK_BROADCAST or to one peer's index on the
 * bus (see \c retro_link_peers_t), and keeps channels, beacons and addressing
 * in the payload. Its promise is one air-time ahead of its local tick, an
 * air-time being one transmission's duration on the medium. A radio that is
 * switched off detaches its port (see \c retro_link_detach_t).
 */
#define RETRO_LINK_PORT_SHARED_MEDIUM (1u << 0)

/**
 * Flag of \c retro_link_port_info for a port that sends only to answer.
 * Each message it sends answers one message the port received, and goes to
 * that message's sender alone: \c to names the sender, or is
 * #RETRO_LINK_BROADCAST on a bus where the sender is the only other port.
 * It answers the earliest message from that sender the port has received
 * and not answered, and its stamp, after any raise to the promise, is at or
 * after that message's landing tick. A message is answered once at most,
 * and may be left unanswered. The port keeps its promise as any port does.
 *
 * Such a port holds a peer back only while it has a message from that peer
 * it has not answered, and then to the later of the bound any port sets (see
 * \c retro_link_advance_t) and the instant the earliest such message was
 * stamped at. A message the port leaves unanswered keeps holding that peer
 * back, as a port without the flag would, until the peer leaves the port's
 * bus. The frontend refuses a send from the port that would reach a port
 * other than the sender, or that answers no message the core has been
 * handed (see \c retro_link_recv_t and \c retro_link_peek_t):
 * \c retro_link_send_t returns \c false. The messages a port has not
 * answered are part of the bus contents a session state holds. A port
 * forgets those from a peer when it sees that peer leave its bus, including
 * one that left and joined again since the port's last frame edge (it
 * forgets those sent before the peer left), and all of them when it leaves;
 * a send that would answer only forgotten messages is refused as one that
 * answers none.
 *
 * A frontend may decline the flag for a port, but only as it attaches the
 * port: it then holds peers back by the port's promise and refuses none of
 * its sends, as for a port without the flag. Once it honours the flag for a
 * port it does so until the port is detached, however many messages the
 * port leaves unanswered, and a session state holds whether it does. The
 * flag changes when consoles run, never what they compute, so ports that set
 * it and ports that do not join under the same protocol id. A frontend that
 * does not know the flag holds peers back by the port's promise.
 */
#define RETRO_LINK_PORT_REPLY_ONLY (1u << 1)

/**
 * Flag of the \c flags member of \c retro_link_interface, set by a core whose
 * \c retro_serialize_size and \c retro_serialize may be called while one of
 * its advances has not returned (see \c retro_link_advance_t). Its state then
 * holds that advance. After the state is loaded, the core's next
 * \c retro_run starts by making that advance again in place of the
 * frame-start advance, with the same entries, \c local_tick, \c safe_tick and
 * \c request_tick, asking for reports as before. It then runs to the
 * frame-end tick of the frame it was saved in and makes the frame-end publish
 * there: that \c retro_run covers the rest of that frame only. The advance
 * made again returns with the grant and the reports the one saved would have
 * had.
 */
#define RETRO_LINK_SAVE_IN_ADVANCE (1u << 0)

/**
 * The protocol ids in use, named as \c retro_link_attach_t says. The first
 * core to ship an id defines its payloads, and every later core matches them.
 */
#define RETRO_LINK_PROTOCOL_DOOM_NET       "doom-net"
#define RETRO_LINK_PROTOCOL_ETHERNET       "ethernet"
#define RETRO_LINK_PROTOCOL_GB_SIO         "gb-sio"
#define RETRO_LINK_PROTOCOL_GBA_JOY        "gba-joy"
#define RETRO_LINK_PROTOCOL_GBA_SIO        "gba-sio"
#define RETRO_LINK_PROTOCOL_GBC_IR         "gbc-ir"
#define RETRO_LINK_PROTOCOL_GG_EXT         "gg-ext"
#define RETRO_LINK_PROTOCOL_JAG_UART       "jag-uart"
#define RETRO_LINK_PROTOCOL_LYNX_COMLYNX   "lynx-comlynx"
#define RETRO_LINK_PROTOCOL_NGP_SIO        "ngp-sio"
#define RETRO_LINK_PROTOCOL_PS2_ILINK_1394 "ps2-ilink-1394"
#define RETRO_LINK_PROTOCOL_PSP_ADHOC      "psp-adhoc"
#define RETRO_LINK_PROTOCOL_PSX_SIO        "psx-sio"
#define RETRO_LINK_PROTOCOL_QUAKE_DGRAM    "quake-dgram"
#define RETRO_LINK_PROTOCOL_QUAKE3_NET     "quake3-net"
#define RETRO_LINK_PROTOCOL_SATURN_SCI     "saturn-sci"
#define RETRO_LINK_PROTOCOL_VB_COMM        "vb-comm"
#define RETRO_LINK_PROTOCOL_VMU_SIO        "vmu-sio"
#define RETRO_LINK_PROTOCOL_WS_SIO         "ws-sio"

/**
 * An attached port. Returned by \c retro_link_attach_t and passed to every
 * other call. Opaque to the core. There is one handle for each port number of a
 * core instance, from the port's first attach until \c retro_deinit returns, so
 * a re-attach returns the same handle. A handle stays valid across
 * \c retro_unserialize and \c retro_reset, and stays live while its port is
 * cabled to nothing. \c NULL is never a handle, and a call passed \c NULL
 * answers as for a port that is not attached.
 */
typedef struct retro_link_port retro_link_port_t;

/**
 * Attaches one of the core's ports, which lets the frontend join it to a bus.
 *
 * An attach made inside \c retro_run takes effect at a later frame edge of its
 * console, which the frontend chooses and records as an input for replay;
 * until then the port is cabled to nothing. An attach made inside
 * \c retro_load_game, \c retro_reset, \c retro_unserialize or
 * \c retro_unload_game is at a frame edge already.
 *
 * If the core has given a port list, the three arguments must match one entry
 * of it.
 *
 * @param port The core's port number. A console with more than one socket
 * distinguishes them here.
 * @param protocol_id Names the emulated wire protocol. Ports whose ids differ
 * are never joined to each other. An id is lowercase, the system, a hyphen and
 * the port, such as "gb-sio", "gbc-ir" or "gba-sio" (see the
 * \c RETRO_LINK_PROTOCOL_* macros). A cable is named after the system whose
 * port defines it. A standard medium that several systems share is named
 * after the standard alone, such as "ethernet", and its ports set
 * #RETRO_LINK_PORT_SHARED_MEDIUM where they share one hub. A change to a
 * payload format takes a new id, so builds that disagree on the format never
 * join. RetroArch's libretro-common/link/PROTOCOLS.md gives the payloads.
 * @param clock_rate Ticks of this port's clock per second of emulated time,
 * e.g. 16777216 for a Game Boy Advance. Must not be zero.
 * @return A handle for every other call on this port, or \c NULL if the port
 * could not be attached. \c NULL when the core has given a port list and the
 * arguments match no entry of it. Attaching an attached port returns its handle
 * if \c protocol_id and \c clock_rate are those it was attached with, and
 * \c NULL otherwise, without consulting the port list, so a new list does not
 * change an attach already made.
 */
typedef retro_link_port_t *(RETRO_CALLCONV *retro_link_attach_t)(unsigned port,
      const char *protocol_id, uint64_t clock_rate);

/**
 * Detaches a port, which leaves its bus.
 *
 * A detach made inside \c retro_run takes effect at a later frame edge of its
 * console, which the frontend chooses and records as an input for replay.
 * Until then the port stays on its bus as a silent member: from the moment
 * of the call it bounds no peer's grant, and at that edge the messages sent
 * to it are dropped. A port whose peers are all held or silent members is
 * granted its request, bounded as \c retro_link_advance_t says. The detached
 * port leaves its bus at that edge, a membership change each peer sees at the
 * first frame edge of its own console at or after it and is told of through
 * #RETRO_LINK_WAKE_TOPOLOGY on its next advance that asks for reports. A
 * detach made inside \c retro_load_game, \c retro_reset, \c retro_unserialize
 * or \c retro_unload_game is at a frame edge already.
 *
 * After a detach the core's own calls on the handle answer at once, even inside
 * \c retro_run, as for a port that is not attached, while each peer keeps it as
 * a silent member until that peer sees the change.
 *
 * @param handle The handle returned by \c retro_link_attach_t.
 */
typedef void (RETRO_CALLCONV *retro_link_detach_t)(retro_link_port_t *handle);

/**
 * Current membership of this port's bus.
 *
 * The membership a port sees changes only at a frame edge of its own console.
 * A core learns of a change on the port's next advance that asks for wake
 * flags, through #RETRO_LINK_WAKE_TOPOLOGY, and reads the new membership with
 * this call. A port's index on its bus is fixed while the membership it sees
 * is unchanged; indexes are assigned in the order of the session's consoles,
 * then of port numbers. The indexes of the other calls on a port are in the
 * membership that port sees.
 *
 * A pulled cable is a membership change, not a detach. The handle stays live,
 * the port is cabled to nothing, and this call returns -1. The ports left on
 * the bus stay bound by each other. Plugging the cable back is another change.
 *
 * @param handle The handle returned by \c retro_link_attach_t.
 * @param[out] count If non-\c NULL, receives the number of ports on the bus,
 * including this one, or 0 when the call returns -1.
 * @return This port's index on the bus, or -1 when the port is not attached or
 * is cabled to nothing.
 */
typedef int (RETRO_CALLCONV *retro_link_peers_t)(retro_link_port_t *handle, unsigned *count);

/**
 * Queues \c buf for delivery to a peer, stamped at \c tick on this port's
 * clock. The frontend copies the payload before the call returns. A payload
 * longer than #RETRO_LINK_MAX_PAYLOAD is refused.
 *
 * The message reaches the ports on the bus as this port sees it when it is
 * sent: the port that \c to names, or every other port with
 * #RETRO_LINK_BROADCAST. A port on the bus that has not yet advanced is among
 * them. A port that joins the bus later does not get the message.
 *
 * @param handle The handle returned by \c retro_link_attach_t.
 * @param tick When the event happens, on this port's clock. The core stamps at
 * or after the promise the port has published; the frontend raises a lower
 * stamp to that promise and still sends the message. The stamp must not be
 * below the \c local_tick of the port's latest advance.
 * @param to The receiving port's index on the bus, in the membership this
 * port sees, or #RETRO_LINK_BROADCAST.
 * @param buf The payload. May be \c NULL only when \c len is 0.
 * @param len The payload's length in bytes. 0 sends a message whose payload is
 * empty.
 * @return In this order: \c false if the port is not attached, \c len exceeds
 * #RETRO_LINK_MAX_PAYLOAD or \c buf is \c NULL with \c len above 0, whatever
 * the port's cabling; otherwise \c true on a port that is cabled to nothing or
 * has been released, whatever index \c to names, and the message is dropped, as
 * on a cable with nothing at its other end; otherwise \c false if \c to is an
 * index that names no other port on the bus, or if the port sets
 * #RETRO_LINK_PORT_REPLY_ONLY and the message answers none as that flag says.
 * The call may also return \c false when the frontend is out of memory. Nothing
 * is queued when the call returns \c false.
 */
typedef bool (RETRO_CALLCONV *retro_link_send_t)(retro_link_port_t *handle, uint64_t tick,
      unsigned to, const void *buf, size_t len);

/**
 * Takes the next message off this port's queue: copies its payload to \c buf
 * and removes it from the queue.
 *
 * Messages come out ordered by landing tick, then by the sender's index on the
 * bus, then in the order they were sent.
 *
 * A message is \em receivable once its landing tick is below the port's grant,
 * the value the port's latest advance gave, and it is handed out only then. By
 * then nothing sent later can land before it, so the order above is final.
 * Until then it stays queued. Messages become receivable as grants pass their
 * landing ticks, so a core calls this after every advance, until no message
 * can be handed out, whether or not a flag was reported (see
 * \c retro_link_advance_t).
 *
 * When no message can be handed out the call returns \c false and writes 0 to
 * \c *len. When \c *len on entry is less than the length of the next message
 * the call returns \c false, writes that length to \c *len and leaves the
 * message queued. So after \c false, \c *len is 0 for nothing to take and
 * otherwise the capacity to call again with. A message whose payload is empty
 * is taken with \c true and \c *len 0.
 *
 * When \c buf is \c NULL and a message can be handed out, the call removes
 * that message without copying it, whatever \c *len was, and returns \c true;
 * \c *len is then not meaningful. This discards the message
 * \c retro_link_peek_t returned.
 *
 * @param handle The handle returned by \c retro_link_attach_t.
 * @param[out] tick The landing tick: when the event lands, on this port's
 * clock. Not written when \c NULL.
 * @param[out] from The sender's index on the bus, in the membership this port
 * saw at the instant the sender stood at when it sent or, if this port did
 * not see the sender then, in the membership it saw when the message
 * landed. Not written when \c NULL.
 * @param[out] buf Receives the payload. \c NULL to discard the message.
 * @param[in,out] len Buffer capacity on entry, bytes written on return. After
 * \c false, 0 or the length needed, as above. \c NULL only with a \c NULL
 * \c buf, to discard; with a buffer and a \c NULL \c len the call takes
 * nothing and returns \c false.
 * @return \c true when a message was taken. \c false when no message can be
 * handed out or the buffer is too small; \c *len tells which.
 */
typedef bool (RETRO_CALLCONV *retro_link_recv_t)(retro_link_port_t *handle, uint64_t *tick,
      unsigned *from, void *buf, size_t *len);

/**
 * Publishes a port's local tick and promise, then asks how far the core may
 * run on that port's clock. The value returned is the port's grant.
 *
 * A core never emulates past the grant of any port it has attached, except to
 * finish the instruction in progress (below). So a core with an attached port
 * calls this as often as it needs to keep running. A core that advances only
 * when the emulated program polls the port breaks this rule.
 *
 * Since many emulators stop only between instructions, a core may finish the
 * instruction in progress past a port's grant or past its frame-end tick (see
 * #RETRO_ENVIRONMENT_GET_LINK_INTERFACE). On that port the core counts as
 * having stopped at that tick: it passes the grant as the \c local_tick of its
 * next advance, or the frame-end tick in the frame-end publish, and carries
 * the time it ran beyond that tick over into what it runs next, toward the
 * next grant or in the next \c retro_run.
 *
 * This call is \c retro_link_advance_multi_t with one entry. A core with more
 * than one attached port does not use it: it advances all its ports together
 * with \c retro_link_advance_multi_t, at the start of \c retro_run and every
 * time after.
 *
 * \c request_tick never passes the port's promise. The frontend grants a
 * request that passes the promise as if it were the promise. So a port whose
 * promise equals its local tick is granted nothing beyond where it stands: a
 * core that wants to run promises ahead. With every request within its port's
 * promise, the port that holds the lowest promise on a bus asks for no more
 * than every peer has promised, so some port can always be granted.
 *
 * \c request_tick never passes the port's frame-end tick either (see
 * #RETRO_ENVIRONMENT_GET_LINK_INTERFACE). The frontend grants a request that
 * passes the frame-end tick as if it were that tick. For this the frontend
 * takes the frame-end tick to be the port's tick at the frame edge plus the
 * span the port showed in its previous \c retro_run: from the \c local_tick
 * of that run's frame-start advance or, in a run that finished a frame saved
 * inside an advance, from the tick that frame started at, to its frame-end
 * publish. The port's tick at the frame edge is the one its frame-end publish
 * gave; in a \c retro_run that finishes a frame saved inside an advance, the
 * tick that frame started at, which the session state holds; and otherwise,
 * in the first \c retro_run after a change of numbering (\c retro_unserialize
 * or \c retro_reset), the \c local_tick of its frame-start advance. A change
 * of numbering keeps the span; a hold does not. There is no such span, and
 * no request is bounded by the frame end, in the first \c retro_run after
 * the port is attached, after a hold of its console ends or after a
 * \c retro_run with no frame-end publish, unless a session state loaded
 * since then restored the span.
 *
 * The call returns when the request, bounded in these two ways, can be
 * granted. It never returns early for a message, and its grant is never short
 * of the request so bounded. The frame-end publish, whose \c request_tick is
 * its \c local_tick, asks for nothing and returns without waiting. The call
 * returns #RETRO_LINK_UNBOUNDED when the port is not attached, is cabled to
 * nothing or has been released. A release (see
 * #RETRO_ENVIRONMENT_GET_LINK_INTERFACE) is the one case in which the call
 * returns before its request is granted.
 *
 * After every return of this call, and before it emulates further, a core
 * takes the messages off the port's queue until none can be handed out (see
 * \c retro_link_recv_t and \c retro_link_peek_t), whether or not a wake flag
 * was reported. Messages become receivable as grants pass their landing ticks,
 * so any return may have made some receivable.
 *
 * The call may take arbitrarily long to return, measured in host time or in
 * frames the user sees. Until it returns the frontend may run other consoles
 * on the same thread, and it calls no entry point of this core, except
 * \c retro_serialize_size and \c retro_serialize of a core that set
 * #RETRO_LINK_SAVE_IN_ADVANCE, on the thread that runs its entry points while
 * the advance waits; those make no link call.
 *
 * The grant depends only on the ticks the running consoles have published, on
 * which consoles are held and on the messages that ports setting
 * #RETRO_LINK_PORT_REPLY_ONLY have not answered, with no wall-clock input and
 * no timeout. Consoles that are running are always in step: whether or not the
 * bus is idle (see \c idle_ticks of \c retro_link_port_info), a port's grant
 * never passes the promise of a peer whose console is running, except a peer
 * whose core has detached it or that sets #RETRO_LINK_PORT_REPLY_ONLY, which
 * holds it back only as that flag says. A held console counts as silent, so a
 * running console's advance waits only for the other running consoles (see
 * \c retro_link_detach_t for a port whose peers are all silent). Ticks of
 * different clock rates compare as instants on the session's timeline (see
 * #RETRO_ENVIRONMENT_GET_LINK_INTERFACE); a bound taken onto another clock
 * rounds down, so no grant passes it, and a landing tick rounds up, so no
 * message lands before its instant. A port whose tick at its console's current
 * frame edge the frontend does not know (in the first \c retro_run after an
 * attach, after \c retro_unserialize, \c retro_reset or a hold, or after a
 * \c retro_run with no frame-end publish) bounds every peer's grant at that
 * edge's instant until its frame-start advance gives the tick; one that sets
 * #RETRO_LINK_PORT_REPLY_ONLY does so only as that flag says. The tick is known
 * in a \c retro_run that finishes a frame saved inside an advance: the session
 * state holds it.
 *
 * @param handle The handle returned by \c retro_link_attach_t.
 * @param local_tick Where the core is now on this port's clock, counted as
 * above for an instruction in progress.
 * @param safe_tick The port's promise: the core will send nothing on this port
 * stamped before this tick. Must be at least \c local_tick. A promise is never
 * lowered: the frontend keeps the highest value published and ignores a lower
 * one. Peers cannot advance past \c local_tick unless \c safe_tick is ahead of
 * it.
 * @param request_tick How far the core is asking to advance. Never past the
 * port's promise, which is \c safe_tick or a higher value published earlier,
 * and never past the port's frame-end tick, as above.
 * @param[out] wake_flags If non-\c NULL, receives the \c RETRO_LINK_WAKE_*
 * reports for this return and those left pending by earlier advances that did
 * not ask. Each membership change is reported once; a release is reported on
 * every call that asks. \c NULL asks for no reports and changes nothing else:
 * the call returns at the same point with the same grant, and the reports
 * stay pending.
 * @return The tick this core may advance to, or #RETRO_LINK_UNBOUNDED. It
 * never exceeds \c request_tick unless \c local_tick or a previous grant
 * already stood further on, and is never less than either. It is short of
 * \c request_tick only where the request passed the port's promise, the port's
 * frame-end tick or, in \c retro_link_advance_multi_t, the earliest promise
 * among the entries, and was granted as if it were the lowest of the bounds it
 * passed. A previous grant of #RETRO_LINK_UNBOUNDED is not a tick and does not
 * count as one here.
 */
typedef uint64_t (RETRO_CALLCONV *retro_link_advance_t)(retro_link_port_t *handle,
      uint64_t local_tick, uint64_t safe_tick, uint64_t request_tick,
      uint32_t *wake_flags);

/**
 * One entry of a core's port list, which tells the frontend about the core's
 * ports before they attach. The list is an array of pointers to entries,
 * ended by a \c NULL pointer.
 *
 * A core gives the list in the \c ports member of \c retro_link_interface when
 * it calls #RETRO_ENVIRONMENT_GET_LINK_INTERFACE, and gives it again, by
 * making that call again, when it changes. The frontend keeps its own copy of
 * the list, strings included. What the core passes to \c retro_link_attach_t
 * must match the list. A core that gives no list still works: the frontend
 * learns its ports as they attach, each with \c max_ports, \c flags and
 * \c idle_ticks 0, so none of them is on a shared medium. A port attached
 * that a list does not name is learned the same way.
 */
struct retro_link_port_info
{
   /** The core's port number, as passed to \c retro_link_attach_t. */
   unsigned    port;
   /**
    * Names the emulated wire protocol, as passed to \c retro_link_attach_t,
    * which says how ids are named. Must not be \c NULL.
    */
   const char *protocol_id;
   /** A name for the port, for the frontend's menus. */
   const char *desc;
   /**
    * Ticks of this port's clock per second of emulated time, as passed to
    * \c retro_link_attach_t.
    */
   uint64_t    clock_rate;
   /**
    * The most ports a bus of this kind joins, this one included: 2 for a Game
    * Boy cable, 4 for a Game Boy Advance cable. 0 for no limit below 255, the
    * most ports any bus joins (their indexes run from 0 to 254, and
    * #RETRO_LINK_BROADCAST is 0xFF); a larger value counts as 255. A port
    * whose \c max_ports is 1 joins no bus.
    *
    * This bounds every bus the port joins, cabled or on a shared medium. When
    * more ports would form one bus than the \c max_ports of one of them allows,
    * the frontend takes them in the order of the session's consoles, then of
    * port numbers, and lets each join only if the bus with it stays within the
    * \c max_ports of every port on it. A port that leaves the bus keeps its
    * place there for each port that still sees it as a silent member, until
    * that port sees it go. A port that would take the place of a port whose
    * console is inside a frame waits for a later frame edge of that console,
    * chosen and recorded as for an attach made inside \c retro_run. A port
    * left out is cabled to nothing
    * (\c retro_link_peers_t returns -1 and its grant is #RETRO_LINK_UNBOUNDED)
    * until a place frees at a later frame edge; its joining then is a
    * membership change, reported as #RETRO_LINK_WAKE_TOPOLOGY.
    */
   unsigned    max_ports;
   /**
    * \c RETRO_LINK_PORT_* bits. The frontend ignores the bits that the version
    * it set in \c interface_version does not define.
    */
   unsigned    flags;
   /**
    * A hint: the quiet span, in ticks of this port's clock, after which the
    * frontend may treat the port's bus as idle. 0 for the frontend's default.
    *
    * The frontend decides when a bus is \em idle: nothing on it is
    * undelivered, and nothing has been sent on it for the quiet span. Idle
    * changes no grant. It only permits the frontend to hold a console at a
    * frame edge (see #RETRO_ENVIRONMENT_GET_LINK_INTERFACE), or to run one
    * while its neighbours are held. A core must cope with a peer that is
    * silent for any span of emulated time.
    */
   uint64_t    idle_ticks;
};

/**
 * One port's entry in a \c retro_link_advance_multi_t call, which the core
 * passes a pointer to. The core sets \c handle, \c local_tick, \c safe_tick,
 * \c request_tick and \c wake_flags before every call; the call writes
 * \c grant and \c wake_flags.
 */
struct retro_link_wait
{
   /** The port this entry is for. */
   retro_link_port_t *handle;
   /**
    * Where the core is now on this port's clock, counted as
    * \c retro_link_advance_t says for an instruction in progress.
    */
   uint64_t local_tick;
   /** This port's promise, as \c safe_tick of \c retro_link_advance_t. */
   uint64_t safe_tick;
   /**
    * How far the core is asking to advance on this port's clock. Bounded as
    * \c request_tick of \c retro_link_advance_t is, and by the earliest
    * promise among the call's entries (see \c retro_link_advance_multi_t).
    */
   uint64_t request_tick;
   /**
    * Written by the call: this port's grant, as \c retro_link_advance_t
    * returns it. #RETRO_LINK_UNBOUNDED when the port is not attached, is
    * cabled to nothing or has been released.
    */
   uint64_t grant;
   /**
    * On entry, #RETRO_LINK_WAKE_NONE asks for no reports, as a \c NULL
    * \c wake_flags does in \c retro_link_advance_t; any other value asks for
    * wake flags. On return, if the entry asked, the \c RETRO_LINK_WAKE_*
    * reports for this port as that argument receives them, pending ones
    * included; if it did not, #RETRO_LINK_WAKE_NONE, and they stay pending.
    */
   uint32_t wake_flags;
};

/**
 * Advances every attached port of a core in one call. Each entry publishes its
 * port's own local tick and promise and carries its own request, and receives
 * its own grant and wake flags. What \c retro_link_advance_t says of how a
 * request is bounded and granted, of the instruction in progress, of the
 * release, of how long the call may take, of what a grant depends on and of
 * the wake flags holds here for each entry.
 *
 * One more bound applies here. No entry's \c request_tick passes the earliest
 * promise among the call's entries, the promises and the request being
 * compared as instants of emulated time. The earliest promise counts only the
 * entries not granted #RETRO_LINK_UNBOUNDED. The frontend grants a request
 * beyond that instant as if it were at it. Otherwise the core whose port holds
 * the lowest promise on one bus could be waiting on another of its ports.
 *
 * The call returns when every entry's request, so bounded, can be granted. It
 * never returns early for a message, and no entry's grant is short of its
 * request so bounded. The core then runs as far as the smallest headroom among
 * the entries, the headroom of an entry being the emulated time from its
 * \c local_tick to its \c grant. An entry granted #RETRO_LINK_UNBOUNDED sets
 * no limit.
 *
 * After every return of this call, and before it emulates further, the core
 * takes the messages off the queue of every port listed until none can be
 * handed out, whether or not a wake flag was reported for that port (see
 * \c retro_link_advance_t).
 *
 * A core with more than one attached port advances them only with this call,
 * never one at a time: a core waiting on one bus could not answer the consoles
 * waiting for it on another.
 *
 * @param[in,out] waits An array of \c count pointers, one to an entry for
 * each port the core has attached, each port exactly once. A port listed twice
 * is the core's error, and the result is unspecified.
 * @param count The number of pointers in \c waits. With 0 the call returns at
 * once.
 */
typedef void (RETRO_CALLCONV *retro_link_advance_multi_t)(
      struct retro_link_wait *const *waits, unsigned count);

/**
 * Returns the next message on this port's queue without removing it.
 *
 * The message is the one \c retro_link_recv_t would take next: the same order
 * applies, and a message is returned only once its landing tick is below the
 * port's grant.
 *
 * The pointer returned points into memory the frontend owns. The core reads
 * the payload there and neither writes to it nor frees it. The pointer stays
 * valid until the next \c recv_msg, \c peek, \c advance or \c advance_multi
 * call on this port, or until \c retro_run returns, whichever comes first.
 *
 * A \c retro_link_recv_t call with a \c NULL \c buf discards the message this
 * call returned.
 *
 * @param handle The handle returned by \c retro_link_attach_t.
 * @param[out] tick The landing tick: when the event lands, on this port's
 * clock. Not written when \c NULL.
 * @param[out] from The sender's index on the bus, in the membership this port
 * saw at the instant the sender stood at when it sent or, if this port did
 * not see the sender then, in the membership it saw when the message
 * landed. Not written when \c NULL.
 * @param[out] len The payload's length in bytes. 0 when there is no message to
 * return. Not written when \c NULL.
 * @return The payload, or \c NULL when there is no message to return. A
 * message whose payload is empty gives a pointer that is not \c NULL, with
 * nothing to read there, so the return alone says whether there is a message.
 */
typedef const void *(RETRO_CALLCONV *retro_link_peek_t)(
      retro_link_port_t *handle, uint64_t *tick, unsigned *from, size_t *len);

/**
 * The link interface, exchanged through #RETRO_ENVIRONMENT_GET_LINK_INTERFACE.
 * The core sets \c interface_version, \c ports and \c flags. The frontend sets
 * \c interface_version again and fills in the function pointers. Every member
 * below belongs to version 1. A later version only appends members to this
 * struct, to \c retro_link_port_info and to \c retro_link_wait, and the
 * frontend reads and writes only the members of the version it set.
 */
struct retro_link_interface
{
   /**
    * Set by the core to #RETRO_LINK_INTERFACE_VERSION before the call. Set by
    * the frontend to the version it provides, which is never higher.
    */
   unsigned interface_version;
   /**
    * Set by the core: its port list, an array of pointers to entries ended by
    * a \c NULL pointer, or \c NULL for none. See \c retro_link_port_info.
    */
   const struct retro_link_port_info *const *ports;
   /**
    * Set by the core: its core flags, #RETRO_LINK_SAVE_IN_ADVANCE or 0. The
    * frontend ignores the bits that the version it set in
    * \c interface_version does not define, so that version tells the core
    * which of its bits count.
    */
   unsigned flags;
   /** Attach a port. */
   retro_link_attach_t  attach;
   /** Detach a port. */
   retro_link_detach_t  detach;
   /** Who else is on this port's bus. */
   retro_link_peers_t   peers;
   /** Queue a payload for a peer. */
   retro_link_send_t    send_msg;
   /** Take the next payload off the queue. */
   retro_link_recv_t    recv_msg;
   /** Publish a position, ask how far to run. */
   retro_link_advance_t advance;
   /** The same for every attached port in one call. */
   retro_link_advance_multi_t advance_multi;
   /** Look at the next payload without taking it. */
   retro_link_peek_t          peek;
};

/**@}*/

/**
 * @defgroup GET_VFS_INTERFACE File System Interface
 * @brief File system functionality.
 *
 * @section File Paths
 * File paths passed to all libretro filesystem APIs shall be well formed UNIX-style,
 * using "/" (unquoted forward slash) as the directory separator
 * regardless of the platform's native separator.
 *
 * Paths shall also include at least one forward slash
 * (e.g. use "./game.bin" instead of "game.bin").
 *
 * Other than the directory separator, cores shall not make assumptions about path format.
 * The following paths are all valid:
 * @li \c C:/path/game.bin
 * @li \c http://example.com/game.bin
 * @li \c #game/game.bin
 * @li \c ./game.bin
 *
 * Cores may replace the basename or remove path components from the end, and/or add new components;
 * however, cores shall not append "./", "../" or multiple consecutive forward slashes ("//") to paths they request from the front end.
 *
 * The frontend is encouraged to do the best it can when given an ill-formed path,
 * but it is allowed to give up.
 *
 * Frontends are encouraged, but not required, to support native file system paths
 * (including replacing the directory separator, if applicable).
 *
 * Cores are allowed to try using them, but must remain functional if the frontend rejects such requests.
 *
 * Cores are encouraged to use the libretro-common filestream functions for file I/O,
 * as they seamlessly integrate with VFS,
 * deal with directory separator replacement as appropriate
 * and provide platform-specific fallbacks
 * in cases where front ends do not provide their own VFS interface.
 *
 * @see RETRO_ENVIRONMENT_GET_VFS_INTERFACE
 * @see retro_vfs_interface_info
 * @see file_path
 * @see retro_dirent
 * @see file_stream
 *
 * @{
 */

/**
 * Opaque file handle.
 * @since VFS API v1
 */
struct retro_vfs_file_handle;

/**
 * Opaque directory handle.
 * @since VFS API v3
 */
struct retro_vfs_dir_handle;

/** @defgroup RETRO_VFS_FILE_ACCESS File Access Flags
 * File access flags.
 * @since VFS API v1
 * @{
 */

/** Opens a file for read-only access. */
#define RETRO_VFS_FILE_ACCESS_READ            (1 << 0)

/**
 * Opens a file for write-only access.
 * Any existing file at this path will be discarded and overwritten
 * unless \c RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING is also specified.
 */
#define RETRO_VFS_FILE_ACCESS_WRITE           (1 << 1)

/**
 * Opens a file for reading and writing.
 * Any existing file at this path will be discarded and overwritten
 * unless \c RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING is also specified.
 */
#define RETRO_VFS_FILE_ACCESS_READ_WRITE      (RETRO_VFS_FILE_ACCESS_READ | RETRO_VFS_FILE_ACCESS_WRITE)

/**
 * Opens a file without discarding its existing contents.
 * Only meaningful if \c RETRO_VFS_FILE_ACCESS_WRITE is specified.
 */
#define RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING (1 << 2) /* Prevents discarding content of existing files opened for writing */

/** @} */

/** @defgroup RETRO_VFS_FILE_ACCESS_HINT File Access Hints
 *
 * Hints to the frontend for how a file will be accessed.
 * The VFS implementation may use these to optimize performance,
 * react to external interference (such as concurrent writes),
 * or it may ignore them entirely.
 *
 * Hint flags do not change the behavior of each VFS function
 * unless otherwise noted.
 * @{
 */

/** No particular hints are given. */
#define RETRO_VFS_FILE_ACCESS_HINT_NONE              (0)

/**
 * Indicates that the file will be accessed frequently.
 *
 * The frontend should cache it or map it into memory.
 */
#define RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS   (1 << 0)

/**
 * Indicates that the file will be read once, from start to finish,
 * and then closed.
 *
 * No mapping or caching is wanted: the caller already keeps the bytes
 * it asked for, so anything the frontend holds on to beyond the call
 * is dead weight.  A frontend that buffers its reads may wish to skip
 * doing so for such a stream, since a whole-file read gains nothing
 * from being split across a buffer and copied twice.
 *
 * Only meaningful together with \c RETRO_VFS_FILE_ACCESS_READ.
 */
#define RETRO_VFS_FILE_ACCESS_HINT_SEQUENTIAL_BULK   (1 << 1)

/** @} */

/** @defgroup RETRO_VFS_SEEK_POSITION File Seek Positions
 * File access flags and hints.
 * @{
 */

/**
 * Indicates a seek relative to the start of the file.
 */
#define RETRO_VFS_SEEK_POSITION_START    0

/**
 * Indicates a seek relative to the current stream position.
 */
#define RETRO_VFS_SEEK_POSITION_CURRENT  1

/**
 * Indicates a seek relative to the end of the file.
 * @note The offset passed to \c retro_vfs_seek_t should be negative.
 */
#define RETRO_VFS_SEEK_POSITION_END      2

/** @} */

/** @defgroup RETRO_VFS_STAT File Status Flags
 * File stat flags.
 * @see retro_vfs_stat_t
 * @since VFS API v3
 * @{
 */

/** Indicates that the given path refers to a valid file. */
#define RETRO_VFS_STAT_IS_VALID               (1 << 0)

/** Indicates that the given path refers to a directory. */
#define RETRO_VFS_STAT_IS_DIRECTORY           (1 << 1)

/**
 * Indicates that the given path refers to a character special file,
 * such as \c /dev/null.
 */
#define RETRO_VFS_STAT_IS_CHARACTER_SPECIAL   (1 << 2)

/**
 * Indicates that the current user cannot write to the given path.
 * POSIX: the owner write bit is clear.
 * Windows/UWP: \c FILE_ATTRIBUTE_READONLY is set.
 * Frontends that cannot determine this never set the flag.
 * @since VFS API v5
 */
#define RETRO_VFS_STAT_IS_READONLY            (1 << 3)

/** @} */

/**
 * @defgroup RETRO_VFS_COPY Copy Flags
 * @since VFS API v5
 * @{
 */

/** Replace \c dst if it already exists. Without it an existing \c dst is an error. */
#define RETRO_VFS_COPY_OVERWRITE              (1 << 0)

/** @} */

/**
 * @defgroup RETRO_VFS_COPY_STATUS Copy Status
 * Values returned by \c retro_vfs_copy_step_t.
 * @since VFS API v5
 * @{
 */
/** The copy is still in progress. */
#define RETRO_VFS_COPY_RUNNING                (0)
/** The copy completed; \c dst is complete and closed. */
#define RETRO_VFS_COPY_DONE                   (1)
/** The copy failed or was cancelled; no partial \c dst remains. */
#define RETRO_VFS_COPY_FAILED                 (-1)
/** @} */

/**
 * Opaque handle to an in-progress file copy.
 * @see retro_vfs_copy_begin_t
 * @since VFS API v5
 */
struct retro_vfs_copy_handle;

/**
 * Returns the path that was used to open this file.
 *
 * @param stream The opened file handle to get the path of.
 * Behavior is undefined if \c NULL or closed.
 * @return The path that was used to open \c stream.
 * The string is owned by \c stream and must not be modified.
 * @since VFS API v1
 * @see filestream_get_path
 */
typedef const char *(RETRO_CALLCONV *retro_vfs_get_path_t)(struct retro_vfs_file_handle *stream);

/**
 * Open a file for reading or writing.
 *
 * @param path The path to open.
 * @param mode A bitwise combination of \c RETRO_VFS_FILE_ACCESS flags.
 * At a minimum, one of \c RETRO_VFS_FILE_ACCESS_READ or \c RETRO_VFS_FILE_ACCESS_WRITE must be specified.
 * If \c RETRO_VFS_FILE_ACCESS_WRITE is specified and \c RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING is not specified,
 * and no file or directory exists at \c path, this function will attempt to create an empty file at \c path.
 * If either \c RETRO_VFS_FILE_ACCESS_WRITE is not specified or \c RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING is specified,
 * and no file or directory exists at \c path, this function will return \c NULL without attempting to create a file at \c path.
 * @param hints A bitwise combination of \c RETRO_VFS_FILE_ACCESS_HINT flags.
 * @return A handle to the opened file,
 * or \c NULL upon failure.
 * Note that this will return \c NULL if \c path names a directory.
 * The returned file handle must be closed with \c retro_vfs_close_t.
 * @since VFS API v1
 * @see File Paths
 * @see RETRO_VFS_FILE_ACCESS
 * @see RETRO_VFS_FILE_ACCESS_HINT
 * @see retro_vfs_close_t
 * @see filestream_open
 */
typedef struct retro_vfs_file_handle *(RETRO_CALLCONV *retro_vfs_open_t)(const char *path, unsigned mode, unsigned hints);

/**
 * Close the file and release its resources.
 * All files returned by \c retro_vfs_open_t must be closed with this function.
 *
 * @param stream The file handle to close.
 * Behavior is undefined if already closed.
 * Upon completion of this function, \c stream is no longer valid
 * (even if it returns failure).
 * @return 0 on success, -1 on failure or if \c stream is \c NULL.
 * @see retro_vfs_open_t
 * @see filestream_close
 * @since VFS API v1
 */
typedef int (RETRO_CALLCONV *retro_vfs_close_t)(struct retro_vfs_file_handle *stream);

/**
 * Return the size of the file in bytes.
 *
 * @param stream The file to query the size of.
 * @return Size of the file in bytes, or -1 if there was an error.
 * @see filestream_get_size
 * @since VFS API v1
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_size_t)(struct retro_vfs_file_handle *stream);

/**
 * Set the file's length.
 *
 * @param stream The file whose length will be adjusted.
 * @param length The new length of the file, in bytes.
 * If shorter than the original length, the extra bytes will be discarded.
 * If longer, the file's padding is unspecified (and likely platform-dependent).
 * @return 0 on success,
 * -1 on failure.
 * @see filestream_truncate
 * @since VFS API v2
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_truncate_t)(struct retro_vfs_file_handle *stream, int64_t length);

/**
 * Gets the given file's current read/write position.
 * This position is advanced with each call to \c retro_vfs_read_t or \c retro_vfs_write_t.
 *
 * @param stream The file to query the position of.
 * @return The current stream position in bytes
 * or -1 if there was an error.
 * @see filestream_tell
 * @since VFS API v1
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_tell_t)(struct retro_vfs_file_handle *stream);

/**
 * Sets the given file handle's current read/write position.
 *
 * @param stream The file to set the position of.
 * @param offset The new position, in bytes.
 * @param seek_position The position to seek from.
 * @return 0 on success, -1 on failure.
 * @since VFS API v1
 * @see File Seek Positions
 * @see filestream_seek
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_seek_t)(struct retro_vfs_file_handle *stream, int64_t offset, int seek_position);

/**
 * Read data from a file, if it was opened for reading.
 *
 * @param stream The file to read from.
 * @param s The buffer to read into.
 * @param len The number of bytes to read.
 * The buffer pointed to by \c s must be this large.
 * @return The number of bytes read,
 * or -1 if there was an error.
 * @since VFS API v1
 * @see filestream_read
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_read_t)(struct retro_vfs_file_handle *stream, void *s, uint64_t len);

/**
 * Write data to a file, if it was opened for writing.
 *
 * @param stream The file handle to write to.
 * @param s The buffer to write from.
 * @param len The number of bytes to write.
 * The buffer pointed to by \c s must be this large.
 * @return The number of bytes written,
 * or -1 if there was an error.
 * @since VFS API v1
 * @see filestream_write
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_write_t)(struct retro_vfs_file_handle *stream, const void *s, uint64_t len);

/**
 * Flush pending writes to the file, if applicable.
 *
 * This does not mean that the changes will be immediately persisted to disk;
 * that may be scheduled for later, depending on the platform.
 *
 * @param stream The file handle to flush.
 * @return 0 on success, -1 on failure.
 * @since VFS API v1
 * @see filestream_flush
 */
typedef int (RETRO_CALLCONV *retro_vfs_flush_t)(struct retro_vfs_file_handle *stream);

/**
 * Deletes the file at the given path.
 *
 * @param path The path to the file that will be deleted.
 * @return 0 on success, -1 on failure.
 * @see filestream_delete
 * @since VFS API v1
 */
typedef int (RETRO_CALLCONV *retro_vfs_remove_t)(const char *path);

/**
 * Rename the specified file.
 *
 * @param old_path Path to an existing file.
 * @param new_path The destination path.
 * Must not name an existing file.
 * @return 0 on success, -1 on failure
 * @see filestream_rename
 * @since VFS API v1
 */
typedef int (RETRO_CALLCONV *retro_vfs_rename_t)(const char *old_path, const char *new_path);

/**
 * Gets information about the given file.
 *
 * @param path The path to the file to query.
 * @param[out] size The reported size of the file in bytes.
 * May be \c NULL, in which case this value is ignored.
 * @return A bitmask of \c RETRO_VFS_STAT flags,
 * or 0 if \c path doesn't refer to a valid file.
 * @see path_stat
 * @see path_get_size
 * @see RETRO_VFS_STAT
 * @since VFS API v3
 */
typedef int (RETRO_CALLCONV *retro_vfs_stat_t)(const char *path, int32_t *size);

/**
 * Gets information about the given file (64-bit size).
 *
 * @param path The path to the file to query.
 * @param[out] size The reported size of the file in bytes.
 * May be \c NULL, in which case this value is ignored.
 * @return A bitmask of \c RETRO_VFS_STAT flags,
 * or 0 if \c path doesn't refer to a valid file.
 * @see RETRO_VFS_STAT
 * @since VFS API v4
 */
typedef int (RETRO_CALLCONV *retro_vfs_stat_64_t)(const char *path, int64_t *size);

/**
 * Sets or clears the read-only state of a file or directory.
 *
 * POSIX: sets or clears the write bits of the mode, leaving the rest intact.
 * Windows/UWP: sets or clears \c FILE_ATTRIBUTE_READONLY.
 *
 * @param path The path to the file or directory.
 * @param readonly Non-zero to make the path read-only,
 * zero to make it writable.
 * @return 0 on success,
 * or -1 if \c path does not exist or the platform or file system
 * cannot store a read-only state.
 * @see path_set_readonly
 * @see RETRO_VFS_STAT_IS_READONLY
 * @since VFS API v5
 */
typedef int (RETRO_CALLCONV *retro_vfs_set_readonly_t)(const char *path, int readonly);

/**
 * Gets the last modification time of a file or directory.
 *
 * @param path The path to the file or directory.
 * @param[out] mtime Set to the modification time
 * in seconds since 1970-01-01T00:00:00Z. May be negative.
 * @return 0 on success,
 * or -1 if \c path does not exist or the platform
 * cannot report a modification time.
 * @see path_get_mtime
 * @since VFS API v5
 */
typedef int (RETRO_CALLCONV *retro_vfs_get_mtime_t)(const char *path, int64_t *mtime);

/**
 * Sets the last modification time of a file or directory.
 *
 * The frontend rounds to the file system's resolution,
 * so a following \c retro_vfs_get_mtime_t may report a different value.
 *
 * @param path The path to the file or directory.
 * @param mtime The modification time in seconds since 1970-01-01T00:00:00Z.
 * @return 0 on success,
 * or -1 if \c path does not exist or the platform or file system
 * does not allow the modification time to be set.
 * @see path_set_mtime
 * @since VFS API v5
 */
typedef int (RETRO_CALLCONV *retro_vfs_set_mtime_t)(const char *path, int64_t mtime);

/**
 * Starts copying a single regular file and returns without moving any of it.
 *
 * A copy is a resumable operation that the caller advances with
 * \c retro_vfs_copy_step_t, each step bounded by a byte budget the caller
 * chooses. The frontend keeps no thread and holds no lock for it; a caller
 * that wants the transfer off its own thread drives the steps from wherever
 * it likes. No call in this group ever waits for more than the requested
 * step.
 *
 * \c dst is the full path of the new file, not a directory; missing parent
 * directories are created. Metadata (modification time, read-only state)
 * of \c dst after the copy is platform-defined. Either path may belong to
 * any file system the frontend supports.
 *
 * Checks that can be made up front (missing or non-regular \c src,
 * \c dst is a directory, \c dst exists without \c RETRO_VFS_COPY_OVERWRITE,
 * \c src equals \c dst) fail here by returning \c NULL.
 *
 * @param src The path to the file to copy. Must be a regular file.
 * @param dst The full path of the destination file. Must differ from \c src.
 * @param flags Bitwise combination of \c RETRO_VFS_COPY flags, or 0.
 * @return A handle to poll and close, or \c NULL if the copy could not start.
 * @see retro_vfs_copy_step_t
 * @see retro_vfs_copy_close_t
 * @see filestream_copy_begin
 * @see RETRO_VFS_COPY
 * @since VFS API v5
 */
typedef struct retro_vfs_copy_handle *(RETRO_CALLCONV *retro_vfs_copy_begin_t)(const char *src, const char *dst, unsigned flags);

/**
 * Advances a copy started with \c retro_vfs_copy_begin_t by at most
 * \c max_bytes and reports its state.
 *
 * The budget is the caller's latency/throughput dial: a few MiB from a
 * frame loop keeps each call short; a very large budget (or repeated calls
 * until the status leaves \c RETRO_VFS_COPY_RUNNING) runs the transfer at
 * the full speed of the platform's copy primitive with no user-space
 * buffer where the kernel can move the bytes itself.
 *
 * A step never moves more than \c max_bytes, but it may move less, and it
 * may report \c RETRO_VFS_COPY_DONE early if the platform completed the
 * copy without moving bytes (e.g. a file-system clone).
 *
 * @param handle The copy.
 * @param max_bytes Upper bound on bytes moved by this call; 0 selects a
 * frontend default sized for a frame loop (a few MiB).
 * @param[out] bytes_done Bytes written to \c dst so far. May be \c NULL.
 * @param[out] bytes_total Size of \c src in bytes. May be \c NULL.
 * @return One of the \c RETRO_VFS_COPY_STATUS values.
 * @since VFS API v5
 */
typedef int (RETRO_CALLCONV *retro_vfs_copy_step_t)(struct retro_vfs_copy_handle *handle, int64_t max_bytes, int64_t *bytes_done, int64_t *bytes_total);

/**
 * Releases a copy handle.
 *
 * If the copy is still running it is cancelled and the partial \c dst
 * removed; nothing is waited for. Must be called exactly once for every
 * non-NULL handle from \c retro_vfs_copy_begin_t, whatever
 * \c retro_vfs_copy_step_t reported.
 *
 * @param handle The copy.
 * @return 0 if the copy had completed successfully, or -1 if it failed,
 * was cancelled, or was still running when closed.
 * @since VFS API v5
 */
typedef int (RETRO_CALLCONV *retro_vfs_copy_close_t)(struct retro_vfs_copy_handle *handle);

/**
 * Creates a directory at the given path.
 *
 * @param dir The desired location of the new directory.
 * @return 0 if the directory was created,
 * -2 if the directory already exists,
 * or -1 if some other error occurred.
 * @see path_mkdir
 * @since VFS API v3
 */
typedef int (RETRO_CALLCONV *retro_vfs_mkdir_t)(const char *dir);

/**
 * Opens a handle to a directory so its contents can be inspected.
 *
 * @param dir The path to the directory to open.
 * Must be an existing directory.
 * @param include_hidden Whether to include hidden files in the directory listing.
 * The exact semantics of this flag will depend on the platform.
 * @return A handle to the opened directory,
 * or \c NULL if there was an error.
 * @see retro_opendir
 * @since VFS API v3
 */
typedef struct retro_vfs_dir_handle *(RETRO_CALLCONV *retro_vfs_opendir_t)(const char *dir, bool include_hidden);

/**
 * Gets the next dirent ("directory entry")
 * within the given directory.
 *
 * @param[in,out] dirstream The directory to read from.
 * Updated to point to the next file, directory, or other path.
 * @return \c true when the next dirent was retrieved,
 * \c false if there are no more dirents to read.
 * @note This API iterates over all files and directories within \c dirstream.
 * Remember to check what the type of the current dirent is.
 * @note This function does not recurse,
 * i.e. it does not return the contents of subdirectories.
 * @note This may include "." and ".." on Unix-like platforms.
 * @see retro_readdir
 * @see retro_vfs_dirent_is_dir_t
 * @since VFS API v3
 */
typedef bool (RETRO_CALLCONV *retro_vfs_readdir_t)(struct retro_vfs_dir_handle *dirstream);

/**
 * Gets the filename of the current dirent.
 *
 * The returned string pointer is valid
 * until the next call to \c retro_vfs_readdir_t or \c retro_vfs_closedir_t.
 *
 * @param dirstream The directory to read from.
 * @return The current dirent's name,
 * or \c NULL if there was an error.
 * @note This function only returns the file's \em name,
 * not a complete path to it.
 * @see retro_dirent_get_name
 * @since VFS API v3
 */
typedef const char *(RETRO_CALLCONV *retro_vfs_dirent_get_name_t)(struct retro_vfs_dir_handle *dirstream);

/**
 * Checks whether the current dirent names a directory.
 *
 * @param dirstream The directory to read from.
 * @return \c true if \c dirstream's current dirent points to a directory,
 * \c false if not or if there was an error.
 * @see retro_dirent_is_dir
 * @since VFS API v3
 */
typedef bool (RETRO_CALLCONV *retro_vfs_dirent_is_dir_t)(struct retro_vfs_dir_handle *dirstream);

/**
 * Gets information about the directory entry most recently returned by
 * \c retro_vfs_readdir_t, without opening it or building its path.
 *
 * Only valid after a \c retro_vfs_readdir_t call that returned \c true,
 * and before the next \c retro_vfs_readdir_t or \c retro_vfs_closedir_t
 * call on the same handle.
 *
 * @param dirstream The directory being enumerated.
 * @param[out] size The entry's size in bytes (0 for directories).
 * May be \c NULL, in which case this value is ignored.
 * @param[out] mtime The entry's modification time
 * in seconds since 1970-01-01T00:00:00Z.
 * May be \c NULL, in which case this value is ignored.
 * @return A bitmask of \c RETRO_VFS_STAT flags for the entry
 * (\c RETRO_VFS_STAT_IS_VALID is always set on success),
 * or 0 if the frontend cannot provide entry information.
 * @see retro_dirent_stat
 * @see RETRO_VFS_STAT
 * @since VFS API v5
 */
typedef int (RETRO_CALLCONV *retro_vfs_dirent_stat_t)(struct retro_vfs_dir_handle *dirstream, int64_t *size, int64_t *mtime);

/**
 * Closes the given directory and release its resources.
 *
 * Must be called on any \c retro_vfs_dir_handle returned by \c retro_vfs_open_t.
 *
 * @param dirstream The directory to close.
 * When this function returns (even failure),
 * \c dirstream will no longer be valid and must not be used.
 * @return 0 on success, -1 on failure.
 * @see retro_closedir
 * @since VFS API v3
 */
typedef int (RETRO_CALLCONV *retro_vfs_closedir_t)(struct retro_vfs_dir_handle *dirstream);

/**
 * Reads from a file at a given offset, without moving the position that
 * \c retro_vfs_read_t, \c retro_vfs_seek_t and \c retro_vfs_tell_t share.
 * Any number of threads may call it on one handle at once, with no lock
 * of the core's: the frontend reads at the offset itself. Introduced in
 * VFS API v6.
 *
 * It reads the file as it is on disk: bytes written with
 * \c retro_vfs_write_t and not flushed yet may not be seen.
 *
 * @param stream The file to read from.
 * @param s Where the bytes go.
 * @param len How many to read.
 * @param offset Where in the file, from its start; not negative.
 * @return The number of bytes read, 0 at or past the end of the file, or
 * -1 on an error or when the frontend has no positional I/O for this
 * file (a cdrom:// or network path, a platform without it): the core
 * then seeks and reads, under a lock of its own if it shares the handle.
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_read_at_t)(struct retro_vfs_file_handle *stream, void *s, uint64_t len, int64_t offset);

/** \c offset of \c retro_vfs_write_at_t for an append. */
#define RETRO_VFS_WRITE_AT_APPEND (-1)

/**
 * Writes to a file at a given offset, without moving the handle's
 * position; callable from several threads at once as
 * \c retro_vfs_read_at_t is. Introduced in VFS API v6.
 *
 * With \c RETRO_VFS_WRITE_AT_APPEND the bytes are appended: each append
 * goes in whole, after the one before it, whichever thread it came from
 * - a log or a cache several threads add records to needs no lock. The
 * appends start at the end of the file as it was opened, so a handle
 * that is appended to is written with this call only.
 *
 * @param stream The file to write to.
 * @param s The bytes to write.
 * @param len How many.
 * @param offset Where in the file, or \c RETRO_VFS_WRITE_AT_APPEND.
 * @return The number of bytes written, or -1 on an error or when the
 * frontend has no positional I/O for this file.
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_write_at_t)(struct retro_vfs_file_handle *stream, const void *s, uint64_t len, int64_t offset);

/**
 * Lends the next bytes of a file instead of copying them: points \c *ptr
 * at up to \c len of them at the handle's position, in the frontend's
 * mapping of the file or its read-ahead, and moves the position past
 * them. Introduced in VFS API v7.
 *
 * The bytes stay valid until the next call on \c stream. They are the
 * frontend's: the core reads them and never writes or frees them.
 *
 * @param stream The file to read from.
 * @param len The most bytes wanted.
 * @param ptr Set to the lent bytes.
 * @return How many were lent, 0 at the end of the file, or -1 where
 * nothing can be lent (no mapping of this file): the core then reads
 * with \c retro_vfs_read_t, which this never stands in for.
 */
typedef int64_t (RETRO_CALLCONV *retro_vfs_view_t)(struct retro_vfs_file_handle *stream, uint64_t len, const uint8_t **ptr);

/**
 * Maps the whole of a file read-only, on demand, and returns it.
 * Introduced in VFS API v7.
 *
 * The handle owns the mapping and drops it when it is closed; a second
 * call returns the same one. Reads, seeks and the position are not
 * touched by it.
 *
 * Reading the mapping is reading the file: where something else can
 * shorten the file while it is mapped, a read past its new end faults
 * (SIGBUS on POSIX), and a removable or network drive can fail a read
 * the same way. A core maps only files nothing else changes - its own
 * content, opened read-only - and reads them with \c retro_vfs_read_t
 * where \c retro_vfs_volume_t says the drive is not a fixed one.
 *
 * @param stream A file opened for reading.
 * @param len Set to the mapping's size, 0 when there is none.
 * @return The mapping, or NULL where the file can't be mapped (an empty
 * file, one too big for the address space, a write mode, a cdrom:// or
 * network path, a platform without mappings): the core then reads.
 */
typedef const uint8_t *(RETRO_CALLCONV *retro_vfs_map_t)(struct retro_vfs_file_handle *stream, int64_t *len);

/**
 * Which file an open handle is, read from the handle rather than by
 * path, so it describes the file being read even once the path names
 * another. Introduced in VFS API v7.
 *
 * A core compares two of them (\c dev and \c id) to tell whether two
 * handles or paths are one file, and \c size, \c mtime and \c ctime to
 * tell whether it changed since.
 */
struct retro_vfs_file_identity
{
   uint64_t dev;          /**< The volume. */
   uint64_t size;
   int64_t  mtime;        /**< Last write, seconds since 1970. */
   int64_t  ctime;        /**< Last status change (Windows: ChangeTime),
                           *   0 where the platform has none. */
   uint32_t mtime_nsec;
   uint32_t ctime_nsec;
   uint8_t  id[16];       /**< The file on the volume: Windows' 128-bit
                           *   id, else the inode, big-endian, in the
                           *   last 8 bytes. */
   uint32_t uid;          /**< Owner and group, where \c flags has
                           *   \c RETRO_VFS_IDENTITY_HAS_OWNER (POSIX). */
   uint32_t gid;
   uint16_t perm;         /**< POSIX permission bits (07777), with owner. */
   uint8_t  type;         /**< \c RETRO_VFS_IDENTITY_REGULAR, ... */
   uint8_t  flags;        /**< \c RETRO_VFS_IDENTITY_HAS_OWNER */
};

#define RETRO_VFS_IDENTITY_REGULAR   1
#define RETRO_VFS_IDENTITY_DIRECTORY 2
#define RETRO_VFS_IDENTITY_OTHER     3 /**< A FIFO, device, socket... */

#define RETRO_VFS_IDENTITY_HAS_OWNER (1 << 0)

/**
 * The identity of an open file. Introduced in VFS API v7.
 *
 * @param stream The file.
 * @param id Filled with its identity.
 * @return \c true with \c id filled; \c false where the handle can't
 * tell (a cdrom:// or network path, one opened without a descriptor).
 */
typedef bool (RETRO_CALLCONV *retro_vfs_identity_t)(struct retro_vfs_file_handle *stream, struct retro_vfs_file_identity *id);

/**
 * The identity of what a path names now, following links, without
 * opening it. Introduced in VFS API v7.
 *
 * @param path The file or folder.
 * @param id Filled with its identity; zeroed unless 1 is returned.
 * @return 1 with \c id filled; 0 where nothing is there; -1 where it
 * can't be told (no permission to look, a part of the path is a file on
 * POSIX, or the frontend can't).
 */
typedef int (RETRO_CALLCONV *retro_vfs_stat_identity_t)(const char *path, struct retro_vfs_file_identity *id);

/**
 * What a file's volume is: how it is mounted and what kind of drive.
 * Introduced in VFS API v7.
 */
struct retro_vfs_volume
{
   uint64_t mount; /**< The mount's id, with \c RETRO_VFS_VOLUME_MOUNT
                    *   (Linux). */
   uint8_t  kind;  /**< \c RETRO_VFS_VOLUME_FIXED, ..., 0 when not known. */
   uint8_t  flags; /**< \c RETRO_VFS_VOLUME_READ_ONLY, ... */
};

/** Mounted read-only. */
#define RETRO_VFS_VOLUME_READ_ONLY  (1 << 0)
/** A filesystem whose kernel alone sets change times, and that is not
 *  stacked on another: no user can forge a file's ctime. */
#define RETRO_VFS_VOLUME_CTIME_KEPT (1 << 1)
/** \c mount holds the mount's id. */
#define RETRO_VFS_VOLUME_MOUNT      (1 << 2)

/* kind: the drive type (Windows); elsewhere 0, not known */
#define RETRO_VFS_VOLUME_FIXED     1
#define RETRO_VFS_VOLUME_REMOVABLE 2 /**< Removable or optical. */
#define RETRO_VFS_VOLUME_REMOTE    3
#define RETRO_VFS_VOLUME_RAM       4

/* What to ask for: each part costs a query of its own on some platforms */
#define RETRO_VFS_VOLUME_WANT_FLAGS (1 << 0) /**< READ_ONLY, CTIME_KEPT */
#define RETRO_VFS_VOLUME_WANT_MOUNT (1 << 1)
#define RETRO_VFS_VOLUME_WANT_KIND  (1 << 2)

/**
 * The volume of an open file. Introduced in VFS API v7.
 *
 * @param stream The file.
 * @param want The \c RETRO_VFS_VOLUME_WANT_ parts to ask for.
 * @param vol Filled; a flag not set is a no. Zeroed on \c false.
 * @return \c true when every part in \c want was told (a kind never
 * told is 0 and does not make it \c false); \c false where any part
 * can't be.
 */
typedef bool (RETRO_CALLCONV *retro_vfs_volume_t)(struct retro_vfs_file_handle *stream, unsigned want, struct retro_vfs_volume *vol);

/**
 * The volume of what a path names, following links. Introduced in VFS
 * API v7.
 *
 * @return 1 told, 0 nothing there, -1 can't be told, as
 * \c retro_vfs_stat_identity_t.
 */
typedef int (RETRO_CALLCONV *retro_vfs_stat_volume_t)(const char *path, unsigned want, struct retro_vfs_volume *vol);

/** The longest fs-verity digest \c retro_vfs_verity_measure_t gives. */
#define RETRO_VFS_VERITY_MAX 64

/**
 * The digest fs-verity keeps for a sealed file (Linux 5.4 on, Android 11
 * on): the kernel checks every read of the file against it, so a file
 * whose digest is known is that file. Introduced in VFS API v7.
 *
 * @param stream The file.
 * @param digest Where the digest goes.
 * @param cap Its room, in bytes.
 * @return The digest's length; 0 where the file isn't sealed, \c cap is
 * too small, or it can't be told.
 */
typedef size_t (RETRO_CALLCONV *retro_vfs_verity_measure_t)(struct retro_vfs_file_handle *stream, uint8_t *digest, size_t cap);

/**
 * Seals a file with fs-verity (SHA-256, 4 KiB blocks): from then on it
 * can't be written again, only removed, and the kernel checks every read
 * of it. Introduced in VFS API v7.
 *
 * @param stream The file, opened for reading; nothing may have it open
 * for writing.
 * @return 1 sealed, now or before; 0 where it can't be here (a
 * filesystem, mount or kernel without fs-verity, a file not the core's,
 * one open for writing somewhere, any platform but Linux and Android);
 * -1 on another error.
 */
typedef int (RETRO_CALLCONV *retro_vfs_verity_enable_t)(struct retro_vfs_file_handle *stream);

/**
 * File system interface exposed by the frontend.
 *
 * @see dirent_vfs_init
 * @see filestream_vfs_init
 * @see path_vfs_init
 * @see RETRO_ENVIRONMENT_GET_VFS_INTERFACE
 */
struct retro_vfs_interface
{
   /* VFS API v1 */
   /** @copydoc retro_vfs_get_path_t */
	retro_vfs_get_path_t get_path;

   /** @copydoc retro_vfs_open_t */
	retro_vfs_open_t open;

   /** @copydoc retro_vfs_close_t */
	retro_vfs_close_t close;

   /** @copydoc retro_vfs_size_t */
	retro_vfs_size_t size;

   /** @copydoc retro_vfs_tell_t */
	retro_vfs_tell_t tell;

   /** @copydoc retro_vfs_seek_t */
	retro_vfs_seek_t seek;

   /** @copydoc retro_vfs_read_t */
	retro_vfs_read_t read;

   /** @copydoc retro_vfs_write_t */
	retro_vfs_write_t write;

   /** @copydoc retro_vfs_flush_t */
	retro_vfs_flush_t flush;

   /** @copydoc retro_vfs_remove_t */
	retro_vfs_remove_t remove;

   /** @copydoc retro_vfs_rename_t */
	retro_vfs_rename_t rename;
   /* VFS API v2 */

   /** @copydoc retro_vfs_truncate_t */
   retro_vfs_truncate_t truncate;
   /* VFS API v3 */

   /** @copydoc retro_vfs_stat_t */
   retro_vfs_stat_t stat;

   /** @copydoc retro_vfs_mkdir_t */
   retro_vfs_mkdir_t mkdir;

   /** @copydoc retro_vfs_opendir_t */
   retro_vfs_opendir_t opendir;

   /** @copydoc retro_vfs_readdir_t */
   retro_vfs_readdir_t readdir;

   /** @copydoc retro_vfs_dirent_get_name_t */
   retro_vfs_dirent_get_name_t dirent_get_name;

   /** @copydoc retro_vfs_dirent_is_dir_t */
   retro_vfs_dirent_is_dir_t dirent_is_dir;

   /** @copydoc retro_vfs_closedir_t */
   retro_vfs_closedir_t closedir;

   /* VFS API v4 */
   /** @copydoc retro_vfs_stat_64_t */
   retro_vfs_stat_64_t stat_64;

   /* VFS API v5 */
   /** @copydoc retro_vfs_set_readonly_t */
   retro_vfs_set_readonly_t set_readonly;

   /** @copydoc retro_vfs_get_mtime_t */
   retro_vfs_get_mtime_t get_mtime;

   /** @copydoc retro_vfs_set_mtime_t */
   retro_vfs_set_mtime_t set_mtime;

   /** @copydoc retro_vfs_copy_begin_t */
   retro_vfs_copy_begin_t copy_begin;

   /** @copydoc retro_vfs_copy_step_t */
   retro_vfs_copy_step_t copy_step;

   /** @copydoc retro_vfs_copy_close_t */
   retro_vfs_copy_close_t copy_close;

   /** @copydoc retro_vfs_dirent_stat_t */
   retro_vfs_dirent_stat_t dirent_stat;

   /* VFS API v6 */
   /** @copydoc retro_vfs_read_at_t */
   retro_vfs_read_at_t read_at;

   /** @copydoc retro_vfs_write_at_t */
   retro_vfs_write_at_t write_at;

   /* VFS API v7 */
   /** @copydoc retro_vfs_view_t */
   retro_vfs_view_t view;

   /** @copydoc retro_vfs_map_t */
   retro_vfs_map_t map;

   /** @copydoc retro_vfs_identity_t */
   retro_vfs_identity_t identity;

   /** @copydoc retro_vfs_stat_identity_t */
   retro_vfs_stat_identity_t stat_identity;

   /** @copydoc retro_vfs_volume_t */
   retro_vfs_volume_t volume;

   /** @copydoc retro_vfs_stat_volume_t */
   retro_vfs_stat_volume_t stat_volume;

   /** @copydoc retro_vfs_verity_measure_t */
   retro_vfs_verity_measure_t verity_measure;

   /** @copydoc retro_vfs_verity_enable_t */
   retro_vfs_verity_enable_t verity_enable;
};

/**
 * Represents a request by the core for the frontend's file system interface,
 * as well as the interface itself returned by the frontend.
 *
 * You do not need to use these functions directly;
 * you may pass this struct to \c dirent_vfs_init,
 * \c filestream_vfs_init, or \c path_vfs_init
 * so that you can use the wrappers provided by these modules.
 *
 * @see dirent_vfs_init
 * @see filestream_vfs_init
 * @see path_vfs_init
 * @see RETRO_ENVIRONMENT_GET_VFS_INTERFACE
 */
struct retro_vfs_interface_info
{
   /**
    * The minimum version of the VFS API that the core requires.
    * libretro-common's wrapper API initializers will check this value as well.
    *
    * Set to the core's desired VFS version when requesting an interface,
    * and set by the frontend to indicate its actual API version.
    *
    * If the core asks for a newer VFS API version than the frontend supports,
    * the frontend must return \c false within the \c RETRO_ENVIRONMENT_GET_VFS_INTERFACE call.
    * @since VFS API v1
    */
   uint32_t required_interface_version;

   /**
    * Set by the frontend.
    * The frontend will set this to the VFS interface it provides.
    *
    * The interface is owned by the frontend
    * and must not be modified or freed by the core.
    * @since VFS API v1 */
   struct retro_vfs_interface *iface;
};

/**
 * Represents a single frontend-authorized filesystem location.
 *
 * The \c path field must be directly usable through the frontend VFS
 * interface, for example saf://... on Android.
 *
 * The frontend owns all returned pointers. Cores must copy strings if they
 * need to retain them after the environment callback returns.
 */
struct retro_vfs_authorized_location
{
   const char *path;
   const char *label;
   unsigned flags;
};

/**
 * Represents the list of frontend-authorized filesystem locations.
 *
 * This is returned by RETRO_ENVIRONMENT_GET_VFS_AUTHORIZED_LOCATIONS.
 */
struct retro_vfs_authorized_locations
{
   const struct retro_vfs_authorized_location *locations;
   size_t count;
};

/** @} */

/** @defgroup GET_HW_RENDER_INTERFACE Hardware Rendering Interface
 * @{
 */

/**
 * Describes the hardware rendering API supported by
 * a particular subtype of \c retro_hw_render_interface.
 *
 * Not every rendering API supported by libretro has its own interface,
 * or even needs one.
 *
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 * @see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE
 */
enum retro_hw_render_interface_type
{
   /**
    * Indicates a \c retro_hw_render_interface for Vulkan.
    * @see retro_hw_render_interface_vulkan
    */
   RETRO_HW_RENDER_INTERFACE_VULKAN     = 0,

   /**
    * Indicates a \c retro_hw_render_interface for Direct3D 9.
    * @see retro_hw_render_interface_d3d9
    */
   RETRO_HW_RENDER_INTERFACE_D3D9       = 1,

   /** Indicates a \c retro_hw_render_interface for Direct3D 10. */
   RETRO_HW_RENDER_INTERFACE_D3D10      = 2,

   /**
    * Indicates a \c retro_hw_render_interface for Direct3D 11.
    * @see retro_hw_render_interface_d3d11
    */
   RETRO_HW_RENDER_INTERFACE_D3D11      = 3,

   /**
    * Indicates a \c retro_hw_render_interface for Direct3D 12.
    * @see retro_hw_render_interface_d3d12
    */
   RETRO_HW_RENDER_INTERFACE_D3D12      = 4,

   /**
    * Indicates a \c retro_hw_render_interface for
    * the PlayStation's 2 PSKit API.
    * @see retro_hw_render_interface_gskit_ps2
    */
   RETRO_HW_RENDER_INTERFACE_GSKIT_PS2  = 5,

   /**
    * PlayStation 3 RSX (PSL1GHT).
    * @see retro_hw_render_interface_rsx in libretro_rsx.h
    */
   RETRO_HW_RENDER_INTERFACE_RSX        = 6,

   /**
    * Indicates a \c retro_hw_render_interface for deko3d (Nintendo Switch).
    * @see retro_hw_render_interface_deko3d in libretro_deko3d.h
    */
   RETRO_HW_RENDER_INTERFACE_DEKO3D     = 7,

   /**
    * Indicates a \c retro_hw_render_interface for Metal (macOS, iOS, tvOS).
    * @see retro_hw_render_interface_metal in libretro_metal.h
    */
   RETRO_HW_RENDER_INTERFACE_METAL      = 8,

   /** @private Defined to ensure <tt>sizeof(retro_hw_render_interface_type) == sizeof(int)</tt>.
    * Do not use. */
   RETRO_HW_RENDER_INTERFACE_DUMMY      = INT_MAX
};

/**
 * Base render interface type.
 * All \c retro_hw_render_interface implementations
 * will start with these two fields set to particular values.
 *
 * @see retro_hw_render_interface_type
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 * @see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE
 */
struct retro_hw_render_interface
{
   /**
    * Denotes the particular rendering API that this interface is for.
    * Each interface requires this field to be set to a particular value.
    * Use it to cast this interface to the appropriate pointer.
    */
   enum retro_hw_render_interface_type interface_type;

   /**
    * The version of this rendering interface.
    * @note This is not related to the version of the API itself.
    */
   unsigned interface_version;
};

/** @} */

/**
 * @defgroup GET_LED_INTERFACE LED Interface
 * @{
 */

/** @copydoc retro_led_interface::set_led_state */
typedef void (RETRO_CALLCONV *retro_set_led_state_t)(int led, int state);

/**
 * Interface that the core can use to set the state of available LEDs.
 * @see RETRO_ENVIRONMENT_GET_LED_INTERFACE
 */
struct retro_led_interface
{
   /**
    * Sets the state of an LED.
    *
    * @param led The LED to set the state of.
    * @param state The state to set the LED to.
    * \c true to enable, \c false to disable.
    */
   retro_set_led_state_t set_led_state;
};

/** @} */

/** @defgroup GET_AUDIO_VIDEO_ENABLE Skipped A/V Steps
 * @{
 */

/**
 * Flags that define A/V steps that the core may skip for this frame.
 *
 * @see RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE
 */
enum retro_av_enable_flags
{
   /**
    * If set, the core should render video output with \c retro_video_refresh_t as normal.
    *
    * Otherwise, the frontend will discard any video data received this frame,
    * including frames presented via hardware acceleration.
    * \c retro_video_refresh_t will do nothing.
    *
    * @note After running the frame, the video output of the next frame
    * should be no different than if video was enabled,
    * and saving and loading state should have no issues.
    * This implies that the emulated console's graphics pipeline state
    * should not be affected by this flag.
    *
    * @note If emulating a platform that supports display capture
    * (i.e. reading its own VRAM),
    * the core may not be able to completely skip rendering,
    * as the VRAM is part of the graphics pipeline's state.
    */
   RETRO_AV_ENABLE_VIDEO = (1 << 0),

   /**
    * If set, the core should render audio output
    * with \c retro_audio_sample_t or \c retro_audio_sample_batch_t as normal.
    *
    * Otherwise, the frontend will discard any audio data received this frame.
    * The core should skip audio rendering if possible.
    *
    * @note After running the frame, the audio output of the next frame
    * should be no different than if audio was enabled,
    * and saving and loading state should have no issues.
    * This implies that the emulated console's audio pipeline state
    * should not be affected by this flag.
    */
   RETRO_AV_ENABLE_AUDIO = (1 << 1),

   /**
    * If set, indicates that any savestates taken this frame
    * are guaranteed to be created by the same binary that will load them,
    * and will not be written to or read from the disk.
    *
    * The core may use these guarantees to:
    *
    * @li Assume that loading state will succeed.
    * @li Update its memory buffers in-place if possible.
    * @li Skip clearing memory.
    * @li Skip resetting the system.
    * @li Skip validation steps.
    *
    * @deprecated Use \c RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT instead,
    * except for compatibility purposes.
    */
   RETRO_AV_ENABLE_FAST_SAVESTATES = (1 << 2),

   /**
    * If set, indicates that the frontend will never need audio from the core.
    * Used by a frontend for implementing runahead via a secondary core instance.
    *
    * The core may stop synthesizing audio if it can do so
    * without compromising emulation accuracy.
    *
    * Audio output for the next frame does not matter,
    * and the frontend will never need an accurate audio state in the future.
    *
    * State will never be saved while this flag is set.
    */
   RETRO_AV_ENABLE_HARD_DISABLE_AUDIO = (1 << 3),

   /**
    * @private Defined to ensure <tt>sizeof(retro_av_enable_flags) == sizeof(int)</tt>.
    * Do not use.
    */
   RETRO_AV_ENABLE_DUMMY = INT_MAX
};

/** @} */

/**
 * @defgroup GET_MIDI_INTERFACE MIDI Interface
 * @{
 */

/** @copydoc retro_midi_interface::input_enabled */
typedef bool (RETRO_CALLCONV *retro_midi_input_enabled_t)(void);

/** @copydoc retro_midi_interface::output_enabled */
typedef bool (RETRO_CALLCONV *retro_midi_output_enabled_t)(void);

/** @copydoc retro_midi_interface::read */
typedef bool (RETRO_CALLCONV *retro_midi_read_t)(uint8_t *byte);

/** @copydoc retro_midi_interface::write */
typedef bool (RETRO_CALLCONV *retro_midi_write_t)(uint8_t byte, uint32_t delta_time);

/** @copydoc retro_midi_interface::flush */
typedef bool (RETRO_CALLCONV *retro_midi_flush_t)(void);

/**
 * Interface that the core can use for raw MIDI I/O.
 */
struct retro_midi_interface
{
   /**
    * Retrieves the current state of MIDI input.
    *
    * @return \c true if MIDI input is enabled.
    */
   retro_midi_input_enabled_t input_enabled;

   /**
    * Retrieves the current state of MIDI output.
    * @return \c true if MIDI output is enabled.
    */
   retro_midi_output_enabled_t output_enabled;

   /**
    * Reads a byte from the MIDI input stream.
    *
    * @param[out] byte The byte received from the input stream.
    * @return \c true if a byte was read,
    * \c false if MIDI input is disabled or \c byte is \c NULL.
    */
   retro_midi_read_t read;

   /**
    * Writes a byte to the output stream.
    *
    * @param byte The byte to write to the output stream.
    * @param delta_time Time since the previous write, in microseconds.
    * @return \c true if c\ byte was written, false otherwise.
    */
   retro_midi_write_t write;

   /**
    * Flushes previously-written data.
    *
    * @return \c true if successful.
    */
   retro_midi_flush_t flush;
};

/** @} */

/** @defgroup SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE Render Context Negotiation
 * @{
 */

/**
 * Describes the hardware rendering API used by
 * a particular subtype of \c retro_hw_render_context_negotiation_interface.
 *
 * Not every rendering API supported by libretro has a context negotiation interface,
 * or even needs one.
 *
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 * @see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE
 */
enum retro_hw_render_context_negotiation_interface_type
{
   /**
    * Denotes a context negotiation interface for Vulkan.
    * @see retro_hw_render_context_negotiation_interface_vulkan
    */
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_VULKAN = 0,

   /**
    * Denotes a context negotiation interface for Direct3D 12.
    * Carries the highest hardware render interface version the core can use.
    * @see retro_hw_render_context_negotiation_interface_d3d12
    */
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12 = 1,

   /**
    * Denotes a context negotiation interface for Direct3D 11.
    * Carries the highest hardware render interface version the core can use.
    * @see retro_hw_render_context_negotiation_interface_d3d11
    */
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11 = 2,

   /**
    * @private Defined to ensure <tt>sizeof(retro_hw_render_context_negotiation_interface_type) == sizeof(int)</tt>.
    * Do not use.
    */
   RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_DUMMY = INT_MAX
};

/**
 * Base context negotiation interface type.
 * All \c retro_hw_render_context_negotiation_interface implementations
 * will start with these two fields set to particular values.
 *
 * @see retro_hw_render_interface_type
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER
 * @see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE
 * @see RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE
 */
struct retro_hw_render_context_negotiation_interface
{
   /**
    * Denotes the particular rendering API that this interface is for.
    * Each interface requires this field to be set to a particular value.
    * Use it to cast this interface to the appropriate pointer.
    */
   enum retro_hw_render_context_negotiation_interface_type interface_type;

   /**
    * The version of this negotiation interface.
    * @note This is not related to the version of the API itself.
    */
   unsigned interface_version;
};

/** @} */

/** @defgroup RETRO_SERIALIZATION_QUIRK Serialization Quirks
 * @{
 */

/**
 * Indicates that serialized state is incomplete in some way.
 *
 * Set if serialization is usable for the common case of saving and loading game state,
 * but should not be relied upon for frame-sensitive frontend features
 * such as netplay or rerecording.
 */
#define RETRO_SERIALIZATION_QUIRK_INCOMPLETE (1 << 0)

/**
 * Indicates that core must spend some time initializing before serialization can be done.
 *
 * \c retro_serialize(), \c retro_unserialize(), and \c retro_serialize_size() will initially fail.
 */
#define RETRO_SERIALIZATION_QUIRK_MUST_INITIALIZE (1 << 1)

/** Set by the core to indicate that serialization size may change within a session. */
#define RETRO_SERIALIZATION_QUIRK_CORE_VARIABLE_SIZE (1 << 2)

/** Set by the frontend to acknowledge that it supports variable-sized states. */
#define RETRO_SERIALIZATION_QUIRK_FRONT_VARIABLE_SIZE (1 << 3)

/** Serialized state can only be loaded during the same session. */
#define RETRO_SERIALIZATION_QUIRK_SINGLE_SESSION (1 << 4)

/**
 * Serialized state cannot be loaded on an architecture
 * with a different endianness from the one it was saved on.
 */
#define RETRO_SERIALIZATION_QUIRK_ENDIAN_DEPENDENT (1 << 5)

/**
 * Serialized state cannot be loaded on a different platform
 * from the one it was saved on for reasons other than endianness,
 * such as word size dependence.
 */
#define RETRO_SERIALIZATION_QUIRK_PLATFORM_DEPENDENT (1 << 6)

/** @} */

/** @defgroup SET_MEMORY_MAPS Memory Descriptors
 * @{
 */

/** @defgroup RETRO_MEMDESC Memory Descriptor Flags
 * Information about how the emulated hardware uses this portion of its address space.
 * @{
 */

/**
 * Indicates that this memory area won't be modified
 * once \c retro_load_game has returned.
 */
#define RETRO_MEMDESC_CONST      (1 << 0)

/**
 * Indicates a memory area with big-endian byte ordering,
 * as opposed to the default of little-endian.
 */
#define RETRO_MEMDESC_BIGENDIAN  (1 << 1)

/**
 * Indicates a memory area that is used for the emulated system's main RAM.
 */
#define RETRO_MEMDESC_SYSTEM_RAM (1 << 2)

/**
 * Indicates a memory area that is used for the emulated system's save RAM,
 * usually found on a game cartridge as battery-backed RAM or flash memory.
 */
#define RETRO_MEMDESC_SAVE_RAM   (1 << 3)

/**
 * Indicates a memory area that is used for the emulated system's video RAM,
 * usually found on a console's GPU (or local equivalent).
 */
#define RETRO_MEMDESC_VIDEO_RAM  (1 << 4)

/**
 * Indicates a memory area that requires all accesses
 * to be aligned to 2 bytes or their own size
 * (whichever is smaller).
 */
#define RETRO_MEMDESC_ALIGN_2    (1 << 16)

/**
 * Indicates a memory area that requires all accesses
 * to be aligned to 4 bytes or their own size
 * (whichever is smaller).
 */
#define RETRO_MEMDESC_ALIGN_4    (2 << 16)

/**
 * Indicates a memory area that requires all accesses
 * to be aligned to 8 bytes or their own size
 * (whichever is smaller).
 */
#define RETRO_MEMDESC_ALIGN_8    (3 << 16)

/**
 * Indicates a memory area that requires all accesses
 * to be at least 2 bytes long.
 */
#define RETRO_MEMDESC_MINSIZE_2  (1 << 24)

/**
 * Indicates a memory area that requires all accesses
 * to be at least 4 bytes long.
 */
#define RETRO_MEMDESC_MINSIZE_4  (2 << 24)

/**
 * Indicates a memory area that requires all accesses
 * to be at least 8 bytes long.
 */
#define RETRO_MEMDESC_MINSIZE_8  (3 << 24)

/** @} */

/**
 * A mapping from a region of the emulated console's address space
 * to the host's address space.
 *
 * Can be used to map an address in the console's address space
 * to the host's address space, like so:
 *
 * @code
 * // Assumes select claims addr
 * void* emu_to_host(size_t addr, struct retro_memory_descriptor* descriptor)
 * {
 *     size_t mask = descriptor->disconnect;
 *
 *     addr -= descriptor->start;
 *
 *     // Remove each disconnected bit; the bits above it move down
 *     while (mask)
 *     {
 *         size_t below = (mask - 1) & ~mask;
 *         addr = (addr & below) | ((addr >> 1) & ~below);
 *         mask = (mask & (mask - 1)) >> 1;
 *     }
 *
 *     // Past len, clear the highest set bit until it fits
 *     while (descriptor->len && addr >= descriptor->len)
 *     {
 *         size_t top = addr;
 *         while (top & (top - 1))
 *             top &= top - 1;
 *         addr &= ~top;
 *     }
 *
 *     return (uint8_t*)descriptor->ptr + descriptor->offset + addr;
 * }
 * @endcode
 *
 * @see RETRO_ENVIRONMENT_SET_MEMORY_MAPS
 */
struct retro_memory_descriptor
{
   /**
    * A bitwise \c OR of one or more \ref RETRO_MEMDESC "flags"
    * that describe how the emulated system uses this descriptor's address range.
    *
    * @note If \c ptr is \c NULL,
    * then no flags should be set.
    * @see RETRO_MEMDESC
    */
   uint64_t flags;

   /**
    * Pointer to the start of this memory region's buffer
    * within the \em host's address space.
    * The address listed here must be valid for the duration of the session;
    * it must not be freed or modified by the frontend
    * and it must not be moved by the core.
    *
    * May be \c NULL to indicate a lack of accessible memory
    * at the emulated address given in \c start.
    *
    * @note Overlapping descriptors that include the same byte
    * must have the same \c ptr value.
    */
   void *ptr;

   /**
    * The offset of this memory region,
    * relative to the address given by \c ptr.
    *
    * @note It is recommended to use this field for address calculations
    * instead of performing arithmetic on \c ptr.
    */
   size_t offset;

   /**
    * The starting address of this memory region
    * <em>within the emulated hardware's address space</em>.
    *
    * @note Not represented as a pointer
    * because it's unlikely to be valid on the host device.
    */
   size_t start;

   /**
    * A bitmask that specifies which bits of an address must match
    * the bits of the \ref start address.
    *
    * Combines with \c disconnect to map an address to a memory block.
    *
    * If multiple memory descriptors can claim a particular byte,
    * the first one defined in the \ref retro_memory_descriptor array applies.
    * A bit which is set in \c start must also be set in this.
    *
    * Can be zero, in which case \c start and \c len represent
    * the complete mapping for this region of memory
    * (i.e. each byte is mapped exactly once).
    * In this case, \c len must be a power of two.
    */
   size_t select;

   /**
    * A bitmask of bits that are \em not used for addressing.
    *
    * Any set bits are assumed to be disconnected from
    * the emulated memory chip's address pins,
    * and are therefore ignored when memory-mapping.
    */
   size_t disconnect;

   /**
    * The length of this memory region, in bytes.
    *
    * If applying \ref start and \ref disconnect to an address
    * results in a value higher than this,
    * the highest bit of the address is cleared.
    *
    * If the address is still too high, the next highest bit is cleared.
    * Can be zero, in which case it's assumed to be
    * bounded only by \ref select and \ref disconnect.
    */
   size_t len;

   /**
    * A short name for this address space.
    *
    * Names must meet the following requirements:
    *
    * \li Characters must be in the set <tt>[a-zA-Z0-9_-]</tt>.
    * \li No more than 8 characters, plus a \c NULL terminator.
    * \li Names are case-sensitive, but lowercase characters are discouraged.
    * \li A name must not be the same as another name plus a character in the set \c [A-F0-9]
    *     (i.e. if an address space named "RAM" exists,
    *     then the names "RAM0", "RAM1", ..., "RAMF" are forbidden).
    *     This is to allow addresses to be named by each descriptor unambiguously,
    *     even if the areas overlap.
    * \li May be \c NULL or empty (both are considered equivalent).
    *
    * Here are some examples of pairs of address space names:
    *
    * \li \em blank + \em blank: valid (multiple things may be mapped in the same namespace)
    * \li \c Sp + \c Sp: valid (multiple things may be mapped in the same namespace)
    * \li \c SRAM + \c VRAM: valid (neither is a prefix of the other)
    * \li \c V + \em blank: valid (\c V is not in \c [A-F0-9])
    * \li \c a + \em blank: valid but discouraged (\c a is not in \c [A-F0-9])
    * \li \c a + \c A: valid but discouraged (neither is a prefix of the other)
    * \li \c AR + \em blank: valid (\c R is not in \c [A-F0-9])
    * \li \c ARB + \em blank: valid (there's no \c AR namespace,
    *     so the \c B doesn't cause ambiguity).
    * \li \em blank + \c B: invalid, because it's ambiguous which address space \c B1234 would refer to.
    *
    * The length of the address space's name can't be used to disambugiate,
    * as extra information may be appended to it without a separator.
    */
   const char *addrspace;

   /* TODO: When finalizing this one, add a description field, which should be
    * "WRAM" or something roughly equally long. */

   /* TODO: When finalizing this one, replace 'select' with 'limit', which tells
    * which bits can vary and still refer to the same address (limit = ~select).
    * TODO: limit? range? vary? something else? */

   /* TODO: When finalizing this one, if 'len' is above what 'select' (or
    * 'limit') allows, it's bankswitched. Bankswitched data must have both 'len'
    * and 'select' != 0, and the mappings don't tell how the system switches the
    * banks. */

   /* TODO: When finalizing this one, fix the 'len' bit removal order.
    * For len=0x1800, pointer 0x1C00 should go to 0x1400, not 0x0C00.
    * Algorithm: Take bits highest to lowest, but if it goes above len, clear
    * the most recent addition and continue on the next bit.
    * TODO: Can the above be optimized? Is "remove the lowest bit set in both
    * pointer and 'len'" equivalent? */

   /* TODO: Some emulators (MAME?) emulate big endian systems by only accessing
    * the emulated memory in 32-bit chunks, native endian. But that's nothing
    * compared to Darek Mihocka <http://www.emulators.com/docs/nx07_vm101.htm>
    * (section Emulation 103 - Nearly Free Byte Reversal) - he flips the ENTIRE
    * RAM backwards! I'll want to represent both of those, via some flags.
    *
    * I suspect MAME either didn't think of that idea, or don't want the #ifdef.
    * Not sure which, nor do I really care. */

   /* TODO: Some of those flags are unused and/or don't really make sense. Clean
    * them up. */
};

/**
 * A list of regions within the emulated console's address space.
 *
 * The frontend may use the largest value of
 * \ref retro_memory_descriptor::start + \ref retro_memory_descriptor::select
 * in a certain namespace to infer the overall size of the address space.
 * If the address space is larger than that,
 * the last mapping in \ref descriptors should have \ref retro_memory_descriptor::ptr set to \c NULL
 * and \ref retro_memory_descriptor::select should have all bits used in the address space set to 1.
 *
 * Here's an example set of descriptors for the SNES.
 *
 * @code{.c}
 * struct retro_memory_map snes_descriptors = retro_memory_map
 * {
 *    .descriptors = (struct retro_memory_descriptor[])
 *    {
 *       // WRAM; must usually be mapped before the ROM,
 *       // as some SNES ROM mappers try to claim 0x7E0000
 *       { .addrspace="WRAM", .start=0x7E0000, .len=0x20000 },
 *
 *       // SPC700 RAM
 *       { .addrspace="SPC700", .len=0x10000 },
 *
 *       // WRAM mirrors
 *       { .addrspace="WRAM", .start=0x000000, .select=0xC0E000, .len=0x2000 },
 *       { .addrspace="WRAM", .start=0x800000, .select=0xC0E000, .len=0x2000 },
 *
 *       // WRAM mirror, alternate equivalent descriptor
 *       // (Various similar constructions can be created by combining parts of the above two.)
 *       { .addrspace="WRAM", .select=0x40E000, .disconnect=~0x1FFF },
 *
 *       // LoROM (512KB, mirrored a couple of times)
 *       { .addrspace="LoROM", .start=0x008000, .select=0x408000, .disconnect=0x8000, .len=512*1024, .flags=RETRO_MEMDESC_CONST },
 *       { .addrspace="LoROM", .start=0x400000, .select=0x400000, .disconnect=0x8000, .len=512*1024, .flags=RETRO_MEMDESC_CONST },
 *
 *       // HiROM (4MB)
 *       { .addrspace="HiROM", .start=0x400000, .select=0x400000, .len=4*1024*1024, .flags=RETRO_MEMDESC_CONST },
 *       { .addrspace="HiROM", .start=0x008000, .select=0x408000, .len=4*1024*1024, .offset=0x8000, .flags=RETRO_MEMDESC_CONST },
 *
 *       // ExHiROM (8MB)
 *       { .addrspace="ExHiROM", .start=0xC00000, .select=0xC00000, .len=4*1024*1024, .offset=0, .flags=RETRO_MEMDESC_CONST },
 *       { .addrspace="ExHiROM", .start=0x400000, .select=0xC00000, .len=4*1024*1024, .offset=4*1024*1024, .flags=RETRO_MEMDESC_CONST },
 *       { .addrspace="ExHiROM", .start=0x808000, .select=0xC08000, .len=4*1024*1024, .offset=0x8000, .flags=RETRO_MEMDESC_CONST },
 *       { .addrspace="ExHiROM", .start=0x008000, .select=0xC08000, .len=4*1024*1024, .offset=4*1024*1024+0x8000, .flags=RETRO_MEMDESC_CONST },
 *
 *       // Clarifying the full size of the address space
 *       { .select=0xFFFFFF, .ptr=NULL },
 *    },
 *    .num_descriptors = 14,
 * };
 * @endcode
 *
 * @see RETRO_ENVIRONMENT_SET_MEMORY_MAPS
 */
struct retro_memory_map
{
   /**
    * Pointer to an array of memory descriptors,
    * each of which describes part of the emulated console's address space.
    */
   const struct retro_memory_descriptor *descriptors;

   /** The number of descriptors in \c descriptors. */
   unsigned num_descriptors;
};

/** @} */

/** @defgroup SET_CONTROLLER_INFO Controller Info
 * @{
 */

/**
 * Details about a controller (or controller configuration)
 * supported by one of a core's emulated input ports.
 *
 * @see RETRO_ENVIRONMENT_SET_CONTROLLER_INFO
 */
struct retro_controller_description
{
   /**
    * A human-readable label for the controller or configuration
    * represented by this device type.
    * Most likely the device's original brand name.
    */
   const char *desc;

   /**
    * A unique identifier that will be passed to \c retro_set_controller_port_device()'s \c device parameter.
    * May be the ID of one of \ref RETRO_DEVICE "the generic controller types",
    * or a subclass ID defined with \c RETRO_DEVICE_SUBCLASS.
    *
    * @see RETRO_DEVICE_SUBCLASS
    */
   unsigned id;
};

/**
 * Lists the types of controllers supported by
 * one of core's emulated input ports.
 *
 * @see RETRO_ENVIRONMENT_SET_CONTROLLER_INFO
 */
struct retro_controller_info
{

   /**
    * A pointer to an array of device types supported by this controller port.
    *
    * @note Ports that support the same devices
    * may share the same underlying array.
    */
   const struct retro_controller_description *types;

   /** The number of elements in \c types. */
   unsigned num_types;
};

/** @} */

/** @defgroup SET_SUBSYSTEM_INFO Subsystems
 * @{
 */

/**
 * Information about a type of memory associated with a subsystem.
 * Usually used for SRAM (save RAM).
 *
 * @see RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO
 * @see retro_get_memory_data
 * @see retro_get_memory_size
 */
struct retro_subsystem_memory_info
{
   /**
    * The file extension the frontend should use
    * to save this memory region to disk, e.g. "srm" or "sav".
    */
   const char *extension;

   /**
    * A constant that identifies this type of memory.
    * Should be at least 0x100 (256) to avoid conflict
    * with the standard libretro memory types,
    * unless a subsystem uses the main platform's memory region.
    * @see RETRO_MEMORY
    */
   unsigned type;
};

/**
 * Information about a type of ROM that a subsystem may use.
 * Subsystems may use one or more ROMs at once,
 * possibly of different types.
 *
 * @see RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO
 * @see retro_subsystem_info
 */
struct retro_subsystem_rom_info
{
   /**
    * Human-readable description of what the content represents,
    * e.g. "Game Boy ROM".
    */
   const char *desc;

   /** @copydoc retro_system_info::valid_extensions */
   const char *valid_extensions;

   /** @copydoc retro_system_info::need_fullpath */
   bool need_fullpath;

   /** @copydoc retro_system_info::block_extract */
   bool block_extract;

   /**
    * Indicates whether this particular subsystem ROM is required.
    * If \c true and the user doesn't provide a ROM,
    * the frontend should not load the core.
    * If \c false and the user doesn't provide a ROM,
    * the frontend should pass a zeroed-out \c retro_game_info
    * to the corresponding entry in \c retro_load_game_special().
    */
   bool required;

   /**
    * Pointer to an array of memory descriptors that this subsystem ROM type uses.
    * Useful for secondary cartridges that have their own save data.
    * May be \c NULL, in which case this subsystem ROM's memory is not persisted by the frontend
    * and \c num_memory should be zero.
    */
   const struct retro_subsystem_memory_info *memory;

   /** The number of elements in the array pointed to by \c memory. */
   unsigned num_memory;
};

/**
 * Information about a secondary platform that a core supports.
 * @see RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO
 */
struct retro_subsystem_info
{
   /**
    * A human-readable description of the subsystem type,
    * usually the brand name of the original platform
    * (e.g. "Super Game Boy").
    */
   const char *desc;

   /**
    * A short machine-friendly identifier for the subsystem,
    * usually an abbreviation of the platform name.
    * For example, a Super Game Boy subsystem for a SNES core
    * might use an identifier of "sgb".
    * This identifier can be used for command-line interfaces,
    * configuration, or other purposes.
    * Must use lower-case alphabetical characters only (i.e. from a-z).
    */
   const char *ident;

   /**
    * The list of ROM types that this subsystem may use.
    *
    * The first entry is considered to be the "most significant" content,
    * for the purposes of the frontend's categorization.
    * E.g. with Super GameBoy, the first content should be the GameBoy ROM,
    * as it is the most "significant" content to a user.
    *
    * If a frontend creates new files based on the content used (e.g. for savestates),
    * it should derive the filenames from the name of the first ROM in this list.
    *
    * @note \c roms can have a single element,
    * but this is usually a sign that the core should broaden its
    * primary system info instead.
    *
    * @see \c retro_system_info
    */
   const struct retro_subsystem_rom_info *roms;

   /** The length of the array given in \c roms. */
   unsigned num_roms;

   /** A unique identifier passed to retro_load_game_special(). */
   unsigned id;
};

/** @} */

/** @defgroup SET_PROC_ADDRESS_CALLBACK Core Function Pointers
 * @{ */

/**
 * The function pointer type that \c retro_get_proc_address_t returns.
 *
 * Despite the signature shown here, the original function may include any parameters and return type
 * that respects the calling convention and C ABI.
 *
 * The frontend is expected to cast the function pointer to the correct type.
 */
typedef void (RETRO_CALLCONV *retro_proc_address_t)(void);

/**
 * Get a symbol from a libretro core.
 *
 * Cores should only return symbols that serve as libretro extensions.
 * Frontends should not use this to obtain symbols to standard libretro entry points;
 * instead, they should link to the core statically or use \c dlsym (or local equivalent).
 *
 * The symbol name must be equal to the function name.
 * e.g. if <tt>void retro_foo(void);</tt> exists, the symbol in the compiled library must be called \c retro_foo.
 * The returned function pointer must be cast to the corresponding type.
 *
 * @param \c sym The name of the symbol to look up.
 * @return Pointer to the exposed function with the name given in \c sym,
 * or \c NULL if one couldn't be found.
 * @note The frontend is expected to know the returned pointer's type in advance
 * so that it can be cast correctly.
 * @note The core doesn't need to expose every possible function through this interface.
 * It's enough to only expose the ones that it expects the frontend to use.
 * @note The functions exposed through this interface
 * don't need to be publicly exposed in the compiled library
 * (e.g. via \c __declspec(dllexport)).
 * @see RETRO_ENVIRONMENT_SET_PROC_ADDRESS_CALLBACK
 */
typedef retro_proc_address_t (RETRO_CALLCONV *retro_get_proc_address_t)(const char *sym);

/**
 * An interface that the frontend can use to get function pointers from the core.
 *
 * @note The returned function pointer will be invalidated once the core is unloaded.
 * How and when that happens is up to the frontend.
 *
 * @see retro_get_proc_address_t
 * @see RETRO_ENVIRONMENT_SET_PROC_ADDRESS_CALLBACK
 */
struct retro_get_proc_address_interface
{
   /** Set by the core. */
   retro_get_proc_address_t get_proc_address;
};

/** @} */

/** @defgroup GET_LOG_INTERFACE Logging
 * @{
 */

/**
 * The severity of a given message.
 * The frontend may log messages differently depending on the level.
 * It may also ignore log messages of a certain level.
 * @see retro_log_callback
 */
enum retro_log_level
{
   /** The logged message is most likely not interesting to the user. */
   RETRO_LOG_DEBUG = 0,

   /** Information about the core operating normally. */
   RETRO_LOG_INFO,

   /** Indicates a potential problem, possibly one that the core can recover from. */
   RETRO_LOG_WARN,

   /** Indicates a degraded experience, if not failure. */
   RETRO_LOG_ERROR,

   /** Defined to ensure that sizeof(enum retro_log_level) == sizeof(int). Do not use. */
   RETRO_LOG_DUMMY = INT_MAX
};

/**
 * Logs a message to the frontend.
 *
 * @param level The log level of the message.
 * @param fmt The format string to log.
 * Same format as \c printf.
 * Behavior is undefined if this is \c NULL.
 * @param ... Zero or more arguments used by the format string.
 * Behavior is undefined if these don't match the ones expected by \c fmt.
 * @see retro_log_level
 * @see retro_log_callback
 * @see RETRO_ENVIRONMENT_GET_LOG_INTERFACE
 * @see printf
 */
typedef void (RETRO_CALLCONV *retro_log_printf_t)(enum retro_log_level level,
      const char *fmt, ...);

/**
 * Details about how to make log messages.
 *
 * @see retro_log_printf_t
 * @see RETRO_ENVIRONMENT_GET_LOG_INTERFACE
 */
struct retro_log_callback
{
   /**
    * Called when logging a message.
    *
    * @note Set by the frontend.
    */
   retro_log_printf_t log;
};

/** @} */

/** @defgroup GET_PERF_INTERFACE Performance Interface
 * @{
 */

/** @defgroup RETRO_SIMD CPU Features
 * @{
 */

/**
 * Indicates CPU support for the SSE instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#ssetechs=SSE
 */
#define RETRO_SIMD_SSE      (1 << 0)

/**
 * Indicates CPU support for the SSE2 instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#ssetechs=SSE2
 */
#define RETRO_SIMD_SSE2     (1 << 1)

/** Indicates CPU support for the AltiVec (aka VMX or Velocity Engine) instruction set. */
#define RETRO_SIMD_VMX      (1 << 2)

/** Indicates CPU support for the VMX128 instruction set. Xbox 360 only. */
#define RETRO_SIMD_VMX128   (1 << 3)

/**
 * Indicates CPU support for the AVX instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#avxnewtechs=AVX
 */
#define RETRO_SIMD_AVX      (1 << 4)

/**
 * Indicates CPU support for the NEON instruction set.
 * @see https://developer.arm.com/architectures/instruction-sets/intrinsics/#f:@navigationhierarchiessimdisa=[Neon]
 */
#define RETRO_SIMD_NEON     (1 << 5)

/**
 * Indicates CPU support for the SSE3 instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#ssetechs=SSE3
 */
#define RETRO_SIMD_SSE3     (1 << 6)

/**
 * Indicates CPU support for the SSSE3 instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#ssetechs=SSSE3
 */
#define RETRO_SIMD_SSSE3    (1 << 7)

/**
 * Indicates CPU support for the MMX instruction set.
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#techs=MMX
 */
#define RETRO_SIMD_MMX      (1 << 8)

/** Indicates CPU support for the MMXEXT instruction set. */
#define RETRO_SIMD_MMXEXT   (1 << 9)

/**
 * Indicates CPU support for the SSE4 instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#ssetechs=SSE4_1
 */
#define RETRO_SIMD_SSE4     (1 << 10)

/**
 * Indicates CPU support for the SSE4.2 instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#ssetechs=SSE4_2
 */
#define RETRO_SIMD_SSE42    (1 << 11)

/**
 * Indicates CPU support for the AVX2 instruction set.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#avxnewtechs=AVX2
 */
#define RETRO_SIMD_AVX2     (1 << 12)

/** Indicates CPU support for the VFPU instruction set. PS2 and PSP only.
 *
 * @see https://pspdev.github.io/vfpu-docs
 */
#define RETRO_SIMD_VFPU     (1 << 13)

/**
 * Indicates CPU support for Gekko SIMD extensions. GameCube only.
 */
#define RETRO_SIMD_PS       (1 << 14)

/**
 * Indicates CPU support for AES instructions.
 *
 * @see https://www.intel.com/content/www/us/en/docs/intrinsics-guide/index.html#aestechs=AES&othertechs=AES
 */
#define RETRO_SIMD_AES      (1 << 15)

/**
 * Indicates CPU support for the VFPv3 instruction set.
 */
#define RETRO_SIMD_VFPV3    (1 << 16)

/**
 * Indicates CPU support for the VFPv4 instruction set.
 */
#define RETRO_SIMD_VFPV4    (1 << 17)

/** Indicates CPU support for the POPCNT instruction. */
#define RETRO_SIMD_POPCNT   (1 << 18)

/** Indicates CPU support for the MOVBE instruction. */
#define RETRO_SIMD_MOVBE    (1 << 19)

/** Indicates CPU support for the CMOV instruction. */
#define RETRO_SIMD_CMOV     (1 << 20)

/** Indicates CPU support for the ASIMD instruction set. */
#define RETRO_SIMD_ASIMD    (1 << 21)

/** Indicates CPU support for the AVX-512 x86-64-v4 baseline:
 * AVX-512 F, CD, BW, DQ and VL are all present and the OS saves
 * ZMM state. */
#define RETRO_SIMD_AVX512   (1 << 22)

/** Indicates CPU support for the LZCNT instruction (x86 ABM / ARM CLZ). */
#define RETRO_SIMD_LZCNT    (1 << 23)

/**
 * Indicates CPU support for the PCLMULQDQ carry-less multiply instruction.
 *
 * Distinct from \c RETRO_SIMD_AES: AES-NI is CPUID.1:ECX[25] and
 * PCLMULQDQ is CPUID.1:ECX[1]. They shipped together on most parts but
 * hypervisors mask them independently and some early Westmere SKUs had
 * AES fused off, so one must not be used as a proxy for the other.
 */
#define RETRO_SIMD_PCLMUL   (1 << 24)

/**
 * Indicates CPU support for the ARMv8 CRC32 instructions
 * (\c crc32b / \c crc32h / \c crc32w / \c crc32x).
 *
 * These compute CRC-32/ISO-HDLC, the gzip and PNG polynomial, not
 * CRC-32C. Optional in ARMv8.0 and mandatory from ARMv8.1, so a
 * 64-bit ARM CPU does not imply their presence: Apple's A7 through
 * A10 lack them, for instance.
 */
#define RETRO_SIMD_CRC32    (1 << 25)

/**
 * Indicates CPU support for hardware SHA-512 acceleration.
 *
 * On AArch64 this is FEAT_SHA512, optional from Armv8.1 and A64-only.
 * On x86 it is the SHA512 instruction group enumerated by
 * CPUID.(EAX=07H,ECX=1):EAX[0], which is separate from the SHA-NI
 * instructions covering SHA-1 and SHA-256.
 */
#define RETRO_SIMD_SHA512   (1 << 26)

/**
 * Indicates CPU support for hardware SHA-1 acceleration.
 *
 * On AArch64 this is FEAT_SHA1; on x86 it is part of SHA-NI, which
 * covers SHA-1 and SHA-256 in one CPUID bit and therefore always
 * reports alongside \c RETRO_SIMD_SHA256 there.
 */
#define RETRO_SIMD_SHA1     (1 << 27)

/**
 * Indicates CPU support for hardware SHA-256 acceleration.
 *
 * On AArch64 this is FEAT_SHA256; on x86 it is the other half of
 * SHA-NI. Separate from \c RETRO_SIMD_SHA1 because AArch64 enumerates
 * the two independently.
 */
#define RETRO_SIMD_SHA256   (1 << 28)

/**
 * Indicates CPU support for the FMA3 fused multiply-add instructions.
 *
 * CPUID.(EAX=01H):ECX[12]. They operate on YMM state, so this reports
 * only where the operating system preserves it, as \c RETRO_SIMD_AVX
 * does.
 */
#define RETRO_SIMD_FMA3     (1 << 29)

/**
 * Indicates CPU support for the FMA4 fused multiply-add instructions.
 *
 * CPUID.(EAX=80000001H):ECX[16], an AMD extension dropped from Zen, and
 * a different encoding from \c RETRO_SIMD_FMA3 rather than a superset
 * of it. Gated on the same operating system state.
 */
#define RETRO_SIMD_FMA4     (1 << 30)

/** @} */

/**
 * An abstract unit of ticks.
 *
 * Usually nanoseconds or CPU cycles,
 * but it depends on the platform and the frontend.
 */
typedef uint64_t retro_perf_tick_t;

/** Time in microseconds. */
typedef int64_t retro_time_t;

/**
 * A performance counter.
 *
 * Use this to measure the execution time of a region of code.
 * @see retro_perf_callback
 */
struct retro_perf_counter
{
   /**
    * A human-readable identifier for the counter.
    *
    * May be displayed by the frontend.
    * Behavior is undefined if this is \c NULL.
    */
   const char *ident;

   /**
    * The time of the most recent call to \c retro_perf_callback::perf_start
    * on this performance counter.
    *
    * @see retro_perf_start_t
    */
   retro_perf_tick_t start;

   /**
    * The total time spent within this performance counter's measured code,
    * i.e. between calls to \c retro_perf_callback::perf_start and \c retro_perf_callback::perf_stop.
    *
    * Updated after each call to \c retro_perf_callback::perf_stop.
    * @see retro_perf_stop_t
    */
   retro_perf_tick_t total;

   /**
    * The number of times this performance counter has been started.
    *
    * Updated after each call to \c retro_perf_callback::perf_start.
    * @see retro_perf_start_t
    */
   retro_perf_tick_t call_cnt;

   /**
    * \c true if this performance counter has been registered by the frontend.
    * Must be initialized to \c false by the core before registering it.
    * @see retro_perf_register_t
    */
   bool registered;
};

/**
 * @returns The current system time in microseconds.
 * @note Accuracy may vary by platform.
 * The frontend should use the most accurate timer possible.
 * @see RETRO_ENVIRONMENT_GET_PERF_INTERFACE
 */
typedef retro_time_t (RETRO_CALLCONV *retro_perf_get_time_usec_t)(void);

/**
 * @returns The number of ticks since some unspecified epoch.
 * The exact meaning of a "tick" depends on the platform,
 * but it usually refers to nanoseconds or CPU cycles.
 * @see RETRO_ENVIRONMENT_GET_PERF_INTERFACE
 */
typedef retro_perf_tick_t (RETRO_CALLCONV *retro_perf_get_counter_t)(void);

/**
 * Returns a bitmask of detected CPU features.
 *
 * Use this for runtime dispatching of CPU-specific code.
 *
 * @returns A bitmask of detected CPU features.
 * @see RETRO_ENVIRONMENT_GET_PERF_INTERFACE
 * @see RETRO_SIMD
 */
typedef uint64_t (RETRO_CALLCONV *retro_get_cpu_features_t)(void);

/**
 * Asks the frontend to log or display the state of performance counters.
 * How this is done depends on the frontend.
 * Performance counters can be reviewed manually as well.
 *
 * @see RETRO_ENVIRONMENT_GET_PERF_INTERFACE
 * @see retro_perf_counter
 */
typedef void (RETRO_CALLCONV *retro_perf_log_t)(void);

/**
 * Registers a new performance counter.
 *
 * If \c counter has already been registered beforehand,
 * this function does nothing.
 *
 * @param counter The counter to register.
 * \c counter::ident must be set to a unique identifier,
 * and all other values in \c counter must be set to zero or \c false.
 * Behavior is undefined if \c NULL.
 * @post If \c counter is successfully registered,
 * then \c counter::registered will be set to \c true.
 * Otherwise, it will be set to \c false.
 * Registration may fail if the frontend's maximum number of counters (if any) has been reached.
 * @note The counter is owned by the core and must not be freed by the frontend.
 * The frontend must also clean up any references to a core's performance counters
 * before unloading it, otherwise undefined behavior may occur.
 * @see retro_perf_start_t
 * @see retro_perf_stop_t
 */
typedef void (RETRO_CALLCONV *retro_perf_register_t)(struct retro_perf_counter *counter);

/**
 * Starts a registered performance counter.
 *
 * Call this just before the code you want to measure.
 *
 * @param counter The counter to start.
 * Behavior is undefined if \c NULL.
 * @see retro_perf_stop_t
 */
typedef void (RETRO_CALLCONV *retro_perf_start_t)(struct retro_perf_counter *counter);

/**
 * Stops a registered performance counter.
 *
 * Call this just after the code you want to measure.
 *
 * @param counter The counter to stop.
 * Behavior is undefined if \c NULL.
 * @see retro_perf_start_t
 * @see retro_perf_stop_t
 */
typedef void (RETRO_CALLCONV *retro_perf_stop_t)(struct retro_perf_counter *counter);

/**
 * An interface that the core can use to get performance information.
 *
 * Here's a usage example:
 *
 * @code{.c}
 * #ifdef PROFILING
 * // Wrapper macros to simplify using performance counters.
 * // Optional; tailor these to your project's needs.
 * #define RETRO_PERFORMANCE_INIT(perf_cb, name) static struct retro_perf_counter name = {#name}; if (!name.registered) perf_cb.perf_register(&(name))
 * #define RETRO_PERFORMANCE_START(perf_cb, name) perf_cb.perf_start(&(name))
 * #define RETRO_PERFORMANCE_STOP(perf_cb, name) perf_cb.perf_stop(&(name))
 * #else
 * // Exclude the performance counters if profiling is disabled.
 * #define RETRO_PERFORMANCE_INIT(perf_cb, name) ((void)0)
 * #define RETRO_PERFORMANCE_START(perf_cb, name) ((void)0)
 * #define RETRO_PERFORMANCE_STOP(perf_cb, name) ((void)0)
 * #endif
 *
 * // Defined somewhere else in the core.
 * extern struct retro_perf_callback perf_cb;
 *
 * void retro_run(void)
 * {
 *    RETRO_PERFORMANCE_INIT(cb, interesting);
 *    RETRO_PERFORMANCE_START(cb, interesting);
 *    interesting_work();
 *    RETRO_PERFORMANCE_STOP(cb, interesting);
 *
 *    RETRO_PERFORMANCE_INIT(cb, maybe_slow);
 *    RETRO_PERFORMANCE_START(cb, maybe_slow);
 *    more_interesting_work();
 *    RETRO_PERFORMANCE_STOP(cb, maybe_slow);
 * }
 *
 * void retro_deinit(void)
 * {
 *    // Asks the frontend to log the results of all performance counters.
 *    perf_cb.perf_log();
 * }
 * @endcode
 *
 * All functions are set by the frontend.
 *
 * @see RETRO_ENVIRONMENT_GET_PERF_INTERFACE
 */
struct retro_perf_callback
{
   /** @copydoc retro_perf_get_time_usec_t */
   retro_perf_get_time_usec_t    get_time_usec;

   /** @copydoc retro_perf_get_counter_t */
   retro_get_cpu_features_t      get_cpu_features;

   /** @copydoc retro_perf_get_counter_t */
   retro_perf_get_counter_t      get_perf_counter;

   /** @copydoc retro_perf_register_t */
   retro_perf_register_t         perf_register;

   /** @copydoc retro_perf_start_t */
   retro_perf_start_t            perf_start;

   /** @copydoc retro_perf_stop_t */
   retro_perf_stop_t             perf_stop;

   /** @copydoc retro_perf_log_t */
   retro_perf_log_t              perf_log;
};

/** @} */

/**
 * @defgroup RETRO_SENSOR Sensor Interface
 * @{
 */

/**
 * Defines actions that can be performed on sensors.
 * @note Cores should only enable sensors while they're actively being used;
 * depending on the frontend and platform,
 * enabling these sensors may impact battery life.
 *
 * @see RETRO_ENVIRONMENT_GET_SENSOR_INTERFACE
 * @see retro_sensor_interface
 * @see retro_set_sensor_state_t
 */
enum retro_sensor_action
{
   /** Enables accelerometer input, if one exists. */
   RETRO_SENSOR_ACCELEROMETER_ENABLE = 0,

   /** Disables accelerometer input, if one exists. */
   RETRO_SENSOR_ACCELEROMETER_DISABLE,

   /** Enables gyroscope input, if one exists. */
   RETRO_SENSOR_GYROSCOPE_ENABLE,

   /** Disables gyroscope input, if one exists. */
   RETRO_SENSOR_GYROSCOPE_DISABLE,

   /** Enables ambient light input, if a luminance sensor exists. */
   RETRO_SENSOR_ILLUMINANCE_ENABLE,

   /** Disables ambient light input, if a luminance sensor exists. */
   RETRO_SENSOR_ILLUMINANCE_DISABLE,

   /** @private Defined to ensure <tt>sizeof(enum retro_sensor_action) == sizeof(int)</tt>. Do not use. */
   RETRO_SENSOR_DUMMY = INT_MAX
};

/** @defgroup RETRO_SENSOR_ID Sensor Value IDs
 * @{
 */
/* Id values for SENSOR types. */

/**
 * Returns the device's acceleration along its local X axis, in g (standard gravity, 9.80665 m/s^2).
 * Includes the effect of gravity;
 * a device at rest on a table will have values close to 0, 0, 1.
 *
 * Positive values mean that the device is accelerating to the right,
 * assuming the user is looking at it head-on.
 */
#define RETRO_SENSOR_ACCELEROMETER_X 0

/**
 * Returns the device's acceleration along its local Y axis, in g (standard gravity, 9.80665 m/s^2).
 * Includes the effect of gravity.
 *
 * Positive values mean that the device is accelerating upwards,
 * assuming the user is looking at it head-on.
 */
#define RETRO_SENSOR_ACCELEROMETER_Y 1

/**
 * Returns the device's acceleration along its local Z axis, in g (standard gravity, 9.80665 m/s^2).
 * Includes the effect of gravity.
 *
 * Positive values indicate forward acceleration towards the user,
 * assuming the user is looking at the device head-on.
 */
#define RETRO_SENSOR_ACCELEROMETER_Z 2

/**
 * Returns the angular velocity of the device around its local X axis, in radians per second.
 *
 * Positive values indicate counter-clockwise rotation.
 *
 * @note A radian is about 57 degrees, and a full 360-degree rotation is 2*pi radians.
 * @see https://developer.android.com/reference/android/hardware/SensorEvent#sensor.type_gyroscope
 * for guidance on using this value to derive a device's orientation.
 */
#define RETRO_SENSOR_GYROSCOPE_X 3

/**
 * Returns the angular velocity of the device around its local Z axis, in radians per second.
 *
 * Positive values indicate counter-clockwise rotation.
 *
 * @note A radian is about 57 degrees, and a full 360-degree rotation is 2*pi radians.
 * @see https://developer.android.com/reference/android/hardware/SensorEvent#sensor.type_gyroscope
 * for guidance on using this value to derive a device's orientation.
 */
#define RETRO_SENSOR_GYROSCOPE_Y 4

/**
 * Returns the angular velocity of the device around its local Z axis, in radians per second.
 *
 * Positive values indicate counter-clockwise rotation.
 *
 * @note A radian is about 57 degrees, and a full 360-degree rotation is 2*pi radians.
 * @see https://developer.android.com/reference/android/hardware/SensorEvent#sensor.type_gyroscope
 * for guidance on using this value to derive a device's orientation.
 */
#define RETRO_SENSOR_GYROSCOPE_Z 5

/**
 * Returns the ambient illuminance (light intensity) of the device's environment, in lux.
 *
 * @see https://en.wikipedia.org/wiki/Lux for a table of common lux values.
 */
#define RETRO_SENSOR_ILLUMINANCE 6
/** @} */

/** @defgroup RETRO_SENSOR_SUBDEVICE Sensor Sub-Device Index
 * @{
 */

/**
 * The number of bits that a sub-device index is shifted by within a sensor ID
 * or a \c retro_sensor_action.
 *
 * Addresses more than one sensor of the same kind on a single port.
 * Index 0 denotes the controller itself and encodes to the values already in
 * use (<tt>RETRO_SENSOR_SUBDEVICE(0, id) == id</tt>). Index 1 denotes the part
 * of the controller held in the left hand: a Wii Remote's Nunchuk, or the
 * left Joy-Con of a pair held as one controller (whose index 0 is the right
 * one). Higher indices are left for controllers with more parts.
 *
 * A core learns whether the frontend has a sub-device's sensor from the
 * enable action, \c retro_set_sensor_state_t returning \c true for it; a
 * reading of 0 says nothing, as a frontend without it returns 0 for every
 * read. For instance:
 * @code
 * bool nunchuk = sensor.set_sensor_state(port, (enum retro_sensor_action)
 *       RETRO_SENSOR_SUBDEVICE(1, RETRO_SENSOR_ACCELEROMETER_ENABLE), 100);
 * float x      = sensor.get_sensor_input(port,
 *       RETRO_SENSOR_SUBDEVICE(1, RETRO_SENSOR_ACCELEROMETER_X));
 * @endcode
 *
 * @note \c retro_sensor_action is an enum, so an encoded action must be cast at
 * the call site. \c RETRO_SENSOR_DUMMY pins the underlying type to \c int, so
 * the encoded value is in range.
 *
 * @see RETRO_SENSOR_ID
 * @see retro_sensor_action
 */
#define RETRO_SENSOR_INDEX_SHIFT 8

/** Mask of the bits below the sub-device index. */
#define RETRO_SENSOR_INDEX_MASK ((1u << RETRO_SENSOR_INDEX_SHIFT) - 1u)

/** Returns the sub-device index encoded in \c id; 0 is the controller itself. */
#define RETRO_SENSOR_INDEX(id) ((unsigned)(id) >> RETRO_SENSOR_INDEX_SHIFT)

/** Returns the sensor ID or action in \c id, without its sub-device index. */
#define RETRO_SENSOR_BASE(id) ((unsigned)(id) & RETRO_SENSOR_INDEX_MASK)

/** Addresses sensor \c id on sub-device \c index of a port. */
#define RETRO_SENSOR_SUBDEVICE(index, id) \
   ((unsigned)((((unsigned)(index)) << RETRO_SENSOR_INDEX_SHIFT) | ((unsigned)(id))))
/** @} */

/**
 * Adjusts the state of a sensor.
 *
 * @param port The device port of the controller that owns the sensor given in \c action.
 * @param action The action to perform on the sensor.
 * Different devices support different sensors.
 * @param rate The rate at which the underlying sensor should be updated, in Hz.
 * This should be treated as a hint,
 * as some device sensors may not support the requested rate
 * (if it's configurable at all).
 * @returns \c true if the sensor state was successfully adjusted, \c false otherwise.
 * @note If one of the \c RETRO_SENSOR_*_ENABLE actions fails,
 * this likely means that the given sensor is not available
 * on the provided \c port.
 * @see retro_sensor_action
 */
typedef bool (RETRO_CALLCONV *retro_set_sensor_state_t)(unsigned port,
      enum retro_sensor_action action, unsigned rate);

/**
 * Retrieves the current value reported by sensor.
 * @param port The device port of the controller that owns the sensor given in \c id.
 * @param id The sensor value to query.
 * @returns The current sensor value.
 * Exact semantics depend on the value given in \c id,
 * but will return 0 for invalid arguments.
 *
 * @see RETRO_SENSOR_ID
 */
typedef float (RETRO_CALLCONV *retro_sensor_get_input_t)(unsigned port, unsigned id);

/**
 * An interface that cores can use to access device sensors.
 *
 * All function pointers are set by the frontend.
 */
struct retro_sensor_interface
{
   /** @copydoc retro_set_sensor_state_t */
   retro_set_sensor_state_t set_sensor_state;

   /** @copydoc retro_sensor_get_input_t */
   retro_sensor_get_input_t get_sensor_input;
};

/** @} */

/** @defgroup GET_CAMERA_INTERFACE Camera Interface
 * @{
 */

/**
 * Denotes the type of buffer in which the camera will store its input.
 *
 * Different camera drivers may support different buffer types.
 *
 * @see RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE
 * @see retro_camera_callback
 */
enum retro_camera_buffer
{
   /**
    * Indicates that camera frames should be delivered to the core as an OpenGL texture.
    *
    * Requires that the core is using an OpenGL context via \c RETRO_ENVIRONMENT_SET_HW_RENDER.
    *
    * @see retro_camera_frame_opengl_texture_t
    */
   RETRO_CAMERA_BUFFER_OPENGL_TEXTURE = 0,

   /**
    * Indicates that camera frames should be delivered to the core as a raw buffer in memory.
    *
    * @see retro_camera_frame_raw_framebuffer_t
    */
   RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER,

   /**
    * Indicates that camera frames should be delivered to the core as
    * the planar 4:2:0 YCbCr the capture device produces, in place.
    *
    * No conversion happens between the device and the core: the planes
    * are the capture buffer itself. A core that can sample or convert
    * YCbCr should prefer this over \c RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER,
    * which costs the frontend a conversion pass per frame.
    *
    * @see retro_camera_frame_planar_t
    */
   RETRO_CAMERA_BUFFER_PLANAR,

   /**
    * @private Defined to ensure <tt>sizeof(enum retro_camera_buffer) == sizeof(int)</tt>.
    * Do not use.
    */
   RETRO_CAMERA_BUFFER_DUMMY = INT_MAX
};

/** The luma plane is full range (0..255) rather than limited (16..235). */
#define RETRO_CAMERA_PLANAR_FULL_RANGE (1 << 0)
/** BT.709 matrix rather than BT.601. */
#define RETRO_CAMERA_PLANAR_BT709      (1 << 1)

/**
 * One 8-bit 4:2:0 YCbCr frame, as planes.
 *
 * Covers NV12, NV21 and I420 without a format tag: the chroma planes
 * are addressed by their own base pointers and a common sample step,
 * so NV12 is <tt>planes[2] == planes[1] + 1</tt> with \c chroma_step 2,
 * NV21 the other way round, and I420 two separate planes with
 * \c chroma_step 1. Row pairs share a chroma row.
 *
 * @see RETRO_CAMERA_BUFFER_PLANAR
 */
struct retro_camera_planar_frame
{
   /** Y, Cb, Cr. Owned by the frontend, read-only, valid for the duration of the callback. */
   const uint8_t *planes[3];

   /** Row strides of the three planes, in bytes. */
   size_t strides[3];

   /** Distance between horizontally adjacent chroma samples of one plane, in bytes: 1 or 2. */
   size_t chroma_step;

   /** Frame size in luma pixels. */
   unsigned width;
   unsigned height;

   /** Degrees the frame must be rotated clockwise to be upright: 0, 90, 180 or 270. */
   unsigned rotation;

   /** \c RETRO_CAMERA_PLANAR_* bits. */
   unsigned flags;
};

/**
 * Starts an initialized camera.
 * The camera is disabled by default,
 * and must be enabled with this function before being used.
 *
 * Set by the frontend.
 *
 * @returns \c true if the camera was successfully started, \c false otherwise.
 * Failure may occur if no actual camera is available,
 * or if the frontend doesn't have permission to access it.
 * @note Must be called in \c retro_run().
 * @see retro_camera_callback
 */
typedef bool (RETRO_CALLCONV *retro_camera_start_t)(void);

/**
 * Stops the running camera.
 *
 * Set by the frontend.
 *
 * @note Must be called in \c retro_run().
 * @warning The frontend may close the camera on its own when unloading the core,
 * but this behavior is not guaranteed.
 * Cores should clean up the camera before exiting.
 * @see retro_camera_callback
 */
typedef void (RETRO_CALLCONV *retro_camera_stop_t)(void);

/**
 * Called by the frontend to report the state of the camera driver.
 *
 * @see retro_camera_callback
 */
typedef void (RETRO_CALLCONV *retro_camera_lifetime_status_t)(void);

/**
 * Called by the frontend to report a new camera frame,
 * delivered as a raw buffer in memory.
 *
 * Set by the core.
 *
 * @param buffer Pointer to the camera's most recent video frame.
 * Each pixel is in XRGB8888 format.
 * The first pixel represents the top-left corner of the image
 * (i.e. the Y axis goes downward).
 * @param width The width of the frame given in \c buffer, in pixels.
 * @param height The height of the frame given in \c buffer, in pixels.
 * @param pitch The width of the frame given in \c buffer, in bytes.
 * @warning \c buffer may be invalidated when this function returns,
 * so the core should make its own copy of \c buffer if necessary.
 * @see RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER
 */
typedef void (RETRO_CALLCONV *retro_camera_frame_raw_framebuffer_t)(const uint32_t *buffer,
      unsigned width, unsigned height, size_t pitch);

/**
 * Called by the frontend to report a new camera frame,
 * delivered as an OpenGL texture.
 *
 * @param texture_id The ID of the OpenGL texture that represents the camera's most recent frame.
 * Owned by the frontend, and must not be modified by the core.
 * @param texture_target The type of the texture given in \c texture_id.
 * Usually either \c GL_TEXTURE_2D or \c GL_TEXTURE_RECTANGLE,
 * but other types are allowed.
 * @param affine A pointer to a 3x3 column-major affine matrix
 * that can be used to transform pixel coordinates to texture coordinates.
 * After transformation, the bottom-left corner should have coordinates of <tt>(0, 0)</tt>
 * and the top-right corner should have coordinates of <tt>(1, 1)</tt>
 * (or <tt>(width, height)</tt> for \c GL_TEXTURE_RECTANGLE).
 *
 * @note GL-specific typedefs (e.g. \c GLfloat and \c GLuint) are avoided here
 * so that the API doesn't rely on gl.h.
 * @warning \c texture_id and \c affine may be invalidated when this function returns,
 * so the core should make its own copy of them if necessary.
 */
typedef void (RETRO_CALLCONV *retro_camera_frame_opengl_texture_t)(unsigned texture_id,
      unsigned texture_target, const float *affine);

/**
 * Called by the frontend to report a new camera frame,
 * delivered as the capture device's own planar YCbCr buffer.
 *
 * @param frame The frame. Its planes may be invalidated when this function returns,
 * so the core should make its own copy if necessary.
 * @see RETRO_CAMERA_BUFFER_PLANAR
 */
typedef void (RETRO_CALLCONV *retro_camera_frame_planar_t)(
      const struct retro_camera_planar_frame *frame);

/**
 * An interface that the core can use to access a device's camera.
 *
 * @see RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE
 */
struct retro_camera_callback
{
   /**
    * Requested camera capabilities,
    * given as a bitmask of \c retro_camera_buffer values.
    * Set by the core.
    *
    * Here's a usage example:
    * @code
    * // Requesting support for camera data delivered as both an OpenGL texture and a pixel buffer:
    * struct retro_camera_callback callback;
    * callback.caps = (1 << RETRO_CAMERA_BUFFER_OPENGL_TEXTURE) | (1 << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER);
    * @endcode
    */
   uint64_t caps;

   /**
    * The desired width of the camera frame, in pixels.
    * This is only a hint; the frontend may provide a different size.
    * Set by the core.
    * Use zero to let the frontend decide.
    */
   unsigned width;

   /**
    * The desired height of the camera frame, in pixels.
    * This is only a hint; the frontend may provide a different size.
     * Set by the core.
    * Use zero to let the frontend decide.
    */
   unsigned height;

   /**
    * @copydoc retro_camera_start_t
    * @see retro_camera_callback
    */
   retro_camera_start_t start;

   /**
    * @copydoc retro_camera_stop_t
    * @see retro_camera_callback
    */
   retro_camera_stop_t stop;

   /**
    * @copydoc retro_camera_frame_raw_framebuffer_t
    * @note If \c NULL, this function will not be called.
    */
   retro_camera_frame_raw_framebuffer_t frame_raw_framebuffer;

   /**
    * @copydoc retro_camera_frame_opengl_texture_t
    * @note If \c NULL, this function will not be called.
    */
   retro_camera_frame_opengl_texture_t frame_opengl_texture;

   /**
    * Core-defined callback invoked by the frontend right after the camera driver is initialized
    * (\em not when calling \c start).
    * May be \c NULL, in which case this function is skipped.
    */
   retro_camera_lifetime_status_t initialized;

   /**
    * Core-defined callback invoked by the frontend
    * right before the video camera driver is deinitialized
    * (\em not when calling \c stop).
    * May be \c NULL, in which case this function is skipped.
    */
   retro_camera_lifetime_status_t deinitialized;

   /**
    * @copydoc retro_camera_frame_planar_t
    * @note Read by the frontend only when \c caps has the
    * \c RETRO_CAMERA_BUFFER_PLANAR bit, so a core built against an
    * older header, whose struct ends above, is never read past.
    * If \c NULL, this function will not be called.
    */
   retro_camera_frame_planar_t frame_planar;
};

/**
 * The state of a capture device, a camera or a microphone, and so why it
 * delivers nothing when it does not.
 */
enum retro_capture_status
{
   /** The frontend cannot tell. */
   RETRO_CAPTURE_STATUS_UNKNOWN = 0,

   /** Capturing: frames or samples are coming. */
   RETRO_CAPTURE_STATUS_ACTIVE,

   /** Available, and not capturing: not started yet, stopped, or paused. */
   RETRO_CAPTURE_STATUS_STOPPED,

   /**
    * The user has not allowed it: a setting of the frontend's, or the
    * system's permission for the device. Worth telling the player.
    */
   RETRO_CAPTURE_STATUS_DENIED,

   /** There is no such device, or no driver for one. */
   RETRO_CAPTURE_STATUS_NO_DEVICE,

   /** The device is there, and could not be opened or started. */
   RETRO_CAPTURE_STATUS_FAILED,

   /** @private Defined to ensure <tt>sizeof(enum retro_capture_status) == sizeof(int)</tt>. Do not use. */
   RETRO_CAPTURE_STATUS_DUMMY = INT_MAX
};

/** The version of \c retro_camera_callback_v2 this header describes. */
#define RETRO_CAMERA_INTERFACE_VERSION 2

/**
 * The frame being delivered.
 * @see retro_camera_callback_v2::get_frame_info
 */
struct retro_camera_frame_info
{
   /**
    * When the frame was captured, in microseconds, on the clock of
    * \c retro_perf_callback::get_time_usec. Where the driver cannot tell
    * capture time, when the frontend received the frame. 0 if unknown.
    */
   int64_t timestamp_usec;

   /**
    * Increases by at least one with every frame. A step of more than one
    * means frames were dropped between the two, where the driver can tell.
    */
   uint64_t sequence;
};

/**
 * The camera's state.
 * @return Its \c retro_capture_status.
 * @see retro_camera_callback_v2
 */
typedef enum retro_capture_status (RETRO_CALLCONV *retro_camera_get_status_t)(void);

/**
 * Describes the frame being delivered. Valid only inside one of the
 * frame callbacks, about that frame.
 * @param[out] info Filled in. Behavior is undefined if \c NULL.
 * @return \c true if \c info was filled in; \c false outside a frame
 * callback.
 * @see retro_camera_callback_v2
 */
typedef bool (RETRO_CALLCONV *retro_camera_get_frame_info_t)(struct retro_camera_frame_info *info);

/**
 * Version 2 of the camera interface: \c retro_camera_callback's members,
 * the same in meaning, and the status and per-frame information.
 *
 * @see RETRO_ENVIRONMENT_GET_CAMERA_INTERFACE_V2
 */
struct retro_camera_callback_v2
{
   /**
    * Set by the core to #RETRO_CAMERA_INTERFACE_VERSION, the version it
    * was built for; set by the frontend to the version it filled in, which
    * is never more than the core's. A frontend fills in no field a version
    * above the one it returns adds. Fields marked with a version need at
    * least that.
    */
   unsigned interface_version;

   /** @copydoc retro_camera_callback::caps */
   uint64_t caps;

   /** @copydoc retro_camera_callback::width */
   unsigned width;

   /** @copydoc retro_camera_callback::height */
   unsigned height;

   /** @copydoc retro_camera_callback::frame_raw_framebuffer */
   retro_camera_frame_raw_framebuffer_t frame_raw_framebuffer;

   /** @copydoc retro_camera_callback::frame_opengl_texture */
   retro_camera_frame_opengl_texture_t frame_opengl_texture;

   /**
    * @copydoc retro_camera_callback::frame_planar
    * Read whatever \c caps says.
    */
   retro_camera_frame_planar_t frame_planar;

   /** @copydoc retro_camera_callback::initialized */
   retro_camera_lifetime_status_t initialized;

   /** @copydoc retro_camera_callback::deinitialized */
   retro_camera_lifetime_status_t deinitialized;

   /** @copydoc retro_camera_callback::start */
   retro_camera_start_t start;

   /** @copydoc retro_camera_callback::stop */
   retro_camera_stop_t stop;

   /**
    * Version 2. Set by the frontend.
    * @copydoc retro_camera_get_status_t
    */
   retro_camera_get_status_t get_status;

   /**
    * Version 2. Set by the frontend.
    * @copydoc retro_camera_get_frame_info_t
    */
   retro_camera_get_frame_info_t get_frame_info;
};

/** @} */

/** @defgroup GET_LOCATION_INTERFACE Location Interface
 * @{
 */

/** @copydoc retro_location_callback::set_interval */
typedef void (RETRO_CALLCONV *retro_location_set_interval_t)(unsigned interval_ms,
      unsigned interval_distance);

/** @copydoc retro_location_callback::start */
typedef bool (RETRO_CALLCONV *retro_location_start_t)(void);

/** @copydoc retro_location_callback::stop */
typedef void (RETRO_CALLCONV *retro_location_stop_t)(void);

/** @copydoc retro_location_callback::get_position */
typedef bool (RETRO_CALLCONV *retro_location_get_position_t)(double *lat, double *lon,
      double *horiz_accuracy, double *vert_accuracy);

/** Function type that reports the status of the location service. */
typedef void (RETRO_CALLCONV *retro_location_lifetime_status_t)(void);

/**
 * An interface that the core can use to access a device's location.
 *
 * @note It is the frontend's responsibility to request the necessary permissions
 * from the operating system.
 * @see RETRO_ENVIRONMENT_GET_LOCATION_INTERFACE
 */
struct retro_location_callback
{
   /**
    * Starts listening the device's location service.
    *
    * The frontend will report changes to the device's location
    * at the interval defined by \c set_interval.
    * Set by the frontend.
    *
    * @return true if location services were successfully started, false otherwise.
    * Note that this will return \c false if location services are disabled
    * or the frontend doesn't have permission to use them.
    * @note The device's location service may or may not have been enabled
    * before the core calls this function.
    */
   retro_location_start_t         start;

   /**
    * Stop listening to the device's location service.
    *
    * Set by the frontend.
    *
    * @note The location service itself may or may not
    * be turned off by this function,
    * depending on the platform and the frontend.
    * @post The core will stop receiving location service updates.
    */
   retro_location_stop_t          stop;

   /**
    * Returns the device's current coordinates.
    *
    * Set by the frontend.
    *
    * @param[out] lat Pointer to latitude, in degrees.
    * Will be set to 0 if no change has occurred since the last call.
    * Behavior is undefined if \c NULL.
    * @param[out] lon Pointer to longitude, in degrees.
    * Will be set to 0 if no change has occurred since the last call.
    * Behavior is undefined if \c NULL.
    * @param[out] horiz_accuracy Pointer to horizontal accuracy.
    * Will be set to 0 if no change has occurred since the last call.
    * Behavior is undefined if \c NULL.
    * @param[out] vert_accuracy Pointer to vertical accuracy.
    * Will be set to 0 if no change has occurred since the last call.
    * Behavior is undefined if \c NULL.
    */
   retro_location_get_position_t  get_position;

   /**
    * Sets the rate at which the location service should report updates.
    *
    * This is only a hint; the actual rate may differ.
    * Sets the interval of time and/or distance at which to update/poll
    * location-based data.
    *
    * Some platforms may only support one of the two parameters;
    * cores should provide both to ensure compatibility.
    *
    * Set by the frontend.
    *
    * @param interval_ms The desired period of time between location updates, in milliseconds.
    * @param interval_distance The desired distance between location updates, in meters.
    */
   retro_location_set_interval_t  set_interval;

   /** Called when the location service is initialized. Set by the core. Optional. */
   retro_location_lifetime_status_t initialized;

   /** Called when the location service is deinitialized. Set by the core. Optional. */
   retro_location_lifetime_status_t deinitialized;
};

/** @} */

/** @addtogroup GET_RUMBLE_INTERFACE
 * @{ */

/**
 * The type of rumble motor in a controller.
 *
 * Both motors can be controlled independently,
 * and the strong motor does not override the weak motor.
 * @see RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE
 */
enum retro_rumble_effect
{
   RETRO_RUMBLE_STRONG = 0,
   RETRO_RUMBLE_WEAK = 1,

   /** @private Defined to ensure <tt>sizeof(enum retro_rumble_effect) == sizeof(int)</tt>. Do not use. */
   RETRO_RUMBLE_DUMMY = INT_MAX
};

/**
 * Requests a rumble state change for a controller.
 * Set by the frontend.
 *
 * @param port The controller port to set the rumble state for.
 * @param effect The rumble motor to set the strength of.
 * @param strength The desired intensity of the rumble motor, ranging from \c 0 to \c 0xffff (inclusive).
 * @return \c true if the requested rumble state was honored.
 * If the controller doesn't support rumble, will return \c false.
 * @note Calling this before the first \c retro_run() may return \c false.
 * @see RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE
 */
typedef bool (RETRO_CALLCONV *retro_set_rumble_state_t)(unsigned port,
      enum retro_rumble_effect effect, uint16_t strength);

/**
 * An interface that the core can use to set the rumble state of a controller.
 * @see RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE
 */
struct retro_rumble_interface
{
   /** @copydoc retro_set_rumble_state_t */
   retro_set_rumble_state_t set_rumble_state;
};

/** @} */

/**
 * Called by the frontend to request audio samples.
 * The core should render audio within this function
 * using the callback provided by \c retro_set_audio_sample or \c retro_set_audio_sample_batch.
 *
 * @warning This function may be called by any thread,
 * therefore it must be thread-safe.
 * @see RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK
 * @see retro_audio_callback
 * @see retro_audio_sample_batch_t
 * @see retro_audio_sample_t
 */
typedef void (RETRO_CALLCONV *retro_audio_callback_t)(void);

/**
 * Called by the frontend to notify the core that it should pause or resume audio rendering.
 * The initial state of the audio driver after registering this callback is \c false (inactive).
 *
 * @param enabled \c true if the frontend's audio driver is active.
 * If so, the registered audio callback will be called regularly.
 * If not, the audio callback will not be invoked until the next time
 * the frontend calls this function with \c true.
 * @warning This function may be called by any thread,
 * therefore it must be thread-safe.
 * @note Even if no audio samples are rendered,
 * the core should continue to update its emulated platform's audio engine if necessary.
 * @see RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK
 * @see retro_audio_callback
 * @see retro_audio_callback_t
 */
typedef void (RETRO_CALLCONV *retro_audio_set_state_callback_t)(bool enabled);

/**
 * An interface that the frontend uses to request audio samples from the core.
 * @note To unregister a callback, pass a \c retro_audio_callback_t
 * with both fields set to <tt>NULL</tt>.
 * @see RETRO_ENVIRONMENT_SET_AUDIO_CALLBACK
 */
struct retro_audio_callback
{
   /** @see retro_audio_callback_t */
   retro_audio_callback_t callback;

   /** @see retro_audio_set_state_callback_t */
   retro_audio_set_state_callback_t set_state;
};

typedef int64_t retro_usec_t;

/**
 * Called right before each iteration of \c retro_run
 * if registered via <tt>RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK</tt>.
 *
 * @param usec Time since the last call to <tt>retro_run</tt>, in microseconds.
 * If the frontend is manipulating the frame time
 * (e.g. via fast-forward or slow motion),
 * this value will be the reference value initially provided to the environment call.
 * @see RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK
 * @see retro_frame_time_callback
 */
typedef void (RETRO_CALLCONV *retro_frame_time_callback_t)(retro_usec_t usec);

/**
 * @see RETRO_ENVIRONMENT_SET_FRAME_TIME_CALLBACK
 */
struct retro_frame_time_callback
{
   /**
    * Called to notify the core of the current frame time.
    * If <tt>NULL</tt>, the frontend will clear its registered callback.
    */
   retro_frame_time_callback_t callback;

   /**
    * The ideal duration of one frame, in microseconds.
    * Compute it as <tt>1000000 / fps</tt>.
    * The frontend will resolve rounding to ensure that framestepping, etc is exact.
    */
   retro_usec_t reference;
};

/** @defgroup SET_AUDIO_BUFFER_STATUS_CALLBACK Audio Buffer Occupancy
 * @{
 */

/**
 * Notifies a libretro core of how full the frontend's audio buffer is.
 * Set by the core, called by the frontend.
 * It will be called right before \c retro_run() every frame.
 *
 * @param active \c true if the frontend's audio buffer is currently in use,
 * \c false if audio is disabled in the frontend.
 * @param occupancy A value between 0 and 100 (inclusive),
 * corresponding to the frontend's audio buffer occupancy percentage.
 * @param underrun_likely \c true if the frontend expects an audio buffer underrun
 * during the next frame, which indicates that a core should attempt frame-skipping.
 */
typedef void (RETRO_CALLCONV *retro_audio_buffer_status_callback_t)(
      bool active, unsigned occupancy, bool underrun_likely);

/**
 * A callback to register with the frontend to receive audio buffer occupancy information.
 */
struct retro_audio_buffer_status_callback
{
   /** @copydoc retro_audio_buffer_status_callback_t */
   retro_audio_buffer_status_callback_t callback;
};

/** @} */

/* Pass this to retro_video_refresh_t if rendering to hardware.
 * Passing NULL to retro_video_refresh_t is still a frame dupe as normal.
 * */
#define RETRO_HW_FRAME_BUFFER_VALID ((void*)-1)

/* Invalidates the current HW context.
 * Any GL state is lost, and must not be deinitialized explicitly.
 * If explicit deinitialization is desired by the libretro core,
 * it should implement context_destroy callback.
 * If called, all GPU resources must be reinitialized.
 * Usually called when frontend reinits video driver.
 * Also called first time video driver is initialized,
 * allowing libretro core to initialize resources.
 */
typedef void (RETRO_CALLCONV *retro_hw_context_reset_t)(void);

/* Gets current framebuffer which is to be rendered to.
 * Could change every frame potentially.
 */
typedef uintptr_t (RETRO_CALLCONV *retro_hw_get_current_framebuffer_t)(void);

/* Get a symbol from HW context. */
typedef retro_proc_address_t (RETRO_CALLCONV *retro_hw_get_proc_address_t)(const char *sym);

enum retro_hw_context_type
{
   RETRO_HW_CONTEXT_NONE             = 0,
   /* OpenGL 2.x. Driver can choose to use latest compatibility context. */
   RETRO_HW_CONTEXT_OPENGL           = 1,
   /* OpenGL ES 2.0. */
   RETRO_HW_CONTEXT_OPENGLES2        = 2,
   /* Modern desktop core GL context. Use version_major/
    * version_minor fields to set GL version. */
   RETRO_HW_CONTEXT_OPENGL_CORE      = 3,
   /* OpenGL ES 3.0 */
   RETRO_HW_CONTEXT_OPENGLES3        = 4,
   /* OpenGL ES 3.1+. Set version_major/version_minor. For GLES2 and GLES3,
    * use the corresponding enums directly. */
   RETRO_HW_CONTEXT_OPENGLES_VERSION = 5,

   /* Vulkan, see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE. */
   RETRO_HW_CONTEXT_VULKAN           = 6,

   /* Direct3D11, see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE */
   RETRO_HW_CONTEXT_D3D11            = 7,

   /* Direct3D10, see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE */
   RETRO_HW_CONTEXT_D3D10            = 8,

   /* Direct3D12, see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE */
   RETRO_HW_CONTEXT_D3D12            = 9,

   /* Direct3D9, see RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE */
   RETRO_HW_CONTEXT_D3D9             = 10,

   /* PlayStation 3 RSX, see libretro_rsx.h */
   RETRO_HW_CONTEXT_RSX              = 11,

   /* Nintendo Switch deko3d/Switch 2 drako3d - see libretro_deko3d.h */
   RETRO_HW_CONTEXT_DEKO3D           = 12,

   /* Metal (macOS, iOS, tvOS), see libretro_metal.h */
   RETRO_HW_CONTEXT_METAL            = 13,

   /** Dummy value to ensure sizeof(enum retro_hw_context_type) == sizeof(int). Do not use. */
   RETRO_HW_CONTEXT_DUMMY = INT_MAX
};

struct retro_hw_render_callback
{
   /* Which API to use. Set by libretro core. */
   enum retro_hw_context_type context_type;

   /* Called when a context has been created or when it has been reset.
    * An OpenGL context is only valid after context_reset() has been called.
    *
    * When context_reset is called, OpenGL resources in the libretro
    * implementation are guaranteed to be invalid.
    *
    * It is possible that context_reset is called multiple times during an
    * application lifecycle.
    * If context_reset is called without any notification (context_destroy),
    * the OpenGL context was lost and resources should just be recreated
    * without any attempt to "free" old resources.
    */
   retro_hw_context_reset_t context_reset;

   /* Set by frontend.
    * TODO: This is rather obsolete. The frontend should not
    * be providing preallocated framebuffers. */
   retro_hw_get_current_framebuffer_t get_current_framebuffer;

   /* Set by frontend.
    * Can return all relevant functions, including glClear on Windows. */
   retro_hw_get_proc_address_t get_proc_address;

   /* Set if render buffers should have depth component attached.
    * TODO: Obsolete. */
   bool depth;

   /* Set if stencil buffers should be attached.
    * TODO: Obsolete. */
   bool stencil;

   /* If depth and stencil are true, a packed 24/8 buffer will be added.
    * Only attaching stencil is invalid and will be ignored. */

   /* Use conventional bottom-left origin convention. If false,
    * standard libretro top-left origin semantics are used.
    * TODO: Move to GL specific interface. */
   bool bottom_left_origin;

   /* Major version number for core GL context or GLES 3.1+. */
   unsigned version_major;

   /* Minor version number for core GL context or GLES 3.1+. */
   unsigned version_minor;

   /* If this is true, the frontend will go very far to avoid
    * resetting context in scenarios like toggling fullscreen, etc.
    * TODO: Obsolete? Maybe frontend should just always assume this ...
    */
   bool cache_context;

   /* The reset callback might still be called in extreme situations
    * such as if the context is lost beyond recovery.
    *
    * For optimal stability, set this to false, and allow context to be
    * reset at any time.
    */

   /* A callback to be called before the context is destroyed in a
    * controlled way by the frontend. */
   retro_hw_context_reset_t context_destroy;

   /* OpenGL resources can be deinitialized cleanly at this step.
    * context_destroy can be set to NULL, in which resources will
    * just be destroyed without any notification.
    *
    * Even when context_destroy is non-NULL, it is possible that
    * context_reset is called without any destroy notification.
    * This happens if context is lost by external factors (such as
    * notified by GL_ARB_robustness).
    *
    * In this case, the context is assumed to be already dead,
    * and the libretro implementation must not try to free any OpenGL
    * resources in the subsequent context_reset.
    */

   /* Creates a debug context. */
   bool debug_context;
};

/* Callback type passed in RETRO_ENVIRONMENT_SET_KEYBOARD_CALLBACK.
 * Called by the frontend in response to keyboard events.
 * down is set if the key is being pressed, or false if it is being released.
 * keycode is the RETROK value of the char.
 * character is the text character of the pressed key. (UTF-32).
 * key_modifiers is a set of RETROKMOD values or'ed together.
 *
 * The pressed/keycode state can be independent of the character.
 * It is also possible that multiple characters are generated from a
 * single keypress.
 * Keycode events should be treated separately from character events.
 * However, when possible, the frontend should try to synchronize these.
 * If only a character is posted, keycode should be RETROK_UNKNOWN.
 *
 * Similarly if only a keycode event is generated with no corresponding
 * character, character should be 0.
 */
typedef void (RETRO_CALLCONV *retro_keyboard_event_t)(bool down, unsigned keycode,
      uint32_t character, uint16_t key_modifiers);

struct retro_keyboard_callback
{
   retro_keyboard_event_t callback;
};

/** @defgroup SET_DISK_CONTROL_INTERFACE Disk Control
 *
 * Callbacks for inserting and removing disks from the emulated console at runtime.
 * Should be provided by cores that support doing so.
 * Cores should automate this process if possible,
 * but some cases require the player's manual input.
 *
 * The steps for swapping disk images are generally as follows:
 *
 * \li Eject the emulated console's disk drive with \c set_eject_state(true).
 * \li Insert the new disk image with \c set_image_index(index).
 * \li Close the virtual disk tray with \c set_eject_state(false).
 *
 * @{
 */

/**
 * Called by the frontend to open or close the emulated console's virtual disk tray.
 *
 * The frontend may only set the disk image index
 * while the emulated tray is opened.
 *
 * If the emulated console's disk tray is already in the state given by \c ejected,
 * then this function should return \c true without doing anything.
 * The core should return \c false if it couldn't change the disk tray's state;
 * this may happen if the console itself limits when the disk tray can be open or closed
 * (e.g. to wait for the disc to stop spinning).
 *
 * @param ejected \c true if the virtual disk tray should be "ejected",
 * \c false if it should be "closed".
 * @return \c true if the virtual disk tray's state has been set to the given state,
 * false if there was an error.
 * @see retro_get_eject_state_t
 */
typedef bool (RETRO_CALLCONV *retro_set_eject_state_t)(bool ejected);

/**
 * Gets the current ejected state of the disk drive.
 * The initial state is closed, i.e. \c false.
 *
 * @return \c true if the virtual disk tray is "ejected",
 * i.e. it's open and a disk can be inserted.
 * @see retro_set_eject_state_t
 */
typedef bool (RETRO_CALLCONV *retro_get_eject_state_t)(void);

/**
 * Gets the index of the current disk image,
 * as determined by however the frontend orders disk images
 * (such as m3u-formatted playlists or special directories).
 *
 * @return The index of the current disk image
 * (starting with 0 for the first disk),
 * or a value greater than or equal to \c get_num_images() if no disk is inserted.
 * @see retro_get_num_images_t
 */
typedef unsigned (RETRO_CALLCONV *retro_get_image_index_t)(void);

/**
 * Inserts the disk image at the given index into the emulated console's drive.
 * Can only be called while the disk tray is ejected
 * (i.e. \c retro_get_eject_state_t returns \c true).
 *
 * If the emulated disk tray is ejected
 * and already contains the disk image named by \c index,
 * then this function should do nothing and return \c true.
 *
 * @param index The index of the disk image to insert,
 * starting from 0 for the first disk.
 * A value greater than or equal to \c get_num_images()
 * represents the frontend removing the disk without inserting a new one.
 * @return \c true if the disk image was successfully set.
 * \c false if the disk tray isn't ejected or there was another error
 * inserting a new disk image.
 */
typedef bool (RETRO_CALLCONV *retro_set_image_index_t)(unsigned index);

/**
 * @return The number of disk images which are available to use.
 * These are most likely defined in a playlist file.
 */
typedef unsigned (RETRO_CALLCONV *retro_get_num_images_t)(void);

struct retro_game_info;

/**
 * Replaces the disk image at the given index with a new disk.
 *
 * Replaces the disk image associated with index.
 * Arguments to pass in info have same requirements as retro_load_game().
 * Virtual disk tray must be ejected when calling this.
 *
 * Passing \c NULL to this function indicates
 * that the frontend has removed this disk image from its internal list.
 * As a result, calls to this function can change the number of available disk indexes.
 *
 * For example, calling <tt>replace_image_index(1, NULL)</tt>
 * will remove the disk image at index 1,
 * and the disk image at index 2 (if any)
 * will be moved to the newly-available index 1.
 *
 * @param index The index of the disk image to replace.
 * @param info Details about the new disk image,
 * or \c NULL if the disk image at the given index should be discarded.
 * The semantics of each field are the same as in \c retro_load_game.
 * @return \c true if the disk image was successfully replaced
 * or removed from the playlist,
 * \c false if the tray is not ejected
 * or if there was an error.
 */
typedef bool (RETRO_CALLCONV *retro_replace_image_index_t)(unsigned index,
      const struct retro_game_info *info);

/**
 * Adds a new index to the core's internal disk list.
 * This will increment the return value from \c get_num_images() by 1.
 * This image index cannot be used until a disk image has been set
 * with \c replace_image_index.
 *
 * @return \c true if the core has added space for a new disk image
 * and is ready to receive one.
 */
typedef bool (RETRO_CALLCONV *retro_add_image_index_t)(void);

/**
 * Sets the disk image that will be inserted into the emulated disk drive
 * before \c retro_load_game is called.
 *
 * \c retro_load_game does not provide a way to ensure
 * that a particular disk image in a playlist is inserted into the console;
 * this function makes up for that.
 * Frontends should call it immediately before \c retro_load_game,
 * and the core should use the arguments
 * to validate the disk image in \c retro_load_game.
 *
 * When content is loaded, the core should verify that the
 * disk specified by \c index can be found at \c path.
 * This is to guard against auto-selecting the wrong image
 * if (for example) the user should modify an existing M3U playlist.
 * We have to let the core handle this because
 * \c set_initial_image() must be called before loading content,
 * i.e. the frontend cannot access image paths in advance
 * and thus cannot perform the error check itself.
 * If \c index is invalid (i.e. <tt>index >= get_num_images()</tt>)
 * or the disk image doesn't match the value given in \c path,
 * the core should ignore the arguments
 * and insert the disk at index 0 into the virtual disk tray.
 *
 * @warning If \c RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE is called within \c retro_load_game,
 * then this function may not be executed.
 * Set the disk control interface in \c retro_init if possible.
 *
 * @param index The index of the disk image within the playlist to set.
 * @param path The path of the disk image to set as the first.
 * The core should not load this path immediately;
 * instead, it should use it within \c retro_load_game
 * to verify that the correct disk image was loaded.
 * @return \c true if the initial disk index was set,
 * \c false if the arguments are invalid
 * or the core doesn't support this function.
 */
typedef bool (RETRO_CALLCONV *retro_set_initial_image_t)(unsigned index, const char *path);

/**
 * Returns the path of the disk image at the given index
 * on the host's file system.
 *
 * @param index The index of the disk image to get the path of.
 * @param s A buffer to store the path in.
 * @param len The size of \c s, in bytes.
 * @return \c true if the disk image's location was successfully
 * queried and copied into \c s,
 * \c false if the index is invalid
 * or the core couldn't locate the disk image.
 */
typedef bool (RETRO_CALLCONV *retro_get_image_path_t)(unsigned index, char *s, size_t len);

/**
 * Returns a friendly label for the given disk image.
 *
 * In the simplest case, this may be the disk image's file name
 * with the extension omitted.
 * For cores or games with more complex content requirements,
 * the label can be used to provide information to help the player
 * select a disk image to insert;
 * for example, a core may label different kinds of disks
 * (save data, level disk, installation disk, bonus content, etc.).
 * with names that correspond to in-game prompts,
 * so that the frontend can provide better guidance to the player.
 *
 * @param index The index of the disk image to return a label for.
 * @param s A buffer to store the resulting label in.
 * @param len The length of \c s, in bytes.
 * @return \c true if the disk image at \c index is valid
 * and a label was copied into \c s.
 */
typedef bool (RETRO_CALLCONV *retro_get_image_label_t)(unsigned index, char *s, size_t len);

/**
 * An interface that the frontend can use to exchange disks
 * within the emulated console's disk drive.
 *
 * All function pointers are required.
 *
 * @deprecated This struct is superseded by \ref retro_disk_control_ext_callback.
 * Only use this one to maintain compatibility
 * with older cores and frontends.
 *
 * @see RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE
 * @see retro_disk_control_ext_callback
 */
struct retro_disk_control_callback
{
   /** @copydoc retro_set_eject_state_t */
   retro_set_eject_state_t set_eject_state;

   /** @copydoc retro_get_eject_state_t */
   retro_get_eject_state_t get_eject_state;

   /** @copydoc retro_get_image_index_t */
   retro_get_image_index_t get_image_index;

   /** @copydoc retro_set_image_index_t */
   retro_set_image_index_t set_image_index;

   /** @copydoc retro_get_num_images_t */
   retro_get_num_images_t  get_num_images;

   /** @copydoc retro_replace_image_index_t */
   retro_replace_image_index_t replace_image_index;

   /** @copydoc retro_add_image_index_t */
   retro_add_image_index_t add_image_index;
};

/**
 * @copybrief retro_disk_control_callback
 *
 * All function pointers are required unless otherwise noted.
 *
 * @see RETRO_ENVIRONMENT_SET_DISK_CONTROL_EXT_INTERFACE
 */
struct retro_disk_control_ext_callback
{
   /** @copydoc retro_set_eject_state_t */
   retro_set_eject_state_t set_eject_state;

   /** @copydoc retro_get_eject_state_t */
   retro_get_eject_state_t get_eject_state;

   /** @copydoc retro_get_image_index_t */
   retro_get_image_index_t get_image_index;

   /** @copydoc retro_set_image_index_t */
   retro_set_image_index_t set_image_index;

   /** @copydoc retro_get_num_images_t */
   retro_get_num_images_t  get_num_images;

   /** @copydoc retro_replace_image_index_t */
   retro_replace_image_index_t replace_image_index;

   /** @copydoc retro_add_image_index_t */
   retro_add_image_index_t add_image_index;

   /** @copydoc retro_set_initial_image_t
    *
    * Optional; not called if \c NULL.
    *
    * @note The frontend will only try to record/restore the last-used disk index
    * if both \c set_initial_image and \c get_image_path are implemented.
    */
   retro_set_initial_image_t set_initial_image;

   /**
    * @copydoc retro_get_image_path_t
    *
    * Optional; not called if \c NULL.
    */
   retro_get_image_path_t get_image_path;

   /**
    * @copydoc retro_get_image_label_t
    *
    * Optional; not called if \c NULL.
    */
   retro_get_image_label_t get_image_label;
};

/** @} */

/* Definitions for RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE.
 * A core can set it if sending and receiving custom network packets
 * during a multiplayer session is desired.
 */

/* Netpacket flags for retro_netpacket_send_t */
#define RETRO_NETPACKET_UNRELIABLE  0        /* Packet to be sent unreliable, depending on network quality it might not arrive. */
#define RETRO_NETPACKET_RELIABLE    (1 << 0) /* Reliable packets are guaranteed to arrive at the target in the order they were sent. */
#define RETRO_NETPACKET_UNSEQUENCED (1 << 1) /* Packet will not be sequenced with other packets and may arrive out of order. Cannot be set on reliable packets. */
#define RETRO_NETPACKET_FLUSH_HINT  (1 << 2) /* Request the packet and any previously buffered ones to be sent immediately */

/* Broadcast client_id for retro_netpacket_send_t */
#define RETRO_NETPACKET_BROADCAST 0xFFFF

/* Used by the core to send a packet to one or all connected players.
 * A single packet sent via this interface can contain up to 64 KB of data.
 *
 * The client_id RETRO_NETPACKET_BROADCAST sends the packet as a broadcast to
 * all connected players. This is supported from the host as well as clients.
*  Otherwise, the argument indicates the player to send the packet to.
 *
 * A frontend must support sending reliable packets (RETRO_NETPACKET_RELIABLE).
 * Unreliable packets might not be supported by the frontend, but the flags can
 * still be specified. Reliable transmission will be used instead.
 *
 * Calling this with the flag RETRO_NETPACKET_FLUSH_HINT will send off the
 * packet and any previously buffered ones immediately and without blocking.
 * To only flush previously queued packets, buf or len can be passed as NULL/0.
 *
 * This function is not guaranteed to be thread-safe and must be called during
 * retro_run or any of the netpacket callbacks passed with this interface.
 */
typedef void (RETRO_CALLCONV *retro_netpacket_send_t)(int flags, const void* buf, size_t len, uint16_t client_id);

/* Optionally read any incoming packets without waiting for the end of the
 * frame. While polling, retro_netpacket_receive_t and retro_netpacket_stop_t
 * can be called. The core can perform this in a loop to do a blocking read,
 * i.e., wait for incoming data, but needs to handle stop getting called and
 * also give up after a short while to avoid freezing on a connection problem.
 * It is a good idea to manually flush outgoing packets before calling this.
 *
 * This function is not guaranteed to be thread-safe and must be called during
 * retro_run or any of the netpacket callbacks passed with this interface.
 */
typedef void (RETRO_CALLCONV *retro_netpacket_poll_receive_t)(void);

/* Called by the frontend to signify that a multiplayer session has started.
 * If client_id is 0 the local player is the host of the session and at this
 * point no other player has connected yet.
 *
 * If client_id is > 0 the local player is a client connected to a host and
 * at this point is already fully connected to the host.
 *
 * The core must store the function pointer send_fn and use it whenever it
 * wants to send a packet. Optionally poll_receive_fn can be stored and used
 * when regular receiving between frames is not enough. These function pointers
 * remain valid until the frontend calls retro_netpacket_stop_t.
 */
typedef void (RETRO_CALLCONV *retro_netpacket_start_t)(uint16_t client_id, retro_netpacket_send_t send_fn, retro_netpacket_poll_receive_t poll_receive_fn);

/* Called by the frontend when a new packet arrives which has been sent from
 * another player with retro_netpacket_send_t. The client_id argument indicates
 * who has sent the packet.
 */
typedef void (RETRO_CALLCONV *retro_netpacket_receive_t)(const void* buf, size_t len, uint16_t client_id);

/* Called by the frontend when the multiplayer session has ended.
 * Once this gets called the function pointers passed to
 * retro_netpacket_start_t will not be valid anymore.
 */
typedef void (RETRO_CALLCONV *retro_netpacket_stop_t)(void);

/* Called by the frontend every frame (between calls to retro_run while
 * updating the state of the multiplayer session.
 * This is a good place for the core to call retro_netpacket_send_t from.
 */
typedef void (RETRO_CALLCONV *retro_netpacket_poll_t)(void);

/* Called by the frontend when a new player connects to the hosted session.
 * This is only called on the host side, not for clients connected to the host.
 * If this function returns false, the newly connected player gets dropped.
 * This can be used for example to limit the number of players.
 */
typedef bool (RETRO_CALLCONV *retro_netpacket_connected_t)(uint16_t client_id);

/* Called by the frontend when a player leaves or disconnects from the hosted session.
 * This is only called on the host side, not for clients connected to the host.
 */
typedef void (RETRO_CALLCONV *retro_netpacket_disconnected_t)(uint16_t client_id);

/**
 * A callback interface for giving a core the ability to send and receive custom
 * network packets during a multiplayer session between two or more instances
 * of a libretro frontend.
 *
 * Normally during connection handshake the frontend will compare library_version
 * used by both parties and show a warning if there is a difference. When the core
 * supplies protocol_version, the frontend will check against this instead.
 *
 * @see RETRO_ENVIRONMENT_SET_NETPACKET_INTERFACE
 */
struct retro_netpacket_callback
{
   retro_netpacket_start_t        start;
   retro_netpacket_receive_t      receive;
   retro_netpacket_stop_t         stop;         /* Optional - may be NULL */
   retro_netpacket_poll_t         poll;         /* Optional - may be NULL */
   retro_netpacket_connected_t    connected;    /* Optional - may be NULL */
   retro_netpacket_disconnected_t disconnected; /* Optional - may be NULL */
   const char* protocol_version; /* Optional - if not NULL will be used instead of core version to decide if communication is compatible */
};

/** @defgroup RETRO_SAVE Save items
 * @{
 */

/** The version of the save item interface this header describes. */
#define RETRO_SAVE_INTERFACE_VERSION 1

/** Who writes an item's bytes. */
enum retro_save_storage
{
   /** The core writes one file and only describes it here. */
   RETRO_SAVE_STORAGE_CORE_FILE       = 0,

   /** The core writes a folder and only describes it here. */
   RETRO_SAVE_STORAGE_CORE_FOLDER     = 1,

   /**
    * The frontend loads and writes the item from \c segments, concatenated
    * in order, as it does for \c RETRO_MEMORY_SAVE_RAM today. Every frontend
    * that implements this interface supports this kind.
    */
   RETRO_SAVE_STORAGE_FRONTEND_BUFFER = 2,

   /**
    * The core encodes and decodes variable-length bytes through the blob
    * callbacks; the frontend owns the file I/O.
    */
   RETRO_SAVE_STORAGE_FRONTEND_BLOB   = 3,

   /** The save is written into the content file itself. */
   RETRO_SAVE_STORAGE_IN_CONTENT      = 4,

   /** A real device or another process holds the data. */
   RETRO_SAVE_STORAGE_EXTERNAL        = 5,

   /** Rebuilt on every load, or deliberately not persisted. */
   RETRO_SAVE_STORAGE_NOT_PERSISTED   = 6,

   RETRO_SAVE_STORAGE_DUMMY           = INT_MAX
};

/** Bit for a storage kind in
 * \c retro_save_frontend_interface::storage_kinds. */
#define RETRO_SAVE_STORAGE_BIT(s) ((uint64_t)1 << (s))

/** How many games an item belongs to. */
enum retro_save_scope
{
   /**
    * Not stated. A frontend describes the item, never restores it from a
    * backup, and treats it as per-game when a state loads.
    */
   RETRO_SAVE_SCOPE_UNKNOWN       = 0,

   /** One loaded content, named by \c content_index. */
   RETRO_SAVE_SCOPE_CONTENT       = 1,

   /** One game across its discs and files, named by \c game_key. */
   RETRO_SAVE_SCOPE_GAME          = 2,

   /** Every game of this core, per \c scope_key. */
   RETRO_SAVE_SCOPE_SHARED        = 3,

   /** A peripheral shared by the games that use it, per \c scope_key. */
   RETRO_SAVE_SCOPE_ACCESSORY     = 4,

   /** The emulated machine itself: firmware, NVRAM, clock, per \c scope_key. */
   RETRO_SAVE_SCOPE_CONSOLE       = 5,

   /**
    * Another game's save, named by \c game_key and \c port, written live by
    * this core (a Transfer Pak, a GBA slot). Needs
    * \c RETRO_SAVE_FEATURE_FOREIGN. Under \c RETRO_SAVE_ROOT_FRONTEND,
    * \c game_key is "path:<that content's path>" and the frontend resolves
    * it to that content's own save file, with the extension in \c path.
    */
   RETRO_SAVE_SCOPE_OTHER_CONTENT = 6,

   RETRO_SAVE_SCOPE_DUMMY         = INT_MAX
};

/** Where \c retro_save_item::path is relative to. */
enum retro_save_root
{
   /**
    * The frontend names the file as it names \c .srm today, from the content
    * at \c content_index and the extension in \c path, and reports the result
    * through \c get_path.
    */
   RETRO_SAVE_ROOT_FRONTEND     = 0,

   /** \c RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY. */
   RETRO_SAVE_ROOT_SAVE_DIR     = 1,

   /** \c RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY. */
   RETRO_SAVE_ROOT_SYSTEM_DIR   = 2,

   /** The directory of the content at \c content_index. */
   RETRO_SAVE_ROOT_CONTENT_DIR  = 3,

   /** The content file itself, for \c RETRO_SAVE_STORAGE_IN_CONTENT only;
    * \c path is ignored. A frontend writes it only to restore a copy while
    * the content is closed. */
   RETRO_SAVE_ROOT_CONTENT_FILE = 4,

   /** \c path is absolute, chosen by the core (an ini setting, for example).
    * Not for a path made from the save directory, which may be relative:
    * that is \c RETRO_SAVE_ROOT_SAVE_DIR. */
   RETRO_SAVE_ROOT_ABSOLUTE     = 5,

   RETRO_SAVE_ROOT_DUMMY        = INT_MAX
};

/** What an item holds, so a frontend can decide what to back up. */
enum retro_save_role
{
   RETRO_SAVE_ROLE_UNKNOWN    = 0,

   /** Battery saves, slots, cards. */
   RETRO_SAVE_ROLE_PROGRESS   = 1,

   /** Configuration the game or core keeps. Not backed up by default. */
   RETRO_SAVE_ROLE_SETTINGS   = 2,

   /** Progress mixed with settings, installs or caches. */
   RETRO_SAVE_ROLE_MIXED      = 3,

   RETRO_SAVE_ROLE_HISCORE    = 4,

   /** A clock. Restore it together with its \c group. */
   RETRO_SAVE_ROLE_CLOCK      = 5,

   /** An SD card or hard disk image that may hold anything. */
   RETRO_SAVE_ROLE_USER_DRIVE = 6,

   /** Never backed up. */
   RETRO_SAVE_ROLE_CACHE      = 7,

   RETRO_SAVE_ROLE_DUMMY      = INT_MAX
};

/** What loading a save state does to an item. */
enum retro_save_state_relation
{
   RETRO_SAVE_STATE_UNKNOWN          = 0,

   /** The item is not in states; a load leaves it alone. */
   RETRO_SAVE_STATE_NOT_IN_STATE     = 1,

   /** A load replaces the bytes in memory; the file follows at the next
    * write. */
   RETRO_SAVE_STATE_LOAD_OVERWRITES  = 2,

   /** A load rewrites the file during \c retro_unserialize. */
   RETRO_SAVE_STATE_LOAD_WRITES_FILE = 3,

   /** Saved in states but ignored when one is loaded. */
   RETRO_SAVE_STATE_STORED_IGNORED   = 4,

   RETRO_SAVE_STATE_DUMMY            = INT_MAX
};

/** When a core-written item reaches disk. */
enum retro_save_write_timing
{
   RETRO_SAVE_WRITE_UNKNOWN   = 0,

   /** On every game write. */
   RETRO_SAVE_WRITE_THROUGH   = 1,

   /** Some time after the last write, in host or emulated time. */
   RETRO_SAVE_WRITE_DEBOUNCED = 2,

   /** On a timer. */
   RETRO_SAVE_WRITE_PERIODIC  = 3,

   /** Only at unload; the file is stale while the game runs. */
   RETRO_SAVE_WRITE_AT_UNLOAD = 4,

   /** The frontend writes it (\c RETRO_SAVE_STORAGE_FRONTEND_*). */
   RETRO_SAVE_WRITE_FRONTEND  = 5,

   RETRO_SAVE_WRITE_DUMMY     = INT_MAX
};

/** Item flags. Negotiated: the frontend clears bits it does not understand,
 * and a core must not depend on a cleared bit. */

/** The file embeds the content (a flash image with the game in it). Never
 * exported or uploaded. */
#define RETRO_SAVE_FLAG_CONTAINS_CONTENT       ((uint64_t)1 << 0)

/** The file is a patch against the content named by \c base_hash. */
#define RETRO_SAVE_FLAG_DIFF_OF_CONTENT        ((uint64_t)1 << 1)

/** A reload takes effect only at the next \c retro_reset. */
#define RETRO_SAVE_FLAG_RELOAD_NEEDS_RESET     ((uint64_t)1 << 2)

/** The core overwrites parts of the item from its options after a load, so
 * a restore is not byte-exact. */
#define RETRO_SAVE_FLAG_CORE_REWRITES          ((uint64_t)1 << 3)

/** The authoritative copy lives elsewhere until unload; the file is stale. */
#define RETRO_SAVE_FLAG_LIVE_ELSEWHERE         ((uint64_t)1 << 4)

/** The clock inside is anchored to host time. */
#define RETRO_SAVE_FLAG_HOST_CLOCK             ((uint64_t)1 << 5)

/** Holds credentials or personal data. A frontend never uploads it. */
#define RETRO_SAVE_FLAG_SENSITIVE              ((uint64_t)1 << 6)

/** Other programs read this file directly: a frontend writes it raw, whatever
 * its save file compression. Frontend-owned items only. */
#define RETRO_SAVE_FLAG_RAW_ONLY               ((uint64_t)1 << 7)

/** The hardware shares this memory more widely than it is stored (a console
 * EEPROM stored per game). */
#define RETRO_SAVE_FLAG_HARDWARE_SHARED        ((uint64_t)1 << 8)

/** A \c RETRO_SAVE_STORAGE_FRONTEND_BUFFER file is exactly the item's size:
 * a frontend drops the bytes of a longer file past the item, after keeping a
 * copy. Without it they are written back. This preserves file-size-based
 * type detection or retires an unused tail still reported by a legacy
 * memory. */
#define RETRO_SAVE_FLAG_EXACT_SIZE             ((uint64_t)1 << 9)

/** The core writes the item while unloading (an emulated power-off, a final
 * export) and finishes those writes before \c retro_unload_game returns. A
 * frontend writes the image it takes after \c retro_unload_game returns, not
 * the one just before, and the core keeps the item's buffers and callbacks
 * working until \c retro_deinit. */
#define RETRO_SAVE_FLAG_UNLOAD_WRITES          ((uint64_t)1 << 10)

/** The blob's encoding is the core's own, compressed or not. When the user
 * picks \c RETRO_SAVE_COMPRESSION_CORE, a frontend stores the bytes
 * \c blob_save gives as they are; otherwise it treats them as any blob.
 * \c RETRO_SAVE_STORAGE_FRONTEND_BLOB only. Such an encoding never begins
 * with the bytes "#RZIPv". */
#define RETRO_SAVE_FLAG_CORE_ENCODES           ((uint64_t)1 << 11)

/** One memory block of a frontend-owned buffer. */
struct retro_save_segment
{
   void *data;
   size_t size;
};

/**
 * One save item. \c retro_save_interface::item_size is the stride only:
 * a member appended after version 1 is read only when
 * \c interface_version says it exists. Members are appended only.
 */
struct retro_save_item
{
   /** \c RETRO_SAVE_FLAG_*. */
   uint64_t flags;

   /** Stable within this core. A new meaning gets a new id. Never derived
    * from a file extension. */
   const char *id;

   /** Shown to the user. */
   const char *label;

   /** Items with the same group are restored together; may be \c NULL. */
   const char *group;

   /** Key for \c RETRO_SAVE_SCOPE_SHARED, \c _ACCESSORY and \c _CONSOLE: a
    * region, a port, a size, a BIOS name; may be \c NULL. */
   const char *scope_key;

   /**
    * The game this item belongs to when the content path does not say:
    * "<scheme>:<value>", for example "serial:SLUS-00594", "title:Doom",
    * "sha1:...". \c NULL means the content path.
    */
   const char *game_key;

   /** Under \c RETRO_SAVE_ROOT_FRONTEND, the extension without a dot ("srm").
    * Under other roots, a path relative to the root, or absolute. Ignored
    * under \c RETRO_SAVE_ROOT_CONTENT_FILE. Windows drops a trailing '.' or
    * ' ', so a frontend leaves out an item whose extension, or a part of a
    * relative path other than "." and "..", ends in one, here or in
    * \c legacy_paths. */
   const char *path;

   /**
    * \c NULL-terminated earlier names under the same root, oldest last.
    * A frontend reads the first that exists when \c path does not, the next
    * when the core refuses one, and never writes, deletes or renames them.
    * On a \c RETRO_SAVE_STORAGE_FRONTEND_BUFFER item, only names in a layout
    * that loads raw, unless \c legacy_load converts them. Never another
    * item's file. List a large file in the registration made from
    * \c retro_load_game: a later registration's files are read between two
    * frames. May be \c NULL.
    */
   const char *const *legacy_paths;

   /**
    * \c NULL-terminated patterns naming the files of a \c CORE_FOLDER item.
    * A pattern is matched against a file's path relative to the folder,
    * with '/' between directories on every platform and case ignored: '*'
    * matches any run of characters, '/' included, '?' any one character,
    * "[abc]" one of the characters listed (no ranges or negation), and a
    * backslash makes the next character literal. \c NULL or an empty list
    * means everything.
    *
    * A folder at the root directory itself (\c path "") must list its own
    * files, as that directory also holds files the core does not write:
    * other games' saves, the frontend's \c .srm, \c .rtc, savestates,
    * replays and disk index and their write temps, BIOS files. A game
    * that saves beside its data files, in a directory of its own, uses
    * \c RETRO_SAVE_ROOT_CONTENT_DIR, \c path "" and include
    * { "*.sav", NULL }. A core that owns a whole directory names a
    * subfolder instead.
    */
   const char *const *include;

   /** \c NULL-terminated patterns, as for \c include, of files a
    * \c CORE_FOLDER item leaves out; may be \c NULL. */
   const char *const *exclude;

   /**
    * Cross-core identity of the bytes. \c NULL means unknown: the frontend
    * compares no tag for the item. While the content stays loaded, a change
    * between \c RETRO_SAVE_STORAGE_FRONTEND_BUFFER and
    * \c RETRO_SAVE_STORAGE_FRONTEND_BLOB, or for a buffer another \c id at
    * another size, still counts as a changed type: the frontend keeps a copy
    * of the file first.
    * In that time an untagged item does not clear the tag its file was last
    * written under: a later tagged item at that file is compared with that
    * tag. Grammar:
    *   "<system>:<memory>[+<memory>...]"  a raw hardware layout, segments in
    *                                        the listed order ("nes:wram+n163");
    *   "<core>:<name>[+<memory>...]"        a core-private layout, memories
    *                                        appended after it.
    * Cores sharing a private layout use the same <core> name, from the core
    * family that defined the layout.
    * A tag is a prefix of itself with one or more "+<memory>" appended: a
    * frontend loads a file of either tag into an item of the other. A
    * changed layout is a new tag; a tag is reused only for exactly its own
    * layout.
    */
   const char *format;

   /** \c NULL-terminated tags this core can load into this item besides its
    * own; may be \c NULL. On a \c RETRO_SAVE_STORAGE_FRONTEND_BUFFER item,
    * only tags whose files load raw, unless \c legacy_load converts them. */
   const char *const *accepts;

   /** Content hash the patch applies to, "<algo>:<hex>", for
    * \c RETRO_SAVE_FLAG_DIFF_OF_CONTENT; else \c NULL. */
   const char *base_hash;

   /** Memory blocks written concatenated, in file order. Required for
    * \c RETRO_SAVE_STORAGE_FRONTEND_BUFFER; else \c NULL. */
   const struct retro_save_segment *segments;

   /** Upper bound of a \c RETRO_SAVE_STORAGE_FRONTEND_BLOB; 0 = unknown. */
   size_t max_size;

   /** \c enum retro_save_storage. */
   unsigned storage;

   /** \c enum retro_save_scope. */
   unsigned scope;

   /** Owning content in a multi-content session; 0 otherwise. */
   unsigned content_index;

   /** Instance of a per-port item (a Controller Pak); 0 when not per port. */
   unsigned port;

   /** \c enum retro_save_root. */
   unsigned root;

   /**
    * The legacy memory this item replaces: \c RETRO_MEMORY_SAVE_RAM,
    * \c RETRO_MEMORY_RTC, a subsystem memory type, or
    * \c RETRO_SAVE_NO_LEGACY_MEMORY. Registration retires the frontend's
    * file handling for that memory. One item per legacy memory: on the
    * first load, the old file's bytes have one place to go. 0 is
    * \c RETRO_MEMORY_SAVE_RAM: an item that replaces none sets
    * \c RETRO_SAVE_NO_LEGACY_MEMORY.
    */
   unsigned legacy_memory;

   /** The core's revision of the bytes under \c format, compared only
    * between equal tags; 0 when none. A layout change is a new tag, not a
    * revision. */
   unsigned format_version;

   /** \c enum retro_save_role. */
   unsigned role;

   /** \c enum retro_save_state_relation. */
   unsigned state_relation;

   /** \c enum retro_save_write_timing. */
   unsigned write_timing;

   unsigned num_segments;
};

/** \c retro_save_item::legacy_memory when no legacy memory is replaced. */
#define RETRO_SAVE_NO_LEGACY_MEMORY 0xffffffffu

/** Operations a frontend requests from a core. */
enum retro_save_op
{
   /** Write one consistent image of a core-written item now, with nothing
    * left in the core's own buffers or threads. */
   RETRO_SAVE_OP_FLUSH  = 0,

   /** Re-read a core-written item from disk, as a hardware re-insert would. */
   RETRO_SAVE_OP_RELOAD = 1,

   RETRO_SAVE_OP_DUMMY  = INT_MAX
};

/** Results of requests, redirects and entry transfers. */
enum retro_save_result
{
   RETRO_SAVE_RESULT_DONE        = 0,

   /** Started; poll \c get_result. */
   RETRO_SAVE_RESULT_PENDING     = 1,

   RETRO_SAVE_RESULT_FAILED      = 2,

   /** Not safe now; the core declines. */
   RETRO_SAVE_RESULT_REFUSED     = 3,

   RETRO_SAVE_RESULT_NO_SPACE    = 4,
   RETRO_SAVE_RESULT_NAME_EXISTS = 5,

   /** The entry is copy- or move-protected. */
   RETRO_SAVE_RESULT_PROTECTED   = 6,

   RETRO_SAVE_RESULT_BAD_FORMAT  = 7,
   RETRO_SAVE_RESULT_UNSUPPORTED = 8,

   RETRO_SAVE_RESULT_DUMMY       = INT_MAX
};

/** Events a core reports through \c retro_save_frontend_interface::notify. */
enum retro_save_event
{
   /** The bytes of a frontend-owned buffer changed outside a game write
    * (a state load). */
   RETRO_SAVE_EVENT_CONTENTS_CHANGED = 0,

   /** The entry list of an item is stale. */
   RETRO_SAVE_EVENT_ENTRIES_CHANGED  = 1,

   RETRO_SAVE_EVENT_DUMMY            = INT_MAX
};

/** What the frontend keeps of this instance's saves. */
enum retro_save_instance
{
   /** Loads and keeps its own saves. */
   RETRO_SAVE_INSTANCE_PRIMARY   = 0,

   /** A copy run for run-ahead. Persists nothing. */
   RETRO_SAVE_INSTANCE_SECONDARY = 1,

   /** Loads its saves as a primary does and writes none: a second
    * player's game run from the first player's saves, for example. */
   RETRO_SAVE_INSTANCE_READ_ONLY = 2,

   RETRO_SAVE_INSTANCE_DUMMY     = INT_MAX
};

/** Features negotiated in \c retro_save_frontend_interface::features. */

/** The frontend calls \c request and \c get_result. */
#define RETRO_SAVE_FEATURE_REQUESTS    ((uint64_t)1 << 0)

/** The frontend acts on \c notify. */
#define RETRO_SAVE_FEATURE_EVENTS      ((uint64_t)1 << 1)

/** The frontend uses \c retro_save_entry_interface. */
#define RETRO_SAVE_FEATURE_ENTRIES     ((uint64_t)1 << 2)

/** The frontend resolves \c RETRO_SAVE_SCOPE_OTHER_CONTENT items. */
#define RETRO_SAVE_FEATURE_FOREIGN     ((uint64_t)1 << 3)

/** The frontend hands files in an earlier layout to \c legacy_load. */
#define RETRO_SAVE_FEATURE_LEGACY_LOAD ((uint64_t)1 << 4)

/**
 * Writes the resolved path of an item into \c buf.
 * @param item Index into the most recently registered item array; inside
 * \c retro_unload_game, the one registered when it was called.
 * @return The length the full path needs, excluding the terminator; 0 if
 * the item has no path. The result is truncated when it does not fit.
 */
typedef size_t (RETRO_CALLCONV *retro_save_get_path_t)(unsigned item,
      char *buf, size_t len);

/** Reports a \c retro_save_event for an item. */
typedef void (RETRO_CALLCONV *retro_save_notify_t)(unsigned event,
      unsigned item);

/** What a frontend did about a finding of \c get_issues. */
enum retro_save_verdict
{
   /** The call was refused. */
   RETRO_SAVE_VERDICT_REFUSED  = 0,

   /** The item was left out: \c get_path returns 0 for it. */
   RETRO_SAVE_VERDICT_LEFT_OUT = 1,

   /** The field was ignored, or read as its \c UNKNOWN value. */
   RETRO_SAVE_VERDICT_IGNORED  = 2,

   RETRO_SAVE_VERDICT_DUMMY    = INT_MAX
};

/** The member of \c retro_save_interface or \c retro_save_item a finding
 * is about. */
enum retro_save_field
{
   /** The call as a whole. */
   RETRO_SAVE_FIELD_NONE              = 0,

   RETRO_SAVE_FIELD_INTERFACE_VERSION = 1,
   RETRO_SAVE_FIELD_NUM_ITEMS         = 2,
   RETRO_SAVE_FIELD_ITEM_SIZE         = 3,
   RETRO_SAVE_FIELD_ITEMS             = 4,
   RETRO_SAVE_FIELD_REQUEST           = 5,
   RETRO_SAVE_FIELD_GET_RESULT        = 6,
   RETRO_SAVE_FIELD_GET_GENERATION    = 7,
   RETRO_SAVE_FIELD_CAN_SNAPSHOT      = 8,
   RETRO_SAVE_FIELD_LOADED            = 9,
   RETRO_SAVE_FIELD_LEGACY_LOAD       = 10,
   RETRO_SAVE_FIELD_REDIRECT          = 11,
   RETRO_SAVE_FIELD_BLOB_SIZE         = 12,
   RETRO_SAVE_FIELD_BLOB_SAVE         = 13,
   RETRO_SAVE_FIELD_BLOB_LOAD         = 14,
   RETRO_SAVE_FIELD_ENTRIES           = 15,

   RETRO_SAVE_FIELD_FLAGS             = 16,
   RETRO_SAVE_FIELD_ID                = 17,
   RETRO_SAVE_FIELD_LABEL             = 18,
   RETRO_SAVE_FIELD_GROUP             = 19,
   RETRO_SAVE_FIELD_SCOPE_KEY         = 20,
   RETRO_SAVE_FIELD_GAME_KEY          = 21,
   RETRO_SAVE_FIELD_PATH              = 22,
   RETRO_SAVE_FIELD_LEGACY_PATHS      = 23,
   RETRO_SAVE_FIELD_INCLUDE           = 24,
   RETRO_SAVE_FIELD_EXCLUDE           = 25,
   RETRO_SAVE_FIELD_FORMAT            = 26,
   RETRO_SAVE_FIELD_ACCEPTS           = 27,
   RETRO_SAVE_FIELD_BASE_HASH         = 28,
   RETRO_SAVE_FIELD_SEGMENTS          = 29,
   RETRO_SAVE_FIELD_MAX_SIZE          = 30,
   RETRO_SAVE_FIELD_STORAGE           = 31,
   RETRO_SAVE_FIELD_SCOPE             = 32,
   RETRO_SAVE_FIELD_CONTENT_INDEX     = 33,
   RETRO_SAVE_FIELD_PORT              = 34,
   RETRO_SAVE_FIELD_ROOT              = 35,
   RETRO_SAVE_FIELD_LEGACY_MEMORY     = 36,
   RETRO_SAVE_FIELD_FORMAT_VERSION    = 37,
   RETRO_SAVE_FIELD_ROLE              = 38,
   RETRO_SAVE_FIELD_STATE_RELATION    = 39,
   RETRO_SAVE_FIELD_WRITE_TIMING      = 40,
   RETRO_SAVE_FIELD_NUM_SEGMENTS      = 41,

   RETRO_SAVE_FIELD_DUMMY             = INT_MAX
};

/** \c retro_save_issue::item for a finding about the call as a whole. */
#define RETRO_SAVE_ISSUE_NO_ITEM 0xffffffffu

/** One finding of a \c SET_SAVE_INTERFACE call. This struct never changes
 * size; a later version adds a new struct and callback instead. */
struct retro_save_issue
{
   /** Index into the item array, or \c RETRO_SAVE_ISSUE_NO_ITEM. */
   unsigned item;

   /** \c enum retro_save_field. */
   unsigned field;

   /** \c enum retro_save_verdict. */
   unsigned verdict;

   /** For people; differs between frontends and versions. */
   const char *text;
};

/**
 * The findings of the last \c SET_SAVE_INTERFACE call, refused or not, in
 * item order. Points \c *issues at them, valid until the next call or
 * until the content unloads, and returns how many. A finding of the
 * check at the first fill (see \c SET_SAVE_INTERFACE, Ownership) follows
 * them while the pointer stays valid: only the count grows. A frontend
 * may return 0. A call from inside \c retro_unload_game that returns
 * \c true leaves the findings as they were.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_get_issues_t)(
      const struct retro_save_issue **issues);

/** What \c retro_save_frontend_interface::compression reports. */
enum retro_save_compression
{
   /** Save files are written raw. */
   RETRO_SAVE_COMPRESSION_OFF      = 0,

   /** The frontend compresses the frontend-owned files it writes, except
    * \c RETRO_SAVE_FLAG_RAW_ONLY items. Core-written files stay raw. */
   RETRO_SAVE_COMPRESSION_STANDARD = 1,

   /** As \c _STANDARD, but blobs marked \c RETRO_SAVE_FLAG_CORE_ENCODES are
    * stored as the core encodes them, and a core may compress the files it
    * writes itself in its own format. */
   RETRO_SAVE_COMPRESSION_CORE     = 2,

   RETRO_SAVE_COMPRESSION_DUMMY    = INT_MAX
};

/**
 * Filled by the frontend. Callbacks are valid after a \c true return from
 * \c RETRO_ENVIRONMENT_GET_SAVE_FRONTEND_INTERFACE.
 */
struct retro_save_frontend_interface
{
   /** In: the version the core was built for. Out: the version the
    * frontend provides, never above the core's. */
   unsigned interface_version;

   /** Out: \c enum retro_save_instance. */
   unsigned instance;

   /** In: \c RETRO_SAVE_STORAGE_BIT of the kinds the core wants.
    * Out: the kinds supported. */
   uint64_t storage_kinds;

   /** In: the \c RETRO_SAVE_FLAG_* bits the core uses.
    * Out: those understood. */
   uint64_t item_flags;

   /** In/out: \c RETRO_SAVE_FEATURE_*. */
   uint64_t features;

   retro_save_get_path_t   get_path;
   retro_save_notify_t     notify;
   retro_save_get_issues_t get_issues;

   /** Out: \c enum retro_save_compression, the user's choice when the call
    * was made. \c RETRO_SAVE_FRONTEND_EVENT_COMPRESSION_CHANGED reports a
    * later change. */
   unsigned compression;
};

/**
 * Starts an operation. Returns \c RETRO_SAVE_RESULT_DONE, \c _PENDING,
 * \c _FAILED, \c _REFUSED or \c _UNSUPPORTED.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_request_t)(unsigned item,
      unsigned op);

/** Polls the last request of \c op on \c item. */
typedef unsigned (RETRO_CALLCONV *retro_save_get_result_t)(unsigned item,
      unsigned op);

/** A counter that changes on every write to the item, including writes
 * from the core's own threads. */
typedef uint64_t (RETRO_CALLCONV *retro_save_get_generation_t)(unsigned item);

/**
 * Whether a copy of the item taken now holds a save the game finished.
 * False while the game is partway through writing it: a card, flash or
 * EEPROM write sequence, file system changes the game has not committed,
 * or a write still running on another thread. A core that cannot see
 * where the game's writes end may return false until the item has not
 * changed for a short time, as standalone emulators wait before writing
 * a card. About one second of emulated time is a reasonable starting
 * point. After \c retro_unload_game returns, a
 * core returns true for an item with \c RETRO_SAVE_FLAG_UNLOAD_WRITES: it
 * has finished its writes to that item (see Ordering at unload).
 */
typedef bool (RETRO_CALLCONV *retro_save_can_snapshot_t)(unsigned item);

/** Called after the frontend filled a frontend-owned item, or found no file
 * to fill it from. */
typedef void (RETRO_CALLCONV *retro_save_loaded_t)(unsigned item);

/**
 * Converts a file in an earlier layout into the item: its segments for a
 * buffer, its state for a blob. The file is \c legacy_paths[index], or, when
 * \c index is \c RETRO_SAVE_LEGACY_NONE, a copy tagged \c format that the
 * frontend restores. \c format is \c NULL when the tag is not known; \c buf
 * holds the whole file and is valid during the call. Returns \c false,
 * leaving the item unchanged, when it cannot; the frontend then tries the
 * next name, if any. The frontend never writes the file it read.
 */
typedef bool (RETRO_CALLCONV *retro_save_legacy_load_t)(unsigned item,
      unsigned index, const char *format, const void *buf, size_t len);

/** \c index of a \c legacy_load call for a file not in \c legacy_paths. */
#define RETRO_SAVE_LEGACY_NONE 0xffffffffu

/**
 * Asks the core to write a core-written item at \c path (a file for
 * \c CORE_FILE, a directory for \c CORE_FOLDER) from now until
 * \c retro_unload_game. The item may be open already. The core goes on with
 * the data it has and does not read what is at \c path. May be called again
 * for an item: the latest path counts. Returns \c RETRO_SAVE_RESULT_DONE,
 * \c _REFUSED or \c _FAILED; after anything but \c _DONE the core writes
 * where it did before.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_redirect_t)(unsigned item,
      const char *path);

/** Size the next \c blob_save needs. */
typedef size_t (RETRO_CALLCONV *retro_save_blob_size_t)(unsigned item);

/** Encodes the item into \c buf, filling all \c len bytes, with the same
 * bytes for the same contents: a frontend writes when the bytes change. */
typedef bool (RETRO_CALLCONV *retro_save_blob_save_t)(unsigned item,
      void *buf, size_t len);

/** Decodes \c buf, a whole file, into the item. May refuse by returning
 * \c false, leaving the item unchanged; for a \c legacy_paths name the
 * frontend then tries the next. */
typedef bool (RETRO_CALLCONV *retro_save_blob_load_t)(unsigned item,
      const void *buf, size_t len);

struct retro_save_entry_interface;

/** Events a frontend reports through \c retro_save_interface::frontend_event.
 * A core ignores an event it does not know. */
enum retro_save_frontend_event
{
   /** The user changed the save file compression: \c value is the new
    * \c enum retro_save_compression. A core encodes the files it writes
    * from then on; files already written may stay as they are, since every
    * encoding it wrote must still load. */
   RETRO_SAVE_FRONTEND_EVENT_COMPRESSION_CHANGED = 0,

   RETRO_SAVE_FRONTEND_EVENT_DUMMY               = INT_MAX
};

/** Reports a \c retro_save_frontend_event with its value. Called on the main
 * thread between \c retro_run calls, never inside another save callback, and
 * only for a \c RETRO_SAVE_INSTANCE_PRIMARY instance. A
 * \c RETRO_ENVIRONMENT_SET_SAVE_INTERFACE call made from inside it returns
 * \c false and leaves the registered set as it is. */
typedef void (RETRO_CALLCONV *retro_save_frontend_event_t)(unsigned event,
      uint64_t value);

/**
 * Filled by the core. Optional callbacks may be \c NULL. Requests never
 * block: a long operation returns \c RETRO_SAVE_RESULT_PENDING and the
 * frontend polls \c get_result.
 */
struct retro_save_interface
{
   /** \c RETRO_SAVE_INTERFACE_VERSION: the version the core was built for. */
   unsigned interface_version;

   unsigned num_items;

   /** \c sizeof(struct retro_save_item) in the core's build; the stride of
    * \c items. */
   size_t item_size;

   const struct retro_save_item *items;

   retro_save_request_t        request;        /* Optional - may be NULL */
   retro_save_get_result_t     get_result;     /* Required with request */
   retro_save_get_generation_t get_generation; /* Optional - may be NULL */
   retro_save_can_snapshot_t   can_snapshot;   /* Optional - may be NULL */
   retro_save_loaded_t         loaded;         /* Optional - may be NULL */
   retro_save_legacy_load_t    legacy_load;    /* Optional - may be NULL */
   retro_save_redirect_t       redirect;       /* Optional - may be NULL */

   /* Required when any item is RETRO_SAVE_STORAGE_FRONTEND_BLOB. */
   retro_save_blob_size_t      blob_size;
   retro_save_blob_save_t      blob_save;
   retro_save_blob_load_t      blob_load;

   /** Entry listing for containers and folders; \c NULL when none. */
   const struct retro_save_entry_interface *entries;

   retro_save_frontend_event_t frontend_event; /* Optional - may be NULL */
};

/** What kind of save an entry is. */
enum retro_save_entry_kind
{
   RETRO_SAVE_ENTRY_KIND_UNKNOWN = 0,
   RETRO_SAVE_ENTRY_KIND_MANUAL  = 1,
   RETRO_SAVE_ENTRY_KIND_AUTO    = 2,
   RETRO_SAVE_ENTRY_KIND_QUICK   = 3,

   /** Console data every game needs; never offered for deletion. */
   RETRO_SAVE_ENTRY_KIND_SYSTEM  = 4,

   RETRO_SAVE_ENTRY_KIND_DUMMY   = INT_MAX
};

/** Whether the core could load an entry. */
enum retro_save_entry_verdict
{
   RETRO_SAVE_ENTRY_VERDICT_UNKNOWN     = 0,
   RETRO_SAVE_ENTRY_VERDICT_LOADABLE    = 1,

   /** Content or data files the entry needs are missing. */
   RETRO_SAVE_ENTRY_VERDICT_NEEDS_FILES = 2,

   /** Written by a version the core no longer reads. */
   RETRO_SAVE_ENTRY_VERDICT_TOO_OLD     = 3,

   /** Belongs to other content. */
   RETRO_SAVE_ENTRY_VERDICT_OTHER_GAME  = 4,

   RETRO_SAVE_ENTRY_VERDICT_DUMMY       = INT_MAX
};

/** The core's answer to "does this entry belong to the loaded content". */
#define RETRO_SAVE_ENTRY_CURRENT_CONTENT ((uint64_t)1 << 0)

/** Copy- or move-protected on the emulated hardware. */
#define RETRO_SAVE_ENTRY_PROTECTED       ((uint64_t)1 << 1)

/** Inserted in a slot right now. */
#define RETRO_SAVE_ENTRY_MOUNTED         ((uint64_t)1 << 2)

/**
 * One entry of a container or folder. Every member but \c handle and
 * \c num_files may be \c NULL, 0 or -1 when unknown.
 * \c retro_save_entry_interface::entry_size is the stride; a later member is
 * read only if \c interface_version has it.
 */
struct retro_save_entry
{
   /** Bytes on the container. */
   uint64_t size;

   /** \c RETRO_SAVE_ENTRY_*. */
   uint64_t flags;

   /** Unix seconds; -1 when unknown. */
   int64_t mtime;

   /** Core-owned; valid until \c RETRO_SAVE_EVENT_ENTRIES_CHANGED. */
   const char *handle;

   const char *title;
   const char *detail;

   /** "<scheme>:<value>", as \c retro_save_item::game_key. */
   const char *game_id;

   /** The save format version the entry was written with. */
   const char *version;

   /** \c enum retro_save_entry_kind. */
   unsigned kind;

   /** \c enum retro_save_entry_verdict. */
   unsigned verdict;

   /** Files one export of this entry produces; at least 1. */
   unsigned num_files;
};

/** An entry's icon, as the core renders it. This struct never changes size;
 * a later version adds a new struct and callback instead. */
struct retro_save_icon
{
   /** XRGB8888, \c frames frames stacked vertically; core-owned until the
    * next \c get_icon or \c RETRO_SAVE_EVENT_ENTRIES_CHANGED. */
   const void *pixels;

   unsigned width;
   unsigned height;

   /** At least 1. */
   unsigned frames;

   /** Milliseconds per frame; 0 when not animated. */
   unsigned frame_ms;
};

/**
 * Lists the entries of \c item. Returns a \c retro_save_result; on
 * \c RETRO_SAVE_RESULT_DONE, \c entries and \c count describe a core-owned
 * array valid until \c RETRO_SAVE_EVENT_ENTRIES_CHANGED.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_entry_list_t)(unsigned item,
      const struct retro_save_entry **entries, unsigned *count);

/** Fills \c icon for \c handle. Returns \c false when there is none. */
typedef bool (RETRO_CALLCONV *retro_save_entry_get_icon_t)(unsigned item,
      const char *handle, struct retro_save_icon *icon);

/**
 * Starts exporting \c handle in the interchange \c format ("gci",
 * "vms+vmi", "psu", ...). Returns an operation handle, or \c NULL with
 * \c *result set to \c RETRO_SAVE_RESULT_REFUSED when the entry is in
 * use, \c _UNSUPPORTED when the format is, or \c _PROTECTED when the
 * entry may not be copied.
 */
typedef void *(RETRO_CALLCONV *retro_save_export_begin_t)(unsigned item,
      const char *handle, const char *format, unsigned *result);

/**
 * Selects file \c file of the export and writes its suggested name into
 * \c name. Returns \c false past the last file.
 */
typedef bool (RETRO_CALLCONV *retro_save_export_file_t)(void *op,
      unsigned file, char *name, size_t name_len);

/**
 * Produces at most \c max_bytes of the selected file into \c buf and
 * reports how many in \c written. Returns \c RETRO_SAVE_RESULT_PENDING
 * while the file has more, \c _DONE after its last byte, else an error.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_export_step_t)(void *op,
      void *buf, size_t max_bytes, size_t *written);

/**
 * Starts importing an entry in \c format. The core picks the final name,
 * using \c name_hint if it can. Returns an operation handle, or \c NULL
 * with \c *result set to \c RETRO_SAVE_RESULT_REFUSED when the container
 * is in use, \c _UNSUPPORTED when the format is, or \c _NO_SPACE.
 */
typedef void *(RETRO_CALLCONV *retro_save_import_begin_t)(unsigned item,
      const char *format, const char *name_hint, unsigned *result);

/**
 * Starts file \c file of the import, named \c name. Returns
 * \c RETRO_SAVE_RESULT_DONE or \c _PENDING once the file is started; its
 * bytes follow through \c import_step either way. Any other result ends
 * the import.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_import_file_t)(void *op,
      unsigned file, const char *name);

/**
 * Hands \c len bytes of the current file to the core; \c len 0 (\c buf
 * may be \c NULL) says the frontend has no more. As with \c export_step,
 * \c RETRO_SAVE_RESULT_PENDING means call again: the bytes were taken and
 * the file is not complete yet. \c _DONE means the core has the whole
 * file, at the latest in answer to \c len 0. Any other result ends the
 * import.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_import_step_t)(void *op,
      const void *buf, size_t len);

/**
 * Ends a transfer. With \c commit the import is applied as one unit and a
 * typed result says why it was not; without, nothing changes. The handle is
 * freed either way.
 */
typedef unsigned (RETRO_CALLCONV *retro_save_transfer_end_t)(void *op,
      bool commit);

/** Deletes \c handle. */
typedef unsigned (RETRO_CALLCONV *retro_save_entry_remove_t)(unsigned item,
      const char *handle);

/**
 * Entry access for containers (memory cards, backup RAM), folders of slots
 * and slot-mounted libraries. Export and import run in bounded steps so a
 * frontend can pace them.
 */
struct retro_save_entry_interface
{
   /** \c RETRO_SAVE_INTERFACE_VERSION: the version the core was built for. */
   unsigned interface_version;

   /** \c sizeof(struct retro_save_entry) in the core's build. */
   size_t entry_size;

   retro_save_entry_list_t     list;
   retro_save_entry_get_icon_t get_icon;     /* Optional - may be NULL */
   retro_save_export_begin_t   export_begin; /* Optional - may be NULL */
   retro_save_export_file_t    export_file;  /* Required with export_begin */
   retro_save_export_step_t    export_step;  /* Required with export_begin */
   retro_save_import_begin_t   import_begin; /* Optional - may be NULL */
   retro_save_import_file_t    import_file;  /* Required with import_begin */
   retro_save_import_step_t    import_step;  /* Required with import_begin */
   retro_save_transfer_end_t   transfer_end; /* Required with either begin */
   retro_save_entry_remove_t   remove;       /* Optional - may be NULL */
};

/** @} */

/**
 * The pixel format used for rendering.
 * @see RETRO_ENVIRONMENT_SET_PIXEL_FORMAT
 */
enum retro_pixel_format
{
   /**
    * 0RGB1555, native endian.
    * Used as the default if \c RETRO_ENVIRONMENT_SET_PIXEL_FORMAT is not called.
    * The most significant bit must be set to 0.
    * @deprecated This format remains supported to maintain compatibility.
    * New code should use <tt>RETRO_PIXEL_FORMAT_RGB565</tt> instead.
    * @see RETRO_PIXEL_FORMAT_RGB565
    */
   RETRO_PIXEL_FORMAT_0RGB1555 = 0,

   /**
    * XRGB8888, native endian.
    * The most significant byte (the <tt>X</tt>) is ignored.
    */
   RETRO_PIXEL_FORMAT_XRGB8888 = 1,

   /**
    * RGB565, native endian.
    * This format is recommended if 16-bit pixels are desired,
    * as it is available on a variety of devices and APIs.
    */
   RETRO_PIXEL_FORMAT_RGB565   = 2,

   /**
    * XRGB2101010, native endian.
    * 32-bit packed: 2 ignored high bits followed by 10-bit R, G, B
    * (i.e. bits [29:20]=R, [19:10]=G, [9:0]=B; the top 2 bits are ignored).
    * Intended for cores that decode 10-bit-per-channel content (e.g. HDR10
    * sources) and want to pass it through without narrowing to 8 bits.
    *
    * A frontend is not required to render this natively: if the active video
    * driver does not support a 10-bit source surface, the frontend transparently
    * down-converts to XRGB8888, so a core may rely on SET_PIXEL_FORMAT accepting
    * this value but should not assume the display path is 10-bit end to end.
    */
   RETRO_PIXEL_FORMAT_XRGB2101010 = 3,

   /**
    * HDR10: PQ-encoded Rec.2020, 10 bits per channel, native endian.
    *
    * Bit layout is identical to #RETRO_PIXEL_FORMAT_XRGB2101010 -- 2 ignored
    * high bits then 10-bit R, G, B (bits [29:20]=R, [19:10]=G, [9:0]=B) --
    * but the *encoding* differs, and that is the whole point of a separate
    * value: the samples are SMPTE ST.2084 (PQ) over Rec.2020 primaries,
    * covering 0..10000 nits absolute, exactly as HDR10 video does.
    *
    * XRGB2101010 is 10-bit SDR: the frontend treats 1.0 as paper white and
    * cannot represent anything brighter, so a core has no way to make a
    * highlight exceed the SDR white level.  With this format the core
    * chooses absolute luminance per pixel, so specular highlights, muzzle
    * flashes, explosions and emissive surfaces can sit well above paper
    * white while the rest of the image stays where it was.
    *
    * A frontend that accepts this format MUST pass the samples through to an
    * HDR10 (PQ / Rec.2020) swapchain without re-encoding them: no inverse
    * tonemap, no Rec.709->Rec.2020 rotation, no paper-white scaling, since
    * the core has already applied all of it.  For scRGB output the frontend must instead decode PQ, rotate Rec.2020
    * to linear Rec.709 and scale to the platform reference white, without
    * a second creative curve. A frontend without either path must reject the format from SET_PIXEL_FORMAT rather than
    * silently down-converting -- PQ samples interpreted as SDR look badly
    * wrong, so the usual transparent narrowing is not safe here.  Cores
    * should therefore keep an SDR path and fall back when this is refused.
    *
    * Cores should query #RETRO_ENVIRONMENT_GET_HDR_METADATA to learn
    * the luminance the user considers "SDR white" and map their normal
    * output to it; content authored above that value is what produces the
    * HDR effect.
    */
   RETRO_PIXEL_FORMAT_HDR10_2101010 = 4,

   /**
    * FP16 linear scRGB with Rec.709/sRGB primaries and D65 white.
    *
    * Each pixel is four IEEE 754 binary16 samples in memory order R, G, B, A,
    * with each 16-bit sample in native byte order. Alpha is ignored; cores
    * should set it to 1.0. Each pixel occupies 8 bytes; pitch is in bytes.
    * RGB samples must be finite. Negative values and values above 1.0 are
    * valid and must not be clamped during upload or intermediate storage.
    *
    * RGB 1.0 represents 80 cd/m^2, independent of frontend paper white and
    * platform output units. There is no gamma/PQ transfer to decode. Cores
    * can use GET_HDR_METADATA paper_white_nits / 80.0 for their SDR white.
    *
    * An accepting frontend must preserve linear HDR values, converting
    * primaries, transfer and reference-white units on the GPU as required
    * by its output. Do not apply SDR expansion or a second paper-white
    * scale. Unsupported paths must reject SET_PIXEL_FORMAT; cores must
    * check its result and retain an SDR fallback. The corresponding
    * source_formats bit is RETRO_HDR_SOURCE_FORMAT_SCRGB_RGBA16F.
    */
   RETRO_PIXEL_FORMAT_SCRGB_RGBA16F = 5,

   /** 
    * @private Defined to ensure that <tt>sizeof(retro_pixel_format) == sizeof(int)</tt>.
	* Do not use.
	*/
   RETRO_PIXEL_FORMAT_UNKNOWN  = INT_MAX
};

/** @defgroup GET_SAVESTATE_CONTEXT Savestate Context
 * @{
 */

/**
 * Details about how the frontend will use savestates.
 *
 * @see RETRO_ENVIRONMENT_GET_SAVESTATE_CONTEXT
 * @see retro_serialize
 */
enum retro_savestate_context
{
   /**
    * Standard savestate written to disk.
    * May be loaded at any time,
    * even in a separate session or on another device.
    *
    * Should not contain any pointers to code or data.
    */
   RETRO_SAVESTATE_CONTEXT_NORMAL                 = 0,

   /**
    * The savestate is guaranteed to be loaded
    * within the same session, address space, and binary.
    * Will not be written to disk or sent over the network;
    * therefore, internal pointers to code or data are acceptable.
    * May still be loaded or saved at any time.
    *
    * @note This context generally implies the use of runahead or rewinding,
    * which may work by taking savestates multiple times per second.
    * Savestate code that runs in this context should be fast.
    */
   RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_INSTANCE = 1,

   /**
    * The savestate is guaranteed to be loaded
    * in the same session and by the same binary,
    * but possibly by a different address space
    * (e.g. for "second instance" runahead)
    *
    * Will not be written to disk or sent over the network,
    * but may be loaded in a different address space.
    * Therefore, the savestate <em>must not</em> contain pointers.
    */
   RETRO_SAVESTATE_CONTEXT_RUNAHEAD_SAME_BINARY   = 2,

   /**
    * The savestate will not be written to disk,
    * but no other guarantees are made.
    * The savestate will almost certainly be loaded
    * by a separate binary, device, and address space.
    *
    * This context is intended for use with frontends that support rollback netplay.
    * Serialized state should omit any data that would unnecessarily increase bandwidth usage.
    * Must not contain pointers, and integers must be saved in big-endian format.
    * @see retro_endianness.h
    * @see network_stream
    */
   RETRO_SAVESTATE_CONTEXT_ROLLBACK_NETPLAY       = 3,

   /**
    * Returned only during managed size, save and load calls, and only to a
    * core whose RETRO_ENVIRONMENT_SET_SAVESTATE_LIFETIME was accepted.
    * States stay in the same core instance and may reference its resources.
    * They are never written to disk or sent over a network.
    */
   RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED  = 4,

   /**
    * @private Defined to ensure <tt>sizeof(retro_savestate_context) == sizeof(int)</tt>.
    * Do not use.
    */
   RETRO_SAVESTATE_CONTEXT_UNKNOWN                = INT_MAX
};

/**
 * What the frontend does with the state a retro_run() produces.
 * Output is controlled separately, by RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE.
 * @see RETRO_ENVIRONMENT_GET_EXECUTION_PHASE
 */
enum retro_execution_phase
{
   /**
    * The frame is kept, and this is the first time this frame is run.
    * The frontend may still run it again later as a replay (Preemptive
    * Frames, netplay); nothing here says a frame is final.
    */
   RETRO_EXECUTION_PHASE_RETAINED    = 0,

   /**
    * A frame already run as RETRO_EXECUTION_PHASE_RETAINED, run again with
    * corrected input. Its state is kept in place of the earlier run's.
    * Effects already emitted for this frame should not be emitted again.
    */
   RETRO_EXECUTION_PHASE_REPLAY      = 1,

   /** The state this run produces is always discarded. */
   RETRO_EXECUTION_PHASE_SPECULATIVE = 2,

   /**
    * @private Defined to ensure <tt>sizeof(retro_execution_phase) == sizeof(int)</tt>.
    * Do not use.
    */
   RETRO_EXECUTION_PHASE_UNKNOWN     = INT_MAX
};

/**
 * The newest version of struct retro_savestate_lifetime. A frontend accepts
 * every version from 1 to the newest it knows; later versions only append
 * members.
 */
#define RETRO_SAVESTATE_LIFETIME_VERSION 1

/**
 * Releases a managed state.
 * @param data The state's bytes, as the core saved them.
 * @param size The size the core was asked to save.
 */
typedef void (RETRO_CALLCONV *retro_savestate_release_t)(const void *data, size_t size);

/**
 * Lifetime callbacks for states saved and loaded in
 * RETRO_SAVESTATE_CONTEXT_SAME_INSTANCE_MANAGED.
 *
 * - The callbacks run on the core thread. Release has the core's hardware
 *   context when there is one.
 * - The frontend keeps at most 16 managed states at a time.
 * - A state may be loaded any number of times, in any order, until its
 *   release. A buffer's state is released before another is saved into it.
 * - Every managed state is released before the frontend calls the core's
 *   hardware context_destroy, before retro_unload_game, and before
 *   retro_deinit. A lost device is recovered that way too: the managed
 *   states go, then context_destroy and context_reset; the emulated
 *   machine carries on.
 * - The core initializes every byte that load or release reads; unused
 *   bytes are unspecified.
 * - A refused save or load leaves the live state unchanged. The frontend
 *   may try a refused load again; otherwise it turns prediction off, and
 *   left with no kept state to go on from, it resets the core. A core that
 *   cannot continue at all calls RETRO_ENVIRONMENT_SHUTDOWN.
 */
struct retro_savestate_lifetime
{
   /** The version the core was built against: RETRO_SAVESTATE_LIFETIME_VERSION. */
   unsigned version;

   /**
    * Called once for each successful managed save, after its last use, with
    * its bytes intact. Loads do not consume a state. A failed save is never
    * released. A state the core can no longer load is still released.
    */
   retro_savestate_release_t release;
};

/** @} */

/** @defgroup SET_MESSAGE User-Visible Messages
 *
 * @{
 */

/**
 * Defines a message that the frontend will display to the user,
 * as determined by <tt>RETRO_ENVIRONMENT_SET_MESSAGE</tt>.
 *
 * @deprecated This struct is superseded by \ref retro_message_ext,
 * which provides more control over how a message is presented.
 * Only use it for compatibility with older cores and frontends.
 *
 * @see RETRO_ENVIRONMENT_SET_MESSAGE
 * @see retro_message_ext
 */
struct retro_message
{
   /**
    * Null-terminated message to be displayed.
    * If \c NULL or empty, the message will be ignored.
    */
   const char *msg;

   /** Duration to display \c msg in frames. */
   unsigned    frames;
};

/**
 * The method that the frontend will use to display a message to the player.
 * @see retro_message_ext
 */
enum retro_message_target
{
   /**
    * Indicates that the frontend should display the given message
    * using all other targets defined by \c retro_message_target at once.
    */
   RETRO_MESSAGE_TARGET_ALL = 0,

   /**
    * Indicates that the frontend should display the given message
    * using the frontend's on-screen display, if available.
    *
    * @attention If the frontend allows players to customize or disable notifications,
    * then they may not see messages sent to this target.
    */
   RETRO_MESSAGE_TARGET_OSD,

   /**
    * Indicates that the frontend should log the message
    * via its usual logging mechanism, if available.
    *
    * This is not intended to be a substitute for \c RETRO_ENVIRONMENT_SET_LOG_INTERFACE.
    * It is intended for the common use case of
    * logging a player-facing message.
    *
    * This target should not be used for messages
    * of type \c RETRO_MESSAGE_TYPE_STATUS or \c RETRO_MESSAGE_TYPE_PROGRESS,
    * as it may add unnecessary noise to a log file.
    *
    * @see RETRO_ENVIRONMENT_SET_LOG_INTERFACE
    */
   RETRO_MESSAGE_TARGET_LOG
};

/**
 * A broad category for the type of message that the frontend will display.
 *
 * Each message type has its own use case,
 * therefore the frontend should present each one differently.
 *
 * @note This is a hint that the frontend may ignore.
 * The frontend should fall back to \c RETRO_MESSAGE_TYPE_NOTIFICATION
 * for message types that it doesn't support.
 */
enum retro_message_type
{
   /**
    * A standard on-screen message.
    *
    * Suitable for a variety of use cases,
    * such as messages about errors
    * or other important events.
    *
    * Frontends that display their own messages
    * should display this type of core-generated message the same way.
    */
   RETRO_MESSAGE_TYPE_NOTIFICATION = 0,

   /**
    * An on-screen message that should be visually distinct
    * from \c RETRO_MESSAGE_TYPE_NOTIFICATION messages.
    *
    * The exact meaning of "visually distinct" is left to the frontend,
    * but this usually implies that the frontend shows the message
    * in a way that it doesn't typically use for its own notices.
    */
   RETRO_MESSAGE_TYPE_NOTIFICATION_ALT,

   /**
    * Indicates a frequently-updated status display,
    * rather than a standard notification.
    * Status messages are intended to be displayed permanently while a core is running
    * in a way that doesn't suggest user action is required.
    *
    * Here are some possible use cases for status messages:
    *
    * @li An internal framerate counter.
    * @li Debugging information.
    *     Remember to let the player disable it in the core options.
    * @li Core-specific state, such as when a microphone is active.
    *
    * The status message is displayed for the given duration,
    * unless another status message of equal or greater priority is shown.
    */
   RETRO_MESSAGE_TYPE_STATUS,

   /**
    * Denotes a message that reports the progress
    * of a long-running asynchronous task,
    * such as when a core loads large files from disk or the network.
    *
    * The frontend should display messages of this type as a progress bar
    * (or a progress spinner for indefinite tasks),
    * where \c retro_message_ext::msg is the progress bar's title
    * and \c retro_message_ext::progress sets the progress bar's length.
    *
    * This message type shouldn't be used for tasks that are expected to complete quickly.
    */
   RETRO_MESSAGE_TYPE_PROGRESS
};

/**
 * A core-provided message that the frontend will display to the player.
 *
 * @note The frontend is encouraged store these messages in a queue.
 * However, it should not empty the queue of core-submitted messages upon exit;
 * if a core exits with an error, it may want to use this API
 * to show an error message to the player.
 *
 * The frontend should maintain its own copy of the submitted message
 * and all subobjects, including strings.
 *
 * @see RETRO_ENVIRONMENT_SET_MESSAGE_EXT
 */
struct retro_message_ext
{
   /**
    * The \c NULL-terminated text of a message to show to the player.
    * Must not be \c NULL.
    *
    * @note The frontend must honor newlines in this string
    * when rendering text to \c RETRO_MESSAGE_TARGET_OSD.
    */
   const char *msg;

   /**
    * The duration that \c msg will be displayed on-screen, in milliseconds.
    *
    * Ignored for \c RETRO_MESSAGE_TARGET_LOG.
    */
   unsigned duration;

   /**
    * The relative importance of this message
    * when targeting \c RETRO_MESSAGE_TARGET_OSD.
    * Higher values indicate higher priority.
    *
    * The frontend should use this to prioritize messages
    * when it can't show all active messages at once,
    * or to remove messages from its queue if it's full.
    *
    * The relative display order of messages with the same priority
    * is left to the frontend's discretion,
    * although we suggest breaking ties
    * in favor of the most recently-submitted message.
    *
    * Frontends may handle deprioritized messages at their discretion;
    * such messages may have their \c duration altered,
    * be hidden without being delayed,
    * or even be discarded entirely.
    *
    * @note In the reference frontend (RetroArch),
    * the same priority values are used for frontend-generated notifications,
    * which are typically between 0 and 3 depending upon importance.
    *
    * Ignored for \c RETRO_MESSAGE_TARGET_LOG.
    */
   unsigned priority;

   /**
    * The severity level of this message.
    *
    * The frontend may use this to filter or customize messages
    * depending on the player's preferences.
    * Here are some ideas:
    *
    * @li Use this to prioritize errors and warnings
    *     over higher-ranking info and debug messages.
    * @li Render warnings or errors with extra visual feedback,
    *     e.g. with brighter colors or accompanying sound effects.
    *
    * @see RETRO_ENVIRONMENT_SET_LOG_INTERFACE
    */
   enum retro_log_level level;

   /**
    * The intended destination of this message.
    *
    * @see retro_message_target
    */
   enum retro_message_target target;

   /**
    * The intended semantics of this message.
    *
    * Ignored for \c RETRO_MESSAGE_TARGET_LOG.
    *
    * @see retro_message_type
    */
   enum retro_message_type type;

   /**
    * The progress of an asynchronous task.
    *
    * A value between 0 and 100 (inclusive) indicates the task's percentage,
    * and a value of -1 indicates a task of unknown completion.
    *
    * @note Since message type is a hint, a frontend may ignore progress values.
    * Where relevant, a core should include progress percentage within the message string,
    * such that the message intent remains clear when displayed
    * as a standard frontend-generated notification.
    *
    * Ignored for \c RETRO_MESSAGE_TARGET_LOG and for
    * message types other than \c RETRO_MESSAGE_TYPE_PROGRESS.
    */
   int8_t progress;
};

/** @} */

/* Describes how the libretro implementation maps a libretro input bind
 * to its internal input system through a human readable string.
 * This string can be used to better let a user configure input. */
struct retro_input_descriptor
{
   /* Associates given parameters with a description. */
   unsigned port;
   unsigned device;
   unsigned index;
   unsigned id;

   /* Human readable description for parameters.
    * The pointer must remain valid until
    * retro_unload_game() is called. */
   const char *description;
};

/**
 * Contains basic information about the core.
 *
 * @see retro_get_system_info
 * @warning All pointers are owned by the core
 * and must remain valid throughout its lifetime.
 */
struct retro_system_info
{
   /**
    * Descriptive name of the library.
    *
    * @note Should not contain any version numbers, etc.
    */
   const char *library_name;

   /**
    * Descriptive version of the core.
    */
   const char *library_version;

   /**
    * A pipe-delimited string list of file extensions that this core can load, e.g. "bin|rom|iso".
    * Typically used by a frontend for filtering or core selection.
    */
   const char *valid_extensions;

   /* Libretro cores that need to have direct access to their content
    * files, including cores which use the path of the content files to
    * determine the paths of other files, should set need_fullpath to true.
    *
    * Cores should strive for setting need_fullpath to false,
    * as it allows the frontend to perform patching, etc.
    *
    * If need_fullpath is true and retro_load_game() is called:
    *    - retro_game_info::path is guaranteed to have a valid path
    *    - retro_game_info::data and retro_game_info::size are invalid
    *
    * If need_fullpath is false and retro_load_game() is called:
    *    - retro_game_info::path may be NULL
    *    - retro_game_info::data and retro_game_info::size are guaranteed
    *      to be valid
    *
    * See also:
    *    - RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY
    *    - RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY
    */
   bool        need_fullpath;

   /* If true, the frontend is not allowed to extract any archives before
    * loading the real content.
    * Necessary for certain libretro implementations that load games
    * from zipped archives. */
   bool        block_extract;
};

/* Defines overrides which modify frontend handling of
 * specific content file types.
 * An array of retro_system_content_info_override is
 * passed to RETRO_ENVIRONMENT_SET_CONTENT_INFO_OVERRIDE
 * NOTE: In the following descriptions, references to
 *       retro_load_game() may be replaced with
 *       retro_load_game_special() */
struct retro_system_content_info_override
{
   /* A list of file extensions for which the override
    * should apply, delimited by a 'pipe' character
    * (e.g. "md|sms|gg")
    * Permitted file extensions are limited to those
    * included in retro_system_info::valid_extensions
    * and/or retro_subsystem_rom_info::valid_extensions */
   const char *extensions;

   /* Overrides the need_fullpath value set in
    * retro_system_info and/or retro_subsystem_rom_info.
    * To reiterate:
    *
    * If need_fullpath is true and retro_load_game() is called:
    *    - retro_game_info::path is guaranteed to contain a valid
    *      path to an existent file
    *    - retro_game_info::data and retro_game_info::size are invalid
    *
    * If need_fullpath is false and retro_load_game() is called:
    *    - retro_game_info::path may be NULL
    *    - retro_game_info::data and retro_game_info::size are guaranteed
    *      to be valid
    *
    * In addition:
    *
    * If need_fullpath is true and retro_load_game() is called:
    *    - retro_game_info_ext::full_path is guaranteed to contain a valid
    *      path to an existent file
    *    - retro_game_info_ext::archive_path may be NULL
    *    - retro_game_info_ext::archive_file may be NULL
    *    - retro_game_info_ext::dir is guaranteed to contain a valid path
    *      to the directory in which the content file exists
    *    - retro_game_info_ext::name is guaranteed to contain the
    *      basename of the content file, without extension
    *    - retro_game_info_ext::ext is guaranteed to contain the
    *      extension of the content file in lower case format
    *    - retro_game_info_ext::data and retro_game_info_ext::size
    *      are invalid
    *
    * If need_fullpath is false and retro_load_game() is called:
    *    - If retro_game_info_ext::file_in_archive is false:
    *       - retro_game_info_ext::full_path is guaranteed to contain
    *         a valid path to an existent file
    *       - retro_game_info_ext::archive_path may be NULL
    *       - retro_game_info_ext::archive_file may be NULL
    *       - retro_game_info_ext::dir is guaranteed to contain a
    *         valid path to the directory in which the content file exists
    *       - retro_game_info_ext::name is guaranteed to contain the
    *         basename of the content file, without extension
    *       - retro_game_info_ext::ext is guaranteed to contain the
    *         extension of the content file in lower case format
    *    - If retro_game_info_ext::file_in_archive is true:
    *       - retro_game_info_ext::full_path may be NULL
    *       - retro_game_info_ext::archive_path is guaranteed to
    *         contain a valid path to an existent compressed file
    *         inside which the content file is located
    *       - retro_game_info_ext::archive_file is guaranteed to
    *         contain a valid path to an existent content file
    *         inside the compressed file referred to by
    *         retro_game_info_ext::archive_path
    *            e.g. for a compressed file '/path/to/foo.zip'
    *            containing 'bar.sfc'
    *             > retro_game_info_ext::archive_path will be '/path/to/foo.zip'
    *             > retro_game_info_ext::archive_file will be 'bar.sfc'
    *       - retro_game_info_ext::dir is guaranteed to contain a
    *         valid path to the directory in which the compressed file
    *         (containing the content file) exists
    *       - retro_game_info_ext::name is guaranteed to contain
    *         EITHER
    *         1) the basename of the compressed file (containing
    *            the content file), without extension
    *         OR
    *         2) the basename of the content file inside the
    *            compressed file, without extension
    *         In either case, a core should consider 'name' to
    *         be the canonical name/ID of the the content file
    *       - retro_game_info_ext::ext is guaranteed to contain the
    *         extension of the content file inside the compressed file,
    *         in lower case format
    *    - retro_game_info_ext::data and retro_game_info_ext::size are
    *      guaranteed to be valid */
   bool need_fullpath;

   /* If need_fullpath is false, specifies whether the content
    * data buffer available in retro_load_game() is 'persistent'
    *
    * If persistent_data is false and retro_load_game() is called:
    *    - retro_game_info::data and retro_game_info::size
    *      are valid only until retro_load_game() returns
    *    - retro_game_info_ext::data and retro_game_info_ext::size
    *      are valid only until retro_load_game() returns
    *
    * If persistent_data is true and retro_load_game() is called:
    *    - retro_game_info::data and retro_game_info::size
    *      are valid until retro_deinit() returns
    *    - retro_game_info_ext::data and retro_game_info_ext::size
    *      are valid until retro_deinit() returns */
   bool persistent_data;
};

/* Similar to retro_game_info, but provides extended
 * information about the source content file and
 * game memory buffer status.
 * And array of retro_game_info_ext is returned by
 * RETRO_ENVIRONMENT_GET_GAME_INFO_EXT
 * NOTE: In the following descriptions, references to
 *       retro_load_game() may be replaced with
 *       retro_load_game_special() */
struct retro_game_info_ext
{
   /* - If file_in_archive is false, contains a valid
    *   path to an existent content file (UTF-8 encoded)
    * - If file_in_archive is true, may be NULL */
   const char *full_path;

   /* - If file_in_archive is false, may be NULL
    * - If file_in_archive is true, contains a valid path
    *   to an existent compressed file inside which the
    *   content file is located (UTF-8 encoded) */
   const char *archive_path;

   /* - If file_in_archive is false, may be NULL
    * - If file_in_archive is true, contain a valid path
    *   to an existent content file inside the compressed
    *   file referred to by archive_path (UTF-8 encoded)
    *      e.g. for a compressed file '/path/to/foo.zip'
    *      containing 'bar.sfc'
    *      > archive_path will be '/path/to/foo.zip'
    *      > archive_file will be 'bar.sfc' */
   const char *archive_file;

   /* - If file_in_archive is false, contains a valid path
    *   to the directory in which the content file exists
    *   (UTF-8 encoded)
    * - If file_in_archive is true, contains a valid path
    *   to the directory in which the compressed file
    *   (containing the content file) exists (UTF-8 encoded) */
   const char *dir;

   /* Contains the canonical name/ID of the content file
    * (UTF-8 encoded). Intended for use when identifying
    * 'complementary' content named after the loaded file -
    * i.e. companion data of a different format (a CD image
    * required by a ROM), texture packs, internally handled
    * save files, etc.
    * - If file_in_archive is false, contains the basename
    *   of the content file, without extension
    * - If file_in_archive is true, then string is
    *   implementation specific. A frontend may choose to
    *   set a name value of:
    *   EITHER
    *   1) the basename of the compressed file (containing
    *      the content file), without extension
    *   OR
    *   2) the basename of the content file inside the
    *      compressed file, without extension
    *   RetroArch sets the 'name' value according to (1).
    *   A frontend that supports routine loading of
    *   content from archives containing multiple unrelated
    *   content files may set the 'name' value according
    *   to (2). */
   const char *name;

   /* - If file_in_archive is false, contains the extension
    *   of the content file in lower case format
    * - If file_in_archive is true, contains the extension
    *   of the content file inside the compressed file,
    *   in lower case format */
   const char *ext;

   /* String of implementation specific meta-data. */
   const char *meta;

   /* Memory buffer of loaded game content. Will be NULL:
    * IF
    * - retro_system_info::need_fullpath is true and
    *   retro_system_content_info_override::need_fullpath
    *   is unset
    * OR
    * - retro_system_content_info_override::need_fullpath
    *   is true */
   const void *data;

   /* Size of game content memory buffer, in bytes */
   size_t size;

   /* True if loaded content file is inside a compressed
    * archive */
   bool file_in_archive;

   /* - If data is NULL, value is unset/ignored
    * - If data is non-NULL:
    *   - If persistent_data is false, data and size are
    *     valid only until retro_load_game() returns
    *   - If persistent_data is true, data and size are
    *     are valid until retro_deinit() returns */
   bool persistent_data;
};

/**
 * Parameters describing the size and shape of the video frame.
 * @see retro_system_av_info
 * @see RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO
 * @see RETRO_ENVIRONMENT_SET_GEOMETRY
 * @see retro_get_system_av_info
 */
struct retro_game_geometry
{
   /**
    * Nominal video width of game, in pixels.
    * This will typically be the emulated platform's native video width
    * (or its smallest, if the original hardware supports multiple resolutions).
    */
   unsigned base_width;

   /**
    * Nominal video height of game, in pixels.
    * This will typically be the emulated platform's native video height
    * (or its smallest, if the original hardware supports multiple resolutions).
    */
   unsigned base_height;

   /**
    * Maximum possible width of the game screen, in pixels.
    * This will typically be the emulated platform's maximum video width.
    * For cores that emulate platforms with multiple screens (such as the Nintendo DS),
    * this should assume the core's widest possible screen layout (e.g. side-by-side).
    * For cores that support upscaling the resolution,
    * this should assume the highest supported scale factor is active.
    */
   unsigned max_width;

   /**
    * Maximum possible height of the game screen, in pixels.
    * This will typically be the emulated platform's maximum video height.
    * For cores that emulate platforms with multiple screens (such as the Nintendo DS),
    * this should assume the core's tallest possible screen layout (e.g. vertical).
    * For cores that support upscaling the resolution,
    * this should assume the highest supported scale factor is active.
    */
   unsigned max_height;    /* Maximum possible height of game. */

   /**
    * Nominal aspect ratio of game.
    * If zero or less,
    * an aspect ratio of <tt>base_width / base_height</tt> is assumed.
    *
    * @note A frontend may ignore this setting.
    */
   float    aspect_ratio;
};

/**
 * Parameters describing the timing of the video and audio.
 * @see retro_system_av_info
 * @see RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO
 * @see retro_get_system_av_info
 */
struct retro_system_timing
{
   /** Video output refresh rate, in frames per second. */
   double fps;

   /** The audio output sample rate, in Hz. */
   double sample_rate;
};

/**
 * Configures how the core's audio and video should be updated.
 * @see RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO
 * @see retro_get_system_av_info
 */
struct retro_system_av_info
{
   /** Parameters describing the size and shape of the video frame. */
   struct retro_game_geometry geometry;

   /** Parameters describing the timing of the video and audio. */
   struct retro_system_timing timing;
};

/** @defgroup SET_CORE_OPTIONS Core Options
 *  @{
 */

/**
 * Represents \ref RETRO_ENVIRONMENT_GET_VARIABLE "a core option query".
 *
 * @note In \ref RETRO_ENVIRONMENT_SET_VARIABLES
 * (which is a deprecated API),
 * this \c struct serves as an option definition.
 *
 * @see RETRO_ENVIRONMENT_GET_VARIABLE
 */
struct retro_variable
{
   /**
    * A unique key identifying this option.
    *
    * Should be a key for an option that was previously defined
    * with \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2 or similar.
    *
    * Should be prefixed with the core's name
    * to minimize the risk of collisions with another core's options,
    * as frontends are not required to use a namespacing scheme for storing options.
    * For example, a core named "foo" might define an option named "foo_option".
    *
    * @note In \ref RETRO_ENVIRONMENT_SET_VARIABLES
    * (which is a deprecated API),
    * this field is used to define an option
    * named by this key.
    */
   const char *key;

   /**
    * Value to be obtained.
    *
    * Set by the frontend to \c NULL if
    * the option named by \ref key does not exist.
    *
    * @note In \ref RETRO_ENVIRONMENT_SET_VARIABLES
    * (which is a deprecated API),
    * this field is set by the core to define the possible values
    * for an option named by \ref key.
    * When used this way, it must be formatted as follows:
    * @li The text before the first ';' is the option's human-readable title.
    * @li A single space follows the ';'.
    * @li The rest of the string is a '|'-delimited list of possible values,
    * with the first one being the default.
    */
   const char *value;
};

/**
 * An argument that's used to show or hide a core option in the frontend.
 *
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY
 */
struct retro_core_option_display
{
   /**
    * The key for a core option that was defined with \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2,
    * \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL,
    * or their legacy equivalents.
    */
   const char *key;

   /**
    * Whether the option named by \c key
    * should be displayed to the player in the frontend's core options menu.
    *
    * @note This value is a hint, \em not a requirement;
    * the frontend is free to ignore this field.
    */
   bool visible;
};

/**
 * The maximum number of choices that can be defined for a given core option.
 *
 * This limit was chosen as a compromise between
 * a core's flexibility and a streamlined user experience.
 *
 * @note A guiding principle of libretro's API design is that
 * all common interactions (gameplay, menu navigation, etc.)
 * should be possible without a keyboard.
 *
 * If you need more than 128 choices for a core option,
 * consider simplifying your option structure.
 * Here are some ideas:
 *
 * \li If a core option represents a numeric value,
 *     consider reducing the option's granularity
 *     (e.g. define time limits in increments of 5 seconds instead of 1 second).
 *     Providing a fixed set of values based on experimentation
 *     is also a good idea.
 * \li If a core option represents a dynamically-built list of files,
 *     consider leaving out files that won't be useful.
 *     For example, if a core allows the player to choose a specific BIOS file,
 *     it can omit files of the wrong length or without a valid header.
 *
 * @see retro_core_option_definition
 * @see retro_core_option_v2_definition
 */
#define RETRO_NUM_CORE_OPTION_VALUES_MAX 128

/**
 * A descriptor for a particular choice within a core option.
 *
 * @note All option values are represented as strings.
 * If you need to represent any other type,
 * parse the string in \ref value.
 *
 * @see retro_core_option_v2_category
 */
struct retro_core_option_value
{
   /**
    * The option value that the frontend will serialize.
    *
    * Must not be \c NULL or empty.
    * No other hard limits are placed on this value's contents,
    * but here are some suggestions:
    *
    * \li If the value represents a number,
    *     don't include any non-digit characters (units, separators, etc.).
    *     Instead, include that information in \c label.
    *     This will simplify parsing.
    * \li If the value represents a file path,
    *     store it as a relative path with respect to one of the common libretro directories
    *     (e.g. \ref RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY "the system directory"
    *     or \ref RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY "the save directory"),
    *     and use forward slashes (\c "/") as directory separators.
    *     This will simplify cloud storage if supported by the frontend,
    *     as the same file may be used on multiple devices.
    */
   const char *value;

   /**
    * Human-readable name for \c value that the frontend should show to players.
    *
    * May be \c NULL, in which case the frontend
    * should display \c value itself.
    *
    * Here are some guidelines for writing a good label:
    *
    * \li Make the option labels obvious
    *     so that they don't need to be explained in the description.
    * \li Keep labels short, and don't use unnecessary words.
    *     For example, "OpenGL" is a better label than "OpenGL Mode".
    * \li If the option represents a number,
    *     consider adding units, separators, or other punctuation
    *     into the label itself.
    *     For example, "5 seconds" is a better label than "5".
    * \li If the option represents a number, use intuitive units
    *     that don't take a lot of digits to express.
    *     For example, prefer "1 minute" over "60 seconds" or "60,000 milliseconds".
    */
   const char *label;
};

/**
 * @copybrief retro_core_option_v2_definition
 *
 * @deprecated Use \ref retro_core_option_v2_definition instead,
 * as it supports categorizing options into groups.
 * Only use this \c struct to support older frontends or cores.
 *
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL
 */
struct retro_core_option_definition
{
   /** @copydoc retro_core_option_v2_definition::key */
   const char *key;

   /** @copydoc retro_core_option_v2_definition::desc */
   const char *desc;

   /** @copydoc retro_core_option_v2_definition::info */
   const char *info;

   /** @copydoc retro_core_option_v2_definition::values */
   struct retro_core_option_value values[RETRO_NUM_CORE_OPTION_VALUES_MAX];

   /** @copydoc retro_core_option_v2_definition::default_value */
   const char *default_value;
};

#ifdef __PS3__
#undef local
#endif

/**
 * A variant of \ref retro_core_options that supports internationalization.
 *
 * @deprecated Use \ref retro_core_options_v2_intl instead,
 * as it supports categorizing options into groups.
 * Only use this \c struct to support older frontends or cores.
 *
 * @see retro_core_options
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_INTL
 * @see RETRO_ENVIRONMENT_GET_LANGUAGE
 * @see retro_language
 */
struct retro_core_options_intl
{
   /** @copydoc retro_core_options_v2_intl::us */
   struct retro_core_option_definition *us;

   /** @copydoc retro_core_options_v2_intl::local */
   struct retro_core_option_definition *local;
};

/**
 * A descriptor for a group of related core options.
 *
 * Here's an example category:
 *
 * @code
 * {
 *     "cpu",
 *     "CPU Emulation",
 *     "Settings for CPU quirks."
 * }
 * @endcode
 *
 * @see retro_core_options_v2
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL
 */
struct retro_core_option_v2_category
{
   /**
    * A string that uniquely identifies this category within the core's options.
    * Any \c retro_core_option_v2_definition whose \c category_key matches this
    * is considered to be within this category.
    * Different cores may use the same category keys,
    * so namespacing them is not necessary.
    * Valid characters are <tt>[a-zA-Z0-9_-]</tt>.
    *
    * Frontends should use this category to organize core options,
    * but may customize this category's presentation in other ways.
    * For example, a frontend may use common keys like "audio" or "gfx"
    * to select an appropriate icon in its UI.
    *
    * Required; must not be \c NULL.
    */
   const char *key;

   /**
    * A brief human-readable name for this category,
    * intended for the frontend to display to the player.
    * This should be a name that's concise and descriptive, such as "Audio" or "Video".
    *
    * Required; must not be \c NULL.
    */
   const char *desc;

   /**
    * A human-readable description for this category,
    * intended for the frontend to display to the player
    * as secondary help text (e.g. a sublabel or a tooltip).
    * Optional; may be \c NULL or an empty string.
    */
   const char *info;
};

/**
 * A descriptor for a particular core option and the values it may take.
 *
 * Supports categorizing options into groups,
 * so as not to overwhelm the player.
 *
 * @see retro_core_option_v2_category
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL
 */
struct retro_core_option_v2_definition
{
   /**
    * A unique identifier for this option that cores may use
    * \ref RETRO_ENVIRONMENT_GET_VARIABLE "to query its value from the frontend".
    * Must be unique within this core.
    *
    * Should be unique globally;
    * the recommended method for doing so
    * is to prefix each option with the core's name.
    * For example, an option that controls the resolution for a core named "foo"
    * should be named \c "foo_resolution".
    *
    * Valid key characters are in the set <tt>[a-zA-Z0-9_-]</tt>.
    */
   const char *key;

   /**
    * A human-readable name for this option,
    * intended to be displayed by frontends that don't support
    * categorizing core options.
    *
    * Required; must not be \c NULL or empty.
    */
   const char *desc;

   /**
    * A human-readable name for this option,
    * intended to be displayed by frontends that support
    * categorizing core options.
    *
    * This version may be slightly more concise than \ref desc,
    * as it can rely on the structure of the options menu.
    * For example, "Interface" is a good \c desc_categorized,
    * as it can be displayed as a sublabel for a "Network" category.
    * For \c desc, "Network Interface" would be more suitable.
    *
    * Optional; if this field or \c category_key is empty or \c NULL,
    * \c desc will be used instead.
    */
   const char *desc_categorized;

   /**
    * A human-readable description of this option and its effects,
    * intended to be displayed by frontends that don't support
    * categorizing core options.
    *
    * @details Intended to be displayed as secondary help text,
    * such as a tooltip or a sublabel.
    *
    * Here are some suggestions for writing a good description:
    *
    * \li Avoid technical jargon unless this option is meant for advanced users.
    *     If unavoidable, suggest one of the default options for those unsure.
    * \li Don't repeat the option name in the description;
    *     instead, describe what the option name means.
    * \li If an option requires a core restart or game reset to take effect,
    *     be sure to say so.
    * \li Try to make the option labels obvious
    *     so that they don't need to be explained in the description.
    *
    * Optional; may be \c NULL.
    */
   const char *info;

   /**
    * @brief A human-readable description of this option and its effects,
    * intended to be displayed by frontends that support
    * categorizing core options.
    *
    * This version is provided to accommodate descriptions
    * that reference other options by name,
    * as options may have different user-facing names
    * depending on whether the frontend supports categorization.
    *
    * @copydetails info
    *
    * If empty or \c NULL, \c info will be used instead.
    * Will be ignored if \c category_key is empty or \c NULL.
    */
   const char *info_categorized;

   /**
    * The key of the category that this option belongs to.
    *
    * Optional; if equal to \ref retro_core_option_v2_category::key "a defined category",
    * then this option shall be displayed by the frontend
    * next to other options in this same category,
    * assuming it supports doing so.
    * Option categories are intended to be displayed in a submenu,
    * but this isn't a hard requirement.
    *
    * If \c NULL, empty, or not equal to a defined category,
    * then this option is considered uncategorized
    * and the frontend shall display it outside of any category
    * (most likely at a top-level menu).
    *
    * @see retro_core_option_v2_category
    */
   const char *category_key;

   /**
    * One or more possible values for this option,
    * up to the limit of \ref RETRO_NUM_CORE_OPTION_VALUES_MAX.
    *
    * Terminated by a \c { NULL, NULL } element,
    * although frontends should work even if all elements are used.
    */
   struct retro_core_option_value values[RETRO_NUM_CORE_OPTION_VALUES_MAX];

   /**
    * The default value for this core option.
    * Used if it hasn't been set, e.g. for new cores.
    * Must equal one of the \ref value members in the \c values array,
    * or else this option will be ignored.
    */
   const char *default_value;
};

/**
 * A set of core option descriptors and the categories that group them,
 * suitable for enabling a core to be customized.
 *
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2
 */
struct retro_core_options_v2
{
   /**
    * An array of \ref retro_core_option_v2_category "option categories",
    * terminated by a zeroed-out category \c struct.
    *
    * Will be ignored if the frontend doesn't support core option categories.
    *
    * If \c NULL or ignored, all options will be treated as uncategorized.
    * This most likely means that a frontend will display them at a top-level menu
    * without any kind of hierarchy or grouping.
    */
   struct retro_core_option_v2_category *categories;

   /**
    * An array of \ref retro_core_option_v2_definition "core option descriptors",
    * terminated by a zeroed-out definition \c struct.
    *
    * Required; must not be \c NULL.
    */
   struct retro_core_option_v2_definition *definitions;
};

/**
 * A variant of \ref retro_core_options_v2 that supports internationalization.
 *
 * @see retro_core_options_v2
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL
 * @see RETRO_ENVIRONMENT_GET_LANGUAGE
 * @see retro_language
 */
struct retro_core_options_v2_intl
{
   /**
    * Pointer to a core options set
    * whose text is written in American English.
    *
    * This may be passed to \c RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2 as-is
    * if not using \c RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2_INTL.
    *
    * Required; must not be \c NULL.
    */
   struct retro_core_options_v2 *us;

   /**
    * Pointer to a core options set
    * whose text is written in one of libretro's \ref retro_language "supported languages",
    * most likely the one returned by \ref RETRO_ENVIRONMENT_GET_LANGUAGE.
    *
    * Structure is the same, but usage is slightly different:
    *
    * \li All text (except for keys and option values)
    *     should be written in whichever language
    *     is returned by \c RETRO_ENVIRONMENT_GET_LANGUAGE.
    * \li All fields besides keys and option values may be \c NULL,
    *     in which case the corresponding string in \c us
    *     is used instead.
    * \li All \ref retro_core_option_v2_definition::default_value "default option values"
    *     are taken from \c us.
    *     The defaults in this field are ignored.
    *
    * May be \c NULL, in which case \c us is used instead.
    */
   struct retro_core_options_v2 *local;
};

/**
 * Called by the frontend to determine if any core option's visibility has changed.
 *
 * Each time a frontend sets a core option,
 * it should call this function to see if
 * any core option should be made visible or invisible.
 *
 * May also be called after \ref retro_load_game "loading a game",
 * to determine what the initial visibility of each option should be.
 *
 * Within this function, the core must update the visibility
 * of any dynamically-hidden options
 * using \ref RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY.
 *
 * @note All core options are visible by default,
 * even during this function's first call.
 *
 * @return \c true if any core option's visibility was adjusted
 * since the last call to this function.
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY
 * @see retro_core_option_display
 */
typedef bool (RETRO_CALLCONV *retro_core_options_update_display_callback_t)(void);

/**
 * Callback registered by the core for the frontend to use
 * when setting the visibility of each core option.
 *
 * @see RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY
 * @see retro_core_option_display
 */
struct retro_core_options_update_display_callback
{
   /**
    * @copydoc retro_core_options_update_display_callback_t
    *
    * Set by the core.
    */
   retro_core_options_update_display_callback_t callback;
};

/** @} */

struct retro_game_info
{
   const char *path;       /* Path to game, UTF-8 encoded.
                            * Sometimes used as a reference for building other paths.
                            * May be NULL if game was loaded from stdin or similar,
                            * but in this case some cores will be unable to load `data`.
                            * So, it is preferable to fabricate something here instead
                            * of passing NULL, which will help more cores to succeed.
                            * retro_system_info::need_fullpath requires
                            * that this path is valid. */
   const void *data;       /* Memory buffer of loaded game. Will be NULL
                            * if need_fullpath was set. */
   size_t      size;       /* Size of memory buffer. */
   const char *meta;       /* String of implementation specific meta-data. */
};

/** @defgroup GET_CURRENT_SOFTWARE_FRAMEBUFFER Frontend-Owned Framebuffers
 * @{
 */

/** @defgroup RETRO_MEMORY_ACCESS Framebuffer Memory Access Types
 * @{
 */

/** Indicates that core will write to the framebuffer returned by the frontend. */
#define RETRO_MEMORY_ACCESS_WRITE (1 << 0)

/** Indicates that the core will read from the framebuffer returned by the frontend. */
#define RETRO_MEMORY_ACCESS_READ (1 << 1)

/** @} */

/** @defgroup RETRO_MEMORY_TYPE Framebuffer Memory Types
 * @{
 */

/**
 * Indicates that the returned framebuffer's memory is cached.
 * If not set, random access to the buffer may be very slow.
 */
#define RETRO_MEMORY_TYPE_CACHED (1 << 0)

/** @} */

/**
 * A frame buffer owned by the frontend that a core may use for rendering.
 *
 * @see GET_CURRENT_SOFTWARE_FRAMEBUFFER
 * @see retro_video_refresh_t
 */
struct retro_framebuffer
{
   /**
    * Pointer to the beginning of the framebuffer provided by the frontend.
    * The initial contents of this buffer are unspecified,
    * as is the means used to map the memory;
    * this may be defined in software,
    * or it may be GPU memory mapped to RAM.
    *
    * If the framebuffer is used,
    * this pointer must be passed to \c retro_video_refresh_t as-is.
    * It is undefined behavior to pass an offset to this pointer.
    *
    * @warning This pointer is only guaranteed to be valid
    * for the duration of the same \c retro_run iteration
    * \ref GET_CURRENT_SOFTWARE_FRAMEBUFFER "that requested the framebuffer".
    * Reuse of this pointer is undefined.
    */
   void *data;

   /**
    * The width of the framebuffer given in \c data, in pixels.
    * Set by the core.
    *
    * @warning If the framebuffer is used,
    * this value must be passed to \c retro_video_refresh_t as-is.
    * It is undefined behavior to try to render \c data with any other width.
    */
   unsigned width;

   /**
    * The height of the framebuffer given in \c data, in pixels.
    * Set by the core.
    *
    * @warning If the framebuffer is used,
    * this value must be passed to \c retro_video_refresh_t as-is.
    * It is undefined behavior to try to render \c data with any other height.
    */
   unsigned height;

   /**
    * The distance between the start of one scanline and the beginning of the next, in bytes.
    * In practice this is usually equal to \c width times the pixel size,
    * but that's not guaranteed.
    * Sometimes called the "stride".
    *
    * @setby{frontend}
    * @warning If the framebuffer is used,
    * this value must be passed to \c retro_video_refresh_t as-is.
    * It is undefined to try to render \c data with any other pitch.
    */
   size_t pitch;

   /**
    * The pixel format of the returned framebuffer.
    * May be different than the format specified by the core in \c RETRO_ENVIRONMENT_SET_PIXEL_FORMAT,
    * e.g. due to conversions.
    * Set by the frontend.
    *
    * @see RETRO_ENVIRONMENT_SET_PIXEL_FORMAT
    */
   enum retro_pixel_format format;

   /**
    * One or more \ref RETRO_MEMORY_ACCESS "memory access flags"
    * that specify how the core will access the memory in \c data.
    *
    * @setby{core}
    */
   unsigned access_flags;

   /**
    * Zero or more \ref RETRO_MEMORY_TYPE "memory type flags"
    * that describe how the framebuffer's memory has been mapped.
    *
    * @setby{frontend}
    */
   unsigned memory_flags;
};

/** @} */

/** @defgroup SET_FASTFORWARDING_OVERRIDE Fast-Forward Override
 * @{
 */

/**
 * Parameters that govern when and how the core takes control
 * of fast-forwarding mode.
 */
struct retro_fastforwarding_override
{
   /**
    * The factor by which the core will be sped up
    * when \c fastforward is \c true.
    * This value is used as follows:
    *
    * @li A value greater than 1.0 will run the core at
    *     the specified multiple of normal speed.
    *     For example, a value of 5.0
    *     combined with a normal target rate of 60 FPS
    *     will result in a target rate of 300 FPS.
    *     The actual rate may be lower if the host's hardware can't keep up.
    * @li A value of 1.0 will run the core at normal speed.
    * @li A value between 0.0 (inclusive) and 1.0 (exclusive)
    *     will run the core as fast as the host system can manage.
    * @li A negative value will let the frontend choose a factor.
    * @li An infinite value or \c NaN results in undefined behavior.
    *
    * @attention Setting this value to less than 1.0 will \em not
    * slow down the core.
    */
   float ratio;

   /**
    * If \c true, the frontend should activate fast-forwarding
    * until this field is set to \c false or the core is unloaded.
    */
   bool fastforward;

   /**
    * If \c true, the frontend should display an on-screen notification or icon
    * while \c fastforward is \c true (where supported).
    * Otherwise, the frontend should not display any such notification.
    */
   bool notification;

   /**
    * If \c true, the core has exclusive control
    * over enabling and disabling fast-forwarding
    * via the \c fastforward field.
    * The frontend will not be able to start or stop fast-forwarding
    * until this field is set to \c false or the core is unloaded.
    */
   bool inhibit_toggle;
};

/** @} */

/**
 * During normal operation.
 *
 * @note Rate will be equal to the core's internal FPS.
 */
#define RETRO_THROTTLE_NONE              0

/**
 * While paused or stepping single frames.
 *
 * @note Rate will be 0.
 */
#define RETRO_THROTTLE_FRAME_STEPPING    1

/**
 * During fast forwarding.
 *
 * @note Rate will be 0 if not specifically limited to a maximum speed.
 */
#define RETRO_THROTTLE_FAST_FORWARD      2

/**
 * During slow motion.
 *
 * @note Rate will be less than the core's internal FPS.
 */
#define RETRO_THROTTLE_SLOW_MOTION       3

/**
 * While rewinding recorded save states.
 *
 * @note Rate can vary depending on the rewind speed or be 0 if the frontend
 * is not aiming for a specific rate.
 */
#define RETRO_THROTTLE_REWINDING         4

/**
 * While vsync is active in the video driver, and the target refresh rate is lower than the core's internal FPS.
 *
 * @note Rate is the target refresh rate.
 */
#define RETRO_THROTTLE_VSYNC             5

/**
 * When the frontend does not throttle in any way.
 *
 * @note Rate will be 0. An example could be if no vsync or audio output is active.
 */
#define RETRO_THROTTLE_UNBLOCKED         6

/**
 * Details about the actual rate an implementation is calling \c retro_run() at.
 *
 * @see RETRO_ENVIRONMENT_GET_THROTTLE_STATE
 */
struct retro_throttle_state
{
   /**
    * The current throttling mode.
    *
    * @note Should be one of the \c RETRO_THROTTLE_* values.
    * @see RETRO_THROTTLE_NONE
    * @see RETRO_THROTTLE_FRAME_STEPPING
    * @see RETRO_THROTTLE_FAST_FORWARD
    * @see RETRO_THROTTLE_SLOW_MOTION
    * @see RETRO_THROTTLE_REWINDING
    * @see RETRO_THROTTLE_VSYNC
    * @see RETRO_THROTTLE_UNBLOCKED
    */
   unsigned mode;

   /**
    * How many times per second the frontend aims to call retro_run.
    *
    * @note Depending on the mode, it can be 0 if there is no known fixed rate.
    * This won't be accurate if the total processing time of the core and
    * the frontend is longer than what is available for one frame.
    */
   float rate;
};

/** @defgroup GET_MICROPHONE_INTERFACE Microphone Interface
 * @{
 */

/**
 * Opaque handle to a microphone that's been opened for use.
 * The underlying object is accessed or created with \c retro_microphone_interface_t.
 */
typedef struct retro_microphone retro_microphone_t;

/**
 * Parameters for configuring a microphone.
 * Some of these might not be honored,
 * depending on the available hardware and driver configuration.
 */
typedef struct retro_microphone_params
{
   /**
    * The desired sample rate of the microphone's input, in Hz.
    * The microphone's input will be resampled,
    * so cores can ask for whichever frequency they need.
    *
    * If zero, some reasonable default will be provided by the frontend
    * (usually from its config file).
    *
    * @see retro_get_mic_rate_t
    */
   unsigned rate;
} retro_microphone_params_t;

/**
 * @copydoc retro_microphone_interface::open_mic
 */
typedef retro_microphone_t *(RETRO_CALLCONV *retro_open_mic_t)(const retro_microphone_params_t *params);

/**
 * @copydoc retro_microphone_interface::close_mic
 */
typedef void (RETRO_CALLCONV *retro_close_mic_t)(retro_microphone_t *microphone);

/**
 * @copydoc retro_microphone_interface::get_params
 */
typedef bool (RETRO_CALLCONV *retro_get_mic_params_t)(const retro_microphone_t *microphone, retro_microphone_params_t *params);

/**
 * @copydoc retro_microphone_interface::set_mic_state
 */
typedef bool (RETRO_CALLCONV *retro_set_mic_state_t)(retro_microphone_t *microphone, bool state);

/**
 * @copydoc retro_microphone_interface::get_mic_state
 */
typedef bool (RETRO_CALLCONV *retro_get_mic_state_t)(const retro_microphone_t *microphone);

/**
 * @copydoc retro_microphone_interface::read_mic
 */
typedef int (RETRO_CALLCONV *retro_read_mic_t)(retro_microphone_t *microphone, int16_t* samples, size_t num_samples);

/**
 * @copydoc retro_microphone_interface::get_mic_status
 */
typedef enum retro_capture_status (RETRO_CALLCONV *retro_get_mic_status_t)(const retro_microphone_t *microphone);

/**
 * The current version of the microphone interface.
 * Will be incremented whenever \c retro_microphone_interface or \c retro_microphone_params_t
 * receive new fields.
 *
 * Frontends using cores built against older mic interface versions
 * should not access fields introduced in newer versions.
 */
#define RETRO_MICROPHONE_INTERFACE_VERSION 1

/**
 * Version 2 of the microphone interface: \c get_mic_status, and the
 * interface given even when the frontend will not capture, so the core can
 * learn why.
 *
 * A core asks for it by setting \c interface_version to this. A frontend
 * that only knows version 1 refuses that request; the core can ask again
 * with #RETRO_MICROPHONE_INTERFACE_VERSION. A frontend answering a
 * version 1 request writes no field past \c read_mic, so a core built
 * against an older header, whose struct ends there, is never written past.
 * \c RETRO_MICROPHONE_INTERFACE_VERSION stays 1, so that a core rebuilt
 * against this header keeps asking for what it asked for before.
 */
#define RETRO_MICROPHONE_INTERFACE_VERSION_2 2

/**
 * An interface for querying the microphone and accessing data read from it.
 *
 * @see RETRO_ENVIRONMENT_GET_MICROPHONE_INTERFACE
 */
struct retro_microphone_interface
{
   /**
    * The version of this microphone interface.
    * Set by the core to request a particular version,
    * and set by the frontend to indicate the returned version.
    * 0 indicates that the interface is invalid or uninitialized.
    */
   unsigned interface_version;

   /**
    * Initializes a new microphone.
    * Assuming that microphone support is enabled and provided by the frontend,
    * cores may call this function whenever necessary.
    * A microphone could be opened throughout a core's lifetime,
    * or it could wait until a microphone is plugged in to the emulated device.
    *
    * The returned handle will be valid until it's freed,
    * even if the audio driver is reinitialized.
    *
    * This function is not guaranteed to be thread-safe.
    *
    * @param[in] args Parameters used to create the microphone.
    * May be \c NULL, in which case the default value of each parameter will be used.
    *
    * @returns Pointer to the newly-opened microphone,
    * or \c NULL if one couldn't be opened.
    * This likely means that no microphone is plugged in and recognized,
    * or the maximum number of supported microphones has been reached.
    *
    * @note Microphones are \em inactive by default;
    * to begin capturing audio, call \c set_mic_state.
    * @see retro_microphone_params_t
    */
   retro_open_mic_t open_mic;

   /**
    * Closes a microphone that was initialized with \c open_mic.
    * Calling this function will stop all microphone activity
    * and free up the resources that it allocated.
    * Afterwards, the handle is invalid and must not be used.
    *
    * A frontend may close opened microphones when unloading content,
    * but this behavior is not guaranteed.
    * Cores should close their microphones when exiting, just to be safe.
    *
    * @param microphone Pointer to the microphone that was allocated by \c open_mic.
    * If \c NULL, this function does nothing.
    *
    * @note The handle might be reused if another microphone is opened later.
    */
   retro_close_mic_t close_mic;

   /**
    * Returns the configured parameters of this microphone.
    * These may differ from what was requested depending on
    * the driver and device configuration.
    *
    * Cores should check these values before they start fetching samples.
    *
    * Will not change after the mic was opened.
    *
    * @param[in] microphone Opaque handle to the microphone
    * whose parameters will be retrieved.
    * @param[out] params The parameters object that the
    * microphone's parameters will be copied to.
    *
    * @return \c true if the parameters were retrieved,
    * \c false if there was an error.
    */
   retro_get_mic_params_t get_params;

   /**
    * Enables or disables the given microphone.
    * Microphones are disabled by default
    * and must be explicitly enabled before they can be used.
    * Disabled microphones will not process incoming audio samples,
    * and will therefore have minimal impact on overall performance.
    * Cores may enable microphones throughout their lifetime,
    * or only for periods where they're needed.
    *
    * Cores that accept microphone input should be able to operate without it;
    * we suggest substituting silence in this case.
    *
    * @param microphone Opaque handle to the microphone
    * whose state will be adjusted.
    * This will have been provided by \c open_mic.
    * @param state \c true if the microphone should receive audio input,
    * \c false if it should be idle.
    * @returns \c true if the microphone's state was successfully set,
    * \c false if \c microphone is invalid
    * or if there was an error.
    */
   retro_set_mic_state_t set_mic_state;

   /**
    * Queries the active state of a microphone at the given index.
    * Will return whether the microphone is enabled,
    * even if the driver is paused.
    *
    * @param microphone Opaque handle to the microphone
    * whose state will be queried.
    * @return \c true if the provided \c microphone is valid and active,
    * \c false if not or if there was an error.
    */
   retro_get_mic_state_t get_mic_state;

   /**
    * Retrieves the input processed by the microphone since the last call.
    * \em Must be called every frame unless \c microphone is disabled,
    * similar to how \c retro_audio_sample_batch_t works.
    *
    * @param[in] microphone Opaque handle to the microphone
    * whose recent input will be retrieved.
    * @param[out] samples The buffer that will be used to store the microphone's data.
    * Microphone input is in mono (i.e. one number per sample).
    * Should be large enough to accommodate the expected number of samples per frame;
    * for example, a 44.1kHz sample rate at 60 FPS would require space for 735 samples.
    * @param[in] num_samples The size of the data buffer in samples (\em not bytes).
    * Microphone input is in mono, so a "frame" and a "sample" are equivalent in length here.
    *
    * @return The number of samples that were copied into \c samples.
    * If \c microphone is pending driver initialization,
    * this function will copy silence of the requested length into \c samples.
    *
    * Will return -1 if the microphone is disabled,
    * the audio driver is paused,
    * or there was an error.
    */
   retro_read_mic_t read_mic;

   /**
    * Version 2 and later: the state of a microphone, or with \c NULL of
    * microphone support itself, so a core can tell the player why it
    * hears nothing.
    *
    * Answering a version 2 request, the frontend fills this in even when
    * it will not capture (support turned off, no driver); the functions
    * above are then \c NULL, and this says why.
    *
    * @param microphone An open microphone, or \c NULL.
    * @return \c RETRO_CAPTURE_STATUS_ACTIVE for a microphone that is
    * capturing, \c RETRO_CAPTURE_STATUS_STOPPED for one that is open and
    * off or waiting for the driver (or, with \c NULL, support that is
    * there), \c RETRO_CAPTURE_STATUS_DENIED when the user has turned it off,
    * \c RETRO_CAPTURE_STATUS_NO_DEVICE without a driver or device,
    * \c RETRO_CAPTURE_STATUS_FAILED for one that could not be opened.
    * @see retro_capture_status
    */
   retro_get_mic_status_t get_mic_status;
};

/** @} */

/** @defgroup GET_DEVICE_POWER Device Power
 * @{
 */

/**
 * Describes how a device is being powered.
 * @see RETRO_ENVIRONMENT_GET_DEVICE_POWER
 */
enum retro_power_state
{
   /**
    * Indicates that the frontend cannot report its power state at this time,
    * most likely due to a lack of support.
    *
    * \c RETRO_ENVIRONMENT_GET_DEVICE_POWER will not return this value;
    * instead, the environment callback will return \c false.
    */
   RETRO_POWERSTATE_UNKNOWN = 0,

   /**
    * Indicates that the device is running on its battery.
    * Usually applies to portable devices such as handhelds, laptops, and smartphones.
    */
   RETRO_POWERSTATE_DISCHARGING,

   /**
    * Indicates that the device's battery is currently charging.
    */
   RETRO_POWERSTATE_CHARGING,

   /**
    * Indicates that the device is connected to a power source
    * and that its battery has finished charging.
    */
   RETRO_POWERSTATE_CHARGED,

   /**
    * Indicates that the device is connected to a power source
    * and that it does not have a battery.
    * This usually suggests a desktop computer or a non-portable game console.
    */
   RETRO_POWERSTATE_PLUGGED_IN
};

/**
 * Indicates that an estimate is not available for the battery level or time remaining,
 * even if the actual power state is known.
 */
#define RETRO_POWERSTATE_NO_ESTIMATE (-1)

/**
 * Describes the power state of the device running the frontend.
 * @see RETRO_ENVIRONMENT_GET_DEVICE_POWER
 */
struct retro_device_power
{
   /**
    * The current state of the frontend's power usage.
    */
   enum retro_power_state state;

   /**
    * A rough estimate of the amount of time remaining (in seconds)
    * before the device powers off.
    * This value depends on a variety of factors,
    * so it is not guaranteed to be accurate.
    *
    * Will be set to \c RETRO_POWERSTATE_NO_ESTIMATE if \c state does not equal \c RETRO_POWERSTATE_DISCHARGING.
    * May still be set to \c RETRO_POWERSTATE_NO_ESTIMATE if the frontend is unable to provide an estimate.
    */
   int seconds;

   /**
    * The approximate percentage of battery charge,
    * ranging from 0 to 100 (inclusive).
    * The device may power off before this reaches 0.
    *
    * The user might have configured their device
    * to stop charging before the battery is full,
    * so do not assume that this will be 100 in the \c RETRO_POWERSTATE_CHARGED state.
    */
   int8_t percent;
};

/** @} */

/** @defgroup Executable Memory Modes
 * Describes how the frontend provisions executable memory.
 * @{
 */

#define RETRO_EXEC_MEM_MODE_UNAVAILABLE  0 /**< No executable memory available */
#define RETRO_EXEC_MEM_MODE_UNRESTRICTED 1 /**< No restrictions; core should self-allocate */
#define RETRO_EXEC_MEM_MODE_RWX          2 /**< Single mapping, read-write-execute */
#define RETRO_EXEC_MEM_MODE_WX_TOGGLE    3 /**< Single mapping, write XOR execute (core toggles) */
#define RETRO_EXEC_MEM_MODE_DUAL_MAP     4 /**< Separate R-X and R-W mappings of same pages */

/**
 * Parameters for \c RETRO_ENVIRONMENT_EXEC_MEM_ALLOC.
 *
 * The core fills in \c version and \c size before calling.
 * The frontend fills in \c mode, \c rx, and \c rw on success.
 * @see RETRO_ENVIRONMENT_EXEC_MEM_ALLOC
 */
struct retro_exec_mem_alloc
{
   unsigned version;  /**< Set by core (currently 1). */
   size_t   size;     /**< Set by core: requested bytes.  */
   unsigned mode;     /**< Set by frontend: one of \c RETRO_EXEC_MEM_MODE_*. */
   void    *rx;       /**< Set by frontend: execute from this pointer. */
   void    *rw;       /**< Set by frontend: write through this pointer.
                           Equal to \c rx when mode is RWX or WX_TOGGLE. */
};

/**
 * Parameters for \c RETRO_ENVIRONMENT_EXEC_MEM_FREE.
 * @see RETRO_ENVIRONMENT_EXEC_MEM_FREE
 */
struct retro_exec_mem_free
{
   void *rx;  /**< The \c rx pointer returned by a previous alloc call.
                   The matching \c rw pointer is also accepted. */
};

/** @} */

/**
 * @defgroup Callbacks
 * @{
 */

/**
 * Environment callback to give implementations a way of performing uncommon tasks.
 *
 * @note Extensible.
 *
 * @param cmd The command to run.
 * @param data A pointer to the data associated with the command.
 *
 * @return Varies by callback,
 * but will always return \c false if the command is not recognized.
 *
 * @see RETRO_ENVIRONMENT_SET_ROTATION
 * @see retro_set_environment()
 */
typedef bool (RETRO_CALLCONV *retro_environment_t)(unsigned cmd, void *data);

/**
 * Render a frame.
 *
 * @note For performance reasons, it is highly recommended to have a frame
 * that is packed in memory, i.e. pitch == width * byte_per_pixel.
 * Certain graphic APIs, such as OpenGL ES, do not like textures
 * that are not packed in memory.
 *
 * @param data A pointer to the frame buffer data with a pixel format of 15-bit \c 0RGB1555 native endian, unless changed with \c RETRO_ENVIRONMENT_SET_PIXEL_FORMAT.
 * @param width The width of the frame buffer, in pixels.
 * @param height The height frame buffer, in pixels.
 * @param pitch The width of the frame buffer, in bytes.
 *
 * @see retro_set_video_refresh()
 * @see RETRO_ENVIRONMENT_SET_PIXEL_FORMAT
 * @see retro_pixel_format
 */
typedef void (RETRO_CALLCONV *retro_video_refresh_t)(const void *data, unsigned width,
      unsigned height, size_t pitch);

/**
 * Renders a single audio frame. Should only be used if implementation generates a single sample at a time.
 *
 * @param left The left audio sample represented as a signed 16-bit native endian.
 * @param right The right audio sample represented as a signed 16-bit native endian.
 *
 * @see retro_set_audio_sample()
 * @see retro_set_audio_sample_batch()
 */
typedef void (RETRO_CALLCONV *retro_audio_sample_t)(int16_t left, int16_t right);

/**
 * Renders multiple audio frames in one go.
 *
 * @note Only one of the audio callbacks must ever be used.
 *
 * @param data A pointer to the audio sample data pairs to render.
 * @param frames The number of frames that are represented in the data. One frame
 *     is defined as a sample of left and right channels, interleaved.
 *     For example: <tt>int16_t buf[4] = { l, r, l, r };</tt> would be 2 frames.
 *
 * @return The number of frames that were processed.
 *
 * @see retro_set_audio_sample_batch()
 * @see retro_set_audio_sample()
 */
typedef size_t (RETRO_CALLCONV *retro_audio_sample_batch_t)(const int16_t *data,
      size_t frames);

/**
 * Renders multiple audio frames in one go, in float format.
 *
 * This is the float counterpart of \c retro_audio_sample_batch_t. It is
 * only valid after the frontend has answered \c true to
 * \c RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT, and must not be
 * mixed with the int16 callbacks within the same loaded game.
 *
 * @param data A pointer to interleaved stereo float sample frames,
 *     normalized to the range [-1.0, 1.0]. One frame is a left/right
 *     pair, e.g. <tt>float buf[4] = { l, r, l, r };</tt> is 2 frames.
 * @param frames The number of frames represented in \c data.
 *
 * @return The number of frames that were processed.
 *
 * @see RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT
 * @see retro_audio_sample_batch_t
 */
typedef size_t (RETRO_CALLCONV *retro_audio_sample_batch_float_t)(
      const float *data, size_t frames);

/**
 * Float audio sample-batch callback handed to the core in response to
 * \c RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT.
 *
 * @see RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_FLOAT
 */
struct retro_audio_sample_float_callback
{
   /* Set by the frontend. The core calls this instead of the int16
    * batch callback once float output has been negotiated. */
   retro_audio_sample_batch_float_t batch;
};

/**
 * Renders multiple audio frames of a multi-channel layout.
 *
 * Valid only after the frontend has answered \c true to
 * \c RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_MULTI.
 *
 * @param data Interleaved frames of \c channels samples, one sample
 *     a speaker in the ascending-bit order of \c layout; int16 or
 *     float in [-1.0, 1.0] by the entry point.
 * @param frames The number of frames in \c data.
 * @param channels Samples per frame: the bits set in \c layout.
 * @param layout The speaker mask, from the \c RETRO_AUDIO_SPEAKER_ bits.
 * @return The number of frames processed; 0 for a layout the frontend
 *     does not take.
 * @see RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_MULTI
 */
typedef size_t (RETRO_CALLCONV *retro_audio_sample_batch_multi_int16_t)(
      const int16_t *data, size_t frames, unsigned channels, unsigned layout);
typedef size_t (RETRO_CALLCONV *retro_audio_sample_batch_multi_float_t)(
      const float *data, size_t frames, unsigned channels, unsigned layout);

/**
 * Multi-channel batch callbacks handed to the core in response to
 * \c RETRO_ENVIRONMENT_GET_AUDIO_SAMPLE_BATCH_MULTI.
 */
struct retro_audio_sample_multi_callback
{
   /* Set by the frontend. */
   retro_audio_sample_batch_multi_int16_t batch_int16;
   /* Set by the frontend when float output is negotiated too, NULL
    * otherwise. */
   retro_audio_sample_batch_multi_float_t batch_float;
};

/**
 * Polls input.
 *
 * @see retro_set_input_poll()
 */
typedef void (RETRO_CALLCONV *retro_input_poll_t)(void);

/**
 * Queries for input for player 'port'.
 *
 * @param port Which player 'port' to query.
 * @param device Which device to query for. Will be masked with \c RETRO_DEVICE_MASK.
 * @warning Poll with a base device ID only; passing an ID created via
 * \c RETRO_DEVICE_SUBCLASS is reserved for future definition, and the masking
 * noted above is a frontend convenience that must not be relied upon.
 * @param index The input index to retrieve.
 * The exact semantics depend on the device type given in \c device.
 * @param id The ID of which value to query, like \c RETRO_DEVICE_ID_JOYPAD_B.
 * @returns Depends on the provided arguments,
 * but will return 0 if their values are unsupported
 * by the frontend or the backing physical device.
 * @note Specialization of devices such as \c RETRO_DEVICE_JOYPAD_MULTITAP that
 * have been set with \c retro_set_controller_port_device() will still use the
 * higher level \c RETRO_DEVICE_JOYPAD to request input.
 *
 * @see retro_set_input_state()
 * @see RETRO_DEVICE_NONE
 * @see RETRO_DEVICE_JOYPAD
 * @see RETRO_DEVICE_MOUSE
 * @see RETRO_DEVICE_KEYBOARD
 * @see RETRO_DEVICE_LIGHTGUN
 * @see RETRO_DEVICE_ANALOG
 * @see RETRO_DEVICE_POINTER
 */
typedef int16_t (RETRO_CALLCONV *retro_input_state_t)(unsigned port, unsigned device,
      unsigned index, unsigned id);

/**
 * Sets the environment callback.
 *
 * @param cb The function which is used when making environment calls.
 *
 * @note Guaranteed to be called before \c retro_init().
 *
 * @see RETRO_ENVIRONMENT
 */
RETRO_API void retro_set_environment(retro_environment_t cb);

/**
 * Sets the video refresh callback.
 *
 * @param cb The function which is used when rendering a frame.
 *
 * @note Guaranteed to have been called before the first call to \c retro_run() is made.
 */
RETRO_API void retro_set_video_refresh(retro_video_refresh_t cb);

/**
 * Sets the audio sample callback.
 *
 * @param cb The function which is used when rendering a single audio frame.
 *
 * @note Guaranteed to have been called before the first call to \c retro_run() is made.
 */
RETRO_API void retro_set_audio_sample(retro_audio_sample_t cb);

/**
 * Sets the audio sample batch callback.
 *
 * @param cb The function which is used when rendering multiple audio frames in one go.
 *
 * @note Guaranteed to have been called before the first call to \c retro_run() is made.
 */
RETRO_API void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb);

/**
 * Sets the input poll callback.
 *
 * @param cb The function which is used to poll the active input.
 *
 * @note Guaranteed to have been called before the first call to \c retro_run() is made.
 */
RETRO_API void retro_set_input_poll(retro_input_poll_t cb);

/**
 * Sets the input state callback.
 *
 * @param cb The function which is used to query the input state.
 *
 *@note Guaranteed to have been called before the first call to \c retro_run() is made.
 */
RETRO_API void retro_set_input_state(retro_input_state_t cb);

/**
 * @}
 */

/**
 * Called by the frontend when initializing a libretro core.
 *
 * @warning There are many possible "gotchas" with global state in dynamic libraries.
 * Here are some to keep in mind:
 * <ul>
 * <li>Do not assume that the core was loaded by the operating system
 * for the first time within this call.
 * It may have been statically linked or retained from a previous session.
 * Consequently, cores must not rely on global variables being initialized
 * to their default values before this function is called;
 * this also goes for object constructors in C++.
 * <li>Although C++ requires that constructors be called for global variables,
 * it does not require that their destructors be called
 * if stored within a dynamic library's global scope.
 * <li>If the core is statically linked to the frontend,
 * global variables may be initialized when the frontend itself is initially executed.
 * </ul>
 * @see retro_deinit
 */
RETRO_API void retro_init(void);

/**
 * Called by the frontend when deinitializing a libretro core.
 * The core must release all of its allocated resources before this function returns.
 *
 * @warning There are many possible "gotchas" with global state in dynamic libraries.
 * Here are some to keep in mind:
 * <ul>
 * <li>Do not assume that the operating system will unload the core after this function returns,
 * as the core may be linked statically or retained in memory.
 * Cores should use this function to clean up all allocated resources
 * and reset all global variables to their default states.
 * <li>Do not assume that this core won't be loaded again after this function returns.
 * It may be kept in memory by the frontend for later use,
 * or it may be statically linked.
 * Therefore, all global variables should be reset to their default states within this function.
 * <li>C++ does not require that destructors be called
 * for variables within a dynamic library's global scope.
 * Therefore, global objects that own dynamically-managed resources
 * (such as \c std::string or <tt>std::vector</tt>)
 * should be kept behind pointers that are explicitly deallocated within this function.
 * </ul>
 * @see retro_init
 */
RETRO_API void retro_deinit(void);

/**
 * Retrieves which version of the libretro API is being used.
 *
 * @note This is used to validate ABI compatibility when the API is revised.
 *
 * @return Must return \c RETRO_API_VERSION.
 *
 * @see RETRO_API_VERSION
 */
RETRO_API unsigned retro_api_version(void);

/**
 * Gets statically known system info.
 *
 * @note Can be called at any time, even before retro_init().
 *
 * @param info A pointer to a \c retro_system_info where the info is to be loaded into. This must be statically allocated.
 */
RETRO_API void retro_get_system_info(struct retro_system_info *info);

/**
 * Gets information about system audio/video timings and geometry.
 *
 * @note Can be called only after \c retro_load_game() has successfully completed.
 *
 * @note The implementation of this function might not initialize every variable
 * if needed. For example, \c geom.aspect_ratio might not be initialized if
 * the core doesn't desire a particular aspect ratio.
 *
 * @param info A pointer to a \c retro_system_av_info where the audio/video information should be loaded into.
 *
 * @see retro_system_av_info
 */
RETRO_API void retro_get_system_av_info(struct retro_system_av_info *info);

/**
 * Sets device to be used for player 'port'.
 *
 * By default, \c RETRO_DEVICE_JOYPAD is assumed to be plugged into all
 * available ports.
 *
 * @note Setting a particular device type is not a guarantee that libretro cores
 * will only poll input based on that particular device type. It is only a
 * hint to the libretro core when a core cannot automatically detect the
 * appropriate input device type on its own. It is also relevant when a
 * core can change its behavior depending on device type.
 *
 * @note As part of the core's implementation of retro_set_controller_port_device,
 * the core should call \c RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS to notify the
 * frontend if the descriptions for any controls have changed as a
 * result of changing the device type.
 *
 * @param port Which port to set the device for, usually indicates the player number.
 * @param device Which device the given port is using. By default, \c RETRO_DEVICE_JOYPAD is assumed for all ports.
 *
 * @see RETRO_DEVICE_NONE
 * @see RETRO_DEVICE_JOYPAD
 * @see RETRO_DEVICE_MOUSE
 * @see RETRO_DEVICE_KEYBOARD
 * @see RETRO_DEVICE_LIGHTGUN
 * @see RETRO_DEVICE_ANALOG
 * @see RETRO_DEVICE_POINTER
 * @see RETRO_ENVIRONMENT_SET_CONTROLLER_INFO
 */
RETRO_API void retro_set_controller_port_device(unsigned port, unsigned device);

/**
 * Resets the currently-loaded game.
 * Cores should treat this as a soft reset (i.e. an emulated reset button) if possible,
 * but hard resets are acceptable.
 */
RETRO_API void retro_reset(void);

/**
 * Runs the game for one video frame.
 *
 * During \c retro_run(), the \c retro_input_poll_t callback must be called at least once.
 *
 * @note If a frame is not rendered for reasons where a game "dropped" a frame,
 * this still counts as a frame, and \c retro_run() should explicitly dupe
 * a frame if \c RETRO_ENVIRONMENT_GET_CAN_DUPE returns true. In this case,
 * the video callback can take a NULL argument for data.
 *
 * @see retro_input_poll_t
 */
RETRO_API void retro_run(void);

/**
 * Returns the amount of data the implementation requires to serialize internal state (save states).
 *
 * @note Between calls to \c retro_load_game() and \c retro_unload_game(), the
 * returned size is never allowed to be larger than a previous returned
 * value, to ensure that the frontend can allocate a save state buffer once.
 *
 * @return The amount of data the implementation requires to serialize the internal state.
 *
 * @see retro_serialize()
 */
RETRO_API size_t retro_serialize_size(void);

/**
 * Serializes the internal state.
 *
 * @param data A pointer to where the serialized data should be saved to.
 * @param size The size of the memory.
 *
 * @return If failed, or size is lower than \c retro_serialize_size(), it
 * should return false. On success, it will return true.
 *
 * @see retro_serialize_size()
 * @see retro_unserialize()
 */
RETRO_API bool retro_serialize(void *data, size_t len);

/**
 * Unserialize the given state data, and load it into the internal state.
 *
 * @return Returns true if loading the state was successful, false otherwise.
 *
 * @see retro_serialize()
 */
RETRO_API bool retro_unserialize(const void *data, size_t len);

/**
 * Reset all the active cheats to their default disabled state.
 *
 * @see retro_cheat_set()
 */
RETRO_API void retro_cheat_reset(void);

/**
 * Enable or disable a cheat.
 *
 * @param index The index of the cheat to act upon.
 * @param enabled Whether to enable or disable the cheat.
 * @param code A string of the code used for the cheat.
 *
 * @see retro_cheat_reset()
 */
RETRO_API void retro_cheat_set(unsigned index, bool enabled, const char *code);

/**
 * Loads a game.
 *
 * @param game A pointer to a \c retro_game_info detailing information about the game to load.
 * May be \c NULL if the core is loaded without content.
 *
 * @return Will return true when the game was loaded successfully, or false otherwise.
 *
 * @see retro_game_info
 * @see RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME
 */
RETRO_API bool retro_load_game(const struct retro_game_info *game);

/**
 * Called when the frontend has loaded one or more "special" content files,
 * typically through subsystems.
 *
 * @note Only necessary for cores that support subsystems.
 * Others may return \c false or delegate to <tt>retro_load_game</tt>.
 *
 * @param game_type The type of game to load,
 * as determined by \c retro_subsystem_info.
 * @param info A pointer to an array of \c retro_game_info objects
 * providing information about the loaded content.
 * @param num_info The number of \c retro_game_info objects passed into the info parameter.
 * @return \c true if loading is successful, false otherwise.
 * If the core returns \c false,
 * the frontend should abort the core
 * and return to its main menu (if applicable).
 *
 * @see RETRO_ENVIRONMENT_GET_GAME_INFO_EXT
 * @see RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO
 * @see retro_load_game()
 * @see retro_subsystem_info
 */
RETRO_API bool retro_load_game_special(
  unsigned game_type,
  const struct retro_game_info *info, size_t num_info
);

/**
 * Unloads the currently loaded game.
 *
 * @note This is called before \c retro_deinit(void).
 *
 * @see retro_load_game()
 * @see retro_deinit()
 */
RETRO_API void retro_unload_game(void);

/**
 * Gets the region of the actively loaded content as either \c RETRO_REGION_NTSC or \c RETRO_REGION_PAL.
 * @note This refers to the region of the content's intended television standard,
 * not necessarily the region of the content's origin.
 * For emulated consoles that don't use either standard
 * (e.g. handhelds or post-HD platforms),
 * the core should return \c RETRO_REGION_NTSC.
 * @return The region of the actively loaded content.
 *
 * @see RETRO_REGION_NTSC
 * @see RETRO_REGION_PAL
 */
RETRO_API unsigned retro_get_region(void);

/**
 * Get a region of memory.
 *
 * @param id The ID for the memory block that's desired to retrieve. Can be \c RETRO_MEMORY_SAVE_RAM, \c RETRO_MEMORY_RTC, \c RETRO_MEMORY_SYSTEM_RAM, or \c RETRO_MEMORY_VIDEO_RAM.
 *
 * @return A pointer to the desired region of memory, or NULL when not available.
 *
 * @see RETRO_MEMORY_SAVE_RAM
 * @see RETRO_MEMORY_RTC
 * @see RETRO_MEMORY_SYSTEM_RAM
 * @see RETRO_MEMORY_VIDEO_RAM
 */
RETRO_API void *retro_get_memory_data(unsigned id);

/**
 * Gets the size of the given region of memory.
 *
 * @param id The ID for the memory block to check the size of. Can be RETRO_MEMORY_SAVE_RAM, RETRO_MEMORY_RTC, RETRO_MEMORY_SYSTEM_RAM, or RETRO_MEMORY_VIDEO_RAM.
 *
 * @return The size of the region in memory, or 0 when not available.
 *
 * @see RETRO_MEMORY_SAVE_RAM
 * @see RETRO_MEMORY_RTC
 * @see RETRO_MEMORY_SYSTEM_RAM
 * @see RETRO_MEMORY_VIDEO_RAM
 */
RETRO_API size_t retro_get_memory_size(unsigned id);

#ifdef __cplusplus
}
#endif

#endif
