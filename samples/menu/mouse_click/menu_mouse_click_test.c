/* Menu mouse and touchscreen input through the real frame loop.
 *
 * Links the shipping RetroArch objects with only main() replaced and
 * drives the real frame loop, runloop_iterate(), with a scripted input
 * driver in place of the null one.  The scripted driver behaves like a
 * real one: input_state() reports what the last poll() latched.
 *
 * The bug this pins: with the pen support, the menu gave every pointer
 * that is not a touchscreen no gesture at all on release.  A mouse is
 * such a pointer, and its left click reaches the menu drivers as a tap
 * gesture, so the click was thrown away - in every menu driver, on
 * every platform.  Moving the pointer, the wheel and the right button
 * take other paths and kept working, which is how it went unnoticed.
 *
 * The claims:
 *
 *   1. Moving the mouse moves the menu's pointer, and the entry under
 *      it is the one the menu reports.
 *   2. A left click on an entry selects it: clicking Settings opens
 *      Settings.
 *   3. A right click goes back.
 *   4. The wheel scrolls a list longer than the screen, down and up.
 *   5. A press held past the long-press time is not a click.
 *
 * The null video driver has no viewport and never draws a menu frame,
 * and RGUI reads the pointer while drawing.  So the harness's video
 * driver supplies both, the way a real one does: a viewport the size
 * of RGUI's framebuffer, which makes mouse coordinates menu
 * coordinates, and the menu's per-frame call.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <boolean.h>
#include <libretro.h>
#include "../../../menu/menu_rows.h"
#include <queues/task_queue.h>
#include <file/config_file.h>
#include <file/file_path.h>
#include <time/rtime.h>
#include <string/stdstring.h>

#include "../../../menu/menu_driver.h"
#include "../../../menu/menu_cbs.h"
#include "../../../menu/menu_media_browser.h"
#include "../../../menu/menu_media_controls.h"
#include "../../../input/input_driver.h"
#include "../../../gfx/video_driver.h"
#ifdef HAVE_VIDEO_WINDOWS
#include "../../../input/drivers/android_pointers.h"
static bool android_pixels;
#endif
#include "../../../gfx/gfx_display.h"
#include "../../../configuration.h"
#include "../../../retroarch.h"
#include "../../../runloop.h"
#include "../../../frontend/frontend_driver.h"
#include "../../sample_fixture.h"

#ifdef __linux__
#include "../../../frontend/clipboard.h"

static char clipboard_path[PATH_MAX_LENGTH];
static const char *clipboard_file;

bool __wrap_frontend_clipboard_take_text(char *text)
{
   strlcpy(clipboard_path, text, sizeof(clipboard_path));
   free(text);
   return true;
}

char *__wrap_frontend_clipboard_get_file(void)
{
   return clipboard_file ? strdup(clipboard_file) : NULL;
}

char *__wrap_frontend_clipboard_get_files(void)
{
   return clipboard_file ? strdup(clipboard_file) : NULL;
}

bool __wrap_frontend_clipboard_read_text(frontend_clipboard_reader_t read_path,
      void *userdata)
{
   return read_path(clipboard_path, strlen(clipboard_path), userdata);
}
#endif

static unsigned failures = 0;
static unsigned tiles_dims;
static bool no_metrics;
static float scripted_dpi = 96.0f;

#define CHECK(cond, ...) \
   do { \
      if (!(cond)) \
      { \
         fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
         fprintf(stderr, __VA_ARGS__); \
         fprintf(stderr, "\n"); \
         failures++; \
      } \
   } while (0)

/* ------------------------------------------------------------------ */
/* Scripted input driver: a mouse                                     */
/* ------------------------------------------------------------------ */

struct mouse
{
   int16_t x, y;
   bool    left, right, wheel_up, wheel_down;
   int16_t touch_x, touch_y, second_x, second_y;
   bool    touch, second, third;
   uint16_t buttons;
};

static struct mouse held;     /* what the "user" is doing */
static struct mouse latched;  /* what the last poll saw */
static input_driver_t scripted;

static void scripted_poll(void *data)
{
   (void)data;
   latched         = held;
#ifdef HAVE_VIDEO_WINDOWS
   if (android_pixels)
   {
      struct android_main_pointers slots = {0};
      android_pointers_t pointers = {0};
      slots.pos[0] = VIDEO_POS_PACK(held.touch_x, held.touch_y);
      slots.placed = held.touch;
      pointers.main_slots = &slots;
      pointers.main_count = held.touch;
      android_pointers_publish(&pointers);
      latched.touch = false;
   }
#endif
   /* A wheel notch is one poll long. */
   held.wheel_up   = false;
   held.wheel_down = false;
}

static int16_t scripted_input_state(
      void *data,
      const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info,
      const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   (void)data; (void)joypad; (void)joypad_info;
   (void)binds;

   if (port != 0)
      return 0;

   if (device == RETRO_DEVICE_JOYPAD)
   {
      if (id == RETRO_DEVICE_ID_JOYPAD_MASK)
         return (int16_t)latched.buttons;
      return id < 16 && (latched.buttons & (1u << id));
   }

   if ((device == RETRO_DEVICE_POINTER || device == RARCH_DEVICE_POINTER_SCREEN)
         && idx < 2)
   {
      if (id == RETRO_DEVICE_ID_POINTER_PRESSED)
         return idx ? latched.second : latched.touch;
      if (id == RETRO_DEVICE_ID_POINTER_COUNT)
         return latched.touch + latched.second + latched.third;
      if (id == RETRO_DEVICE_ID_POINTER_X)
         return idx ? latched.second_x : latched.touch_x;
      if (id == RETRO_DEVICE_ID_POINTER_Y)
         return idx ? latched.second_y : latched.touch_y;
      return 0;
   }
   if (device == RARCH_DEVICE_MOUSE_SCREEN)
   {
      if (id == RETRO_DEVICE_ID_MOUSE_X)
         return latched.x;
      if (id == RETRO_DEVICE_ID_MOUSE_Y)
         return latched.y;
   }
   else if (device == RETRO_DEVICE_MOUSE)
   {
      switch (id)
      {
         case RETRO_DEVICE_ID_MOUSE_LEFT:
            return latched.left;
         case RETRO_DEVICE_ID_MOUSE_RIGHT:
            return latched.right;
         case RETRO_DEVICE_ID_MOUSE_WHEELUP:
            return latched.wheel_up;
         case RETRO_DEVICE_ID_MOUSE_WHEELDOWN:
            return latched.wheel_down;
         default:
            break;
      }
   }
   return 0;
}

/* ------------------------------------------------------------------ */
/* Scripted video driver: a viewport and the menu's frame call        */
/* ------------------------------------------------------------------ */

static video_driver_t scripted_video;
static bool (*null_frame)(void *, const void *, unsigned, uint64_t,
      unsigned, const char *, video_frame_info_t *);

/* The null context has no physical display. Supply a density so
 * the menu can distinguish drags from stationary presses. */
static bool scripted_metrics(void *data, enum display_metric_types type,
      float *value)
{
   (void)data;
   if (no_metrics || type != DISPLAY_METRIC_DPI)
      return false;
   *value = scripted_dpi;
   return true;
}

static void scripted_viewport_info(void *data, struct video_viewport *vp)
{
   (void)data;
   memset(vp, 0, sizeof(*vp));
   vp->dims = tiles_dims ? tiles_dims : disp_get_ptr()->framebuf_dims;
   vp->full_dims = vp->dims;
}

static bool scripted_frame(void *data, const void *frame, unsigned dims,
      uint64_t frame_count, unsigned pitch, const char *msg,
      video_frame_info_t *video_info)
{
   if (video_info)
      menu_driver_frame(
            (menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE) != 0,
            video_info);
   return null_frame(data, frame, dims, frame_count, pitch, msg,
         video_info);
}

static void scripted_install(void)
{
   input_driver_state_t *input_st = input_state_get_ptr();
   video_driver_state_t *video_st = video_state_get_ptr();

   scripted                       = *input_st->current_driver;
   scripted.poll                  = scripted_poll;
   scripted.input_state           = scripted_input_state;
   /* its keys are answered by input_state */
   scripted.keys_down             = NULL;
   input_st->current_driver       = &scripted;

   scripted_video                 = *video_st->current_video;
   null_frame                     = scripted_video.frame;
   scripted_video.frame           = scripted_frame;
   scripted_video.viewport_info   = scripted_viewport_info;
   video_st->current_video        = &scripted_video;
   video_st->current_video_context.get_metrics = scripted_metrics;
}

/* ------------------------------------------------------------------ */
/* Frame helpers                                                      */
/* ------------------------------------------------------------------ */

/* One frame through the real loop, paced at roughly 60 Hz. */
#define FRAME_US 16667

static void frames(unsigned n)
{
   while (n--)
   {
      runloop_iterate();
      usleep(FRAME_US);
   }
}

static menu_rows_t *entries(void)
{
   menu_list_t *menu_list = menu_state_get_ptr()->entries.list;
   return menu_list ? MENU_LIST_GET_SELECTION(menu_list, 0) : NULL;
}

static size_t stack_depth(void)
{
   menu_list_t *menu_list = menu_state_get_ptr()->entries.list;
   return menu_list ? MENU_LIST_GET(menu_list, 0)->size : 0;
}

/* The entry the menu says is under the pointer. */
static unsigned pointed_entry(void)
{
   return menu_state_get_ptr()->input_state.ptr;
}

static int entry_index(const char *label)
{
   menu_rows_t *buf = entries();
   size_t i;

   for (i = 0; buf && i < buf->size; i++)
      if (string_is_equal(buf->list[i].label, label))
         return (int)i;
   return -1;
}

/* Move the mouse down the screen until the menu reports @entry under
 * it. The layout is the menu driver's business, so the row is found by
 * asking rather than computed. Returns false if no row is. */
static bool point_at(unsigned entry)
{
   unsigned fb_height = VIDEO_SCALE_H(disp_get_ptr()->framebuf_dims);
   unsigned y;

   held.x = (int16_t)(VIDEO_SCALE_W(disp_get_ptr()->framebuf_dims) / 2);

   for (y = 0; y < fb_height; y += 2)
   {
      held.y = (int16_t)y;
      frames(2);
      if (     pointed_entry() == entry
            && VIDEO_POS_Y(menu_state_get_ptr()->input_state.pointer.pos) == (int16_t)y)
      {
         /* A row is several pixels tall: stop a little inside it. */
         held.y = (int16_t)(y + 2);
         frames(2);
         return pointed_entry() == entry;
      }
   }
   return false;
}

static void click(bool right, unsigned held_frames)
{
   if (right)
      held.right = true;
   else
      held.left  = true;
   frames(held_frames);
   held.left  = false;
   held.right = false;
   frames(10);
}

/* ------------------------------------------------------------------ */
/* Lanes                                                              */
/* ------------------------------------------------------------------ */

/* 1: the pointer reaches the menu. */
static void lane_pointer_moves(void)
{
   unsigned had     = failures;
   menu_rows_t *buf = entries();
   unsigned last    = buf ? (unsigned)buf->size - 1 : 0;

   CHECK(buf && buf->size >= 3, "the main menu has fewer than 3 entries");
   CHECK(point_at(0), "moving the mouse never pointed at the first entry");
   CHECK(point_at(last), "moving the mouse never pointed at the last entry");
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_MOUSE,
         "the menu did not take the pointer for a mouse");

   if (failures == had)
      fprintf(stderr, "[pass] moving the mouse points at entries\n");
}

static void check_list_wheel(void)
{
   size_t top;

   top = menu_state_get_ptr()->entries.begin;
   held.wheel_down = true;
   frames(5);
   CHECK(menu_state_get_ptr()->entries.begin > top,
         "the wheel did not scroll the list down"
         " (%u entries, still starting at %u)",
         (unsigned)(entries() ? entries()->size : 0),
         (unsigned)menu_state_get_ptr()->entries.begin);

   top = menu_state_get_ptr()->entries.begin;
   held.wheel_up = true;
   frames(5);
   CHECK(menu_state_get_ptr()->entries.begin < top,
         "the wheel did not scroll the list back up"
         " (still starting at %u)",
         (unsigned)menu_state_get_ptr()->entries.begin);
}

/* 2, 4 and 3, in the order a user would: open Settings with a left
 * click, scroll its list with the wheel, go back with a right click. */
static void lane_click_wheel_and_back(void)
{
   unsigned had   = failures;
   int settings   = entry_index("settings");
   size_t depth   = stack_depth();

   CHECK(settings >= 0, "no Settings entry in the main menu");
   if (settings < 0)
      return;

   CHECK(point_at((unsigned)settings),
         "could not point the mouse at Settings");

   click(false, 3);

   CHECK(stack_depth() == depth + 1,
         "a left click on Settings did not open it (menu depth %u,"
         " expected %u): the click was not taken as a tap",
         (unsigned)stack_depth(), (unsigned)(depth + 1));

   if (failures == had)
      fprintf(stderr, "[pass] a left click opens the entry under it\n");

   if (stack_depth() == depth + 1)
   {
      unsigned had_wheel = failures;

      check_list_wheel();

      if (failures == had_wheel)
         fprintf(stderr, "[pass] the wheel scrolls the list\n");
   }

   {
      unsigned had_back = failures;

      click(true, 3);

      CHECK(stack_depth() == depth,
            "a right click did not go back (menu depth %u, expected %u)",
            (unsigned)stack_depth(), (unsigned)depth);

      if (failures == had_back)
         fprintf(stderr, "[pass] a right click goes back\n");
   }
}

/* 5: a long press is not a click. */
static void lane_long_press_is_not_a_click(void)
{
   unsigned had = failures;
   int settings = entry_index("settings");
   size_t depth = stack_depth();

   if (settings < 0 || !point_at((unsigned)settings))
   {
      CHECK(false, "could not point the mouse at Settings");
      return;
   }

   /* Well past MENU_INPUT_PRESS_TIME_LONG. */
   click(false, 120);

   CHECK(stack_depth() == depth,
         "a press held for two seconds opened Settings like a click");

   if (failures == had)
      fprintf(stderr, "[pass] a long press is not a click\n");
}

static void lane_reenable_mouse(bool keep_held)
{
   settings_t *settings = config_get_ptr();
   int row = entry_index("settings");
   size_t depth = stack_depth();

   if (row < 0 || !point_at(0) || !point_at((unsigned)row))
   {
      CHECK(false, "could not point the mouse at Settings before disabling it");
      return;
   }

   held.left = true;
   frames(3);
   settings->bools.menu_mouse_enable = false;
   held.left = keep_held;
   frames(3);
   settings->bools.menu_mouse_enable = true;
   frames(4);
   held.left = false;
   frames(3);
   CHECK(stack_depth() == depth, "re-enabling the mouse replayed an interrupted press");
   if (keep_held)
   {
      settings->bools.menu_mouse_enable = false;
      held.left = true;
      frames(3);
      settings->bools.menu_mouse_enable = true;
      frames(4);
      held.left = false;
      frames(3);
      CHECK(stack_depth() == depth,
            "a left press begun while disabled opened Settings on resume");
   }
   if (stack_depth() == depth)
   {
      /* Changing the other device must not interrupt this click. */
      bool touch = settings->bools.menu_pointer_enable;
      held.left = true;
      frames(3);
      settings->bools.menu_pointer_enable = !touch;
      frames(2);
      held.left = false;
      frames(10);
      settings->bools.menu_pointer_enable = touch;
      CHECK(stack_depth() == depth + 1, "first fresh click after re-enabling was lost");
   }
   if (stack_depth() > depth && keep_held)
   {
      settings->bools.menu_mouse_enable = false;
      held.right = true;
      frames(3);
      settings->bools.menu_mouse_enable = true;
      frames(4);
      held.right = false;
      frames(3);
      CHECK(stack_depth() == depth + 1,
            "a right press begun while disabled went back on resume");
   }
   if (stack_depth() > depth)
      click(true, 3);
   CHECK(stack_depth() == depth, "fresh right click did not go back after resume");
}

static void lane_reenable_touch(void)
{
   settings_t *settings = config_get_ptr();
   int row = entry_index("settings");
   size_t depth = stack_depth();
   unsigned height = VIDEO_SCALE_H(disp_get_ptr()->framebuf_dims);
   unsigned had = failures;

   if (!height || row < 0 || !point_at(0) || !point_at((unsigned)row))
   {
      CHECK(false, "could not locate Settings for touchscreen input");
      return;
   }

   /* Use the same row, in normalized touchscreen coordinates. */
   held.touch_y = (int16_t)((int)(((unsigned)held.y * 65535 + height / 2) / height) - 32767);
   frames(3);
   held.touch = true;
   frames(3);
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
         && pointed_entry() == (unsigned)row, "touch did not reach Settings");
   settings->bools.menu_pointer_enable = false;
   frames(3);
   settings->bools.menu_pointer_enable = true;
   frames(3);
   held.touch = false;
   frames(3);
   CHECK(stack_depth() == depth, "an interrupted touch opened Settings");

   held.touch = true;
   frames(3);
   settings->bools.menu_pointer_enable = false;
   held.touch = false;
   frames(3);
   settings->bools.menu_pointer_enable = true;
   frames(3);
   CHECK(stack_depth() == depth, "touch polling replayed a missed release");

   held.touch = true;
   frames(3);
   held.x += 8;
   frames(2);
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
         && stack_depth() == depth, "mouse motion interrupted a held touch");
   /* Move off the row on the exact frame the finger lifts. */
   held.y = 0;
   held.touch = false;
   frames(1);
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN,
         "mouse motion took over the touch release frame");
   frames(9);
   CHECK(stack_depth() == depth + 1, "mouse motion redirected the tap on release");
   if (stack_depth() > depth)
      click(true, 3);
   CHECK(point_at((unsigned)row), "mouse did not regain control after touch release");

   /* A quick tap can last just one poll while the mouse moves. */
   held.y = 0;
   held.touch = true;
   frames(1);
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN,
         "mouse motion masked the initial touch");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "mouse motion swallowed a quick tap");
   if (stack_depth() > depth)
      click(true, 3);

   /* A contact that started on the previous screen must not
    * turn into a second tap inside Settings. */
   CHECK(point_at(0) && point_at((unsigned)row),
         "could not point at Settings for mouse release");
   held.left = true;
   frames(3);
   held.left = false;
   held.touch = true;
   frames(1);
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_MOUSE,
         "touch stole the mouse release");
   frames(12);
   CHECK(stack_depth() == depth + 1, "overlapping touch swallowed the mouse click");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "overlapping touch activated a second entry");
   /* Back must not let a simultaneous touch reopen Settings. */
   held.right = true;
   held.touch = true;
   frames(3);
   held.right = false;
   frames(8);
   CHECK(stack_depth() == depth, "overlapping touch blocked right-click Back");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth, "lifting a finger reopened Settings after Back");
   if (stack_depth() > depth)
      click(true, 3);

   held.touch = true;
   frames(3);
   settings->bools.menu_mouse_enable = false;
   frames(2);
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "disabling the mouse interrupted a valid tap");
   settings->bools.menu_mouse_enable = true;
   frames(3);
   /* Back can also arrive after the touchscreen began a tap. */
   held.touch = true;
   frames(3);
   CHECK(menu_state_get_ptr()->input_state.pointer.flags & MENU_INP_PTR_FLG_PRESSED,
         "touch was not held before Back");
   click(true, 3);
   CHECK(stack_depth() == depth, "an active touch interfered with Back");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth, "a cancelled touch reopened Settings");
   if (stack_depth() > depth)
      click(true, 3);

   /* Wheel motion must not manufacture a finger lift. */
   held.touch = true;
   frames(3);
   held.wheel_down = true;
   frames(1);
   held.wheel_down = false;
   frames(3);
   CHECK(menu_state_get_ptr()->input_state.pointer.type == MENU_POINTER_TOUCHSCREEN
         && stack_depth() == depth, "wheel interrupted a held touch");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "wheel changed the touch destination");
   if (stack_depth() > depth)
      click(true, 3);

   /* The mouse click has its own duration even if the finger
    * has already been down long enough for a long press. */
   CHECK(point_at(0) && point_at((unsigned)row), "could not target Settings after wheel input");
   held.touch = true;
   frames(120);
   click(false, 3);
   CHECK(stack_depth() == depth + 1, "mouse click inherited a long touch");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "touch release changed the mouse selection");
   if (stack_depth() > depth)
      click(true, 3);

   /* Drag away from the mouse, then click before lifting the finger. */
   CHECK(point_at(0) && point_at((unsigned)row),
         "could not target Settings before touch drag");
   held.touch = true;
   frames(3);
   held.touch_y = 16384;
   frames(3);
   CHECK(menu_state_get_ptr()->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED,
         "finger movement did not start a drag");
   held.left = true;
   frames(2);
   CHECK(!(menu_state_get_ptr()->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED)
         && pointed_entry() == (unsigned)row, "mouse inherited the touch drag");
   held.left = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "mouse click after touch drag did not open Settings");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "lifting the drag changed the menu");
   if (stack_depth() > depth)
      click(true, 3);

   /* Disable touch mid-drag while the mouse is still available. */
   CHECK(point_at(0) && point_at((unsigned)row),
         "could not target Settings before disabling touch");
   held.touch = true;
   frames(3);
   held.touch_y = 0;
   frames(3);
   CHECK(menu_state_get_ptr()->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED,
         "touch was not dragging before disabling input");
   settings->bools.menu_pointer_enable = false;
   frames(3);
   CHECK(!(menu_state_get_ptr()->input_state.pointer.flags &
            (MENU_INP_PTR_FLG_DRAGGED | MENU_INP_PTR_FLG_PRESSED))
         && menu_state_get_ptr()->input_state.pointer.y_accel == 0.0f,
         "disabled touchscreen retained drag state");
   click(false, 3);
   CHECK(stack_depth() == depth + 1, "interrupted drag blocked the next mouse click");
   settings->bools.menu_pointer_enable = true;
   frames(3);
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "resuming touch replayed a cancelled drag");
   if (stack_depth() > depth)
      click(true, 3);
   if (had == failures)
      fprintf(stderr, "[pass] touchscreen taps survive independent mouse toggles\n");
}

static void lane_touch_after_mouse_drag(void)
{
   settings_t *settings = config_get_ptr();
   menu_input_pointer_t *pointer = &menu_state_get_ptr()->input_state.pointer;
   unsigned height = VIDEO_SCALE_H(disp_get_ptr()->framebuf_dims);
   int row = entry_index("settings");
   size_t depth = stack_depth();
   unsigned had = failures;

   if (!height || row < 0 || !point_at(0) || !point_at((unsigned)row))
   {
      CHECK(false, "could not target Settings before disabling the mouse");
      return;
   }

   held.touch_y = (int16_t)((int)(((unsigned)held.y * 65535 + height / 2) / height) - 32767);
   held.left = true;
   frames(3);
   held.y = (int16_t)(height * 3 / 4);
   frames(3);
   CHECK(pointer->flags & MENU_INP_PTR_FLG_DRAGGED, "mouse drag did not start");

   /* Touch down on the same poll that stops reading the mouse. */
   settings->bools.menu_mouse_enable = false;
   held.touch = true;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_TOUCHSCREEN
         && (pointer->flags & MENU_INP_PTR_FLG_PRESSED)
         && !(pointer->flags & MENU_INP_PTR_FLG_DRAGGED)
         && pointed_entry() == (unsigned)row, "touch inherited the mouse drag");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "interrupted mouse drag blocked the first tap");

   settings->bools.menu_mouse_enable = true;
   frames(3);
   held.left = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "resuming the mouse replayed a cancelled drag");
   if (stack_depth() > depth)
      click(true, 3);

   /* A mouse button held across resume must not steal a touch. */
   settings->bools.menu_mouse_enable = false;
   held.left = true;
   held.touch = true;
   frames(3);
   settings->bools.menu_mouse_enable = true;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_TOUCHSCREEN
         && (pointer->flags & MENU_INP_PTR_FLG_PRESSED),
         "resumed mouse button stole an active touch");
   held.left = false;
   frames(3);
   CHECK(stack_depth() == depth, "resumed mouse release ended a touch early");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "resuming the mouse swallowed the touch");
   if (stack_depth() > depth)
      click(true, 3);

   settings->bools.menu_mouse_enable = false;
   held.touch = true;
   frames(3);
   held.touch_y = 16384;
   held.right = true;
   frames(3);
   settings->bools.menu_mouse_enable = true;
   frames(3);
   held.right = false;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_TOUCHSCREEN
         && (pointer->flags & MENU_INP_PTR_FLG_DRAGGED),
         "resumed mouse Back interrupted a touch drag");
   held.touch = false;
   frames(10);
   CHECK(stack_depth() == depth, "resuming the mouse turned a drag into a tap");

   /* A stationary mouse must not switch away from touch controls
    * just because a button was down when polling resumed. */
   settings->bools.menu_mouse_enable = false;
   held.left = true;
   frames(3);
   settings->bools.menu_mouse_enable = true;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_TOUCHSCREEN,
         "ignored mouse button stole touch focus");
   held.left = false;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_TOUCHSCREEN,
         "ignored mouse release stole touch focus");

   /* Movement while disabled is not a new mouse event on resume. */
   settings->bools.menu_mouse_enable = false;
   held.x -= 8;
   frames(3);
   settings->bools.menu_mouse_enable = true;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_TOUCHSCREEN,
         "mouse movement while disabled stole touch focus on resume");
   held.x += 8;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_MOUSE,
         "real mouse movement did not restore mouse focus");

   /* Some drivers retain the last contact position after lift. */
   settings->bools.menu_pointer_enable = false;
   held.touch_y = -16384;
   held.touch = true;
   frames(3);
   held.touch = false;
   frames(3);
   settings->bools.menu_pointer_enable = true;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_MOUSE && stack_depth() == depth,
         "a completed touch while disabled stole mouse focus on resume");

   /* A finger held across touch resume must not inhibit the mouse. */
   CHECK(point_at(0) && point_at((unsigned)row),
         "could not target Settings before touch resume");
   settings->bools.menu_pointer_enable = false;
   held.touch = true;
   frames(3);
   settings->bools.menu_pointer_enable = true;
   frames(3);
   held.touch_y = 0;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_MOUSE && pointed_entry() == (unsigned)row,
         "a held touch stole mouse focus on resume");
   held.left = true;
   frames(3);
   CHECK(pointer->type == MENU_POINTER_MOUSE
         && (pointer->flags & MENU_INP_PTR_FLG_PRESSED),
         "resumed touch blocked mouse down");
   held.left = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "resumed touch swallowed the mouse click");
   held.touch = false;
   frames(10);
   CHECK(pointer->type == MENU_POINTER_MOUSE,
         "lifting an ignored touch stole mouse focus");
   CHECK(stack_depth() == depth + 1, "lifting a resumed touch changed the menu");
   if (stack_depth() > depth)
      click(true, 3);

   settings->bools.menu_pointer_enable = false;
   held.touch = true;
   frames(3);
   settings->bools.menu_pointer_enable = true;
   frames(3);
   held.left = true;
   frames(3);
   held.y = (int16_t)(height * 3 / 4);
   frames(3);
   CHECK(pointer->flags & MENU_INP_PTR_FLG_DRAGGED,
         "resumed touch blocked a mouse drag");
   held.touch = false;
   held.left = false;
   frames(10);
   CHECK(stack_depth() == depth, "touch resume turned a mouse drag into a click");
   if (had == failures)
      fprintf(stderr, "[pass] touch takes over from a disabled mouse drag\n");
}

static void lane_resume_mouse_buttons(void)
{
   settings_t *settings = config_get_ptr();
   int row = entry_index("settings");
   size_t depth = stack_depth();
   unsigned had = failures;

   if (row < 0 || !point_at(0) || !point_at((unsigned)row))
   {
      CHECK(false, "could not target Settings before mouse button resume");
      return;
   }

   /* Releasing one button must rearm only that button. The click
    * helper releases both, so drive each edge independently here. */
   settings->bools.menu_mouse_enable = false;
   held.left = held.right = true;
   frames(3);
   settings->bools.menu_mouse_enable = true;
   frames(3);
   held.left = false;
   frames(3);
   CHECK(stack_depth() == depth, "an ignored left release opened Settings");
   held.left = true;
   frames(3);
   held.left = false;
   frames(10);
   CHECK(stack_depth() == depth + 1, "held Back blocked a fresh left click");
   held.right = false;
   frames(3);
   CHECK(stack_depth() == depth + 1, "an ignored right release closed Settings");

   /* A wheel event during the gap must be discarded. A new notch
    * on the first resumed poll must work even with both buttons down. */
   if (stack_depth() == depth + 1)
   {
      size_t top = menu_state_get_ptr()->entries.begin;
      settings->bools.menu_mouse_enable = false;
      held.left = held.right = true;
      held.wheel_down = true;
      frames(3);
      settings->bools.menu_mouse_enable = true;
      frames(3);
      CHECK(menu_state_get_ptr()->entries.begin == top,
            "a disabled wheel notch scrolled Settings on resume");

      settings->bools.menu_mouse_enable = false;
      frames(3);
      settings->bools.menu_mouse_enable = true;
      check_list_wheel();
   }
   held.right = false;
   frames(3);
   CHECK(stack_depth() == depth + 1, "resuming both buttons closed Settings");
   held.right = true;
   frames(3);
   held.right = false;
   frames(10);
   CHECK(stack_depth() == depth, "held left button blocked a fresh Back");
   held.left = false;
   frames(3);
   CHECK(stack_depth() == depth, "ignored left release reopened Settings");
   if (had == failures)
      fprintf(stderr, "[pass] mouse buttons resume independently\n");
}

static void lane_disable_during_drag(void)
{
   settings_t *settings = config_get_ptr();
   menu_input_pointer_t *pointer = &menu_state_get_ptr()->input_state.pointer;
   input_bits_t held = {0};
   input_bits_t trigger = {0};
   unsigned ok = settings->bools.input_menu_swap_ok_cancel_buttons
         ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;

   menu_event(settings, &held, &trigger, false);
   settings->bools.menu_mouse_enable = false;
   menu_state_get_ptr()->input_pointer_hw_state.flags |= MENU_INP_PTR_FLG_PRESS_SELECT;
   CHECK(menu_event(settings, &held, &trigger, false) != MENU_ACTION_OK,
         "a stale pointer press activated an entry after disabling the mouse");
   /* The next hardware poll still reports the interrupted press. */
   settings->bools.menu_mouse_enable = true;
   menu_state_get_ptr()->input_pointer_hw_state.flags |= MENU_INP_PTR_FLG_PRESS_SELECT;
   CHECK(menu_event(settings, &held, &trigger, false) != MENU_ACTION_OK,
         "a held mouse button generated OK when polling resumed");
   settings->bools.menu_mouse_enable = false;
   pointer->flags |= MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED;
   pointer->y_accel = 6.0f;
   BIT256_SET_PTR(&held, ok);
   BIT256_SET_PTR(&trigger, ok);
   CHECK(menu_event(settings, &held, &trigger, false) == MENU_ACTION_OK,
         "a disabled pointer drag blocked controller OK");
   CHECK(!(pointer->flags & (MENU_INP_PTR_FLG_PRESSED | MENU_INP_PTR_FLG_DRAGGED))
         && pointer->y_accel == 0.0f, "disabled pointer kept drag state");
}

static void touch_at(int x, int y)
{
   held.touch_x = x;
   held.touch_y = y;
   held.touch   = true;
   frames(2);
}

static void lift_touch(void)
{
   held.touch = false;
   frames(2);
}

static void tiles_pair(int x1, int y1, int x2, int y2)
{
   held.second = true;
   held.second_x = x2;
   held.second_y = y2;
   touch_at(x1, y1);
}

static void tiles_pair_lift(void)
{
   held.second = false;
   frames(2);
   lift_touch();
}

static void tiles_pad(unsigned button)
{
   held.buttons = 1u << button;
   frames(2);
   held.buttons = 0;
   frames(2);
}

static void tiles_resize(unsigned dims)
{
   tiles_dims = dims;
   video_driver_set_output_dims(dims);
   /* The grid returns before the list drivers refresh framebuf_dims.
    * Rotate the output without silently fixing the cached input size. */
   if (!menu_tiles_grid_active() && !menu_state_get_ptr()->driver_ctx->set_texture)
      disp_get_ptr()->framebuf_dims = dims;
}

#ifdef __linux__
static void tiles_item_panel(void)
{
   held.buttons = 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
   frames(250000 / FRAME_US + 5);
   held.buttons = 0;
   frames(3);
}

static void tiles_clipboard_action(unsigned ok, bool copy)
{
   tiles_item_panel();
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   if (copy)
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   tiles_pad(ok);
   frames(4);
}

static void tiles_paste_file(unsigned ok)
{
   unsigned i;
   tiles_item_panel();
   /* Paste File Here / Move Here precedes the two path commands and Cancel. */
   for (i = 0; i < 4; i++)
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   tiles_pad(ok);
   CHECK(task_queue_wait_timeout(NULL, NULL, 5000000), "file task did not finish");
   frames(5);
}
#endif

#ifdef __linux__
static void tiles_select_files(unsigned ok)
{
   /* Start selection from the left file in the second row. */
   touch_at(-16000, 2000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   lift_touch();
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
#ifdef RENAME_NOREPLACE
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
#endif
   tiles_pad(ok);
   touch_at(16000, 2000);
   lift_touch();
}

static void tiles_paste_into_folder(unsigned ok, size_t depth)
{
   unsigned i;
   /* A move can scroll the refreshed listing to the surviving source. */
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);
   CHECK(menu_tiles_activation_visible(1, false) &&
         string_is_equal(entries()->list[1].path, "folder"), "folder is offscreen");
   touch_at(16000, -17000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   lift_touch();
   CHECK(menu_state_get_ptr()->selection_ptr == 1, "long press missed the folder");
   /* The folder action immediately precedes Paste File Here / Move Here. */
   for (i = 0; i < 5; i++)
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   tiles_pad(ok);
   CHECK(task_queue_wait_timeout(NULL, NULL, 5000000), "folder transfer timed out");
   frames(5);
   CHECK(stack_depth() == depth, "folder transfer changed directories");
}

/* Count backwards from Open so the optional Cut Selected row does not
 * affect the clipboard and selection actions. */
static void tiles_group_action(unsigned ok, unsigned steps)
{
   tiles_item_panel();
   while (steps--)
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   tiles_pad(ok);
}

static void tiles_batch(const char *fixture, unsigned ok, unsigned cancel)
{
   char root[640], path[700], dest[700];
   size_t depth;
   unsigned i;
   FILE *fp;
   snprintf(root, sizeof(root), "%s/batch files", fixture);
   snprintf(dest, sizeof(dest), "%s/folder", root);
   CHECK(path_mkdir(dest), "cannot create batch destination");
   for (i = 0; i < 9; i++)
   {
      snprintf(path, sizeof(path), "%s/%u.png", root, i);
      fp = fopen(path, "wb");
      CHECK(fp != NULL, "cannot create batch source");
      if (fp)
      {
         fputc(42, fp);
         fclose(fp);
      }
   }
   generic_action_ok_displaylist_push(NULL, root, "favorites",
         FILE_TYPE_DIRECTORY, 0, 0, ACTION_OK_DL_CONTENT_LIST);
   frames(6);
   depth = stack_depth();
   CHECK(entries()->size == 11 && string_is_equal(entries()->list[2].path, "0.png"),
         "unexpected batch layout");
   tiles_select_files(ok);
   menu_tiles_action(MENU_ACTION_SCROLL_DOWN);
   frames(3);
   CHECK(!menu_tiles_activation_visible(2, false), "marked file did not leave the viewport");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);
   CHECK(menu_tiles_activation_visible(2, false), "could not return to the marked row");
   /* Add the third file with OK and unmark the second by mouse. */
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
   tiles_pad(ok);
   held.x = 540;
   held.y = 510;
   frames(2);
   held.left = true;
   frames(2);
   held.left = false;
   frames(3);
   /* Export filenames without the directory, then reuse the marks for paths. */
   tiles_group_action(ok, 6);
   CHECK(string_is_equal(clipboard_path, "0.png\n2.png"), "incorrect selected filenames");
   tiles_group_action(ok, 5);
   {
      char expected[1400];
      snprintf(expected, sizeof(expected), "%s/0.png\n%s/2.png", root, root);
      CHECK(string_is_equal(clipboard_path, expected), "incorrect selected paths");
   }
   /* Replace marks from mixed lines, then preserve them on a failed match. */
   snprintf(clipboard_path, sizeof(clipboard_path),
         "1.png\r\n\"%s/3.png\"\r\n1.png\n\"%s/folder/0.png\"\r\nfolder\n"
         "\"%s/4.png\r\n", root, root, root);
   tiles_group_action(ok, 7);
   strlcpy(clipboard_path, "../0.png", sizeof(clipboard_path));
   tiles_group_action(ok, 7);
   tiles_group_action(ok, 6);
   CHECK(string_is_equal(clipboard_path, "1.png\n3.png"), "clipboard selection mismatch");
   /* A native file takes precedence over text. A foreign file must
    * neither fall back to the text nor match by basename alone. */
   snprintf(path, sizeof(path), "%s/8.png", root);
   clipboard_file = path;
   tiles_group_action(ok, 7);
   snprintf(path, sizeof(path), "%s/folder/0.png", root);
   tiles_group_action(ok, 7);
   clipboard_file = NULL;
   tiles_group_action(ok, 6);
   CHECK(string_is_equal(clipboard_path, "8.png") && stack_depth() == depth,
         "native clipboard selection changed folders or selected the wrong file");
   {
      char native_paths[2100];
      snprintf(native_paths, sizeof(native_paths),
            "%s/1.png\n%s/folder/0.png\n%s/7.png", root, root, root);
      clipboard_file = native_paths;
      tiles_group_action(ok, 7);
      clipboard_file = NULL;
      tiles_group_action(ok, 6);
      CHECK(string_is_equal(clipboard_path, "1.png\n7.png"),
            "native clipboard list included a foreign path or missed a file");
   }
   /* A quoted path per line, with no newline after the last quote. */
   snprintf(clipboard_path, sizeof(clipboard_path),
         "\"%s/0.png\"\r\n\"%s/2.png\"", root, root);
   tiles_group_action(ok, 7);
   tiles_item_panel();
   tiles_pad(ok);
   CHECK(stack_depth() == depth, "selecting files opened content");

   /* A collision on the first file must not block later files. */
   snprintf(path, sizeof(path), "%s/folder/0.png", root);
   fp = fopen(path, "wb");
   CHECK(fp != NULL, "cannot create batch conflict");
   if (fp)
      fclose(fp);
   tiles_paste_into_folder(ok, depth);
   CHECK(path_get_size(path) == 0, "batch replaced a conflict");
   snprintf(path, sizeof(path), "%s/folder/1.png", root);
   CHECK(!path_is_valid(path), "batch copied an unmarked file");
   snprintf(path, sizeof(path), "%s/folder/2.png", root);
   CHECK(path_get_size(path) == 1, "batch stopped at the first conflict");
   unlink(path);
   snprintf(path, sizeof(path), "%s/folder/0.png", root);
   unlink(path);
   strlcpy(clipboard_path, dest, sizeof(clipboard_path));
   tiles_clipboard_action(ok, false);
   tiles_paste_file(ok);
   CHECK(path_get_size(path) == 1, "failed copy was not available for retry");
   unlink(path);
   snprintf(path, sizeof(path), "%s/folder/2.png", root);
   CHECK(!path_is_valid(path), "retry repeated a successful copy");
   tiles_pad(cancel);
   tiles_select_files(ok);
   tiles_pad(cancel);
   CHECK(stack_depth() == depth, "Back left the folder instead of clearing marks");
   /* Start from an unmarked file with a pending file clipboard. */
   strlcpy(clipboard_path, "2.png\n8.png", sizeof(clipboard_path));
   touch_at(-16000, 2000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   lift_touch();
   for (i = 0; i < 6; i++)
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   tiles_pad(ok);
   clipboard_path[0] = 0;
   tiles_group_action(ok, 6);
   CHECK(string_is_equal(clipboard_path, "2.png\n8.png"),
         "direct selection included the pressed file or missed an offscreen file");
   tiles_pad(cancel);
   CHECK(stack_depth() == depth, "direct clipboard selection changed folders");
   /* Start with 0 and 1 marked. Inverting must copy only 2 through 8. */
   {
      unsigned pass;
      for (pass = 0; pass < 2; pass++)
      {
         tiles_select_files(ok);
         tiles_group_action(ok, 3 + pass);
         tiles_item_panel();
         tiles_pad(ok);
         tiles_paste_into_folder(ok, depth);
         for (i = 0; i < 9; i++)
         {
            snprintf(path, sizeof(path), "%s/folder/%u.png", root, i);
            if (pass && i < 2)
               CHECK(!path_is_valid(path), "Invert Selection kept file %u", i);
            else
               CHECK(path_get_size(path) == 1, "selection pass %u missed file %u", pass, i);
            unlink(path);
         }
      }
   }
   snprintf(path, sizeof(path), "%s/folder/folder", root);
   CHECK(!path_is_valid(path), "Select All Files included the destination");
   tiles_select_files(ok);
#ifdef RENAME_NOREPLACE
   /* Move the other two, retaining the first checkmark for retry. */
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
   tiles_pad(ok);
   snprintf(path, sizeof(path), "%s/folder/0.png", root);
   fp = fopen(path, "wb");
   CHECK(fp != NULL, "cannot create move conflict");
   if (fp)
      fclose(fp);
#endif
   /* Drag one marked file and confirm the group transfer. */
   touch_at(-16000, 2000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   touch_at(16000, -17000);
   lift_touch();
#ifdef RENAME_NOREPLACE
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
#endif
   tiles_pad(ok);
   task_queue_wait_timeout(NULL, NULL, 5000000);
   frames(5);
#ifdef RENAME_NOREPLACE
   CHECK(path_get_size(path) == 0, "group move replaced an existing file");
   unlink(path);
   snprintf(path, sizeof(path), "%s/0.png", root);
   CHECK(path_get_size(path) == 1 && entries()->size == 9,
         "partial move lost the blocked source or kept moved rows");
   /* The remaining selection offers Cut Selected on the second row. */
   tiles_item_panel();
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
   tiles_pad(ok);
   tiles_paste_into_folder(ok, depth);
   CHECK(!path_is_valid(path), "could not retry the remaining move");
   snprintf(path, sizeof(path), "%s/folder/2.png", root);
   CHECK(path_get_size(path) == 1, "group move missed the final file");
#endif
   for (i = 0; i < 2; i++)
   {
      snprintf(path, sizeof(path), "%s/folder/%u.png", root, i);
      CHECK(path_get_size(path) == 1, "group drop missed file %u", i);
#ifdef RENAME_NOREPLACE
      snprintf(path, sizeof(path), "%s/%u.png", root, i);
      CHECK(!path_is_valid(path), "group move left source %u", i);
#endif
   }
}
#endif

/* Portrait shows six cells. Carry the last file past two rows to a
 * folder that started offscreen, reusing the same visible column. */
static void tiles_drag_edges(const char *fixture, unsigned ok)
{
   char root[640], path[700], dest[720];
   unsigned i;
   FILE *fp;
   /* The preceding refresh test reverses folder order. */
   config_get_ptr()->bools.menu_file_browser_descending = false;
   snprintf(root, sizeof(root), "%s/edges", fixture);
   for (i = 0; i < 8; i++)
   {
      snprintf(path, sizeof(path), "%s/%02u", root, i);
      CHECK(path_mkdir(path), "cannot create %s", path);
   }
   snprintf(path, sizeof(path), "%s/source.png", root);
   snprintf(dest, sizeof(dest), "%s/00/source.png", root);
   fp = fopen(path, "wb");
   CHECK(fp != NULL, "cannot create edge drag source");
   if (!fp)
      return;
   fputc(42, fp);
   fclose(fp);
   generic_action_ok_displaylist_push(NULL, root, "favorites",
         FILE_TYPE_DIRECTORY, 0, 0, ACTION_OK_DL_CONTENT_LIST);
   frames(6);
   menu_tiles_action(MENU_ACTION_SCROLL_DOWN);
   frames(3);
   CHECK(entries()->size == 10 && string_is_equal(entries()->list[9].path, "source.png") &&
         string_is_equal(entries()->list[1].path, "00") &&
         menu_tiles_activation_visible(9, false) && !menu_tiles_activation_visible(0, false),
         "unexpected edge drag fixture");

   /* Leaving the edge before its delay expires must disarm it. */
   held.x = 540;
   held.y = 810;
   frames(3);
   held.left = true;
   frames(2);
   held.y = 95;
   frames(3);
   held.y = 500;
   frames(25);
   CHECK(menu_tiles_activation_visible(9, false), "drag kept scrolling away from edge");
   held.y = 95;
   for (i = 0; i < 60 && !menu_tiles_activation_visible(0, false); i++)
      frames(1);
   CHECK(menu_tiles_activation_visible(0, false), "mouse drag missed top edge");
   held.y = 940;
   for (i = 0; i < 60 && !menu_tiles_activation_visible(9, false); i++)
      frames(1);
   CHECK(menu_tiles_activation_visible(9, false), "mouse drag missed bottom edge");
   held.y = 95;
   frames(3);
   held.left = false;
   frames(2);
   CHECK(menu_tiles_sort_action(MENU_ACTION_CANCEL), "edge drop did not offer Cancel");
   frames(25);
   CHECK(menu_tiles_activation_visible(9, false) && !path_is_valid(dest),
         "cancelled drag kept scrolling or copied a file");

   /* A second contact cancels a held file drag without zooming or
    * offering a drop. The next drag must still work. */
   touch_at(16000, 22000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   touch_at(12000, 0);
   tiles_pair(12000, 0, -12000, 0);
   tiles_pair(4000, 0, -4000, 0);
   tiles_pair_lift();
   CHECK(config_get_ptr()->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD &&
         !path_is_valid(dest) && !menu_tiles_sort_action(MENU_ACTION_CANCEL),
         "file drag became a pinch or drop");

   touch_at(16000, 22000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   touch_at(12000, 0);
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   frames(3);
   tiles_pair(12000, 0, -12000, 0);
   tiles_pair(4000, 0, -4000, 0);
   tiles_pair_lift();
   CHECK(config_get_ptr()->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD &&
         !path_is_valid(dest) && !menu_tiles_sort_action(MENU_ACTION_CANCEL),
         "rotated file drag became a pinch or drop");
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   frames(3);
   menu_tiles_action(MENU_ACTION_SCROLL_DOWN);
   frames(3);

   touch_at(16000, 22000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   touch_at(16000, -26400);
   for (i = 0; i < 60 && !menu_tiles_activation_visible(0, false); i++)
      frames(1);
   CHECK(menu_tiles_activation_visible(0, false), "held touch missed top edge");
   frames(15);
   lift_touch();
   CHECK(!path_is_valid(dest) && menu_tiles_activation_visible(0, false),
         "drop snapped back to the source or copied before confirmation");
   tiles_pad(ok);
   task_queue_wait_timeout(NULL, NULL, 5000000);
   frames(4);
   CHECK(path_get_size(dest) == 1 && path_get_size(path) == 1,
         "edge drop lost the offscreen source or targeted the wrong row");
}

#ifdef RARCH_MOBILE
static void check_short_list_wheel(struct menu_state *st, settings_t *settings)
{
   bool wrap = settings->bools.menu_navigation_wraparound_enable;
   settings->bools.menu_navigation_wraparound_enable = true;
   frames(10);
   CHECK(entries()->size == 2, "expected parent and child");
   st->selection_ptr = 0;
   held.wheel_up = true;
   frames(3);
   CHECK(st->selection_ptr == 0, "wheel wrapped past parent");
   held.wheel_down = true;
   frames(3);
   CHECK(st->selection_ptr == 1, "wheel missed child");
   held.wheel_down = true;
   frames(3);
   CHECK(st->selection_ptr == 1, "wheel wrapped past child");
   held.wheel_up = true;
   frames(3);
   CHECK(st->selection_ptr == 0, "wheel missed parent");
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
   CHECK(st->selection_ptr == 1, "D-pad did not wrap to child");
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
   CHECK(st->selection_ptr == 0, "D-pad did not wrap to parent");
   settings->bools.menu_navigation_wraparound_enable = wrap;
   if (no_metrics)
   {
      /* Move 24 display pixels along the child row in both orientations.
       * A missing DPI report must not turn this drag into a folder tap. */
      size_t depth = stack_depth();
      int y = VIDEO_SCALE_H(tiles_dims) > VIDEO_SCALE_W(tiles_dims) ? -24100 : -13300;
      touch_at(5000, y);
      touch_at(5000 + 24 * 65535 / VIDEO_SCALE_W(tiles_dims), y);
      CHECK(st->input_state.pointer.flags & MENU_INP_PTR_FLG_DRAGGED,
            "short list movement was not recognized as a drag");
      lift_touch();
      CHECK(stack_depth() == depth, "short list drag opened a folder");
   }
}
#endif

static void tiles_flick_to_edge(int direction)
{
   touch_at(-11000, -direction * 9000);
   touch_at(-11000, direction * 9000);
   held.touch_y = direction * 6000;
   frames(1);
   held.touch_y = direction * 3000;
   frames(1);
   held.touch_y = 0;
   frames(1);
   lift_touch();
}

/* Run each driver in a fresh process. The null video driver needs a
 * window size, but Pix16 still maps that window to its own framebuffer. */
static void lane_tiles(const char *driver, const char *fixture)
{
   struct menu_state *st = menu_state_get_ptr();
   settings_t *settings  = config_get_ptr();
   char root[640], path[700];
   unsigned i;
   size_t depth;

   CHECK(string_is_equal(st->driver_ctx->ident, driver),
         "requested %s, got %s", driver, st->driver_ctx->ident);
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   settings->bools.menu_pointer_enable = true;
   settings->uints.menu_file_browser_view = MENU_FILE_BROWSER_VIEW_TILES;
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_DEFAULT,
         "unexpected initial tile density");
   settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_STANDARD;

   /* Every folder has another folder under the same point. */
   snprintf(root, sizeof(root), "%s/tiles", fixture);
   for (i = 0; i < 64; i++)
   {
      snprintf(path, sizeof(path), "%s/%02u/child", root, i);
      if (!path_mkdir(path))
      {
         CHECK(false, "cannot create %s", path);
         return;
      }
   }
   generic_action_ok_displaylist_push(NULL, root, "favorites",
         FILE_TYPE_DIRECTORY, 0, 0, ACTION_OK_DL_CONTENT_LIST);
   frames(6);
   depth = stack_depth();
   CHECK(menu_tiles_grid_active() && entries()->size == 65,
         "%s did not open the fixture in Tiles", driver);

#ifdef HAVE_VIDEO_WINDOWS
   /* Android supplies window pixels. Exercise both axes beyond the old
    * short edge through the frontend's actual pointer conversion. */
   android_pixels = true;
   for (i = 0; i < 2; i++)
   {
      int x = i ? 1800 : 540;
      int y = i ? 810 : 1800;
      tiles_resize(i ? VIDEO_SCALE_PACK(2400, 1080) : VIDEO_SCALE_PACK(1080, 2400));
      touch_at(x, y);
      CHECK(abs(VIDEO_POS_X(st->input_state.pointer.pos) - x) <= 1 &&
            abs(VIDEO_POS_Y(st->input_state.pointer.pos) - y) <= 1,
            "Android touch missed (%d,%d) after rotation", x, y);
      touch_at(x, y - 180);
      CHECK(abs((int)menu_tiles_scroll_position() - 180) <= 1,
            "Android drag after rotation %u moved %d pixels", i,
            (int)menu_tiles_scroll_position());
      frames(6);
      lift_touch();
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      st->selection_ptr = 0;
      frames(3);
   }
   android_pixels = false;
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   frames(3);
#endif

   if (string_is_equal(driver, "glui"))
   {
      unsigned ok = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
      unsigned cancel = ok == RETRO_DEVICE_ID_JOYPAD_A
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
      settings->uints.menu_file_browser_view = MENU_FILE_BROWSER_VIEW_LIST;
      frames(6);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
      CHECK(st->selection_ptr == 1, "list did not select the first folder");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(cancel);
      CHECK(stack_depth() == depth && st->selection_ptr == 1,
            "leaving list buttons changed the folder or selection");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
      tiles_pad(ok);
      CHECK(menu_tiles_sort_action(MENU_ACTION_CANCEL),
            "Right, Right, Left, OK did not open Sort");
      frames(3);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(ok);
      CHECK(menu_tiles_grid_active() && stack_depth() == depth && st->selection_ptr == 1,
            "activating View did not preserve the selected folder in Tiles");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
   }

#ifdef RARCH_MOBILE
   if (string_is_equal(driver, "pix16"))
   {
      unsigned cancel = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B;
      settings->uints.menu_file_browser_view = MENU_FILE_BROWSER_VIEW_LIST;
      tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
      frames(20);
      touch_at(5000, 0);
      tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
      lift_touch();
      CHECK(stack_depth() == depth, "rotation opened a list folder on touch release");
      if (stack_depth() > depth)
         tiles_pad(cancel);
      held.x = 1500;
      held.y = 420;
      frames(3);
      held.left = true;
      frames(2);
      tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
      held.left = false;
      frames(3);
      CHECK(stack_depth() == depth, "rotation opened a list folder on mouse release");
      if (stack_depth() > depth)
         tiles_pad(cancel);
      touch_at(5000, 0);
      lift_touch();
      CHECK(stack_depth() == depth + 1, "fresh portrait list tap missed");
      if (stack_depth() == depth + 1)
         check_short_list_wheel(st, settings);
      if (stack_depth() > depth)
         tiles_pad(cancel);
      tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
      frames(5);
      held.x = 1490;
      frames(2);
      held.left = true;
      frames(2);
      held.left = false;
      frames(3);
      CHECK(stack_depth() == depth + 1, "fresh landscape list click missed");
      if (stack_depth() == depth + 1)
         check_short_list_wheel(st, settings);
      if (stack_depth() > depth)
         tiles_pad(cancel);
      /* A swipe must scroll instead of opening the folder under the
       * finger, even when the display reports no DPI. */
      for (i = 0; i < 2; i++)
      {
         size_t before;
         tiles_resize(i ? VIDEO_SCALE_PACK(1080, 2400) : VIDEO_SCALE_PACK(2400, 1080));
         held.x = i ? 700 : 1450;
         held.y = i ? 1400 : 510;
         frames(10);
         check_list_wheel();
         before = st->entries.begin;
         touch_at(11000, 11000);
         touch_at(11000, 9000);
         touch_at(11000, 2000);
         lift_touch();
         CHECK(stack_depth() == depth, "Pix16 list swipe opened a folder");
         CHECK(st->entries.begin > before, "Pix16 list swipe did not scroll");
         held.x += 8;
         frames(2);
         check_list_wheel();
      }
      settings->uints.menu_file_browser_view = MENU_FILE_BROWSER_VIEW_TILES;
      st->selection_ptr = 0;
      frames(4);
   }
#endif
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   frames(3);
   /* A fresh D-pad direction takes over a held touch or click.
    * The old release must not open the folder under the pointer. */
   for (i = 0; i < 2; i++)
   {
      if (i)
      {
         held.x = 520;
         held.y = 220;
         frames(2);
         held.left = true;
         frames(3);
      }
      else
         touch_at(15000, -18000);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
      CHECK(st->selection_ptr == 2, "held pointer blocked D-pad Down");
      held.left = false;
      lift_touch();
      CHECK(stack_depth() == depth && st->selection_ptr == 2,
            "old pointer release overrode gamepad navigation");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      CHECK(!st->selection_ptr, "D-pad did not return to first row");
   }

   /* Translation and minor jitter must not count as zoom. Each pair
    * can change density once, even when it reverses before release. */
   tiles_pair(-12000, 0, 0, 0);
   tiles_pair(-3000, 8000, 9500, 8000);
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD,
         "two-finger pan changed density");
   tiles_pair(-21000, 8000, 21000, 8000);
   tiles_pair(-4000, 8000, 4000, 8000);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_LARGE,
         "spread did not enlarge tiles exactly once");
   for (i = 0; i < 2; i++)
   {
      tiles_pair(0, -18000, 0, 18000);
      tiles_pair(0, -8000, 0, 8000);
      tiles_pair_lift();
   }
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_COMPACT,
         "vertical pinches did not reach compact density");
   tiles_pair(-6000, 0, 6000, 0);
   tiles_pair(-18000, 0, 18000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD &&
         stack_depth() == depth && !st->selection_ptr, "pinch moved or opened an entry");

   /* Keep swiping with a second thumb resting on the display.
    * The growing distance between fingers must not change density. */
   touch_at(-5000, 20000);
   touch_at(-5000, 5000);
   CHECK(menu_tiles_scroll_position() > 0, "swipe before second contact did not scroll");
   tiles_pair(-5000, 5000, 5000, 5000);
   tiles_pair(-5000, -18000, 5000, 5000);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD &&
         stack_depth() == depth, "second thumb turned a swipe into zoom");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   st->selection_ptr = 0;
   frames(3);

   /* Extra fingers cancel the gesture. Replacing a contact while
    * one remains down must not restart zoom on the same touch. */
   tiles_pair(-5000, 0, 5000, 0);
   held.third = true;
   frames(2);
   held.third = false;
   tiles_pair(-16000, 0, 16000, 0);
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD,
         "third contact did not cancel pinch");
   held.second = false;
   frames(2);
   tiles_pair(-5000, 0, 5000, 0);
   tiles_pair(-16000, 0, 16000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD &&
         stack_depth() == depth, "replacement revived three-finger gesture");
   tiles_pair(-5000, 0, 5000, 0);
   tiles_pair(-16000, 0, 16000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_LARGE,
         "fresh pinch blocked after three-finger gesture");
   settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_STANDARD;
   frames(3);

   /* Never reinterpret a header press, scrollbar grab or a change
    * in output dimensions as a request to scale the grid. */
   /* A View press can slide into the grid before a second finger
    * lands. It must neither switch views nor start a pinch. */
   touch_at(31000, -31000);
   touch_at(12000, 0);
   tiles_pair(12000, 0, -12000, 0);
   tiles_pair(4000, 0, -4000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD &&
         menu_tiles_grid_active(), "header drag became a pinch");
   tiles_pair(31000, -31000, 0, 0);
   tiles_pair(6000, 0, -6000, 0);
   tiles_pair_lift();
   tiles_pair(32400, 0, 0, 0);
   tiles_pair(6000, 0, -6000, 0);
   tiles_pair_lift();
   tiles_pair(-12000, 0, 12000, 0);
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   frames(3);
   tiles_pair(-24000, 0, 24000, 0);
   /* One finger stays on the screen through rotation. Replacing the
    * other must not revive the canceled pinch. */
   held.second = false;
   frames(3);
   tiles_pair(-24000, 0, 24000, 0);
   tiles_pair(-24000, 0, -4000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD,
         "replacing one finger revived a rotated pinch");
   /* Both contacts can arrive before the first portrait layout. */
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   tiles_pair(-5000, 0, 5000, 0);
   tiles_pair(-16000, 0, 16000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_LARGE,
         "first portrait pinch missed");
   settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_STANDARD;
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   /* With both fingers released, a fresh pinch works normally. */
   tiles_pair(-5000, -19000, 5000, -19000);
   tiles_pair(-16000, -19000, 16000, -19000);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_LARGE,
         "fresh pinch blocked after rotation");
   settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_STANDARD;
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   frames(3);
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD &&
         menu_tiles_grid_active() && !st->selection_ptr, "invalid pinch changed the grid");

   /* The first contact lands during reflow. The second starts nearby.
    * Small changes in separation must not zoom, but a full spread should. */
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   touch_at(-800, 0);
   tiles_pair(-800, 0, 800, 0);
   tiles_pair(-1300, 0, 1300, 0);
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD,
         "close contact jitter changed density");
   tiles_pair(-12000, 0, 12000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_LARGE &&
         stack_depth() == depth, "staggered spread after rotation missed");
   settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_STANDARD;
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   frames(3);

   /* Auto is the leftmost segment. The other three retain their
    * saved values and gamepad order across a rotation. */
   touch_at(22700, -30400);
   lift_touch();
   touch_at(-13500, 10000);
   lift_touch();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_AUTO,
         "leftmost density segment did not select Auto");
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_COMPACT,
         "Compact was not immediately to the right of Auto");
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
   menu_tiles_sort_action(MENU_ACTION_CANCEL);
   frames(3);

   /* A new contact can arrive before the first landscape layout. */
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   touch_at(6000, -19000);
   lift_touch();
   CHECK(stack_depth() == depth + 1, "first landscape tap missed");
   if (stack_depth() == depth + 1)
      tiles_pad(settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B);
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   frames(3);
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   touch_at(-6000, 18000);
   touch_at(-6000, 6000);
   CHECK(menu_tiles_scroll_position() > 100, "first landscape drag missed");
   lift_touch();
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   st->selection_ptr = 0;
   frames(3);
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
   CHECK(st->selection_ptr == (no_metrics ? 2 : 4),
         "Auto landscape columns %zu did not match DPI", st->selection_ptr);
   st->selection_ptr = 0;
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   frames(3);

   /* Rotate a phone with a partially scrolled first row. Keep the
    * visible fraction, cancel the old touch and hit the exposed row. */
   scripted_dpi = 420.0f;
   tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
   frames(3);
   touch_at(-11000, 12000);
   touch_at(-11000, 5446);
   {
      int64_t before = menu_tiles_scroll_position();
      unsigned cancel = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B;
      CHECK(before > 230 && before < 250, "phone drag missed");
      tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
      frames(3);
      lift_touch();
      CHECK(stack_depth() == depth && menu_tiles_scroll_position() > 99 &&
            menu_tiles_scroll_position() < 112, "landscape lost partial row");
      tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
      frames(3);
      CHECK(abs((int)(menu_tiles_scroll_position() - before)) <= 2,
            "returning to portrait lost partial row");
      tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
      touch_at(-8000, -17000);
      lift_touch();
      CHECK(stack_depth() == depth + 1, "landscape row tap missed");
      if (stack_depth() == depth + 1)
         tiles_pad(cancel);
      CHECK(st->selection_ptr == 5, "landscape tap hit tile %zu instead of 5", st->selection_ptr);
   }
   /* A tap on moving content brakes it even if the device rotates
    * on the press frame. The next tap should open the visible cell. */
   for (i = 0; i < 2; i++)
   {
      int64_t stopped;
      unsigned cancel = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B;
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      st->selection_ptr = 0;
      tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
      frames(3);
      touch_at(-11000, 0);
      touch_at(-11000, i ? 4000 : -4000);
      touch_at(-11000, i ? 8000 : -8000);
      lift_touch();
      stopped = menu_tiles_scroll_position();
      frames(2);
      CHECK(menu_tiles_scroll_position() > stopped && (i ? stopped < 0 : stopped > 0),
            "rotation fixture %u was not moving", i);
      tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
      touch_at(8000, -18000);
      stopped = menu_tiles_scroll_position();
      lift_touch();
      frames(4);
      CHECK(stack_depth() == depth && menu_tiles_scroll_position() == stopped,
            "rotation brake %u activated a tile or kept moving", i);
      if (stack_depth() == depth)
      {
         touch_at(8000, -18000);
         lift_touch();
         CHECK(stack_depth() == depth + 1, "fresh tap after rotation brake %u missed", i);
      }
      if (stack_depth() == depth + 1)
         tiles_pad(cancel);
   }

   /* The same release speed must behave alike after rotation even
    * when Auto changes the number and height of the rows. */
   for (i = 0; i < 4; i++)
   {
      unsigned sample;
      int height = i & 1 ? 1080 : 2400;
      int step = i < 2 ? 11 : 23;
      int64_t released;
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      st->selection_ptr = 0;
      tiles_resize(VIDEO_SCALE_PACK(i & 1 ? 2400 : 1080, height));
      touch_at(-11000, 16000);
      for (sample = 1; sample <= 12; sample++)
         touch_at(-11000, 16000 - (int)sample * step * 65535 / height);
      released = menu_tiles_scroll_position();
      CHECK(abs((int)released - 12 * step) <= 6, "rotation drag %u missed finger", i);
      lift_touch();
      frames(5);
      CHECK(i < 2 ? menu_tiles_scroll_position() == released :
            menu_tiles_scroll_position() > released + 20,
            "rotation drag %u coasted %d pixels", i, (int)(menu_tiles_scroll_position() - released));
      if (i >= 2)
      {
         tiles_resize(VIDEO_SCALE_PACK(i & 1 ? 1080 : 2400, i & 1 ? 2400 : 1080));
         touch_at(-11000, 0);
         released = menu_tiles_scroll_position();
         touch_at(-11000, -6 * 65535 / (i & 1 ? 2400 : 1080));
         CHECK(abs((int)(menu_tiles_scroll_position() - released) - 6) <= 1,
               "caught rotation drag %u lost precision", i);
         released = menu_tiles_scroll_position();
         tiles_pair(-11000, 0, 11000, 0);
         tiles_pair(4000, 0, 11000, 0);
         tiles_pair_lift();
         CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_AUTO &&
               menu_tiles_scroll_position() == released && stack_depth() == depth,
               "second contact moved or zoomed caught glide %u", i);
      }
   }

   /* A short swipe must cross the drag threshold in both orientations,
    * including when no display metrics are available. */
   for (i = 0; i < 2; i++)
   {
      int pixels = no_metrics ? 24 : 54;
      int height = i ? 1080 : 2400;
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      st->selection_ptr = 0;
      tiles_resize(VIDEO_SCALE_PACK(i ? 2400 : 1080, height));
      frames(3);
      touch_at(11000, 12000);
      touch_at(11000, 12000 - pixels * 65535 / height);
      CHECK(abs((int)menu_tiles_scroll_position() - pixels) <= 6,
            "short swipe missed at height %d", height);
      frames(8);
      lift_touch();
      CHECK(stack_depth() == depth, "short swipe opened a tile at height %d", height);
      if (stack_depth() > depth)
         tiles_pad(settings->bools.input_menu_swap_ok_cancel_buttons
               ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B);
   }
   /* Grab the thumb on the first frame of the landscape layout.
    * Both pointer types must track the new height without a jump. */
   for (i = 0; i < 2; i++)
   {
      int64_t moved;
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      st->selection_ptr = 0;
      tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
      frames(3);
      tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
      if (i)
      {
         held.x = 2399;
         held.y = 140;
         held.left = true;
         frames(2);
      }
      else
         touch_at(32400, -24270);
      CHECK(!menu_tiles_scroll_position(), "rotated thumb jumped on grab %u", i);
      if (i)
      {
         held.y = 200;
         frames(2);
      }
      else
         touch_at(32400, -20630);
      moved = menu_tiles_scroll_position();
      held.left = false;
      lift_touch();
      CHECK(moved > 225 && moved < 290 && menu_tiles_scroll_position() == moved &&
            stack_depth() == depth, "first rotated thumb drag %u moved %d pixels", i, (int)moved);
   }

   /* A track click on the first frame after rotation must publish
    * the destination cells together with the new scroll position. */
   for (i = 0; i < 2; i++)
   {
      unsigned cancel = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B;
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      st->selection_ptr = 0;
      tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
      frames(3);
      tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
      if (i)
      {
         held.x = 2399;
         held.y = 1070;
         held.left = true;
         frames(1);
      }
      else
      {
         touch_at(32400, 32000);
         held.touch = false;
         frames(1);
      }
      CHECK(menu_tiles_activation_visible(64, false) && !menu_tiles_activation_visible(0, false),
            "rotated track %u left the previous cells active", i);
      held.left = false;
      frames(2);
      touch_at(-8000, -18000);
      lift_touch();
      CHECK(stack_depth() == depth + 1, "tap after rotated track %u missed", i);
      if (stack_depth() == depth + 1)
         tiles_pad(cancel);
      CHECK(st->selection_ptr == 53, "tap after track %u selected %zu", i, st->selection_ptr);
   }
   st->selection_ptr = 0;
   frames(3);

   /* The thumb stays captured away from the track. A second touch
    * must cancel that drag without turning it into a density pinch. */
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);
   /* Both contacts arrive together, with one on the thumb's wider
    * touch target. There is no earlier single press to own the drag. */
   for (i = 0; i < 2; i++)
   {
      tiles_pair(i ? 31850 : 0, -24500, i ? 0 : 31850, -24500);
      tiles_pair(i ? 16000 : 0, -24500, i ? 0 : 16000, -24500);
      tiles_pair_lift();
      CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_AUTO &&
            !menu_tiles_scroll_position() && stack_depth() == depth,
            "thumb margin contact %u changed the grid", i);
   }
   /* The first contact still belongs to the old orientation even if
    * a second finger only arrives after the new layout is ready. */
   touch_at(32400, -24500);
   touch_at(12000, -21500);
   tiles_resize(VIDEO_SCALE_PACK(1080, 2400));
   frames(3);
   tiles_pair(12000, 0, -12000, 0);
   tiles_pair(4000, 0, -4000, 0);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_AUTO &&
         stack_depth() == depth, "rotated thumb drag became a pinch");
   tiles_resize(VIDEO_SCALE_PACK(2400, 1080));
   frames(3);
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);
   touch_at(32400, -24500);
   touch_at(12000, -21500);
   CHECK(menu_tiles_scroll_position() > 0, "landscape thumb did not move");
   tiles_pair(12000, -21500, -12000, -21500);
   tiles_pair(4000, -21500, -4000, -21500);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_AUTO &&
         stack_depth() == depth, "second finger on a thumb drag changed Auto");
   tiles_pair(12000, -21500, -12000, -21500);
   tiles_pair(4000, -21500, -4000, -21500);
   tiles_pair_lift();
   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_STANDARD,
         "fresh pinch after thumb release did not step down from Large");
   settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_AUTO;
   scripted_dpi = 96.0f;
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   st->selection_ptr = 0;
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   frames(3);

   CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_AUTO,
         "rotation overwrote Auto density");
   settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_STANDARD;
   frames(3);

   /* From Back, wrap left through View to Sort. Up from the first
    * sort option reaches density. Cancel returns to the same tile. */
   {
      unsigned ok = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
      unsigned cancel = ok == RETRO_DEVICE_ID_JOYPAD_A
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
      unsigned density = settings->uints.menu_file_browser_tile_density;
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      tiles_pad(cancel);
      CHECK(stack_depth() == depth, "Cancel on the header left the folder");

      /* Changing tiles cancels a held Select. Keeping it down past
       * the long-press threshold must not arm the replacement tile. */
      held.buttons = 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
      frames(5);
      held.buttons |= 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
      frames(2);
      held.buttons = 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
      frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
      held.buttons = 0;
      frames(3);
      CHECK(stack_depth() == depth && st->selection_ptr == 1,
            "held Select blocked navigation or opened Information");

      /* A short Select keeps Information. Holding Select opens
       * the same actions as a stationary touch, with Open focused. */
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_SELECT);
      CHECK(stack_depth() == depth + 1, "short Select missed Information");
      tiles_pad(cancel);
      frames(3);
      CHECK(stack_depth() == depth && st->selection_ptr == 1,
            "Information lost the selected tile");
      held.buttons = 1u << RETRO_DEVICE_ID_JOYPAD_SELECT;
      frames(250000 / FRAME_US + 5);
      CHECK(menu_tiles_sort_action(MENU_ACTION_NOOP),
            "tile actions did not appear while Select was held");
      held.buttons = 0;
      frames(3);
      CHECK(stack_depth() == depth && menu_tiles_sort_action(MENU_ACTION_NOOP),
            "releasing Select dismissed tile actions or opened Information");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
      tiles_pad(ok);
      CHECK(stack_depth() == depth + 1 && !menu_tiles_grid_active(),
            "gamepad could not reach Information through tile actions");
      tiles_pad(cancel);
      frames(3);
      CHECK(stack_depth() == depth && st->selection_ptr == 1,
            "gamepad item actions lost selection");

#ifdef __linux__
      /* Copy and revisit a folder, then reveal a quoted file without launching it. */
      {
         FILE *fp;
         settings->bools.menu_disable_info_button = true;
         tiles_clipboard_action(ok, true);
         settings->bools.menu_disable_info_button = false;
         snprintf(path, sizeof(path), "%s/00", root);
         CHECK(string_is_equal(clipboard_path, path), "Copy Path got %s", clipboard_path);
         tiles_clipboard_action(ok, false);
         CHECK(stack_depth() == depth + 1, "Paste Path missed directory");
         tiles_pad(cancel);
         snprintf(path, sizeof(path), "%s/00/test file.png", root);
         fp = fopen(path, "wb");
         CHECK(fp != NULL, "cannot create path fixture");
         if (fp)
         {
            fseek(fp, 300000, SEEK_SET);
            fputc(42, fp);
            fclose(fp);
         }
         snprintf(clipboard_path, sizeof(clipboard_path), "\"%s\"\r\n", path);
         tiles_clipboard_action(ok, false);
         CHECK(stack_depth() == depth + 1 && st->selection_ptr < entries()->size &&
               string_is_equal(entries()->list[st->selection_ptr].path, "test file.png"),
               "Paste Path missed exact file");
         /* The second row starts with the file. The top right cell is
          * its sibling folder. A swipe must not become a drop. */
         {
            char dest[720];
            snprintf(dest, sizeof(dest), "%s/00/child/test file.png", root);
            touch_at(-16000, 2000);
            touch_at(16000, -17000);
            lift_touch();
            CHECK(!menu_tiles_sort_action(MENU_ACTION_CANCEL),
                  "ordinary swipe picked up a file");
            touch_at(-16000, 2000);
            frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
            touch_at(16000, -17000);
            lift_touch();
            CHECK(menu_tiles_sort_action(MENU_ACTION_CANCEL),
                  "hold and drag did not offer a drop");
            CHECK(stack_depth() == depth + 1 && !path_is_valid(dest),
                  "cancelled drop changed the directory");
            st->selection_ptr = 0;
            held.x = 180;
            held.y = 510;
            frames(3);
            held.left = true;
            frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
            CHECK(!menu_tiles_sort_action(MENU_ACTION_NOOP),
                  "left hold opened file actions");
            held.left = false;
            frames(3);
            CHECK(!menu_tiles_sort_action(MENU_ACTION_NOOP) && stack_depth() == depth + 1,
                  "left hold release opened the file or its actions");
            st->selection_ptr = 0;
            held.right = true;
            frames(1);
            CHECK(st->selection_ptr == 2 && menu_tiles_sort_action(MENU_ACTION_NOOP),
                  "right click missed the pointed file");
            frames(5);
            held.right = false;
            frames(3);
            CHECK(stack_depth() == depth + 1 && menu_tiles_sort_action(MENU_ACTION_NOOP),
                  "holding or releasing right dismissed the file actions");
            held.right = true;
            frames(2);
            held.right = false;
            frames(3);
            CHECK(!menu_tiles_sort_action(MENU_ACTION_NOOP) && stack_depth() == depth + 1,
                  "second right click did not dismiss only the panel");
            frames(3);
            held.left = true;
            frames(3);
            held.x = 540;
            held.y = 220;
            frames(3);
            held.left = false;
            frames(3);
            CHECK(!path_is_valid(dest), "mouse drop copied before confirmation");
            tiles_pad(ok);
            task_queue_wait_timeout(NULL, NULL, 5000000);
            frames(4);
            CHECK(path_get_size(dest) == 300001 && path_get_size(path) == 300001 &&
                  stack_depth() == depth + 1, "mouse drop did not copy to the folder");
            unlink(dest);
            /* The upper left tile is the parent, not a child named after
             * the localized Parent Directory label. */
            snprintf(dest, sizeof(dest), "%s/test file.png", root);
            touch_at(-16000, 2000);
            frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
            touch_at(-16000, -17000);
            lift_touch();
            CHECK(!path_is_valid(dest), "parent drop copied before confirmation");
            tiles_pad(ok);
            CHECK(task_queue_wait_timeout(NULL, NULL, 5000000), "parent drop timed out");
            frames(5);
            CHECK(path_get_size(dest) == 300001 && path_get_size(path) == 300001 &&
                  stack_depth() == depth + 1, "touch drop missed the parent folder");
            unlink(dest);
         }
         /* Tap Copy File, then use the independent text clipboard to
          * navigate without replacing the internal file selection. */
         tiles_item_panel();
         touch_at(0, -3800);
         lift_touch();
         {
            char parent_file[720];
            unsigned step;
            snprintf(parent_file, sizeof(parent_file), "%s/test file.png", root);
            tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
            CHECK(st->selection_ptr == 0, "gamepad missed the parent tile");
            tiles_item_panel();
            for (step = 0; step < 5; step++)
               tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
            tiles_pad(ok);
            CHECK(task_queue_wait_timeout(NULL, NULL, 5000000), "parent paste timed out");
            frames(5);
            CHECK(path_get_size(parent_file) == 300001 && path_get_size(path) == 300001 &&
                  stack_depth() == depth + 1, "gamepad paste missed the parent folder");
            unlink(parent_file);
            tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
         }
         snprintf(clipboard_path, sizeof(clipboard_path), "%s/00/child", root);
         tiles_clipboard_action(ok, false);
         CHECK(stack_depth() == depth + 2, "could not enter paste folder");
         tiles_paste_file(ok);
         {
            char dest[720];
            snprintf(dest, sizeof(dest), "%s/00/child/test file.png", root);
            CHECK(path_get_size(dest) == 300001 && path_get_size(path) == 300001,
                  "Paste File Here did not preserve both files");
            CHECK(entries()->size == 2, "paste did not refresh the listing");
            fp = fopen(dest, "rb");
            if (fp)
            {
               fseek(fp, 300000, SEEK_SET);
               CHECK(fgetc(fp) == 42, "copy lost the final byte");
               fclose(fp);
            }
#ifdef RENAME_NOREPLACE
            tiles_pad(cancel);
            CHECK(st->selection_ptr < entries()->size &&
                  string_is_equal(entries()->list[st->selection_ptr].path, "test file.png"),
                  "return from destination lost source");
            /* The file panel now includes a paste action. Click Cut File. */
            tiles_item_panel();
            held.x = 360;
            held.y = 411;
            frames(2);
            held.left = true;
            frames(2);
            held.left = false;
            frames(3);
            /* Clear File Clipboard is five rows up from Open. With an
             * empty clipboard, Cut File is six rows up. */
            {
               unsigned pass, step;
               for (pass = 0; pass < 2; pass++)
               {
                  tiles_item_panel();
                  for (step = 0; step < 5 + pass; step++)
                     tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
                  tiles_pad(ok);
                  CHECK(path_get_size(path) == 300001 && path_get_size(dest) == 300001,
                        "changing the clipboard modified a file");
               }
            }
            tiles_clipboard_action(ok, false);
            CHECK(stack_depth() == depth + 2, "clearing files lost the text clipboard");
            fp = fopen(dest, "wb");
            if (fp)
               fclose(fp);
            tiles_paste_file(ok);
            CHECK(path_get_size(dest) == 0 && path_get_size(path) == 300001,
                  "Move Here replaced a conflict or removed the source");
            unlink(dest);
            tiles_paste_file(ok);
            CHECK(path_get_size(dest) == 300001 && !path_is_valid(path),
                  "retry after collision did not move the file");
#endif
            unlink(dest);
         }
         tiles_pad(cancel);
         tiles_pad(cancel);
#ifdef RENAME_NOREPLACE
         /* Confirm a second held drag by tapping Move to. The source
          * row must disappear without navigating into the folder. */
         {
            char dest[720];
            snprintf(dest, sizeof(dest), "%s/00/child/test file.png", root);
            fp = fopen(path, "wb");
            CHECK(fp != NULL, "cannot recreate drag fixture");
            if (fp)
            {
               fputc(42, fp);
               fclose(fp);
            }
            strlcpy(clipboard_path, path, sizeof(clipboard_path));
            tiles_clipboard_action(ok, false);
            touch_at(-16000, 2000);
            frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
            touch_at(16000, -17000);
            lift_touch();
            CHECK(path_is_valid(path) && !path_is_valid(dest),
                  "held drag moved before confirmation");
            touch_at(0, 5000);
            lift_touch();
            task_queue_wait_timeout(NULL, NULL, 5000000);
            frames(5);
            CHECK(stack_depth() == depth + 1 && entries()->size == 2 &&
                  !path_is_valid(path) && path_get_size(dest) == 1,
                  "touch move did not refresh the source folder");
            unlink(dest);
            tiles_pad(cancel);
         }
#endif
         unlink(path);
         snprintf(clipboard_path, sizeof(clipboard_path), "%s\n%s", root, root);
         tiles_clipboard_action(ok, false);
         CHECK(stack_depth() == depth && st->selection_ptr == 1,
               "multi-line paste changed the browser");
      }
#endif
      /* Even a filter that leaves only the parent entry must restore
       * the second tile when cleared. */
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
      tiles_pad(ok);
      CHECK(menu_input_dialog_get_display_kb() && st->selection_ptr == 1,
            "opening Search lost the original tile");
      input_driver_keyboard_line_append("xyz", 3);
      input_keyboard_event(true, RETROK_RETURN, 13, 0, RETRO_DEVICE_KEYBOARD);
      input_keyboard_event(false, RETROK_RETURN, 13, 0, RETRO_DEVICE_KEYBOARD);
      frames(8);
      CHECK(menu_entries_search_get_terms() && entries()->size == 1,
            "no-match search did not filter the directory");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(ok);
      frames(5);
      CHECK(!menu_entries_search_get_terms() && entries()->size == 65 &&
            stack_depth() == depth && st->selection_ptr == 1,
            "Clear Search did not restore the folder and selected tile");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);

      /* The portrait trail starts with an ellipsis. Paging it leaves
       * Right and Down in the header without moving the selected tile. */
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(ok);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
      CHECK(stack_depth() == depth && !st->selection_ptr,
            "paging breadcrumbs dropped gamepad focus into the grid");

      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
      tiles_pad(ok);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
      CHECK(settings->uints.menu_file_browser_tile_density != density,
            "gamepad could not reach tile density");
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
      tiles_pad(cancel);
      CHECK(settings->uints.menu_file_browser_tile_density == density &&
            stack_depth() == depth && !st->selection_ptr, "Sort lost the selected tile");
   }

   /* A second tap on the active sort option must not enter the
    * folder revealed by the first tap. */
   touch_at(22700, -30400);
   lift_touch();
   for (i = 0; i < 2; i++)
   {
      touch_at(13650, -19800);
      lift_touch();
   }
   CHECK(stack_depth() == depth && !st->selection_ptr, "repeat on Sort opened a folder");

   /* A fast multi-row flick coasts after lift. A tap brakes it
    * without opening a folder, and pausing before lift prevents it. */
   for (i = 0; i < 3; i++)
   {
      int j;
      size_t released;
      touch_at(-11000, 24000);
      for (j = 1; j <= 6; j++)
      {
         held.touch_y = 24000 - j * 6500;
         frames(1);
      }
      if (i == 2)
         frames(9);
      lift_touch();
      released = st->selection_ptr;
      if (i == 1)
      {
         touch_at(-11000, -12000);
         lift_touch();
      }
      frames(26);
      CHECK(released && stack_depth() == depth &&
            (i ? st->selection_ptr == released : st->selection_ptr > released),
            "flick %u moved from %zu to %zu after release", i, released, st->selection_ptr);
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      frames(3);
   }

   /* The last sample of a sustained flick can wobble one pixel in
    * either direction. A larger reversal should still brake it. */
   for (i = 0; i < 3; i++)
   {
      int j;
      int64_t released;
      touch_at(-11000, 24000);
      for (j = 1; j <= 4; j++)
      {
         held.touch_y = 24000 - j * 6500;
         frames(1);
      }
      held.touch_y += i == 2 ? 680 : (i ? 68 : -68);
      frames(1);
      released = menu_tiles_scroll_position();
      lift_touch();
      frames(6);
      CHECK(i == 2 ? menu_tiles_scroll_position() == released :
            menu_tiles_scroll_position() > released + 20,
            "lift wobble %u coasted %d pixels", i,
            (int)(menu_tiles_scroll_position() - released));
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      frames(3);
   }

   /* Once a pause has stopped the flick, a one-pixel adjustment
    * must not bring back its previous speed. */
   touch_at(-11000, 24000);
   for (i = 1; i <= 4; i++)
   {
      held.touch_y = 24000 - (int)i * 6500;
      frames(1);
   }
   frames(4);
   held.touch_y -= 68;
   frames(1);
   {
      int64_t stopped = menu_tiles_scroll_position();
      lift_touch();
      frames(6);
      CHECK(menu_tiles_scroll_position() == stopped && stack_depth() == depth,
            "adjustment after pause drifted %d pixels",
            (int)(menu_tiles_scroll_position() - stopped));
   }
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);

   /* Finish a fast swipe with two one-pixel corrections. Neither
    * easing to a stop nor reversing slowly should launch a glide. */
   for (i = 0; i < 2; i++)
   {
      int64_t stopped;
      int j;
      touch_at(-11000, 24000);
      for (j = 1; j <= 4; j++)
      {
         held.touch_y = 24000 - j * 6500;
         frames(1);
      }
      for (j = 1; j <= 2; j++)
      {
         held.touch_y = -2000 + (i ? 68 : -68) * j;
         frames(1);
      }
      stopped = menu_tiles_scroll_position();
      lift_touch();
      frames(6);
      CHECK(menu_tiles_scroll_position() == stopped && stack_depth() == depth,
            "slow finish %u drifted %d pixels", i,
            (int)(menu_tiles_scroll_position() - stopped));
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      frames(3);
   }

   /* Drag slowly, pause, then accelerate. Every moving frame must
    * follow the finger, even across a row boundary. */
   touch_at(-11000, 24000);
   for (i = 1; i <= 18; i++)
      touch_at(-11000, 24000 - (int)i * 400);
   frames(30);
   for (i = 1; i <= 7; i++)
   {
      int expected = (7200 + (int)i * 2400) * 960 / 65535;
      held.touch_y = 16800 - (int)i * 2400;
      frames(1);
      CHECK(abs((int)menu_tiles_scroll_position() - expected) <= 4,
            "accelerating drag missed the finger at frame %u", i);
   }
   lift_touch();
   {
      int64_t released = menu_tiles_scroll_position();
      frames(5);
      CHECK(menu_tiles_scroll_position() > released + 20,
            "flick after a slow start stopped on release");
      touch_at(-11000, 0);
      released = menu_tiles_scroll_position();
      touch_at(-11000, 410);
      CHECK(released - menu_tiles_scroll_position() >= 3 &&
            released - menu_tiles_scroll_position() <= 9,
            "caught glide ignored fine movement");
      released = menu_tiles_scroll_position();
      lift_touch();
      frames(5);
      CHECK(menu_tiles_scroll_position() == released && stack_depth() == depth,
            "fine adjustment restarted the glide or opened a tile");
   }
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);

   /* Pull either edge by 240 pixels. List resistance leaves about
    * 84 pixels of visible travel, followed by a smooth return. */
   for (i = 0; i < 2; i++)
   {
      int direction = i ? 1 : -1;
      int64_t edge, pulled, returning;
      if (i)
      {
         unsigned page;
         for (page = 0; page < 11; page++)
            menu_tiles_action(MENU_ACTION_SCROLL_DOWN);
         frames(3);
      }
      edge = menu_tiles_scroll_position();
      touch_at(-11000, direction * 8000);
      touch_at(-11000, -direction * 8400);
      pulled = direction * (menu_tiles_scroll_position() - edge);
      CHECK(pulled >= 80 && pulled <= 88, "unexpected resistance at edge %u", i);
      lift_touch();
      frames(4);
      returning = direction * (menu_tiles_scroll_position() - edge);
      CHECK(returning > 0 && returning < pulled, "edge %u snapped back", i);
      /* Catch the return and move less than the normal tap threshold.
       * The grid should stay put until the finger moves, then follow. */
      touch_at(-11000, 0);
      pulled = direction * (menu_tiles_scroll_position() - edge);
      frames(3);
      CHECK(pulled > 0 && direction * (menu_tiles_scroll_position() - edge) == pulled,
            "edge %u kept moving under a stationary finger", i);
      touch_at(-11000, direction * 410);
      returning = direction * (menu_tiles_scroll_position() - edge);
      CHECK(pulled - returning >= 3 && pulled - returning <= 9,
            "caught edge %u ignored fine movement", i);
      lift_touch();
      frames(30);
      CHECK(menu_tiles_scroll_position() == edge && stack_depth() == depth,
            "edge %u did not settle in place", i);

      /* A second finger cancels the pull. The visible stretch should
       * still ease back while both fingers are on the screen. */
      touch_at(-11000, direction * 8000);
      touch_at(-11000, -direction * 8400);
      pulled = direction * (menu_tiles_scroll_position() - edge);
      tiles_pair(-11000, -direction * 8400, 11000, 0);
      frames(3);
      returning = direction * (menu_tiles_scroll_position() - edge);
      CHECK(returning > 0 && returning < pulled,
            "second finger snapped edge %u from %d to %d", i,
            (int)pulled, (int)returning);
      tiles_pair_lift();
      frames(22);
      CHECK(menu_tiles_scroll_position() == edge && stack_depth() == depth,
            "cancelled pull did not settle at edge %u", i);

      /* A delayed frame after release should land at the same edge
       * as a normally paced flick, with no late rebound. */
      tiles_flick_to_edge(direction);
      {
         menu_media_controls_t media = {0};
         retro_time_t release = st->current_time_us;
         CHECK(direction * (menu_tiles_scroll_position() - edge) < 0,
               "delayed flick started outside edge %u", i);
         st->current_time_us = release + 700000;
         menu_tiles_update(&media, VIDEO_SCALE_PACK(720, 960), false, false, NULL, NULL);
         st->current_time_us = release;
         CHECK(menu_tiles_scroll_position() == edge,
               "delayed flick missed edge %u by %d pixels", i,
               (int)(edge - menu_tiles_scroll_position()));
      }

      /* Reverse into a flick while still inside the grid. Momentum
       * should carry it gently past the boundary before settling. */
      tiles_flick_to_edge(direction);
      CHECK(direction * (menu_tiles_scroll_position() - edge) < 0,
            "flick started outside edge %u", i);
      if (!i)
      {
         /* Sample closely around impact so the first frame past the
          * boundary has less than one pixel of visible stretch. */
         menu_media_controls_t media = {0};
         retro_time_t release = st->current_time_us;
         unsigned elapsed;
         for (elapsed = 250; elapsed <= 120000; elapsed += 250)
         {
            st->current_time_us = release + elapsed;
            menu_tiles_update(&media, VIDEO_SCALE_PACK(720, 960), false, false, NULL, NULL);
         }
         pulled = direction * (menu_tiles_scroll_position() - edge);
         st->current_time_us = release + 500000;
         menu_tiles_update(&media, VIDEO_SCALE_PACK(720, 960), false, false, NULL, NULL);
         st->current_time_us = release;
      }
      else
      {
         frames(7);
         pulled = direction * (menu_tiles_scroll_position() - edge);
      }
      CHECK(pulled > 0 && pulled < 84, "flick stopped abruptly at edge %u", i);
      frames(30);
      CHECK(menu_tiles_scroll_position() == edge && stack_depth() == depth,
            "flick did not settle at edge %u", i);
   }
   for (i = 0; i < 11; i++)
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);

   /* A slow drag can be shorter than half a tall portrait cell. */
   touch_at(-11000, 19000);
   for (i = 1; i <= 18; i++)
   {
      int expected = (int)i * 520 * 960 / 65535;
      touch_at(-11000, 19000 - (int)i * 520);
      if (i > 8)
         CHECK(abs((int)menu_tiles_scroll_position() - expected) <= 4,
               "sub-row drag missed the finger at sample %u", i);
   }
   lift_touch();
   CHECK(menu_tiles_scroll_position() >= 134 && menu_tiles_scroll_position() <= 140 &&
         menu_tiles_activation_visible(0, false) && menu_tiles_activation_visible(6, false) &&
         stack_depth() == depth, "slow drag did not leave two partial rows");

   /* The exposed strip at the bottom belongs to the fourth row. */
   {
      int64_t before = menu_tiles_scroll_position();
      unsigned cancel = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_A : RETRO_DEVICE_ID_JOYPAD_B;
      touch_at(15000, 28500);
      lift_touch();
      CHECK(stack_depth() == depth + 1, "partial bottom tile did not open");
      tiles_pad(cancel);
      frames(5);
      CHECK(stack_depth() == depth && st->selection_ptr == 7 &&
            menu_tiles_scroll_position() == before,
            "return from partial tile lost the hit target or scroll offset");
   }
   /* Check the viewport itself before and after a reversal. */
   touch_at(-11000, 19000);
   touch_at(-11000, -800);
   CHECK(menu_tiles_scroll_position() >= 424 && menu_tiles_scroll_position() <= 431 &&
         !menu_tiles_activation_visible(1, false), "touch did not cross the row boundary");
   touch_at(-11000, 19000);
   lift_touch();
   CHECK(menu_tiles_scroll_position() >= 134 && menu_tiles_scroll_position() <= 140 &&
         menu_tiles_activation_visible(1, false) && stack_depth() == depth,
         "reversing a touch drag did not restore the viewport");
   held.x = 230;
   held.y = 620;
   frames(2);
   held.left = true;
   frames(2);
   held.y = 330;
   frames(3);
   CHECK(menu_tiles_scroll_position() >= 424 && menu_tiles_scroll_position() <= 431 &&
         !menu_tiles_activation_visible(1, false), "mouse did not cross the row boundary");
   held.y = 620;
   frames(3);
   held.left = false;
   frames(3);
   CHECK(menu_tiles_scroll_position() >= 134 && menu_tiles_scroll_position() <= 140 &&
         menu_tiles_activation_visible(1, false) && stack_depth() == depth,
         "reversing a mouse drag did not restore the viewport");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(2);

   /* A stationary hold selects a folder. Moving after the same
    * delay must still scroll without opening the release target. */
   touch_at(15000, -12000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   lift_touch();
   CHECK(st->selection_ptr == 1 && stack_depth() == depth,
         "holding a folder did not select it in place");
   /* The item panel accepts D-pad focus and a pointer release.
    * Up wraps from Open to Cancel without leaving the folder. */
   {
      unsigned ok = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
      unsigned cancel = ok == RETRO_DEVICE_ID_JOYPAD_A
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
      tiles_pad(RETRO_DEVICE_ID_JOYPAD_UP);
      tiles_pad(ok);
      CHECK(stack_depth() == depth && st->selection_ptr == 1,
            "item menu Cancel did not keep the selected folder");
      touch_at(15000, -12000);
      frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
      lift_touch();
      touch_at(0, 0);
      lift_touch();
      CHECK(stack_depth() == depth + 1, "item menu Information did not open");
      tiles_pad(cancel);
      frames(3);
      CHECK(stack_depth() == depth && menu_tiles_grid_active(),
            "Information did not return to Tiles");
   }
   touch_at(-11000, 19000);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   touch_at(-11000, -8000);
   lift_touch();
   CHECK(!menu_tiles_activation_visible(1, false) && stack_depth() == depth,
         "touch drag after a hold did not scroll in place");
   held.x = 230;
   held.y = 260;
   frames(3);
   held.left = true;
   frames(3);
   held.y = 720;
   frames(250000 / FRAME_US + 5);
   frames(3);
   held.left = false;
   frames(3);
   CHECK(menu_tiles_activation_visible(1, false) && stack_depth() == depth,
         "mouse drag held past the action timeout did not scroll back in place");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(2);

   /* A second finger cancels a live drag. Removing just one finger
    * must not resume it, even if the remaining contact moves. */
   touch_at(-11000, 19000);
   touch_at(-11000, -2500);
   CHECK(!menu_tiles_activation_visible(1, false), "drag did not start");
   held.second = true;
   touch_at(-11000, 30000);
   CHECK(!menu_tiles_activation_visible(1, false), "second contact reversed drag");
   held.second = false;
   touch_at(-11000, -29000);
   lift_touch();
   CHECK(menu_tiles_activation_visible(2, false) &&
         !menu_tiles_activation_visible(1, false) && stack_depth() == depth,
         "drag resumed before both fingers lifted");
   touch_at(32400, 32600);
   lift_touch();
   CHECK(menu_tiles_activation_visible(64, false), "tap after cancellation ignored");
   touch_at(32400, -27000);
   lift_touch();
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(2);

   /* The old Tiles switch overlaps Ozone's back target after switching.
    * A repeat there must stay in the folder. The new switch still works. */
   for (i = 0; i < 2; i++)
   {
      touch_at(31000, -31000);
      lift_touch();
      CHECK(!menu_tiles_grid_active() && stack_depth() == depth,
            "tap %u on the Tiles switch changed folders or missed", i + 1);
   }
   touch_at(23000, 25500);
   lift_touch();
   CHECK(menu_tiles_grid_active(), "could not return to Tiles by touch");
   held.x = 700;
   held.y = 25;
   frames(2);
   for (i = 0; i < 2; i++)
   {
      held.left = true;
      frames(2);
      held.left = false;
      frames(2);
      CHECK(!menu_tiles_grid_active() && stack_depth() == depth,
            "click %u on the Tiles switch changed folders or missed", i + 1);
   }
   held.x = 610;
   held.y = 850;
   frames(2);
   held.left = true;
   frames(2);
   held.left = false;
   frames(2);
   CHECK(menu_tiles_grid_active(), "could not return to Tiles by mouse");
   /* Hovering in the other view can change the selected row. */
   st->selection_ptr = 0;
   tiles_resize(VIDEO_SCALE_PACK(960, 720));
   frames(3);

   /* Spread around entry 16 near the bottom of the landscape grid.
    * It must stay on screen even when the new layout has fewer columns. */
   CHECK(menu_tiles_activation_visible(16, false), "pinch fixture missed entry 16");
   for (i = 0; i < 2; i++)
   {
      tiles_pair(-5000, 26500, 5000, 26500);
      /* A stationary thumb and a moving finger can shift the midpoint
       * into the preceding row before the zoom threshold is reached. */
      if (i)
         tiles_pair(-5000, 6000, 5000, 26500);
      else
         tiles_pair(-14500, 26500, 14500, 26500);
      tiles_pair_lift();
      CHECK(settings->uints.menu_file_browser_tile_density == MENU_TILE_DENSITY_LARGE &&
            menu_tiles_activation_visible(16, false) && stack_depth() == depth,
            "spread %u pushed the intended tile off screen", i);
      settings->uints.menu_file_browser_tile_density = MENU_TILE_DENSITY_STANDARD;
      frames(3);
      menu_tiles_action(MENU_ACTION_SCROLL_UP);
      st->selection_ptr = 0;
      frames(3);
   }

   /* Refresh under a stationary finger. The first folder changes but
    * its cell, the parent directory and the row count stay the same. */
   if (entries()->size == 65)
   {
      char first[32];
      strlcpy(first, entries()->list[1].path, sizeof(first));
      touch_at(-6000, -19000);
      settings->bools.menu_file_browser_descending =
            !settings->bools.menu_file_browser_descending;
      st->flags |= MENU_ST_FLAG_ENTRIES_NEED_REFRESH | MENU_ST_FLAG_PREVENT_POPULATE;
      frames(6);
      CHECK(entries()->size == 65 && !string_is_equal(first, entries()->list[1].path),
            "sort did not replace the pressed folder");
      lift_touch();
      CHECK(stack_depth() == depth && !st->selection_ptr,
            "release activated the replacement folder");
   }

   /* Leaving the window must not look like a drag to the top left. */
   held.x = 300;
   held.y = 580;
   frames(2);
   held.left = true;
   frames(2);
   held.x = held.y = -1;
   frames(2);
   held.left = false;
   frames(2);
   CHECK(!st->selection_ptr && stack_depth() == depth, "offscreen drag moved grid");

   /* A wheel notch cancels a held click even at the top. On the
    * release frame it must still scroll the original directory. */
   held.x = 390;
   held.y = 150;
   frames(2);
   held.left = true;
   frames(2);
   held.wheel_up = true;
   frames(2);
   held.left = false;
   frames(2);
   CHECK(stack_depth() == depth, "wheel at top opened a folder");
   held.left = true;
   frames(2);
   held.wheel_down = true;
   held.left = false;
   frames(2);
   CHECK(stack_depth() == depth && st->selection_ptr > 0,
         "wheel on release did not scroll the original folder");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(2);
   CHECK(!st->selection_ptr, "could not return to top after wheel");

   /* A swipe inward from the track must not jump to the touch point,
    * even if the finger subsequently moves vertically. */
   touch_at(32400, 23000);
   touch_at(17000, 23300);
   touch_at(17000, -19000);
   lift_touch();
   CHECK(!st->selection_ptr && stack_depth() == depth, "side swipe moved scrollbar");

   /* Press each end of the track and move back by less than half
    * the thumb height. The viewport should already be moving. */
   held.x = 959;
   held.y = 718;
   frames(2);
   held.left = true;
   frames(2);
   CHECK(menu_tiles_activation_visible(64, false), "track press missed last row");
   held.y = 660;
   frames(2);
   held.left = false;
   frames(2);
   CHECK(!menu_tiles_activation_visible(64, false), "drag stuck at bottom of track");
   touch_at(32400, -27500);
   held.second = true;
   frames(2);
   held.second = false;
   lift_touch();
   CHECK(!menu_tiles_activation_visible(0, false), "two fingers jumped the track");
   touch_at(32400, -27500);
   touch_at(32400, -22000);
   lift_touch();
   CHECK(!menu_tiles_activation_visible(0, false) && menu_tiles_activation_visible(6, false),
         "drag stuck at top of track");
   touch_at(32400, 32600);
   lift_touch();
   CHECK(menu_tiles_activation_visible(64, false), "track tap missed last row");
   touch_at(32400, -27500);
   lift_touch();
   CHECK(menu_tiles_activation_visible(0, false), "track tap missed first row");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(2);

   /* The thumb already owns the touch. A six-pixel adjustment is
    * below the normal tap threshold and should survive release. */
   touch_at(32400, -25000);
   CHECK(!menu_tiles_scroll_position(), "touching the thumb shifted the grid");
   touch_at(32400, -24460);
   {
      int64_t adjusted = menu_tiles_scroll_position();
      CHECK(adjusted > 0 && adjusted < 100, "thumb ignored a fine touch adjustment");
      lift_touch();
      frames(3);
      CHECK(menu_tiles_scroll_position() == adjusted && stack_depth() == depth,
            "lifting after a fine adjustment reset the thumb");
   }
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(2);

   /* The scrollbar covers the rightmost tile. A click must stay on
    * the thumb, and a drag must keep tracking after the page changes. */
   held.x = 959;
   held.y = 85;
   frames(2);
   held.left = true;
   frames(2);
   held.left = false;
   frames(2);
   CHECK(stack_depth() == depth && !st->selection_ptr, "scrollbar click reached a tile");
   held.left = true;
   frames(2);
   held.y = 97;
   frames(2);
   {
      int64_t first = menu_tiles_scroll_position();
      held.y = 99;
      frames(2);
      CHECK(first > 0 && menu_tiles_scroll_position() > first &&
            menu_tiles_scroll_position() < 132, "thumb rounded a small drag to a row");
   }
   held.y = 360;
   frames(2);
   held.y = 710;
   frames(2);
   {
      int64_t bottom = menu_tiles_scroll_position();
      held.y = 704;
      frames(2);
      CHECK(menu_tiles_scroll_position() < bottom, "thumb stuck after mouse overshoot");
      held.y = 710;
      frames(2);
   }
   held.left = false;
   frames(2);
   CHECK(st->selection_ptr >= 48, "mouse thumb drag did not reach the last page");
   /* Capture the thumb even when the first move is mostly sideways. */
   touch_at(32400, 29000);
   touch_at(18000, 28500);
   touch_at(-20000, 25000);
   touch_at(-20000, -26200);
   touch_at(-20000, -31000);
   CHECK(!menu_tiles_scroll_position(), "touch thumb missed the top");
   touch_at(-20000, -30460);
   CHECK(menu_tiles_scroll_position() > 0 && menu_tiles_scroll_position() < 100,
         "thumb stuck after touch overshoot");
   lift_touch();
   CHECK(stack_depth() == depth && st->selection_ptr < 18,
         "touch lost the scrollbar when moving away from the edge");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(2);

   /* Even without DPI, returning to the starting tile after a
    * horizontal drag must not turn the release into a tap. */
   touch_at(-6000, 19000);
   touch_at(10000, 17800);
   touch_at(24000, 12000);
   CHECK(!st->selection_ptr, "vertical drift during a side swipe scrolled the grid");
   touch_at(-6000, 19000);
   lift_touch();
   CHECK(stack_depth() == depth, "horizontal drag opened a folder");

   /* Turn a sideways swipe upward without lifting. Only the vertical
    * leg should move the grid, even after a long horizontal lead-in. */
   touch_at(-20000, 19000);
   touch_at(12000, 15000);
   CHECK(!menu_tiles_scroll_position(), "sideways lead-in moved the grid");
   touch_at(12000, 5000);
   CHECK(abs((int)menu_tiles_scroll_position() - 110) <= 1,
         "swipe turning upward moved %d pixels", (int)menu_tiles_scroll_position());
   lift_touch();
   CHECK(stack_depth() == depth, "turning swipe opened a folder");
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);

   /* Minor horizontal jitter must not erase a slow vertical turn.
    * Each sample rises one pixel while wobbling two pixels either way. */
   touch_at(-20000, 19000);
   touch_at(12000, 15000);
   for (i = 1; i <= 24; i++)
   {
      held.touch_x = 12000 + (i & 1 ? 136 : -136);
      held.touch_y = 15000 - (int)i * 91;
      frames(1);
      if (i >= 8)
         CHECK(abs((int)menu_tiles_scroll_position() - (int)i) <= 1,
               "slow turn lost vertical travel at sample %u", i);
   }
   lift_touch();
   menu_tiles_action(MENU_ACTION_SCROLL_UP);
   frames(3);

   /* A hold with a little finger movement is still not a tap. */
   touch_at(31600, -31400);
   touch_at(31700, -31300);
   frames(MENU_INPUT_PRESS_TIME_LONG / FRAME_US + 5);
   lift_touch();
   CHECK(menu_tiles_grid_active(), "long press switched views");

   /* A second contact cancels even a stationary press on the view button. */
   touch_at(31600, -31400);
   held.second = true;
   frames(2);
   held.second = false;
   frames(2);
   lift_touch();
   CHECK(menu_tiles_grid_active(), "two fingers switched views");

   /* Reverse at the top without lifting, then hand the drag to a mouse.
    * A click opens one folder and lifting the finger cannot open another. */
   touch_at(0, -5000);
   touch_at(0, 9500);
   {
      int64_t stretched = menu_tiles_scroll_position();
      int64_t travel;
      touch_at(19000, 1000);
      travel = menu_tiles_scroll_position() - stretched;
      CHECK(travel >= 90 && travel <= 96 && menu_tiles_scroll_position() > 0,
            "drag stuck at top");
   }
   held.x = 390;
   held.y = 150;
   held.left = true;
   frames(2);
   held.left = false;
   frames(2);
   CHECK(stack_depth() == depth + 1, "mouse did not take over touch drag");
   lift_touch();
   CHECK(stack_depth() == depth + 1, "old touch reached new folder");

   /* A quick repeat at the same spot cannot drill through the child. */
   held.left = true;
   frames(2);
   held.left = false;
   frames(2);
   CHECK(stack_depth() == depth + 1, "double click opened two folders");
   /* Rotate on the release frame, before the next layout pass. Pix16
    * keeps the same pointer framebuffer across the output resize. */
   touch_at(-6000, -19000);
   tiles_resize(VIDEO_SCALE_PACK(720, 960));
   lift_touch();
   CHECK(stack_depth() == depth + 1, "rotation opened a folder on release");
   touch_at(12000, -19000);
   lift_touch();
   CHECK(stack_depth() == depth + 2, "fresh portrait tap did not open child");
   {
      unsigned ok = settings->bools.input_menu_swap_ok_cancel_buttons
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A;
      tiles_drag_edges(fixture, ok);
#ifdef __linux__
      tiles_batch(fixture, ok, ok == RETRO_DEVICE_ID_JOYPAD_A
            ? RETRO_DEVICE_ID_JOYPAD_B : RETRO_DEVICE_ID_JOYPAD_A);
#endif
   }
}

static void lane_ozone_stop_scroll(void)
{
   struct menu_state *menu = menu_state_get_ptr();
   size_t depth;
   config_get_ptr()->bools.menu_pointer_enable = true;
   tiles_resize(VIDEO_SCALE_PACK(640, 360));
   frames(10);
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_LEFT);
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_DOWN);
   tiles_pad(RETRO_DEVICE_ID_JOYPAD_RIGHT);
   frames(20);
   depth = stack_depth();

   touch_at(12000, 10000);
   touch_at(12000, 4000);
   touch_at(12000, -2000);
   touch_at(12000, -8000);
   lift_touch();
   CHECK(menu->input_state.pointer.y_accel < -1.0f, "list has no momentum after flick");

   touch_at(12000, 10000);
   CHECK(menu->input_state.pointer.y_accel == 0.0f, "touch did not stop list");
   lift_touch();
   frames(15);
   CHECK(stack_depth() == depth, "stopping the list opened a setting");
   /* The pointer index still names a row when the finger misses it. */
   touch_at(32600, 0);
   lift_touch();
   frames(15);
   CHECK(stack_depth() == depth, "a tap in the right margin opened a setting");
   touch_at(12000, 10000);
   lift_touch();
   frames(15);
   CHECK(stack_depth() == depth + 1, "fresh tap did not open a setting");
}

int main(int argc, char *argv[])
{
   static char fixture_dir[512];
   static char cfg_path[640];
   char *rarch_argv[8];
   int rarch_argc = 0;
   FILE *cfg;
   const char *driver = argc > 1 ? argv[1] : NULL;

   no_metrics = argc > 2 && string_is_equal(argv[2], "--no-dpi");

   /* Drag one pixel at a time through a large folder. Converting
    * the rounded content position back to a thumb must not skip
    * pixels or repeat the previous one. */
   {
      int64_t range = (int64_t)100003 * 295;
      int travel = 731;
      int y;
      for (y = 0; y <= travel; y++)
      {
         int64_t pos = (y * range + travel / 2) / travel;
         int thumb = menu_browser_scrollbar_offset(pos, range, travel);
         CHECK(thumb == y, "thumb at %d after dragging to %d", thumb, y);
         if (thumb != y)
            break;
      }
   }

   if (!sample_fixture_make(fixture_dir, sizeof(fixture_dir), "menu_mouse"))
      return 1;

   rarch_argv[rarch_argc++] = (char*)"retroarch";
   rarch_argv[rarch_argc++] = (char*)"--menu";
   rarch_argv[rarch_argc++] = (char*)"--config";
   rarch_argv[rarch_argc++] = cfg_path;

   /* The prelude rarch_main() runs before main_init */
   config_file_set_io_default(config_file_io_filestream());
   rtime_init();
   retroarch_config_init();
   retroarch_ctl(RARCH_CTL_STATE_FREE, NULL);
   frontend_driver_init_first(NULL);

   snprintf(cfg_path, sizeof(cfg_path), "%s/harness.cfg", fixture_dir);
   if (!(cfg = fopen(cfg_path, "wb")))
      return 1;
   fprintf(cfg, "video_driver = \"null\"\n");
   fprintf(cfg, "audio_driver = \"null\"\n");
   fprintf(cfg, "input_driver = \"null\"\n");
   fprintf(cfg, "input_joypad_driver = \"null\"\n");
   fprintf(cfg, "menu_driver = \"%s\"\n", driver ? driver : "rgui");
   if (driver)
      fprintf(cfg, "menu_pix16_boot_screen = false\n"
            "menu_pix16_start_screen = false\nmenu_pix16_layout = 1\n");
   fprintf(cfg, "video_threaded = \"false\"\n");
   fprintf(cfg, "menu_mouse_enable = \"true\"\n");
   fprintf(cfg, "menu_pointer_enable = \"false\"\n");
   fclose(cfg);

   if (!retroarch_main_init(rarch_argc, rarch_argv))
   {
      fprintf(stderr, "FAIL: retroarch_main_init failed\n");
      return 1;
   }

   /* --menu brings the menu up on the first frames */
   {
      unsigned i;
      for (i = 0; i < 10; i++)
         runloop_iterate();
   }

   if (!(menu_state_get_ptr()->flags & MENU_ST_FLAG_ALIVE))
   {
      fprintf(stderr, "FAIL: the menu is not up\n");
      return 1;
   }

   scripted_install();

   if (driver && string_is_equal(driver, "ozone") && argc > 2
         && string_is_equal(argv[2], "--stop-scroll"))
      lane_ozone_stop_scroll();
   else if (driver)
      lane_tiles(driver, fixture_dir);
   else
   {
      lane_pointer_moves();
      lane_click_wheel_and_back();
      lane_long_press_is_not_a_click();
      lane_reenable_mouse(false);
      lane_reenable_mouse(true);
      config_get_ptr()->bools.menu_pointer_enable = true;
      lane_reenable_mouse(false);
      lane_reenable_mouse(true);
      lane_reenable_touch();
      lane_touch_after_mouse_drag();
      lane_resume_mouse_buttons();
      config_get_ptr()->bools.menu_pointer_enable = false;
      lane_disable_during_drag();
   }

   sample_fixture_remove(fixture_dir);

   if (failures)
   {
      fprintf(stderr, "FAIL menu_mouse_click_test: %u failures\n",
            failures);
      return 1;
   }
   fprintf(stderr, "PASS menu_mouse_click_test\n");
   return 0;
}
