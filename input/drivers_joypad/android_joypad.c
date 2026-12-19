/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2010-2014 - Hans-Kristian Arntzen
 *  Copyright (C) 2011-2017 - Daniel De Matteis
 *  Copyright (C) 2012-2015 - Michael Lelli
 *  Copyright (C) 2013-2014 - Steven Crowe
 *  Copyright (C) 2026      - Adam "TideGear" Milecki
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  RetroArch is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with RetroArch.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include "../../config.def.h"

#include "../input_driver.h"
#include "../include/input_pad_view.h"
#include "../drivers_keyboard/keyboard_event_android.h"

static const char *android_joypad_name(unsigned pad)
{
   return input_config_get_device_name(pad);
}

static void *android_joypad_init(void *data) { return (void*)-1; }

/* Each pad's view, filled in android_input.c's poll: lent to the
 * readers until the next */
static const input_pad_view_t *android_joypad_view(unsigned port)
{
   if (port >= DEFAULT_MAX_PADS)
      return NULL;
   return android_input_pad_view(port);
}

static int32_t android_joypad_button(unsigned port, uint16_t joykey)
{
   const input_pad_view_t *v = android_joypad_view(port);
   return v ? input_pad_view_button(v, joykey) : 0;
}

static void android_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   const input_pad_view_t *v = android_joypad_view(port);
   if (v)
      *state = v->buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t android_joypad_axis(unsigned port, uint32_t joyaxis)
{
   const input_pad_view_t *v = android_joypad_view(port);
   return v ? input_pad_view_axis(v, joyaxis) : 0;
}

static int16_t android_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   const input_pad_view_t *v = android_joypad_view(joypad_info->joy_idx);
   return v ? input_pad_view_state(v, joypad_info, joykeys, joyaxes) : 0;
}

static void android_joypad_poll(void) { }

static bool android_joypad_query_pad(unsigned pad)
{
   return (pad < MAX_USERS);
}

static void android_joypad_destroy(void)
{
   int i, j;
   struct android_app *android_app = (struct android_app*)g_android;

   for (i = 0; i < DEFAULT_MAX_PADS; i++)
   {
      input_pad_view_t *v = android_input_pad_view(i);
      for (j = 0; j < 2; j++)
         android_app->hat_state[i][j] = 0;
      if (v)
      {
         memset(v->axes, 0, sizeof(v->axes));
         v->hats = 0;
      }
   }

   for (i = 0; i < MAX_USERS; i++)
   {
      android_app->rumble_last_strength_strong[i] = 0;
      android_app->rumble_last_strength_weak  [i] = 0;
      android_app->rumble_last_strength       [i] = 0;
      android_app->id                         [i] = 0;
   }
}

static void android_input_set_rumble_internal(
      uint16_t strength,
      uint16_t *last_strength_strong,
      uint16_t *last_strength_weak,
      uint16_t *last_strength,
      int      id,
      enum retro_rumble_effect effect)
{
   JNIEnv *env;

   /* Update the per-channel state independently. */
   if (effect == RETRO_RUMBLE_STRONG)
      *last_strength_strong = strength;
   else if (effect == RETRO_RUMBLE_WEAK)
      *last_strength_weak  = strength;

   if (id >= 0 && g_android->doVibrateJoypad)
   {
      int strong = (int)((255.0f / 65535.0f) * (float)*last_strength_strong);
      int weak   = (int)((255.0f / 65535.0f) * (float)*last_strength_weak);
      uint16_t combined = (uint16_t)((strong << 8) | weak);

      if (combined == *last_strength || !(env = jni_thread_getenv()))
         return;

      /* Java tries USB HID first, then the platform vibrators. */
      CALL_VOID_METHOD_PARAM(env, g_android->activity->clazz,
            g_android->doVibrateJoypad, (jint)id, (jint)strong, (jint)weak);
      *last_strength = combined;
   }
   else
   {
      /* Device vibration and the legacy single-vibrator fallback. */
      uint16_t combined = *last_strength_strong | *last_strength_weak;
      int amplitude;

      if (combined == *last_strength || !(env = jni_thread_getenv()))
         return;

      amplitude = (int)((255.0f / 65535.0f) * (float)combined);
      CALL_VOID_METHOD_PARAM(env, g_android->activity->clazz,
            g_android->doVibrate, (jint)id, (jint)RETRO_RUMBLE_STRONG,
            (jint)amplitude, (jint)0);
      *last_strength = combined;
   }
}

static bool android_joypad_rumble(unsigned port,
      enum retro_rumble_effect type, uint16_t strength)
{
   struct android_app *android_app = (struct android_app*)g_android;
   bool enable_device_vibration    = input_config_get_device_vibration();

   if (!android_app || !android_app->doVibrate)
      return false;

   if (enable_device_vibration)
   {
      static uint16_t last_strength_strong = 0;
      static uint16_t last_strength_weak   = 0;
      static uint16_t last_strength        = 0;

      if (port != 0)
         return false;

      android_input_set_rumble_internal(
            strength,
            &last_strength_strong,
            &last_strength_weak,
            &last_strength,
            -1,
            type);
   }
   else
      android_input_set_rumble_internal(
            strength,
            &android_app->rumble_last_strength_strong[port],
            &android_app->rumble_last_strength_weak[port],
            &android_app->rumble_last_strength[port],
            android_app->id[port],
            type);

   return true;
}

input_device_driver_t android_joypad = {
   android_joypad_init,
   android_joypad_query_pad,
   android_joypad_destroy,
   android_joypad_button,
   android_joypad_state,
   android_joypad_get_buttons,
   android_joypad_axis,
   android_joypad_poll,
   android_joypad_rumble,
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   android_joypad_name,
   "android",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   android_joypad_view
};
