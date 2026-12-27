/* Shared geometry for the widget pass and full-screen pointer coordinates.
 * The renderer only sees the byte copied into its frame descriptor. */
#ifndef INPUT_REMOTE_RETROPAD_BAR_H
#define INPUT_REMOTE_RETROPAD_BAR_H

#include <retro_inline.h>
#include <retro_timers.h>
#include <libretro.h>

enum remote_bar_action
{
   REMOTE_BAR_NONE,
   REMOTE_BAR_PREV,
   REMOTE_BAR_NEXT,
   REMOTE_BAR_AUTO,
   REMOTE_BAR_EDIT,
   REMOTE_BAR_EXIT,
   REMOTE_BAR_HANDLE
};

#define REMOTE_BAR_STATUS_MASK 3
#define REMOTE_BAR_WAITING 1
#define REMOTE_BAR_CONNECTED 2
#define REMOTE_BAR_LOST 3
#define REMOTE_BAR_OPEN 4
#define REMOTE_BAR_FOCUS_SHIFT 3

struct remote_bar_rect
{
   int x, y, w, h;
};

static INLINE struct remote_bar_rect remote_bar_bounds(int width, int height,
      int open)
{
   struct remote_bar_rect r;
   int unit = width / 6 < height / 7 ? width / 6 : height / 7;
   r.w = unit;
   r.h = open ? unit * 2 / 3 : unit / 3;
   r.x = (width - (open ? 5 : 1) * unit) / 2;
   r.y = unit / 10;
   return r;
}

static INLINE int remote_bar_hit(int width, int height, int open, int x, int y)
{
   struct remote_bar_rect r = remote_bar_bounds(width, height, open);
   if (x < r.x || x >= r.x + r.w * (open ? 5 : 1)
         || y < r.y || y >= r.y + r.h)
      return REMOTE_BAR_NONE;
   return open ? 1 + (x - r.x) / r.w : REMOTE_BAR_HANDLE;
}
struct remote_bar
{
   retro_time_t until, chord;
   unsigned focus, pressed, action;
   uint16_t previous;
   bool touched, captured, navigating, drain;
};

/* A contact belongs to the toolbar only when it starts there. Dragging
 * away or adding a finger cancels the tap without leaking it to the pad. */
static INLINE bool remote_bar_pointer(struct remote_bar *bar,
      unsigned count, unsigned hit, retro_time_t now)
{
   if (count && !bar->touched && count == 1 && hit)
   {
      bar->captured = true;
      bar->pressed = hit;
   }
   bar->touched = count != 0;
   if (bar->captured)
   {
      if (!count)
      {
         bar->action = bar->pressed;
         bar->captured = false;
         bar->pressed = 0;
      }
      else if (count != 1 || hit != bar->pressed)
         bar->pressed = 0;
      if (bar->until)
         bar->until = now + 4000000;
      return true;
   }
   return false;
}

static INLINE void remote_bar_keys(struct remote_bar *bar, uint16_t keys,
      bool swap, retro_time_t now)
{
   unsigned chord = (1u << RETRO_DEVICE_ID_JOYPAD_L3) | (1u << RETRO_DEVICE_ID_JOYPAD_R3);
   unsigned edge = keys & ~bar->previous;
   bar->previous = keys;
   if (bar->until && now >= bar->until && !bar->captured)
   {
      bar->until = 0;
      bar->drain = bar->navigating;
      bar->navigating = false;
   }
   if (!(keys & chord))
      bar->chord = 0;
   if (bar->drain)
   {
      if (!keys)
         bar->drain = false;
      return;
   }
   if (!bar->navigating)
   {
      if ((keys & chord) != chord || bar->touched)
      {
         bar->chord = 0;
         return;
      }
      if (!bar->chord)
         bar->chord = now;
      if (now - bar->chord < 600000)
         return;
      bar->navigating = true;
      bar->focus = REMOTE_BAR_NEXT;
      bar->until = now + 4000000;
      return;
   }
   if (!edge || bar->touched)
      return;
   bar->until = now + 4000000;
   if (edge & (1u << (swap ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B)))
   {
      bar->until = 0;
      bar->drain = true;
      bar->navigating = false;
   }
   else if (edge & (1u << RETRO_DEVICE_ID_JOYPAD_LEFT))
      bar->focus = bar->focus == REMOTE_BAR_PREV ? REMOTE_BAR_EXIT : bar->focus - 1;
   else if (edge & (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT))
      bar->focus = bar->focus == REMOTE_BAR_EXIT ? REMOTE_BAR_PREV : bar->focus + 1;
   else if (edge & (1u << (swap ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A)))
      bar->action = bar->focus;
}
#endif
