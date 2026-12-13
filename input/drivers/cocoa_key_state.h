/*  RetroArch - A frontend for libretro.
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

#ifndef _COCOA_KEY_STATE_H
#define _COCOA_KEY_STATE_H

#include <string.h>

#include <retro_miscellaneous.h>

/* The Cocoa input driver's keys, one bit per HID code.
 *
 * Key events arrive between run loop iterations, and in-game the poll
 * runs inside the core's frame, after the frontend's hotkey checks.
 * An event changes @live; the poll takes @polled from it whole, and
 * every keyboard read answers from @polled, so all of them in a frame -
 * live or from the poll's list of the bound keys - see the same keys.
 * @live is for the event side only (its own translation layers and
 * the reset).
 *
 * Kept free of Apple types so samples/input/cocoa_key_state can build
 * it on a host. */

typedef struct
{
   retro_bits_t live;
   retro_bits_t polled;
} cocoa_key_state_t;

/* @code is a HID code below 256. */
#define COCOA_KEY_WRITE(s, code, down) \
   ((void)((down) ? BIT256_SET((s).live, code) : BIT256_CLEAR((s).live, code)))
#define COCOA_KEY_LIVE(s, code)   BIT256_GET((s).live, code)
#define COCOA_KEY_POLLED(s, code) BIT256_GET((s).polled, code)
#define COCOA_KEY_POLL(s)         ((s).polled = (s).live)
#define COCOA_KEY_CLEAR(s)        ((void)BIT256_CLEAR_ALL((s).live), (void)COCOA_KEY_POLL(s))

#endif
