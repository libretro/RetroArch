/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Higor Euripedes
 *  Copyright (C)      2023 - Carlo Refice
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

#include <stdint.h>

#include "SDL.h"

#include "../input_driver.h"

#include "../../tasks/tasks_internal.h"
#include "../../verbosity.h"

#define SDL_SUPPORTS_RUMBLE  SDL_VERSION_ATLEAST(2, 0, 9)
#define SDL_SUPPORTS_SENSORS SDL_VERSION_ATLEAST(2, 0, 14)
/* the _L sensors: a Wii Remote's Nunchuk, the left Joy-Con of a pair */
#define SDL_SUPPORTS_SENSORS_L SDL_VERSION_ATLEAST(2, 26, 0)
#define SDL_SUPPORTS_TOUCHPAD SDL_VERSION_ATLEAST(2, 0, 14)
#define SDL_SUPPORTS_HIDAPI_WII SDL_VERSION_ATLEAST(2, 26, 0)
#define SDL_SUPPORTS_HIDAPI_PS3 SDL_VERSION_ATLEAST(2, 26, 0)

typedef struct _sdl2_joypad
{
   SDL_Joystick *joypad;
   SDL_GameController *controller;
   SDL_Haptic *haptic;
   SDL_JoystickID instance_id;
   int rumble_effect; /* -1 = not initialized, -2 = error/unsupported, -3 = use SDL_JoystickRumble instead of haptic */
   unsigned num_axes;
   unsigned num_buttons;
   unsigned num_hats;
   unsigned num_balls;
   uint16_t rumble[2];
   uint8_t touch_fingers; /* the first touchpad's, at most two */
} sdl2_joypad_t;

/* TODO/FIXME - static globals */
static sdl2_joypad_t sdl2_pads[MAX_USERS];
static bool sdl2_has_haptic             = false;

static const char *sdl2_joypad_name(unsigned pad)
{
   if (pad >= MAX_USERS)
      return NULL;

   if (sdl2_pads[pad].controller)
      return SDL_GameControllerName(sdl2_pads[pad].controller);
   return sdl2_pads[pad].joypad ? SDL_JoystickName(sdl2_pads[pad].joypad) : NULL;
}

static uint8_t sdl2_pad_get_button(sdl2_joypad_t *pad, unsigned button)
{
   /* TODO: see if a LUT like xinput_joypad.c's button_index_to_bitmap_code is needed. */
   if (pad->controller)
      return SDL_GameControllerGetButton(pad->controller, (SDL_GameControllerButton)button);
   return SDL_JoystickGetButton(pad->joypad, button);
}

static int16_t sdl2_pad_get_axis(sdl2_joypad_t *pad, unsigned axis)
{
   /* TODO: see if a rarch <-> sdl translation is needed. */
   if (pad->controller)
   {
      /* SDL's HIDAPI driver for PS3 controllers exposes additional axes
       * past the Controller API's six, representing pressure sensitive
       * buttons. */
      if (axis >= SDL_CONTROLLER_AXIS_MAX)
      {
         /* Ensure pressure sensitive buttons rest at 0, like triggers do. */
         int32_t pressure = SDL_JoystickGetAxis(pad->joypad, axis);
         return (int16_t)((pressure + 32768) / 2);
      }
      return SDL_GameControllerGetAxis(pad->controller, (SDL_GameControllerAxis)axis);
   }
   return SDL_JoystickGetAxis(pad->joypad, axis);
}

#if SDL_SUPPORTS_HIDAPI_PS3
static unsigned sdl2_pad_mapped_axis_count(sdl2_joypad_t *pad,
      int32_t vendor, int32_t product)
{
   /* 0x054c/0x0268 is a PS3 controller. */
   if (vendor  == 0x054c
       && product == 0x0268
       && SDL_GetHintBoolean(SDL_HINT_JOYSTICK_HIDAPI_PS3, SDL_FALSE))
   {
      int num_axes = SDL_JoystickNumAxes(pad->joypad);
      if (num_axes > SDL_CONTROLLER_AXIS_MAX)
         return (unsigned)num_axes;
   }
   return SDL_CONTROLLER_AXIS_MAX;
}
#endif

/* SDL adds by device index (which shifts on removal), but removes by
 * instance ID. Keep the frontend port stable while the handle is open. */
static unsigned sdl2_pad_find_instance(SDL_JoystickID instance_id)
{
   unsigned i;
   for (i = 0; i < MAX_USERS; i++)
      if (sdl2_pads[i].joypad && sdl2_pads[i].instance_id == instance_id)
         return i;
   return MAX_USERS;
}

static void sdl2_pad_connect(int device_index)
{
   unsigned id;
   sdl2_joypad_t *pad;
   int32_t product            = 0;
   int32_t vendor             = 0;
   SDL_JoystickGUID guid;
   uint16_t *guid_ptr         = NULL;
   SDL_JoystickID instance_id;
   SDL_JoystickID expected_id = -1;

   if (device_index < 0)
      return;
#if SDL_VERSION_ATLEAST(2, 0, 6)
   /* Startup enumeration and queued add events can name the same pad. */
   expected_id = SDL_JoystickGetDeviceInstanceID(device_index);
   if (expected_id < 0 || sdl2_pad_find_instance(expected_id) < MAX_USERS)
      return;
#endif
   for (id = 0; id < MAX_USERS; id++)
      if (!sdl2_pads[id].joypad)
         break;
   if (id == MAX_USERS)
      return;
   pad = &sdl2_pads[id];

   pad->instance_id = -1;
   if (SDL_IsGameController(device_index))
   {
      pad->controller = SDL_GameControllerOpen(device_index);
      if (pad->controller)
         pad->joypad = SDL_GameControllerGetJoystick(pad->controller);
   }
   else
      pad->joypad = SDL_JoystickOpen(device_index);

   if (!pad->joypad)
   {
      RARCH_ERR("[SDL] Couldn't open joystick #%d: %s.\n", device_index, SDL_GetError());
      goto reject;
   }

   /* Older SDL can only identify an open device. Also handle an index
    * changing between the lookup above and the open. */
   instance_id = SDL_JoystickInstanceID(pad->joypad);
   if (instance_id < 0 || (instance_id != expected_id
         && sdl2_pad_find_instance(instance_id) < MAX_USERS))
      goto reject;
   pad->instance_id = instance_id;

   guid       = SDL_JoystickGetGUID(pad->joypad);
   guid_ptr   = (uint16_t*)guid.data;
   vendor     = guid_ptr[2];
   product    = guid_ptr[4];
#ifdef WEBOS
   if (vendor == 0x9999 && product == 0x9999)
   {
      RARCH_WARN("[SDL] Ignoring pad #%d (vendor: %d; product: %d).\n", id, vendor, product);
      goto reject;
   }
#endif

   input_autoconfigure_connect_ex(
         sdl2_joypad_name(id),
         NULL, NULL,
         sdl2_joypad.ident,
         id,
         vendor,
         product,
         pad->controller ? AUTOCONF_FLAG_HAS_STANDARD_MAPPING : 0);

   if (pad->controller)
   {
      /* SDL_GameController internally supports all axis/button IDs, even if
       * the controller's mapping does not have a binding for it.
       *
       * So, we can claim to support all axes/buttons, and when we try to poll
       * an unbound ID, SDL simply returns the correct unpressed value.
       *
       * Expose hat 0 if present so autoconfigs / remap that bind h0up/... work when
       * the platform reports the D-pad as a joystick hat (webOS uhid).
       *
       * -flibit (num_hats note updated for hat fallback)
       */
      pad->num_buttons = SDL_CONTROLLER_BUTTON_MAX;
      pad->num_hats    = SDL_JoystickNumHats(pad->joypad) > 0 ? 1 : 0;
      pad->num_balls   = 0;
#if SDL_SUPPORTS_HIDAPI_PS3
      pad->num_axes = sdl2_pad_mapped_axis_count(pad, vendor, product);
      if (pad->num_axes > SDL_CONTROLLER_AXIS_MAX)
      {
         RARCH_LOG("[SDL] Pad #%u: reading %u pressure-sensitive button axes.\n",
               id, pad->num_axes - SDL_CONTROLLER_AXIS_MAX);
      }
#else
      pad->num_axes = SDL_CONTROLLER_AXIS_MAX;
#endif

      /* SDL Device supports Game Controller API. */
   }
   else
   {
      pad->num_axes    = SDL_JoystickNumAxes(pad->joypad);
      pad->num_buttons = SDL_JoystickNumButtons(pad->joypad);
      pad->num_hats    = SDL_JoystickNumHats(pad->joypad);
      pad->num_balls   = SDL_JoystickNumBalls(pad->joypad);
   }

   pad->haptic    = NULL;

   if (sdl2_has_haptic)
   {
      pad->haptic = SDL_HapticOpenFromJoystick(pad->joypad);

      if (!pad->haptic)
         RARCH_WARN("[SDL] Couldn't open haptic device of the joypad #%u: %s.\n",
               id, SDL_GetError());
   }

   pad->rumble_effect = -1;

   if (pad->haptic)
   {
      SDL_HapticEffect efx;
      efx.type = SDL_HAPTIC_LEFTRIGHT;
      efx.leftright.type = SDL_HAPTIC_LEFTRIGHT;
      efx.leftright.large_magnitude = efx.leftright.small_magnitude = 0x4000;
      efx.leftright.length = 5000;

      if (SDL_HapticEffectSupported(pad->haptic, &efx) == SDL_FALSE)
      {
         pad->rumble_effect = -2;
         RARCH_WARN("[SDL] Device #%u does not support leftright haptic effect.\n", id);
      }
   }
#if SDL_SUPPORTS_RUMBLE
   if (!pad->haptic || pad->rumble_effect == -2)
   {
      pad->rumble_effect = -3;
      RARCH_LOG("[SDL] Falling back to joystick rumble.\n");
   }
#endif
#if SDL_SUPPORTS_SENSORS
   if (pad->controller)
   {
      bool has_accel = SDL_GameControllerHasSensor(pad->controller, SDL_SENSOR_ACCEL);
      bool has_gyro  = SDL_GameControllerHasSensor(pad->controller, SDL_SENSOR_GYRO);
      if (has_accel || has_gyro)
         RARCH_LOG("[SDL] Pad #%u: found sensors (accel=%s, gyro=%s).\n",
               id,
               has_accel ? "yes" : "no",
               has_gyro  ? "yes" : "no");
   }
#endif
#if SDL_SUPPORTS_TOUCHPAD
   if (pad->controller && SDL_GameControllerGetNumTouchpads(pad->controller) > 0)
   {
      int fingers        = SDL_GameControllerGetNumTouchpadFingers(pad->controller, 0);
      pad->touch_fingers = (uint8_t)(fingers > INPUT_PAD_VIEW_TOUCHES
            ? INPUT_PAD_VIEW_TOUCHES : fingers > 0 ? fingers : 0);
   }
#endif
   return;

reject:
   if (pad->controller)
      SDL_GameControllerClose(pad->controller);
   else if (pad->joypad)
      SDL_JoystickClose(pad->joypad);
   memset(pad, 0, sizeof(*pad));
}

static void sdl2_pad_disconnect(unsigned id)
{
   if (sdl2_pads[id].haptic)
      SDL_HapticClose(sdl2_pads[id].haptic);

   if (sdl2_pads[id].controller)
   {
      SDL_GameControllerClose(sdl2_pads[id].controller);
      input_autoconfigure_disconnect(id, sdl2_joypad.ident);
   }
   else if (sdl2_pads[id].joypad)
   {
      SDL_JoystickClose(sdl2_pads[id].joypad);
      input_autoconfigure_disconnect(id, sdl2_joypad.ident);
   }

   memset(&sdl2_pads[id], 0, sizeof(sdl2_pads[id]));
}

static void sdl2_joypad_destroy(void)
{
   int i;
   for (i = 0; i < MAX_USERS; i++)
      sdl2_pad_disconnect(i);

   memset(sdl2_pads, 0, sizeof(sdl2_pads));
}

static void *sdl2_joypad_init(void *data)
{
   unsigned i;
   unsigned num_sticks;
   uint32_t sdl_subsystem_flags = SDL_WasInit(0);

   /* Initialise controller subsystem, if required */
   if (sdl_subsystem_flags == 0)
   {
      if (SDL_Init(SDL_INIT_GAMECONTROLLER) < 0)
         return NULL;
   }
   else if ((sdl_subsystem_flags & SDL_INIT_GAMECONTROLLER) == 0)
   {
      if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) < 0)
         return NULL;
   }

   sdl2_has_haptic = false;

   /* Initialise haptic subsystem, if required */
   if ((sdl_subsystem_flags & SDL_INIT_HAPTIC) == 0)
   {
      if (SDL_InitSubSystem(SDL_INIT_HAPTIC) < 0)
         RARCH_WARN("[SDL] Failed to initialize haptic device support: %s.\n",
               SDL_GetError());
      else
         sdl2_has_haptic = true;
   }
   else
      sdl2_has_haptic = true;

#if SDL_SUPPORTS_RUMBLE
   /* enable extended hid reports to support ps4/ps5 rumble over bluetooth */
   SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_PS4_RUMBLE, "1");
#endif
#if SDL_SUPPORTS_HIDAPI_WII
   /* enable HIDAPI Wii driver for accelerometer/gyro support */
   SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_WII, "1");
#endif

   memset(sdl2_pads, 0, sizeof(sdl2_pads));

   num_sticks = SDL_NumJoysticks();
   if (num_sticks > MAX_USERS)
      num_sticks = MAX_USERS;

   for (i = 0; i < num_sticks; i++)
      sdl2_pad_connect(i);

   return (void*)-1;
}

static int32_t sdl2_joypad_button_state(
      sdl2_joypad_t *pad,
      unsigned port, uint16_t joykey)
{
   unsigned hat_dir = GET_HAT_DIR(joykey);
   /* Check hat. */
   if (hat_dir)
   {
      uint8_t  dir;
      uint16_t hat  = GET_HAT(joykey);

      if (hat >= pad->num_hats)
         return 0;

      dir = SDL_JoystickGetHat(pad->joypad, hat);

      switch (hat_dir)
      {
         case HAT_UP_MASK:
            return (dir & SDL_HAT_UP);
         case HAT_DOWN_MASK:
            return (dir & SDL_HAT_DOWN);
         case HAT_LEFT_MASK:
            return (dir & SDL_HAT_LEFT);
         case HAT_RIGHT_MASK:
            return (dir & SDL_HAT_RIGHT);
         default:
            break;
      }
      /* hat requested and no hat button down */
   }
   else if (joykey < pad->num_buttons)
      return sdl2_pad_get_button(pad, joykey);
   return 0;
}

static int32_t sdl2_joypad_button(unsigned port, uint16_t joykey)
{
   sdl2_joypad_t *pad                   = (sdl2_joypad_t*)&sdl2_pads[port];
   if (!pad || !pad->joypad)
      return 0;
   if (port >= MAX_USERS)
      return 0;
   return sdl2_joypad_button_state(pad, port, joykey);
}

/* Every plain button of the pad at once, as sdl2_joypad_button()
 * gives them one by one; hats are read through sdl2_joypad_button()
 * with a hat key. This is what lets the frontend copy the pad once a
 * poll (the snapshot bridge in input_driver.c): a core that reads its
 * buttons one at a time made a call into SDL for each, and now this
 * is the one walk of them a poll. */
static void sdl2_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   unsigned i, n;
   sdl2_joypad_t *pad;

   BIT256_CLEAR_ALL_PTR(state);
   if (port >= MAX_USERS)
      return;
   pad = (sdl2_joypad_t*)&sdl2_pads[port];
   if (!pad->joypad)
      return;
   n = (pad->num_buttons < 256) ? pad->num_buttons : 256;
   for (i = 0; i < n; i++)
      if (sdl2_pad_get_button(pad, i))
         BIT256_SET_PTR(state, i);
}

static int16_t sdl2_joypad_axis_state(
      sdl2_joypad_t *pad,
      unsigned port, uint32_t joyaxis)
{
   if (AXIS_NEG_GET(joyaxis) < pad->num_axes)
   {
      int16_t val  = sdl2_pad_get_axis(pad, AXIS_NEG_GET(joyaxis));
      if (val < 0)
      {
         /* Clamp - -0x8000 can cause trouble if we later abs() it. */
         if (val < -0x7fff)
            return -0x7fff;
         return val;
      }
   }
   else if (AXIS_POS_GET(joyaxis) < pad->num_axes)
   {
      int16_t val  = sdl2_pad_get_axis(pad, AXIS_POS_GET(joyaxis));
      if (val > 0)
         return val;
   }

   return 0;
}

static int16_t sdl2_joypad_axis(unsigned port, uint32_t joyaxis)
{
   sdl2_joypad_t *pad = (sdl2_joypad_t*)&sdl2_pads[port];
   if (!pad || !pad->joypad)
      return false;
   return sdl2_joypad_axis_state(pad, port, joyaxis);
}

static int16_t sdl2_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   int i;
   int16_t ret                          = 0;
   uint16_t port_idx                    = joypad_info->joy_idx;
   sdl2_joypad_t *pad                   = (sdl2_joypad_t*)&sdl2_pads[port_idx];

   if (!pad || !pad->joypad)
      return 0;
   if (port_idx >= MAX_USERS)
      return 0;

   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      const uint64_t joykey  = joykeys[i];
      const uint32_t joyaxis = joyaxes[i];
      if (
               (uint16_t)joykey != NO_BTN
            && sdl2_joypad_button_state(pad, port_idx, (uint16_t)joykey)
         )
         ret |= ( 1 << i);
      else if (joyaxis != AXIS_NONE &&
            ((float)abs(sdl2_joypad_axis_state(pad, port_idx, joyaxis))
             / 0x8000) > joypad_info->axis_threshold)
         ret |= (1 << i);
   }

   return ret;
}

static void sdl2_joypad_poll(void)
{
   SDL_Event events[8];
   int count, i;

   SDL_PumpEvents();

   while ((count = SDL_PeepEvents(events, sizeof(events) / sizeof(events[0]),
            SDL_GETEVENT, SDL_JOYDEVICEADDED, SDL_JOYDEVICEREMOVED)) > 0)
   {
      for (i = 0; i < count; i++)
      {
         switch (events[i].type)
         {
            case SDL_JOYDEVICEADDED:
               sdl2_pad_connect(events[i].jdevice.which);
               break;
            case SDL_JOYDEVICEREMOVED:
            {
               unsigned id = sdl2_pad_find_instance(events[i].jdevice.which);
               if (id < MAX_USERS)
                  sdl2_pad_disconnect(id);
            }
               break;
         }
      }
   }

   /* Leave hotplug events queued after the last peep for the next poll. */
   SDL_FlushEvents(SDL_JOYAXISMOTION, SDL_JOYBUTTONUP);
   SDL_FlushEvents(SDL_JOYDEVICEREMOVED + 1, SDL_CONTROLLERDEVICEREMAPPED);
}

static bool sdl2_joypad_set_rumble(unsigned pad, enum retro_rumble_effect effect, uint16_t strength)
{
   sdl2_joypad_t *joypad;
   uint16_t low, high;

   if (pad >= MAX_USERS || (effect != RETRO_RUMBLE_STRONG
         && effect != RETRO_RUMBLE_WEAK))
      return false;
   joypad = &sdl2_pads[pad];
   if (!joypad->joypad)
      return false;

   /* SDL takes both motors together, libretro sets one at a time. */
   low  = effect == RETRO_RUMBLE_STRONG ? strength : joypad->rumble[RETRO_RUMBLE_STRONG];
   high = effect == RETRO_RUMBLE_WEAK   ? strength : joypad->rumble[RETRO_RUMBLE_WEAK];

#if SDL_SUPPORTS_RUMBLE
   if (joypad->rumble_effect == -3)
   {
      if (SDL_JoystickRumble(joypad->joypad, low, high, 5000) < 0)
      {
         RARCH_WARN("[SDL] Failed to rumble joypad %u: %s.\n",
                    pad, SDL_GetError());
         joypad->rumble_effect = -2;
         return false;
      }
      joypad->rumble[effect] = strength;
      return true;
   }
#endif

   if (!joypad->haptic || joypad->rumble_effect < -1)
      return false;

   /* Reuse the uploaded effect, but always restart its finite duration. */
   if (joypad->rumble_effect == -1 || joypad->rumble[effect] != strength)
   {
      SDL_HapticEffect efx;
      efx.leftright.type            = SDL_HAPTIC_LEFTRIGHT;
      efx.leftright.length          = 5000;
      efx.leftright.large_magnitude = low;
      efx.leftright.small_magnitude = high;

      if (joypad->rumble_effect == -1)
      {
         joypad->rumble_effect = SDL_HapticNewEffect(joypad->haptic, &efx);
         if (joypad->rumble_effect < 0)
         {
            RARCH_WARN("[SDL] Failed to create rumble effect for joypad %u: %s.\n",
                       pad, SDL_GetError());
            joypad->rumble_effect = -2;
            return false;
         }
      }
      else if (SDL_HapticUpdateEffect(joypad->haptic, joypad->rumble_effect, &efx) < 0)
         return false;
      joypad->rumble[effect] = strength;
   }

   if (SDL_HapticRunEffect(joypad->haptic, joypad->rumble_effect, 1) < 0)
   {
      RARCH_WARN("[SDL] Failed to set rumble effect on joypad %u: %s.\n",
                          pad, SDL_GetError());
      return false;
   }

   return true;
}

static bool sdl2_joypad_set_sensor_state(unsigned pad, enum retro_sensor_action action, unsigned rate)
{
   sdl2_joypad_t *joypad = (sdl2_joypad_t*)&sdl2_pads[pad];
   (void)joypad; /* maybe unused */

   /* sensor sub-device 1 (RETRO_SENSOR_SUBDEVICE): the part in the
    * left hand */
   if (RETRO_SENSOR_INDEX(action))
   {
#if SDL_SUPPORTS_SENSORS_L
      unsigned base = RETRO_SENSOR_BASE(action);
      SDL_SensorType type;
      if (RETRO_SENSOR_INDEX(action) != 1)
         return false;
      if (     base == RETRO_SENSOR_GYROSCOPE_ENABLE
            || base == RETRO_SENSOR_GYROSCOPE_DISABLE)
         type = SDL_SENSOR_GYRO_L;
      else if (base == RETRO_SENSOR_ACCELEROMETER_ENABLE
            || base == RETRO_SENSOR_ACCELEROMETER_DISABLE)
         type = SDL_SENSOR_ACCEL_L;
      else
         return false;
      if (SDL_GameControllerHasSensor(joypad->controller, type))
         return !SDL_GameControllerSetSensorEnabled(joypad->controller, type,
               (SDL_bool)(   base == RETRO_SENSOR_GYROSCOPE_ENABLE
                          || base == RETRO_SENSOR_ACCELEROMETER_ENABLE));
#endif
      return false;
   }

   switch (action)
   {
#if SDL_SUPPORTS_SENSORS
      case RETRO_SENSOR_GYROSCOPE_DISABLE:
      case RETRO_SENSOR_GYROSCOPE_ENABLE:
         if (SDL_GameControllerHasSensor(joypad->controller, SDL_SENSOR_GYRO))
            return !SDL_GameControllerSetSensorEnabled(joypad->controller, SDL_SENSOR_GYRO,
                  (SDL_bool)(action == RETRO_SENSOR_GYROSCOPE_ENABLE));
         else
            return false;

      case RETRO_SENSOR_ACCELEROMETER_DISABLE:
      case RETRO_SENSOR_ACCELEROMETER_ENABLE:
         if (SDL_GameControllerHasSensor(joypad->controller, SDL_SENSOR_ACCEL))
            return !SDL_GameControllerSetSensorEnabled(joypad->controller, SDL_SENSOR_ACCEL,
                  (SDL_bool)(action == RETRO_SENSOR_ACCELEROMETER_ENABLE));
         else
            return false;
#endif

      default:
         return false;
   }
   return false;
}

static bool sdl2_joypad_get_sensor_input(unsigned pad, unsigned id, float *value)
{
#if SDL_SUPPORTS_SENSORS
   sdl2_joypad_t *joypad = (sdl2_joypad_t*)&sdl2_pads[pad];
   SDL_SensorType sensor_type;
   float sensor_data[3];
   unsigned idx = RETRO_SENSOR_INDEX(id);

   if (!joypad->controller)
      return false;
#if SDL_SUPPORTS_SENSORS_L
   if (idx > 1)
      return false;
#else
   if (idx)
      return false;
#endif
   id = RETRO_SENSOR_BASE(id);

   if ((id >= RETRO_SENSOR_ACCELEROMETER_X) && (id <= RETRO_SENSOR_ACCELEROMETER_Z))
      sensor_type = SDL_SENSOR_ACCEL;
   else if ((id >= RETRO_SENSOR_GYROSCOPE_X) && (id <= RETRO_SENSOR_GYROSCOPE_Z))
      sensor_type = SDL_SENSOR_GYRO;
   else
      return false;
#if SDL_SUPPORTS_SENSORS_L
   if (idx)
      sensor_type = sensor_type == SDL_SENSOR_ACCEL
         ? SDL_SENSOR_ACCEL_L : SDL_SENSOR_GYRO_L;
#endif

   if (SDL_GameControllerGetSensorData(joypad->controller, sensor_type, sensor_data, 3) < 0)
      return false;

   switch (id)
   {
      case RETRO_SENSOR_ACCELEROMETER_X:
         *value = sensor_data[0] / SDL_STANDARD_GRAVITY;
         break;
      case RETRO_SENSOR_ACCELEROMETER_Y:
         *value = sensor_data[2] / SDL_STANDARD_GRAVITY;
         break;
      case RETRO_SENSOR_ACCELEROMETER_Z:
         *value = sensor_data[1] / SDL_STANDARD_GRAVITY;
         break;
      case RETRO_SENSOR_GYROSCOPE_X:
         *value = sensor_data[0];
         break;
      case RETRO_SENSOR_GYROSCOPE_Y:
         *value = -sensor_data[2];
         break;
      case RETRO_SENSOR_GYROSCOPE_Z:
         *value = sensor_data[1];
         break;
   }

   return true;
#else
   return false;
#endif
}

#if SDL_SUPPORTS_TOUCHPAD
static bool sdl2_joypad_get_touchpad(unsigned pad, input_pad_view_t *view)
{
   unsigned i;
   uint8_t down = 0;
   SDL_GameController *controller;

   if (     pad >= MAX_USERS
         || !(controller = sdl2_pads[pad].controller)
         || !sdl2_pads[pad].touch_fingers)
      return false;

   for (i = 0; i < sdl2_pads[pad].touch_fingers; i++)
   {
      Uint8 on;
      float x, y;
      if (     !SDL_GameControllerGetTouchpadFinger(controller, 0, (int)i,
                  &on, &x, &y, NULL)
            && on)
      {
         /* 0..1 across, as -0x7fff..0x7fff */
         int32_t tx      = (int32_t)(x * 65534.0f) - 0x7fff;
         int32_t ty      = (int32_t)(y * 65534.0f) - 0x7fff;
         view->touch[i]  = (uint32_t)(uint16_t)(int16_t)tx
                         | ((uint32_t)(uint16_t)(int16_t)ty << 16);
         down           |= (uint8_t)(1 << i);
      }
   }
   if (SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_TOUCHPAD))
      down |= INPUT_PAD_TOUCH_PRESS;
   view->touch_down = down;
   return true;
}
#endif

static bool sdl2_joypad_query_pad(unsigned pad)
{
   return pad < MAX_USERS && sdl2_pads[pad].joypad;
}

input_device_driver_t sdl2_joypad = {
   sdl2_joypad_init,
   sdl2_joypad_query_pad,
   sdl2_joypad_destroy,
   sdl2_joypad_button,
   sdl2_joypad_state,
   sdl2_joypad_get_buttons,
   sdl2_joypad_axis,
   sdl2_joypad_poll,
   sdl2_joypad_set_rumble,
   NULL,                   /* set_rumble_gain */
   sdl2_joypad_set_sensor_state,
   sdl2_joypad_get_sensor_input,
   sdl2_joypad_name,
   "sdl2",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   NULL, /* view */
#if SDL_SUPPORTS_TOUCHPAD
   sdl2_joypad_get_touchpad
#else
   NULL  /* get_touchpad */
#endif
};
