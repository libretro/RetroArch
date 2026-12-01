/*  RetroArch - A frontend for libretro.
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
#include "../../config.h"
#endif

#include "../../config.def.h"


#include "../../tasks/tasks_internal.h"
#include "../include/input_pad_view.h"

#include "../../retroarch.h"
#include "../../command.h"
#include "string.h"
#include "3ds.h"

/* The accelerometer's raw count for 1 g, and the gyroscope's raw count
 * for 1 degree per second where HID cannot say */
#define CTR_ACCEL_PER_G      512.0f
#define CTR_GYRO_PER_DPS     14.375f
#define CTR_DEG_TO_RAD       0.017453292519943295f

/* TODO/FIXME - static globals */
/* the pad as its poll left it, lent to the readers (input_pad_view.h):
 * the buttons as RetroPad ids, axes 0-3 the circle pad's and the
 * C-stick's x and y */
static input_pad_view_t ctr_pad;
/* The motion sensors as the poll left them, in libretro's units and
 * axes (RETRO_SENSOR_ACCELEROMETER_X on); read only while enabled */
static struct
{
   float value[6];
   /* raw gyroscope count to radians per second */
   float gyro_scale;
   bool accel;
   bool gyro;
} ctr_sensors;

static const char *ctr_joypad_name(unsigned pad)
{
   return "3DS Controller";
}

static void ctr_joypad_autodetect_add(unsigned autoconf_pad)
{
   input_autoconfigure_connect(
         ctr_joypad_name(autoconf_pad),
         NULL, NULL,
         ctr_joypad.ident,
         autoconf_pad,
         0,
         0
         );
}

static void *ctr_joypad_init(void *data)
{
   ctr_joypad_autodetect_add(0);
   return (void*)-1;
}

static int32_t ctr_joypad_button(unsigned port_num, uint16_t joykey)
{
   if (port_num >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_button(&ctr_pad, joykey);
}

static void ctr_joypad_get_buttons(unsigned port_num, input_bits_t *state)
{
   if (port_num < DEFAULT_MAX_PADS)
      *state = ctr_pad.buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t ctr_joypad_axis(unsigned port_num, uint32_t joyaxis)
{
   if (port_num >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_axis(&ctr_pad, joyaxis);
}

static int16_t ctr_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   if (joypad_info->joy_idx >= DEFAULT_MAX_PADS)
      return 0;
   return input_pad_view_state(&ctr_pad, joypad_info, joykeys, joyaxes);
}

/* Read in the poll alone: the same until the next */
static const input_pad_view_t *ctr_joypad_view(unsigned port_num)
{
   return (port_num < DEFAULT_MAX_PADS) ? &ctr_pad : NULL;
}

static int16_t ctr_joypad_fix_range(int16_t val)
{
   val = (val > 127) ? 127 : (val < -127) ? -127 : val;
   return val * 256;
}

/* The enabled sensors into libretro's frame: x right, y up, z towards
 * the player, gravity away from the earth. HID's accelerometer has y
 * the other way round, its gyroscope x and z. */
static void ctr_joypad_poll_sensors(void)
{
   if (ctr_sensors.accel)
   {
      accelVector a;
      hidAccelRead(&a);
      ctr_sensors.value[RETRO_SENSOR_ACCELEROMETER_X] =
            (float)a.x  * (1.0f / CTR_ACCEL_PER_G);
      ctr_sensors.value[RETRO_SENSOR_ACCELEROMETER_Y] =
            (float)-a.y * (1.0f / CTR_ACCEL_PER_G);
      ctr_sensors.value[RETRO_SENSOR_ACCELEROMETER_Z] =
            (float)a.z  * (1.0f / CTR_ACCEL_PER_G);
   }
   if (ctr_sensors.gyro)
   {
      angularRate r;
      hidGyroRead(&r);
      ctr_sensors.value[RETRO_SENSOR_GYROSCOPE_X] =
            (float)-r.x * ctr_sensors.gyro_scale;
      ctr_sensors.value[RETRO_SENSOR_GYROSCOPE_Y] =
            (float)r.y  * ctr_sensors.gyro_scale;
      ctr_sensors.value[RETRO_SENSOR_GYROSCOPE_Z] =
            (float)-r.z * ctr_sensors.gyro_scale;
   }
}

static void ctr_joypad_poll(void)
{
   uint32_t state_tmp;
   uint32_t bits = 0;
   circlePosition state_tmp_left_analog, state_tmp_right_analog;

   hidScanInput();

   state_tmp = hidKeysHeld();
   hidCircleRead(&state_tmp_left_analog);
   irrstCstickRead(&state_tmp_right_analog);

   bits |= (state_tmp & KEY_DLEFT) ? (1 << RETRO_DEVICE_ID_JOYPAD_LEFT) : 0;
   bits |= (state_tmp & KEY_DDOWN) ? (1 << RETRO_DEVICE_ID_JOYPAD_DOWN) : 0;
   bits |= (state_tmp & KEY_DRIGHT) ? (1 << RETRO_DEVICE_ID_JOYPAD_RIGHT) : 0;
   bits |= (state_tmp & KEY_DUP) ? (1 << RETRO_DEVICE_ID_JOYPAD_UP) : 0;
   bits |= (state_tmp & KEY_START) ? (1 << RETRO_DEVICE_ID_JOYPAD_START) : 0;
   bits |= (state_tmp & KEY_SELECT) ? (1 << RETRO_DEVICE_ID_JOYPAD_SELECT) : 0;
   bits |= (state_tmp & KEY_X) ? (1 << RETRO_DEVICE_ID_JOYPAD_X) : 0;
   bits |= (state_tmp & KEY_Y) ? (1 << RETRO_DEVICE_ID_JOYPAD_Y) : 0;
   bits |= (state_tmp & KEY_B) ? (1 << RETRO_DEVICE_ID_JOYPAD_B) : 0;
   bits |= (state_tmp & KEY_A) ? (1 << RETRO_DEVICE_ID_JOYPAD_A) : 0;
   bits |= (state_tmp & KEY_R) ? (1 << RETRO_DEVICE_ID_JOYPAD_R) : 0;
   bits |= (state_tmp & KEY_L) ? (1 << RETRO_DEVICE_ID_JOYPAD_L) : 0;
   bits |= (state_tmp & KEY_ZR) ? (1 << RETRO_DEVICE_ID_JOYPAD_R2) : 0;
   bits |= (state_tmp & KEY_ZL) ? (1 << RETRO_DEVICE_ID_JOYPAD_L2) : 0;

   ctr_pad.buttons.data[0] = bits;
   ctr_pad.axes[0]         =  ctr_joypad_fix_range(state_tmp_left_analog.dx);
   ctr_pad.axes[1]         = -ctr_joypad_fix_range(state_tmp_left_analog.dy);
   ctr_pad.axes[2]         =  ctr_joypad_fix_range(state_tmp_right_analog.dx);
   ctr_pad.axes[3]         = -ctr_joypad_fix_range(state_tmp_right_analog.dy);
   if (ctr_sensors.accel || ctr_sensors.gyro)
      ctr_joypad_poll_sensors();
}

/* The console's own accelerometer and gyroscope, on the pad it is;
 * read from the next poll on */
static bool ctr_joypad_set_sensor_state(unsigned port,
      enum retro_sensor_action action, unsigned rate)
{
   unsigned i;
   if (port)
      return false;
   switch (action)
   {
      case RETRO_SENSOR_ACCELEROMETER_ENABLE:
         if (!ctr_sensors.accel)
         {
            if (R_FAILED(HIDUSER_EnableAccelerometer()))
               return false;
            ctr_sensors.accel = true;
         }
         return true;
      case RETRO_SENSOR_ACCELEROMETER_DISABLE:
         if (ctr_sensors.accel)
         {
            HIDUSER_DisableAccelerometer();
            ctr_sensors.accel = false;
            for (i = RETRO_SENSOR_ACCELEROMETER_X;
                  i <= RETRO_SENSOR_ACCELEROMETER_Z; i++)
               ctr_sensors.value[i] = 0.0f;
         }
         return true;
      case RETRO_SENSOR_GYROSCOPE_ENABLE:
         if (!ctr_sensors.gyro)
         {
            float per_dps = 0.0f;
            if (R_FAILED(HIDUSER_EnableGyroscope()))
               return false;
            if (     R_FAILED(HIDUSER_GetGyroscopeRawToDpsCoefficient(&per_dps))
                  || !(per_dps > 0.0f))
               per_dps = CTR_GYRO_PER_DPS;
            ctr_sensors.gyro_scale = CTR_DEG_TO_RAD / per_dps;
            ctr_sensors.gyro       = true;
         }
         return true;
      case RETRO_SENSOR_GYROSCOPE_DISABLE:
         if (ctr_sensors.gyro)
         {
            HIDUSER_DisableGyroscope();
            ctr_sensors.gyro = false;
            for (i = RETRO_SENSOR_GYROSCOPE_X;
                  i <= RETRO_SENSOR_GYROSCOPE_Z; i++)
               ctr_sensors.value[i] = 0.0f;
         }
         return true;
      default:
         break;
   }
   return false;
}

static bool ctr_joypad_get_sensor_input(unsigned port, unsigned id,
      float *value)
{
   if (port || id > RETRO_SENSOR_GYROSCOPE_Z)
      return false;
   if (!(id <= RETRO_SENSOR_ACCELEROMETER_Z
            ? ctr_sensors.accel : ctr_sensors.gyro))
      return false;
   *value = ctr_sensors.value[id];
   return true;
}

static bool ctr_joypad_query_pad(unsigned pad) { return pad == 0; }

static void ctr_joypad_destroy(void)
{
   ctr_joypad_set_sensor_state(0, RETRO_SENSOR_ACCELEROMETER_DISABLE, 0);
   ctr_joypad_set_sensor_state(0, RETRO_SENSOR_GYROSCOPE_DISABLE, 0);
}

input_device_driver_t ctr_joypad = {
   ctr_joypad_init,
   ctr_joypad_query_pad,
   ctr_joypad_destroy,
   ctr_joypad_button,
   ctr_joypad_state,
   ctr_joypad_get_buttons,
   ctr_joypad_axis,
   ctr_joypad_poll,
   NULL, /* set_rumble */
   NULL, /* set_rumble_gain */
   ctr_joypad_set_sensor_state,
   ctr_joypad_get_sensor_input,
   ctr_joypad_name,
   "ctr",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   ctr_joypad_view
};
