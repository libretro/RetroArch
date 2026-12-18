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

#ifndef _ANDROID_POINTERS_H
#define _ANDROID_POINTERS_H

#include <stdint.h>
#include <string.h>
#include <boolean.h>
#include <retro_inline.h>

/* Android's touches and mouse as the input driver keeps them
 * (input/drivers/android_input.c), and what it publishes of them to the
 * frontend each poll. No NDK types, so that
 * samples/input/pointer_frame can drive it; it needs
 * input/input_driver.h, with HAVE_VIDEO_WINDOWS, and
 * gfx/video_driver.h before it. */

/* The main window's 16 slots and the second display's 16 fingers */
#define ANDROID_MAIN_SLOTS 16
#define ANDROID_POINTERS_MAX (2 * ANDROID_MAIN_SLOTS)

/* Motion writes a prefix and the pen writes slot zero. A hover can
 * therefore leave more positions than presses. The final physical
 * slot retains its position even when the array has filled. */
struct android_main_pointers
{
   uint32_t pos[ANDROID_MAIN_SLOTS];
   uint32_t contact[ANDROID_MAIN_SLOTS];
   int16_t angle[ANDROID_MAIN_SLOTS];
   unsigned placed;
};

static INLINE void android_main_pointer_up(struct android_main_pointers *p,
      unsigned i)
{
   unsigned tail;
   if (i >= p->placed)
      return;
   tail = p->placed - i - 1;
   if (tail)
   {
      memmove(p->pos + i, p->pos + i + 1, tail * sizeof(*p->pos));
      memmove(p->contact + i, p->contact + i + 1, tail * sizeof(*p->contact));
      memmove(p->angle + i, p->angle + i + 1, tail * sizeof(*p->angle));
   }
   if (p->placed < ANDROID_MAIN_SLOTS)
   {
      unsigned last = --p->placed;
      p->pos[last]     = 0;
      p->contact[last] = 0;
      p->angle[last]   = 0;
   }
}

/* Only fingers still down are kept on the second display. Their IDs
 * move with their positions when a finger lifts. */
struct android_second_pointer
{
   int32_t id;
   uint32_t pos;
};

typedef struct android_pointers
{
   const struct android_main_pointers *main_slots;
   const struct android_second_pointer *second;
   unsigned main_count;                 /* fingers down on the main window */
   unsigned second_count;               /* on the second display, all down */
   input_video_window_t second_window;
   uint32_t mouse_pos;                  /* in the window, VIDEO_POS_PACK */
   uint16_t mouse_buttons;              /* enum input_pointer_buttons */
   bool mouse_used;                     /* a mouse has moved: it aims the lightgun */
} android_pointers_t;

/* The publication's flags that keep Android's answers */
static INLINE unsigned android_pointers_flags(bool mouse_used)
{
   unsigned flags = INPUT_POINTERS_PRESSED_INSIDE
                  | INPUT_POINTERS_WINDOWS_SECOND
                  | INPUT_POINTERS_MOUSE_BY_DRIVER
                  | INPUT_POINTERS_TOUCH_SLOTS
                  | INPUT_POINTERS_POINTER_IDS_BY_DRIVER;
   if (!mouse_used)
      flags |= INPUT_POINTERS_GUN_AT_TOUCH;
   return flags;
}

/* The fingers the driver's own lightgun buttons count (TRIGGER one,
 * START two, RELOAD three): none on a main window whose views layout
 * @layout shows no screen, where a tap is on nothing. A tap in the
 * letterbox still counts. */
static INLINE unsigned android_pointers_gun_fingers(unsigned main_count,
      const video_views_layout_t *layout)
{
   if (layout && !layout->num_placements)
      return 0;
   return main_count;
}

/* One poll's mouse and touches to the frontend; app thread */
static INLINE void android_pointers_publish(const android_pointers_t *p)
{
   input_pointer_frame_t *frame    = input_driver_pointers_lend();
   input_video_window_t *windows   = input_driver_touch_windows_lend();
   uint32_t *pos                   = input_driver_touches_lend();
   unsigned present = 0;
   unsigned down    = 0;
   unsigned count   = 0;
   unsigned i;

   frame->pos     = p->mouse_pos;
   frame->rel     = 0;   /* the driver's own (MOUSE_BY_DRIVER) */
   frame->buttons = p->mouse_buttons;
   input_driver_publish_window_pointers(frame, NULL, 1,
         android_pointers_flags(p->mouse_used));

   count   = ANDROID_MAIN_SLOTS;
   present = (1u << p->main_slots->placed) - 1;
   down    = (1u << p->main_count) - 1;
   memcpy(pos, p->main_slots->pos, sizeof(p->main_slots->pos));
   memset(windows, 0, count * sizeof(*windows));
   for (i = 0; i < p->second_count && count < ANDROID_POINTERS_MAX;
         i++, count++)
   {
      pos[count]     = p->second[i].pos;
      windows[count] = p->second_window;
      present       |= 1u << count;
      down          |= 1u << count;
   }
   input_driver_publish_window_touches(pos, windows, count, present, down);
}

#endif
