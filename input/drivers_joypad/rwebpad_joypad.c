/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2018 - Michael Lelli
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
#include <stddef.h>
#include <string.h>

#include <boolean.h>
#include <compat/intrinsics.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>
#include <emscripten/html5.h>
#include "../../frontend/drivers/platform_emscripten.h"

#include "../input_driver.h"
#include "../include/input_pad_view.h"

#include "../../tasks/tasks_internal.h"
#include "../../verbosity.h"

#define CLAMPDOUBLE(x) MIN(1.0, MAX(-1.0, (x)))
#define RWEBPAD_NUM_AXES 64

struct rwebpad_joypad_rumble_state
{
   uint16_t pending_strong;
   uint16_t pending_weak;
   bool active;
};

struct rwebpad_slot
{
   input_pad_view_t view;
   int16_t axes_hi[RWEBPAD_NUM_AXES - INPUT_PAD_VIEW_AXES];
   unsigned axes;
   char name[sizeof(((EmscriptenGamepadEvent*)0)->id)];
   struct rwebpad_joypad_rumble_state rumble;
};

static struct rwebpad_slot rwebpad_slots[DEFAULT_MAX_PADS];
static uint32_t rwebpad_live;
/* Odd while registered. A browser event already queued to the program
 * thread can outlive the callbacks it was sent to. */
static uintptr_t rwebpad_generation;

static bool rwebpad_joypad_query_pad(unsigned port)
{
   return port < DEFAULT_MAX_PADS && (rwebpad_live & (1u << port));
}

/* The event belongs to the callback or the current poll. Keep only
 * the values the readers use after it returns. */
static void rwebpad_joypad_make_view(struct rwebpad_slot *slot,
      const EmscriptenGamepadEvent *ev)
{
   unsigned i;
   unsigned buttons = ev->numButtons > 0 ? (unsigned)ev->numButtons : 0;
   unsigned axes    = ev->numAxes > 0 ? (unsigned)ev->numAxes : 0;
   input_pad_view_t *v = &slot->view;

   if (buttons > ARRAY_SIZE(ev->digitalButton))
      buttons = ARRAY_SIZE(ev->digitalButton);
   BIT256_CLEAR_ALL(v->buttons);
   for (i = 0; i < buttons; i++)
      if (ev->digitalButton[i])
         BIT256_SET(v->buttons, i);

   if (axes > ARRAY_SIZE(ev->axis))
      axes = ARRAY_SIZE(ev->axis);
   if (axes > RWEBPAD_NUM_AXES)
      axes = RWEBPAD_NUM_AXES;
   slot->axes = axes;
   for (i = 0; i < INPUT_PAD_VIEW_AXES; i++)
      v->axes[i] = i < axes ? (int16_t)(CLAMPDOUBLE(ev->axis[i]) * 0x7FFF) : 0;
   for (; i < axes; i++)
      slot->axes_hi[i - INPUT_PAD_VIEW_AXES] =
         (int16_t)(CLAMPDOUBLE(ev->axis[i]) * 0x7FFF);
}

static EM_BOOL rwebpad_gamepad_cb(int event_type,
   const EmscriptenGamepadEvent *gamepad_event, void *user_data)
{
   unsigned port = (unsigned)gamepad_event->index;
   struct rwebpad_slot *slot;

   if (port >= DEFAULT_MAX_PADS || !(rwebpad_generation & 1)
         || (uintptr_t)user_data != rwebpad_generation)
      return EM_FALSE;
   slot = &rwebpad_slots[port];

   switch (event_type)
   {
      case EMSCRIPTEN_EVENT_GAMEPADCONNECTED:
         strlcpy(slot->name, gamepad_event->id, sizeof(slot->name));
         rwebpad_joypad_make_view(slot, gamepad_event);
         rwebpad_live |= 1u << port;
         input_autoconfigure_connect(slot->name, NULL, NULL,
               rwebpad_joypad.ident, port, 1, 1);
         break;
      case EMSCRIPTEN_EVENT_GAMEPADDISCONNECTED:
         rwebpad_live &= ~(1u << port);
         memset(&slot->rumble, 0, sizeof(slot->rumble));
         input_autoconfigure_disconnect(port,
               rwebpad_joypad.ident);
         break;
      default:
         break;
   }

   return EM_TRUE;
}

static void *rwebpad_joypad_init(void *data)
{
   int i, count;
   EmscriptenGamepadEvent event;
   void *token;

   if (rwebpad_generation & 1)
      return (void*)(-1);
   token = (void*)(++rwebpad_generation);
   if (emscripten_set_gamepadconnected_callback(token, false,
            rwebpad_gamepad_cb) != EMSCRIPTEN_RESULT_SUCCESS)
      goto error;
   if (emscripten_set_gamepaddisconnected_callback(token, false,
            rwebpad_gamepad_cb) != EMSCRIPTEN_RESULT_SUCCESS)
   {
      emscripten_set_gamepadconnected_callback(NULL, false, NULL);
      goto error;
   }

   /* A controller held across a driver restart need not connect again. */
   if (emscripten_sample_gamepad_data() == EMSCRIPTEN_RESULT_SUCCESS)
   {
      count = emscripten_get_num_gamepads();
      for (i = 0; i < count && i < DEFAULT_MAX_PADS; i++)
         if (emscripten_get_gamepad_status(i, &event) == EMSCRIPTEN_RESULT_SUCCESS
               && event.connected)
            rwebpad_gamepad_cb(EMSCRIPTEN_EVENT_GAMEPADCONNECTED, &event, token);
   }
   return (void*)(-1);

error:
   rwebpad_generation++;
   return NULL;
}

static const char *rwebpad_joypad_name(unsigned port)
{
   if (!rwebpad_joypad_query_pad(port))
      return "";
   return rwebpad_slots[port].name;
}

/* The live pad on @port's view; NULL with none there */
static const input_pad_view_t *rwebpad_joypad_view(unsigned port)
{
   if (!rwebpad_joypad_query_pad(port))
      return NULL;
   return &rwebpad_slots[port].view;
}

static int32_t rwebpad_joypad_button(unsigned port, uint16_t joykey)
{
   const input_pad_view_t *v = rwebpad_joypad_view(port);
   return v ? input_pad_view_button(v, joykey) : 0;
}

static void rwebpad_joypad_get_buttons(unsigned port, input_bits_t *state)
{
   const input_pad_view_t *v = rwebpad_joypad_view(port);
   if (v)
      *state = v->buttons;
   else
      BIT256_CLEAR_ALL_PTR(state);
}

static int16_t rwebpad_joypad_axis(unsigned port, uint32_t joyaxis)
{
   int16_t val;
   const input_pad_view_t *v = rwebpad_joypad_view(port);
   if (!v)
      return 0;
   if (     AXIS_NEG_GET(joyaxis) < INPUT_PAD_VIEW_AXES
         || AXIS_POS_GET(joyaxis) < INPUT_PAD_VIEW_AXES)
      return input_pad_view_axis(v, joyaxis);
   if (AXIS_NEG_GET(joyaxis) < 0xFFFF)
   {
      if (AXIS_NEG_GET(joyaxis) >= rwebpad_slots[port].axes)
         return 0;
      val = rwebpad_slots[port].axes_hi[AXIS_NEG_GET(joyaxis) - INPUT_PAD_VIEW_AXES];
      return (val < 0) ? val : 0;
   }
   if (AXIS_POS_GET(joyaxis) >= rwebpad_slots[port].axes)
      return 0;
   val = rwebpad_slots[port].axes_hi[AXIS_POS_GET(joyaxis) - INPUT_PAD_VIEW_AXES];
   return (val > 0) ? val : 0;
}

static int16_t rwebpad_joypad_state(
      rarch_joypad_info_t *joypad_info,
      const uint16_t *joykeys,
      const uint32_t *joyaxes,
      unsigned port)
{
   unsigned i;
   int16_t ret               = 0;
   uint16_t port_idx         = joypad_info->joy_idx;
   const input_pad_view_t *v = rwebpad_joypad_view(port_idx);
   if (!v)
      return 0;
   for (i = 0; i < RARCH_FIRST_CUSTOM_BIND; i++)
   {
      if (joykeys[i] != NO_BTN && input_pad_view_button(v, joykeys[i]))
         ret |= (1 << i);
      else if (joyaxes[i] != AXIS_NONE &&
            ((float)abs(rwebpad_joypad_axis(port_idx, joyaxes[i]))
             / 0x8000) > joypad_info->axis_threshold)
         ret |= (1 << i);
   }
   return ret;
}

static void rwebpad_joypad_update_rumble(unsigned port)
{
   struct rwebpad_joypad_rumble_state *rumble = &rwebpad_slots[port].rumble;

   if (rumble->pending_strong || rumble->pending_weak)
   {
      rumble->active = true;
      EM_ASM({
         try {
            JSEvents?.lastGamepadState?.[$0]?.vibrationActuator?.playEffect?.("dual-rumble", {"startDelay": 0, "duration": 200, "strongMagnitude": $1 / 65535, "weakMagnitude": $2 / 65535});
         } catch (e) {}
      }, port, rumble->pending_strong, rumble->pending_weak);
   }
   else if (rumble->active)
   {
      rumble->active = false;
      EM_ASM({
         try {
            JSEvents?.lastGamepadState?.[$0]?.vibrationActuator?.reset?.();
         } catch (e) {}
      }, port);
   }
}

static void rwebpad_joypad_do_poll(void *data)
{
   uint32_t active;
   EmscriptenGamepadEvent event;
   if (emscripten_sample_gamepad_data() != EMSCRIPTEN_RESULT_SUCCESS)
      return;
   for (active = rwebpad_live; active; active &= active - 1)
   {
      unsigned port = (unsigned)compat_ctz(active);
      if (emscripten_get_gamepad_status(port, &event) == EMSCRIPTEN_RESULT_SUCCESS)
         rwebpad_joypad_make_view(&rwebpad_slots[port], &event);
      rwebpad_joypad_update_rumble(port);
   }
}

static void rwebpad_joypad_poll(void)
{
   /* Connection callbacks run on the registering thread even when
    * there is no pad to sample on the browser thread. */
   if (rwebpad_live)
      platform_emscripten_run_on_browser_thread_sync(rwebpad_joypad_do_poll, NULL);
}

static bool rwebpad_joypad_set_rumble(unsigned port, enum retro_rumble_effect effect, uint16_t strength)
{
   if (!rwebpad_joypad_query_pad(port))
      return false;

   switch (effect)
   {
      case RETRO_RUMBLE_STRONG:
         rwebpad_slots[port].rumble.pending_strong = strength;
         break;
      case RETRO_RUMBLE_WEAK:
         rwebpad_slots[port].rumble.pending_weak = strength;
         break;
      default:
         return false;
   }

   return true;
}

static void rwebpad_joypad_destroy(void)
{
   if (!(rwebpad_generation & 1))
      return;
   rwebpad_generation++;
   emscripten_set_gamepadconnected_callback(NULL, false, NULL);
   emscripten_set_gamepaddisconnected_callback(NULL, false, NULL);
   rwebpad_live = 0;
   memset(rwebpad_slots, 0, sizeof(rwebpad_slots));
}

input_device_driver_t rwebpad_joypad = {
   rwebpad_joypad_init,
   rwebpad_joypad_query_pad,
   rwebpad_joypad_destroy,
   rwebpad_joypad_button,
   rwebpad_joypad_state,
   rwebpad_joypad_get_buttons,
   rwebpad_joypad_axis,
   rwebpad_joypad_poll,
   rwebpad_joypad_set_rumble,
   NULL, /* set_rumble_gain */
   NULL, /* set_sensor_state */
   NULL, /* get_sensor_input */
   rwebpad_joypad_name,
   "rwebpad",
   NULL, /* get_bt_host */
   NULL, /* set_bt_host */
   NULL, /* survives_video */
   NULL, /* set_player */
   rwebpad_joypad_view
};
