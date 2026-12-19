/*  RetroArch - A frontend for libretro.
 *  Copyright (C) 2011-2020 - Daniel De Matteis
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

/* Needed for memfd_create */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* See feature_test_macros(7) */
#endif

#include <stdint.h>
#include <string.h>

#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/mman.h>
#include <poll.h>
#include <unistd.h>

#include <string/stdstring.h>

#ifdef HAVE_LIBDECOR_H
#include <libdecor.h>
#endif

#include "wayland_common.h"

#if defined(HAVE_CLIPBOARD_PNG_WRITE) && defined(HAVE_THREADS)
#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <pthread.h>
#endif

#include "../input_keymaps.h"
#include "wayland_cursor.h"
#include "../../frontend/frontend_driver.h"
#include "../../verbosity.h"
#include "../../gfx/video_driver.h"

#ifdef HAVE_MENU
#include "../../menu/menu_driver.h"
#endif

#define DND_ACTION WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE
#define FILE_MIME "text/uri-list"
#define TEXT_MIME "text/plain;charset=utf-8"
#define PIPE_MS_TIMEOUT 10

#define IOR_READ     0x1
#define IOR_WRITE    0x2
#define IOR_NO_RETRY 0x4

#define SPLASH_SHM_NAME "retroarch-wayland-splash"

/* Counted for the log: an input event, and whether it reached its
 * handler on the frontend's thread. */
static void wl_input_event_seen(gfx_ctx_wayland_data_t *wl)
{
   wl->input.events++;
#ifdef HAVE_THREADS
   if (!task_is_on_main_thread())
      wl->input.events_elsewhere++;
#endif
}

static void wl_keyboard_handle_keymap(void* data,
      struct wl_keyboard* keyboard,
      uint32_t format,
      int fd,
      uint32_t size)
{
   if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1)
   {
      close(fd);
      return;
   }

#ifdef HAVE_XKBCOMMON
   init_xkb(fd, size);
#endif
   close(fd);
}

static void wl_keyboard_handle_enter(void* data,
      struct wl_keyboard* keyboard,
      uint32_t serial,
      struct wl_surface* surface,
      struct wl_array* keys)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   /* Any of RetroArch's surfaces: focus going from the main window to
    * a secondary screen's keeps RetroArch focused */
   wl->input.keyboard_focus   = true;
#ifdef HAVE_VIDEO_WINDOWS
   wl_video_window_keyboard(wl, surface, true);
#endif
}

static void wl_keyboard_handle_leave(void *data,
      struct wl_keyboard *keyboard,
      uint32_t serial,
      struct wl_surface *surface)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl->input.keyboard_focus   = false;

   /* Release all keys */
   memset(wl->input.key_state, 0, sizeof(wl->input.key_state));
#ifdef HAVE_VIDEO_WINDOWS
   wl_video_window_keyboard(wl, surface, false);
#endif
}

#ifndef WEBOS
static void wl_keyboard_handle_key(void *data,
      struct wl_keyboard *keyboard,
      uint32_t serial,
      uint32_t time,
      uint32_t key,
      uint32_t state)
{
   int value                  = 1;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   uint32_t keysym            = key;
   wl->clipboard_serial = serial;

   wl_input_event_seen(wl);

   /* Handle 'duplicate' inputs that correspond
    * to the same RETROK_* key */
   switch (key)
   {
      case KEY_OK:
      case KEY_SELECT:
         keysym = KEY_ENTER;
      case KEY_EXIT:
         keysym = KEY_CLEAR;
      default:
         break;
   }

   if (state == WL_KEYBOARD_KEY_STATE_PRESSED)
   {
      BIT_SET(wl->input.key_state, keysym);
      value = 1;
   }
   else if (state == WL_KEYBOARD_KEY_STATE_RELEASED)
   {
      BIT_CLEAR(wl->input.key_state, keysym);
      value = 0;
   }

#ifdef HAVE_XKBCOMMON
   if (handle_xkb(keysym, value) == 0)
      return;
#endif
   input_keyboard_event(value,
         input_keymaps_translate_keysym_to_rk(keysym),
         0, 0, RETRO_DEVICE_KEYBOARD);
}
#endif

static void wl_keyboard_handle_modifiers(void *data,
      struct wl_keyboard *keyboard,
      uint32_t serial,
      uint32_t modsDepressed,
      uint32_t modsLatched,
      uint32_t modsLocked,
      uint32_t group)
{
#ifdef HAVE_XKBCOMMON
   handle_xkb_state_mask(modsDepressed, modsLatched, modsLocked, group);
#endif
}

static void wl_keyboard_handle_repeat_info(void *data,
      struct wl_keyboard *wl_keyboard,
      int32_t rate,
      int32_t delay)
{
   /* TODO: Seems like we'll need this to get
    * repeat working. We'll have to do it on our own. */
}

void gfx_ctx_wl_cursor_load(gfx_ctx_wayland_data_t *wl)
{
   struct wl_cursor_theme *theme;
   unsigned scale = wl_cursor_scale(wl->fractional_scale != NULL,
         wl->buffer_scale, wl->fractional_scale_num,
            wl->cursor.surface
         && wl_surface_get_version(wl->cursor.surface)
            >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION);

   if ((wl->cursor.theme && wl->cursor.scale == scale) || !wl->shm)
      return;

   if (!(theme = wl_cursor_theme_load(getenv("XCURSOR_THEME"),
               wl_cursor_size(getenv("XCURSOR_SIZE")) * scale, wl->shm)))
      return;

   if (wl->cursor.theme)
      wl_cursor_theme_destroy(wl->cursor.theme);
   wl->cursor.theme          = theme;
   wl->cursor.default_cursor = wl_cursor_theme_get_cursor(theme, "left_ptr");
   wl->cursor.scale          = scale;
}

void gfx_ctx_wl_show_mouse(void *data, bool state)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (!wl->wl_pointer)
      return;

   if (!state)
      wl_pointer_set_cursor(wl->wl_pointer, wl->cursor.serial, NULL, 0, 0);
   else if (wl->cursor_shape_device)
      wp_cursor_shape_device_v1_set_shape(
         wl->cursor_shape_device, wl->cursor.serial, WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
   else
   {
      /* No cursor-shape-v1: the theme is ours to draw, at the scale the
       * surface is on now. */
      gfx_ctx_wl_cursor_load(wl);
      if (wl->cursor.default_cursor)
      {
         struct wl_cursor_image *image = wl->cursor.default_cursor->images[0];
         int scale                     = (int)wl->cursor.scale;
         wl_pointer_set_cursor(wl->wl_pointer,
               wl->cursor.serial, wl->cursor.surface,
               image->hotspot_x / scale, image->hotspot_y / scale);
         wl_surface_attach(wl->cursor.surface,
               wl_cursor_image_get_buffer(image), 0, 0);
         if (     wl_surface_get_version(wl->cursor.surface)
               >= WL_SURFACE_SET_BUFFER_SCALE_SINCE_VERSION)
            wl_surface_set_buffer_scale(wl->cursor.surface, scale);
         wl_surface_damage(wl->cursor.surface, 0, 0,
               image->width / scale, image->height / scale);
         wl_surface_commit(wl->cursor.surface);
      }
   }

   wl->cursor.visible = state;
}

/* With a screen's window open, a surface that is neither the main
 * window's nor a screen's (a libdecor title bar) would bring its place,
 * wheel and touches to the menu: only relative motion is taken there.
 * A NULL surface (one libwayland no longer knows) is neither. */
static bool wl_takes_pointer(gfx_ctx_wayland_data_t *wl,
      struct wl_surface *surface)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned generation;
   uint32_t pos;
   return surface && (!wl_video_windows_not_main(wl, surface)
         || wl_video_window_point(wl, surface, 0, 0, &generation, &pos));
#else
   return true;
#endif
}

/* The place @sx,@sy on @surface: in the main window, or in the screen's
 * own window the surface is, which @window and @generation then name */
static uint32_t wl_pointer_place(gfx_ctx_wayland_data_t *wl,
      struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy,
      unsigned *window, unsigned *generation)
{
#ifdef HAVE_VIDEO_WINDOWS
   uint32_t pos;
   if ((*window = wl_video_window_point(wl, surface, sx, sy, generation,
               &pos)))
      return pos;
#else
   *window     = 0;
   *generation = 0;
#endif
   return VIDEO_POS_PACK(
         wl->fractional_scale
         ? (int)FRACTIONAL_SCALE_MULT(wl_fixed_to_int(sx), wl->fractional_scale_num)
         : wl_fixed_to_int(sx * (wl_fixed_t)wl->buffer_scale),
         wl->fractional_scale
         ? (int)FRACTIONAL_SCALE_MULT(wl_fixed_to_int(sy), wl->fractional_scale_num)
         : wl_fixed_to_int(sy * (wl_fixed_t)wl->buffer_scale));
}

static void wl_pointer_handle_enter(void *data,
      struct wl_pointer *pointer,
      uint32_t serial,
      struct wl_surface *surface,
      wl_fixed_t sx,
      wl_fixed_t sy)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   wl->input.mouse.surface    = surface;
   wl->input.mouse.gated      = !wl_takes_pointer(wl, surface);
   if (!wl->input.mouse.gated)
   {
      wl->input.mouse.last_pos   = wl_pointer_place(wl, surface, sx, sy,
            &wl->input.mouse.window, &wl->input.mouse.generation);
      wl->input.mouse.pos        = wl->input.mouse.last_pos;
   }
   wl->input.mouse.focus      = true;
   wl->cursor.serial          = serial;

   gfx_ctx_wl_show_mouse(data, wl->cursor.visible);
}

static void wl_pointer_handle_leave(void *data,
      struct wl_pointer *pointer,
      uint32_t serial,
      struct wl_surface *surface)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl->input.mouse.focus      = false;
   wl->input.mouse.gated      = false;
   wl->input.mouse.left       = false;
   wl->input.mouse.right      = false;
   wl->input.mouse.middle     = false;
   wl->input.mouse.side       = false;
   wl->input.mouse.extra      = false;

   if (wl->input.mouse.surface == surface)
   {
      wl->input.mouse.surface    = NULL;
      wl->input.mouse.window     = 0;
      wl->input.mouse.generation = 0;
   }
}

static void wl_pointer_handle_motion(void *data,
      struct wl_pointer *pointer,
      uint32_t time,
      wl_fixed_t sx,
      wl_fixed_t sy)
{
   unsigned window, generation;
   uint32_t pos;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl_input_event_seen(wl);
   if (wl->input.mouse.gated)
      return;
   pos = wl_pointer_place(wl, wl->input.mouse.surface, sx, sy,
         &window, &generation);
   /* the screen's window it is over has gone: nothing more is its */
   if (wl->input.mouse.window && !window)
   {
      wl->input.mouse.gated = true;
      return;
   }
   wl->input.mouse.pos        = pos;
   wl->input.mouse.window     = window;
   wl->input.mouse.generation = generation;
}

static void wl_pointer_handle_button(void *data,
      struct wl_pointer *wl_pointer,
      uint32_t serial,
      uint32_t time,
      uint32_t button,
      uint32_t state)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl->clipboard_serial = serial;

   wl_input_event_seen(wl);

   if (     wl->input.mouse.gated
         || (     wl->input.mouse.surface != wl->surface
               && !wl->input.mouse.window))
      return;

   if (state == WL_POINTER_BUTTON_STATE_PRESSED)
   {
      switch (button)
      {
         case BTN_LEFT:
            wl->input.mouse.left = true;

            if (     BIT_GET(wl->input.key_state, KEY_LEFTALT)
                  && !wl->input.mouse.window)
            {
#ifdef HAVE_LIBDECOR_H
               if (wl->libdecor)
                   wl->libdecor_frame_move(wl->libdecor_frame, wl->seat, serial);
               else
#endif
               {
                  xdg_toplevel_move(wl->xdg_toplevel, wl->seat, serial);
               }
            }
            break;
         case BTN_RIGHT:
            wl->input.mouse.right = true;
            break;
         case BTN_MIDDLE:
            wl->input.mouse.middle = true;
            break;
         case BTN_SIDE:
            wl->input.mouse.side = true;
            break;
         case BTN_EXTRA:
            wl->input.mouse.extra = true;
            break;
      }
   }
   else
   {
      switch (button)
      {
         case BTN_LEFT:
            wl->input.mouse.left = false;
            break;
         case BTN_RIGHT:
            wl->input.mouse.right = false;
            break;
         case BTN_MIDDLE:
            wl->input.mouse.middle = false;
            break;
         case BTN_SIDE:
            wl->input.mouse.side = false;
            break;
         case BTN_EXTRA:
            wl->input.mouse.extra = false;
            break;
      }
   }
}

static void wl_pointer_scroll(gfx_ctx_wayland_data_t *wl,
      uint32_t axis, int direction)
{
#ifdef HAVE_VIDEO_WINDOWS
   unsigned generation;
   uint32_t pos;
   /* nor a gone window's */
   if (     wl->input.mouse.window
         && !wl_video_window_point(wl, wl->input.mouse.surface, 0, 0,
            &generation, &pos))
      wl->input.mouse.gated = true;
#endif
   if (wl->input.mouse.gated)
      return;
   switch (axis)
   {
      case WL_POINTER_AXIS_VERTICAL_SCROLL:
         if (direction < 0)
            wl->input.mouse.wu = true;
         else if (direction > 0)
            wl->input.mouse.wd = true;
         break;
      case WL_POINTER_AXIS_HORIZONTAL_SCROLL:
         if (direction < 0)
            wl->input.mouse.wl = true;
         else if (direction > 0)
            wl->input.mouse.wr = true;
         break;
   }
}

static void wl_pointer_handle_axis(void *data,
      struct wl_pointer *wl_pointer,
      uint32_t time,
      uint32_t axis,
      wl_fixed_t value)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   if (axis > WL_POINTER_AXIS_HORIZONTAL_SCROLL)
      return;
#ifdef WL_POINTER_FRAME_SINCE_VERSION
   /* From v5 the axis events of one frame land together in frame. */
   if (wl_pointer_get_version(wl_pointer) >= WL_POINTER_FRAME_SINCE_VERSION)
   {
      wl->input.mouse.axis_value[axis] += value;
      return;
   }
#endif
   wl_pointer_scroll(wl, axis, (value > 0) - (value < 0));
}

#ifdef WL_POINTER_FRAME_SINCE_VERSION
static void wl_pointer_handle_frame(void *data,
      struct wl_pointer *wl_pointer)
{
   uint32_t axis;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   /* A wheel scrolls by its notches; touchpads and the like by the
    * sign of the motion, as before frames existed. */
   bool by_notch              =
            wl->input.mouse.axis_discrete
         && wl->input.mouse.axis_source != WL_POINTER_AXIS_SOURCE_FINGER
         && wl->input.mouse.axis_source != WL_POINTER_AXIS_SOURCE_CONTINUOUS;

   for (axis = 0; axis < 2; axis++)
   {
      int ticks       = wl->input.mouse.axis_ticks[axis];
      wl_fixed_t v    = wl->input.mouse.axis_value[axis];
      wl_pointer_scroll(wl, axis, by_notch
            ? (ticks > 0) - (ticks < 0)
            : (v > 0) - (v < 0));
      wl->input.mouse.axis_ticks[axis] = 0;
      wl->input.mouse.axis_value[axis] = 0;
   }
   wl->input.mouse.axis_source   = WL_POINTER_AXIS_SOURCE_WHEEL;
   wl->input.mouse.axis_discrete = false;
}

static void wl_pointer_handle_axis_source(void *data,
      struct wl_pointer *wl_pointer, uint32_t axis_source)
{
   gfx_ctx_wayland_data_t *wl  = (gfx_ctx_wayland_data_t*)data;
   wl->input.mouse.axis_source = axis_source;
}

static void wl_pointer_handle_axis_stop(void *data,
      struct wl_pointer *wl_pointer, uint32_t time, uint32_t axis)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (axis <= WL_POINTER_AXIS_HORIZONTAL_SCROLL)
      wl->input.mouse.axis_120[axis] = 0;
}

static void wl_pointer_handle_axis_discrete(void *data,
      struct wl_pointer *wl_pointer, uint32_t axis, int32_t discrete)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (axis > WL_POINTER_AXIS_HORIZONTAL_SCROLL)
      return;
   wl->input.mouse.axis_ticks[axis] += discrete;
   wl->input.mouse.axis_discrete     = true;
}
#endif

#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
/* v8 replaces axis_discrete; high-resolution wheels send fractions of
 * a notch (120), which add up to one. */
static void wl_pointer_handle_axis_value120(void *data,
      struct wl_pointer *wl_pointer, uint32_t axis, int32_t value120)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   int *acc;
   if (axis > WL_POINTER_AXIS_HORIZONTAL_SCROLL)
      return;
   acc   = &wl->input.mouse.axis_120[axis];
   /* A reversal starts a new notch. */
   if ((*acc > 0 && value120 < 0) || (*acc < 0 && value120 > 0))
      *acc = 0;
   *acc += value120;
   for (; *acc >= 120;  *acc -= 120)
      wl->input.mouse.axis_ticks[axis]++;
   for (; *acc <= -120; *acc += 120)
      wl->input.mouse.axis_ticks[axis]--;
   wl->input.mouse.axis_discrete     = true;
}
#endif

#ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
static void wl_pointer_handle_axis_relative_direction(void *data,
      struct wl_pointer *wl_pointer, uint32_t axis, uint32_t direction) { }
#endif

#ifdef WL_TOUCH_SHAPE_SINCE_VERSION
static void wl_touch_handle_shape(void *data, struct wl_touch *wl_touch,
      int32_t id, wl_fixed_t major, wl_fixed_t minor) { }

static void wl_touch_handle_orientation(void *data,
      struct wl_touch *wl_touch, int32_t id, wl_fixed_t orientation) { }
#endif

static void wl_touch_handle_down(void *data,
      struct wl_touch *wl_touch,
      uint32_t serial,
      uint32_t time,
      struct wl_surface *surface,
      int32_t id,
      wl_fixed_t x,
      wl_fixed_t y)
{
   touch_pos_t *t;
   uint32_t pos;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl->clipboard_serial = serial;

   /* Active contacts occupy the first num_active_touches slots in
    * press order. A release closes its gap before the next event. */
   if (wl->num_active_touches >= MAX_TOUCHES || !wl_takes_pointer(wl, surface))
      return;

   t          = &wl->active_touch_positions[wl->num_active_touches];
   pos        = wl_pointer_place(wl, surface, x, y, &t->window, &t->generation);
   t->active  = true;
   t->id      = id;
   t->surface = t->window ? surface : NULL;
   t->x       = (unsigned)VIDEO_POS_X(pos);
   t->y       = (unsigned)VIDEO_POS_Y(pos);
   wl->num_active_touches++;
}

static void wl_touch_handle_up(void *data,
      struct wl_touch *wl_touch,
      uint32_t serial,
      uint32_t time,
      int32_t id)
{
   int i;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   for (i = 0; i < wl->num_active_touches; i++)
   {
      touch_pos_t *t = &wl->active_touch_positions[i];
      if (t->id != id)
         continue;

      wl->num_active_touches--;
      if (i < wl->num_active_touches)
         memmove(t, t + 1, (wl->num_active_touches - i) * sizeof(*t));
      t     = &wl->active_touch_positions[wl->num_active_touches];
      memset(t, 0, sizeof(*t));
      t->id = -1;
      break;
   }
}

static void wl_touch_handle_motion(void *data,
      struct wl_touch *wl_touch,
      uint32_t time,
      int32_t id,
      wl_fixed_t x,
      wl_fixed_t y)
{
   int i;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   for (i = 0; i < wl->num_active_touches; i++)
   {
      if (wl->active_touch_positions[i].id == id)
      {
         unsigned window, generation;
         touch_pos_t *t = &wl->active_touch_positions[i];
         uint32_t pos   = wl_pointer_place(wl, t->surface, x, y,
               &window, &generation);
         /* its window gone: it stays out of the main window */
         if (t->surface && !window)
            return;
         t->window     = window;
         t->generation = generation;
         t->x          = (unsigned)VIDEO_POS_X(pos);
         t->y          = (unsigned)VIDEO_POS_Y(pos);
         break;
      }
   }
}

/* A locked motion in surface units (24.8 fixed point) as whole buffer
 * pixels at a scale of num/FRACTIONAL_SCALE_V1_DEN, worked in integers
 * so the scale is exact; what is left over stays in *rem, in
 * 1/(256 * FRACTIONAL_SCALE_V1_DEN) of a pixel, so slow movement adds
 * up. Both truncate toward zero, so the remainder keeps the motion's
 * sign and stays smaller than a pixel. */
static int wl_locked_motion_step(int *rem, wl_fixed_t delta, int num)
{
   int v = (int)delta * num + *rem;
   *rem  = v % (256 * FRACTIONAL_SCALE_V1_DEN);
   return  v / (256 * FRACTIONAL_SCALE_V1_DEN);
}

static void handle_relative_motion(void *data,
   struct zwp_relative_pointer_v1 *zwp_relative_pointer_v1,
   uint32_t utime_hi, uint32_t utime_lo,
   wl_fixed_t dx, wl_fixed_t dy,
   wl_fixed_t dx_unaccel, wl_fixed_t dy_unaccel)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   wl_input_event_seen(wl);
   /* added up: several of these come between two polls, and the poll
    * takes the total. Whole pixels only, as wl_fixed_to_int() gives
    * them; the fraction stays in delta_rem for the next event, so slow
    * movement still reaches the core instead of truncating to 0 */
   {
      int rx = (int)dx_unaccel + VIDEO_POS_X(wl->input.mouse.delta_rem);
      int ry = (int)dy_unaccel + VIDEO_POS_Y(wl->input.mouse.delta_rem);
      wl->input.mouse.delta_rem = VIDEO_POS_PACK(rx % 256, ry % 256);
      VIDEO_POS_ADD(wl->input.mouse.delta, rx / 256, ry / 256);
   }

   if (wl->locked_pointer)
   {
      /* Deltas are in surface units, the position in buffer pixels */
      int num = wl->fractional_scale
         ? (int)wl->fractional_scale_num
         : (int)wl->buffer_scale * FRACTIONAL_SCALE_V1_DEN;
      int rx  = VIDEO_POS_X(wl->input.mouse.locked_rem);
      int ry  = VIDEO_POS_Y(wl->input.mouse.locked_rem);
      int ix  = wl_locked_motion_step(&rx, dx_unaccel, num);
      int iy  = wl_locked_motion_step(&ry, dy_unaccel, num);
      wl->input.mouse.locked_rem = VIDEO_POS_PACK(rx, ry);
      VIDEO_POS_ADD(wl->input.mouse.pos, ix, iy);
   }
}

static void
locked_pointer_locked(void *data, struct zwp_locked_pointer_v1 *lockptr) { }

static void
locked_pointer_unlocked(void *data, struct zwp_locked_pointer_v1 *lockptr) { }

static void wl_touch_handle_frame(void *data, struct wl_touch *wl_touch) { }

static void wl_touch_handle_cancel(void *data, struct wl_touch *wl_touch)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   while (wl->num_active_touches > 0)
   {
      touch_pos_t *t = &wl->active_touch_positions[--wl->num_active_touches];
      memset(t, 0, sizeof(*t));
      t->id = -1;
   }
}

static void wl_seat_handle_capabilities(void *data,
      struct wl_seat *seat, unsigned caps)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !wl->wl_keyboard)
   {
      wl->wl_keyboard = wl_seat_get_keyboard(seat);
      wl_keyboard_add_listener(wl->wl_keyboard, &keyboard_listener, wl);
   }
   else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && wl->wl_keyboard)
   {
      wayland_keyboard_release(wl->wl_keyboard);
      wl->wl_keyboard = NULL;
   }
   if ((caps & WL_SEAT_CAPABILITY_POINTER) && !wl->wl_pointer)
   {
      wl->wl_pointer = wl_seat_get_pointer(seat);
      wl_pointer_add_listener(wl->wl_pointer, &pointer_listener, wl);
      if (wl->relative_pointer_manager)
      {
         /* A new object takes the queue of the one that makes it, and
          * the manager is on the default queue. So it is made through
          * a wrapper of the manager that is on the input queue: the
          * relative pointer is then on it from its first event. */
         struct zwp_relative_pointer_manager_v1 *manager =
            wl->relative_pointer_manager;
         void *wrapper = NULL;
#ifdef WAYLAND_HAVE_INPUT_QUEUE
         if (wl->input.queue)
            wrapper    = wl_proxy_create_wrapper(manager);
         if (wrapper)
         {
            wl_proxy_set_queue((struct wl_proxy*)wrapper, wl->input.queue);
            manager = (struct zwp_relative_pointer_manager_v1*)wrapper;
         }
#endif
         wl->wl_relative_pointer =
            zwp_relative_pointer_manager_v1_get_relative_pointer(
               manager, wl->wl_pointer);
#ifdef WAYLAND_HAVE_INPUT_QUEUE
         if (wrapper)
            wl_proxy_wrapper_destroy(wrapper);
#endif
         zwp_relative_pointer_v1_add_listener(wl->wl_relative_pointer,
            &relative_pointer_listener, wl);
      }
      if (!wl->cursor_shape_device && wl->cursor_shape_manager)
      {
         wl->cursor_shape_device =
            wp_cursor_shape_manager_v1_get_pointer(
               wl->cursor_shape_manager, wl->wl_pointer);
      }
   }
   else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && wl->wl_pointer)
   {
      /* with its pointer: a pointer that comes back gets a new one */
      if (wl->wl_relative_pointer)
         zwp_relative_pointer_v1_destroy(wl->wl_relative_pointer);
      wl->wl_relative_pointer = NULL;
      wayland_pointer_release(wl->wl_pointer);
      wl->wl_pointer = NULL;
   }
   if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !wl->wl_touch)
   {
      wl->wl_touch = wl_seat_get_touch(seat);
      wl_touch_add_listener(wl->wl_touch, &touch_listener, wl);
   }
   else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && wl->wl_touch)
   {
      wayland_touch_release(wl->wl_touch);
      wl->wl_touch = NULL;
   }
}

static void wl_seat_handle_name(void *data,
      struct wl_seat *seat, const char *name) { }

/* Surface callbacks. */

/* The output the window counts as being on (the one whose scale it
 * takes), compared by identity only, for the mode handler below */
static output_info_t *wl_window_output;

/* Tell the frontend the refresh rate of the output the window is on,
 * which it paces the menu by on a desktop of several monitors */
static void wl_report_window_output(gfx_ctx_wayland_data_t *wl)
{
   wl_window_output = wl->current_output;
   gfx_ctx_wl_window_connector_set(
         wl->current_output ? wl->current_output->connector : 0);
   video_driver_set_window_refresh_rate(
         (wl->current_output && wl->current_output->refresh_rate > 0)
         ? (float)wl->current_output->refresh_rate / 1000.0f
         : 0.0f);
}

static bool wl_update_scale(gfx_ctx_wayland_data_t *wl)
{
   surface_output_t *os;
   output_info_t *new_output = NULL;
   unsigned largest_scale = 0;

   wl_list_for_each(os, &wl->current_outputs, link)
   {
      if (os->output->scale > largest_scale)
      {
         largest_scale = os->output->scale;
         new_output    = os->output;
      }
   };

   if (new_output && wl->current_output != new_output)
   {
      wl->current_output       = new_output;
#ifdef HAVE_VIDEO_WINDOWS
      wl->video_monitors_own_dirty = true;
#endif
      /* The compositor's own choice wins once it has made one. */
      wl->pending_buffer_scale = wl->preferred_buffer_scale
            ? wl->preferred_buffer_scale : new_output->scale;
      return true;
   }

   return false;
}

static bool wl_current_outputs_add(gfx_ctx_wayland_data_t *wl,
      struct wl_output *output)
{
   display_output_t *od;
   surface_output_t *os;
   output_info_t *oi_found = NULL;

   wl_list_for_each(od, &wl->all_outputs, link)
   {
      if (od->output->output == output)
      {
         oi_found = od->output;
         break;
      }
   };

   if (oi_found)
   {
      surface_output_t *os = (surface_output_t*)
         calloc(1, sizeof(surface_output_t));
      /* NULL-check: the field writes below NULL-deref on OOM.
       * Skip this output from the current_outputs list; the
       * subsequent wl_list_for_each traversal in
       * wl_current_outputs_remove handles a missing entry
       * gracefully (the loop simply doesn't find a match and
       * returns false). */
      if (!os)
         return false;
      os->output = oi_found;
      wl_list_insert(&wl->current_outputs, &os->link);
      return true;
   }
   return false;
}

static bool wl_current_outputs_remove(gfx_ctx_wayland_data_t *wl,
      struct wl_output *output)
{
   surface_output_t *os;
   surface_output_t *os_found = NULL;

   wl_list_for_each(os, &wl->current_outputs, link)
   {
      if (os->output->output == output)
      {
         os_found = os;
         break;
      }
   };

   if (os_found)
   {
      wl_list_remove(&os_found->link);
      free(os_found);
      return true;
   }
   return false;
}

static void wp_fractional_scale_v1_preferred_scale(void *data, struct wp_fractional_scale_v1 *fractional_scale,
      uint32_t scale)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl->pending_fractional_scale_num = scale;
}

static void wl_surface_enter(void *data, struct wl_surface *wl_surface,
      struct wl_output *output)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   wl->input.mouse.surface = wl_surface;

   if (wl_current_outputs_add(wl, output))
      wl_update_scale(wl);
   wl_report_window_output(wl);
}

static void wl_surface_leave(void *data, struct wl_surface *wl_surface, struct wl_output *output)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   if (wl_current_outputs_remove(wl, output))
      wl_update_scale(wl);
   wl_report_window_output(wl);
}

#ifdef WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION
static void wl_surface_preferred_buffer_scale(void *data,
      struct wl_surface *wl_surface, int32_t factor)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (factor < 1)
      return;
   wl->preferred_buffer_scale = (unsigned)factor;
   wl->pending_buffer_scale   = (unsigned)factor;
}

static void wl_surface_preferred_buffer_transform(void *data,
      struct wl_surface *wl_surface, uint32_t transform) { }
#endif

/* Shell surface callbacks. */
static void xdg_shell_ping(
      void *data, struct xdg_wm_base *shell, uint32_t serial)
{
    xdg_wm_base_pong(shell, serial);
}

static void wl_output_handle_geometry(void *data,
      struct wl_output *output,
      int x, int y,
      int physical_width, int physical_height,
      int subpixel,
      const char *make,
      const char *model,
      int transform)
{
   output_info_t *oi   = (output_info_t*)data;
   /* 90 and 270, flipped or not, are the odd transforms */
   oi->rotated         = (transform & 1) != 0;
   /* Sent again whenever the output changes */
   free(oi->make);
   free(oi->model);
   oi->make            = strdup(make);
   oi->model           = strdup(model);
}

static void wl_output_handle_mode(void *data,
      struct wl_output *output,
      uint32_t flags,
      int width,
      int height,
      int refresh)
{
   output_info_t *oi = (output_info_t*)data;
   oi->dims          = VIDEO_SCALE_PACK(width, height);
   oi->refresh_rate  = refresh;
   /* The window's output changed mode under it */
   if (oi == wl_window_output && refresh > 0)
      video_driver_set_window_refresh_rate((float)refresh / 1000.0f);
}

static void wl_output_handle_done(void *data, struct wl_output *output)
{
#ifdef HAVE_VIDEO_WINDOWS
   output_info_t *oi = (output_info_t*)data;
   if (oi->wl)
      oi->wl->video_monitors_dirty = true;
   wl_video_windows_unsettled();
   /* Its scale may have changed under a secondary screen's window */
   wl_video_windows_rescale();
#endif
}

#ifdef WL_OUTPUT_NAME_SINCE_VERSION
static void wl_output_handle_name(void *data,
      struct wl_output *output, const char *name)
{
   output_info_t *oi = (output_info_t*)data;
   oi->connector     = gfx_ctx_wl_connector_code(name);
   if (oi == wl_window_output)
      gfx_ctx_wl_window_connector_set(oi->connector);
#ifdef HAVE_VIDEO_WINDOWS
   free(oi->name);
   oi->name          = strdup(name);
#endif
}

static void wl_output_handle_description(void *data,
      struct wl_output *output, const char *description) { }
#endif

static void wl_output_handle_scale(void *data,
      struct wl_output *output,
      int32_t factor)
{
   output_info_t *oi = (output_info_t*)data;
   oi->scale         = factor;
}

static gfx_ctx_wayland_data_t *clipboard_wl;

bool wayland_clipboard_active(void)
{
   return clipboard_wl != NULL;
}

static void wayland_clipboard_clear_offer(gfx_ctx_wayland_data_t *wl)
{
   if (wl->clipboard_offer)
   {
      wl_data_offer_destroy(wl->clipboard_offer->offer);
      free(wl->clipboard_offer);
      wl->clipboard_offer = NULL;
   }
}

static void clipboard_cancel(void *data, struct wl_data_source *source)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wl_data_source_destroy(source);
   wl->clipboard_source = NULL;
   wl->clipboard_release(wl->clipboard_owner);
   wl->clipboard_release = NULL;
   wl->clipboard_owner = NULL;
   wl->clipboard_text = NULL;
}

void wayland_clipboard_destroy(gfx_ctx_wayland_data_t *wl)
{
   if (clipboard_wl == wl)
      clipboard_wl = NULL;
   wayland_clipboard_clear_offer(wl);
   if (wl->clipboard_source)
      clipboard_cancel(wl, wl->clipboard_source);
}

static void clipboard_target(void *data, struct wl_data_source *source,
      const char *mime) { }

#if defined(HAVE_CLIPBOARD_PNG_WRITE) && defined(HAVE_THREADS)
struct clipboard_png
{
   retro_atomic_int_t refs;
   uint8_t *data;
   size_t size;
};

struct clipboard_png_send
{
   struct clipboard_png *png;
   int fd;
};

static void clipboard_png_release(void *owner)
{
   struct clipboard_png *png = (struct clipboard_png*)owner;
   if (retro_atomic_fetch_sub_int(&png->refs, 1) == 1)
   {
      free(png->data);
      free(png);
   }
}

/* A recipient may read slowly or disappear. Keep the selection alive
 * for this send and leave the display thread free to dispatch events. */
static void clipboard_png_write(void *userdata)
{
   struct clipboard_png_send *send = (struct clipboard_png_send*)userdata;
   struct pollfd out = {send->fd, POLLOUT, 0};
   size_t pos = 0;
   sigset_t mask;
   sigemptyset(&mask);
   sigaddset(&mask, SIGPIPE);
   if (pthread_sigmask(SIG_BLOCK, &mask, NULL) == 0)
      while (pos < send->png->size)
      {
         ssize_t n = write(out.fd, send->png->data + pos, send->png->size - pos);
         if (n > 0)
            pos += n;
         else if (n < 0 && errno == EINTR)
            continue;
         else if (!(n < 0 && errno == EAGAIN && poll(&out, 1, 5000) > 0))
            break;
      }
   close(out.fd);
   clipboard_png_release(send->png);
   free(send);
}
#endif

static void clipboard_send(void *data, struct wl_data_source *source,
      const char *mime, int32_t fd)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   sigset_t mask, oldmask, pending;
   struct timespec zero = {0, 0};
   int flags = fcntl(fd, F_GETFL);
#if defined(HAVE_CLIPBOARD_PNG_WRITE) && defined(HAVE_THREADS)
   if (!wl->clipboard_text)
   {
      struct clipboard_png *png = (struct clipboard_png*)wl->clipboard_owner;
      if (png && retro_atomic_load_relaxed_int(&png->refs) <= 8
            && !strcmp(mime, "image/png") && flags >= 0
            && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0)
      {
         struct clipboard_png_send *send = (struct clipboard_png_send*)malloc(sizeof(*send));
         if (send)
         {
            sthread_t *thread;
            send->fd = fd;
            send->png = png;
            retro_atomic_inc_int(&png->refs);
            thread = sthread_create(clipboard_png_write, send);
            if (thread)
            {
               sthread_detach(thread);
               return;
            }
            clipboard_png_release(png);
            free(send);
         }
      }
      close(fd);
      return;
   }
#endif
   /* Menu text fits in a single atomic pipe write. Never stall the display
    * thread or terminate the process if the receiver closes early. */
   sigemptyset(&mask);
   sigaddset(&mask, SIGPIPE);
   if (flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0 &&
         sigprocmask(SIG_BLOCK, &mask, &oldmask) == 0)
   {
      ssize_t n;
      sigpending(&pending);
      do
         n = write(fd, wl->clipboard_text, strlen(wl->clipboard_text));
      while (n < 0 && errno == EINTR);
      if (n < 0 && errno == EPIPE && !sigismember(&pending, SIGPIPE))
         sigtimedwait(&mask, NULL, &zero);
      sigprocmask(SIG_SETMASK, &oldmask, NULL);
   }
   close(fd);
}

static const struct wl_data_source_listener clipboard_listener = {
   clipboard_target, clipboard_send, clipboard_cancel
};

static bool wayland_clipboard_offer_data(const char *text, void *owner, frontend_clipboard_release_t release)
{
   gfx_ctx_wayland_data_t *wl = clipboard_wl;
   struct wl_data_source *source;
   if (!wl || !wl->clipboard_serial)
      return false;
   source = wl_data_device_manager_create_data_source(wl->data_device_manager);
   if (!source)
      return false;
   wl_data_source_add_listener(source, &clipboard_listener, wl);
   if (text)
   {
      wl_data_source_offer(source, TEXT_MIME);
      wl_data_source_offer(source, "text/plain");
   }
   else
      wl_data_source_offer(source, "image/png");
   wl_data_device_set_selection(wl->data_device, source, wl->clipboard_serial);
   if (wl->clipboard_source)
      clipboard_cancel(wl, wl->clipboard_source);
   wl->clipboard_source = source;
   wl->clipboard_owner = owner;
   wl->clipboard_release = release;
   wl->clipboard_text = text;
   return true;
}

bool wayland_clipboard_offer(const char *text, void *owner, frontend_clipboard_release_t release)
{
   return text && strlen(text) <= PIPE_BUF && wayland_clipboard_offer_data(text, owner, release);
}

#if defined(HAVE_CLIPBOARD_PNG_WRITE) && defined(HAVE_THREADS)
bool wayland_clipboard_offer_png(uint8_t *data, size_t size)
{
   struct clipboard_png *png = (struct clipboard_png*)malloc(sizeof(*png));
   if (!png)
      return false;
   png->data = data;
   png->size = size;
   retro_atomic_int_init(&png->refs, 1);
   if (wayland_clipboard_offer_data(NULL, png, clipboard_png_release))
      return true;
   free(png);
   return false;
}
#endif

static bool wl_setup_data_device(gfx_ctx_wayland_data_t *wl)
{
   if (!wl->data_device && wl->data_device_manager && wl->seat)
   {
      wl->data_device = wl_data_device_manager_get_data_device(
            wl->data_device_manager, wl->seat);
      if (wl->data_device)
      {
         clipboard_wl = wl;
         wl_data_device_add_listener(wl->data_device,
               &data_device_listener, wl);
         return true;
      }
   }
   return false;
}

/* xdg_output: logical size in surface-local coordinates (optional protocol). */
static void xdg_output_handle_logical_position(void *data,
      struct zxdg_output_v1 *xdg_output, int32_t x, int32_t y)
{
   (void)data; (void)xdg_output; (void)x; (void)y;
}

static void xdg_output_handle_logical_size(void *data,
      struct zxdg_output_v1 *xdg_output, int32_t width, int32_t height)
{
   output_info_t *oi = (output_info_t*)data;
   (void)xdg_output;
   if (width > 0 && height > 0)
      oi->logical_dims = VIDEO_SCALE_PACK((unsigned)width, (unsigned)height);
}

static void xdg_output_handle_done(void *data, struct zxdg_output_v1 *xdg_output)
{
   (void)data; (void)xdg_output;
}

static void xdg_output_handle_name(void *data,
      struct zxdg_output_v1 *xdg_output, const char *name)
{
   (void)data; (void)xdg_output; (void)name;
}

static void xdg_output_handle_description(void *data,
      struct zxdg_output_v1 *xdg_output, const char *description)
{
   (void)data; (void)xdg_output; (void)description;
}

static const struct zxdg_output_v1_listener xdg_output_listener = {
   xdg_output_handle_logical_position,
   xdg_output_handle_logical_size,
   xdg_output_handle_done,
   xdg_output_handle_name,
   xdg_output_handle_description,
};

static void wl_setup_xdg_output(gfx_ctx_wayland_data_t *wl, output_info_t *oi)
{
   if (!wl->xdg_output_manager || oi->xdg_output)
      return;
   oi->xdg_output = zxdg_output_manager_v1_get_xdg_output(
         wl->xdg_output_manager, oi->output);
   if (oi->xdg_output)
      zxdg_output_v1_add_listener(oi->xdg_output, &xdg_output_listener, oi);
}

static void wl_setup_xdg_outputs(gfx_ctx_wayland_data_t *wl)
{
   display_output_t *od;
   wl_list_for_each(od, &wl->all_outputs, link)
      wl_setup_xdg_output(wl, od->output);
}

/* Registry callbacks. */
static void wl_registry_handle_global(void *data, struct wl_registry *reg,
      uint32_t id, const char *interface, uint32_t version)
{
   int found = 1;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   RARCH_DBG("[Wayland] Add global %u, interface %s, version %u.\n",
         id, interface, version);

   if (string_is_equal(interface, wl_compositor_interface.name) && found++)
      wl->compositor = (struct wl_compositor*)wl_registry_bind(reg,
            id, &wl_compositor_interface, MIN(version, MIN(
               WL_COMPOSITOR_VERSION_MAX,
               (uint32_t)wl_compositor_interface.version)));
   else if (string_is_equal(interface, wp_viewporter_interface.name) && found++)
      wl->viewporter = (struct wp_viewporter*)wl_registry_bind(reg,
            id, &wp_viewporter_interface, MIN(version, 1));
   else if (string_is_equal(interface, wp_presentation_interface.name) && found++)
      wl_present_bind(&wl->present, wl->input.dpy, reg, id, version);
   else if (string_is_equal(interface, wp_fractional_scale_manager_v1_interface.name) && found++)
      wl->fractional_scale_manager = (struct wp_fractional_scale_manager_v1*)
         wl_registry_bind(reg, id, &wp_fractional_scale_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, wl_output_interface.name) && found++)
   {
      display_output_t *od = (display_output_t*)
         calloc(1, sizeof(display_output_t));
      output_info_t *oi = (output_info_t*)
         calloc(1, sizeof(output_info_t));

      /* NULL-check both callocs: od->output = oi and
       * oi->global_id = id NULL-deref on OOM.  Free whichever
       * succeeded (free(NULL) is a no-op) and skip adding this
       * output to wl->all_outputs - the compositor will re-emit
       * wl_registry.global if it needs us to retry, and missing
       * outputs fall back to sensible defaults downstream. */
      if (!od || !oi)
      {
         free(od);
         free(oi);
      }
      else
      {
         od->output    = oi;
         oi->global_id = id;
#ifdef HAVE_VIDEO_WINDOWS
         oi->wl        = wl;
#endif
         oi->output    = (struct wl_output*)wl_registry_bind(reg,
               id, &wl_output_interface, MIN(version, MIN(
                  WL_OUTPUT_VERSION_MAX,
                  (uint32_t)wl_output_interface.version)));
         wl_output_add_listener(oi->output, &output_listener, oi);
         wl_list_insert(&wl->all_outputs, &od->link);
         wl_setup_xdg_output(wl, oi);
      }
   }
   else if (string_is_equal(interface, zxdg_output_manager_v1_interface.name) && found++)
   {
      wl->xdg_output_manager = (struct zxdg_output_manager_v1*)
         wl_registry_bind(reg, id, &zxdg_output_manager_v1_interface, MIN(version, 1));
      wl->xdg_output_manager_id = id;
      wl_setup_xdg_outputs(wl);
   }
   else if (string_is_equal(interface, xdg_wm_base_interface.name) && found++)
      wl->xdg_shell = (struct xdg_wm_base*)
         wl_registry_bind(reg, id, &xdg_wm_base_interface, MIN(version, 6));
   else if (string_is_equal(interface, wl_shm_interface.name) && found++)
      wl->shm = (struct wl_shm*)wl_registry_bind(reg, id, &wl_shm_interface, MIN(version, 1));
   else if (string_is_equal(interface, wl_seat_interface.name) && found++)
   {
      wl->seat = (struct wl_seat*)wl_registry_bind(reg, id,
            &wl_seat_interface, MIN(version, MIN(WL_SEAT_VERSION_MAX,
               (uint32_t)wl_seat_interface.version)));
      /* The seat goes on the input queue, and the keyboard, pointer
       * and touch objects made from it follow it there. Nothing has
       * been read off the connection since the bind above - this is
       * the registry's handler - so no event of the seat's is on the
       * default queue. */
      if (wl->input.queue)
         wl_proxy_set_queue((struct wl_proxy*)wl->seat, wl->input.queue);
      wl_seat_add_listener(wl->seat, &seat_listener, wl);
      wl_setup_data_device(wl);
   }
   else if (string_is_equal(interface, wl_data_device_manager_interface.name) && found++)
   {
      wl->data_device_manager = (struct wl_data_device_manager*)
         wl_registry_bind(
               reg, id, &wl_data_device_manager_interface, MIN(version, 3));
      wl_setup_data_device(wl);
   }
   else if (string_is_equal(interface, zwp_idle_inhibit_manager_v1_interface.name) && found++)
      wl->idle_inhibit_manager = (struct zwp_idle_inhibit_manager_v1*)
         wl_registry_bind(
            reg, id, &zwp_idle_inhibit_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, zxdg_decoration_manager_v1_interface.name) && found++)
      wl->deco_manager = (struct zxdg_decoration_manager_v1*)
         wl_registry_bind(
            reg, id, &zxdg_decoration_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, zwp_pointer_constraints_v1_interface.name) && found++)
   {
      wl->pointer_constraints = (struct zwp_pointer_constraints_v1*)
         wl_registry_bind(
            reg, id, &zwp_pointer_constraints_v1_interface, MIN(version, 1));
      wl->locked_pointer = NULL;
   }
   else if (string_is_equal(interface, zwp_relative_pointer_manager_v1_interface.name) && found++)
      wl->relative_pointer_manager = (struct zwp_relative_pointer_manager_v1*)
         wl_registry_bind(
            reg, id, &zwp_relative_pointer_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, wp_cursor_shape_manager_v1_interface.name) && found++)
      wl->cursor_shape_manager = (struct wp_cursor_shape_manager_v1*)
         wl_registry_bind(
            reg, id, &wp_cursor_shape_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, wp_content_type_manager_v1_interface.name) && found++)
      wl->content_type_manager = (struct wp_content_type_manager_v1*)
         wl_registry_bind(
            reg, id, &wp_content_type_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, wp_single_pixel_buffer_manager_v1_interface.name) && found++)
      wl->single_pixel_manager = (struct wp_single_pixel_buffer_manager_v1*)
         wl_registry_bind(
            reg, id, &wp_single_pixel_buffer_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, xdg_toplevel_icon_manager_v1_interface.name) && found++)
      wl->xdg_toplevel_icon_manager = (struct xdg_toplevel_icon_manager_v1*)
         wl_registry_bind(
            reg, id, &xdg_toplevel_icon_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, xdg_toplevel_tag_manager_v1_interface.name) && found++)
      wl->xdg_toplevel_tag_manager = (struct xdg_toplevel_tag_manager_v1*)
         wl_registry_bind(
            reg, id, &xdg_toplevel_tag_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, wp_tearing_control_manager_v1_interface.name) && found++)
      wl->tearing_control_manager = (struct wp_tearing_control_manager_v1*)
         wl_registry_bind(
            reg, id, &wp_tearing_control_manager_v1_interface, MIN(version, 1));
   else if (string_is_equal(interface, wl_color_interface_name()) && found++)
      wl_color_bind(&wl->color, reg, id, version);

   if (found > 1)
   RARCH_LOG("[Wayland] Registered interface %s at version %u.\n",
         interface, version);
}

static void wl_registry_handle_global_remove(void *data,
      struct wl_registry *registry, uint32_t id)
{
   display_output_t *od, *tmp;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   bool surface_output_removed = false;

   if (id == wl->xdg_output_manager_id && wl->xdg_output_manager)
   {
      wl_list_for_each(od, &wl->all_outputs, link)
      {
         if (od->output->xdg_output)
         {
            zxdg_output_v1_destroy(od->output->xdg_output);
            od->output->xdg_output = NULL;
         }
         /* Nothing updates it any more */
         od->output->logical_dims = 0;
      }
      zxdg_output_manager_v1_destroy(wl->xdg_output_manager);
      wl->xdg_output_manager = NULL;
      wl->xdg_output_manager_id = 0;
   }

   wl_list_for_each_safe(od, tmp, &wl->all_outputs, link)
   {
      if (od->output->global_id == id)
      {
         if (wl_current_outputs_remove(wl, od->output->output))
            surface_output_removed = true;

         /* wl->current_output points into the output_info_t about to
          * be freed.  wl_update_scale() below only reassigns it when
          * it finds a replacement, so on the last output going away --
          * a single monitor unplugged, or the surface leaving every
          * output -- it would be left dangling for the next scale
          * query to read. */
         if (wl->current_output == od->output)
            wl->current_output = NULL;

         wl_list_remove(&od->link);
         /* The wl_output proxy is ours from wl_registry_bind() and has
          * to go back; freeing only the output_info_t leaks it on
          * every hotplug.  The teardown in
          * gfx/common/wayland_common.c does destroy it. */
         if (od->output->xdg_output)
            zxdg_output_v1_destroy(od->output->xdg_output);
         if (od->output->output)
            wayland_output_release(od->output->output);
         free(od->output->make);
         free(od->output->model);
#ifdef HAVE_VIDEO_WINDOWS
         free(od->output->name);
         wl->video_monitors_dirty = true;
         wl_video_windows_unsettled();
#endif
         free(od->output);
         free(od);
         break;
      }
   }

   if (surface_output_removed)
      wl_update_scale(wl);
}

static int wl_ioready(int fd, int flags, int timeoutMS)
{
   int result;

   do
   {
      struct pollfd info;
      info.fd     = fd;
      info.events = 0;
      if (flags & IOR_READ)
         info.events |= POLLIN | POLLPRI;
      if (flags & IOR_WRITE)
         info.events |= POLLOUT;
      result = poll(&info, 1, timeoutMS);
   } while ( result < 0 && errno == EINTR && !(flags & IOR_NO_RETRY));

   return result;
}

/* Reads the pipe to its end straight into one allocation, grown by
 * doubling, so the bytes land where the caller gets them; a stall,
 * an error or a failed growth ends it with what has arrived. Returns
 * NULL with *len 0 when nothing did. */
static void *wl_read_pipe_all(int fd, size_t *len, bool null_terminate, bool require_eof)
{
   char  *buf = NULL;
   size_t cap = 0;
   size_t pos = 0;
   bool eof = false;

   for (;;)
   {
      ssize_t got;
      /* A whole pipe's worth of room, and one byte for the end */
      if (cap - pos < PIPE_BUF + 1)
      {
         size_t ncap = cap ? cap * 2 : PIPE_BUF * 2;
         char *nbuf;
         if (require_eof && !null_terminate && ncap > 64u * 1024u * 1024u)
            break;
         nbuf = (char*)realloc(buf, ncap);
         if (!nbuf)
            break;
         buf         = nbuf;
         cap         = ncap;
      }
      if (wl_ioready(fd, IOR_READ, require_eof ? 500 : PIPE_MS_TIMEOUT) <= 0)
         break;
      if ((got = read(fd, buf + pos, cap - pos - 1)) < 0)
      {
         if (errno == EINTR)
            continue;
         break;
      }
      if (!got)
      {
         eof = true;
         break;
      }
      pos += (size_t)got;
   }

   if (require_eof ? !eof : !pos)
   {
      free(buf);
      *len = 0;
      return NULL;
   }
   if (null_terminate)
      buf[pos] = '\0';
   *len = pos;
   return buf;
}

static void *wayland_data_offer_receive(
      struct wl_display *display, struct wl_data_offer *offer,
      size_t *length, const char* mime_type, bool null_terminate, bool require_eof)
{
   int pipefd[2];
   void *buffer = NULL;
   *length      = 0;

   if (!offer)
      RARCH_WARN("[Wayland] Invalid data offer.\n");
   else if (pipe2(pipefd, O_CLOEXEC|O_NONBLOCK) == -1)
      RARCH_WARN("[Wayland] Could not read pipe.\n");
   else
   {
      wl_data_offer_receive(offer, mime_type, pipefd[1]);

      /* Wait for sending client to transfer */
      if (require_eof)
         wl_display_flush(display);
      else
         wl_display_roundtrip(display);

      close(pipefd[1]);

      buffer = wl_read_pipe_all(pipefd[0], length, null_terminate, require_eof);
      close(pipefd[0]);
   }
   return buffer;
}


static void wl_data_device_handle_data_offer(void *data,
      struct wl_data_device *data_device, struct wl_data_offer *offer)
{
   data_offer_ctx *offer_data = (data_offer_ctx*)calloc(1, sizeof *offer_data);

   /* NULL-check: the field writes below NULL-deref on OOM.
    * On failure skip the offer - wl_data_offer_set_user_data
    * would have attached this pointer for the listener
    * callbacks to retrieve, so without it the offer just
    * doesn't get handled by this client.  That's a lost
    * drag-and-drop operation rather than a crash. */
   if (!offer_data)
      return;

   offer_data->offer          = offer;
   offer_data->data_device    = data_device;
   offer_data->dropped        = false;

   wl_data_offer_set_user_data(offer, offer_data);
   wl_data_offer_add_listener(offer, &data_offer_listener, offer_data);
}

static void wl_data_device_handle_enter(void *data,
      struct wl_data_device *data_device, uint32_t serial,
      struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y,
      struct wl_data_offer *offer)
{
   data_offer_ctx *offer_data;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   enum wl_data_device_manager_dnd_action preferred = DND_ACTION;
   enum wl_data_device_manager_dnd_action dnd_action =
      WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;

   if (!offer)
      return;

   offer_data             = wl_data_offer_get_user_data(offer);
   wl->current_drag_offer = offer_data;
   if (!offer_data)
      return;
   offer_data->surface = surface;
   offer_data->x = x;
   offer_data->y = y;

   offer_data->accepted_mime = offer_data->is_file_mime_type ? FILE_MIME : NULL;
#ifdef HAVE_MENU
   if (menu_driver_accepts_drop_text())
   {
      offer_data->accepted_mime = offer_data->text_mime;
      preferred = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
   }
   else if (offer_data->image_mime)
   {
      offer_data->accepted_mime = offer_data->image_mime;
      preferred = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
   }
   else if (!offer_data->accepted_mime && offer_data->text_mime)
   {
      offer_data->accepted_mime = offer_data->text_mime;
      preferred = WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
   }
#endif
   wl_data_offer_accept(offer, serial, offer_data->accepted_mime);

   if (     offer_data->accepted_mime
         && (offer_data->supported_actions & preferred))
      dnd_action = preferred;

   if (     wl_data_offer_get_version(offer)
         >= WL_DATA_OFFER_SET_ACTIONS_SINCE_VERSION)
     wl_data_offer_set_actions(offer, dnd_action, dnd_action);
}

static void wl_data_device_handle_leave(void *data,
      struct wl_data_device *data_device)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;

   data_offer_ctx *offer_data = wl->current_drag_offer;

   if (offer_data && !offer_data->dropped)
   {
      wl->current_drag_offer = NULL;
      wl_data_offer_destroy(offer_data->offer);
      free(offer_data);
   }
}

static void wl_data_device_handle_motion(void *data,
      struct wl_data_device *data_device, uint32_t time,
      wl_fixed_t x, wl_fixed_t y)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   if (wl->current_drag_offer)
   {
      wl->current_drag_offer->x = x;
      wl->current_drag_offer->y = y;
   }
}

static void wl_data_device_handle_drop(void *data,
      struct wl_data_device *data_device)
{
   size_t _len                = 0;
   char *buffer               = NULL;
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   data_offer_ctx *offer_data = wl->current_drag_offer;

   if (!offer_data)
      return;

   offer_data->dropped        = true;
   if (offer_data->accepted_mime)
   {
      bool image = offer_data->accepted_mime == offer_data->image_mime;
      buffer = (char*)wayland_data_offer_receive(
            wl->input.dpy, offer_data->offer, &_len, offer_data->accepted_mime,
            !image, image);
   }

   wl->current_drag_offer = NULL;
   if (offer_data->accepted_mime && wl_data_offer_get_version(offer_data->offer)
         >= WL_DATA_OFFER_FINISH_SINCE_VERSION)
      wl_data_offer_finish(offer_data->offer);
   wl_data_offer_destroy(offer_data->offer);
#ifdef HAVE_MENU
   if (buffer)
   {
      unsigned window, generation;
      uint32_t pos = wl_pointer_place(wl, offer_data->surface,
            offer_data->x, offer_data->y, &window, &generation);
      if (offer_data->text_mime && offer_data->accepted_mime == offer_data->text_mime)
      {
         if (!window)
            menu_driver_drop_text(buffer, _len, VIDEO_POS_X(pos), VIDEO_POS_Y(pos));
      }
      else if (offer_data->accepted_mime == offer_data->image_mime)
      {
         if (!window)
            menu_driver_drop_image(buffer, _len, VIDEO_POS_X(pos), VIDEO_POS_Y(pos));
      }
      else
         menu_driver_drop_uri_list(buffer, window ? -1 : VIDEO_POS_X(pos),
               window ? -1 : VIDEO_POS_Y(pos));
   }
#endif
   free(offer_data);
   free(buffer);
}

static void wl_data_device_handle_selection(void *data,
      struct wl_data_device *data_device, struct wl_data_offer *offer)
{
   gfx_ctx_wayland_data_t *wl = (gfx_ctx_wayland_data_t*)data;
   wayland_clipboard_clear_offer(wl);
   if (offer)
      wl->clipboard_offer = wl_data_offer_get_user_data(offer);
}

char *wayland_clipboard_get(void)
{
   gfx_ctx_wayland_data_t *wl = clipboard_wl;
   size_t len;
   if (!wl)
      return NULL;
   if (wl->clipboard_source)
      return wl->clipboard_text ? strdup(wl->clipboard_text) : NULL;
   if (!wl->clipboard_offer || !wl->clipboard_offer->text_mime)
      return NULL;
   return (char*)wayland_data_offer_receive(wl->input.dpy, wl->clipboard_offer->offer,
         &len, wl->clipboard_offer->text_mime, true, true);
}

bool wayland_clipboard_read(frontend_clipboard_reader_t reader, void *userdata)
{
   char *text;
   bool ok;
   if (clipboard_wl && clipboard_wl->clipboard_source)
      return clipboard_wl->clipboard_text && reader(clipboard_wl->clipboard_text, strlen(clipboard_wl->clipboard_text), userdata);
   if (!(text = wayland_clipboard_get()))
      return false;
   ok = reader(text, strlen(text), userdata);
   free(text);
   return ok;
}

bool wayland_clipboard_read_format(const char *mime, frontend_clipboard_reader_t reader, void *userdata)
{
   gfx_ctx_wayland_data_t *wl = clipboard_wl;
   data_offer_ctx *offer = wl ? wl->clipboard_offer : NULL;
   size_t len;
   char *data;
   bool ok;
#if defined(HAVE_CLIPBOARD_PNG_WRITE) && defined(HAVE_THREADS)
   if (wl && wl->clipboard_source && !wl->clipboard_text && !strcmp(mime, "image/png"))
   {
      struct clipboard_png *png = (struct clipboard_png*)wl->clipboard_owner;
      return reader((const char*)png->data, png->size, userdata);
   }
#endif
   if (!offer || wl->clipboard_source ||
         !(string_is_equal(mime, FILE_MIME) ? offer->is_file_mime_type :
           string_is_equal(mime, "image/png") ? string_is_equal(mime, offer->image_mime) :
           offer->is_gnome_files))
      return false;
   data = (char*)wayland_data_offer_receive(wl->input.dpy, offer->offer, &len, mime, false, true);
   ok = data && reader(data, len, userdata);
   free(data);
   return ok;
}

static void wl_data_offer_handle_offer(void *data, struct wl_data_offer *offer,
      const char *mime_type)
{
   data_offer_ctx *offer_data = data;


   if (string_is_equal(mime_type, FILE_MIME))
      offer_data->is_file_mime_type = true;
   else if (string_is_equal(mime_type, "x-special/gnome-copied-files"))
      offer_data->is_gnome_files = true;
   else if (string_is_equal(mime_type, "image/png"))
      offer_data->image_mime = "image/png";
   else if (!offer_data->image_mime && string_is_equal(mime_type, "image/jpeg"))
      offer_data->image_mime = "image/jpeg";
   else if (!offer_data->image_mime && string_is_equal(mime_type, "image/webp"))
      offer_data->image_mime = "image/webp";
   else if (!offer_data->image_mime && string_is_equal(mime_type, "image/gif"))
      offer_data->image_mime = "image/gif";
   else if (string_is_equal(mime_type, TEXT_MIME))
      offer_data->text_mime = TEXT_MIME;
   else if (!offer_data->text_mime && string_is_equal(mime_type, "text/plain"))
      offer_data->text_mime = "text/plain";
}

static void wl_data_offer_handle_source_actions(void *data,
      struct wl_data_offer *offer, enum wl_data_device_manager_dnd_action actions)
{
   /* Report of actions for this offer supported by compositor */
   data_offer_ctx *offer_data    = data;
   offer_data->supported_actions = actions;
}

static void wl_data_offer_handle_action(void *data,
      struct wl_data_offer *offer,
      enum wl_data_device_manager_dnd_action dnd_action) { }

const struct wl_registry_listener registry_listener = {
   wl_registry_handle_global,
   wl_registry_handle_global_remove,
};

const struct wl_output_listener output_listener = {
   wl_output_handle_geometry,
   wl_output_handle_mode,
   wl_output_handle_done,
   wl_output_handle_scale,
#ifdef WL_OUTPUT_NAME_SINCE_VERSION
   wl_output_handle_name,
   wl_output_handle_description,
#endif
};

const struct xdg_wm_base_listener xdg_shell_listener = {
    xdg_shell_ping,
};

const struct wp_fractional_scale_v1_listener wp_fractional_scale_v1_listener = {
    wp_fractional_scale_v1_preferred_scale,
};

const struct wl_surface_listener wl_surface_listener = {
    wl_surface_enter,
    wl_surface_leave,
#ifdef WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION
    wl_surface_preferred_buffer_scale,
    wl_surface_preferred_buffer_transform,
#endif
};

const struct wl_seat_listener seat_listener = {
   wl_seat_handle_capabilities,
   wl_seat_handle_name,
};

const struct wl_touch_listener touch_listener = {
   wl_touch_handle_down,
   wl_touch_handle_up,
   wl_touch_handle_motion,
   wl_touch_handle_frame,
   wl_touch_handle_cancel,
#ifdef WL_TOUCH_SHAPE_SINCE_VERSION
   wl_touch_handle_shape,
   wl_touch_handle_orientation,
#endif
};

const struct wl_keyboard_listener keyboard_listener = {
   wl_keyboard_handle_keymap,
   wl_keyboard_handle_enter,
   wl_keyboard_handle_leave,
#ifdef WEBOS
   wl_keyboard_handle_key_webos,
#else
   wl_keyboard_handle_key,
#endif
   wl_keyboard_handle_modifiers,
   wl_keyboard_handle_repeat_info
};

const struct wl_pointer_listener pointer_listener = {
   wl_pointer_handle_enter,
   wl_pointer_handle_leave,
   wl_pointer_handle_motion,
   wl_pointer_handle_button,
   wl_pointer_handle_axis,
#ifdef WL_POINTER_FRAME_SINCE_VERSION
   wl_pointer_handle_frame,
   wl_pointer_handle_axis_source,
   wl_pointer_handle_axis_stop,
   wl_pointer_handle_axis_discrete,
#endif
#ifdef WL_POINTER_AXIS_VALUE120_SINCE_VERSION
   wl_pointer_handle_axis_value120,
#endif
#ifdef WL_POINTER_AXIS_RELATIVE_DIRECTION_SINCE_VERSION
   wl_pointer_handle_axis_relative_direction,
#endif
};

const struct wl_data_device_listener data_device_listener = {
   wl_data_device_handle_data_offer,
   wl_data_device_handle_enter,
   wl_data_device_handle_leave,
   wl_data_device_handle_motion,
   wl_data_device_handle_drop,
   wl_data_device_handle_selection
};

const struct wl_data_offer_listener data_offer_listener = {
   wl_data_offer_handle_offer,
   wl_data_offer_handle_source_actions,
   wl_data_offer_handle_action
};

const struct zwp_relative_pointer_v1_listener relative_pointer_listener = {
   .relative_motion = handle_relative_motion,
};

const struct zwp_locked_pointer_v1_listener locked_pointer_listener = {
   .locked   = locked_pointer_locked,
   .unlocked = locked_pointer_unlocked,
};

void flush_wayland_fd(void *data)
{
   struct pollfd fd             = {0};
   input_ctx_wayland_data_t *wl = (input_ctx_wayland_data_t*)data;

   fd.fd                        = wl->fd;
   fd.events                    = POLLIN | POLLOUT | POLLERR | POLLHUP;

   while (wl_display_prepare_read(wl->dpy))
      wl_display_dispatch_pending(wl->dpy);

   wl_display_flush(wl->dpy);

   if (poll(&fd, 1, 0) > 0)
   {
      if (fd.revents & POLLIN)
      {
         wl_display_read_events(wl->dpy);
         wl_display_dispatch_pending(wl->dpy);
      }
      else
         wl_display_cancel_read(wl->dpy);

      if (fd.revents & POLLOUT)
         wl_display_flush(wl->dpy);

      if (fd.revents & (POLLERR | POLLHUP))
      {
         /* The compositor has closed the connection - which is what
          * it does on a protocol error - and RetroArch is about to
          * quit as if it had been asked to. Say why: libwayland
          * prints the error on stderr and nowhere else, so a log
          * file showed a RetroArch that just exited. */
         int err = wl_display_get_error(wl->dpy);

         if (err == EPROTO)
         {
            const struct wl_interface *iface = NULL;
            uint32_t id   = 0;
            uint32_t code = wl_display_get_protocol_error(wl->dpy,
                  &iface, &id);
            RARCH_ERR("[Wayland] The compositor closed the connection:"
                  " protocol error %u on %s@%u. Quitting.\n",
                  (unsigned)code, iface ? iface->name : "an object",
                  (unsigned)id);
         }
         else if (err)
            RARCH_ERR("[Wayland] The connection to the compositor"
                  " was lost: %s. Quitting.\n", strerror(err));
         else
            RARCH_ERR("[Wayland] The connection to the compositor"
                  " was lost. Quitting.\n");

         close(wl->fd);
         frontend_driver_set_signal_handler_state(1);
      }
   }
   else
      wl_display_cancel_read(wl->dpy);
}

/* The input driver's poll: the input queue's events, on the calling
 * thread - the frontend's.
 *
 * The seat and what comes from it are on a queue of their own
 * (wl->queue). Whoever reads the connection - this, or the video
 * side's flush_wayland_fd(), on the video thread when video is
 * threaded - sorts what it reads into the queues, and each side then
 * dispatches only its own: flush_wayland_fd() the default queue, with
 * the surface, the outputs and the frame callbacks, and this the
 * input queue. So a key or a pointer event reaches its handler here
 * and nowhere else. Before, both sides dispatched the one queue, and
 * with threaded video an input event was handled on whichever thread
 * got to it first. */
void wayland_input_dispatch(input_ctx_wayland_data_t *wl)
{
#ifdef WAYLAND_HAVE_QUEUE_DISPATCH
   struct pollfd fd = {0};
#endif

   if (!wl->queue)
   {
      flush_wayland_fd(wl);
      return;
   }

#ifdef WAYLAND_HAVE_QUEUE_DISPATCH
   fd.fd            = wl->fd;
   fd.events        = POLLIN | POLLERR | POLLHUP;

   /* what is already sorted into the queue, until a read is allowed */
   while (wl_display_prepare_read_queue(wl->dpy, wl->queue))
      wl_display_dispatch_queue_pending(wl->dpy, wl->queue);

   wl_display_flush(wl->dpy);

   if (poll(&fd, 1, 0) > 0 && (fd.revents & POLLIN))
   {
      wl_display_read_events(wl->dpy);
      wl_display_dispatch_queue_pending(wl->dpy, wl->queue);
   }
   else
      wl_display_cancel_read(wl->dpy);
#endif
}
