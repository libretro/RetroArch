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

#ifndef __INPUT_POINTER_FRAME_H
#define __INPUT_POINTER_FRAME_H

#include <compat/intrinsics.h>

/* What the frontend keeps of the mice and touches an input driver
 * publishes at its poll, and how it answers for the mouse, the pointer
 * and the lightgun's aim from them. input_driver.c is its one user; it
 * is a header so that a test can drive the same code
 * (samples/input/pointer_frame). It needs input_driver.h,
 * gfx/video_driver.h's viewport calls and <string.h> before it. */

/* Android's 16 slots on the main window and 16 fingers on the second
 * display */
#define INPUT_TOUCHES_MAX 32

/* The pointing devices an input driver published at this poll, and
 * their places in the viewport, worked out the first time one is asked
 * for after the poll and kept until the next. */
static struct
{
   input_pointer_frame_t frame[MAX_USERS];
   uint32_t confined_pos[MAX_USERS];  /* in the viewport, held to its edges */
   uint32_t viewport_pos[MAX_USERS];  /* in the viewport, -0x8000 outside it */
   uint32_t screen_pos[MAX_USERS];
   uint32_t read_as[MAX_USERS];       /* the device kind last read as */
   uint32_t touch_pos[INPUT_TOUCHES_MAX];      /* in the window; 0: none */
   uint32_t touch_confined_pos[INPUT_TOUCHES_MAX];
   uint32_t touch_screen_pos[INPUT_TOUCHES_MAX];
#ifdef HAVE_VIDEO_WINDOWS
   input_video_window_t window[MAX_USERS];  /* where in_window says */
   input_video_window_t touch_window[INPUT_TOUCHES_MAX];
#endif
   struct video_viewport vp;
#ifdef HAVE_VIDEO_WINDOWS
   uint16_t in_window;                /* a bit a device: in a screen's own */
   uint32_t touch_in_window;
#endif
   uint16_t have_confined;            /* a bit a device: done this poll */
   uint16_t have_viewport;
   uint32_t touch_viewport_pos[INPUT_TOUCHES_MAX];  /* -0x8000 outside */
   uint32_t have_touch;               /* a bit a touch: done this poll */
   uint32_t have_touch_viewport;
   uint32_t touch_present;            /* a bit a touch: a contact is there */
   uint32_t touch_down;               /* ... and is pressed */
   uint8_t  count;
   uint8_t  touch_count;
   uint16_t flags;                    /* enum input_pointers_flags */
   bool     vp_asked;
   bool     vp_ok;
} input_pointers;

#if defined(HAVE_VIDEO_WINDOWS) && defined(HAVE_MENU) && !defined(VIDEO_WINDOWS_PLACED)
/* The includer's: the window the menu is up in, 0 for the main one;
 * -1 while it is not up */
static int input_pointer_menu_window(void);
#endif

#ifdef HAVE_VIDEO_WINDOWS
/* Keep the window assignments and classify them in one pass. A closed
 * or recreated window still owns its slots, but cannot press anything.
 * Drivers may already have written into the lent array @kept. */
static uint32_t input_pointer_windows_set(input_video_window_t *kept,
      const input_video_window_t *windows, unsigned count, uint32_t *muted)
{
   unsigned i;
   uint32_t in_window = 0;
#if defined(HAVE_MENU) && !defined(VIDEO_WINDOWS_PLACED)
   int menu = -1;
#endif
   *muted = 0;
   if (!windows)
      return 0;
   if (windows != kept)
      memcpy(kept, windows, count * sizeof(*windows));
   for (i = 0; i < count; i++)
   {
      uint32_t bit = (uint32_t)1 << i;
      unsigned window = kept[i].window;
      if (!window)
         continue;
#if defined(HAVE_MENU) && !defined(VIDEO_WINDOWS_PLACED)
      /* Ask once, only when a screen has its own window. */
      if (!in_window)
         menu = input_pointer_menu_window();
      if (menu >= 0 && window != (unsigned)menu)
         *muted |= bit;
#endif
      if (!video_driver_window_live(window, kept[i].generation))
         *muted |= bit;
      in_window |= bit;
   }
   return in_window;
}
#endif

static void input_pointer_frames_set(const input_pointer_frame_t *frames,
      const input_video_window_t *windows, unsigned count, unsigned flags)
{
   if (count > MAX_USERS)
      count = MAX_USERS;
   /* written in place by a driver the frames were lent to */
   if (frames != input_pointers.frame)
      memcpy(input_pointers.frame, frames, count * sizeof(*frames));
#ifdef HAVE_VIDEO_WINDOWS
   {
      unsigned i;
      uint32_t muted;
      input_pointers.in_window = (uint16_t)input_pointer_windows_set(
            input_pointers.window, windows, count, &muted);
      for (i = 0; muted; i++, muted >>= 1)
         if (muted & 1)
            input_pointers.frame[i].buttons = 0;
   }
#else
   (void)windows;
#endif
   input_pointers.count         = (uint8_t)count;
   input_pointers.flags         = (uint16_t)flags;
   input_pointers.have_confined = 0;
   input_pointers.have_viewport = 0;
   input_pointers.vp_asked      = false;
}

/* Where a touch is, whether there is one, and whether it is down are
 * three things. A place can hold a contact that has lifted - the last
 * place of a finger, a pen in the air - and a contact can be at 0,0,
 * the window's corner: neither is told by the position. */
static void input_pointer_touches_set(const uint32_t *pos,
      const input_video_window_t *windows, unsigned count,
      unsigned present, unsigned down)
{
   uint32_t all;
   if (count > INPUT_TOUCHES_MAX)
      count = INPUT_TOUCHES_MAX;
   all = (count < 32) ? (((uint32_t)1 << count) - 1) : 0xffffffffu;
   /* written in place by a driver the places were lent to */
   if (pos != input_pointers.touch_pos)
      memcpy(input_pointers.touch_pos, pos, count * sizeof(*pos));
#ifdef HAVE_VIDEO_WINDOWS
   {
      uint32_t muted;
      input_pointers.touch_in_window = input_pointer_windows_set(
            input_pointers.touch_window, windows, count, &muted);
      down &= ~muted;
   }
#else
   (void)windows;
#endif
   input_pointers.touch_count   = (uint8_t)count;
   input_pointers.touch_present = (uint32_t)present & all;
   input_pointers.touch_down    = (uint32_t)down & (uint32_t)present & all;
   input_pointers.have_touch    = 0;
   input_pointers.have_touch_viewport  = 0;
}

static bool input_pointer_viewport(void)
{
   if (!input_pointers.vp_asked)
   {
      input_pointers.vp.pos       = 0;
      input_pointers.vp.dims      = 0;
      input_pointers.vp.full_dims = 0;
      input_pointers.vp_ok        = video_driver_get_viewport_info(&input_pointers.vp);
      input_pointers.vp_asked     = true;
   }
   return input_pointers.vp_ok;
}

/* The published device a port reads as @device. */
static unsigned input_pointer_of_port(unsigned port, unsigned device)
{
   if (input_pointers.flags & INPUT_POINTERS_BY_MOUSE_INDEX)
   {
      if (     (input_pointers.flags & INPUT_POINTERS_AIM_EVERY_PORT)
            && device != RETRO_DEVICE_MOUSE
            && device != RARCH_DEVICE_MOUSE_SCREEN)
         return 0;
      return input_mouse_port_index(port);
   }
   return (input_pointers.count == 1) ? 0 : port;
}

#ifdef HAVE_VIDEO_WINDOWS
/* @pos in a screen's own window, through the layout it last published:
 * off-screen once the window is gone, and nowhere on the main window's
 * screen. False once it is gone, which under threaded video can be
 * after the poll. */
static bool input_pointer_window_place(const input_video_window_t *w,
      uint32_t pos, bool confined, uint32_t *place, uint32_t *screen_pos)
{
   /* No place on the main window's screen; across its own while the
    * overlay is drawn there */
   *screen_pos = VIDEO_POS_PACK(-0x8000, -0x8000);
   video_driver_window_overlay_point(w->window, w->generation,
         VIDEO_POS_X(pos), VIDEO_POS_Y(pos), screen_pos);
   if (video_driver_translate_window_point(w->window, w->generation,
            VIDEO_POS_X(pos), VIDEO_POS_Y(pos), !confined, place))
      return true;
   *place      = VIDEO_POS_PACK(-0x8000, -0x8000);
   return video_driver_window_live(w->window, w->generation);
}
#endif

/* Device @i's place in the viewport, or its own window's, and on the
 * screen; false when there is no viewport to place it in. */
static bool input_pointer_place(unsigned i, bool confined,
      uint32_t *pos, uint32_t *screen_pos)
{
   uint16_t bit   = (uint16_t)(1 << i);
   uint16_t *have = confined
      ? &input_pointers.have_confined : &input_pointers.have_viewport;
#ifdef HAVE_VIDEO_WINDOWS
   bool in_window = (input_pointers.in_window & bit) != 0;
#else
   bool in_window = false;
#endif

   if (!in_window && !input_pointer_viewport())
      return false;
   if (!(*have & bit))
   {
      uint32_t place = 0;
#ifdef HAVE_VIDEO_WINDOWS
      if (in_window)
      {
         if (!input_pointer_window_place(&input_pointers.window[i],
                  input_pointers.frame[i].pos, confined,
                  &place, &input_pointers.screen_pos[i]))
            input_pointers.frame[i].buttons = 0;
      }
      else
#endif
      if (!video_driver_translate_coord_viewport(&input_pointers.vp,
               VIDEO_POS_X(input_pointers.frame[i].pos),
               VIDEO_POS_Y(input_pointers.frame[i].pos),
               &place, &input_pointers.screen_pos[i], !confined))
      {
         input_pointers.vp_ok = false;
         return false;
      }
      if (confined)
         input_pointers.confined_pos[i] = place;
      else
         input_pointers.viewport_pos[i] = place;
      *have |= bit;
   }
   *pos        = confined
      ? input_pointers.confined_pos[i] : input_pointers.viewport_pos[i];
   *screen_pos = input_pointers.screen_pos[i];
   return true;
}

/* Touch @t's place in the viewport, or its own window's - held to its
 * edges, or -0x8000 outside it - and on the screen; false when there is
 * no viewport. */
static bool input_touch_place(unsigned t, bool confined,
      uint32_t *pos, uint32_t *screen_pos)
{
   uint32_t bit   = (uint32_t)1 << t;
   uint32_t *have = confined
      ? &input_pointers.have_touch : &input_pointers.have_touch_viewport;
   uint32_t *kept = confined
      ? &input_pointers.touch_confined_pos[t]
      : &input_pointers.touch_viewport_pos[t];
#ifdef HAVE_VIDEO_WINDOWS
   bool in_window = (input_pointers.touch_in_window & bit) != 0;
#else
   bool in_window = false;
#endif

   if (!in_window && !input_pointer_viewport())
      return false;
   if (!(*have & bit))
   {
#ifdef HAVE_VIDEO_WINDOWS
      if (in_window)
      {
         if (!input_pointer_window_place(&input_pointers.touch_window[t],
                  input_pointers.touch_pos[t], confined,
                  kept, &input_pointers.touch_screen_pos[t]))
            input_pointers.touch_down &= ~bit;
      }
      else
#endif
      if (!video_driver_translate_coord_viewport(&input_pointers.vp,
               VIDEO_POS_X(input_pointers.touch_pos[t]),
               VIDEO_POS_Y(input_pointers.touch_pos[t]),
               kept, &input_pointers.touch_screen_pos[t], !confined))
      {
         input_pointers.vp_ok = false;
         return false;
      }
      *have |= bit;
   }
   *pos        = *kept;
   *screen_pos = input_pointers.touch_screen_pos[t];
   return true;
}

/* The on-screen pointer (RARCH_DEVICE_POINTER_SCREEN) is the second
 * list's: the overlay is drawn across a screen's own window on a touch
 * panel (VIDEO_WINDOW_UI_OVERLAY), whose touches the second list has */
static bool input_pointer_screen_second(void)
{
#ifdef HAVE_VIDEO_WINDOWS
   return video_driver_overlay_on_touch_screen();
#else
   return false;
#endif
}

/* Whether touch @t is the second list's (@second) or the main one's:
 * with WINDOWS_SECOND by its window; else the second is the touches in
 * the window the overlay is drawn across, and every touch is the main
 * list's. */
static bool input_touch_in_list(unsigned t, bool second)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (input_pointers.flags & INPUT_POINTERS_WINDOWS_SECOND)
      return ((input_pointers.touch_in_window >> t) & 1) == (second ? 1u : 0u);
   if (second)
   {
      uint32_t at;
      return ((input_pointers.touch_in_window >> t) & 1)
         && video_driver_window_overlay_point(
               input_pointers.touch_window[t].window,
               input_pointers.touch_window[t].generation, 0, 0, &at);
   }
#else
   (void)t;
#endif
   return !second;
}

/* The slot of index @idx of a list, present or not; -1 for none. */
static int input_touch_slot(unsigned idx, bool second)
{
   if (idx >= input_pointers.touch_count)
      return -1;
#ifdef HAVE_VIDEO_WINDOWS
   /* Only a split main list or an overlay needs window filtering. */
   if (input_pointers.touch_in_window
         && (second || (input_pointers.flags & INPUT_POINTERS_WINDOWS_SECOND)))
   {
      unsigned t;
      for (t = 0; t < input_pointers.touch_count; t++)
      {
         if (!input_touch_in_list(t, second))
            continue;
         if (!idx)
            return (int)t;
         idx--;
      }
      return -1;
   }
#endif
   return second ? -1 : (int)idx;
}

/* Whether touch @t is inside what it is read against: the viewport or
 * its window's screens, or (@screen) the main window. */
static bool input_touch_inside(unsigned t, bool screen)
{
   uint32_t pos;
   uint32_t screen_pos;
   if (!input_touch_place(t, false, &pos, &screen_pos))
      return false;
   if (screen)
      pos = screen_pos;
   return VIDEO_POS_X(pos) != -0x8000 && VIDEO_POS_Y(pos) != -0x8000;
}

/* Device @i's place in the main window, as published; none for one in
 * a screen's own window. */
static uint32_t input_pointer_screen_place(unsigned i)
{
#ifdef HAVE_VIDEO_WINDOWS
   if (input_pointers.in_window & (1 << i))
      return VIDEO_POS_PACK(-0x8000, -0x8000);
#endif
   return input_pointers.frame[i].pos;
}

#ifdef HAVE_VIDEO_WINDOWS
/* Device @i and the touches down, placed if in a screen's own window,
 * before a press is read without a place: placing lets go of one
 * whose window went since the poll. */
static void input_pointer_place_windows(unsigned i, bool touches)
{
   uint32_t pos, screen_pos;
   uint32_t pending;
   if (     i < input_pointers.count
         && (input_pointers.in_window & (1 << i))
         && input_pointers.frame[i].buttons)
      input_pointer_place(i, true, &pos, &screen_pos);
   if (!touches)
      return;
   pending = input_pointers.touch_in_window & input_pointers.touch_down
           & ~input_pointers.have_touch;
   for (; pending; pending &= pending - 1)
      input_touch_place((unsigned)compat_ctz(pending), true, &pos, &screen_pos);
}
#endif

/* Whether mouse @f, standing for touch @idx, is down. */
static bool input_pointer_mouse_down(const input_pointer_frame_t *f,
      unsigned idx)
{
   if (!(input_pointers.flags & INPUT_POINTERS_MOUSE_3_TOUCHES))
      return (f->buttons & INPUT_POINTER_LEFT) != 0;
   if (idx == 0)
      return (f->buttons & (INPUT_POINTER_LEFT
               | INPUT_POINTER_RIGHT | INPUT_POINTER_MIDDLE)) != 0;
   if (idx == 1)
      return (f->buttons & (INPUT_POINTER_RIGHT
               | INPUT_POINTER_MIDDLE)) != 0;
   return (f->buttons & INPUT_POINTER_MIDDLE) != 0;
}

/* A screen-window mouse stands for the overlay pointer only in the
 * live window that draws it. The core's separate touch list still
 * uses real contacts. */
static bool input_pointer_mouse_list(unsigned i, bool second, bool screen)
{
   if (!second)
      return true;
#ifdef HAVE_VIDEO_WINDOWS
   if (screen && i < input_pointers.count && (input_pointers.in_window & (1u << i)))
   {
      uint32_t pos;
      const input_video_window_t *w = &input_pointers.window[i];
      return video_driver_window_overlay_point(w->window, w->generation,
            VIDEO_POS_X(input_pointers.frame[i].pos),
            VIDEO_POS_Y(input_pointers.frame[i].pos), &pos)
         && pos != VIDEO_POS_PACK(-0x8000, -0x8000);
   }
#else
   (void)i;
   (void)screen;
#endif
   return false;
}

/* Pointer @idx of mouse @i: the touch in slot @slot (-1: none) if
 * there is one, else the mouse standing for it - if the port has a
 * mouse, the list is the main one and the driver lets it stand in.
 * False if there is neither, or no viewport to place it in. */
static bool input_pointer_touch(unsigned i, unsigned idx, bool use_mouse,
      int slot, uint32_t *pos, uint32_t *screen_pos, bool *down)
{
   const input_pointer_frame_t *f = &input_pointers.frame[
      i < input_pointers.count ? i : 0];
   bool real    = slot >= 0
               && (input_pointers.touch_present & ((uint32_t)1 << slot));
   bool three   = (input_pointers.flags & INPUT_POINTERS_MOUSE_3_TOUCHES) != 0;
   bool mouse   = use_mouse
               && !(input_pointers.flags & INPUT_POINTERS_TOUCH_SLOTS)
               && i < input_pointers.count && idx < (three ? 3u : 1u);
   bool confined = !(input_pointers.flags & INPUT_POINTERS_POINTER_OFFSCREEN);

   if (!real && !mouse)
      return false;
   if (real
         ? !input_touch_place((unsigned)slot, confined, pos, screen_pos)
         : !input_pointer_place(i, confined, pos, screen_pos))
      return false;
   *down = real && (input_pointers.touch_down & ((uint32_t)1 << slot));
   if (     !*down && mouse
         && !(real && (input_pointers.flags & INPUT_POINTERS_TOUCH_ALONE)))
      *down = input_pointer_mouse_down(f, idx);
   return true;
}

/* How many pointers of a list are down: its touches that are, or the
 * mouse standing for one. */
static unsigned input_pointer_count(unsigned i, bool second, bool screen)
{
   unsigned n = 0;
   uint32_t down;
   int first;
#ifdef HAVE_VIDEO_WINDOWS
   input_pointer_place_windows(i, true);
#endif
   /* Placement may have released a touch whose window disappeared. */
   down = input_pointers.touch_down;
   for (; down; down &= down - 1)
      if (input_touch_in_list((unsigned)compat_ctz(down), second))
         n++;
   if (n || !input_pointer_mouse_list(i, second, screen)
         || (input_pointers.flags & INPUT_POINTERS_TOUCH_SLOTS))
      return n;
   first = input_touch_slot(0, false);
   if (     (input_pointers.flags & INPUT_POINTERS_TOUCH_ALONE)
         && first >= 0
         && (input_pointers.touch_present & ((uint32_t)1 << first)))
      return 0;
   if (i < input_pointers.count)
      return input_pointer_mouse_down(&input_pointers.frame[i], 0) ? 1 : 0;
   return 0;
}

/* Where the lightgun of device @i, read at @idx, aims: at the main
 * list's first touch, for a driver that has it so and while there is
 * one - with TOUCH_SLOTS at touch @idx, and only there - else at the
 * mouse. */
static bool input_gun_place(unsigned i, unsigned idx, uint32_t *pos)
{
   uint32_t screen_pos;
   if (input_pointers.flags & INPUT_POINTERS_GUN_AT_TOUCH)
   {
      bool slots = (input_pointers.flags & INPUT_POINTERS_TOUCH_SLOTS) != 0;
      int slot   = input_touch_slot(slots ? idx : 0, false);
      if (     slot >= 0
            && (input_pointers.touch_present & ((uint32_t)1 << slot)))
         return input_touch_place((unsigned)slot, false, pos, &screen_pos);
      if (slots)
         return false;
   }
   if (i >= input_pointers.count)
      return false;
   return input_pointer_place(i, false, pos, &screen_pos);
}

/* A mouse's, a pointer's or a lightgun aim's position, packed. False if
 * the frontend does not hold it and the driver is to be asked. */
static bool input_pointer_frame_pos(unsigned port, unsigned device,
      unsigned idx, uint32_t *pos)
{
   unsigned i;
   uint32_t screen_pos;
   unsigned flags = input_pointers.flags;

   if (!input_pointers.count)
      return false;
   if (     (flags & INPUT_POINTERS_MOUSE_BY_DRIVER)
         && (     device == RETRO_DEVICE_MOUSE
               || device == RARCH_DEVICE_MOUSE_SCREEN
               || (     device == RETRO_DEVICE_LIGHTGUN
                     && !(flags & INPUT_POINTERS_GUN_AT_TOUCH))))
      return false;
   *pos = 0;
   i    = input_pointer_of_port(port, device);
   /* count never exceeds MAX_USERS (input_pointer_frames_set clamps
    * it); the second test says so to the compiler. */
   if (i < input_pointers.count && i < MAX_USERS)
      input_pointers.read_as[i] = device;
   else if (  device != RETRO_DEVICE_POINTER
           && device != RARCH_DEVICE_POINTER_SCREEN)
      return true;   /* no mouse here; a pointer may still be a touch */
   switch (device)
   {
      case RETRO_DEVICE_MOUSE:
         *pos = input_pointers.frame[i].rel;
         return true;
      case RARCH_DEVICE_MOUSE_SCREEN:
         *pos = input_pointer_screen_place(i);
         return true;
      case RETRO_DEVICE_POINTER:
      case RARCH_DEVICE_POINTER_SCREEN:
         {
            uint32_t vp_pos = 0;
            bool down;
            bool screen = device == RARCH_DEVICE_POINTER_SCREEN;
            bool second = screen && input_pointer_screen_second();
            screen_pos = 0;
            input_pointer_touch(i, idx, input_pointer_mouse_list(i, second, screen),
                  input_touch_slot(idx, second),
                  &vp_pos, &screen_pos, &down);
            *pos = (device == RETRO_DEVICE_POINTER) ? vp_pos : screen_pos;
         }
         return true;
      case RETRO_DEVICE_LIGHTGUN:
         input_gun_place(i, idx, pos);
         return true;
      default:
         break;
   }
   return false;
}

#ifdef HAVE_OVERLAY
/* Finger @idx of the pointer @port reads as @device (RETRO_DEVICE_POINTER
 * or RARCH_DEVICE_POINTER_SCREEN), down or not and where, packed, at one
 * look: what reading PRESSED, X and Y in turn gives. 1 down, 0 not; -1
 * if the frontend does not hold it and the driver is to be asked. */
static int input_pointer_frame_finger(unsigned port, unsigned device,
      unsigned idx, uint32_t *pos)
{
   unsigned i;
   int slot;
   bool real;
   uint32_t vp_pos     = 0;
   uint32_t screen_pos = 0;
   bool screen         = (device == RARCH_DEVICE_POINTER_SCREEN);
   bool second         = screen && input_pointer_screen_second();
   bool down;

   if (!input_pointers.count)
      return -1;
   *pos = 0;
   i    = input_pointer_of_port(port, device);
   if (i < input_pointers.count && i < MAX_USERS)
      input_pointers.read_as[i] = device;
   slot = input_touch_slot(idx, second);
   real = slot >= 0
      && (input_pointers.touch_present & ((uint32_t)1 << slot));
   if (!input_pointer_touch(i, idx, input_pointer_mouse_list(i, second, screen), slot, &vp_pos, &screen_pos,
            &down))
      return 0;
   *pos = screen ? screen_pos : vp_pos;
   return (down
         && (  !real
            || !(input_pointers.flags & INPUT_POINTERS_PRESSED_INSIDE)
            || input_touch_inside((unsigned)slot, screen))) ? 1 : 0;
}
#endif

/* One value of a mouse, a pointer or a lightgun's aim. False if the
 * frontend does not hold it and the driver is to be asked. */
static bool input_pointer_frame_read(unsigned port, unsigned device,
      unsigned idx, unsigned id, int16_t *out)
{
   const input_pointer_frame_t *f;
   unsigned i;
   uint32_t pos;
   unsigned flags = input_pointers.flags;

   if (!input_pointers.count)
      return false;
   switch (device)
   {
      case RETRO_DEVICE_MOUSE:
      case RARCH_DEVICE_MOUSE_SCREEN:
         if (flags & INPUT_POINTERS_MOUSE_BY_DRIVER)
            return false;
         break;
      case RARCH_DEVICE_POINTER_SECOND:
         if (!(flags & INPUT_POINTERS_WINDOWS_SECOND))
            return false;
         /* fall through */
      case RETRO_DEVICE_POINTER:
      case RARCH_DEVICE_POINTER_SCREEN:
         if (     (flags & INPUT_POINTERS_POINTER_IDS_BY_DRIVER)
               && id != RETRO_DEVICE_ID_POINTER_X
               && id != RETRO_DEVICE_ID_POINTER_Y
               && id != RETRO_DEVICE_ID_POINTER_PRESSED
               && id != RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN
               && id != RETRO_DEVICE_ID_POINTER_COUNT)
            return false;
         break;
      case RETRO_DEVICE_LIGHTGUN:
         /* its aim; its buttons are binds, and the driver's */
         if (     id == RETRO_DEVICE_ID_LIGHTGUN_X
               || id == RETRO_DEVICE_ID_LIGHTGUN_Y)
         {
            if (flags & INPUT_POINTERS_MOUSE_BY_DRIVER)
               return false;
            break;
         }
         if (     id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X
               || id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y)
         {
            if (     (flags & INPUT_POINTERS_MOUSE_BY_DRIVER)
                  && !(flags & INPUT_POINTERS_GUN_AT_TOUCH))
               return false;
            break;
         }
         if (id == RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN)
            break;
         return false;
      default:
         return false;
   }
   *out = 0;
   i    = input_pointer_of_port(port, device);
   /* count never exceeds MAX_USERS (input_pointer_frames_set clamps
    * it); the second test says so to the compiler. */
   if (i < input_pointers.count && i < MAX_USERS)
      input_pointers.read_as[i] = device;
   else if (  device != RETRO_DEVICE_POINTER
           && device != RARCH_DEVICE_POINTER_SCREEN
           && device != RARCH_DEVICE_POINTER_SECOND)
      return true;   /* no mouse here; a pointer may still be a touch */
   f = &input_pointers.frame[i < input_pointers.count ? i : 0];

   switch (device)
   {
      case RETRO_DEVICE_MOUSE:
      case RARCH_DEVICE_MOUSE_SCREEN:
         pos = (device == RETRO_DEVICE_MOUSE)
            ? f->rel : input_pointer_screen_place(i);
#ifdef HAVE_VIDEO_WINDOWS
         input_pointer_place_windows(i, false);
#endif
         switch (id)
         {
            case RETRO_DEVICE_ID_MOUSE_X:
               *out = VIDEO_POS_X(pos);
               break;
            case RETRO_DEVICE_ID_MOUSE_Y:
               *out = VIDEO_POS_Y(pos);
               break;
            case RETRO_DEVICE_ID_MOUSE_LEFT:
               *out = (f->buttons & INPUT_POINTER_LEFT) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_RIGHT:
               *out = (f->buttons & INPUT_POINTER_RIGHT) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_MIDDLE:
               *out = (f->buttons & INPUT_POINTER_MIDDLE) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_BUTTON_4:
               *out = (f->buttons & INPUT_POINTER_BUTTON_4) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_BUTTON_5:
               *out = (f->buttons & INPUT_POINTER_BUTTON_5) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_WHEELUP:
               *out = (f->buttons & INPUT_POINTER_WHEEL_UP) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_WHEELDOWN:
               *out = (f->buttons & INPUT_POINTER_WHEEL_DOWN) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELUP:
               *out = (f->buttons & INPUT_POINTER_HWHEEL_UP) != 0;
               break;
            case RETRO_DEVICE_ID_MOUSE_HORIZ_WHEELDOWN:
               *out = (f->buttons & INPUT_POINTER_HWHEEL_DOWN) != 0;
               break;
            default:
               break;
         }
         break;
      case RETRO_DEVICE_POINTER:
      case RARCH_DEVICE_POINTER_SCREEN:
      case RARCH_DEVICE_POINTER_SECOND:
         {
            uint32_t screen_pos;
            bool down;
            bool screen = (device == RARCH_DEVICE_POINTER_SCREEN);
            bool second = (device == RARCH_DEVICE_POINTER_SECOND)
               || (screen && input_pointer_screen_second());
            int slot;
            bool real;
            if (id == RETRO_DEVICE_ID_POINTER_COUNT)
            {
               *out = (int16_t)input_pointer_count(i, second, screen);
               break;
            }
            slot = input_touch_slot(idx, second);
            real = slot >= 0
               && (input_pointers.touch_present & ((uint32_t)1 << slot));
            if (!input_pointer_touch(i, idx, input_pointer_mouse_list(i, second, screen), slot,
                     &pos, &screen_pos, &down))
               break;
            if (screen)
               pos = screen_pos;
            switch (id)
            {
               case RETRO_DEVICE_ID_POINTER_X:
                  *out = VIDEO_POS_X(pos);
                  break;
               case RETRO_DEVICE_ID_POINTER_Y:
                  *out = VIDEO_POS_Y(pos);
                  break;
               case RETRO_DEVICE_ID_POINTER_PRESSED:
                  *out = down
                     && (  !real
                        || !(flags & INPUT_POINTERS_PRESSED_INSIDE)
                        || input_touch_inside((unsigned)slot, screen));
                  break;
               case RETRO_DEVICE_ID_POINTER_IS_OFFSCREEN:
                  /* the touch's own place in the viewport */
                  if (real && (flags & INPUT_POINTERS_TOUCH_SLOTS))
                     input_touch_place((unsigned)slot, false,
                           &pos, &screen_pos);
                  *out = input_driver_pointer_is_offscreen(
                        VIDEO_POS_X(pos), VIDEO_POS_Y(pos));
                  break;
               default:
                  break;
            }
         }
         break;
      case RETRO_DEVICE_LIGHTGUN:
         if (     id == RETRO_DEVICE_ID_LIGHTGUN_X
               || id == RETRO_DEVICE_ID_LIGHTGUN_Y)
         {
            /* deprecated: the mouse's motion */
            *out = (id == RETRO_DEVICE_ID_LIGHTGUN_X)
               ? VIDEO_POS_X(f->rel) : VIDEO_POS_Y(f->rel);
         }
         else if (     id == RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN
                  && (flags & INPUT_POINTERS_TOUCH_SLOTS))
         {
            /* the touch at its index, whatever aims the gun */
            uint32_t screen_pos;
            int slot = input_touch_slot(idx, false);
            if (     slot >= 0
                  && (input_pointers.touch_present & ((uint32_t)1 << slot))
                  && input_touch_place((unsigned)slot, false,
                     &pos, &screen_pos))
               *out = input_driver_pointer_is_offscreen(
                     VIDEO_POS_X(pos), VIDEO_POS_Y(pos));
         }
         else
         {
            if (!input_gun_place(i, idx, &pos))
               break;
            if (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X)
               *out = VIDEO_POS_X(pos);
            else if (id == RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y)
               *out = VIDEO_POS_Y(pos);
            else
               *out = input_driver_pointer_is_offscreen(
                     VIDEO_POS_X(pos), VIDEO_POS_Y(pos));
         }
         break;
      default:
         break;
   }
   return true;
}

#ifdef HAVE_VIDEO_WINDOWS
/* @v of @size pixels as a screen place: pixel 0 at -0x7fff, the last
 * at 0x7fff, outside -0x8000, as video_driver_translate_coord_viewport()
 * scales over the screen. */
static int input_window_scale(int v, int size)
{
   if (v > 0 && v < size)
      return ((v * 0xffff) / (size - 1)) - 0x8000;
   if (v == 0)
      return -0x7fff;
   return -0x8000;
}

/* Touch @idx of those present in window @window, over that window's
 * client area as it last drew; false if there is none or the window
 * has not shown. */
static bool input_pointer_window_touch(unsigned window, unsigned idx,
      uint32_t *screen_pos, bool *down)
{
   unsigned t;
   unsigned dims = 0;
   int w, h;
   if (!window || !video_driver_window_shown(window, &dims))
      return false;
   w = (int)VIDEO_SCALE_W(dims);
   h = (int)VIDEO_SCALE_H(dims);
   if (w <= 0 || h <= 0)
      return false;
   for (t = 0; t < input_pointers.touch_count; t++)
   {
      if (     !(input_pointers.touch_present & ((uint32_t)1 << t))
            || !(input_pointers.touch_in_window & ((uint32_t)1 << t))
            || input_pointers.touch_window[t].window != window)
         continue;
      if (idx)
      {
         idx--;
         continue;
      }
      *screen_pos = VIDEO_POS_PACK(
            input_window_scale(VIDEO_POS_X(input_pointers.touch_pos[t]), w),
            input_window_scale(VIDEO_POS_Y(input_pointers.touch_pos[t]), h));
      *down       = (input_pointers.touch_down & ((uint32_t)1 << t)) != 0;
      return true;
   }
   return false;
}

/* The index of the first touch slot not in a screen's window, present
 * or not, for a reader of the main window alone: one in a screen's own
 * window has no place there, and with no screen windows it is slot 0.
 * 0 if every slot is in one, and with WINDOWS_SECOND, whose main list
 * is that window's already. */
static unsigned input_pointer_main_window_touch(void)
{
   unsigned t;
   if (input_pointers.flags & INPUT_POINTERS_WINDOWS_SECOND)
      return 0;
   for (t = 0; t < input_pointers.touch_count; t++)
      if (!(input_pointers.touch_in_window & ((uint32_t)1 << t)))
         return t;
   return 0;
}

/* Screen window @window gone: what its devices and touches hold down,
 * and their motion, let go */
static void input_pointer_frames_forget(unsigned window)
{
   unsigned i;
   for (i = 0; i < input_pointers.count; i++)
      if (     (input_pointers.in_window & (1 << i))
            && input_pointers.window[i].window == window)
      {
         input_pointers.frame[i].rel     = 0;
         input_pointers.frame[i].buttons = 0;
      }
   for (i = 0; i < input_pointers.touch_count; i++)
      if (     (input_pointers.touch_in_window & ((uint32_t)1 << i))
            && input_pointers.touch_window[i].window == window)
      {
         input_pointers.touch_present &= ~((uint32_t)1 << i);
         input_pointers.touch_down    &= ~((uint32_t)1 << i);
      }
}
#endif

/* Before a driver's poll: one that publishes nothing is asked itself. */
static void input_pointer_frames_clear(void)
{
   input_pointers.count       = 0;
   input_pointers.touch_count = 0;
   input_pointers.touch_down  = 0;
   /* and the viewport is asked for afresh, by whoever wants it first */
   input_pointers.vp_asked    = false;
}

#endif
