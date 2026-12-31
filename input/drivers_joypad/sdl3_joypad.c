/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2014-2017 - Higor Euripedes
 *  Copyright (C)      2023 - Carlo Refice
 *  Copyright (C)      2026 - Rob Loach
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
#include <stdlib.h>
#include <string.h>

#include <SDL3/SDL.h>

#include <streams/file_stream.h>
#include <file/file_path.h>

#include "../input_driver.h"
#include "../../configuration.h"
#include "../../gfx/common/sdl3_common.h"
#include "../../tasks/tasks_internal.h"
#include "../../verbosity.h"

typedef struct _sdl3_joypad
{
   SDL_Joystick   *joypad;
   SDL_Gamepad    *gamepad;
   SDL_JoystickID  jid; /* 0 = Invalid ID */
   unsigned        num_axes;
   unsigned        num_buttons;
   unsigned        num_hats;
   uint16_t        rumble_gain; /* 0-100 */
   uint16_t        rumble[2];   /* raw magnitude per retro_rumble_effect (strong/weak) */
   bool            sensor_accel; /* Whether or not the sensor has been connected. */
   bool            sensor_gyro;
   /* sensor sub-device 1 (RETRO_SENSOR_SUBDEVICE): the part in the left
    * hand, a Wii Remote's Nunchuk or the left Joy-Con of a pair, which
    * SDL reports as its _L sensors */
   bool            sensor_accel_l;
   bool            sensor_gyro_l;
   uint8_t         touch_fingers; /* the first touchpad's, at most two */
} sdl3_joypad_t;

/**
 * The static global for the active joypads.
 *
 * @todo Move away from static globals.
 */
static sdl3_joypad_t sdl3_joypads[MAX_USERS];

/* The player each slot's lights show, as set_player() told it, from 1;
 * 0 for none, SDL3_PLAYER_UNTOLD for the slot's own. Kept across a
 * disconnect, so a pad plugged in there is lit as it starts. */
#define SDL3_PLAYER_UNTOLD 0xFF
static uint8_t sdl3_joypad_players[MAX_USERS];

static const uint8_t sdl3_joypad_led[MAX_USERS][3] = {
   {   0,   0, 255 }, /* Blue */
   { 255,   0,   0 }, /* Red */
   {   0, 255,   0 }, /* Green */
   { 255, 255,   0 }, /* Yellow */
   {   0, 255, 255 }, /* Cyan */
   { 255,   0, 255 }, /* Magenta */
   {   0,   0, 128 }, /* Navy */
   { 128,   0,   0 }, /* Maroon */
   {   0, 128,   0 }, /* Dark Green */
   { 128, 128,   0 }, /* Olive */
   {   0, 128, 128 }, /* Teal */
   { 128,   0, 128 }, /* Purple */
   { 128, 128, 255 }, /* Sky Blue */
   { 255, 128, 128 }, /* Light Pink */
   { 255, 255, 255 }, /* White */
   { 128, 128, 128 }  /* Gray */
};

static const char *sdl3_joypad_name(unsigned pad)
{
   if (pad >= MAX_USERS || !sdl3_joypads[pad].jid)
      return NULL;

   if (sdl3_joypads[pad].gamepad)
      return SDL_GetGamepadName(sdl3_joypads[pad].gamepad);
   else if (sdl3_joypads[pad].joypad)
      return SDL_GetJoystickName(sdl3_joypads[pad].joypad);
   return NULL;
}

static uint8_t sdl3_joypad_get_button(sdl3_joypad_t *pad, unsigned button)
{
   if (pad->gamepad)
      return (uint8_t)SDL_GetGamepadButton(pad->gamepad, (SDL_GamepadButton)button);
   else if (pad->joypad)
      return (uint8_t)SDL_GetJoystickButton(pad->joypad, (int)button);
   return 0;
}

static uint8_t sdl3_joypad_get_hat(sdl3_joypad_t *pad, unsigned hat)
{
   /* Gamepads don't have hats, so we can pass this in directly for the Joystick. */
   return SDL_GetJoystickHat(pad->joypad, hat);
}

static int16_t sdl3_joypad_get_axis(sdl3_joypad_t *pad, unsigned axis)
{
   if (pad->gamepad)
   {
      /* SDL's HIDAPI driver for PS3 controllers exposes additional axes
       * past the Gamepad API's six, representing pressure sensitive
       * buttons. */
      if (axis >= SDL_GAMEPAD_AXIS_COUNT)
      {
         /* Ensure pressure sensitive buttons rest at 0, like triggers do. */
         int32_t pressure = SDL_GetJoystickAxis(pad->joypad, (int)axis);
         return (int16_t)((pressure + 32768) / 2);
      }
      return SDL_GetGamepadAxis(pad->gamepad, (SDL_GamepadAxis)axis);
   }
   else if (pad->joypad)
      return SDL_GetJoystickAxis(pad->joypad, (int)axis);
   return 0;
}

/* A PS3 controller (0x054c/0x0268) with more axes than a gamepad's six
 * is under SDL's own driver for it, which gives ten more: how hard its
 * buttons are pressed. The axes are what says so, not the hint that
 * turns the driver on: its default is SDL's and differs by platform
 * (on for macOS, off elsewhere), and asking for it with a default of
 * off said no on macOS, where the axes were there. */
static unsigned sdl3_joypad_mapped_axis_count(SDL_Joystick *joypad,
      int32_t vendor, int32_t product)
{
   if (vendor  == 0x054c
       && product == 0x0268)
   {
      int num_axes = SDL_GetNumJoystickAxes(joypad);
      if (num_axes > SDL_GAMEPAD_AXIS_COUNT)
         return (unsigned)num_axes;
   }
   return SDL_GAMEPAD_AXIS_COUNT;
}

static bool sdl3_joypad_set_rumble_gain(unsigned pad, unsigned gain)
{
   if (pad >= MAX_USERS)
      return false;

   sdl3_joypads[pad].rumble_gain = (gain > 100) ? 100 : gain;
   return true;
}

/* Shows the slot's player on the pad: its player number, and its LED
 * in that player's colour. The slot's own until set_player() says. */
static void sdl3_joypad_show_player(unsigned slot)
{
   SDL_Joystick *joypad = sdl3_joypads[slot].joypad;
   unsigned player      = sdl3_joypad_players[slot] == SDL3_PLAYER_UNTOLD
      ? slot + 1 : sdl3_joypad_players[slot];

   if (!joypad)
      return;
   if (SDL_GetJoystickPlayerIndex(joypad) != (int)player - 1)
      SDL_SetJoystickPlayerIndex(joypad, (int)player - 1);
   if (player > 0 && player <= MAX_USERS)
      SDL_SetJoystickLED(joypad, sdl3_joypad_led[player - 1][0],
            sdl3_joypad_led[player - 1][1], sdl3_joypad_led[player - 1][2]);
   else
      SDL_SetJoystickLED(joypad, 0, 0, 0);
}

/* The gamepad subsystem is SDL's own, not the video driver's */
static bool sdl3_joypad_survives_video(void)
{
   return SDL_WasInit(SDL_INIT_GAMEPAD) != 0;
}

static void sdl3_joypad_set_player(unsigned pad, unsigned player)
{
   if (pad >= MAX_USERS)
      return;
   if (player > MAX_USERS)
      player = 0;
   if (sdl3_joypad_players[pad] == player)
      return;
   sdl3_joypad_players[pad] = (uint8_t)player;
   if (sdl3_joypads[pad].jid)
      sdl3_joypad_show_player(pad);
}

static void sdl3_joypad_connect(SDL_JoystickID jid)
{
   int i;
   int slot              = -1;
   int32_t vendor        = 0;
   int32_t product       = 0;
   sdl3_joypad_t *pad    = NULL;
   SDL_Gamepad  *gamepad = NULL;
   SDL_Joystick *joypad  = NULL;

   /* Protect against connecting an already connected device. */
   for (i = 0; i < MAX_USERS; i++)
      if (sdl3_joypads[i].jid == jid)
         return;

   /* Connect to the device. */
   if (SDL_IsGamepad(jid))
   {
      gamepad = SDL_OpenGamepad(jid);
      if (gamepad)
         joypad = SDL_GetGamepadJoystick(gamepad);

      if (!gamepad || !joypad)
      {
         RARCH_WARN("[SDL3] Couldn't open gamepad %" SDL_PRIu32 ", opening it as a joystick: %s.\n",
               jid, SDL_GetError());
         if (gamepad)
            SDL_CloseGamepad(gamepad);
         gamepad = NULL;
         joypad  = NULL;
      }
   }

   if (!joypad)
   {
      joypad = SDL_OpenJoystick(jid);
      if (!joypad)
      {
         RARCH_ERR("[SDL3] Couldn't open joystick %" SDL_PRIu32 ": %s.\n", jid, SDL_GetError());
         return;
      }
   }

   /* Gamepads allow restoring the player index, so re-use that for the slot if possible. */
   if (gamepad)
   {
      int player = SDL_GetGamepadPlayerIndex(gamepad);
      if (player >= 0 && player < MAX_USERS && !sdl3_joypads[player].jid)
         slot = player;
   }

   /* Fallback to the first free slot. */
   if (slot < 0)
   {
      for (i = 0; i < MAX_USERS; i++)
      {
         if (!sdl3_joypads[i].jid)
         {
            slot = i;
            break;
         }
      }
   }

   /* Fail if a slot is still not found. */
   if (slot < 0)
   {
      RARCH_WARN("[SDL3] No free joypad slots for joystick %" SDL_PRIu32 ".\n", jid);
      if (gamepad)
         SDL_CloseGamepad(gamepad);
      else
         SDL_CloseJoystick(joypad);
      return;
   }

   pad          = &sdl3_joypads[slot];
   pad->jid     = jid;
   pad->gamepad = gamepad;
   pad->joypad  = joypad;

   /* Seed the rumble gain from the saved setting so it applies on connect. */
   {
      sdl3_joypad_set_rumble_gain((unsigned int)slot, input_config_get_rumble_gain());
   }

   if (gamepad)
   {
      vendor  = SDL_GetGamepadVendor(gamepad);
      product = SDL_GetGamepadProduct(gamepad);

#ifdef WEBOS
      /* The slot keeps its sensor state, as on a disconnect. */
      if (vendor == 0x9999 && product == 0x9999)
      {
         RARCH_WARN("[SDL3] Ignoring pad #%" SDL_PRIu32 " (vendor: %d; product: %d).\n",
               jid, vendor, product);
         SDL_CloseGamepad(gamepad);
         pad->jid     = 0;
         pad->gamepad = NULL;
         pad->joypad  = NULL;
         return;
      }
#endif
   }
   else
   {
      vendor = SDL_GetJoystickVendor(joypad);
      product = SDL_GetJoystickProduct(joypad);
   }

   sdl3_joypad_show_player((unsigned)slot);

   input_autoconfigure_connect_ex(
         sdl3_joypad_name(slot),
         NULL,
         SDL_GetJoystickPath(joypad),
         sdl3_joypad.ident,
         slot,
         vendor,
         product,
         gamepad ? AUTOCONF_FLAG_HAS_STANDARD_MAPPING : 0); /* An open SDL_Gamepad always has a normalized mapping */

   if (gamepad)
   {
      /* SDL_Gamepad internally supports all axis/button IDs, even if
       * the controller's mapping does not have a binding for it.
       *
       * So, we can claim to support all axes/buttons, and when we try to poll
       * an unbound ID, SDL simply returns the correct unpressed value.
       *
       * Note that, in addition to 0 trackballs, we also have 0 hats. This is
       * because the d-pad is in the button list, as the last 4 enum entries.
       *
       * -flibit
       */
      pad->num_buttons = SDL_GAMEPAD_BUTTON_COUNT;
      pad->num_hats    = 0;
      pad->num_axes = sdl3_joypad_mapped_axis_count(joypad, vendor, product);
      if (pad->num_axes > SDL_GAMEPAD_AXIS_COUNT)
      {
         RARCH_LOG("[SDL3] Pad #%d: reading %u pressure-sensitive button axes.\n",
               slot, pad->num_axes - SDL_GAMEPAD_AXIS_COUNT);
      }
   }
   else
   {
      /* These can return -1 on error, so protect accordingly. */
      int num_axes     = SDL_GetNumJoystickAxes(joypad);
      int num_buttons  = SDL_GetNumJoystickButtons(joypad);
      int num_hats     = SDL_GetNumJoystickHats(joypad);
      pad->num_axes    = (num_axes    > 0) ? (unsigned)num_axes    : 0;
      pad->num_buttons = (num_buttons > 0) ? (unsigned)num_buttons : 0;
      pad->num_hats    = (num_hats    > 0) ? (unsigned)num_hats    : 0;
   }

   if (gamepad)
   {
      bool has_accel = SDL_GamepadHasSensor(gamepad, SDL_SENSOR_ACCEL);
      bool has_gyro  = SDL_GamepadHasSensor(gamepad, SDL_SENSOR_GYRO);
      if (has_accel || has_gyro)
         RARCH_LOG("[SDL3] Pad #%d: found sensors (accel=%s, gyro=%s).\n",
               slot,
               has_accel ? "yes" : "no",
               has_gyro  ? "yes" : "no");

      /* Restore any sensor state that was requested before connecting,
       * e.g. when the pad is unplugged and plugged back in. */
      if (has_accel && pad->sensor_accel)
         SDL_SetGamepadSensorEnabled(gamepad, SDL_SENSOR_ACCEL, true);
      if (has_gyro && pad->sensor_gyro)
         SDL_SetGamepadSensorEnabled(gamepad, SDL_SENSOR_GYRO, true);
      if (pad->sensor_accel_l && SDL_GamepadHasSensor(gamepad, SDL_SENSOR_ACCEL_L))
         SDL_SetGamepadSensorEnabled(gamepad, SDL_SENSOR_ACCEL_L, true);
      if (pad->sensor_gyro_l && SDL_GamepadHasSensor(gamepad, SDL_SENSOR_GYRO_L))
         SDL_SetGamepadSensorEnabled(gamepad, SDL_SENSOR_GYRO_L, true);

      if (SDL_GetNumGamepadTouchpads(gamepad) > 0)
      {
         int fingers        = SDL_GetNumGamepadTouchpadFingers(gamepad, 0);
         pad->touch_fingers = (uint8_t)(fingers > INPUT_PAD_VIEW_TOUCHES
               ? INPUT_PAD_VIEW_TOUCHES : fingers > 0 ? fingers : 0);
      }
   }
}

static void sdl3_joypad_disconnect(SDL_JoystickID jid)
{
   int i;

   for (i = 0; i < MAX_USERS; i++)
   {
      if (sdl3_joypads[i].jid != jid)
         continue;

      if (sdl3_joypads[i].gamepad) {
         SDL_SetGamepadPlayerIndex(sdl3_joypads[i].gamepad, -1);
         SDL_CloseGamepad(sdl3_joypads[i].gamepad);
      }
      else if (sdl3_joypads[i].joypad)
         SDL_CloseJoystick(sdl3_joypads[i].joypad);

      input_autoconfigure_disconnect(i, sdl3_joypad.ident);

      /* Keep the requested sensor state so it can be restored on reconnect. */
      {
         bool sensor_accel   = sdl3_joypads[i].sensor_accel;
         bool sensor_gyro    = sdl3_joypads[i].sensor_gyro;
         bool sensor_accel_l = sdl3_joypads[i].sensor_accel_l;
         bool sensor_gyro_l  = sdl3_joypads[i].sensor_gyro_l;
         memset(&sdl3_joypads[i], 0, sizeof(sdl3_joypads[i]));
         sdl3_joypads[i].sensor_accel   = sensor_accel;
         sdl3_joypads[i].sensor_gyro    = sensor_gyro;
         sdl3_joypads[i].sensor_accel_l = sensor_accel_l;
         sdl3_joypads[i].sensor_gyro_l  = sensor_gyro_l;
      }
      return;
   }
}

static void sdl3_joypad_destroy(void)
{
   int i;

   for (i = 0; i < MAX_USERS; i++)
   {
      if (sdl3_joypads[i].gamepad)
         SDL_CloseGamepad(sdl3_joypads[i].gamepad);
      else if (sdl3_joypads[i].joypad)
         SDL_CloseJoystick(sdl3_joypads[i].joypad);
   }

   memset(sdl3_joypads, 0, sizeof(sdl3_joypads));
   SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

/**
 * Attempts to load SDL_GameControllerDB from the autoconfig directory.
 *
 * @return The number of loaded configs.
 * @see https://github.com/mdqinc/SDL_GameControllerDB
 */
static int sdl3_joypad_load_gamecontrollerdb(void)
{
   const char *autoconfig_dir = input_config_get_autoconfig_dir();
   char path[PATH_MAX_LENGTH];
   void *buf = NULL;
   int64_t len = 0;
   int num_mappings = 0;
   SDL_IOStream *io;

   path[0] = '\0';
   if (autoconfig_dir && *autoconfig_dir)
   {
      fill_pathname_join_special(path, autoconfig_dir,
            "sdl3/gamecontrollerdb.cfg", sizeof(path));
      filestream_read_file(path, &buf, &len);
   }
#if defined(__linux__) && !defined(ANDROID)
   /* A local mapping file takes precedence over the AppImage copy. */
   if (!buf)
   {
      const char *appdir = getenv("APPDIR");
      if (appdir && *appdir)
      {
         fill_pathname_join_special(path, appdir,
               "usr/share/libretro/autoconfig/sdl3/gamecontrollerdb.cfg", sizeof(path));
         filestream_read_file(path, &buf, &len);
      }
   }
#endif
   if (!path[0])
      return 0;
   if (!buf || len <= 0)
   {
      free(buf);
      RARCH_WARN("[SDL3] Failed to load gamepad mappings from \"%s\".\n", path);
      return 0;
   }

   io = SDL_IOFromConstMem(buf, (size_t)len);
   num_mappings = SDL_AddGamepadMappingsFromIO(io, true);
   if (num_mappings >= 0)
      RARCH_LOG("[SDL3] Loaded %d gamepad mappings from \"%s\".\n", num_mappings, path);
   else
      RARCH_WARN("[SDL3] Failed to load gamepad mappings from \"%s\": %s.\n", path, SDL_GetError());
   free(buf);
   return num_mappings;
}

/**
 * Initializes the SDL3 Joypad system, and loads the GameController DB.
 */
static void *sdl3_joypad_init(void *data)
{
   SDL_InitFlags sdl_subsystem_flags;

#if SDL_VERSION_ATLEAST(3, 2, 0)
   /* Gamepad driver hints. */
   SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_WII, "1");
#endif
   /* input_joypad_background gates unfocused pads in the frontend. */
   SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");

   sdl_subsystem_flags = SDL_WasInit(0);

   if (sdl_subsystem_flags == 0)
   {
      if (!SDL_Init(SDL_INIT_GAMEPAD))
         return NULL;
   }
   else if ((sdl_subsystem_flags & SDL_INIT_GAMEPAD) == 0)
   {
      if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
         return NULL;
   }

   /* Set the initial state of the joypad system. */
   memset(sdl3_joypads, 0, sizeof(sdl3_joypads));
   memset(sdl3_joypad_players, SDL3_PLAYER_UNTOLD, sizeof(sdl3_joypad_players));
   sdl3_joypad_load_gamecontrollerdb();

   /* Ensure we know about any already connected devices. */
   {
      int i;
      int num_joysticks = 0;
      SDL_JoystickID *joysticks = SDL_GetJoysticks(&num_joysticks);
      if (joysticks)
      {
         for (i = 0; i < num_joysticks; i++)
            sdl3_joypad_connect(joysticks[i]);
         SDL_free(joysticks);
      }
   }

   return (void*)-1;
}

static int32_t sdl3_joypad_button_state(sdl3_joypad_t *pad, uint16_t joykey)
{
   unsigned hat_dir = GET_HAT_DIR(joykey);

   if (hat_dir)
   {
      uint8_t  dir;
      uint16_t hat = GET_HAT(joykey);

      if (hat >= pad->num_hats)
         return 0;

      dir = sdl3_joypad_get_hat(pad, hat);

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
      return sdl3_joypad_get_button(pad, joykey);

   return 0;
}

static int32_t sdl3_joypad_button(unsigned port, uint16_t joykey)
{
   if (port >= MAX_USERS)
      return 0;

   if (!sdl3_joypads[port].joypad)
      return 0;

   return sdl3_joypad_button_state(&sdl3_joypads[port], joykey);
}

/* Every plain button of the pad at once, as sdl3_joypad_button()
 * gives them one by one; hats are read through sdl3_joypad_button()
 * with a hat key. This is what lets the frontend copy the pad once a
 * poll (the snapshot bridge in input_driver.c): a read in this driver
 * is a call into SDL, and this is the one walk of the buttons a poll. */
static void sdl3_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   unsigned i, n;
   sdl3_joypad_t *pad;

   BIT256_CLEAR_ALL_PTR(state);
   if (port >= MAX_USERS)
      return;
   pad = &sdl3_joypads[port];
   if (!pad->joypad)
      return;
   n = (pad->num_buttons < 256) ? pad->num_buttons : 256;
   for (i = 0; i < n; i++)
      if (sdl3_joypad_get_button(pad, i))
         BIT256_SET_PTR(state, i);
}

static int16_t sdl3_joypad_axis_state(sdl3_joypad_t *pad, uint32_t joyaxis)
{
   if (AXIS_NEG_GET(joyaxis) < pad->num_axes)
   {
      int16_t val = sdl3_joypad_get_axis(pad, AXIS_NEG_GET(joyaxis));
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
      int16_t val = sdl3_joypad_get_axis(pad, AXIS_POS_GET(joyaxis));
      if (val > 0)
         return val;
   }

   return 0;
}

static int16_t sdl3_joypad_axis(unsigned port, uint32_t joyaxis)
{
   if (port >= MAX_USERS)
      return 0;

   if (!sdl3_joypads[port].joypad)
      return 0;

   return sdl3_joypad_axis_state(&sdl3_joypads[port], joyaxis);
}

static int16_t sdl3_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   int i;
   int16_t ret = 0;
   uint16_t port_idx = joypad_info->joy_idx;

   if (port_idx >= MAX_USERS)
      return 0;

   if (!sdl3_joypads[port_idx].joypad)
      return 0;

   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      const uint64_t joykey = joykeys[i];
      const uint32_t joyaxis = joyaxes[i];

      if (
               (uint16_t)joykey != NO_BTN
            && sdl3_joypad_button_state(&sdl3_joypads[port_idx], (uint16_t)joykey)
         )
         ret |= (1 << i);
      else if (joyaxis != AXIS_NONE &&
            ((float)abs(sdl3_joypad_axis_state(&sdl3_joypads[port_idx], joyaxis))
             / 0x8000) > joypad_info->axis_threshold)
         ret |= (1 << i);
   }

   return ret;
}

static void sdl3_joypad_poll(void)
{
   SDL_Event events[8];
   int count, i;

   /* Detects devices too: before the read, so the flush below can't
    * drop what it adds. */
   if (!sdl3_pump_input_events())
      SDL_UpdateGamepads();

   while ((count = SDL_PeepEvents(events, sizeof(events) / sizeof(events[0]),
            SDL_GETEVENT, SDL_EVENT_JOYSTICK_ADDED, SDL_EVENT_JOYSTICK_REMOVED)) > 0)
   {
      for (i = 0; i < count; i++)
      {
         switch (events[i].type)
         {
            case SDL_EVENT_JOYSTICK_ADDED:
               sdl3_joypad_connect(events[i].jdevice.which);
               break;
            case SDL_EVENT_JOYSTICK_REMOVED:
               sdl3_joypad_disconnect(events[i].jdevice.which);
               break;
         }
      }
   }

   /* Flush all remaining gamepad/joystick input events, since we handle
    * it directly. Hotplug is left for the next poll. */
   SDL_FlushEvents(SDL_EVENT_JOYSTICK_AXIS_MOTION, SDL_EVENT_JOYSTICK_BUTTON_UP);
   SDL_FlushEvents(SDL_EVENT_JOYSTICK_BATTERY_UPDATED,
         SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED);
}

static bool sdl3_joypad_set_rumble(unsigned pad,
      enum retro_rumble_effect effect, uint16_t strength)
{
   uint16_t low, high;

   if (pad >= MAX_USERS)
      return false;

   switch (effect)
   {
      case RETRO_RUMBLE_STRONG:
      case RETRO_RUMBLE_WEAK:
         break;
      default:
         return false;
   }

   /* Send both effects, while not clobbering the other effect. */
   sdl3_joypads[pad].rumble[effect] = strength;
   low  = (uint16_t)((sdl3_joypads[pad].rumble[RETRO_RUMBLE_STRONG] * sdl3_joypads[pad].rumble_gain) / 100);
   high = (uint16_t)((sdl3_joypads[pad].rumble[RETRO_RUMBLE_WEAK] * sdl3_joypads[pad].rumble_gain) / 100);

   /* A core may set rumble once and leave it on: ~32 s, as udev */
   if (sdl3_joypads[pad].gamepad)
      return SDL_RumbleGamepad(sdl3_joypads[pad].gamepad, low, high, 0x7FFF);
   else if (sdl3_joypads[pad].joypad)
      return SDL_RumbleJoystick(sdl3_joypads[pad].joypad, low, high, 0x7FFF);

   return false;
}

/**
 * Enables or disables a sensor on the specified gamepad.
 *
 * The requested state is remembered so it can be re-applied if the
 * pad disconnects and reconnects.
 *
 * @param pad Index of the gamepad.
 * @param action Sensor action to perform (enable/disable gyroscope or accelerometer).
 * @param rate Requested sensor update rate (unused).
 * @return true if the sensor state was set successfully, false otherwise.
 */
static bool sdl3_joypad_set_sensor_state(unsigned pad,
   enum retro_sensor_action action, unsigned rate)
{
   SDL_Gamepad *gamepad;

   if (pad >= MAX_USERS)
      return false;

   gamepad = sdl3_joypads[pad].gamepad;

   if (RETRO_SENSOR_INDEX(action) == 1)
   {
      unsigned base  = RETRO_SENSOR_BASE(action);
      bool gyro      =    base == RETRO_SENSOR_GYROSCOPE_ENABLE
                       || base == RETRO_SENSOR_GYROSCOPE_DISABLE;
      bool enable    =    base == RETRO_SENSOR_GYROSCOPE_ENABLE
                       || base == RETRO_SENSOR_ACCELEROMETER_ENABLE;
      SDL_SensorType type = gyro ? SDL_SENSOR_GYRO_L : SDL_SENSOR_ACCEL_L;

      if (     !gyro
            && base != RETRO_SENSOR_ACCELEROMETER_ENABLE
            && base != RETRO_SENSOR_ACCELEROMETER_DISABLE)
         return false;
      if (gyro)
         sdl3_joypads[pad].sensor_gyro_l  = enable;
      else
         sdl3_joypads[pad].sensor_accel_l = enable;
      if (gamepad && SDL_GamepadHasSensor(gamepad, type))
         return SDL_SetGamepadSensorEnabled(gamepad, type, enable);
      return !enable;
   }

   switch (action)
   {
      case RETRO_SENSOR_GYROSCOPE_ENABLE:
      case RETRO_SENSOR_GYROSCOPE_DISABLE:
      {
         bool enable = action == RETRO_SENSOR_GYROSCOPE_ENABLE;
         sdl3_joypads[pad].sensor_gyro = enable;
         if (gamepad && SDL_GamepadHasSensor(gamepad, SDL_SENSOR_GYRO))
            return SDL_SetGamepadSensorEnabled(gamepad, SDL_SENSOR_GYRO, enable);
         /* Disabling a missing sensor shouldn't fail. */
         return !enable;
      }

      case RETRO_SENSOR_ACCELEROMETER_ENABLE:
      case RETRO_SENSOR_ACCELEROMETER_DISABLE:
      {
         bool enable = action == RETRO_SENSOR_ACCELEROMETER_ENABLE;
         sdl3_joypads[pad].sensor_accel = enable;
         if (gamepad && SDL_GamepadHasSensor(gamepad, SDL_SENSOR_ACCEL))
            return SDL_SetGamepadSensorEnabled(gamepad, SDL_SENSOR_ACCEL, enable);
         /* Disabling a missing sensor shouldn't fail. */
         return !enable;
      }

      case RETRO_SENSOR_ILLUMINANCE_DISABLE:
         /* Disabling an unsupported sensor shouldn't fail. */
         return true;

      default:
         return false;
   }
}

/**
 * Retrieves input data from a connected sensor device, such as a gyroscope or accelerometer.
 *
 * @return True if the sensor input was successfully handled by this function, false otherwise.
 */
static bool sdl3_joypad_get_sensor_input(unsigned pad, unsigned id, float *value)
{
   SDL_SensorType sensor_type;
   float sensor_data[3];
   bool left;

   if (pad >= MAX_USERS)
      return false;

   if (!sdl3_joypads[pad].gamepad)
      return false;

   if (RETRO_SENSOR_INDEX(id) > 1)
      return false;
   left = RETRO_SENSOR_INDEX(id) == 1;
   id   = RETRO_SENSOR_BASE(id);

   if ((id >= RETRO_SENSOR_ACCELEROMETER_X) && (id <= RETRO_SENSOR_ACCELEROMETER_Z))
      sensor_type = left ? SDL_SENSOR_ACCEL_L : SDL_SENSOR_ACCEL;
   else if ((id >= RETRO_SENSOR_GYROSCOPE_X) && (id <= RETRO_SENSOR_GYROSCOPE_Z))
      sensor_type = left ? SDL_SENSOR_GYRO_L : SDL_SENSOR_GYRO;
   else
      return false;

   if (!SDL_GetGamepadSensorData(sdl3_joypads[pad].gamepad, sensor_type, sensor_data, 3))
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
}

static bool sdl3_joypad_get_touchpad(unsigned pad, input_pad_view_t *view)
{
   unsigned i;
   uint8_t down = 0;
   SDL_Gamepad *gamepad;

   if (     pad >= MAX_USERS
         || !(gamepad = sdl3_joypads[pad].gamepad)
         || !sdl3_joypads[pad].touch_fingers)
      return false;

   for (i = 0; i < sdl3_joypads[pad].touch_fingers; i++)
   {
      bool on;
      float x, y;
      if (     SDL_GetGamepadTouchpadFinger(gamepad, 0, (int)i, &on, &x, &y, NULL)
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
   if (SDL_GetGamepadButton(gamepad, SDL_GAMEPAD_BUTTON_TOUCHPAD))
      down |= INPUT_PAD_TOUCH_PRESS;
   view->touch_down = down;
   return true;
}

/**
 * Queries whether or not the joypad is still connected.
 *
 * We check against the NULL state of the joypad, since that is managed
 * by the event poll. SDL_GamepadConnected() or SDL_JoystickConnected()
 * would be redundant.
 */
static bool sdl3_joypad_query_pad(unsigned pad)
{
   return pad < MAX_USERS && sdl3_joypads[pad].joypad != NULL;
}

input_device_driver_t sdl3_joypad = {
   sdl3_joypad_init,
   sdl3_joypad_query_pad,
   sdl3_joypad_destroy,
   sdl3_joypad_button,
   sdl3_joypad_state,
   sdl3_joypad_get_buttons,
   sdl3_joypad_axis,
   sdl3_joypad_poll,
   sdl3_joypad_set_rumble,
   sdl3_joypad_set_rumble_gain,
   sdl3_joypad_set_sensor_state,
   sdl3_joypad_get_sensor_input,
   sdl3_joypad_name,
   "sdl3",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   sdl3_joypad_survives_video,
   sdl3_joypad_set_player,
   NULL, /* view */
   sdl3_joypad_get_touchpad
};
