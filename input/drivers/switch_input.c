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
#include <stdint.h>
#include <stdlib.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_miscellaneous.h>

#ifdef HAVE_CONFIG_H
#include "../../config.h"
#endif

#include "../../config.def.h"

#include "../../retroarch.h"
#include "../../verbosity.h"
#include "../input_driver.h"

#include <switch.h>
#include <retro_horizon.h>

/* Supports up to this many fingers at once */
#define MULTITOUCH_LIMIT 4
/* Abstraction of pointer coords */
#define TOUCH_AXIS_MAX 0x7fff
/* Size of rarch_key_map_switch */
#define SWITCH_NUM_SCANCODES 110
/* See https://switchbrew.github.io/libnx/hid_8h.html */
#define SWITCH_MAX_SCANCODE 0xfb
#define MOUSE_MAX_X 1920
#define MOUSE_MAX_Y 1080

/* Beginning of touch mouse defines and types */
#define TOUCH_MAX_X 1280
#define TOUCH_MAX_Y 720
#define TOUCH_MOUSE_BUTTON_LEFT 0
#define TOUCH_MOUSE_BUTTON_RIGHT 1
/* Finger ID setting if finger is not touching the screen */
#define NO_TOUCH -1 

enum
{
   MAX_NUM_FINGERS = 3, /* number of fingers to track per panel for touch mouse */
   MAX_TAP_TIME = 250, /* taps longer than this will not result in mouse click events */
   MAX_TAP_MOTION_DISTANCE = 10, /* max distance finger motion in Vita screen pixels to be considered a tap */
   SIMULATED_CLICK_DURATION = 50, /* time in ms how long simulated mouse clicks should be */
}; /* track three fingers per panel */

typedef struct
{
   int id; /* -1: no touch */
   int time_last_down;
   float last_down_x;
   float last_down_y;
} Touch;

typedef enum DraggingType
{
   DRAG_NONE = 0,
   DRAG_TWO_FINGER,
   DRAG_THREE_FINGER,
} DraggingType;

typedef enum TouchEventType
{
   FINGERDOWN,
   FINGERUP,
   FINGERMOTION,
} TouchEventType;

typedef struct
{
   TouchEventType type;
   uint64_t timestamp;
   int touchId;
   int fingerId;
   float x;
   float y;
   float dx;
   float dy;
} FingerType;

typedef struct
{
   TouchEventType type;
   FingerType tfinger;
} TouchEvent;
/* end of touch mouse defines and types */

#include "../input_keymaps.h"

/* TODO/FIXME -
 * fix game focus toggle */

typedef struct switch_input
{
   /* pointer */
   bool touch_state[MULTITOUCH_LIMIT];
   bool previous_touch_state[MULTITOUCH_LIMIT];
   /* x, y as VIDEO_POS_PACK */
   uint32_t touch_viewport_pos[MULTITOUCH_LIMIT]; /* used for POINTER device */
   uint32_t touch_screen_pos[MULTITOUCH_LIMIT];   /* used for POINTER_SCREEN device */
   uint32_t touch_x[MULTITOUCH_LIMIT]; /* used for touch mouse */
   uint32_t touch_y[MULTITOUCH_LIMIT]; /* used for touch mouse */
   uint32_t touch_previous_x[MULTITOUCH_LIMIT];
   uint32_t touch_previous_y[MULTITOUCH_LIMIT];
   bool keyboard_state[SWITCH_MAX_SCANCODE + 1];

   /* physical mouse */
   uint32_t mouse_pos;     /* VIDEO_POS_PACK */
   uint32_t mouse_delta;   /* VIDEO_POS_PACK */
   int32_t mouse_wheel;
   bool mouse_button_left;
   bool mouse_button_right;
   bool mouse_button_middle;
   uint32_t mouse_previous_buttons;

   /* touch mouse */
   bool touch_mouse_indirect;
   float touch_mouse_speed_factor;
   int hires_dx; /* sub-pixel touch mouse precision */
   int hires_dy; /* sub-pixel touch mouse precision */
   Touch finger[MAX_NUM_FINGERS]; /* keep track of finger status for touch mouse */
   DraggingType multi_finger_dragging; /* keep track whether we are currently drag-and-dropping */
   int32_t simulated_click_start_time[2]; /* initiation time of last simulated left or right click (zero if no click) */

   /* sensor handles */
   HidSixAxisSensorHandle sixaxis_handles[DEFAULT_MAX_PADS][4];
   unsigned sixaxis_handles_count[DEFAULT_MAX_PADS];
#ifdef __SWITCH2__
   bool player_one_motion_requested;
   uint32_t player_one_motion_style;
   HidSixAxisSensorState motion_sample;
   uint64_t motion_sequence[4];
   unsigned motion_seen;
   unsigned motion_idle_polls;
   bool motion_valid;
   bool motion_warned;
#endif
} switch_input_t;

/* beginning of touch mouse function declarations */
static void switch_handle_touch_mouse(switch_input_t *sw);
static void switch_normalize_touch_mouse_xy(float *normalized_x, float *normalized_y, int reported_x, int reported_y);
static void switch_process_touch_mouse_event(switch_input_t *sw, TouchEvent *event);
static void switch_process_touch_mouse_finger_down(switch_input_t * sw, TouchEvent *event);
static void switch_process_touch_mouse_finger_up(switch_input_t *sw, TouchEvent *event);
static void switch_process_touch_mouse_finger_motion(switch_input_t *sw, TouchEvent *event);
static void switch_normalized_to_screen_xy(int *screenX, int *screenY, float x, float y);
static void switch_finish_simulated_mouse_clicks(switch_input_t *sw, uint64_t currentTime);
/* end of touch mouse function declarations */

#ifdef __SWITCH2__
/* Handheld has its own HID slot. Never use its console accelerometer
 * as a fallback for a detached controller. */
static void switch_update_player_one_motion(switch_input_t *sw)
{
   HidSixAxisSensorHandle *handles = sw->sixaxis_handles[0];
   uint32_t style = hidGetNpadStyleSet(HidNpadIdType_No1);
   unsigned i;
   bool changed = style != sw->player_one_motion_style;

   if (changed || (style && sw->motion_idle_polls >= 120))
   {
      static const uint32_t styles[] = {
         HidNpadStyleTag_NpadJoyDual, HidNpadStyleTag_NpadFullKey,
         HidNpadStyleTag_NpadJoyLeft, HidNpadStyleTag_NpadJoyRight
      };
      uint32_t candidates = style;
      unsigned starts = 0;

      if (changed)
         RARCH_LOG("[Switch 2] Player 1 motion style 0x%x.\n", (unsigned)style);
      else if (!sw->motion_warned)
      {
         RARCH_WARN("[Switch 2] No fresh motion samples after 120 polls, retrying.\n");
         sw->motion_warned = true;
      }

      for (i = 0; i < sw->sixaxis_handles_count[0]; i++)
         hidStopSixAxisSensor(handles[i]);
      sw->player_one_motion_style = style;
      sw->motion_idle_polls       = 0;
      sw->motion_valid            = false;
      if (changed)
      {
         sw->motion_warned = false;
         sw->motion_seen   = 0;
      }

      /* SystemExt can expose the buttons without a specific pad style. */
      if (!(style & (HidNpadStyleTag_NpadJoyDual | HidNpadStyleTag_NpadFullKey |
                     HidNpadStyleTag_NpadJoyLeft | HidNpadStyleTag_NpadJoyRight))
            && (style & (HidNpadStyleTag_NpadSystemExt | HidNpadStyleTag_NpadSystem)))
         candidates = HidNpadStyleTag_NpadJoyDual | HidNpadStyleTag_NpadFullKey;

      for (i = 0; i < ARRAY_SIZE(styles); i++)
      {
         HidSixAxisSensorHandle pair[2];
         unsigned j, count = styles[i] == HidNpadStyleTag_NpadJoyDual ? 2 : 1;
         if (!(candidates & styles[i]))
            continue;
         if (R_FAILED(hidGetSixAxisSensorHandles(pair, count,
                     HidNpadIdType_No1, styles[i])))
            continue;
         for (j = 0; j < count && starts < 4; j++)
         {
            Result rc = hidStartSixAxisSensor(pair[j]);
            if (changed)
               RARCH_LOG("[Switch 2] Motion style 0x%x sensor %u start 0x%x.\n",
                     (unsigned)styles[i], j, (unsigned)rc);
            if (R_SUCCEEDED(rc))
               handles[starts++] = pair[j];
         }
      }
      sw->sixaxis_handles_count[0] = starts;
   }

   if (!style)
      return;

   sw->motion_idle_polls++;
   for (i = 0; i < sw->sixaxis_handles_count[0]; i++)
   {
      HidSixAxisSensorState sample;
      if (!hidGetSixAxisSensorStates(handles[i], &sample, 1))
         continue;
      if (!(sw->motion_seen & (1u << i)))
         sw->motion_seen |= 1u << i;
      else if (sample.sampling_number != sw->motion_sequence[i]
            && (sample.delta_time || (sample.attributes & HidSixAxisSensorAttribute_IsConnected)))
      {
         if (!sw->motion_valid)
            RARCH_LOG("[Switch 2] Receiving motion from sensor %u.\n", i);
         sw->motion_sample     = sample;
         sw->motion_valid      = true;
         sw->motion_idle_polls = 0;
         sw->motion_sequence[i] = sample.sampling_number;
         break;
      }
      sw->motion_sequence[i] = sample.sampling_number;
   }
   if (sw->motion_idle_polls > 5)
      sw->motion_valid = false;
}
#endif

static void switch_input_poll(void *data)
{
   HidTouchScreenState touch_screen_state;
   HidKeyboardState kbd_state;
   HidMouseState mouse_state;
   uint32_t touch_count;
   bool key_pressed;
   unsigned int i                = 0;
   int key_sym                   = 0;
   unsigned key_code             = 0;
   uint16_t mod                  = 0;
   switch_input_t *sw            = (switch_input_t*) data;

#ifdef __SWITCH2__
   if (sw->player_one_motion_requested)
      switch_update_player_one_motion(sw);
#endif

   hidGetTouchScreenStates(&touch_screen_state, 1);
   touch_count = MIN(MULTITOUCH_LIMIT, touch_screen_state.count);
   for (i = 0; i < MULTITOUCH_LIMIT; i++)
   {
      sw->previous_touch_state[i] = sw->touch_state[i];
      sw->touch_state[i]          = touch_count > i;

      if (sw->touch_state[i])
      {
         struct video_viewport vp;

         sw->touch_previous_x[i]     = sw->touch_x[i];
         sw->touch_previous_y[i]     = sw->touch_y[i];
         sw->touch_x[i]              = touch_screen_state.touches[i].x;
         sw->touch_y[i]              = touch_screen_state.touches[i].y;

         /* convert from event coordinates to core and screen coordinates */
         vp.pos                      = VIDEO_POS_PACK(0, 0);
         vp.dims                     = 0;
         vp.full_dims                = 0;

         input_driver_translate_coord_viewport_wrap(
            &vp,
            touch_screen_state.touches[i].x,
            touch_screen_state.touches[i].y,
            &sw->touch_viewport_pos[i],
            &sw->touch_screen_pos[i]);
      }
   }

   hidGetKeyboardStates(&kbd_state, 1);
   if (kbd_state.modifiers & (HidKeyboardModifier_LeftAlt | HidKeyboardModifier_RightAlt))
      mod |= RETROKMOD_ALT;
   if (kbd_state.modifiers & HidKeyboardModifier_Control)
      mod |= RETROKMOD_CTRL;
   if (kbd_state.modifiers & HidKeyboardModifier_Shift)
      mod |= RETROKMOD_SHIFT;
   if (kbd_state.modifiers & HidKeyboardModifier_Gui)
      mod |= RETROKMOD_META;
   if (kbd_state.modifiers & HidKeyboardModifier_CapsLock)
      mod |= RETROKMOD_CAPSLOCK;
   if (kbd_state.modifiers & HidKeyboardModifier_ScrollLock)
      mod |= RETROKMOD_SCROLLOCK;
   if (kbd_state.modifiers & HidKeyboardModifier_NumLock)
      mod |= RETROKMOD_NUMLOCK;

   for (i = 0; i < SWITCH_NUM_SCANCODES; i++)
   {
      key_sym     = rarch_key_map_switch[i].sym;
      key_code    = input_keymaps_translate_keysym_to_rk(key_sym);
      key_pressed = hidKeyboardStateGetKey(&kbd_state, key_sym);
      if (key_sym && key_pressed && !(sw->keyboard_state[key_sym]))
      {
         sw->keyboard_state[key_sym] = true;
         input_keyboard_event(true, key_code, 0, mod, RETRO_DEVICE_KEYBOARD);
      }
      else if (key_sym && !key_pressed && sw->keyboard_state[key_sym])
      {
         sw->keyboard_state[key_sym] = false;
         input_keyboard_event(false, key_code, 0, mod, RETRO_DEVICE_KEYBOARD);
      }
   }

   /* update physical mouse buttons only when they change
    * this allows the physical mouse and touch mouse to coexist */
   hidGetMouseStates(&mouse_state, 1);
   if ((mouse_state.buttons & HidMouseButton_Left)
         != (sw->mouse_previous_buttons & HidMouseButton_Left))
   {
      if (mouse_state.buttons & HidMouseButton_Left)
         sw->mouse_button_left = true;
      else
         sw->mouse_button_left = false;
   }

   if ((mouse_state.buttons & HidMouseButton_Right)
         != (sw->mouse_previous_buttons & HidMouseButton_Right))
   {
      if (mouse_state.buttons & HidMouseButton_Right)
         sw->mouse_button_right = true;
      else
         sw->mouse_button_right = false;
   }

   if ((mouse_state.buttons & HidMouseButton_Middle)
         != (sw->mouse_previous_buttons & HidMouseButton_Middle))
   {
      if (mouse_state.buttons & HidMouseButton_Middle)
         sw->mouse_button_middle = true;
      else
         sw->mouse_button_middle = false;
   }
   sw->mouse_previous_buttons = mouse_state.buttons;

   /* physical mouse position */
   sw->mouse_delta = VIDEO_POS_PACK(mouse_state.delta_x, mouse_state.delta_y);

   sw->mouse_pos = VIDEO_POS_PACK(mouse_state.x, mouse_state.y);

   /* touch mouse events
    * switch_handle_touch_mouse will update sw->mouse_* variables
    * depending on touch input gestures
    * see first comment in switch_process_touch_mouse_event() for a list of
    * supported touch gestures */
   switch_handle_touch_mouse(sw);

   if (VIDEO_POS_X(sw->mouse_pos) < 0)
      VIDEO_POS_PUT_X(sw->mouse_pos, 0);
   else if (VIDEO_POS_X(sw->mouse_pos) > MOUSE_MAX_X)
      VIDEO_POS_PUT_X(sw->mouse_pos, MOUSE_MAX_X);

   if (VIDEO_POS_Y(sw->mouse_pos) < 0)
      VIDEO_POS_PUT_Y(sw->mouse_pos, 0);
   else if (VIDEO_POS_Y(sw->mouse_pos) > MOUSE_MAX_Y)
      VIDEO_POS_PUT_Y(sw->mouse_pos, MOUSE_MAX_Y);

   sw->mouse_wheel = mouse_state.wheel_delta_y;
}

static int16_t switch_input_state(
      void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port,
      unsigned device,
      unsigned idx,
      unsigned id)
{
   switch_input_t *sw = (switch_input_t*) data;

   if (port > DEFAULT_MAX_PADS - 1)
      return 0;

   switch (device)
   {
      case RETRO_DEVICE_JOYPAD:
      case RETRO_DEVICE_ANALOG:
         break;
      case RETRO_DEVICE_KEYBOARD:
         return (id && id < RETROK_LAST) && sw->keyboard_state[rarch_keysym_lut[(enum retro_key)id]];
      case RETRO_DEVICE_MOUSE:
      case RARCH_DEVICE_MOUSE_SCREEN:
         {
            int16_t val = 0;
            bool screen = (device == RARCH_DEVICE_MOUSE_SCREEN);
            switch (id)
            {
               case RETRO_DEVICE_ID_MOUSE_LEFT:
                  return sw->mouse_button_left;
               case RETRO_DEVICE_ID_MOUSE_RIGHT:
                  return sw->mouse_button_right;
               case RETRO_DEVICE_ID_MOUSE_MIDDLE:
                  return sw->mouse_button_middle;
               case RETRO_DEVICE_ID_MOUSE_X:
                  if (screen)
                     return VIDEO_POS_X(sw->mouse_pos);

                  val                = VIDEO_POS_X(sw->mouse_delta);
                  VIDEO_POS_PUT_X(sw->mouse_delta, 0);
                  /* flush delta after it has been read */
                  break;
               case RETRO_DEVICE_ID_MOUSE_Y:
                  if (screen)
                     return VIDEO_POS_Y(sw->mouse_pos);

                  val                = VIDEO_POS_Y(sw->mouse_delta);
                  VIDEO_POS_PUT_Y(sw->mouse_delta, 0);
                  /* flush delta after it has been read */
                  break;
               case RETRO_DEVICE_ID_MOUSE_WHEELUP:
                  if (sw->mouse_wheel > 0)
                  {
                     val             = sw->mouse_wheel;
                     sw->mouse_wheel = 0;
                  }
                  break;
               case RETRO_DEVICE_ID_MOUSE_WHEELDOWN:
                  if (sw->mouse_wheel < 0)
                  {
                     val             = sw->mouse_wheel;
                     sw->mouse_wheel = 0;
                  }
                  break;
            }

            return val;
         }
         break;
      case RETRO_DEVICE_POINTER:
         if (idx < MULTITOUCH_LIMIT)
         {
            switch (id)
            {
               case RETRO_DEVICE_ID_POINTER_PRESSED:
                  return sw->touch_state[idx];
               case RETRO_DEVICE_ID_POINTER_X:
                  return VIDEO_POS_X(sw->touch_viewport_pos[idx]);
               case RETRO_DEVICE_ID_POINTER_Y:
                  return VIDEO_POS_Y(sw->touch_viewport_pos[idx]);
            }
         }
         break;
      case RARCH_DEVICE_POINTER_SCREEN:
         if (idx < MULTITOUCH_LIMIT)
         {
            switch (id)
            {
               case RETRO_DEVICE_ID_POINTER_PRESSED:
                  return sw->touch_state[idx];
               case RETRO_DEVICE_ID_POINTER_X:
                  return VIDEO_POS_X(sw->touch_screen_pos[idx]);
               case RETRO_DEVICE_ID_POINTER_Y:
                  return VIDEO_POS_Y(sw->touch_screen_pos[idx]);
            }
         }
         break;
   }

   return 0;
}

static void switch_handle_touch_mouse(switch_input_t *sw)
{
   unsigned int i;
   uint64_t tick;
   uint64_t freq;
   uint64_t current_time;
   int finger_id         = 0;

   RETRO_HORIZON_TICK(tick);
   RETRO_HORIZON_TICK_FREQ(freq);
   current_time          = tick / (freq / 1000);

   switch_finish_simulated_mouse_clicks(sw, current_time);

   for (i = 0; i < MULTITOUCH_LIMIT; i++)
   {
      if (sw->touch_state[i])
      {
         float x   = 0;
         float y   = 0;
         switch_normalize_touch_mouse_xy(&x, &y, sw->touch_x[i], sw->touch_y[i]);
         finger_id = i;

         /* Send an initial touch if finger hasn't been down */
         if (!sw->previous_touch_state[i])
         {
            TouchEvent ev;
            ev.type              = FINGERDOWN;
            ev.tfinger.timestamp = current_time;
            ev.tfinger.fingerId  = finger_id;
            ev.tfinger.x         = x;
            ev.tfinger.y         = y;
            switch_process_touch_mouse_event(sw, &ev);
         }
         else
         {
            /* If finger moved, send motion event instead */
            if (sw->touch_x[i] != sw->touch_previous_x[i] ||
                sw->touch_y[i] != sw->touch_previous_y[i])
            {
               TouchEvent ev;
               float oldx = 0;
               float oldy = 0;
               switch_normalize_touch_mouse_xy(&oldx, &oldy, sw->touch_previous_x[i], sw->touch_previous_y[i]);
               ev.type              = FINGERMOTION;
               ev.tfinger.timestamp = current_time;
               ev.tfinger.fingerId  = finger_id;
               ev.tfinger.x         = x;
               ev.tfinger.y         = y;
               ev.tfinger.dx        = x - oldx;
               ev.tfinger.dy        = y - oldy;
               switch_process_touch_mouse_event(sw, &ev);
            }
         }
      }

      /* some fingers might have been let go */
      if (sw->previous_touch_state[i] && sw->touch_state[i] == false)
      {
         float x = 0;
         float y = 0;
         TouchEvent ev;
         switch_normalize_touch_mouse_xy(&x, &y,
               sw->touch_previous_x[i], sw->touch_previous_y[i]);
         finger_id            = i;
         /* finger released from screen */
         ev.type              = FINGERUP;
         ev.tfinger.timestamp = current_time;
         ev.tfinger.fingerId  = finger_id;
         ev.tfinger.x         = x;
         ev.tfinger.y         = y;
         switch_process_touch_mouse_event(sw, &ev);
      }
   }
}

static void switch_normalize_touch_mouse_xy(float *normalized_x,
      float *normalized_y, int reported_x, int reported_y)
{
   float x = (float) reported_x / TOUCH_MAX_X;
   float y = (float) reported_y / TOUCH_MAX_Y;

   if (x < 0.0f)
      x = 0.0f;
   else if (x > 1.0f)
      x = 1.0f;

   if (y < 0.0f)
      y = 0.0f;
   else if (y > 1.0f)
      y = 1.0f;
   *normalized_x = x;
   *normalized_y = y;
}

static void switch_process_touch_mouse_event(switch_input_t *sw, TouchEvent *event)
{
   /* supported touch gestures:
    * pointer motion = single finger drag
    * left mouse click = single finger short tap
    * right mouse click = second finger short tap 
    * while first finger is still down
    * left click drag and drop = dual finger drag
    * right click drag and drop = triple finger drag */
   if (     event->type == FINGERDOWN 
         || event->type == FINGERUP
         || event->type == FINGERMOTION)
   {
      switch (event->type)
      {
         case FINGERDOWN:
            switch_process_touch_mouse_finger_down(sw, event);
            break;
         case FINGERUP:
            switch_process_touch_mouse_finger_up(sw, event);
            break;
         case FINGERMOTION:
            switch_process_touch_mouse_finger_motion(sw, event);
            break;
      }
   }
}

static void switch_process_touch_mouse_finger_down(switch_input_t *sw, TouchEvent *event)
{
   /* id (for multitouch) */
   unsigned int i;
   int id = event->tfinger.fingerId;

   /* make sure each finger is not reported down multiple times */
   for (i = 0; i < MAX_NUM_FINGERS; i++)
   {
      if (sw->finger[i].id == id)
         sw->finger[i].id = NO_TOUCH;
   }

   /* we need the timestamps to decide later if the 
    * user performed a short tap (click)
    * or a long tap (drag)
    * we also need the last coordinates for each finger 
    * to keep track of dragging */
   for (i = 0; i < MAX_NUM_FINGERS; i++)
   {
      if (sw->finger[i].id == NO_TOUCH)
      {
         sw->finger[i].id             = id;
         sw->finger[i].time_last_down = event->tfinger.timestamp;
         sw->finger[i].last_down_x    = event->tfinger.x;
         sw->finger[i].last_down_y    = event->tfinger.y;
         break;
      }
   }
}

static void switch_process_touch_mouse_finger_up(switch_input_t *sw, TouchEvent *event)
{
   unsigned int i;
   /* id (for multitouch) */
   int id = event->tfinger.fingerId;
   /* find out how many fingers were down before this event */
   int num_fingers_down = 0;

   for (i = 0; i < MAX_NUM_FINGERS; i++)
   {
      if (sw->finger[i].id >= 0)
         num_fingers_down++;
   }

   for (i = 0; i < MAX_NUM_FINGERS; i++)
   {
      if (sw->finger[i].id != id)
         continue;

      sw->finger[i].id = NO_TOUCH;
      if (!sw->multi_finger_dragging)
      {
         float xrel;
         float yrel;
         float max_r_squared;
         int simulated_button;

         if ((event->tfinger.timestamp - sw->finger[i].time_last_down) 
               > MAX_TAP_TIME)
            continue;

         /* short (<MAX_TAP_TIME ms) tap is interpreted as 
          * right/left mouse click depending on # fingers already down
          * but only if the finger hasn't moved since it was 
          * pressed down by more than MAX_TAP_MOTION_DISTANCE pixels */
         xrel = ((event->tfinger.x * TOUCH_MAX_X) - (sw->finger[i].last_down_x * TOUCH_MAX_X));
         yrel = ((event->tfinger.y * TOUCH_MAX_Y) - (sw->finger[i].last_down_y * TOUCH_MAX_Y));
         max_r_squared = (float) (MAX_TAP_MOTION_DISTANCE * MAX_TAP_MOTION_DISTANCE);
         if ((xrel * xrel + yrel * yrel) >= max_r_squared)
            continue;
         if (num_fingers_down != 2 && num_fingers_down != 1)
            continue;
         simulated_button = 0;
         if (num_fingers_down == 2)
         {
            simulated_button = TOUCH_MOUSE_BUTTON_RIGHT;
            /* need to raise the button later */
            sw->simulated_click_start_time[TOUCH_MOUSE_BUTTON_RIGHT] = event->tfinger.timestamp;
         }
         else if (num_fingers_down == 1)
         {
            if (!sw->touch_mouse_indirect)
            {
               int x;
               int y;
               switch_normalized_to_screen_xy(&x, &y, event->tfinger.x, event->tfinger.y);
               sw->mouse_delta = VIDEO_POS_PACK(x - VIDEO_POS_X(sw->mouse_pos), y - VIDEO_POS_Y(sw->mouse_pos));
               sw->mouse_pos = VIDEO_POS_PACK(x, y);
            }
            simulated_button = TOUCH_MOUSE_BUTTON_LEFT;
            /* need to raise the button later */
            sw->simulated_click_start_time[TOUCH_MOUSE_BUTTON_LEFT] = event->tfinger.timestamp;
         }
         /* simulate mouse button down */
         if (simulated_button == TOUCH_MOUSE_BUTTON_LEFT)
            sw->mouse_button_left = true;
         else if (simulated_button == TOUCH_MOUSE_BUTTON_RIGHT)
            sw->mouse_button_right = true;
      }
      else if (num_fingers_down == 1)
      {
         /* when dragging, and the last finger is lifted, the drag is over
          * so simulate mouse button up */
         if (sw->multi_finger_dragging == DRAG_THREE_FINGER)
            sw->mouse_button_right = false;
         else
            sw->mouse_button_left = false;
         sw->multi_finger_dragging = DRAG_NONE;
      }
   }
}

static void switch_process_touch_mouse_finger_motion(switch_input_t *sw, TouchEvent *event)
{
   unsigned int i;
   unsigned int j;
   bool update_pointer;
   /* id (for multitouch) */
   int id = event->tfinger.fingerId;
   /* find out how many fingers were down before this event */
   int num_fingers_down = 0;

   for (i = 0; i < MAX_NUM_FINGERS; i++)
   {
      if (sw->finger[i].id >= 0)
         num_fingers_down++;
   }

   if (num_fingers_down == 0)
      return;

   /* If we are starting a multi-finger drag, 
    * start holding down the mouse button */
   if (num_fingers_down >= 2 && !sw->multi_finger_dragging)
   {
      /* only start a multi-finger drag if at least 
       * two fingers have been down long enough */
      int num_fingers_down_long = 0;
      for (i = 0; i < MAX_NUM_FINGERS; i++)
      {
         if (sw->finger[i].id == NO_TOUCH)
            continue;
         if (event->tfinger.timestamp - sw->finger[i].time_last_down 
               > MAX_TAP_TIME)
            num_fingers_down_long++;
      }
      if (num_fingers_down_long >= 2)
      {
         int simulated_button = 0;
         if (num_fingers_down_long == 2)
         {
            simulated_button          = TOUCH_MOUSE_BUTTON_LEFT;
            sw->multi_finger_dragging = DRAG_TWO_FINGER;
         }
         else
         {
            simulated_button          = TOUCH_MOUSE_BUTTON_RIGHT;
            sw->multi_finger_dragging = DRAG_THREE_FINGER;
         }

         if (simulated_button == TOUCH_MOUSE_BUTTON_LEFT)
            sw->mouse_button_left     = true;
         else if (simulated_button == TOUCH_MOUSE_BUTTON_RIGHT)
            sw->mouse_button_right    = true;
      }
   }

   /* check if this is the "oldest" finger down (or the only finger down)
    * otherwise it will not affect mouse motion */
   update_pointer = true;
   if (num_fingers_down > 1)
   {
      for (i = 0; i < MAX_NUM_FINGERS; i++)
      {
         if (sw->finger[i].id != id)
            continue;
         for (j = 0; j < MAX_NUM_FINGERS; j++)
         {
            if (sw->finger[j].id == NO_TOUCH || (j == i))
               continue;
            if (sw->finger[j].time_last_down < sw->finger[i].time_last_down)
               update_pointer = false;
         }
      }
   }
   if (!update_pointer)
      return;

   if (!sw->touch_mouse_indirect)
   {
      int x;
      int y;
      switch_normalized_to_screen_xy(&x, &y, event->tfinger.x, event->tfinger.y);
      sw->mouse_delta = VIDEO_POS_PACK(x - VIDEO_POS_X(sw->mouse_pos), y - VIDEO_POS_Y(sw->mouse_pos));
      sw->mouse_pos = VIDEO_POS_PACK(x, y);
   }
   else
   {
      /* for relative mode, use the pointer speed setting */
      int dx        = event->tfinger.dx * TOUCH_MAX_X * 256 * 
         sw->touch_mouse_speed_factor;
      int dy        = event->tfinger.dy * TOUCH_MAX_Y * 256 * 
         sw->touch_mouse_speed_factor;
      int x_rel;
      int y_rel;
      sw->hires_dx += dx;
      sw->hires_dy += dy;
      x_rel         = sw->hires_dx / 256;
      y_rel         = sw->hires_dy / 256;
      if (x_rel || y_rel)
      {
         sw->mouse_delta = VIDEO_POS_PACK(x_rel, y_rel);
         VIDEO_POS_ADD(sw->mouse_pos, x_rel, y_rel);
      }
      sw->hires_dx         %= 256;
      sw->hires_dy         %= 256;
   }
}

static void switch_normalized_to_screen_xy(
      int *screenX, int *screenY, float x, float y)
{
   /* map to display */
   *screenX = x * TOUCH_MAX_X;
   *screenY = y * TOUCH_MAX_Y;
}

static void switch_finish_simulated_mouse_clicks(
      switch_input_t *sw, uint64_t currentTime)
{
   unsigned int i;
   for (i = 0; i < 2; i++)
   {
      if (sw->simulated_click_start_time[i] == 0)
         continue;

      if (currentTime - sw->simulated_click_start_time[i] 
            < SIMULATED_CLICK_DURATION)
         continue;

      if (i == 0)
         sw->mouse_button_left = false;
      else
         sw->mouse_button_right = false;

      sw->simulated_click_start_time[i] = 0;
   }
}

static void switch_input_free_input(void *data)
{
   unsigned i,j;
   switch_input_t *sw = (switch_input_t*) data;

   if (!sw)
      return;

   for (i = 0; i < DEFAULT_MAX_PADS; i++)
      if (sw->sixaxis_handles_count[i] > 0)
         for (j = 0; j < sw->sixaxis_handles_count[i]; j++)
            hidStopSixAxisSensor(sw->sixaxis_handles[i][j]);

   free(sw);
}

static void* switch_input_init(const char *joypad_driver)
{
   unsigned int i;
   switch_input_t *sw = (switch_input_t*) calloc(1, sizeof(*sw));
   if (!sw)
      return NULL;

    hidInitializeTouchScreen();
    hidInitializeMouse();
    hidInitializeKeyboard();

   /* Here we assume that the touch screen is always 1280x720 */
   input_keymaps_init_keyboard_lut(rarch_key_map_switch);
   for (i = 0; i <= SWITCH_MAX_SCANCODE; i++)
      sw->keyboard_state[i]     = false;

   sw->mouse_pos = 0;
   sw->mouse_previous_buttons   = 0;

   /* touch mouse init */
   sw->touch_mouse_indirect     = true;
   /* direct mode is not calibrated it seems */
   sw->touch_mouse_speed_factor = 1.0f;
   for (i = 0; i < MAX_NUM_FINGERS; i++)
      sw->finger[i].id = NO_TOUCH;

   sw->multi_finger_dragging = DRAG_NONE;

   for (i = 0; i < 2; i++)
      sw->simulated_click_start_time[i] = 0;
   for (i = 0; i < DEFAULT_MAX_PADS; i++)
      sw->sixaxis_handles_count[i]      = 0;

   return sw;
}

static uint64_t switch_input_get_capabilities(void *data)
{
   return
           (1 << RETRO_DEVICE_POINTER) 
         | (1 << RETRO_DEVICE_KEYBOARD) 
         | (1 << RETRO_DEVICE_MOUSE) |
           (1 << RETRO_DEVICE_JOYPAD) 
         | (1 << RETRO_DEVICE_ANALOG);
}

static bool switch_input_set_sensor_state(void *data, unsigned port,
      enum retro_sensor_action action, unsigned event_rate)
{
   unsigned i, handles_count;
   switch_input_t *sw = (switch_input_t*) data;

   if (sw)
   {
      bool available = false;
      switch(action)
      {
         case RETRO_SENSOR_ILLUMINANCE_ENABLE:
            appletIsIlluminanceAvailable(&available);
            return available;

         case RETRO_SENSOR_ILLUMINANCE_DISABLE:
         case RETRO_SENSOR_ACCELEROMETER_DISABLE:
         case RETRO_SENSOR_GYROSCOPE_DISABLE:
            return true;

         case RETRO_SENSOR_ACCELEROMETER_ENABLE:
         case RETRO_SENSOR_GYROSCOPE_ENABLE:
#ifdef __SWITCH2__
            if (port == 0)
            {
               if (!sw->player_one_motion_requested)
                  RARCH_LOG("[Switch 2] Player 1 motion requested, initial style 0x%x.\n",
                        (unsigned)hidGetNpadStyleSet(HidNpadIdType_No1));
               sw->player_one_motion_requested = true;
               return true;
            }
#endif
            if (port < DEFAULT_MAX_PADS && sw->sixaxis_handles_count[port] == 0)
            {
               hidGetSixAxisSensorHandles(&sw->sixaxis_handles[port][0], 2, port, HidNpadStyleTag_NpadJoyDual);
               hidGetSixAxisSensorHandles(&sw->sixaxis_handles[port][2], 1, port, HidNpadStyleTag_NpadFullKey);

               if (port == 0)
               {
                  hidGetSixAxisSensorHandles(&sw->sixaxis_handles[port][3], 1, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld);
                  handles_count = 4;
               }
               else
                  handles_count = 3;

               for (i = 0; i < handles_count; i++)
                  hidStartSixAxisSensor(sw->sixaxis_handles[port][i]);

               sw->sixaxis_handles_count[port] = handles_count;
            }
            return true;
         case RETRO_SENSOR_DUMMY:
            break;
      }
   }

   return false;
}

static float switch_input_get_sensor_input(void *data,
      unsigned port, unsigned id)
{
   float f;
   unsigned int i;
   HidSixAxisSensorState sixaxis;
   switch_input_t *sw = (switch_input_t*) data;

   if (id >= RETRO_SENSOR_ACCELEROMETER_X && id <= RETRO_SENSOR_GYROSCOPE_Z
      && port < DEFAULT_MAX_PADS)
   {
#ifdef __SWITCH2__
      if (port == 0)
      {
         if (!sw->motion_valid)
            return 0.0f;
         sixaxis = sw->motion_sample;
      }
      else
#endif
      {
         for (i = 0; i < sw->sixaxis_handles_count[port]; i++)
         {
            if (hidGetSixAxisSensorStates(sw->sixaxis_handles[port][i], &sixaxis, 1)
                  && sixaxis.delta_time)
               break;
         }

         if (i == sw->sixaxis_handles_count[port])
            return 0.0f;
      }

      switch(id)
      {
         case RETRO_SENSOR_ACCELEROMETER_X:
            return sixaxis.acceleration.x;
         case RETRO_SENSOR_ACCELEROMETER_Y:
            return sixaxis.acceleration.y;
         case RETRO_SENSOR_ACCELEROMETER_Z:
            return sixaxis.acceleration.z;
         case RETRO_SENSOR_GYROSCOPE_X:
            return sixaxis.angular_velocity.x;
         case RETRO_SENSOR_GYROSCOPE_Y:
            return sixaxis.angular_velocity.y;
         case RETRO_SENSOR_GYROSCOPE_Z:
            return sixaxis.angular_velocity.z;
      }
   }

   if (id == RETRO_SENSOR_ILLUMINANCE)
   {
      appletGetCurrentIlluminance(&f);
      return f;
   }

   return 0.0f;
}

input_driver_t input_switch = {
   switch_input_init,
   switch_input_poll,
   switch_input_state,
   switch_input_free_input,
   switch_input_set_sensor_state,
   switch_input_get_sensor_input,
   switch_input_get_capabilities,
   "switch",
   NULL,                            /* grab_mouse */
   NULL,
   NULL
};
