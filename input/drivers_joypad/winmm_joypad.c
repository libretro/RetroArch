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

/* Controllers through the joystick calls of the Windows multimedia
 * library (joyGetPosEx() and the rest, winmm.dll): what Windows 95 and
 * NT 4.0 have with no DirectX, and so the only controllers a build for
 * them can read. Up to six axes, thirty-two buttons and one hat a
 * controller; no rumble.
 *
 * Read connected controllers every poll. Spread the slower checks for
 * absent controllers across polls, one slot every other poll. */

#include <stdlib.h>
#include <string.h>

#include <windows.h>
#include <mmsystem.h>

#include <boolean.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../input_driver.h"
#include "../include/input_pad_view.h"
#include "../../tasks/tasks_internal.h"
#include "../../verbosity.h"

/* The library numbers its controllers from 0 to 15. */
#define WINMM_JOYPAD_MAX   ((MAX_USERS < 16) ? MAX_USERS : 16)
#define WINMM_JOYPAD_AXES  6
typedef struct winmm_joypad
{
   /* the pad as its poll left it, lent to the readers (input_pad_view.h):
    * 32 buttons, six axes and one hat */
   input_pad_view_t view;
   bool     present;
   /* what the controller says of itself, asked when it is found */
   uint8_t  num_axes;
   bool     has_pov;
   uint32_t axis_min[WINMM_JOYPAD_AXES];
   uint32_t axis_max[WINMM_JOYPAD_AXES];
   char     name[64];
} winmm_joypad_t;

static winmm_joypad_t winmm_pads[MAX_USERS];
static unsigned winmm_probe_phase;
static unsigned winmm_device_count;

/* An axis as the library reports it, between the two ends the
 * controller gave, as a stick's value: -0x7fff to 0x7fff. */
static int16_t winmm_joypad_scale(uint32_t v, uint32_t lo, uint32_t hi)
{
   double mid, half;
   int out;
   if (hi <= lo)
      return 0;
   if (v < lo)
      v = lo;
   if (v > hi)
      v = hi;
   mid  = ((double)lo + (double)hi) / 2.0;
   half = ((double)hi - (double)lo) / 2.0;
   out  = (int)(((double)v - mid) * 32767.0 / half);
   if (out >  0x7fff)
      out =  0x7fff;
   if (out < -0x7fff)
      out = -0x7fff;
   return (int16_t)out;
}

/* A hat's position, in hundredths of a degree clockwise from up, as
 * the directions held, a view's hat bits: up 1, down 2, left 4, right 8.
 * Anything past a full turn is "centred". */
static uint16_t winmm_joypad_hat(DWORD pov)
{
   static const uint16_t dir[8] = {
      1, 1 | 8, 8, 2 | 8, 2, 2 | 4, 4, 1 | 4 };
   if (pov >= 36000)
      return 0;
   /* the nearest of the eight ways */
   return dir[((pov + 2250) / 4500) & 7];
}

/* Ask controller @id where it is. False if it is not there. */
static bool winmm_joypad_read(unsigned id, winmm_joypad_t *pad)
{
   JOYINFOEX info;

   info.dwSize      = sizeof(info);
   info.dwFlags     = JOY_RETURNALL;
   info.dwReserved1 = 0;
   info.dwReserved2 = 0;
   if (joyGetPosEx(id, &info) != JOYERR_NOERROR)
      return false;

   pad->view.axes[0] = winmm_joypad_scale(info.dwXpos,
         pad->axis_min[0], pad->axis_max[0]);
   pad->view.axes[1] = winmm_joypad_scale(info.dwYpos,
         pad->axis_min[1], pad->axis_max[1]);
   if (pad->num_axes > 2)
      pad->view.axes[2] = winmm_joypad_scale(info.dwZpos,
            pad->axis_min[2], pad->axis_max[2]);
   if (pad->num_axes > 3)
      pad->view.axes[3] = winmm_joypad_scale(info.dwRpos,
            pad->axis_min[3], pad->axis_max[3]);
   if (pad->num_axes > 4)
      pad->view.axes[4] = winmm_joypad_scale(info.dwUpos,
            pad->axis_min[4], pad->axis_max[4]);
   if (pad->num_axes > 5)
      pad->view.axes[5] = winmm_joypad_scale(info.dwVpos,
            pad->axis_min[5], pad->axis_max[5]);
   pad->view.buttons.data[0] = (uint32_t)info.dwButtons;
   pad->view.hats            = pad->has_pov
      ? winmm_joypad_hat(info.dwPOV) : 0;
   return true;
}

/* Is controller @id there? If so, what it says of itself. */
static bool winmm_joypad_open(unsigned id, winmm_joypad_t *pad)
{
   JOYCAPSA caps;

   if (joyGetDevCapsA(id, &caps, sizeof(caps)) != JOYERR_NOERROR)
      return false;

   /* Empty slots start cleared and are cleared again on disconnect. */
   pad->axis_min[0] = caps.wXmin; pad->axis_max[0] = caps.wXmax;
   pad->axis_min[1] = caps.wYmin; pad->axis_max[1] = caps.wYmax;
   pad->axis_min[2] = caps.wZmin; pad->axis_max[2] = caps.wZmax;
   pad->axis_min[3] = caps.wRmin; pad->axis_max[3] = caps.wRmax;
   pad->axis_min[4] = caps.wUmin; pad->axis_max[4] = caps.wUmax;
   pad->axis_min[5] = caps.wVmin; pad->axis_max[5] = caps.wVmax;
   /* X and Y always; the rest as the controller says it has them */
   pad->num_axes    = 2;
   if (caps.wCaps & JOYCAPS_HASZ)
      pad->num_axes = 3;
   if (caps.wCaps & JOYCAPS_HASR)
      pad->num_axes = 4;
   if (caps.wCaps & JOYCAPS_HASU)
      pad->num_axes = 5;
   if (caps.wCaps & JOYCAPS_HASV)
      pad->num_axes = 6;
   pad->has_pov     = (caps.wCaps & JOYCAPS_HASPOV) != 0;
   /* Capabilities alone do not prove presence. Keep the first report
    * so the controller already has live state when announced. */
   if (!winmm_joypad_read(id, pad))
      return false;
   strlcpy(pad->name, caps.szPname[0] ? caps.szPname : "Joystick",
         sizeof(pad->name));
   pad->present     = true;

   input_autoconfigure_connect(pad->name, NULL, NULL, "winmm",
         id, caps.wMid, caps.wPid);
   return true;
}

static void winmm_joypad_poll(void)
{
   unsigned id;
   unsigned probe = WINMM_JOYPAD_MAX;

   if (++winmm_probe_phase >= 2 * WINMM_JOYPAD_MAX)
      winmm_probe_phase = 0;
   if (!(winmm_probe_phase & 1))
   {
      probe = winmm_probe_phase >> 1;
      if (!probe)
         winmm_device_count = joyGetNumDevs();
   }

   for (id = 0; id < WINMM_JOYPAD_MAX; id++)
   {
      winmm_joypad_t *pad = &winmm_pads[id];
      if (!pad->present)
      {
         if (id == probe && id < winmm_device_count)
            winmm_joypad_open(id, pad);
      }
      else if (!winmm_joypad_read(id, pad))
      {
         input_autoconfigure_disconnect(id, pad->name);
         memset(pad, 0, sizeof(*pad));
      }
   }
}

static void *winmm_joypad_init(void *data)
{
   unsigned id;
   memset(winmm_pads, 0, sizeof(winmm_pads));
   winmm_probe_phase  = 2 * WINMM_JOYPAD_MAX - 2;
   winmm_device_count = joyGetNumDevs();
   for (id = 0; id < WINMM_JOYPAD_MAX && id < winmm_device_count; id++)
      winmm_joypad_open(id, &winmm_pads[id]);
   return (void*)-1;
}

static void winmm_joypad_destroy(void)
{
   memset(winmm_pads, 0, sizeof(winmm_pads));
}

static bool winmm_joypad_query_pad(unsigned pad)
{
   return pad < WINMM_JOYPAD_MAX && winmm_pads[pad].present;
}

static const char *winmm_joypad_name(unsigned pad)
{
   if (pad >= WINMM_JOYPAD_MAX || !winmm_pads[pad].present)
      return NULL;
   return winmm_pads[pad].name;
}

static int32_t winmm_joypad_button(unsigned port, uint16_t joykey)
{
   if (port >= WINMM_JOYPAD_MAX)
      return 0;
   return input_pad_view_button(&winmm_pads[port].view, joykey);
}

static void winmm_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   if (port < WINMM_JOYPAD_MAX)
      *state = winmm_pads[port].view.buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t winmm_joypad_axis(unsigned port, uint32_t joyaxis)
{
   if (port >= WINMM_JOYPAD_MAX)
      return 0;
   return input_pad_view_axis(&winmm_pads[port].view, joyaxis);
}

static int16_t winmm_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   uint16_t port_idx = joypad_info->joy_idx;
   if (port_idx >= WINMM_JOYPAD_MAX)
      return 0;
   return input_pad_view_state(&winmm_pads[port_idx].view, joypad_info,
         joykeys, joyaxes);
}

/* Read in the poll alone: the same until the next */
static const input_pad_view_t *winmm_joypad_view(unsigned port)
{
   return (port < WINMM_JOYPAD_MAX) ? &winmm_pads[port].view : NULL;
}

input_device_driver_t winmm_joypad = {
   winmm_joypad_init,
   winmm_joypad_query_pad,
   winmm_joypad_destroy,
   winmm_joypad_button,
   winmm_joypad_state,
   winmm_joypad_get_buttons,
   winmm_joypad_axis,
   winmm_joypad_poll,
   NULL, /* set_rumble */
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   winmm_joypad_name,
   "winmm",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   winmm_joypad_view
};
